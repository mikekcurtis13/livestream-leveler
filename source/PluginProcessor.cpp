#include "PluginProcessor.h"
#include "OscBridge.h"
#include "dsp/DspSafety.h"
#include "TruePeakCeilings.h"

#ifndef STREAM_LEVELER_ENABLE_LICENSING
 #define STREAM_LEVELER_ENABLE_LICENSING 0
#endif

#if STREAM_LEVELER_ENABLE_LICENSING
 #include "ActivationConfig.h"
#endif

#ifndef STREAM_LEVELER_PROCESSOR_TEST
 #define STREAM_LEVELER_PROCESSOR_TEST 0
#endif

#if ! STREAM_LEVELER_PROCESSOR_TEST
 #include "PluginEditor.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstring>

#include <juce_core/juce_core.h>

namespace
{
    constexpr auto pInTrim     = "inTrim";
    constexpr auto pTarget     = "target";
    constexpr auto pSpeed      = "speed";
    constexpr auto pFloor      = "floor";
    constexpr auto pAgcRange   = "agcRange";
    constexpr auto pPull       = "pull";
    constexpr auto pVoiceBias  = "voiceBias";
    constexpr auto pTruePeak   = "truePeak";
    constexpr auto pOutTrim    = "outTrim";   // no UI; reserved output trim stage
    constexpr auto pVariComp   = "variComp";
    constexpr auto pVariMode   = "variMode";  // 0 = Auto, 1 = Dialog, 2 = Music
    constexpr auto pVariSat    = "variSat";
    constexpr auto pBypass     = "bypass";
    constexpr int  kMaxStateBytes = 64 * 1024;
    // Content mode — pins the voice/music scenario so operators don't
    // have to reason about Voice Bias on a voice-only or music-only
    // stream. 0 = Mixed (bias knob live), 1 = Voice Only, 2 = Music Only.
    constexpr auto pContentMode = "contentMode";
    // Limiter mode — internal, persisted, read only in prepareToPlay.
    // 0 = Zero Latency (0 samples), 1 = True Peak (default, oversampled brickwall).
    constexpr auto pLimiterMode = "limiterMode";

    // User-preset files hold the getStateInformation binary blob verbatim.
    constexpr auto kPresetExtension = ".slvp";

   #if STREAM_LEVELER_PROCESSOR_TEST
    juce::File userPresetDirForTest;
   #endif

    float readParamValue (const juce::RangedAudioParameter* param,
                          float fallback,
                          float minValue,
                          float maxValue) noexcept
    {
        if (param == nullptr)
            return fallback;

        const float value = param->convertFrom0to1 (param->getValue());
        if (std::isfinite (value))
            return juce::jlimit (minValue, maxValue, value);

        return fallback;
    }

    // Pointer-taking overloads for the audio path. The processor caches the
    // parameter pointers once (see cacheAudioParamPointers) so reading a
    // value mid-block never constructs a juce::String or hits the APVTS map.
    bool readBoolParam (const juce::RangedAudioParameter* param,
                        bool fallback) noexcept
    {
        return readParamValue (param, fallback ? 1.0f : 0.0f, 0.0f, 1.0f) > 0.5f;
    }

    int readChoiceParam (const juce::RangedAudioParameter* param,
                         int fallback,
                         int maxChoice) noexcept
    {
        const float value = readParamValue (param, (float) fallback, 0.0f, (float) maxChoice);
        return juce::jlimit (0, maxChoice, (int) std::lround (value));
    }

    bool sanitizeRestoredState (juce::ValueTree& state,
                                LivestreamLevelerProcessor& proc)
    {
        if (! state.isValid() || state.getType() != proc.apvts.state.getType())
            return false;

        bool hasKnownParameter = false;

        for (int i = 0; i < state.getNumChildren(); ++i)
        {
            auto child = state.getChild (i);
            if (! child.hasType ("PARAM"))
                continue;

            auto* param = proc.findParameter (child.getProperty ("id").toString());
            if (param == nullptr)
                continue;

            hasKnownParameter = true;

            const auto range = param->getNormalisableRange();
            const float fallback = range.convertFrom0to1 (param->getDefaultValue());
            float value = child.hasProperty ("value")
                ? (float) (double) child.getProperty ("value")
                : fallback;

            if (! std::isfinite (value))
                value = fallback;

            value = range.snapToLegalValue (juce::jlimit (range.start, range.end, value));

            if (! std::isfinite (value))
                value = fallback;

            child.setProperty ("value", value, nullptr);
        }

        return hasKnownParameter;
    }

    void sanitizeUnsafeSamples (juce::AudioBuffer<float>& buffer, int numSamples) noexcept
    {
        const int channels = buffer.getNumChannels();
        for (int ch = 0; ch < channels; ++ch)
        {
            float* p = buffer.getWritePointer (ch);
            for (int n = 0; n < numSamples; ++n)
                p[n] = mkc::dsp::sanitizeAudioSample (p[n]);
        }
    }

#if ! STREAM_LEVELER_PROCESSOR_TEST
    mkc::trial::State readTrialStateFromDisk()
    {
        const auto file = LivestreamLevelerProcessor::getTrialStateFile();
        const auto text = file.loadFileAsString();
        auto s = mkc::trial::parse (text);
        if (text.trim().isEmpty()
            && file.getSiblingFile ("trial.started").existsAsFile())
            s.tampered = true;
        return s;
    }
#endif
}

#if STREAM_LEVELER_ENABLE_LICENSING
// Owned network-activation worker. The MKCL- POST, token verification, and
// license-file writes run here, off the message thread. The processor OWNS it
// (not juce::Thread::launch, which is detached and unjoinable): a detached
// worker blocked in the request could resume executing in unmapped code after
// the host unloaded the plugin binary, crashing the host. cancelAndJoin()
// aborts the in-flight request via WebInputStream::cancel() so teardown waits
// milliseconds, not the full 10 s connection timeout.
class LivestreamLevelerProcessor::ActivationWorker final : public juce::Thread
{
public:
    ActivationWorker (LivestreamLevelerProcessor& ownerIn,
                      juce::String keyIn, juce::String machineIdIn,
                      juce::String slugIn, juce::String nonceIn,
                      uint32_t epochIn,
                      std::function<void (const ActivationResult&)> uiCompletionIn)
        : juce::Thread ("LL Activation"),
          owner (ownerIn),
          ownerRef (&ownerIn),
          key (std::move (keyIn)), machineId (std::move (machineIdIn)),
          slug (std::move (slugIn)), nonce (std::move (nonceIn)),
          epoch (epochIn),
          uiCompletion (std::move (uiCompletionIn))
    {
    }

    // True only while this worker is the current activation generation
    // and has not been cancelled. performNetworkActivation checks this
    // immediately before writing license files, and run() checks it
    // before committing, so a worker parked after a timed-out cancel
    // (see abandonedActivationWorkers) can never overwrite the license
    // state of the activation/deactivation that replaced it.
    bool isCurrent()
    {
        return ! threadShouldExit()
            && owner.activationEpoch.load (std::memory_order_relaxed) == epoch;
    }

    ~ActivationWorker() override { cancelAndJoin (-1); }

    // Abort any in-flight request and wait for the thread. Idempotent.
    // Returns true if the thread is gone (safe to destroy). False means the
    // wait timed out — do not delete this object. Uses waitForThreadToExit
    // (non-killing): stopThread would killThread() on timeout, which can
    // destroy a worker mid-request instead of leaving it joinable.
    bool cancelAndJoin (int timeoutMs = 3000)
    {
        signalThreadShouldExit();
        {
            const juce::ScopedLock sl (streamLock);
            if (activeStream != nullptr)
                activeStream->cancel();
        }
        return waitForThreadToExit (timeoutMs);
    }

    // performNetworkActivation publishes the stream it is about to block on so
    // cancelAndJoin() can abort it from another thread; it clears it (under the
    // same lock) before the stream leaves scope, so cancel() only ever runs on
    // a live object.
    void setActiveStream (juce::WebInputStream* s)
    {
        const juce::ScopedLock sl (streamLock);
        activeStream = s;
    }

    // Publish-or-abort under the stream lock. cancelAndJoin() signals exit
    // before it takes this same lock, so a worker cancelled between creation
    // and here is guaranteed to observe threadShouldExit() and skip the
    // blocking connect entirely — it can never start a request after cancel.
    bool publishActiveStream (juce::WebInputStream* s)
    {
        const juce::ScopedLock sl (streamLock);
        if (threadShouldExit())
            return false;
        activeStream = s;
        return true;
    }

    void run() override
    {
        const auto result = performNetworkActivation (key, machineId, slug, nonce, *this);

        // Deliver on the message thread. The processor commit is guarded by a
        // WeakReference (NOT the editor's SafePointer): a successful, disk-
        // persisted activation must still license the running instance even if
        // the editor was closed during the round-trip. The UI completion keeps
        // its own SafePointer guard for the editor.
        //
        // Cancel can land after performNetworkActivation already wrote
        // license.key + activation.token (teardown only — a superseding
        // activate/deactivate bumps activationEpoch and the write-side
        // isCurrent() check in performNetworkActivation stops a stale
        // worker before it touches disk). Still commit in-memory license
        // when result.ok so this session matches disk; drop the UI
        // completion — the canceller owns the next UI state.
        // ownerRef (built in the constructor) no-ops if the processor is gone.
        const bool cancelled = threadShouldExit();
        auto ui = cancelled ? nullptr : uiCompletion;
        if (cancelled && ! result.ok)
            return;

        // No epoch check on this commit: the write-side fences already
        // stop a superseded worker from touching disk, so an ok result
        // here means THIS generation persisted the license. Committing
        // it keeps the session matching disk even if a newer attempt
        // then fails; the newer operation's own commit lands after
        // this one (message-queue order) and has the final say.
        juce::MessageManager::callAsync ([ownerRef = ownerRef, ui, result]
        {
            if (auto* p = ownerRef.get())
                p->applyActivationResult (result);
            if (ui != nullptr)
                ui (result);
        });
    }

private:
    LivestreamLevelerProcessor& owner;
    // Built in the constructor, on the message thread: WeakReference's
    // master lazily allocates its shared pointer without a lock, so the
    // first one must not be created on this worker thread.
    juce::WeakReference<LivestreamLevelerProcessor> ownerRef;
    juce::String key, machineId, slug, nonce;
    uint32_t epoch;
    std::function<void (const ActivationResult&)> uiCompletion;

    juce::CriticalSection streamLock;
    juce::WebInputStream* activeStream = nullptr;   // guarded by streamLock

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ActivationWorker)
};

// Owned network-deactivation worker. POSTs /deactivate, then wipes local
// license files on success. Same ownership/cancel story as ActivationWorker.
class LivestreamLevelerProcessor::DeactivationWorker final : public juce::Thread
{
public:
    DeactivationWorker (LivestreamLevelerProcessor& ownerIn,
                        juce::String keyIn, juce::String machineIdIn,
                        uint32_t epochIn,
                        std::function<void (const DeactivationResult&)> uiCompletionIn)
        : juce::Thread ("LL Deactivation"),
          owner (ownerIn),
          ownerRef (&ownerIn),
          key (std::move (keyIn)), machineId (std::move (machineIdIn)),
          epoch (epochIn),
          uiCompletion (std::move (uiCompletionIn))
    {
    }

    ~DeactivationWorker() override { cancelAndJoin (-1); }

    bool cancelAndJoin (int timeoutMs = 3000)
    {
        signalThreadShouldExit();
        {
            const juce::ScopedLock sl (streamLock);
            if (activeStream != nullptr)
                activeStream->cancel();
        }
        return waitForThreadToExit (timeoutMs);
    }

    void setActiveStream (juce::WebInputStream* s)
    {
        const juce::ScopedLock sl (streamLock);
        activeStream = s;
    }

    // See ActivationWorker::publishActiveStream — same publish-or-abort guard.
    bool publishActiveStream (juce::WebInputStream* s)
    {
        const juce::ScopedLock sl (streamLock);
        if (threadShouldExit())
            return false;
        activeStream = s;
        return true;
    }

    // True only while this worker is the current deactivation
    // generation and has not been cancelled. performNetworkDeactivation
    // checks this immediately before deleting license files, so a
    // worker parked after a timed-out cancel can never wipe the files
    // of a newer activation that replaced it.
    bool isCurrent()
    {
        return ! threadShouldExit()
            && owner.deactivationEpoch.load (std::memory_order_relaxed) == epoch;
    }

    void run() override
    {
        const auto result = performNetworkDeactivation (key, machineId, *this);

        const bool cancelled = threadShouldExit();
        auto ui = cancelled ? nullptr : uiCompletion;
        const auto epochCapture = epoch;
        // Hop to the message thread to clear busy / commit. Stale workers
        // (cancelled or replaced — epoch bumped) no-op so they can't
        // clobber a newer deactivate or an activate that followed.
        juce::MessageManager::callAsync ([ownerRef = ownerRef, ui, result, cancelled, epochCapture]
        {
            if (auto* p = ownerRef.get())
            {
                if (p->deactivationEpoch.load (std::memory_order_relaxed) != epochCapture)
                    return;
                p->deactivationBusy.store (false, std::memory_order_relaxed);
                if (result.ok)
                    p->applyDeactivationResult (result);
            }
            if (! cancelled && ui != nullptr)
                ui (result);
        });
    }

private:
    LivestreamLevelerProcessor& owner;
    juce::WeakReference<LivestreamLevelerProcessor> ownerRef;   // see ActivationWorker
    juce::String key, machineId;
    uint32_t epoch;
    std::function<void (const DeactivationResult&)> uiCompletion;

    juce::CriticalSection streamLock;
    juce::WebInputStream* activeStream = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DeactivationWorker)
};
#else
// Dormant in default open-source builds (STREAM_LEVELER_ENABLE_LICENSING=0).
// Empty complete types keep std::unique_ptr members in PluginProcessor.h
// valid without compiling any HTTP/keyserver worker code or URLs.
class LivestreamLevelerProcessor::ActivationWorker {};
class LivestreamLevelerProcessor::DeactivationWorker {};
#endif

LivestreamLevelerProcessor::LivestreamLevelerProcessor()
    : AudioProcessor (BusesProperties()
        .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
        .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "params", createLayout())
{
    createInternalParams();
    cacheAudioParamPointers();
    refreshBetaExpiration();

   #if STREAM_LEVELER_ENABLE_LICENSING
    loadTrialState();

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
            // unlicensed (14-day trial continues / expires on its own
            // clock) and the editor's overlay will offer re-activation
            // when the trial expires.
            auto tokenText = getActivationTokenFile().loadFileAsString().trim();
            if (tokenText.isNotEmpty())
                if (auto activation = mkc::license::asymmetric::validateActivationToken (tokenText))
                    if (mkc::activation::matchesThisMachine (activation->machineId))
                        if (auto keyParts = mkc::license::asymmetric::validate (stored))
                            if (keyParts->slug == activation->slug && keyParts->nonce == activation->nonce)
                            {
                                testerName      = keyParts->slug;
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
            // Legacy SLVL- beta key — no machine binding required; beta
            // expiration in BetaConfig.h is the only time gate. In builds
            // with STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS=0 (paid
            // releases) validate() refuses SLVL- keys, so a stored beta
            // key falls through to unlicensed/trial here.
            testerName = *slug;
            licensed.store (true, std::memory_order_relaxed);
        }
    }
   #else
    // Open-source / donationware build: unlocked out of the box, no trial
    // disk writes, no machine-ID reads, and no activation overlay.
    licensed.store (true, std::memory_order_relaxed);
   #endif

   #if STREAM_LEVELER_PROCESSOR_TEST
    // DSP unit tests expect the wet path. Trial/license scenarios call
    // setLicensedForTest (false) (and startTrial when needed). Without this,
    // opt-in trial leaves every fresh processor in passthrough and suites
    // like generated-show torture collapse to zeros on CI.
    licensed.store (true, std::memory_order_relaxed);
   #endif

   #if ! STREAM_LEVELER_PROCESSOR_TEST
    {
        // OSC control surface for Bitfocus Companion.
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
            [this] { return isTrialStarted(); },
            [this] { return isDemoExpired(); },
            [this] (bool on)
            {
                if (auto* p = findParameter ("bypass"))
                {
                    // Gesture-bracket only when the parameter is attached to the
                    // processor; internal parameters have parameterIndex == -1
                    // and trip JUCE's debug jassert on beginChangeGesture().
                    const bool hostExposed = (p->getParameterIndex() >= 0);
                    if (hostExposed)
                        p->beginChangeGesture();
                    p->setValueNotifyingHost (on ? 1.0f : 0.0f);
                    if (hostExposed)
                        p->endChangeGesture();
                }
            });
    }
   #endif

}

LivestreamLevelerProcessor::~LivestreamLevelerProcessor()
{
   #if STREAM_LEVELER_ENABLE_LICENSING
    // Unbounded join after cancel: a timed-out delete of a live Thread
    // crashes the host. Cancel already aborted the WebInputStream, so
    // this should return quickly; if it does not, freeze the destructor
    // rather than use-after-free.
    stopActivationWorker (-1);
    stopDeactivationWorker (-1);
    for (auto& w : abandonedActivationWorkers)
        if (w != nullptr)
            w->cancelAndJoin (-1);
    for (auto& w : abandonedDeactivationWorkers)
        if (w != nullptr)
            w->cancelAndJoin (-1);
   #endif
}

void LivestreamLevelerProcessor::stopActivationWorker (int timeoutMs)
{
   #if STREAM_LEVELER_ENABLE_LICENSING
    if (activationWorker == nullptr)
        return;
    if (activationWorker->cancelAndJoin (timeoutMs))
        activationWorker.reset();
    else
        abandonedActivationWorkers.push_back (std::move (activationWorker));
   #else
    (void) timeoutMs;
   #endif
}

void LivestreamLevelerProcessor::stopDeactivationWorker (int timeoutMs)
{
   #if STREAM_LEVELER_ENABLE_LICENSING
    if (deactivationWorker == nullptr)
        return;
    if (deactivationWorker->cancelAndJoin (timeoutMs))
        deactivationWorker.reset();
    else
        abandonedDeactivationWorkers.push_back (std::move (deactivationWorker));
   #else
    (void) timeoutMs;
   #endif
}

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
   #if STREAM_LEVELER_PROCESSOR_TEST
    if (forceTrialExpiredForTest) return 0;
   #endif
    mkc::trial::State s;
    s.startMs    = trialStartMs.load (std::memory_order_relaxed);
    s.lastSeenMs = trialLastSeenMs.load (std::memory_order_relaxed);
    s.tampered   = trialTampered.load (std::memory_order_relaxed);
    return mkc::trial::remainingMs (s, juce::Time::currentTimeMillis());
}

bool LivestreamLevelerProcessor::isTrialStarted() const noexcept
{
    mkc::trial::State s;
    s.startMs    = trialStartMs.load (std::memory_order_relaxed);
    s.lastSeenMs = trialLastSeenMs.load (std::memory_order_relaxed);
    return mkc::trial::hasStarted (s);
}

bool LivestreamLevelerProcessor::isDemoExpired() const noexcept
{
   #if STREAM_LEVELER_PROCESSOR_TEST
    if (forceTrialExpiredForTest) return true;
   #endif
    mkc::trial::State s;
    s.startMs    = trialStartMs.load (std::memory_order_relaxed);
    s.lastSeenMs = trialLastSeenMs.load (std::memory_order_relaxed);
    s.tampered   = trialTampered.load (std::memory_order_relaxed);
    return mkc::trial::isExpired (s, juce::Time::currentTimeMillis());
}

juce::File LivestreamLevelerProcessor::getActivationTokenFile()
{
    return getLicenseFile().getParentDirectory().getChildFile ("activation.token");
}

juce::File LivestreamLevelerProcessor::getActivationSeatsFile()
{
    return getLicenseFile().getParentDirectory().getChildFile ("activation.seats");
}

juce::File LivestreamLevelerProcessor::getTrialStateFile()
{
    return getLicenseFile().getParentDirectory().getChildFile ("trial.state");
}

juce::File LivestreamLevelerProcessor::getUserPresetDirectory()
{
   #if STREAM_LEVELER_PROCESSOR_TEST
    if (userPresetDirForTest != juce::File())
        return userPresetDirForTest;
   #endif
    return getLicenseFile().getParentDirectory().getChildFile ("Presets");
}

#if STREAM_LEVELER_PROCESSOR_TEST
void LivestreamLevelerProcessor::setUserPresetDirectoryForTest (const juce::File& dir)
{
    userPresetDirForTest = dir;
}
#endif

juce::String LivestreamLevelerProcessor::sanitizeUserPresetName (const juce::String& raw)
{
    juce::String out;
    for (const auto c : raw.trim())
    {
        const bool illegal = c == '/' || c == '\\' || c == ':' || c == '*'
                          || c == '?' || c == '"' || c == '<' || c == '>'
                          || c == '|' || c < 0x20;
        out << (illegal ? juce::juce_wchar ('_') : c);
    }
    // Strip leading/trailing '.' and '_' so a name that was all-illegal
    // ("///") or all-dots comes back empty and is rejected, instead of
    // becoming a run of underscores or a hidden file.
    auto trimmed = out.trim();
    int start = 0;
    int end   = trimmed.length();
    while (start < end && (trimmed[start] == '.' || trimmed[start] == '_'))
        ++start;
    while (end > start && (trimmed[end - 1] == '.' || trimmed[end - 1] == '_'))
        --end;
    return trimmed.substring (start, end).substring (0, 64);
}

juce::StringArray LivestreamLevelerProcessor::getUserPresetNames()
{
    juce::StringArray names;
    for (const auto& f : getUserPresetDirectory().findChildFiles (
             juce::File::findFiles, false, juce::String ("*") + kPresetExtension))
        names.add (f.getFileNameWithoutExtension());
    names.sortNatural();
    return names;
}

juce::String LivestreamLevelerProcessor::makeUniqueUserPresetName()
{
    const auto existing = getUserPresetNames();
    if (! existing.contains ("New Preset"))
        return "New Preset";

    for (int n = 2;; ++n)
    {
        const auto candidate = "New Preset " + juce::String (n);
        if (! existing.contains (candidate))
            return candidate;
    }
}

bool LivestreamLevelerProcessor::saveUserPreset (const juce::String& name)
{
    const auto clean = sanitizeUserPresetName (name);
    if (clean.isEmpty())
        return false;

    juce::MemoryBlock state;
    getStateInformation (state);
    if (state.getSize() == 0)
        return false;

    const auto dir = getUserPresetDirectory();
    if (! dir.createDirectory().wasOk())
        return false;

    return dir.getChildFile (clean + kPresetExtension)
              .replaceWithData (state.getData(), state.getSize());
}

bool LivestreamLevelerProcessor::loadUserPreset (const juce::String& name)
{
    const auto clean = sanitizeUserPresetName (name);
    if (clean.isEmpty())
        return false;

    const auto file = getUserPresetDirectory().getChildFile (clean + kPresetExtension);
    if (! file.existsAsFile())
        return false;

    // Open once and read at most kMaxStateBytes + 1 bytes so a concurrent
    // file replacement cannot trigger an unbounded heap allocation.
    juce::FileInputStream stream (file);
    if (! stream.openedOk())
        return false;

    std::vector<char> buffer ((size_t) kMaxStateBytes + 1);
    const int bytesRead = stream.read (buffer.data(), kMaxStateBytes + 1);
    if (bytesRead <= 0 || bytesRead > kMaxStateBytes)
        return false;

    return tryApplyState (buffer.data(), bytesRead, true);
}

bool LivestreamLevelerProcessor::deleteUserPreset (const juce::String& name)
{
    const auto clean = sanitizeUserPresetName (name);
    if (clean.isEmpty())
        return false;

    const auto file = getUserPresetDirectory().getChildFile (clean + kPresetExtension);
    return file.existsAsFile() && file.deleteFile();
}

void LivestreamLevelerProcessor::writeTrialState() const
{
   #if STREAM_LEVELER_PROCESSOR_TEST
    return;   // tests stay in-memory — never touch the developer's trial stamp
   #else
    if (! isTrialStarted())
        return;
    mkc::trial::State s;
    s.startMs    = trialStartMs.load (std::memory_order_relaxed);
    s.lastSeenMs = trialLastSeenMs.load (std::memory_order_relaxed);
    auto f = getTrialStateFile();
    f.getParentDirectory().createDirectory();
    (void) f.replaceWithText (mkc::trial::serialise (s));
    auto marker = f.getSiblingFile ("trial.started");
    if (! marker.existsAsFile())
        (void) marker.replaceWithText ("1");
   #endif
}

void LivestreamLevelerProcessor::loadTrialState()
{
    const auto now = juce::Time::currentTimeMillis();

   #if STREAM_LEVELER_PROCESSOR_TEST
    // Tests start unstarted — call startTrial() explicitly when a scenario
    // needs an active trial. No disk I/O.
    trialStartMs.store (0, std::memory_order_relaxed);
    trialLastSeenMs.store (0, std::memory_order_relaxed);
    trialTampered.store (false, std::memory_order_relaxed);
    juce::ignoreUnused (now);
    return;
   #else
    const auto prior = readTrialStateFromDisk();
    if (prior.tampered)
    {
        trialStartMs.store (prior.startMs, std::memory_order_relaxed);
        trialLastSeenMs.store (prior.lastSeenMs, std::memory_order_relaxed);
        trialTampered.store (true, std::memory_order_relaxed);
        return;
    }
    if (! mkc::trial::hasStarted (prior))
    {
        trialStartMs.store (0, std::memory_order_relaxed);
        trialLastSeenMs.store (0, std::memory_order_relaxed);
        trialTampered.store (false, std::memory_order_relaxed);
        return;
    }

    const auto next = mkc::trial::touch (prior, now);
    trialStartMs.store (next.startMs, std::memory_order_relaxed);
    trialLastSeenMs.store (next.lastSeenMs, std::memory_order_relaxed);
    trialTampered.store (next.tampered, std::memory_order_relaxed);
    // Persist lastSeen advance. Skip the write on a detected rollback so
    // we don't launder the watermark.
    if (! next.tampered)
        writeTrialState();
   #endif
}

void LivestreamLevelerProcessor::startTrial()
{
    if (isTrialStarted() || trialTampered.load (std::memory_order_relaxed))
        return;

   #if ! STREAM_LEVELER_PROCESSOR_TEST
    // Another instance may have already minted the trial. Re-read and
    // adopt before writing a newer start — otherwise a parked unstarted
    // instance can restart the clock.
    {
        const auto prior = readTrialStateFromDisk();
        mkc::trial::State adopted;
        if (mkc::trial::tryAdoptStarted (prior, juce::Time::currentTimeMillis(), adopted))
        {
            trialStartMs.store (adopted.startMs, std::memory_order_relaxed);
            trialLastSeenMs.store (adopted.lastSeenMs, std::memory_order_relaxed);
            trialTampered.store (adopted.tampered, std::memory_order_relaxed);
            if (! adopted.tampered)
                writeTrialState();
            return;
        }
    }
   #endif

    const auto now = juce::Time::currentTimeMillis();
    const auto s   = mkc::trial::begin (now);
    trialStartMs.store (s.startMs, std::memory_order_relaxed);
    trialLastSeenMs.store (s.lastSeenMs, std::memory_order_relaxed);
    trialTampered.store (false, std::memory_order_relaxed);
   #if STREAM_LEVELER_PROCESSOR_TEST
    forceTrialExpiredForTest = false;
   #endif
    writeTrialState();
}

bool LivestreamLevelerProcessor::activateLocally (const juce::String& enteredKey,
                                                  ActivationResult& result,
                                                  juce::String& slugOut,
                                                  juce::String& nonceOut)
{
    // Local signature check. Catches typos / bad keys without a network
    // round-trip and tells the user immediately whether the key string
    // itself is well-formed.
    auto local = mkc::license::asymmetric::validate (enteredKey);
    if (! local)
    {
       #if STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS
        if (auto legacySlug = mkc::license::symmetric::validate (enteredKey))
        {
            // SLVL- beta path — no machine binding, no /activate POST.
            auto f = getLicenseFile();
            f.getParentDirectory().createDirectory();
            if (! f.replaceWithText (mkc::license::asymmetric::compactKey (enteredKey)))
            {
                result.errorMessage = "Couldn't write license file.";
                return true;
            }
            // Wipe any stale activation token from a previous paid
            // activation so we don't try to use it next time.
            getActivationTokenFile().deleteFile();

            result.ok   = true;
            result.slug = *legacySlug;
            // seatCount/seatLimit stay -1: not applicable for SLVL-.
            return true;
        }
       #endif

        result.errorMessage = "That key isn't valid.";
        return true;
    }

   #if STREAM_LEVELER_ENABLE_LICENSING
    // Paid (MKCL-) key — needs the network stage. Resolve the machine id
    // HERE, on the message thread: cachedMachineId is a non-atomic member
    // the worker must never touch.
    if (cachedMachineId.isEmpty())
        cachedMachineId = mkc::activation::getMachineId();
    if (cachedMachineId.isEmpty())
    {
        result.errorMessage = "Couldn't read this machine's identifier.";
        return true;
    }

    slugOut  = local->slug;
    nonceOut = local->nonce;
    return false;
   #else
    (void) slugOut;
    (void) nonceOut;
    result.ok = false;
    result.errorMessage = "Licensing is disabled in this build.";
    return true;
   #endif
}

void LivestreamLevelerProcessor::applyActivationResult (const ActivationResult& result)
{
    if (! result.ok)
        return;
    testerName = result.slug;
    licensed .store (true,             std::memory_order_relaxed);
    seatCount.store (result.seatCount, std::memory_order_relaxed);
    seatLimit.store (result.seatLimit, std::memory_order_relaxed);
}

#if STREAM_LEVELER_ENABLE_LICENSING
void LivestreamLevelerProcessor::startActivation (
        const juce::String& enteredKey,
        std::function<void (const ActivationResult&)> completion)
{
    // This call supersedes any in-flight license operation: bump both
    // epochs first so a parked worker from a timed-out cancel fails its
    // isCurrent() check before writing/deleting files or committing.
    const auto epoch = activationEpoch.fetch_add (1, std::memory_order_relaxed) + 1;
    deactivationEpoch.fetch_add (1, std::memory_order_relaxed);

    // Cancel + join any in-flight license worker BEFORE this attempt
    // writes anything (the local path below writes license files
    // synchronously). A joined worker can no longer interleave its
    // fence-passed writes/deletes with ours; one that times out is
    // parked and now fails isCurrent() before touching disk.
    stopActivationWorker (3000);
    stopDeactivationWorker (3000);
    // The stops above orphan any in-flight deactivation: its
    // message-thread commit will no-op, so clear its busy flag here
    // or it would stick on.
    deactivationBusy.store (false, std::memory_order_relaxed);

    // Strip internal whitespace and line breaks once so local validation,
    // the /activate POST body, and the persisted license.key all see the
    // exact same single-line key when a user pastes a wrapped email key.
    const auto compactKey = mkc::license::asymmetric::compactKey (enteredKey);

    ActivationResult result;
    juce::String slug, nonce;
    if (activateLocally (compactKey, result, slug, nonce))
    {
        // Local resolution (SLVL- success, or any hard failure). Commit
        // in-memory license state HERE — the editor completion is UI-only
        // and must not be the sole path that flips `licensed`.
        if (result.ok)
            applyActivationResult (result);
        if (completion != nullptr)
            completion (result);
        return;
    }

    // Network stage on an OWNED worker (see ActivationWorker) so it can't
    // outlive this processor / the plugin module. In-flight workers were
    // already cancelled + joined at the top of this function, so at most
    // one license network op runs.
    deactivationEpoch.fetch_add (1, std::memory_order_relaxed);

    activationWorker = std::make_unique<ActivationWorker> (
        *this, compactKey, cachedMachineId, slug, nonce, epoch, std::move (completion));
    activationWorker->startThread();
}

void LivestreamLevelerProcessor::applyDeactivationResult (const DeactivationResult& result)
{
    if (! result.ok)
        return;

    testerName.clear();
    licensed .store (false, std::memory_order_relaxed);
    seatCount.store (-1,    std::memory_order_relaxed);
    seatLimit.store (-1,    std::memory_order_relaxed);
}

juce::String LivestreamLevelerProcessor::resolveDeactivationMachineId (
        const juce::String& tokenText,
        const juce::String& storedKey,
        juce::String& errorMessage)
{
    errorMessage = {};

    if (tokenText.isEmpty())
    {
        errorMessage = "Missing activation token. Try reactivating or email support.";
        return {};
    }

    auto activation = mkc::license::asymmetric::validateActivationToken (tokenText);
    if (! activation)
    {
        errorMessage = "Activation token is invalid. Try reactivating or email support.";
        return {};
    }

    if (! mkc::activation::matchesThisMachine (activation->machineId))
    {
        errorMessage = "This activation belongs to a different machine.";
        return {};
    }

    auto keyParts = mkc::license::asymmetric::validate (storedKey);
    if (! keyParts
        || keyParts->slug != activation->slug
        || keyParts->nonce != activation->nonce)
    {
        errorMessage = "Local license files don't match. Try reactivating or email support.";
        return {};
    }

    return activation->machineId;
}

void LivestreamLevelerProcessor::startDeactivation (
        std::function<void (const DeactivationResult&)> completion)
{
    DeactivationResult result;

    if (! isLicensed())
    {
        result.errorMessage = "This machine isn't activated.";
        if (completion != nullptr)
            completion (result);
        return;
    }

    const auto storedKey = mkc::license::asymmetric::compactKey (
        getLicenseFile().loadFileAsString());
    if (storedKey.isEmpty() || ! storedKey.toUpperCase().startsWith ("MKCL-"))
    {
        result.errorMessage = "Only paid licenses can release a seat from the plugin.";
        if (completion != nullptr)
            completion (result);
        return;
    }

    // Release the seat under the machine ID baked into the stored token —
    // not a freshly computed ID. Startup accepts legacy IDs via
    // matchesThisMachine; posting getMachineId() alone would idempotent-
    // succeed against a missing current-ID seat while the legacy seat
    // stays stranded on the server.
    const auto tokenText = getActivationTokenFile().loadFileAsString().trim();
    const auto machineId = resolveDeactivationMachineId (tokenText, storedKey, result.errorMessage);
    if (machineId.isEmpty())
    {
        if (completion != nullptr)
            completion (result);
        return;
    }

    // Supersede any in-flight activation too: its worker must fail
    // isCurrent() before writing files, and its queued commit no-ops.
    activationEpoch.fetch_add (1, std::memory_order_relaxed);
    stopActivationWorker (3000);
    stopDeactivationWorker (3000);

    const auto epoch = deactivationEpoch.fetch_add (1, std::memory_order_relaxed) + 1;
    deactivationBusy.store (true, std::memory_order_relaxed);
    deactivationWorker = std::make_unique<DeactivationWorker> (
        *this, storedKey, machineId, epoch, std::move (completion));
    deactivationWorker->startThread();
}

LivestreamLevelerProcessor::DeactivationResult
LivestreamLevelerProcessor::performNetworkDeactivation (juce::String trimmedKey,
                                                        juce::String machineId,
                                                        DeactivationWorker& worker)
{
    DeactivationResult result;

    juce::DynamicObject::Ptr bodyObj = new juce::DynamicObject();
    bodyObj->setProperty ("key",       trimmedKey);
    bodyObj->setProperty ("machineId", machineId);
    const auto bodyJson = juce::JSON::toString (juce::var (bodyObj.get()), false);

    const juce::String url = juce::String (mkc::activation::kBaseUrl)
                           + "/deactivate/"
                           + mkc::activation::kProductKey;

    const juce::URL postUrl = juce::URL (url).withPOSTData (bodyJson);

    juce::WebInputStream stream (postUrl, true);
    stream.withExtraHeaders ("Content-Type: application/json")
          .withConnectionTimeout (mkc::activation::kActivationTimeoutMs);

    if (! worker.publishActiveStream (&stream))
        return result;
    const bool connected = stream.connect (nullptr);

    if (worker.threadShouldExit())
    {
        worker.setActiveStream (nullptr);
        return result;
    }

    if (! connected)
    {
        worker.setActiveStream (nullptr);
        result.errorMessage = "Couldn't reach the activation server. Check your internet and try again.";
        return result;
    }

    const int statusCode = stream.getStatusCode();

    constexpr int kMaxResponseBytes = 64 * 1024;
    juce::MemoryBlock bodyBlock;
    stream.readIntoMemoryBlock (bodyBlock, kMaxResponseBytes + 1);
    worker.setActiveStream (nullptr);

    if (worker.threadShouldExit())
        return result;

    if ((int) bodyBlock.getSize() > kMaxResponseBytes)
    {
        result.errorMessage = "Activation server returned an invalid response.";
        return result;
    }

    const auto responseBody = juce::String::fromUTF8 (
        static_cast<const char*> (bodyBlock.getData()), (int) bodyBlock.getSize());

    const auto parsed = juce::JSON::parse (responseBody);
    if (auto* obj = parsed.getDynamicObject())
    {
        const bool okFlag = (bool) obj->getProperty ("ok");
        if (! okFlag || statusCode < 200 || statusCode >= 300)
        {
            // Same cap as parseActivationResponse: something other than our
            // keyserver could answer on that URL.
            const auto err = obj->getProperty ("error").toString();
            result.errorMessage = (err.isNotEmpty() && err.length() <= 200)
                ? err
                : "Couldn't deactivate this machine. Try again or email support.";
            return result;
        }
    }
    else
    {
        if (statusCode < 200 || statusCode >= 300)
        {
            result.errorMessage = "Couldn't deactivate this machine. Try again or email support.";
            return result;
        }
        // Non-JSON 2xx — refuse rather than wipe on an opaque success.
        result.errorMessage = "Activation server returned an invalid response.";
        return result;
    }

    // Generation fence: a worker superseded after its response arrived
    // (timed-out cancel, newer activate/deactivate started) must not
    // delete files that may now belong to the newer operation.
    if (! worker.isCurrent())
        return result;

    // Server accepted (including idempotent already-gone). Wipe local
    // license files now, before the message-thread commit. Leave trial.state.
    // Order: key last so a crash mid-wipe can't leave a key without a
    // token looking "half licensed" on next launch (startup requires both).
    getActivationTokenFile().deleteFile();
    getActivationSeatsFile().deleteFile();
    getLicenseFile().deleteFile();

    result.ok = true;
    return result;
}

LivestreamLevelerProcessor::ActivationResult
LivestreamLevelerProcessor::performNetworkActivation (juce::String trimmedKey,
                                                      juce::String machineId,
                                                      juce::String localSlug,
                                                      juce::String localNonce,
                                                      ActivationWorker& worker)
{
    ActivationResult result;

    // POST to the keyserver to register this machine and receive a signed
    // activation token. Blocks THIS worker thread until response or
    // timeout (up to ~10 s) — never the message thread.
    juce::DynamicObject::Ptr bodyObj = new juce::DynamicObject();
    bodyObj->setProperty ("key",       trimmedKey);
    bodyObj->setProperty ("machineId", machineId);
    const auto bodyJson = juce::JSON::toString (juce::var (bodyObj.get()), false);

    const juce::String url = juce::String (mkc::activation::kBaseUrl)
                           + "/activate/"
                           + mkc::activation::kProductKey;

    const juce::URL postUrl = juce::URL (url).withPOSTData (bodyJson);

    // WebInputStream rather than URL::createInputStream so the blocking
    // connect/read can be cancelled from the processor destructor. Publish it to
    // the worker for the duration of the call, then clear it (under the same
    // lock) before it leaves scope.
    juce::WebInputStream stream (postUrl, true);
    stream.withExtraHeaders ("Content-Type: application/json")
          .withConnectionTimeout (mkc::activation::kActivationTimeoutMs);

    if (! worker.publishActiveStream (&stream))
        return result;   // cancelled before connect — run() drops the result
    const bool connected = stream.connect (nullptr);

    if (worker.threadShouldExit())
    {
        worker.setActiveStream (nullptr);
        return result;   // cancelled during connect — run() drops the result
    }

    if (! connected)
    {
        worker.setActiveStream (nullptr);
        result.errorMessage = "Couldn't reach the activation server. Check your internet and try again.";
        return result;
    }

    const int statusCode = stream.getStatusCode();

    // Size-capped read. The keyserver's response is <2 KB of JSON;
    // anything past 64 KB is a proxy error page, a misconfigured
    // endpoint, or something hostile — refuse rather than buffer it.
    constexpr int kMaxResponseBytes = 64 * 1024;
    juce::MemoryBlock bodyBlock;
    stream.readIntoMemoryBlock (bodyBlock, kMaxResponseBytes + 1);
    worker.setActiveStream (nullptr);

    if (worker.threadShouldExit())
        return result;   // cancelled during read

    if ((int) bodyBlock.getSize() > kMaxResponseBytes)
    {
        result.errorMessage = "Activation server returned an invalid response.";
        return result;
    }

    const auto responseBody = juce::String::fromUTF8 (
        static_cast<const char*> (bodyBlock.getData()), (int) bodyBlock.getSize());

    result = parseActivationResponse (statusCode, responseBody,
                                      localSlug, localNonce, machineId);
    if (! result.ok)
        return result;

    // Generation fence: a worker superseded while its response was in
    // flight (timed-out cancel, newer activate/deactivate started) must
    // not write license files over the newer operation's state.
    // Re-checked immediately before the committing key write below.
    if (! worker.isCurrent())
        return ActivationResult {};

    // Persist everything we need to skip the network call next launch.
    // File writes are fine off the message thread — the paths are static
    // and nothing else writes them. Order matters: the startup path
    // treats the KEY file as the licensed marker (and requires a valid
    // token beside it), so the token is written first and the key last —
    // a failure in between leaves no half-licensed state, and a stray
    // token without a key is inert.
    auto keyFile = getLicenseFile();
    keyFile.getParentDirectory().createDirectory();
    const auto tokenFile = getActivationTokenFile();

    if (! tokenFile.replaceWithText (result.activationToken))
    {
        result = {};
        result.errorMessage = "Couldn't write the activation file. Check disk space and permissions.";
        return result;
    }
    if (! worker.isCurrent())
        return ActivationResult {};   // superseded mid-write: token alone is inert

    if (! keyFile.replaceWithText (trimmedKey))
    {
        tokenFile.deleteFile();   // don't leave a token from a failed commit
        result = {};
        result.errorMessage = "Couldn't write the license file. Check disk space and permissions.";
        return result;
    }
    // Best-effort seat snapshot — failure to write is non-fatal (the
    // plugin still runs licensed; the header just won't show seat info
    // on next launch). Format: "cnt|lim". Fenced like the other writes
    // so a superseded worker can't overwrite a newer snapshot.
    if (worker.isCurrent())
        (void) getActivationSeatsFile().replaceWithText (
            juce::String (result.seatCount) + "|" + juce::String (result.seatLimit));

    return result;
}
#else
void LivestreamLevelerProcessor::startActivation (
        const juce::String&,
        std::function<void (const ActivationResult&)>)
{
}

void LivestreamLevelerProcessor::startDeactivation (
        std::function<void (const DeactivationResult&)>)
{
}
#endif

int LivestreamLevelerProcessor::sanitizeSeatField (const juce::var& value, int fallback) noexcept
{
    if (value.isInt() || value.isInt64() || value.isDouble())
    {
        const double d = (double) value;
        if (std::isfinite (d) && d >= 0.0 && d <= 10000.0)
            return (int) d;
    }
    return fallback;
}

LivestreamLevelerProcessor::ActivationResult
LivestreamLevelerProcessor::parseActivationResponse (int statusCode,
                                                     const juce::String& responseBody,
                                                     const juce::String& localSlug,
                                                     const juce::String& localNonce,
                                                     const juce::String& machineId)
{
    ActivationResult result;

    if (statusCode < 200 || statusCode >= 300)
    {
        // Never echo the raw body — a proxy/CDN error page is HTML noise
        // at best. The status code is enough for a support email.
        result.errorMessage = "Activation server returned an error ("
                            + juce::String (statusCode)
                            + "). Try again in a minute; if it persists, email "
                              "michael@producedbymkc.com.";
        return result;
    }

    auto parsed = juce::JSON::parse (responseBody);
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr)
    {
        result.errorMessage = "Activation server returned an invalid response.";
        return result;
    }

    if (! obj->hasProperty ("ok") || ! (bool) obj->getProperty ("ok"))
    {
        // Server-side rejection (bad key, revoked, ...). The error field
        // is our own keyserver's stable copy, but cap it in case something
        // else answered on that URL.
        auto error = obj->getProperty ("error").toString();
        if (error.isEmpty() || error.length() > 200)
            error = "Unknown activation error.";
        result.errorMessage = "Activation server response: " + error;
        return result;
    }

    const auto returnedToken       = obj->getProperty ("activationToken").toString();
    const auto returnedSeatCount   = sanitizeSeatField (obj->getProperty ("seatCount"), -1);
    const auto returnedSeatLimit   = sanitizeSeatField (obj->getProperty ("seatLimit"), -1);
    const auto returnedWithinLimit = obj->getProperty ("withinLimit").isBool()
                                       ? (bool) obj->getProperty ("withinLimit")
                                       : true;

    // Independently verify the token before trusting it — defense in
    // depth against a compromised/man-in-the-middle response. We're
    // running on Mike's customers' machines; if anything looks wrong
    // we'd rather fail closed.
    auto verified = mkc::license::asymmetric::validateActivationToken (returnedToken);
    if (! verified
     || verified->slug      != localSlug
     || verified->nonce     != localNonce
     || verified->machineId != machineId)
    {
        result.errorMessage = "Activation token from server failed verification.";
        return result;
    }

    result.ok              = true;
    // Slug/nonce from the LOCAL validation (token-verified equal) — they
    // feed testerName in applyActivationResult; the raw JSON fields are
    // never trusted for anything.
    result.slug            = localSlug;
    result.nonce           = localNonce;
    result.seatCount       = returnedSeatCount;
    result.seatLimit       = returnedSeatLimit;
    result.withinLimit     = returnedWithinLimit;
    result.activationToken = returnedToken;
    return result;
}

juce::AudioProcessorValueTreeState::ParameterLayout
LivestreamLevelerProcessor::createLayout()
{
    using FParam = juce::AudioParameterFloat;
    using CParam = juce::AudioParameterChoice;

    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    // Host-visible in Gig Performer / DAWs: only the five operator
    // controls. Everything else is created in createInternalParams()
    // and is never added to the AudioProcessor, so hosts cannot list it.
    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pInTrim, 1 }, "Input Trim",
        juce::NormalisableRange<float>(-24.0f, 24.0f, 0.1f), 0.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pTarget, 1 }, "Target LUFS",
        juce::NormalisableRange<float>(-32.0f, -8.0f, 0.1f), -14.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pFloor, 1 }, "Floor",
        juce::NormalisableRange<float>(-60.0f, -20.0f, 1.0f), -40.0f));

    layout.add (std::make_unique<FParam>(
        juce::ParameterID { pVoiceBias, 1 }, "Voice Offset",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 7.0f));

    layout.add (std::make_unique<CParam>(
        juce::ParameterID { pTruePeak, 1 }, "Ceiling",
        mkc::TruePeakCeilings::labels(), mkc::TruePeakCeilings::defaultIndex,
        juce::AudioParameterChoiceAttributes().withValueFromStringFunction (
            [] (const juce::String& text) { return mkc::TruePeakCeilings::indexFromText (text); })));

    return layout;
}

void LivestreamLevelerProcessor::createInternalParams()
{
    using FParam = juce::AudioParameterFloat;
    using BParam = juce::AudioParameterBool;
    using CParam = juce::AudioParameterChoice;

    auto add = [this] (std::unique_ptr<juce::RangedAudioParameter> p)
    {
        internalParams.add (p.release());
    };

    add (std::make_unique<FParam>(
        juce::ParameterID { pSpeed, 1 }, "Speed",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 5.0f));

    add (std::make_unique<FParam>(
        juce::ParameterID { pAgcRange, 1 }, "Range",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 10.0f));

    add (std::make_unique<FParam>(
        juce::ParameterID { pPull, 1 }, "Pull",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 8.0f));

    add (std::make_unique<FParam>(
        juce::ParameterID { pOutTrim, 1 }, "Output Trim",
        juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));

    add (std::make_unique<FParam>(
        juce::ParameterID { pVariComp, 1 }, "Vari Comp",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 5.0f));

    add (std::make_unique<FParam>(
        juce::ParameterID { pVariSat, 1 }, "Vari Sat",
        juce::NormalisableRange<float>(0.0f, 10.0f, 0.1f), 3.0f));

    add (std::make_unique<BParam>(
        juce::ParameterID { pBypass, 1 }, "Bypass", false));

    add (std::make_unique<CParam>(
        juce::ParameterID { pVariMode, 1 }, "Vari Mode",
        juce::StringArray { "Auto", "Dialog", "Music" }, 0));

    add (std::make_unique<CParam>(
        juce::ParameterID { pContentMode, 1 }, "Content Mode",
        juce::StringArray { "Mixed", "Voice Only", "Music Only" }, 0));

    add (std::make_unique<CParam>(
        juce::ParameterID { pLimiterMode, 1 }, "Limiter Mode",
        juce::StringArray { "Zero Latency", "True Peak" }, 1));
}

const juce::RangedAudioParameter* LivestreamLevelerProcessor::findParameter (const juce::String& id) const
{
    if (auto* p = apvts.getParameter (id))
        return p;

    for (auto* p : internalParams)
        if (p != nullptr && p->getParameterID() == id)
            return p;

    return nullptr;
}

juce::RangedAudioParameter* LivestreamLevelerProcessor::findParameter (const juce::String& id)
{
    return const_cast<juce::RangedAudioParameter*> (
        static_cast<const LivestreamLevelerProcessor*> (this)->findParameter (id));
}

void LivestreamLevelerProcessor::cacheAudioParamPointers() noexcept
{
    // Called once from the constructor, after both the hosted (apvts) and
    // internal parameter sets exist. All ids here are guaranteed present;
    // a miss leaves nullptr and the read helpers fall back safely.
    audioParams.inTrim    = findParameter (pInTrim);
    audioParams.outTrim   = findParameter (pOutTrim);
    audioParams.target    = findParameter (pTarget);
    audioParams.speed     = findParameter (pSpeed);
    audioParams.floor     = findParameter (pFloor);
    audioParams.agcRange  = findParameter (pAgcRange);
    audioParams.pull      = findParameter (pPull);
    audioParams.voiceBias = findParameter (pVoiceBias);
    audioParams.truePeak  = findParameter (pTruePeak);
    audioParams.limiterMode = findParameter (pLimiterMode);
    audioParams.variComp  = findParameter (pVariComp);
    audioParams.variSat   = findParameter (pVariSat);
    audioParams.bypass    = findParameter (pBypass);
}

void LivestreamLevelerProcessor::appendInternalParamsToState (juce::ValueTree& state) const
{
    for (auto* p : internalParams)
    {
        if (p == nullptr)
            continue;

        juce::ValueTree child ("PARAM");
        child.setProperty ("id", p->getParameterID(), nullptr);
        child.setProperty ("value", p->convertFrom0to1 (p->getValue()), nullptr);
        state.appendChild (child, nullptr);
    }
}

void LivestreamLevelerProcessor::applyInternalParamsFromState (const juce::ValueTree& state,
                                                               bool includeLimiterMode)
{
    for (auto* p : internalParams)
    {
        if (p == nullptr)
            continue;
        if (! includeLimiterMode && p->getParameterID() == pLimiterMode)
            continue;

        for (int i = 0; i < state.getNumChildren(); ++i)
        {
            auto child = state.getChild (i);
            if (! child.hasType ("PARAM"))
                continue;
            if (child.getProperty ("id").toString() != p->getParameterID())
                continue;

            const auto range = p->getNormalisableRange();
            float value = child.hasProperty ("value")
                ? (float) (double) child.getProperty ("value")
                : range.convertFrom0to1 (p->getDefaultValue());
            if (! std::isfinite (value))
                value = range.convertFrom0to1 (p->getDefaultValue());
            value = range.snapToLegalValue (juce::jlimit (range.start, range.end, value));
            p->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, range.convertTo0to1 (value)));
            break;
        }
    }
}

void LivestreamLevelerProcessor::setLimiterMode (int modeIndex, bool notifyHostDirty)
{
    const int clamped = (modeIndex == 0) ? 0 : 1;
    const int previous = activeLimiterMode.load (std::memory_order_relaxed);

    if (auto* p = audioParams.limiterMode)
    {
        const float norm = p->getNormalisableRange().convertTo0to1 ((float) clamped);
        if (std::abs (p->getValue() - norm) > 1.0e-6f)
            p->setValue (norm);
    }

    syncLimiterModeFromParam (notifyHostDirty && clamped != previous);
}

void LivestreamLevelerProcessor::syncLimiterModeFromParam (bool notifyHostDirty)
{
    const int modeIdx = readChoiceParam (audioParams.limiterMode, 1, 1);
    requestedLimiterMode.store (modeIdx, std::memory_order_relaxed);
    activeLimiterMode.store (modeIdx, std::memory_order_relaxed);

    if (hasPrepared.load (std::memory_order_relaxed))
    {
        const int targetLatency = (modeIdx == 1)
            ? preparedTruePeakLatency.load (std::memory_order_relaxed)
            : 0;
        if (getLatencySamples() != targetLatency)
            setLatencySamples (targetLatency);
    }

    if (notifyHostDirty)
        updateHostDisplay (ChangeDetails().withNonParameterStateChanged (true));
}

void LivestreamLevelerProcessor::prepareToPlay (double sampleRate, int blockSize)
{
    constexpr int kMinProcessingBlockSize = 64;
    const int safeBlockSize = std::max (kMinProcessingBlockSize, blockSize);
    const int nch = juce::jlimit (1, 2, getMainBusNumInputChannels());

    const int modeIdx = readChoiceParam (audioParams.limiterMode, 1, 1);
    audioLimiterMode = modeIdx;
    requestedLimiterMode.store (modeIdx, std::memory_order_relaxed);
    activeLimiterMode.store (modeIdx, std::memory_order_relaxed);
    const bool truePeakMode = (modeIdx == 1);

    leveler.prepare (sampleRate, nch);
    flatness.prepare (sampleRate);
    vari   .prepare (sampleRate, nch);
    variSat.prepare (sampleRate, nch);
    zeroLatencyLimiter.prepare (sampleRate, nch, safeBlockSize);
    truePeakLimiter.prepare (sampleRate, nch, safeBlockSize);

    // Reset detector so a fresh playback session doesn't open with a
    // stale "quiet" baseline triggering a surge on first block.
    variCompLfState1     = 0.0f;
    variCompLfState2     = 0.0f;
    variCompLfBaselineDb = -50.0f;
    momentaryMeter     .prepare (sampleRate, nch, 0.4);
    shortTermMeter     .prepare (sampleRate, nch, 3.0);
    inputShortTermMeter.prepare (sampleRate, nch, 3.0);
    integratedMeter    .prepare (sampleRate, nch);
    outputKw.prepare (sampleRate, nch);
    outputKw.reset();
    meterMsScratch.assign ((size_t) safeBlockSize, 0.0f);
    heldPeakDb = -100.0f;

    // Always preallocate dryDelayBuf to the True Peak limiter latency (~1.5 KB
    // at 48 kHz) so late state restores (prepareToPlay -> setStateInformation)
    // and live mode switches never allocate on the audio thread.
    const int tpLatency = truePeakLimiter.getLatencySamples();
    preparedTruePeakLatency.store (tpLatency, std::memory_order_relaxed);
    dryDelayLength = std::max (1, tpLatency);
    dryDelayBuf.setSize (nch, dryDelayLength);
    dryDelayBuf.clear();
    dryDelayPos = 0;
    dryScratch.setSize (nch, safeBlockSize);
    dryScratch.clear();
    dualMonoScratch.setSize (1, safeBlockSize);
    dualMonoScratch.clear();
    bypassRamp = 0.0f;   // start in dry/passthrough until the chain settles
    freshStartPending = true;

    wetChainStale         = false;
    wetPrerollSamplesLeft = 0;

    // Seed the trim ramps from the current parameter values so the first
    // block doesn't fade in from unity.
    constexpr float ln10over20 = 0.11512925465f;
    lastInTrimGain  = std::exp (ln10over20 * readParamValue (audioParams.inTrim,  0.0f, -24.0f, 24.0f));
    lastOutTrimGain = std::exp (ln10over20 * readParamValue (audioParams.outTrim, 0.0f, -12.0f, 12.0f));

    hasPrepared.store (true, std::memory_order_relaxed);
    setLatencySamples (truePeakMode ? tpLatency : 0);

    refreshBetaExpiration();
}

void LivestreamLevelerProcessor::releaseResources()
{
    // The standalone wrapper calls this when the selected device stops or
    // changes. Clear live readouts so the UI does not keep showing stale
    // "healthy" activity while the audio device layer is idle.
    levelerGrDb.store (0.0f, std::memory_order_relaxed);
    dialogBiasDb.store (0.0f, std::memory_order_relaxed);
    dialogBiasAsymptoteDb.store (0.0f, std::memory_order_relaxed);
    variGrDb.store (0.0f, std::memory_order_relaxed);
    limiterGrDb.store (0.0f, std::memory_order_relaxed);
    variSatLevel.store (0.0f, std::memory_order_relaxed);
    gateActive.store (false, std::memory_order_relaxed);
    variDialogMix.store (0.0f, std::memory_order_relaxed);
    outputPeakDb.store (-100.0f, std::memory_order_relaxed);
    heldPeakDb = -100.0f;
}

bool LivestreamLevelerProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto in  = layouts.getMainInputChannelSet();
    const auto out = layouts.getMainOutputChannelSet();
    if (in != out)
        return false;

    return in == juce::AudioChannelSet::mono()
        || in == juce::AudioChannelSet::stereo();
}

void LivestreamLevelerProcessor::processBlockBypassed (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    // Host-level bypass: keep the chain running internally so detectors stay
    // warm, then output the mode-aligned dry passthrough (same-sample in
    // Zero Latency, delay-matched in True Peak).
    processInternal (buffer, true);
}

void LivestreamLevelerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const bool isBypassed = readBoolParam (audioParams.bypass, false);
    processInternal (buffer, isBypassed);
}

void LivestreamLevelerProcessor::captureDry (const juce::AudioBuffer<float>& buffer, int numSamples)
{
    jassert (dryScratch.getNumSamples() >= numSamples);
    const int nch = juce::jmin (buffer.getNumChannels(), dryScratch.getNumChannels());
    for (int ch = 0; ch < nch; ++ch)
        dryScratch.copyFrom (ch, 0, buffer, ch, 0, numSamples);
}

void LivestreamLevelerProcessor::captureDryDelay (const juce::AudioBuffer<float>& buffer, int numSamples)
{
    if (dryDelayLength <= 0) return;
    jassert (dryScratch.getNumSamples() >= numSamples);
    const int nch = juce::jmin (buffer.getNumChannels(),
                                dryDelayBuf.getNumChannels(),
                                dryScratch.getNumChannels());

    for (int n = 0; n < numSamples; ++n)
    {
        for (int ch = 0; ch < nch; ++ch)
        {
            float* line = dryDelayBuf.getWritePointer (ch);
            const float in = buffer.getReadPointer (ch)[n];
            dryScratch.getWritePointer (ch)[n] = line[dryDelayPos];
            line[dryDelayPos] = in;
        }
        dryDelayPos = (dryDelayPos + 1) % dryDelayLength;
    }
}

void LivestreamLevelerProcessor::processInternal (juce::AudioBuffer<float>& buffer, bool isBypassed)
{
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    if (numSamples == 0)
        return;

    // Apply any limiter mode change atomically once per block on the audio
    // thread (zero allocations: dryDelayBuf and both limiters are preallocated
    // in prepareToPlay).
    const int desiredMode = requestedLimiterMode.load (std::memory_order_relaxed);
    if (desiredMode != audioLimiterMode)
    {
        audioLimiterMode = desiredMode;
        dryDelayBuf.clear();
        dryDelayPos = 0;
        zeroLatencyLimiter.reset();
        truePeakLimiter.reset();
    }

    // Contain bad upstream samples at the processor boundary before the dry
    // delay, meters, or detector filters can store unsafe state.
    sanitizeUnsafeSamples (buffer, numSamples);

    const int preparedCh = dryScratch.getNumChannels();
    const int inCh = buffer.getNumChannels();
    if (inCh < 1 || preparedCh < 1)
        return;

    const int maxChunkSamples = dryScratch.getNumSamples();
    if (maxChunkSamples <= 0)
        return;

    // Defensive dual-mono expansion: if a host sends fewer channels than we
    // prepared for (e.g. a 1-channel buffer into a stereo-prepared instance),
    // duplicate channel 0 into a preallocated scratch channel so the AGC,
    // compressor, saturator, and ceiling limiter still run instead of
    // skipping and emitting an unlimited signal.
    if (inCh < preparedCh)
    {
        const int chunkLimit = std::min (maxChunkSamples, dualMonoScratch.getNumSamples());
        if (chunkLimit <= 0)
            return;

        float* ch0Base = buffer.getWritePointer (0);
        float* scratch = dualMonoScratch.getWritePointer (0);
        for (int offset = 0; offset < numSamples; offset += chunkLimit)
        {
            const int todo = std::min (chunkLimit, numSamples - offset);
            float* ch0 = ch0Base + offset;
            std::memcpy (scratch, ch0, sizeof (float) * (size_t) todo);
            float* channels[2] { ch0, scratch };
            juce::AudioBuffer<float> view (channels, 2, todo);
            processInternalChunk (view, isBypassed);
        }
        return;
    }

    const int nch = preparedCh;
    float* channels[2] {};
    for (int ch = 0; ch < nch; ++ch)
        channels[ch] = buffer.getWritePointer (ch);

    if (numSamples > maxChunkSamples)
    {
        for (int offset = 0; offset < numSamples; offset += maxChunkSamples)
        {
            const int todo = std::min (maxChunkSamples, numSamples - offset);
            juce::AudioBuffer<float> chunk (channels, nch, offset, todo);
            processInternalChunk (chunk, isBypassed);
        }

        return;
    }

    juce::AudioBuffer<float> view (channels, nch, numSamples);
    processInternalChunk (view, isBypassed);
}

void LivestreamLevelerProcessor::processInternalChunk (juce::AudioBuffer<float>& buffer, bool isBypassed)
{
    const int numSamples = buffer.getNumSamples();
    const int nch = buffer.getNumChannels();
    if (numSamples == 0 || nch < 1)
        return;

    const bool truePeakMode = (audioLimiterMode == 1);

    // Reasons to revert to passthrough:
    //   - Beta build past its hardcoded expiration date.
    //   - Unlicensed AND the 14-day trial was never started (opt-in).
    //   - Unlicensed AND past the 14-day calendar trial.
    // Licensed users skip all three; unlicensed users get the full
    // chain only after they click Start Trial, for 14 days.
    //
    // The cheap memcpy passthrough is only taken once the bypass
    // crossfade has fully landed on dry. The expiry edge fires mid-
    // stream (wall clock), and the AGC can be holding double-digit dB
    // of lift at that instant — a hard wet→dry switch is a one-sample
    // level jump with a waveform discontinuity on a live feed. Riding
    // the existing 50 ms bypassRamp instead makes trial expiry, beta
    // expiry, and on-air activation all click-free: the chain output
    // converges to exactly dryScratch at ramp 0 (seamless handoff to
    // the memcpy branch), and re-activation naturally fades back in
    // from ramp 0 through the same code path.
    const bool passthrough =
        betaExpired.load (std::memory_order_relaxed)
        || (! licensed.load (std::memory_order_relaxed)
            && (! isTrialStarted() || isDemoExpired()));

    if (passthrough && bypassRamp <= 0.0f)
    {
        // The wet chain is skipped from here on — its state freezes at
        // whatever was playing when the fade-out landed. Mark it stale so
        // a later activation resets + pre-rolls instead of fading back in
        // over gain built against different program material.
        wetChainStale = true;

        if (truePeakMode)
        {
            captureDryDelay (buffer, numSamples);
            for (int ch = 0; ch < nch; ++ch)
                std::memcpy (buffer.getWritePointer (ch),
                             dryScratch.getReadPointer (ch),
                             sizeof (float) * (size_t) numSamples);
        }
        // Zero Latency: the buffer is already the sanitized input at sample 0;
        // no copy is needed for passthrough.

        levelerGrDb.store (0.0f, std::memory_order_relaxed);
        dialogBiasDb.store (0.0f, std::memory_order_relaxed);
        dialogBiasAsymptoteDb.store (0.0f, std::memory_order_relaxed);
        variGrDb   .store (0.0f, std::memory_order_relaxed);
        variSatLevel.store (0.0f, std::memory_order_relaxed);
        limiterGrDb.store (0.0f, std::memory_order_relaxed);
        gateActive .store (false, std::memory_order_relaxed);
        outputPeakDb.store (-100.0f, std::memory_order_relaxed);
        return;
    }

    if (! passthrough && wetChainStale)
    {
        // Activation after a settled expiry. Unlike host bypass (where the
        // chain runs warm — see the comment below), the expired memcpy
        // branch skipped the wet chain entirely, so the AGC could resume
        // holding double-digit gain converged on whatever played before
        // expiry. Reset to fresh-insert state and pre-roll the detectors
        // against the current program with the output held dry; the 50 ms
        // fade-in below only starts once the pre-roll ends. All reset()
        // methods are allocation-free (RT-safe).
        leveler.reset();
        flatness.reset();
        vari.reset();
        variSat.reset();
        zeroLatencyLimiter.reset();
        truePeakLimiter.reset();
        variDialogMixState   = 0.0f;
        variCompLfState1     = 0.0f;
        variCompLfState2     = 0.0f;
        variCompLfBaselineDb = -50.0f;

        const double srNow = getSampleRate();
        wetPrerollSamplesLeft = srNow > 0.0 ? (int) (srNow * 0.5) : 24000;
        wetChainStale = false;
    }

    // Expiry while the ramp is still up: run the chain as bypassed so the
    // crossfade below walks the output to dry over 50 ms.
    isBypassed = isBypassed || passthrough;

    if (wetPrerollSamplesLeft > 0)
    {
        // Post-activation pre-roll: run the whole chain on live audio but
        // keep the output on the dry passthrough until the freshly reset
        // detectors have real program history to work from.
        wetPrerollSamplesLeft = std::max (0, wetPrerollSamplesLeft - numSamples);
        isBypassed = true;
    }

    // No reset on the bypass→active edge: the chain runs warm through bypass
    // (processBlockBypassed and the param-bypass branch both call this with
    // isBypassed=true), so the AGC's gain integrator is already converged on
    // the current audio at the moment of re-engage. Resetting drops gainDb to
    // 0 and forces the loop to re-attack from unity over hundreds of ms,
    // which is audible as the level falling a beat after the click.

    const float inTrim      = readParamValue (audioParams.inTrim,      0.0f, -24.0f,  24.0f);
    const float target      = readParamValue (audioParams.target,    -14.0f, -32.0f,  -8.0f);
    const float speed       = readParamValue (audioParams.speed,       5.0f,   0.0f,  10.0f);
    const float floorLufs   = readParamValue (audioParams.floor,     -40.0f, -60.0f, -20.0f);
    const float agcRange    = readParamValue (audioParams.agcRange,   10.0f,   0.0f,  10.0f);
    const float pull        = readParamValue (audioParams.pull,        8.0f,   0.0f,  10.0f);
    const float dialogBiasParam = readParamValue (audioParams.voiceBias,  7.0f,   0.0f,  10.0f);
    const int   truePeakIdx = readChoiceParam (audioParams.truePeak,
                                               mkc::TruePeakCeilings::defaultIndex,
                                               mkc::TruePeakCeilings::count - 1);
    const float truePeak    = mkc::TruePeakCeilings::dbFromIndex (truePeakIdx);
    const float outTrim     = readParamValue (audioParams.outTrim,     0.0f, -12.0f,  12.0f);
    const float variCompAmt = readParamValue (audioParams.variComp,    5.0f,   0.0f,  10.0f);
    const float variSatAmt  = readParamValue (audioParams.variSat,     3.0f,   0.0f,  10.0f);
    // 0 = Mixed, kept so older sessions still load. The editor no longer
    // exposes it. Processing always auto-detects: Voice Offset is the
    // only operator control, and 0 means "leave the voice on target."
    const float dialogBias  = dialogBiasParam;

    constexpr float ln10over20 = 0.11512925465f;

    // Capture the dry input for the bit-perfect bypass passthrough and the
    // bypass crossfade. True Peak uses a latency-matched delay line; Zero
    // Latency captures same-sample (latency is 0).
    if (truePeakMode)
        captureDryDelay (buffer, numSamples);
    else
        captureDry (buffer, numSamples);

    // Input trim — a static gain to land the program in target's neighbourhood
    // before the AGC takes over fine-tuning. Applied to the live (wet) path
    // only; the dry passthrough is captured pre-trim above. Ramped across
    // the block when the (automatable) value moved since the last block.
    {
        const float inGain = std::exp (ln10over20 * inTrim);
        if (! juce::exactlyEqual (inGain, lastInTrimGain))
            buffer.applyGainRamp (0, numSamples, lastInTrimGain, inGain);
        else if (std::abs (inTrim) > 1.0e-6f)
            buffer.applyGain (inGain);
        lastInTrimGain = inGain;
    }

    // Input LUFS tap — post-trim, pre-AGC. Same point the AGC sees the
    // signal, so the IN half of the LUFS bar moves directly with the
    // Input Trim knob. Operator workflow: dial Trim until IN sits on
    // TRGT during a medium chorus; a bigger bridge a couple dB over is
    // correct — the AGC contains it and lifts what needs it.
    {
        const float* inMet[2] {
            buffer.getReadPointer (0),
            nch > 1 ? buffer.getReadPointer (1) : nullptr
        };
        inputShortTermMeter.process (inMet, numSamples);
    }

    // Speed 0..10 → exponential map of slow-loop attack/release.
    //   0  : program-brick    (5 s attack / 8 s release)
    //   10 : responsive       (200 ms attack / 700 ms release)
    // Release tightened relative to attack so a quiet dialog passage right
    // after a loud one climbs back up quickly without losing the smooth
    // pull-down on transients. Attack untouched.
    const float spd = juce::jlimit (0.0f, 1.0f, speed * 0.1f);
    if (! juce::exactlyEqual (spd, cachedSpeedNorm))
    {
        cachedSpeedNorm = spd;
        cachedAttMs = std::pow (10.0f, juce::jmap (spd, std::log10 (5000.0f), std::log10 (200.0f)));
        cachedRelMs = std::pow (10.0f, juce::jmap (spd, std::log10 (8000.0f), std::log10 (700.0f)));
    }
    const float attMs = cachedAttMs;
    const float relMs = cachedRelMs;

    mkc::dsp::AgcLoop::Params lp;
    lp.targetLufs = target;
    lp.attackMs   = attMs;
    lp.releaseMs  = relMs;
    // Range 0..10 → boost (×2.0 dB/unit, capped at 20) and cut (×2.4 dB/unit,
    // capped at 24). v0.4.2 raised boost from ×1.2 → ×1.5 (12 → 15 dB) so a
    // quiet prayer at −39 LUFS PRE could reach its dialog sit. Board mixes
    // with no stream-bus offset still pin 15 dB on a −33 sermon body once
    // the band is near target; ×2.0 unblocks that sit without changing the
    // Voice Bias / sparseness target. Cut slope is unchanged.
    lp.maxBoostDb = agcRange * 2.0f;
   #if STREAM_LEVELER_PROCESSOR_TEST
    if (offlineMaxBoostDb >= 0.0f)
        lp.maxBoostDb = offlineMaxBoostDb;
   #endif
    lp.maxCutDb   = agcRange * 2.4f;
    lp.gateLufs   = floorLufs;
    // Pull 0..10 → depth 0.0..1.0 (linear). Knob displays "8.0" at
    // default, which maps to a literal depth of 0.80.
    lp.depth      = juce::jlimit (0.0f, 1.0f, pull * 0.1f);
    lp.dialogBias = dialogBias;           // 0..10 LU offset directly (= max bias amount)
    leveler.setParams (lp);

    // Knob is 0..10 to match the rest of the UI's "intensity" knobs; the
    // comp itself takes 0..1. Single Vari Comp instance — DBIAS modulates
    // detector parameters between music and dialog endpoints rather than
    // crossfading two separate comps. vari.setParams
    // is called below once dbiasNorm is computed.
    const float variCompAmt01 = juce::jlimit (0.0f, 1.0f, variCompAmt * 0.1f);

    // Vari Sat params built here, but setParams is called below once
    // variDialogMixState is computed — the saturator now lerps drive
    // along the same dbiasNorm axis the Vari Comp uses, so its
    // configuration depends on a value we don't have yet at this point.
    mkc::dsp::VariSaturator::Params pp;
    pp.amount     = juce::jlimit (0.0f, 1.0f, variSatAmt * 0.1f);
    pp.targetLufs = target;   // saturation drive scales inversely with target
                              // so relative shaping stays consistent across
                              // LUFS targets (no extra distortion at hot targets)

    if (truePeakMode)
    {
        mkc::dsp::TruePeakLimiter::Params tpl;
        tpl.ceilingDb   = truePeak;
        tpl.releaseMs   = 60.0f;
        tpl.lookaheadMs = 1.0f;
        truePeakLimiter.setParams (tpl);
    }
    else
    {
        mkc::dsp::ZeroLatencyLimiter::Params zpl;
        zpl.ceilingDb = truePeak;
        zpl.releaseMs = 60.0f;
        zeroLatencyLimiter.setParams (zpl);
    }

    float* io[2] {};
    io[0] = buffer.getWritePointer (0);
    if (nch > 1)
        io[1] = buffer.getWritePointer (1);

    // Long-term loudness AGC drives toward the LUFS target. Dialog Bias inside
    // the AGC lowers the effective target on high-crest content (voice) so the
    // pastor doesn't perceptually punch above the band at the same LUFS.
    // Feed the AGC its harmonicity gate first: spectral flatness + flatness
    // contrast of the same pre-gain input, so neither a sustained tonal
    // instrument (flute) nor an onset-rich one (fingerpicked guitar, piano)
    // reads as voice.
    // Step SpectralFlatness and AgcLoop in hop-bounded spans so predictions
    // from a hop completing mid-buffer only take effect on subsequent samples
    // and multi-hop buffers never discard intermediate hops. Capture the
    // current pre-hop predictions first, run flatness on the pre-gain audio,
    // then run leveler in-place over the same span.
    float lvlGr = 0.0f;
    int agcOffset = 0;
    while (agcOffset < numSamples)
    {
        const int span = std::min (numSamples - agcOffset, flatness.samplesUntilNextHop());
        float* subIo[2] { io[0] + agcOffset, (nch > 1) ? (io[1] + agcOffset) : nullptr };
        leveler.setSpectralFlatness (flatness.getFlatness(), flatness.getContrast());
        leveler.setNeuralVoiceProbs (flatness.getNeuralProbs());
        flatness.process (subIo, span, nch);
        lvlGr = leveler.process (subIo, span);
        agcOffset += span;
    }
    levelerGrDb.store (lvlGr, std::memory_order_relaxed);
    dialogBiasDb.store (leveler.getLastBiasDb(), std::memory_order_relaxed);
    dialogBiasAsymptoteDb.store (leveler.getBiasAsymptoteDb(), std::memory_order_relaxed);
    gateActive .store (leveler.isGated(),       std::memory_order_relaxed);
    {
        const auto fa = leveler.getFloorActivity();
        floorGateHeldSamples .store (fa.gateHeldSamples,  std::memory_order_relaxed);
        floorHangHeldSamples .store (fa.hangHeldSamples,  std::memory_order_relaxed);
        floorProcessedSamples.store (fa.processedSamples, std::memory_order_relaxed);
    }

    // Vari Comp (v0.7.2) — single-path dual-detector compressor with
    // vari-mu-style RMS release evolution and DBIAS-modulated detector
    // parameters. The old two-instance crossfade architecture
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
    const float* left  = buffer.getReadPointer (0);
    const float* right = nch > 1 ? buffer.getReadPointer (1) : left;
    for (int n = 0; n < numSamples; ++n)
    {
        const float mid = 0.5f * (left[n] + right[n]);
        const float midAbs = std::abs (mid);
        if (midAbs > widebandPeakLin) widebandPeakLin = midAbs;

        // 2-pole LPF cascade
        variCompLfState1 += lfCoef * (mid - variCompLfState1);
        variCompLfState2 += lfCoef * (variCompLfState1 - variCompLfState2);
        const float ax = std::abs (variCompLfState2);
        if (ax > lfPeakLin) lfPeakLin = ax;
    }
    const float lfPeakDb = 20.0f * std::log10 (std::max (lfPeakLin, 1.0e-12f));

    // 1.5 s EMA of LP block peak — short enough to follow program changes,
    // long enough that a single LF hit can stand out by 6+ dB.
    const float blockSec = (srForRamp > 0.0)
        ? (float) (numSamples / srForRamp)
        : 0.001f;
    const float baselineAlpha = 1.0f - std::exp (-blockSec / 1.5f);
    variCompLfBaselineDb += baselineAlpha * (lfPeakDb - variCompLfBaselineDb);

    const float lfEnergy   = lfPeakLin       * lfPeakLin;
    const float totalEnergy = widebandPeakLin * widebandPeakLin;
    const float lfRatio = lfEnergy / std::max (totalEnergy, 1.0e-12f);

    const bool transientSurge = (lfPeakDb - variCompLfBaselineDb) > 12.0f
                             && lfPeakDb > -15.0f
                             && lfRatio > 0.35f;

    // dbiasNorm — the single normalized value driving all DBIAS-modulated
    // detector parameters inside Vari Comp. Ramped per block at 10 ms
    // (surge), 300 ms (engaging dialog), or 150 ms (releasing to music).
    constexpr float dbiasFullScale = 5.0f;   // leveler bias of 5 dB → full dialog endpoint
    // Always auto. A latched voice section takes the voice compressor
    // even when Voice Offset is 0 — the knob only moves the target,
    // it does not switch the ballistics back to music.
    float dbiasNormTarget = leveler.isDialogSection()
        ? 1.0f
        : juce::jlimit (0.0f, 1.0f, leveler.getLastBiasDb() / dbiasFullScale);
    if (transientSurge) dbiasNormTarget = 0.0f;

    const float rampSec = transientSurge                            ? 0.010f
                        : (dbiasNormTarget > variDialogMixState)    ? 0.300f
                        : 0.150f;
    const float rampStep = blockSec / std::max (rampSec, 1.0e-3f);   // blockSec computed once above
    const float dmDelta = dbiasNormTarget - variDialogMixState;
    if      (dmDelta >  rampStep) variDialogMixState += rampStep;
    else if (dmDelta < -rampStep) variDialogMixState -= rampStep;
    else                          variDialogMixState  = dbiasNormTarget;

    // Configure and run the Vari Comp.
    mkc::dsp::VariComp::Params tp;
    tp.amount     = variCompAmt01;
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

    // Output trim before the limiter so the user can pull headroom.
    // Ramped like input trim — automatable, so no block-boundary steps.
    {
        const float outGain = std::exp (ln10over20 * outTrim);
        if (! juce::exactlyEqual (outGain, lastOutTrimGain))
            buffer.applyGainRamp (0, numSamples, lastOutTrimGain, outGain);
        else if (std::abs (outTrim) > 1.0e-6f)
            buffer.applyGain (outGain);
        lastOutTrimGain = outGain;
    }

    // Ceiling limiter. Zero Latency mode applies a same-sample sample-peak
    // clamp (0 latency); True Peak mode runs the oversampled true-peak
    // brickwall. Both limiters sanitize their own input as the input-contract
    // guard for this stage, so a separate pass here is redundant traffic.
    const float limGr = truePeakMode ? truePeakLimiter.process (buffer)
                                     : zeroLatencyLimiter.process (buffer);
    limiterGrDb.store (limGr, std::memory_order_relaxed);

    // Crossfade between the wet chain output and the mode-aligned dry copy
    // (same-sample in Zero Latency, delay-matched in True Peak) based on the
    // smoothed bypass state. 50 ms ramp prevents pops on toggle.
    {
        const double srNow = getSampleRate();
        const float bypassRampStep = (srNow > 0.0)
            ? (float) (1.0 / (srNow * 0.050))
            : 0.001f;
        const float wetTarget = isBypassed ? 0.0f : 1.0f;

        if (freshStartPending)
        {
            // Fresh insert / re-prepare: there is no prior output to click
            // against, so do not fade in from the raw (unlimited) dry copy.
            // Snap straight to the target — active output then passes through
            // the active ceiling limiter from the very first sample, while
            // genuine bypass/passthrough still resolve to the bit-perfect dry
            // copy. The AGC gets a short settling window from a cold start;
            // the user's ceiling does not.
            bypassRamp = wetTarget;
            freshStartPending = false;
        }

        if (juce::exactlyEqual (bypassRamp, wetTarget))
        {
            // Ramp already landed on its target (>99% of runtime) — skip the
            // per-sample mix. Fully active (wet==1) leaves the wet buffer as-is;
            // fully bypassed (wet==0) collapses to the mode-aligned dry copy.
            if (juce::exactlyEqual (wetTarget, 0.0f))
                for (int ch = 0; ch < nch; ++ch)
                    buffer.copyFrom (ch, 0, dryScratch, ch, 0, numSamples);
        }
        else
        {
            for (int n = 0; n < numSamples; ++n)
            {
                const float delta = wetTarget - bypassRamp;
                if      (delta >  bypassRampStep) bypassRamp += bypassRampStep;
                else if (delta < -bypassRampStep) bypassRamp -= bypassRampStep;
                else                              bypassRamp  = wetTarget;

                const float w = bypassRamp;
                const float d = 1.0f - w;
                for (int ch = 0; ch < nch; ++ch)
                {
                    const float wet = buffer.getReadPointer (ch)[n];
                    const float dry = dryScratch.getReadPointer (ch)[n];
                    buffer.getWritePointer (ch)[n] = wet * w + dry * d;
                }
            }
        }
    }

    // Last-resort output guard. This keeps one numerical failure from sending
    // invalid or absurdly large values downstream.
    sanitizeUnsafeSamples (buffer, numSamples);

    // Post-everything peak (sample peak — close enough for display).
    float peak = 0.0f;
    for (int ch = 0; ch < nch; ++ch)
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

    // The three output meters measure the same buffer, so K-weight it once
    // here and hand each meter the per-sample mean-square — three identical
    // filter passes collapse to one. Scratch is sized to the max block in
    // prepareToPlay; clamp defensively in case a host exceeds it.
    const float* metIn[2] {
        buffer.getReadPointer (0),
        nch > 1 ? buffer.getReadPointer (1) : nullptr
    };
    if ((int) meterMsScratch.size() >= numSamples)
    {
        float* ms = meterMsScratch.data();
        for (int n = 0; n < numSamples; ++n)
        {
            float acc = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
            {
                const float k = outputKw.processSample (ch, metIn[ch][n]);
                acc += k * k;
            }
            ms[n] = acc;
        }
        momentaryMeter.processPreWeighted (ms, numSamples);
        shortTermMeter.processPreWeighted (ms, numSamples);
        integratedMeter.processPreWeighted (ms, numSamples);
    }
    else
    {
        // Fallback: oversized block, each meter filters independently.
        momentaryMeter.process (metIn, numSamples);
        shortTermMeter.process (metIn, numSamples);
        integratedMeter.process (metIn, numSamples);
    }
}

juce::ValueTree LivestreamLevelerProcessor::captureFullState()
{
    auto state = apvts.copyState();
    appendInternalParamsToState (state);
    // Stamp the save format so a future version can migrate old sessions
    // deliberately instead of guessing from which params are present.
    // Pre-0.9 saves carry no stamp and read back as version 0.
    // Version 2: under-the-hood range, pull, speed, and vari settings
    // are the factory defaults. Older saves could carry a removed
    // preset (Safe Corporate) that had pulled those down.
    // Version 3: internal limiterMode (0 = Zero Latency, 1 = True Peak);
    // pre-v3 states load as True Peak.
    state.setProperty ("stateVersion", 3, nullptr);
    return state;
}

void LivestreamLevelerProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = captureFullState();
    if (auto xml = std::unique_ptr<juce::XmlElement> (state.createXml()))
        copyXmlToBinary (*xml, destData);
}

void LivestreamLevelerProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    tryApplyState (data, sizeInBytes);
}

bool LivestreamLevelerProcessor::stateNestingTooDeep (const void* data, int sizeInBytes)
{
    if (data == nullptr || sizeInBytes <= 0)
        return false;

    const auto* bytes = static_cast<const unsigned char*> (data);

    // JUCE's copyXmlToBinary prepends an 8-byte header (magic 0x21324356 LE +
    // uint32 length). Skip it so a legitimate payload whose 4-byte length happens
    // to contain "<!" (e.g. 0x0000213c = 8508 bytes) is not rejected as a comment.
    int start = 0;
    if (sizeInBytes > 8
        && bytes[0] == 0x56 && bytes[1] == 0x43
        && bytes[2] == 0x32 && bytes[3] == 0x21)
    {
        start = 8;
    }

    // Index just past the next occurrence of `term` at or after `from`, or sizeInBytes.
    auto skipPast = [&] (int from, const char* term) noexcept
    {
        const int len = (int) std::strlen (term);
        for (int j = from; j + len <= sizeInBytes; ++j)
            if (std::memcmp (bytes + j, term, (size_t) len) == 0)
                return j + len;
        return sizeInBytes;
    };

    int depth = 0;
    for (int i = start; i < sizeInBytes; ++i)
    {
        if (bytes[i] != (unsigned char) '<')
            continue;
        const unsigned char next = (i + 1 < sizeInBytes) ? bytes[i + 1] : 0;

        // Comments, CDATA, DOCTYPE, and whitespace immediately after '<' never
        // appear in our own state: reject fail-closed so "<!--</-->" or
        // "< <!-- > </-->a>" cannot spoof closing tags or desync the scanner.
        if (next == (unsigned char) '!'
            || next == (unsigned char) ' '
            || next == (unsigned char) '\t'
            || next == (unsigned char) '\r'
            || next == (unsigned char) '\n')
            return true;

        // Skip processing instructions (e.g. <?xml ...?>) all the way to "?>"
        // so "</" inside a PI cannot decrement depth.
        if (next == (unsigned char) '?')
        {
            i = skipPast (i + 2, "?>") - 1;
            continue;
        }

        // Closing tag: decrement depth and advance past its '>'.
        if (next == (unsigned char) '/')
        {
            if (depth > 0) --depth;
            i = skipPast (i + 2, ">") - 1;
            continue;
        }
        // Find the tag end, skipping quoted attribute values: a "/>" or ">"
        // inside quotes is not the end of the tag, and treating it as one
        // would let <a x="/>"> pass as self-closing while the parser nests.
        int j = i + 1;
        unsigned char quote = 0;
        while (j < sizeInBytes)
        {
            const unsigned char c = bytes[j];
            if (quote != 0)
            {
                if (c == quote)
                    quote = 0;
            }
            else if (c == (unsigned char) '"' || c == (unsigned char) '\'')
                quote = c;
            else if (c == (unsigned char) '>')
                break;
            ++j;
        }
        // Unclosed quote inside a tag (e.g. "<a '><a>...") is malformed XML
        // and would let subsequent opening tags hide inside the quote state.
        if (quote != 0)
            return true;
        // self-closing ("/>") doesn't nest
        const bool selfClosing = j < sizeInBytes && bytes[j - 1] == (unsigned char) '/';
        if (! selfClosing && ++depth > 512)
            return true;
        i = j;
    }
    return false;
}

bool LivestreamLevelerProcessor::tryApplyState (const void* data, int sizeInBytes, bool isUserPreset)
{
    if (data == nullptr || sizeInBytes <= 0)
        return false;

    // Hostile-project-file guards, applied BEFORE parsing because JUCE's
    // XML parser recurses once per nesting level — a crafted chunk of
    // deeply nested elements is a stack overflow, which is not catchable.
    // (1) Size cap: a legitimate state blob is ~1-2 KB; 64 KB is ~32x
    //     headroom and bounds the pre-scan below.
    if (sizeInBytes > kMaxStateBytes)
        return false;
    // (2) Nesting-depth pre-scan: byte size alone doesn't bound depth
    //     (64 KB of "<a>" is ~20k levels — past a 1 MB Windows stack).
    //     Count opening tags, skipping closers, comments/declarations,
    //     and self-closing tags. 512 is far beyond any legitimate state
    //     document and far below any stack limit.
    if (stateNestingTooDeep (data, sizeInBytes))
        return false;

    auto xml = std::unique_ptr<juce::XmlElement> (getXmlFromBinary (data, sizeInBytes));
    if (xml == nullptr)
        return false;

    auto restored = juce::ValueTree::fromXml (*xml);
    if (! sanitizeRestoredState (restored, *this))
        return false;

    const int stateVersion = (int) restored.getProperty ("stateVersion", 0);
    // User presets preserve the session's active limiterMode so recalling a
    // sound preset never changes reported latency mid-show.
    applyInternalParamsFromState (restored, ! isUserPreset);
    if (stateVersion < 2)
    {
        const char* engineIds[] {
            "speed", "agcRange", "pull", "outTrim",
            "variComp", "variSat", "variMode", "contentMode"
        };
        for (auto* id : engineIds)
            if (auto* p = findParameter (id))
                p->setValueNotifyingHost (p->getDefaultValue());
    }

    if (! isUserPreset)
    {
        // Pre-v3 session state carries no limiterMode PARAM child: preserve
        // the historical True Peak behavior instead of silently dropping old
        // sessions to Zero Latency. Runs before the unknown-PARAM cleanup.
        bool hasLimiterMode = false;
        for (int i = 0; i < restored.getNumChildren(); ++i)
        {
            const auto child = restored.getChild (i);
            if (child.hasType ("PARAM") && child.getProperty ("id").toString() == "limiterMode")
            {
                hasLimiterMode = true;
                break;
            }
        }
        if (! hasLimiterMode && stateVersion < 3)
        {
            if (auto* p = findParameter (pLimiterMode))
                p->setValue (p->getNormalisableRange().convertTo0to1 (1.0f));   // True Peak
        }
        syncLimiterModeFromParam (false);
    }
    for (int i = restored.getNumChildren(); --i >= 0;)
    {
        auto child = restored.getChild (i);
        if (! child.hasType ("PARAM"))
            continue;
        if (apvts.getParameter (child.getProperty ("id").toString()) == nullptr)
            restored.removeChild (i, nullptr);
    }
    apvts.replaceState (restored);
    return true;
}

juce::AudioProcessorEditor* LivestreamLevelerProcessor::createEditor()
{
   #if STREAM_LEVELER_PROCESSOR_TEST
    return nullptr;
   #else
    return new LivestreamLevelerEditor (*this);
   #endif
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new LivestreamLevelerProcessor();
}
