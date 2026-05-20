#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "PresetManager.h"
#include "ActivationConfig.h"
#include "OscBridge.h"

#include <juce_core/juce_core.h>

namespace
{
    constexpr auto pInTrim     = "inTrim";
    constexpr auto pTarget     = "target";
    constexpr auto pSpeed      = "speed";
    constexpr auto pGate       = "gate";
    constexpr auto pMaxGain    = "maxGain";   // legacy: kept in APVTS for state compat; superseded by agcRange
    constexpr auto pMaxCut     = "maxCut";    // legacy: kept in APVTS for state compat; superseded by agcRange
    constexpr auto pAgcRange   = "agcRange";  // single bipolar-magnitude replacement for the two above
    constexpr auto pDepth      = "depth";     // displayed as "Pull" (was "Pressure" / "Adherence") — id kept for state compat
    constexpr auto pDialogBias = "voiceBias";  // displayed as "Dialog Bias" in v0.3+; id kept for state compat
    constexpr auto pCeiling    = "ceiling";
    constexpr auto pOutTrim    = "outTrim";   // legacy: kept in APVTS for state compat; no UI
    constexpr auto pGlue       = "glue";
    // Param ID stays "tandemMode" so saved presets/automation from v0.7.x
    // continue to work after the Tandem → Vari rename. Variable name and
    // displayed label use the new "Vari Mode" branding.
    constexpr auto pVariMode   = "tandemMode";   // 0 = Auto, 1 = Dialog, 2 = Music
    constexpr auto pPop        = "pop";
    constexpr auto pBypass     = "bypass";
    // One-knob mode — UI-only flag. When true, the editor hides every
    // knob except Input Trim and expands the AGC GR sparkline into the
    // freed space. Underlying DSP params still drive audio normally;
    // they're just frozen at createLayout defaults because entering
    // one-knob mode resets them. APVTS param so the choice persists
    // with the saved project.
    constexpr auto pOneKnobMode = "oneKnobMode";
    // Vocal Rider override — when on, the Speed knob's attack/release
    // mapping is replaced with a fixed fast pair and Vari Comp is
    // forced into Dialog mode regardless of the tandemMode param. The
    // user's Speed and Vari Mode settings are untouched while engaged.
    constexpr auto pVocalRider = "vocalRider";

    // Master EQ (3-band, after AGC / before Vari Comp). Per band: a ±6 dB
    // gain and a continuous, log-swept frequency. Low and high flip between
    // shelf and peak; the mid bell has a wide/narrow Q switch.
    constexpr auto pEqLowGain  = "eqLowGain";
    constexpr auto pEqLowFreq  = "eqLowFreq";
    constexpr auto pEqLowMode  = "eqLowMode";    // false = shelf, true = peak
    constexpr auto pEqMidGain  = "eqMidGain";
    constexpr auto pEqMidFreq  = "eqMidFreq";
    constexpr auto pEqMidQ     = "eqMidQ";       // false = wide, true = narrow
    constexpr auto pEqHighGain = "eqHighGain";
    constexpr auto pEqHighFreq = "eqHighFreq";
    constexpr auto pEqHighMode = "eqHighMode";   // false = shelf, true = peak
}

LivestreamLevelerProcessor::LivestreamLevelerProcessor()
    : AudioProcessor (BusesProperties()
        .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
        .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "params", createLayout())
{
    instanceStartMs = juce::Time::currentTimeMillis();
    refreshBetaExpiration();

    cachedMachineId = mkc::activation::getMachineId();

    // License is machine-global, not per-project — held in
    // ~/Library/Application Support/StreamLeveler/license.key. If the file
    // is missing or invalid, the editor's overlay prompts for a key.
    if (const auto stored = getLicenseFile().loadFileAsString().trim();
        stored.isNotEmpty())
    {
        if (stored.toUpperCase().startsWith ("MKCL-"))
        {
            // Paid key — must also have a matching activation token
            // on disk, and that token's machine ID must match the
            // current machine. If either check fails the plugin runs
            // unlicensed (demo timer starts ticking) and the editor's
            // overlay will offer re-activation when the demo expires.
            auto tokenText = getActivationTokenFile().loadFileAsString().trim();
            if (tokenText.isNotEmpty())
                if (auto activation = mkc::license::asymmetric::validateActivationToken (tokenText))
                    if (activation->machineId == cachedMachineId)
                        if (auto keyParts = mkc::license::asymmetric::validate (stored))
                            if (keyParts->slug == activation->slug && keyParts->nonce == activation->nonce)
                            {
                                testerName      = keyParts->slug;
                                activationToken = tokenText;
                                licensed.store (true, std::memory_order_relaxed);

                                // Restore seat info from the sibling file
                                // so the header tag survives without a
                                // network round-trip. Format: "cnt|lim".
                                // Missing / malformed file = leave the
                                // atomics at -1 (header just renders
                                // "LICENSED / NAME" without seat info).
                                const auto seats = getActivationSeatsFile().loadFileAsString().trim();
                                const int pipeIdx = seats.indexOfChar ('|');
                                if (pipeIdx > 0)
                                {
                                    const int sc = seats.substring (0, pipeIdx).getIntValue();
                                    const int sl = seats.substring (pipeIdx + 1).getIntValue();
                                    if (sc >= 0) seatCount.store (sc, std::memory_order_relaxed);
                                    if (sl >= 0) seatLimit.store (sl, std::memory_order_relaxed);
                                }
                            }
        }
        else if (auto slug = mkc::license::validate (stored))
        {
            // Legacy SLVL- beta key — no machine binding required;
            // beta expiration in BetaConfig.h is the only time gate.
            testerName = *slug;
            licensed.store (true, std::memory_order_relaxed);
        }
    }

    // OSC control surface for Bitfocus Companion (v0.8.0 experimental).
    // Constructed after license state is loaded so the first license-state
    // OSC broadcast carries the correct value. Best-effort: if UDP 9000
    // is already bound by another instance, this no-ops on inbound but
    // still emits outbound feedback.
    oscBridge = std::make_unique<mkc::OscBridge>(
        apvts,
        [this] { return getLevelerGrDb(); },
        [this] { return getShortTermLufs(); },
        [this] { return getLimiterGrDb(); },
        [this] { return isLicensed(); },
        [this] { return isDemoExpired(); },
        [this] (bool on)
        {
            if (auto* p = apvts.getParameter ("bypass"))
                p->setValueNotifyingHost (on ? 1.0f : 0.0f);
        });

    // Fresh instance — explicitly load the "Start Here" factory preset so
    // currentPreset holds a real name instead of being left empty (which
    // the editor only *displays* as "Start Here" via a fallback). The
    // values already match createLayout's defaults, so this changes
    // nothing audible — it just makes the selection unambiguous. A host
    // restoring a saved session overwrites this in setStateInformation,
    // so it only sticks for genuinely new instances.
    {
        mkc::PresetManager pm (apvts);
        const auto& fac = pm.getFactory();
        for (int i = 0; i < fac.size(); ++i)
            if (fac[i].name == "Start Here")
            {
                pm.loadFactory (i);
                break;
            }
    }
}

LivestreamLevelerProcessor::~LivestreamLevelerProcessor() = default;

juce::File LivestreamLevelerProcessor::getLicenseFile()
{
    // userApplicationDataDirectory is ~/Library on macOS; the conventional
    // per-app folder lives under "Application Support".
    auto base = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_MAC
    base = base.getChildFile ("Application Support");
   #endif
    return base.getChildFile ("StreamLeveler").getChildFile ("license.key");
}

juce::String LivestreamLevelerProcessor::getTesterName() const
{
    // Snapshot a stable copy. Caller is on the message thread (editor).
    return testerName;
}

juce::int64 LivestreamLevelerProcessor::getDemoRemainingMs() const noexcept
{
    const auto elapsed = juce::Time::currentTimeMillis() - instanceStartMs;
    if (elapsed >= kDemoDurationMs) return 0;
    return kDemoDurationMs - elapsed;
}

bool LivestreamLevelerProcessor::isDemoExpired() const noexcept
{
    return (juce::Time::currentTimeMillis() - instanceStartMs) >= kDemoDurationMs;
}

juce::File LivestreamLevelerProcessor::getActivationTokenFile()
{
    return getLicenseFile().getParentDirectory().getChildFile ("activation.token");
}

juce::File LivestreamLevelerProcessor::getActivationSeatsFile()
{
    return getLicenseFile().getParentDirectory().getChildFile ("activation.seats");
}

LivestreamLevelerProcessor::ActivationResult
LivestreamLevelerProcessor::tryActivate (const juce::String& enteredKey)
{
    ActivationResult result;

    // First, local signature check. Catches typos / bad keys without
    // a network round-trip and tells the user immediately whether the
    // key string itself is well-formed.
    auto local = mkc::license::asymmetric::validate (enteredKey);
    if (! local)
    {
        if (auto legacySlug = mkc::license::symmetric::validate (enteredKey))
        {
            // SLVL- beta path — no machine binding, no /activate POST.
            auto f = getLicenseFile();
            f.getParentDirectory().createDirectory();
            if (! f.replaceWithText (enteredKey.trim()))
            {
                result.errorMessage = "Couldn't write license file.";
                return result;
            }
            // Wipe any stale activation token from a previous paid
            // activation so we don't try to use it next time.
            getActivationTokenFile().deleteFile();

            testerName = *legacySlug;
            licensed.store (true, std::memory_order_relaxed);
            seatCount.store (-1, std::memory_order_relaxed);
            seatLimit.store (-1, std::memory_order_relaxed);
            result.ok   = true;
            result.slug = *legacySlug;
            return result;
        }

        result.errorMessage = "That key isn't valid.";
        return result;
    }

    // Paid (MKCL-) key — POST to the keyserver to register this
    // machine and receive a signed activation token. Blocks the
    // calling thread until the response or timeout; called from the
    // overlay's submit button, so blocking briefly is acceptable.
    if (cachedMachineId.isEmpty())
        cachedMachineId = mkc::activation::getMachineId();
    if (cachedMachineId.isEmpty())
    {
        result.errorMessage = "Couldn't read this machine's identifier.";
        return result;
    }

    juce::DynamicObject::Ptr bodyObj = new juce::DynamicObject();
    bodyObj->setProperty ("key",       enteredKey.trim());
    bodyObj->setProperty ("machineId", cachedMachineId);
    const auto bodyJson = juce::JSON::toString (juce::var (bodyObj.get()), false);

    const juce::String url = juce::String (mkc::activation::kBaseUrl)
                           + "/activate/"
                           + mkc::activation::kProductKey;

    juce::URL postUrl (url);
    postUrl = postUrl.withPOSTData (bodyJson);

    juce::StringPairArray responseHeaders;
    int statusCode = 0;
    auto stream = postUrl.createInputStream (
        juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inPostData)
            .withConnectionTimeoutMs (mkc::activation::kActivationTimeoutMs)
            .withResponseHeaders     (&responseHeaders)
            .withStatusCode          (&statusCode)
            .withExtraHeaders        ("Content-Type: application/json"));

    if (stream == nullptr)
    {
        result.errorMessage = "Couldn't reach the activation server. Check your internet and try again.";
        return result;
    }

    const auto responseBody = stream->readEntireStreamAsString();
    if (statusCode < 200 || statusCode >= 300)
    {
        result.errorMessage = "Activation server returned an error ("
                            + juce::String (statusCode) + "). " + responseBody;
        return result;
    }

    auto parsed = juce::JSON::parse (responseBody);
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr || ! obj->hasProperty ("ok") || ! (bool) obj->getProperty ("ok"))
    {
        result.errorMessage = "Activation server response: "
                            + obj->getProperty ("error").toString();
        return result;
    }

    const auto returnedToken = obj->getProperty ("activationToken").toString();
    const auto returnedSlug  = obj->getProperty ("slug").toString();
    const auto returnedNonce = obj->getProperty ("nonce").toString();
    const auto returnedSeatCount = (int) obj->getProperty ("seatCount");
    const auto returnedSeatLimit = (int) obj->getProperty ("seatLimit");
    const auto returnedWithinLimit = (bool) obj->getProperty ("withinLimit");

    // Independently verify the token before trusting it — defense in
    // depth against a compromised/man-in-the-middle response. We're
    // running on Mike's customers' machines; if anything looks wrong
    // we'd rather fail closed.
    auto verified = mkc::license::asymmetric::validateActivationToken (returnedToken);
    if (! verified
     || verified->slug      != local->slug
     || verified->nonce     != local->nonce
     || verified->machineId != cachedMachineId)
    {
        result.errorMessage = "Activation token from server failed verification.";
        return result;
    }

    // Persist everything we need to skip the network call next launch.
    auto keyFile = getLicenseFile();
    keyFile.getParentDirectory().createDirectory();
    if (! keyFile.replaceWithText (enteredKey.trim())
     || ! getActivationTokenFile().replaceWithText (returnedToken))
    {
        result.errorMessage = "Couldn't write license / activation file.";
        return result;
    }
    // Best-effort seat snapshot — failure to write is non-fatal (the
    // plugin still runs licensed; the header just won't show seat info
    // on next launch). Format: "cnt|lim".
    (void) getActivationSeatsFile().replaceWithText (
        juce::String (returnedSeatCount) + "|" + juce::String (returnedSeatLimit));

    testerName      = local->slug;
    activationToken = returnedToken;
    licensed.store (true, std::memory_order_relaxed);
    seatCount.store (returnedSeatCount, std::memory_order_relaxed);
    seatLimit.store (returnedSeatLimit, std::memory_order_relaxed);

    result.ok          = true;
    result.slug        = returnedSlug;
    result.nonce       = returnedNonce;
    result.seatCount   = returnedSeatCount;
    result.seatLimit   = returnedSeatLimit;
    result.withinLimit = returnedWithinLimit;
    return result;
}

juce::AudioProcessorValueTreeState::ParameterLayout
LivestreamLevelerProcessor::createLayout()
{
    using FParam = juce::AudioParameterFloat;
    using BParam = juce::AudioParameterBool;

    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pInTrim, 1 }, "Input Trim",
        juce::NormalisableRange<float>(-24.0f, 24.0f, 0.1f), 0.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pTarget, 1 }, "Target LUFS",
        juce::NormalisableRange<float>(-32.0f, -8.0f, 0.1f), -14.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pSpeed, 1 }, "Speed",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 5.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pGate, 1 }, "Floor",
        juce::NormalisableRange<float>(-60.0f, -20.0f, 0.5f), -55.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pMaxGain, 1 }, "Max Boost",
        juce::NormalisableRange<float>(0.0f, 24.0f, 0.1f), 12.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pMaxCut, 1 }, "Max Cut",
        juce::NormalisableRange<float>(-48.0f, 0.0f, 0.1f), -24.0f));

    // AGC Range — single knob that replaces Max Boost + Max Cut. Magnitude
    // (0..10) scales the AGC's boost ceiling and cut floor in lockstep,
    // preserving the asymmetric ratio (boost is half the depth of cut, on
    // purpose: amplifying noise during quiet passages is worse than
    // ducking a loud one). At 10 the limits are 12 dB boost / 24 dB cut —
    // identical to the prior default. At 0 the AGC is frozen.
    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pAgcRange, 1 }, "Range",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 10.0f,
        juce::AudioParameterFloatAttributes()
            .withStringFromValueFunction ([] (float v, int) {
                return juce::String (v, 1);
            })));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pDepth, 1 }, "Pull",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 7.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pDialogBias, 1 }, "Dialog Bias",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 7.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pCeiling, 1 }, "True Peak",
        juce::NormalisableRange<float>(-6.0f, -0.5f, 0.05f), -1.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pOutTrim, 1 }, "Output Trim",
        juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));

    // Glue — one-knob broadcast comp between AGC and limiter. Knob reads
    // 0..10 (matches Speed / Pull / Dialog Bias visual scale); default
    // 3.0 ≈ 30% strength, conservative — ~0.5–1 dB avg GR on dense program,
    // transparent on sparse/voice. DSP normalizes to 0..1 internally.
    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pGlue, 1 }, "Vari Comp",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 5.0f,
        juce::AudioParameterFloatAttributes()
            .withStringFromValueFunction ([] (float v, int) {
                return juce::String (v, 1);
            })));

    // Vari Sat — asymmetric saturator after Glue, before the limiter. Adds
    // 2nd harmonic so program with sub content translates on phones /
    // laptops / car dashboards that can't reproduce the fundamental.
    // 0..10 scale matches the rest of the "intensity" knobs; default 3.0
    // = ~30% strength, transparent on voice. Param ID is "pop" for state
    // compat — display name carries the "Lo" prefix to make the bass-pop
    // intent explicit.
    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pPop, 1 }, "Vari Sat",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 3.0f,
        juce::AudioParameterFloatAttributes()
            .withStringFromValueFunction ([] (float v, int) {
                return juce::String (v, 1);
            })));

    layout.add (std::make_unique<BParam>(
        juce::ParameterID { pBypass, 1 }, "Bypass", false));

    // One-knob mode default ON for new instances — the design intent
    // is "boots up sounding great, customer adjusts Input Trim and
    // ships." Sophisticated users toggle DETAIL on to expose the rest.
    layout.add (std::make_unique<BParam>(
        juce::ParameterID { pOneKnobMode, 1 }, "One Knob Mode", true));

    // Vocal Rider mode — fast attack/release override + forced Dialog
    // comp coupling. Engaged via the editor's Rider pill; persisted
    // with the project so a saved session re-opens in the same state.
    layout.add (std::make_unique<BParam>(
        juce::ParameterID { pVocalRider, 1 }, "Vocal Rider", false));

    // Vari Comp mode override:
    //   0 = Auto    — leveler's dialog-bias signal drives the dbiasNorm lerp
    //   1 = Dialog  — force dialog endpoint regardless of detection
    //   2 = Music   — force music endpoint regardless of detection
    layout.add (std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { pVariMode, 1 }, "Vari Mode",
        juce::StringArray { "Auto", "Dialog", "Music" }, 0));

    // Master EQ — low · parametric mid · high. Each band: ±6 dB gain plus a
    // continuous, log-swept frequency. Low/high flip shelf↔peak; the mid has
    // a wide/narrow Q switch.
    const auto gainAttr = juce::AudioParameterFloatAttributes()
        .withStringFromValueFunction ([] (float v, int) {
            return juce::String (v, 1) + " dB";
        });

    // Frequency display: Hz below 1 kHz, kHz above, so a swept knob always
    // reads in sensible units.
    const auto freqAttr = juce::AudioParameterFloatAttributes()
        .withStringFromValueFunction ([] (float hz, int) {
            return hz < 1000.0f ? juce::String (juce::roundToInt (hz)) + " Hz"
                                : juce::String (hz / 1000.0f, hz < 10000.0f ? 2 : 1) + " kHz";
        });

    auto logFreqRange = [] (float lo, float hi)
    {
        juce::NormalisableRange<float> r (lo, hi, 0.0f, 1.0f);
        r.setSkewForCentre (std::sqrt (lo * hi));   // log taper across the sweep
        return r;
    };

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pEqLowGain, 1 }, "EQ Low",
        juce::NormalisableRange<float>(-6.0f, 6.0f, 0.1f), 0.0f, gainAttr));
    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pEqLowFreq, 1 }, "EQ Low Freq",
        logFreqRange (30.0f, 1000.0f), 80.0f, freqAttr));
    layout.add (std::make_unique<BParam>(
        juce::ParameterID { pEqLowMode, 1 }, "EQ Low Peak", false));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pEqMidGain, 1 }, "EQ Mid",
        juce::NormalisableRange<float>(-6.0f, 6.0f, 0.1f), 0.0f, gainAttr));
    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pEqMidFreq, 1 }, "EQ Mid Freq",
        logFreqRange (100.0f, 10000.0f), 400.0f, freqAttr));
    layout.add (std::make_unique<BParam>(
        juce::ParameterID { pEqMidQ, 1 }, "EQ Mid Narrow", false));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pEqHighGain, 1 }, "EQ High",
        juce::NormalisableRange<float>(-6.0f, 6.0f, 0.1f), 0.0f, gainAttr));
    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pEqHighFreq, 1 }, "EQ High Freq",
        logFreqRange (500.0f, 16000.0f), 8000.0f, freqAttr));
    layout.add (std::make_unique<BParam>(
        juce::ParameterID { pEqHighMode, 1 }, "EQ High Peak", false));

    return layout;
}

void LivestreamLevelerProcessor::prepareToPlay (double sampleRate, int blockSize)
{
    leveler.prepare (sampleRate, 2);
    eq     .prepare (sampleRate, 2);
    vari   .prepare (sampleRate, 2);
    variSat.prepare (sampleRate, 2);
    limiter.prepare (sampleRate, 2, blockSize);

    // Reset detector so a fresh playback session doesn't open with a
    // stale "quiet" baseline triggering a surge on first block.
    busCompLfState1     = 0.0f;
    busCompLfState2     = 0.0f;
    busCompLfBaselineDb = -50.0f;
    momentaryMeter     .prepare (sampleRate, 2, 0.4);
    shortTermMeter     .prepare (sampleRate, 2, 3.0);
    inputShortTermMeter.prepare (sampleRate, 2, 3.0);
    heldPeakDb = -100.0f;

    dryDelayLength = std::max (1, limiter.getLatencySamples());
    dryDelayBuf.setSize (2, dryDelayLength);
    dryDelayBuf.clear();
    dryDelayPos = 0;
    dryScratch.setSize (2, std::max (1, blockSize));
    dryScratch.clear();
    bypassRamp = 0.0f;   // start in dry/passthrough until the chain settles

    setLatencySamples (limiter.getLatencySamples());

    refreshBetaExpiration();
}

bool LivestreamLevelerProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet()  == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void LivestreamLevelerProcessor::processBlockBypassed (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    // Host-level bypass: keep the chain running internally so detectors stay
    // warm, then output the latency-matched dry passthrough.
    processInternal (buffer, true);
}

void LivestreamLevelerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const bool isBypassed = apvts.getRawParameterValue (pBypass)->load() > 0.5f;
    processInternal (buffer, isBypassed);
}

void LivestreamLevelerProcessor::processInternal (juce::AudioBuffer<float>& buffer, bool isBypassed)
{
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    if (numSamples == 0 || buffer.getNumChannels() < 2)
        return;

    // Reasons to revert to passthrough:
    //   - Beta build past its hardcoded expiration date.
    //   - Unlicensed AND past the 30-minute demo window (per-instance).
    // Licensed users skip both branches; unlicensed users get the full
    // chain for the first 30 minutes after the plugin was inserted so
    // they can hear what it does on real program before activating.
    if (betaExpired.load (std::memory_order_relaxed)
     || (! licensed.load (std::memory_order_relaxed) && isDemoExpired()))
    {
        if (dryScratch.getNumSamples() < numSamples)
            dryScratch.setSize (2, numSamples, false, false, true);

        for (int n = 0; n < numSamples; ++n)
        {
            for (int ch = 0; ch < 2; ++ch)
            {
                float* line = dryDelayBuf.getWritePointer (ch);
                const float in = buffer.getReadPointer (ch)[n];
                dryScratch.getWritePointer (ch)[n] = line[dryDelayPos];
                line[dryDelayPos] = in;
            }
            dryDelayPos = (dryDelayPos + 1) % dryDelayLength;
        }

        for (int ch = 0; ch < 2; ++ch)
            std::memcpy (buffer.getWritePointer (ch),
                         dryScratch.getReadPointer (ch),
                         sizeof (float) * (size_t) numSamples);

        levelerGrDb.store (0.0f, std::memory_order_relaxed);
        dialogBiasDb.store (0.0f, std::memory_order_relaxed);
        variGrDb   .store (0.0f, std::memory_order_relaxed);
        variSatLevel.store (0.0f, std::memory_order_relaxed);
        limiterGrDb.store (0.0f, std::memory_order_relaxed);
        gateActive .store (false, std::memory_order_relaxed);
        outputPeakDb.store (-100.0f, std::memory_order_relaxed);
        return;
    }

    // No reset on the bypass→active edge: the chain runs warm through bypass
    // (processBlockBypassed and the param-bypass branch both call this with
    // isBypassed=true), so the AGC's gain integrator is already converged on
    // the current audio at the moment of re-engage. Resetting drops gainDb to
    // 0 and forces the loop to re-attack from unity over hundreds of ms,
    // which is audible as the level falling a beat after the click.

    const float inTrim    = apvts.getRawParameterValue (pInTrim   )->load();
    const float target    = apvts.getRawParameterValue (pTarget   )->load();
    const float speed     = apvts.getRawParameterValue (pSpeed    )->load();
    const float gateLufs  = apvts.getRawParameterValue (pGate     )->load();
    const float agcRange  = apvts.getRawParameterValue (pAgcRange )->load();
    const float depth     = apvts.getRawParameterValue (pDepth    )->load();
    const float dialogBias = apvts.getRawParameterValue (pDialogBias)->load();
    const float ceiling   = apvts.getRawParameterValue (pCeiling  )->load();
    const float outTrim   = apvts.getRawParameterValue (pOutTrim  )->load();
    const float glueAmt   = apvts.getRawParameterValue (pGlue     )->load();
    const float variSatAmt = apvts.getRawParameterValue (pPop      )->load();
    const bool  vocalRider = apvts.getRawParameterValue (pVocalRider)->load() > 0.5f;

    constexpr float ln10over20 = 0.11512925465f;

    // Capture the dry input into a latency-matched delay line. We'll use this
    // as the bit-perfect passthrough during bypass and crossfade through it on
    // bypass-state changes.
    if (dryScratch.getNumSamples() < numSamples)
        dryScratch.setSize (2, numSamples, false, false, true);

    for (int n = 0; n < numSamples; ++n)
    {
        for (int ch = 0; ch < 2; ++ch)
        {
            float* line = dryDelayBuf.getWritePointer (ch);
            const float in = buffer.getReadPointer (ch)[n];
            dryScratch.getWritePointer (ch)[n] = line[dryDelayPos];
            line[dryDelayPos] = in;
        }
        dryDelayPos = (dryDelayPos + 1) % dryDelayLength;
    }

    // Input trim — a static gain to land the program in target's neighbourhood
    // before the AGC takes over fine-tuning. Applied to the live (wet) path
    // only; the dry passthrough is captured pre-trim above.
    if (std::abs (inTrim) > 1.0e-6f)
        buffer.applyGain (std::exp (ln10over20 * inTrim));

    // Input LUFS tap — post-trim, pre-AGC. Same point the AGC sees the
    // signal, so the IN half of the LUFS bar moves directly with the
    // Input Trim knob. Operator workflow: dial Trim until IN sits on
    // TRGT during music; the AGC then has almost no work to do.
    {
        const float* inMet[2] = { buffer.getReadPointer (0), buffer.getReadPointer (1) };
        inputShortTermMeter.process (inMet, numSamples);
    }

    // Speed 0..10 → exponential map of slow-loop attack/release.
    //   0  : program-brick    (5 s attack / 8 s release)
    //   10 : responsive       (200 ms attack / 700 ms release)
    // Release tightened relative to attack so a quiet dialog passage right
    // after a loud one climbs back up quickly without losing the smooth
    // pull-down on transients. Attack untouched.
    const float spd   = juce::jlimit (0.0f, 1.0f, speed * 0.1f);
    const float attMs = std::pow (10.0f, juce::jmap (spd, std::log10 (5000.0f), std::log10 (200.0f)));
    const float relMs = std::pow (10.0f, juce::jmap (spd, std::log10 (8000.0f), std::log10 (700.0f)));

    // Vocal Rider override: fixed fast attack/release, meaningfully
    // quicker than Speed=10 (200 ms / 700 ms). Sized for tracking a
    // live vocal phrase by phrase without pumping on consonants.
    constexpr float kRiderAttMs = 80.0f;
    constexpr float kRiderRelMs = 250.0f;
    const float effAttMs = vocalRider ? kRiderAttMs : attMs;
    const float effRelMs = vocalRider ? kRiderRelMs : relMs;

    mkc::dsp::AgcLoop::Params lp;
    lp.targetLufs = target;
    lp.attackMs   = effAttMs;
    lp.releaseMs  = effRelMs;
    // Range 0..10 → boost (×1.5 dB/unit, capped at 15) and cut (×2.4 dB/unit,
    // capped at 24). v0.4.2 raised the boost scaling from ×1.2 → ×1.5: with
    // v0.4's HF-presence-modulated dialog floor sitting at 3 LU offset on
    // intimate content (target − 3 = −18 LUFS at default target), a
    // legitimately quiet prayer at −39 LUFS PRE wants 14.7 dB of lift. The
    // old 12 dB ceiling clamped that. The cut side keeps the steeper slope
    // — noise-floor-safety bias still applies; we just unblocked the boost.
    lp.maxBoostDb = agcRange * 1.5f;
    lp.maxCutDb   = agcRange * 2.4f;
    lp.gateLufs   = gateLufs;
    // Pull 0..10 → depth 0.0..1.0 (linear). Knob displays "8.0 (80%)" at
    // default, which matches a literal depth of 0.80. Internal param ID
    // remains "depth" for state compatibility with older presets.
    lp.depth      = juce::jlimit (0.0f, 1.0f, depth * 0.1f);
    lp.dialogBias = dialogBias;           // 0..10 LU offset directly (= max bias amount)
    leveler.setParams (lp);

    // Knob is 0..10 to match the rest of the UI's "intensity" knobs; the
    // comp itself takes 0..1. Single Vari Comp instance — DBIAS modulates
    // detector parameters between music and dialog endpoints rather than
    // crossfading two separate comps (v0.6 tandem architecture). vari.setParams
    // is called below once dbiasNorm is computed.
    const float busCompAmt01 = juce::jlimit (0.0f, 1.0f, glueAmt * 0.1f);

    // Vari Sat params built here, but setParams is called below once
    // variDialogMixState is computed — the saturator now lerps drive
    // along the same dbiasNorm axis the Vari Comp uses, so its
    // configuration depends on a value we don't have yet at this point.
    mkc::dsp::VariSaturator::Params pp;
    pp.amount     = juce::jlimit (0.0f, 1.0f, variSatAmt * 0.1f);
    pp.targetLufs = target;   // saturation drive scales inversely with target
                              // so relative shaping stays consistent across
                              // LUFS targets (no extra distortion at hot targets)

    mkc::dsp::TruePeakLimiter::Params tpl;
    tpl.ceilingDb   = ceiling;
    tpl.releaseMs   = 60.0f;
    tpl.lookaheadMs = 1.0f;
    limiter.setParams (tpl);

    float* io[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };

    // Long-term loudness AGC drives toward the LUFS target. Dialog Bias inside
    // the AGC lowers the effective target on high-crest content (voice) so the
    // pastor doesn't perceptually punch above the band at the same LUFS.
    const float lvlGr = leveler.process (io, numSamples);
    levelerGrDb.store (lvlGr, std::memory_order_relaxed);
    dialogBiasDb.store (leveler.getLastBiasDb(), std::memory_order_relaxed);
    gateActive .store (leveler.isGated(),       std::memory_order_relaxed);

    // Vari Comp (v0.7.2) — single-path dual-detector compressor with
    // vari-mu-style RMS release evolution and DBIAS-modulated detector
    // parameters. The two-instance crossfade architecture (v0.6 "tandem")
    // is gone. dbiasNorm (0..1) lerps a set of detector params between a
    // music endpoint and a dialog endpoint inside the comp; same value
    // drives the editor's knob colour.
    //
    // dbiasNorm sources:
    //   Auto    : leveler bias / dbiasFullScale (5 dB), clamped 0..1
    //   Dialog  : forced 1.0
    //   Music   : forced 0.0
    // Ramp times: 300 ms engaging dialog, 150 ms releasing back to music.
    //
    // LF surge override: forces dbiasNorm = 0.0 (music endpoint) with a
    // 10 ms snap ramp when a kick/sub-driven walk-on lands during a
    // dialog section — the corporate-gig "presenter, then hard walk-on"
    // safety net. Active in all Vari Mode pill settings.
    //
    // Three-gate surge condition:
    //   1) LF peak ≥ 12 dB above its slow baseline (it's a transient)
    //   2) LF peak ≥ −15 dBFS absolute (it's loud)
    //   3) LF/wideband peak ratio ≥ 0.35 (it's LF-dominant, i.e. kick-
    //      like rather than voice-like)
    //
    // Gate 3 is the harmonicity weight. Voice is broadband with formants
    // — its LF/wideband peak ratio sits at ~0.05–0.2 even on loud
    // syllables. A walk-on kick is LF-dominant — ratio sits at ~0.5–0.9.
    // 0.35 is comfortably between the two distributions.
    //
    // Detector filter: 2-pole LPF cascade at 60 Hz (12 dB/oct), steep
    // enough to reject male voice fundamentals (85-180 Hz) by 5-18 dB
    // while passing kick fundamentals (50-80 Hz) cleanly.
    const double srForRamp = getSampleRate();
    const float lfCoef = (srForRamp > 0.0)
        ? (float) (1.0 - std::exp (-2.0 * M_PI * 60.0 / srForRamp))
        : 0.01f;

    float lfPeakLin     = 0.0f;
    float widebandPeakLin = 0.0f;
    for (int n = 0; n < numSamples; ++n)
    {
        const float mid = 0.5f * (buffer.getReadPointer (0)[n]
                                + buffer.getReadPointer (1)[n]);
        const float midAbs = std::abs (mid);
        if (midAbs > widebandPeakLin) widebandPeakLin = midAbs;

        // 2-pole LPF cascade
        busCompLfState1 += lfCoef * (mid - busCompLfState1);
        busCompLfState2 += lfCoef * (busCompLfState1 - busCompLfState2);
        const float ax = std::abs (busCompLfState2);
        if (ax > lfPeakLin) lfPeakLin = ax;
    }
    const float lfPeakDb = 20.0f * std::log10 (std::max (lfPeakLin, 1.0e-12f));

    // 1.5 s EMA of LP block peak — short enough to follow program changes,
    // long enough that a single LF hit can stand out by 6+ dB.
    const float blockSec = (srForRamp > 0.0)
        ? (float) (numSamples / srForRamp)
        : 0.001f;
    const float baselineAlpha = 1.0f - std::exp (-blockSec / 1.5f);
    busCompLfBaselineDb += baselineAlpha * (lfPeakDb - busCompLfBaselineDb);

    const float lfEnergy   = lfPeakLin       * lfPeakLin;
    const float totalEnergy = widebandPeakLin * widebandPeakLin;
    const float lfRatio = lfEnergy / std::max (totalEnergy, 1.0e-12f);

    const bool transientSurge = (lfPeakDb - busCompLfBaselineDb) > 12.0f
                             && lfPeakDb > -15.0f
                             && lfRatio > 0.35f;

    // dbiasNorm — the single normalized value driving all DBIAS-modulated
    // detector parameters inside Vari Comp. Ramped per block at 10 ms
    // (surge), 300 ms (engaging dialog), or 150 ms (releasing to music).
    constexpr float dbiasFullScale = 5.0f;   // leveler bias of 5 dB → full dialog endpoint
    // Vocal Rider couples comp mode to Dialog regardless of the user's
    // tandemMode parameter. The param itself is left alone so toggling
    // Rider off snaps the comp back to whatever the user picked.
    const int variModeChoice = vocalRider
        ? 1
        : (int) apvts.getRawParameterValue (pVariMode)->load();

    float dbiasNormTarget;
    if      (variModeChoice == 1) dbiasNormTarget = 1.0f;                              // forced Dialog
    else if (variModeChoice == 2) dbiasNormTarget = 0.0f;                              // forced Music
    else                          dbiasNormTarget = juce::jlimit (0.0f, 1.0f,          // Auto
                                                     leveler.getLastBiasDb() / dbiasFullScale);
    if (transientSurge) dbiasNormTarget = 0.0f;                                        // surge override

    const float rampSec = transientSurge                            ? 0.010f
                        : (dbiasNormTarget > variDialogMixState)    ? 0.300f
                        : 0.150f;
    const float blockSec_ramp = (srForRamp > 0.0)
        ? (float) (numSamples / srForRamp)
        : 0.001f;
    const float rampStep = blockSec_ramp / std::max (rampSec, 1.0e-3f);
    const float dmDelta = dbiasNormTarget - variDialogMixState;
    if      (dmDelta >  rampStep) variDialogMixState += rampStep;
    else if (dmDelta < -rampStep) variDialogMixState -= rampStep;
    else                          variDialogMixState  = dbiasNormTarget;

    // Master EQ — low shelf · parametric mid · high shelf. Sits after the
    // AGC and the surge/dialog analysis above, before Vari Comp, so tone
    // moves feed the comp/sat/limiter (EQ-into-dynamics order) without
    // coloring the loudness detector or the kick-walk-on safety net. Zero
    // latency, so the bypass dry-delay alignment is unaffected.
    mkc::dsp::EqMaster::Params eqp;
    eqp.lowGainDb   = apvts.getRawParameterValue (pEqLowGain )->load();
    eqp.midGainDb   = apvts.getRawParameterValue (pEqMidGain )->load();
    eqp.highGainDb  = apvts.getRawParameterValue (pEqHighGain)->load();
    eqp.lowFreqHz   = apvts.getRawParameterValue (pEqLowFreq )->load();
    eqp.midFreqHz   = apvts.getRawParameterValue (pEqMidFreq )->load();
    eqp.highFreqHz  = apvts.getRawParameterValue (pEqHighFreq)->load();
    eqp.lowPeak     = apvts.getRawParameterValue (pEqLowMode )->load() > 0.5f;
    eqp.highPeak    = apvts.getRawParameterValue (pEqHighMode)->load() > 0.5f;
    eqp.midNarrow   = apvts.getRawParameterValue (pEqMidQ    )->load() > 0.5f;
    eq.setParams (eqp);
    eq.process (io, numSamples);

    // Configure and run the Vari Comp.
    mkc::dsp::VariComp::Params tp;
    tp.amount     = busCompAmt01;
    tp.dbiasNorm  = variDialogMixState;
    tp.targetLufs = target;
    vari.setParams (tp);

    const float variGr = vari.process (io, numSamples);
    variGrDb.store (variGr, std::memory_order_relaxed);
    variDialogMix.store (variDialogMixState, std::memory_order_relaxed);

    // Vari Sat — the saturation side of the vari-mu story Vari Comp owns the
    // dynamics side of. Asymmetric tube-style 2nd-harmonic generator after
    // the comp; perceived bass survives translation to small speakers. The
    // downstream limiter catches any sample-level overshoot, so this stage
    // doesn't need its own peak ceiling. dbiasNorm rides the same lerp
    // the comp uses (variDialogMixState), so the saturator gradually
    // backs off as program content shifts toward dialog.
    pp.dbiasNorm = variDialogMixState;
    variSat.setParams (pp);
    variSat.process (io, numSamples);
    variSatLevel.store (variSat.getSatLevel(), std::memory_order_relaxed);

    // Output trim before the brickwall so the user can pull headroom.
    if (std::abs (outTrim) > 1.0e-6f)
        buffer.applyGain (std::exp (ln10over20 * outTrim));

    // True-peak brickwall.
    const float limGr = limiter.process (buffer);
    limiterGrDb.store (limGr, std::memory_order_relaxed);

    // Crossfade between the wet chain output and the latency-matched dry copy
    // based on the smoothed bypass state. 50 ms ramp prevents pops on toggle.
    {
        const double srNow = getSampleRate();
        const float rampStep = (srNow > 0.0)
            ? (float) (1.0 / (srNow * 0.050))
            : 0.001f;
        const float target = isBypassed ? 0.0f : 1.0f;

        for (int n = 0; n < numSamples; ++n)
        {
            const float delta = target - bypassRamp;
            if      (delta >  rampStep) bypassRamp += rampStep;
            else if (delta < -rampStep) bypassRamp -= rampStep;
            else                        bypassRamp  = target;

            const float w = bypassRamp;
            const float d = 1.0f - w;
            for (int ch = 0; ch < 2; ++ch)
            {
                const float wet = buffer.getReadPointer (ch)[n];
                const float dry = dryScratch.getReadPointer (ch)[n];
                buffer.getWritePointer (ch)[n] = wet * w + dry * d;
            }
        }
    }

    // Post-everything peak (sample peak — close enough for display).
    float peak = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
    {
        const float* p = buffer.getReadPointer (ch);
        for (int n = 0; n < numSamples; ++n)
            if (std::abs (p[n]) > peak) peak = std::abs (p[n]);
    }
    const float peakDb = (peak > 1.0e-6f) ? 20.0f * std::log10 (peak) : -100.0f;

    // Slow-decay hold so the readout is stable enough to read at a glance.
    // 1 dB/sec release, instant attack on a higher peak.
    const double sr = getSampleRate();
    if (sr > 0.0)
    {
        const float decayDb = 1.0f * (float) ((double) numSamples / sr);
        heldPeakDb -= decayDb;
        if (heldPeakDb < -100.0f) heldPeakDb = -100.0f;
        if (peakDb > heldPeakDb)  heldPeakDb = peakDb;
    }
    outputPeakDb.store (heldPeakDb, std::memory_order_relaxed);

    const float* metIn[2] = { buffer.getReadPointer (0), buffer.getReadPointer (1) };
    momentaryMeter.process (metIn, numSamples);
    shortTermMeter.process (metIn, numSamples);
}

void LivestreamLevelerProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    if (auto xml = std::unique_ptr<juce::XmlElement> (state.createXml()))
        copyXmlToBinary (*xml, destData);
}

void LivestreamLevelerProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = std::unique_ptr<juce::XmlElement> (getXmlFromBinary (data, sizeInBytes)))
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

juce::AudioProcessorEditor* LivestreamLevelerProcessor::createEditor()
{
    return new LivestreamLevelerEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new LivestreamLevelerProcessor();
}
