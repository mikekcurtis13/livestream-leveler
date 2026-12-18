#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "BetaConfig.h"
#include "LicenseGate.h"
#include "TrialConfig.h"
#include "dsp/AgcLoop.h"
#include "dsp/SpectralFlatness.h"
#include "dsp/VariComp.h"
#include "dsp/LoudnessMeter.h"
#include "dsp/VariSaturator.h"
#include "dsp/TruePeakLimiter.h"
#include "dsp/ZeroLatencyLimiter.h"

#include <vector>

namespace mkc { class OscBridge; }   // forward decl; impl in OscBridge.h, lives behind a unique_ptr below

class LivestreamLevelerProcessor final : public juce::AudioProcessor
{
public:
    LivestreamLevelerProcessor();
    ~LivestreamLevelerProcessor() override;     // defined in .cpp so the unique_ptr<OscBridge> destructor sees the full type

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock         (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override            { return JucePlugin_Name; }
    bool acceptsMidi()  const override                     { return false; }
    bool producesMidi() const override                     { return false; }
    bool isMidiEffect() const override                     { return false; }
    double getTailLengthSeconds() const override           { return 0.0; }

    int getNumPrograms() override                          { return 1; }
    int getCurrentProgram() override                       { return 0; }
    void setCurrentProgram (int) override                  {}
    const juce::String getProgramName (int) override       { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;
    // Full state (host params + internal params + version stamp) as a
    // ValueTree — exactly what getStateInformation serializes. Exposed so
    // the editor can snapshot on preset load and detect later edits.
    juce::ValueTree captureFullState();

    juce::AudioProcessorValueTreeState apvts;

    // Host APVTS first, then internal (non-hosted) params. Gig Performer
    // and other hosts list every AudioProcessor parameter, even when
    // isAutomatable() is false — so Speed / Range / etc. live here.
    juce::RangedAudioParameter* findParameter (const juce::String& id);
    const juce::RangedAudioParameter* findParameter (const juce::String& id) const;

    float getMomentaryLufs() const noexcept { return momentaryMeter.getMomentaryLufs(); }   // 400 ms (M)
    float getShortTermLufs() const noexcept { return shortTermMeter.getMomentaryLufs(); }   // 3 s (S)
    // Short-term LUFS tapped post-input-trim, pre-AGC. Drives the IN half
    // of the split LUFS bar so the operator can dial Input Trim to land
    // the source at target before the AGC does its work. Same 3 s window
    // as the OUT-side short-term so the two halves are directly comparable.
    float getInputShortTermLufs() const noexcept { return inputShortTermMeter.getMomentaryLufs(); }
    // Gated integrated loudness (BS.1770-4) since instantiation or the
    // last reset — the number streaming platforms actually normalize on.
    // Drives the INTEGRATED hero readout; reset by clicking it.
    float getIntegratedLufs()    const noexcept { return integratedMeter.getIntegratedLufs(); }
    int   getIntegratedSeconds() const noexcept { return integratedMeter.getElapsedSeconds(); }
    void  resetIntegratedLoudness() noexcept    { integratedMeter.requestReset(); }
    float getLevelerGrDb()   const noexcept { return levelerGrDb.load (std::memory_order_relaxed); }
    float getDialogBiasDb()  const noexcept { return dialogBiasDb.load (std::memory_order_relaxed); }
    // Ungated/unsmoothed bias the AGC is converging toward on the current
    // content. Learn averages against this — the live bias lags it by the
    // dialog-section latch plus the bias attack, which made a spoken learn
    // window calibrate to TRGT instead of the VBIAS line.
    float getDialogBiasAsymptoteDb() const noexcept { return dialogBiasAsymptoteDb.load (std::memory_order_relaxed); }
    float getVariGrDb()      const noexcept { return variGrDb.load (std::memory_order_relaxed); }
    float getLimiterGrDb()   const noexcept { return limiterGrDb.load (std::memory_order_relaxed); }

    // Active limiter mode (0 = Zero Latency, 1 = True Peak).
    // Session-scoped setting (persisted in session state, untouched by presets).
    // Message-thread safe (atomic).
    int getActiveLimiterMode() const noexcept
    {
        return activeLimiterMode.load (std::memory_order_relaxed);
    }
    int getTruePeakLatencySamples() const noexcept
    {
        return preparedTruePeakLatency.load (std::memory_order_relaxed);
    }
    // Message-thread setter used by the editor menu: updates the internal
    // limiterMode choice without firing invalid host gestures on an unattached
    // parameter, notifies the host of latency/dirty-state changes, and hands
    // off the mode transition atomically to the audio thread.
    void setLimiterMode (int modeIndex, bool notifyHostDirty = true);
    float getVariSatLevel()  const noexcept { return variSatLevel.load (std::memory_order_relaxed); }
    float getOutputPeakDb()  const noexcept { return outputPeakDb.load(std::memory_order_relaxed); }
    bool  isGateActive()     const noexcept { return gateActive.load (std::memory_order_relaxed); }
    // Floor activity as running sample tallies, for the UI's duty-cycle
    // wash — a closed gate and the spoken word-hole hang counted apart so
    // the editor can weight them differently. The three loads can tear
    // against each other by one block; the editor clamps the resulting
    // duty, which beats locking for a 30 Hz meter.
    mkc::dsp::AgcLoop::FloorActivity getFloorActivity() const noexcept
    {
        return { floorGateHeldSamples .load (std::memory_order_relaxed),
                 floorHangHeldSamples .load (std::memory_order_relaxed),
                 floorProcessedSamples.load (std::memory_order_relaxed) };
    }
    // 0..1 dialog-modulation amount currently applied to the Vari Comp
    // (smoothed dbiasNorm). Editor reads this each tick to lerp the
    // Vari Comp knob's fill colour between music (coral) and dialog
    // (teal). 0 = full music endpoint, 1 = full dialog endpoint.
    float getVariDialogMix() const noexcept { return variDialogMix.load (std::memory_order_relaxed); }

    bool  isBetaExpired()    const noexcept { return betaExpired.load (std::memory_order_relaxed); }
    void  refreshBetaExpiration() noexcept  { betaExpired.store (mkc::beta::isExpired(), std::memory_order_relaxed); }

    bool         isLicensed()    const noexcept { return licensed.load (std::memory_order_relaxed); }
    juce::String getTesterName() const;

    // Activation result. Carries the seat status back from the
    // keyserver so the editor can show "Activated 2 of 2" or a
    // soft-limit warning. For SLVL- (legacy beta) keys the network
    // call is skipped — those keys aren't machine-bound — and the
    // seat fields land at -1/-1 to signal "not applicable".
    struct ActivationResult
    {
        bool         ok          { false };
        juce::String errorMessage;
        juce::String slug;
        juce::String nonce;
        int          seatCount   { -1 };   // -1 = not applicable (e.g. SLVL- key)
        int          seatLimit   { -1 };   // -1 = unlimited (MKCL- with seatLimit=0) or not applicable
        bool         withinLimit { true };
        // Verified ACTV- token from the server (set only when ok). Carried
        // here so the persistence stage doesn't re-touch the raw JSON.
        juce::String activationToken;
    };

    // Pure parse + validation stage of the /activate response, factored
    // out of performNetworkActivation so tests can drive it with hostile
    // bodies (malformed JSON, HTML error pages, forged tokens, absurd
    // seat values). statusCode/responseBody come from the size-capped
    // network read; localSlug/localNonce/machineId are what the returned
    // token must verify against. Never exposes the raw body to the user.
    static ActivationResult parseActivationResponse (int statusCode,
                                                     const juce::String& responseBody,
                                                     const juce::String& localSlug,
                                                     const juce::String& localNonce,
                                                     const juce::String& machineId);

    // Range/type guard for a seat field from the (untrusted) server JSON:
    // finite number in [0, 10000] or the fallback.
    static int sanitizeSeatField (const juce::var& value, int fallback) noexcept;
    // Async activation (v0.9.1). The old blocking tryActivate() did network
    // I/O on the message thread, freezing the host UI, every plugin editor,
    // and the OSC bridge for 10-20 s when the activation server was slow or
    // unreachable — and a venue with no internet is exactly where users
    // activate. startActivation keeps local key validation synchronous
    // (instant feedback for typos and SLVL- legacy keys, no network) and
    // runs the MKCL- POST + token verification + license-file writes on a
    // detached worker that captures everything by value and touches no
    // processor state. The completion always fires on the message thread —
    // synchronously for locally-resolved keys.
    //
    // The processor commits the license itself via applyActivationResult
    // (local path before the completion; network path from the worker's
    // message-thread callback, guarded by WeakReference so a closed
    // editor cannot drop a successful disk-persisted activation). The
    // editor completion is UI-only.
    void startActivation (const juce::String& enteredKey,
                          std::function<void (const ActivationResult&)> completion);
    void applyActivationResult (const ActivationResult& result);

    // Deactivation result. ok means the keyserver accepted the release
    // (including idempotent already-gone) and local license files were
    // wiped. Failures leave disk + in-memory license untouched.
    struct DeactivationResult
    {
        bool         ok { false };
        juce::String errorMessage;
    };

    // Release this machine's seat on the keyserver, then clear local
    // license files. Only for stored MKCL- keys (machine-bound). Runs
    // the POST off the message thread; completion fires on the message
    // thread. Fail-closed: network/server errors do not wipe local files.
    void startDeactivation (std::function<void (const DeactivationResult&)> completion);
    void applyDeactivationResult (const DeactivationResult& result);

    // Pure resolve stage for /deactivate: verify the stored ACTV- token,
    // confirm it matches this machine (current or legacy ID), and return
    // the token's embedded machine ID — the seat key on the server.
    // Empty return + errorMessage on failure. Factored for unit tests.
    static juce::String resolveDeactivationMachineId (const juce::String& tokenText,
                                                      const juce::String& storedKey,
                                                      juce::String& errorMessage);

    // True while a deactivate POST is in flight (header tag ignores
    // re-clicks; editor can show a busy affordance).
    bool isDeactivationBusy() const noexcept
    {
        return deactivationBusy.load (std::memory_order_relaxed);
    }

    // Live seat info for the header readout. -1/-1 if the current
    // license is SLVL- (no machine binding) or no activation has
    // happened in this process yet.
    int  getSeatCount() const noexcept { return seatCount.load (std::memory_order_relaxed); }
    int  getSeatLimit() const noexcept { return seatLimit.load (std::memory_order_relaxed); }
    bool isOverSeatLimit() const noexcept
    {
        const int lim = seatLimit.load (std::memory_order_relaxed);
        const int cnt = seatCount.load (std::memory_order_relaxed);
        return lim > 0 && cnt > lim;
    }

    // 14-day calendar trial. Clock starts only when the operator clicks
    // "Start 14-day trial" in the overlay (persisted beside license.key).
    // Until then — and again after the 14 days — audio passes through
    // unchanged so a live feed never goes silent. Licensed users skip
    // the trial machinery entirely. Method names keep the historical
    // "demo" wording (OSC state strings, existing tests).
    bool        isTrialStarted()     const noexcept;
    bool        isTrialTampered()    const noexcept { return trialTampered.load (std::memory_order_relaxed); }
    juce::int64 getDemoRemainingMs() const noexcept;   // 0 if not started / expired
    bool        isDemoExpired()      const noexcept;   // true only after a started trial ends
    bool        shouldPassthrough()  const noexcept
    {
        // Unlicensed + (never started OR past 14 days) → dry passthrough.
        return isBetaExpired()
            || (! isLicensed() && (! isTrialStarted() || isDemoExpired()));
    }
    // Stamp trial.start = now and persist. No-op if already started.
    void startTrial();

#if STREAM_LEVELER_PROCESSOR_TEST
    // Test-only hooks. Trial state is in-memory under the test build
    // (no disk writes — see loadTrialState), so expired-trial tests flip
    // a flag instead of waiting 14 days. License state must be
    // controllable regardless of any license.key on the build machine.
    void setLicensedForTest (bool b) noexcept { licensed.store (b, std::memory_order_relaxed); }
    void forceDemoExpiredForTest()   noexcept { forceTrialExpiredForTest = true; }
    void setTrialTamperedForTest (bool b) noexcept { trialTampered.store (b, std::memory_order_relaxed); }
    int samplesUntilDetectorHopForTest() const noexcept { return flatness.samplesUntilNextHop(); }
    // Offline renderer only: pin AGC max boost without changing Range/cut.
    // Negative leaves the Range × 2.0 mapping in place.
    void setOfflineMaxBoostDb (float db) noexcept { offlineMaxBoostDb = db; }
    // Preset tests must not write into the build machine's real app-data
    // folder; point this at a temp dir. Invalid File clears the override.
    static void setUserPresetDirectoryForTest (const juce::File& dir);
   #endif

    // User presets — named snapshots of the full state, one file per preset
    // under .../StreamLeveler/Presets. Save/load reuse getStateInformation /
    // setStateInformation, so a preset inherits the same hostile-input guards
    // (size cap, nesting pre-scan, sanitize) as a host project file.
    static juce::File        getUserPresetDirectory();
    static juce::StringArray getUserPresetNames();
    // Default name for Save As: "New Preset", bumped to "New Preset 2", ...
    // while a preset of that name already exists.
    static juce::String      makeUniqueUserPresetName();
    bool        saveUserPreset (const juce::String& name);
    bool        loadUserPreset (const juce::String& name);
    bool        deleteUserPreset (const juce::String& name);
    // Trim, strip path separators / illegal filename characters, cap length.
    // Empty result means the name is unusable.
    static juce::String      sanitizeUserPresetName (const juce::String& raw);
    // Nesting-depth pre-scan for state/preset blobs, run before JUCE's
    // recursive XML parser. True when the data nests deeper than 512.
    static bool stateNestingTooDeep (const void* data, int sizeInBytes);

    static juce::File getLicenseFile();
    static juce::File getActivationTokenFile();   // sibling file in the same dir, holds the ACTV- token
    static juce::File getActivationSeatsFile();   // sibling file storing seat count + limit (e.g. "1|2") so the header tag survives a fresh plugin launch without a network round-trip
    static juce::File getTrialStateFile();        // sibling: opt-in start + last-seen watermark for the 14-day trial

private:
    // Local (no-network) stage of activation: legacy SLVL- keys, malformed
    // keys, and machine-id failures resolve here. Returns true when result
    // is complete; false when an MKCL- key needs the network stage, with
    // the validated slug/nonce captured for the worker.
    bool activateLocally (const juce::String& enteredKey,
                          ActivationResult& result,
                          juce::String& slugOut,
                          juce::String& nonceOut);
    // Owned workers that run network stages off the message thread. Defined
    // in the .cpp; the processor owns them so they can't outlive the plugin
    // module. At most one of activate/deactivate is in flight.
    class ActivationWorker;
    class DeactivationWorker;

    // Network stage. STATIC on purpose: runs on the worker thread, so it must
    // not touch processor members — everything arrives by value and the file
    // paths it writes are static. `worker` is used only to publish the in-flight
    // WebInputStream for cancellation and to poll threadShouldExit().
    static ActivationResult performNetworkActivation (juce::String trimmedKey,
                                                      juce::String machineId,
                                                      juce::String localSlug,
                                                      juce::String localNonce,
                                                      ActivationWorker& worker);

    // Network deactivate + local wipe. STATIC for the same reasons as
    // performNetworkActivation. On ok response, deletes license.key,
    // activation.token, and activation.seats (leaves trial.state alone).
    static DeactivationResult performNetworkDeactivation (juce::String trimmedKey,
                                                          juce::String machineId,
                                                          DeactivationWorker& worker);

    void processInternal (juce::AudioBuffer<float>&, bool isBypassed);
    void processInternalChunk (juce::AudioBuffer<float>&, bool isBypassed);
    // Capture the latency-matched dry signal into dryScratch and advance the
    // delay line. Used in True Peak mode only (Zero Latency uses same-sample
    // captureDry). Shared by the demo-passthrough branch and the main path.
    void captureDryDelay (const juce::AudioBuffer<float>& buffer, int numSamples);
    // Capture the dry input at the current sample position (Zero Latency mode).
    void captureDry (const juce::AudioBuffer<float>& buffer, int numSamples);
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    void createInternalParams();
    void appendInternalParamsToState (juce::ValueTree&) const;
    void applyInternalParamsFromState (const juce::ValueTree&, bool includeLimiterMode = true);
    void syncLimiterModeFromParam (bool notifyHostDirty);
    // Shared by setStateInformation and loadUserPreset: size cap, nesting
    // pre-scan, parse, sanitize, apply. False when the data was rejected.
    // User presets preserve the session's active limiterMode.
    bool tryApplyState (const void* data, int sizeInBytes, bool isUserPreset = false);
    juce::OwnedArray<juce::RangedAudioParameter> internalParams;

    // OSC control surface for Bitfocus Companion.
    // Owned by the processor so the surface survives editor open/close.
    // Forward-declared above this class to keep juce_osc out of every
    // translation unit that pulls in this header.
    std::unique_ptr<mkc::OscBridge> oscBridge;

    mkc::dsp::AgcLoop         leveler;
    mkc::dsp::SpectralFlatness flatness;     // 500-4k FFT flatness → leveler harmonicity gate (v0.8.5)
    mkc::dsp::VariComp        vari;          // single-path dual-detector + vari-mu RMS (v0.7.2)
    mkc::dsp::VariSaturator   variSat;
    mkc::dsp::ZeroLatencyLimiter zeroLatencyLimiter;
    mkc::dsp::TruePeakLimiter    truePeakLimiter;
    std::atomic<int>             requestedLimiterMode    { 1 };   // target mode written on message thread
    std::atomic<int>             activeLimiterMode       { 1 };   // mode visible to editor (0 = Zero Latency, 1 = True Peak)
    std::atomic<int>             preparedTruePeakLatency { 0 };   // true-peak latency latched in prepareToPlay
    std::atomic<bool>            hasPrepared             { false };
    int                          audioLimiterMode        { 1 };   // audio-thread-only active mode
    mkc::dsp::LoudnessMeter   momentaryMeter;        // 400 ms — for the bouncing M readout
    mkc::dsp::LoudnessMeter   shortTermMeter;        // 3 s   — for the smoother S readout (drives OUT half of LUFS bar)
    mkc::dsp::LoudnessMeter   inputShortTermMeter;   // 3 s, tapped post-trim/pre-AGC — drives IN half of LUFS bar
    mkc::dsp::IntegratedLoudnessMeter integratedMeter;   // gated integrated since reset — drives the INTEGRATED hero readout

    // The three OUTPUT meters above (M, S, integrated) all measure the same
    // post-chain buffer, so they share one K-weighting pass: this filter and
    // scratch produce the per-sample mean-square once and feed all three via
    // processPreWeighted(). inputShortTermMeter taps a different point and
    // keeps its own filter.
    mkc::dsp::KWeighting      outputKw;
    std::vector<float>        meterMsScratch;

    std::atomic<float> levelerGrDb  {0.0f};
    std::atomic<float> dialogBiasDb {0.0f};
    std::atomic<float> dialogBiasAsymptoteDb {0.0f};
    std::atomic<float> variGrDb     {0.0f};
    std::atomic<float> limiterGrDb  {0.0f};
    std::atomic<float> variSatLevel {0.0f};   // Vari Sat residue envelope (linear), drives editor glow
    std::atomic<float> outputPeakDb {-100.0f};
    std::atomic<bool>  gateActive   {false};
    // Running mirrors of AgcLoop::FloorActivity. Never cleared on reset —
    // the UI reads deltas, and the leveler stops advancing them while
    // passthrough is active, which zeroes the duty on its own.
    std::atomic<std::uint32_t> floorGateHeldSamples  {0};
    std::atomic<std::uint32_t> floorHangHeldSamples  {0};
    std::atomic<std::uint32_t> floorProcessedSamples {0};
    // Smoothed dialog-modulation amount (dbiasNorm), 0 = music endpoint,
    // 1 = dialog endpoint. Updated by processInternal each block from
    // leveler bias / Vari Mode pill / LF surge override, ramped per
    // block at 10 ms (surge), 300 ms (engaging dialog), or 150 ms
    // (releasing back to music). Same value drives the comp's detector
    // parameters and the editor's knob colour.
    std::atomic<float> variDialogMix {0.0f};
    float              variDialogMixState {0.0f};   // audio-thread state for the ramp
    // Low-pass filtered detector state used to spot music walk-ons during
    // dialog sections. The audio path stays full-band; this is purely a
    // sidechain to override the bias-driven dialog modulation. Walk-ons
    // almost always have a big LF hit (kick/sub), and voice has minimal
    // energy below ~80 Hz, so an LF surge above a slow-tracked baseline
    // forces the Vari Comp's dbiasNorm to 0 (music endpoint) in 10 ms
    // regardless of bias state.
    // Two-pole LPF state (cascade of two 1-pole stages) for the surge
    // detector. 2-pole at 60 Hz gives 12 dB/oct rolloff, attenuating voice
    // fundamentals (85-180 Hz) by 5-18 dB while passing kick/sub (50-80 Hz)
    // cleanly.
    float              variCompLfState1       {0.0f};
    float              variCompLfState2       {0.0f};
    float              variCompLfBaselineDb   {-50.0f}; // slow EMA of LP block peak
    std::atomic<bool>  betaExpired  {false};
    std::atomic<bool>  licensed     {false};

    // Machine-binding state — populated only for MKCL- (paid) keys.
    // The seat counts come from the keyserver's /activate response
    // and surface in the header so users see "2 of 2" or an over-
    // limit warning. -1 sentinels mean "not applicable" (SLVL- key
    // or no activation has happened yet this session).
    std::atomic<int>   seatCount    { -1 };
    std::atomic<int>   seatLimit    { -1 };
    juce::String       cachedMachineId;

    // Owns the in-flight license network workers (at most one of each).
    // Cancelled + joined before a replacement and in the destructor so a
    // worker can never outlive this processor or the plugin module.
    // If the non-killing wait times out, the unique_ptr is parked here and
    // joined with an unbounded wait in the destructor — deleting a live
    // Thread is a host crash, leaking it across unload is a use-after-free.
    void stopActivationWorker (int timeoutMs);
    void stopDeactivationWorker (int timeoutMs);
    std::unique_ptr<ActivationWorker>   activationWorker;
    std::unique_ptr<DeactivationWorker> deactivationWorker;
    std::vector<std::unique_ptr<ActivationWorker>>   abandonedActivationWorkers;
    std::vector<std::unique_ptr<DeactivationWorker>> abandonedDeactivationWorkers;
    std::atomic<bool>     deactivationBusy  { false };
    // Bumped when an activate is cancelled/replaced (or a deactivate
    // supersedes it) so a late worker cannot write license files or
    // commit in-memory state for a newer request. Activation workers
    // re-check this immediately before every file write.
    std::atomic<uint32_t> activationEpoch { 0 };
    // Bumped when a deactivate is cancelled/replaced so a late callAsync
    // from the old worker cannot clear busy or wipe in-memory state for
    // a newer request.
    std::atomic<uint32_t> deactivationEpoch { 0 };

    // 14-day calendar trial. Loaded at construction; lastSeen refreshes
    // on that load when a trial was previously started. startTrial()
    // re-reads disk and adopts an existing start before minting (so a
    // second instance cannot restart the clock). Message thread writes;
    // audio thread reads via shouldPassthrough() — atomics, same pattern
    // as licensed.
    void loadTrialState();
    void writeTrialState() const;
    std::atomic<juce::int64> trialStartMs    { 0 };
    std::atomic<juce::int64> trialLastSeenMs { 0 };
    std::atomic<bool>        trialTampered   { false };
   #if STREAM_LEVELER_PROCESSOR_TEST
    bool        forceTrialExpiredForTest { false };
    float       offlineMaxBoostDb { -1.0f };
   #endif

    // Read on the audio thread when audio passthrough is needed (rare); read
    // on the message thread by the editor for the header welcome line.
    // Mutated only on the message thread inside applyActivationResult().
    // The string is never freed/reassigned during processBlock, so a
    // snapshot read at the top of the editor's timerCallback is safe.
    juce::String       testerName;

    // Slow-decay peak hold for the PEAK readout (audio thread only).
    float heldPeakDb {-100.0f};

    // Mode-aligned dry passthrough so that during bypass the output is
    // bit-perfect input, and the DSP detectors keep running in the
    // background. True Peak uses the delay line matched to the true-peak
    // limiter's latency; Zero Latency captures same-sample into dryScratch. Smoothed
    // bypass ramp prevents pops on toggle.
    juce::AudioBuffer<float> dryDelayBuf;
    int   dryDelayPos    {0};
    int   dryDelayLength {0};
    juce::AudioBuffer<float> dryScratch;
    juce::AudioBuffer<float> dualMonoScratch;
    float bypassRamp {0.0f};

    // Set on prepareToPlay. A fresh insert/re-prepare has no prior output to
    // click against, so the first block must not fade in from the raw
    // (unlimited) dry copy — active output snaps straight to wet so the
    // active ceiling applies from the first emitted sample. Genuine
    // bypass/passthrough still land on the bit-perfect dry copy.
    bool freshStartPending { false };

    // Expired-passthrough bookkeeping (audio thread only). While the demo/
    // beta expiry memcpy branch is active the wet chain is skipped entirely,
    // so its AGC/detector state stays frozen at whatever was playing when
    // the fade-out landed. wetChainStale marks that; the first block after
    // activation resets the chain and holds the output dry for
    // wetPrerollSamplesLeft so the detectors re-converge on the CURRENT
    // program before the 50 ms fade-in starts.
    bool wetChainStale { false };
    int  wetPrerollSamplesLeft { 0 };

    // Trim gains applied to the previous block (linear). Input trim is
    // host-automatable; output trim is internal. A moving value is ramped
    // across the block from these instead of stepping at the block
    // boundary (zipper noise).
    float lastInTrimGain  { 1.0f };
    float lastOutTrimGain { 1.0f };

    // Speed→ballistics mapping cache. The log10/pow map only depends on
    // the Speed knob, so recompute it on change instead of every block.
    float cachedSpeedNorm { -1.0f };
    float cachedAttMs     { 0.0f };
    float cachedRelMs     { 0.0f };

    // Parameters read on the audio thread. Resolving them by id each block
    // builds a juce::String and does a hash lookup inside the audio callback;
    // resolve the pointers once in the constructor instead. Parameters are
    // created before playback starts and never replaced, so the pointers stay
    // valid for the processor's lifetime (nullptr only if a lookup ever
    // misses, which the read helpers treat as "use fallback").
    struct AudioParamCache
    {
        juce::RangedAudioParameter* inTrim    { nullptr };
        juce::RangedAudioParameter* outTrim   { nullptr };
        juce::RangedAudioParameter* target    { nullptr };
        juce::RangedAudioParameter* speed     { nullptr };
        juce::RangedAudioParameter* floor     { nullptr };
        juce::RangedAudioParameter* agcRange  { nullptr };
        juce::RangedAudioParameter* pull      { nullptr };
        juce::RangedAudioParameter* voiceBias { nullptr };
        juce::RangedAudioParameter* truePeak  { nullptr };
        juce::RangedAudioParameter* limiterMode { nullptr };
        juce::RangedAudioParameter* variComp  { nullptr };
        juce::RangedAudioParameter* variSat   { nullptr };
        juce::RangedAudioParameter* bypass    { nullptr };
    };
    AudioParamCache audioParams;
    void cacheAudioParamPointers() noexcept;

    // The activation worker's message-thread completion holds a WeakReference to
    // commit the license only while this processor is still alive.
    JUCE_DECLARE_WEAK_REFERENCEABLE (LivestreamLevelerProcessor)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LivestreamLevelerProcessor)
};
