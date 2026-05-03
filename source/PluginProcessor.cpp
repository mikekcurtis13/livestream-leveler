#include "PluginProcessor.h"
#include "PluginEditor.h"

namespace
{
    constexpr auto pInTrim     = "inTrim";
    constexpr auto pTarget     = "target";
    constexpr auto pSpeed      = "speed";
    constexpr auto pGate       = "gate";
    constexpr auto pMaxGain    = "maxGain";   // legacy: kept in APVTS for state compat; superseded by agcRange
    constexpr auto pMaxCut     = "maxCut";    // legacy: kept in APVTS for state compat; superseded by agcRange
    constexpr auto pAgcRange   = "agcRange";  // single bipolar-magnitude replacement for the two above
    constexpr auto pDepth      = "depth";     // displayed as "Pressure" — id kept for state compat
    constexpr auto pDialogBias = "voiceBias";  // displayed as "Dialog Bias" in v0.3+; id kept for state compat
    constexpr auto pCeiling    = "ceiling";
    constexpr auto pOutTrim    = "outTrim";   // legacy: kept in APVTS for state compat; no UI
    constexpr auto pGlue       = "glue";
    constexpr auto pPop        = "pop";
    constexpr auto pBypass     = "bypass";
}

StreamLevelerProcessor::StreamLevelerProcessor()
    : AudioProcessor (BusesProperties()
        .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
        .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "params", createLayout())
{
    refreshBetaExpiration();

    // License is machine-global, not per-project — held in
    // ~/Library/Application Support/StreamLeveler/license.key. If the file
    // is missing or invalid, the editor's overlay prompts for a key.
    if (const auto stored = getLicenseFile().loadFileAsString().trim();
        stored.isNotEmpty())
    {
        if (auto slug = mkc::license::validate (stored))
        {
            testerName = *slug;
            licensed.store (true, std::memory_order_relaxed);
        }
    }
}

juce::File StreamLevelerProcessor::getLicenseFile()
{
    // userApplicationDataDirectory is ~/Library on macOS; the conventional
    // per-app folder lives under "Application Support".
    auto base = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_MAC
    base = base.getChildFile ("Application Support");
   #endif
    return base.getChildFile ("StreamLeveler").getChildFile ("license.key");
}

juce::String StreamLevelerProcessor::getTesterName() const
{
    // Snapshot a stable copy. Caller is on the message thread (editor).
    return testerName;
}

bool StreamLevelerProcessor::tryActivate (const juce::String& enteredKey)
{
    auto slug = mkc::license::validate (enteredKey);
    if (! slug)
        return false;

    auto f = getLicenseFile();
    f.getParentDirectory().createDirectory();
    if (! f.replaceWithText (enteredKey.trim()))
        return false;

    testerName = *slug;
    licensed.store (true, std::memory_order_relaxed);
    return true;
}

juce::AudioProcessorValueTreeState::ParameterLayout
StreamLevelerProcessor::createLayout()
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
        juce::ParameterID { pGate, 1 }, "Gate",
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
        juce::ParameterID { pDepth, 1 }, "Adherence",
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
    // 0..10 (matches Speed / Adherence / Dialog Bias visual scale); default
    // 3.0 ≈ 30% strength, conservative — ~0.5–1 dB avg GR on dense program,
    // transparent on sparse/voice. DSP normalizes to 0..1 internally.
    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pGlue, 1 }, "Glue",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 3.0f,
        juce::AudioParameterFloatAttributes()
            .withStringFromValueFunction ([] (float v, int) {
                return juce::String (v, 1);
            })));

    // Lo Pop — asymmetric saturator after Glue, before the limiter. Adds
    // 2nd harmonic so program with sub content translates on phones /
    // laptops / car dashboards that can't reproduce the fundamental.
    // 0..10 scale matches the rest of the "intensity" knobs; default 3.0
    // = ~30% strength, transparent on voice. Param ID is "pop" for state
    // compat — display name carries the "Lo" prefix to make the bass-pop
    // intent explicit.
    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pPop, 1 }, "Lo Pop",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 3.0f,
        juce::AudioParameterFloatAttributes()
            .withStringFromValueFunction ([] (float v, int) {
                return juce::String (v, 1);
            })));

    layout.add (std::make_unique<BParam>(
        juce::ParameterID { pBypass, 1 }, "Bypass", false));

    return layout;
}

void StreamLevelerProcessor::prepareToPlay (double sampleRate, int blockSize)
{
    leveler.prepare (sampleRate, 2);
    glue   .prepare (sampleRate, 2);
    pop    .prepare (sampleRate, 2);
    limiter .prepare (sampleRate, 2, blockSize);
    momentaryMeter.prepare (sampleRate, 2, 0.4);
    shortTermMeter.prepare (sampleRate, 2, 3.0);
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

bool StreamLevelerProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet()  == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void StreamLevelerProcessor::processBlockBypassed (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    // Host-level bypass: keep the chain running internally so detectors stay
    // warm, then output the latency-matched dry passthrough.
    processInternal (buffer, true);
}

void StreamLevelerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const bool isBypassed = apvts.getRawParameterValue (pBypass)->load() > 0.5f;
    processInternal (buffer, isBypassed);
}

void StreamLevelerProcessor::processInternal (juce::AudioBuffer<float>& buffer, bool isBypassed)
{
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    if (numSamples == 0 || buffer.getNumChannels() < 2)
        return;

    // Beta expired or not yet activated: route the latency-matched dry to
    // the output and bail. Detectors stay cold; the editor draws the
    // appropriate overlay on top.
    if (betaExpired.load (std::memory_order_relaxed)
     || ! licensed   .load (std::memory_order_relaxed))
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
        glueGrDb   .store (0.0f, std::memory_order_relaxed);
        limiterGrDb.store (0.0f, std::memory_order_relaxed);
        gateActive .store (false, std::memory_order_relaxed);
        outputPeakDb.store (-100.0f, std::memory_order_relaxed);
        return;
    }

    // Bypass→active edge detection. When we were fully bypassed (output = dry)
    // and the user toggles the plugin in, reset the AGC's gain integrator so
    // the chain starts from unity instead of slamming a stale gain onto fresh
    // audio. The crossfade then handles the rest of the smoothing.
    if (! isBypassed && bypassRamp < 0.05f)
    {
        leveler.reset();
        glue   .reset();
        pop    .reset();
    }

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
    const float popAmt    = apvts.getRawParameterValue (pPop      )->load();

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

    // Speed 0..10 → exponential map of slow-loop attack/release.
    //   0  : program-brick    (5 s attack / 8 s release)
    //   10 : responsive       (200 ms attack / 700 ms release)
    // Release tightened relative to attack so a quiet dialog passage right
    // after a loud one climbs back up quickly without losing the smooth
    // pull-down on transients. Attack untouched.
    const float spd   = juce::jlimit (0.0f, 1.0f, speed * 0.1f);
    const float attMs = std::pow (10.0f, juce::jmap (spd, std::log10 (5000.0f), std::log10 (200.0f)));
    const float relMs = std::pow (10.0f, juce::jmap (spd, std::log10 (8000.0f), std::log10 (700.0f)));

    mkc::dsp::AgcLoop::Params lp;
    lp.targetLufs = target;
    lp.attackMs   = attMs;
    lp.releaseMs  = relMs;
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
    // Adherence 0..10 → depth 0.0..1.0 (linear). Knob displays "8.0 (80%)" at
    // default, which matches a literal depth of 0.80.
    lp.depth      = juce::jlimit (0.0f, 1.0f, depth * 0.1f);
    lp.dialogBias = dialogBias;           // 0..10 LU offset directly (= max bias amount)
    leveler.setParams (lp);

    // Knob is 0..10 to match the rest of the UI's "intensity" knobs; the
    // comp itself takes 0..1.
    mkc::dsp::GlueCompressor::Params gp;
    gp.amount = juce::jlimit (0.0f, 1.0f, glueAmt * 0.1f);
    glue.setParams (gp);

    mkc::dsp::PopSaturator::Params pp;
    pp.amount = juce::jlimit (0.0f, 1.0f, popAmt * 0.1f);
    pop.setParams (pp);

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

    // Broadcast-glue compressor between AGC and limiter. 90 Hz HPF on its
    // detector so kick/bass don't drive the comp; auto-makeup keeps output
    // loudness aligned with the AGC's LUFS target across the knob's range.
    const float glueGr = glue.process (io, numSamples);
    glueGrDb.store (glueGr, std::memory_order_relaxed);

    // Asymmetric saturator after Glue: adds 2nd harmonic so the perceived
    // bass survives translation to small speakers. The downstream limiter
    // catches any sample-level overshoot, so this stage doesn't need its
    // own peak ceiling.
    pop.process (io, numSamples);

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

void StreamLevelerProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    if (auto xml = std::unique_ptr<juce::XmlElement> (state.createXml()))
        copyXmlToBinary (*xml, destData);
}

void StreamLevelerProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = std::unique_ptr<juce::XmlElement> (getXmlFromBinary (data, sizeInBytes)))
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

juce::AudioProcessorEditor* StreamLevelerProcessor::createEditor()
{
    return new StreamLevelerEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new StreamLevelerProcessor();
}
