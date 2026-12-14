// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Michael Curtis (Produced by mkc)
#pragma once

#include "DspSafety.h"
#include "KWeighting.h"

// For juce::exactlyEqual — keeps this header self-contained for targets
// that include it before any JUCE header (StreamLevelerBench did, and
// broke the moment exactlyEqual arrived here).
#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace mkc::dsp
{
// Single broadband AGC loop:
//   K-weighted detector  →  smoothed mean-square  →  dB-domain ballistics  →  gain.
//
// A built-in noise gate freezes the gain integrator when the K-weighted
// loudness falls below `gateLufs` (with a small hysteresis). This stops the
// AGC from "sucking up" room ambience between cues.
class AgcLoop
{
    static constexpr float kLn10Over20 = 0.11512925465f;
    static constexpr float kLufsOffset = -0.691f;
    static constexpr float kMinMeanSquare = 1.0e-12f;
    static constexpr float kMinPeakLin = 1.0e-6f;
    // Ride/floor still want current voice evidence (kDialogRideVoiceActive).
    // Section-gap freeze is wider: it uses the bias sure/unsure band so
    // sung inter-phrase holes (score ~0.17–0.35, Mosaic Pat 13:44) freeze
    // instead of re-boosting. Prayer/sermon stay above kBiasSureScore while
    // sounding, so they still lift.
    static constexpr float kDialogRideVoiceActive = 0.45f;
    // Section entry. Keep > 0.5 so the centerWeight floor cannot latch a
    // section on wide-stereo voice by itself (see updateDialogScoreState).
    static constexpr float kSectionEngageScore = 0.55f;
    // Consecutive scoreEnv >= kSectionEngageScore required to enter a
    // section. 1.5 s let Mosaic Pat (sung over pad after long prayer,
    // musicCtx ≈ 0 so gap veto is off) latch on 1.57–2.00 s score bursts
    // between 7:47 dump and 8:29 band-in. Keep-speech first runs are much
    // longer (prayer 5.8 s+, Michaela 14.9 s, dry talk 26 s), so 2.5 s
    // blocks those bursts. Cost is ~+1 s on a cold first-sentence latch.
    static constexpr float kSectionEngageHoldSec = 2.5f;
    // Band-onset used to fire at speechFrac < 0.78, which is inside the
    // speech-over-pad flicker band (Aug 15 Michaela prayer: median 0.89,
    // false dumps at 0.75–0.78 while still at show level). 0.74 is the
    // same corner as beddedSpeechFrac — a real song start (Mosaic
    // prechorus first 8 s, median ~0.70) still qualifies; a pad under
    // prayer does not. The 1 s ambiguous exit additionally requires
    // speechFrac below kAmbiguousExitSpeechFrac so high-sf prayer cannot
    // take the sung-over-pad path. The same loudness floor is shared with
    // the 1 s ambiguous exit: quiet post-song prayer (Mosaic Chaney→Pat
    // 19:36) collapses speechFrac toward 0 at the noise floor, which is
    // not sung-over-pad. Without this guard the section dumped in 1 s,
    // music-quiet held him down, then a re-latch at 20:09 rode the next
    // phrase up in one grab at 20:21. Show-level sung-over-pad still
    // sits above −25 LUFS and still qualifies.
    static constexpr float kBandOnsetSpeechFrac = 0.74f;
    static constexpr float kBandOnsetLufs = -25.0f;
    // After a long spoken section (musicCtx low), a quiet piano/pad intro
    // will not reach the show-level −25 LUFS guard on the slow detector
    // (Springdale 1:02 first piano I=−25.5, LRA low −31.5; the loudest
    // left-hand hit is what finally crossed −25 and dumped 0.75 s later
    // into the right-hand register). −33 catches that intro. Post-song
    // prayer keeps musicCtx high and still uses kBandOnsetLufs, so a
    // collapsed-sf pause at the noise floor cannot take this path.
    static constexpr float kPostSpeechBandOnsetLufs = -33.0f;
    static constexpr float kAmbiguousExitSpeechFrac = 0.80f;
    // Instant (per-sample) speech-band fraction that still counts as
    // "talking" when applause has frozen the LUFS envelope. These are
    // raw frame ratios, not the smoothed speechFrac / centerDominance
    // envelopes — kVoiceLikeMinCenter is a duty cycle on envMs, not
    // the 0.85/0.95 centerDom gate. Clap trains sit well below this;
    // dry voice sits well above. Used so leftover boost can come down
    // on show-level speech without letting applause drag the ride.
    static constexpr float kVoiceLikeSpeechFrac = 0.85f;
    static constexpr float kVoiceLikeMinCenter = 0.70f;
    // Instant applauseTarget below this is "not a clap" — same floor as
    // applauseCandidateNow in updateDialogScoreState.
    static constexpr float kVoiceLikeMaxApplause = 0.03f;
    // Bias amount is a 0.10-wide smoothstep around engage, not a linear
    // scoreEnv multiply. Linear parked the meter at half-scale whenever
    // score sat in the 0.25–0.55 ambiguous band (inherited music tails,
    // 27:52-style holds). Below kBiasUnsureScore the meter stays dark;
    // at/above kBiasSureScore it is full DBIAS. Spoken/sermon scoreEnv
    // already sits well above 0.60, so they snap on rather than hang.
    static constexpr float kBiasUnsureScore = 0.50f;
    static constexpr float kBiasSureScore = 0.60f;
    // Gap-depth veto corners (updateDialogScoreState). Articulated speech
    // windows measure ≥ 0.93; held sung vowels sit ~0.79. Below
    // kGapDepthLow is sung; above kGapDepthHigh is spoken. The sung-boost
    // brake in updateGainRide splits the same two classes but reads mod
    // depth and speech-band fraction, not gap depth — don't wire it here
    // expecting the numbers to carry over.
    static constexpr float kGapDepthLow  = 0.82f;
    static constexpr float kGapDepthHigh = 0.92f;

    static float finiteOr (float value, float fallback) noexcept
    {
        return std::isfinite (value) ? value : fallback;
    }

    static float timeCoef (double sampleRate, double seconds) noexcept
    {
        return (float) std::exp (-1.0 / (sampleRate * seconds));
    }

    static float freqCoef (double sampleRate, double hz) noexcept
    {
        return (float) std::exp (-2.0 * M_PI * hz / sampleRate);
    }

    static float smoothToward (float current, float coef, float target) noexcept
    {
        return coef * current + (1.0f - coef) * target;
    }

    // Double-precision twin used by the multi-second LUFS accumulators below.
    // Their step is ~1e-7 of a value near −23; in float that is only ~1–2 ULP,
    // so the EMA stalls short of the target and long sessions drift. double
    // gives the accumulation the headroom it needs without touching the audio
    // path (which stays float).
    static double smoothToward (double current, double coef, double target) noexcept
    {
        return coef * current + (1.0 - coef) * target;
    }

    // EMA step parameterized by (1−coef) instead of coef. For multi-second time
    // constants at high sample rates, coef sits so close to 1.0 that float can't
    // resolve it — at 384 kHz timeCoef(·,30) and timeCoef(·,45) round to the
    // SAME float, collapsing distinct dwell times. (1−coef) is ~1e-7 there and
    // keeps full float precision. Algebraically identical to smoothToward.
    static float smoothTowardOM (float current, float oneMinusCoef, float target) noexcept
    {
        return current + oneMinusCoef * (target - current);
    }

    static double smoothTowardOM (double current, double oneMinusCoef, double target) noexcept
    {
        return current + oneMinusCoef * (target - current);
    }

    // Returned in double so the (1−coef) delivered to the double-precision
    // accumulators keeps its resolution. Callers that store into a float state
    // convert implicitly.
    static double oneMinusTimeCoef (double sampleRate, double seconds) noexcept
    {
        return 1.0 - std::exp (-1.0 / (sampleRate * seconds));
    }

    static float lufsFromMeanSquare (float meanSquare) noexcept
    {
        return kLufsOffset + 10.0f * std::log10 (std::max (meanSquare, kMinMeanSquare));
    }

    static float dbFromPower (float power) noexcept
    {
        return 10.0f * std::log10 (std::max (power, kMinMeanSquare));
    }

    static float dbFromPeak (float peak) noexcept
    {
        return 20.0f * std::log10 (std::max (peak, kMinPeakLin));
    }

    static float normalise01 (float value, float low, float high) noexcept
    {
        return std::clamp ((value - low) / (high - low), 0.0f, 1.0f);
    }

    // Hermite smoothstep over [low, high]: 0 below, 1 above, S-curve between
    // with zero slope at both ends. Used to replace hard scoreEnv thresholds
    // with knee-free crossfades so the gain target has no step discontinuity.
    static float smoothstep01 (float value, float low, float high) noexcept
    {
        const float t = normalise01 (value, low, high);
        return t * t * (3.0f - 2.0f * t);
    }

    struct DetectorFrame
    {
        float lufs = -120.0f;
        float gateLufs = -120.0f;
        float msInst = 0.0f;
        float instSpeechFrac = 0.0f;
        float instApplause = 0.0f;
        float instCenter = 1.0f;
    };

    struct DialogScoreFrame
    {
        float speechFrac = 0.0f;
        float centerGate = 1.0f;
    };

public:
    // DBIAS modulation: intimate dialog (sparseness ≈ 1) reduces the
    // knob by this fraction so quiet prayer gets extra lift when the
    // gate was eating words. Was 0.55; with Floor −50 and a 300 ms
    // spoken hang those words already reach the rider, so relief is
    // 25% — still a little extra vs projected, not a shove toward TRGT.
    // Projected dialog (sparseness=0) keeps the full knob so it still
    // sits below the band. Shared with the sparse-scaled bias
    // assertion in the test suite.
    static constexpr float kIntimateBiasRelief = 0.25f;

    struct Params
    {
        float targetLufs = -16.0f;
        float attackMs   = 800.0f;
        float releaseMs  = 3000.0f;
        float maxBoostDb = 12.0f;
        float maxCutDb   = 24.0f;
        float gateLufs   = -40.0f;   // freeze below this loudness
        float gateHoldMs = 250.0f;   // once gated, stay gated at least this long
        float depth      = 1.0f;     // 0..1: how much of the loudness error to correct
        float dialogBias = 7.0f;     // 0..10 LU: max offset applied to AGC target on detected voice
    };

    struct Diagnostics
    {
        float modulationIndex     = 0.0f;
        float speechFrac          = 0.0f;
        float centerDominance     = 1.0f;
        float voiceScore          = 0.0f;
        float dialogBiasDb        = 0.0f;
        float presence            = 0.0f;
        float hfFraction          = 0.0f;
        float applauseEvidence    = 0.0f;
        float sparseness          = 0.0f;
        float baselineLufs        = -23.0f;
        float levelerGrDb         = 0.0f;
        bool  gateActive          = false;
        bool  applauseHoldActive  = false;
        bool  spectrallyCollapsed = false;
        bool  dialogSectionActive = false;
        float gapDepth            = 0.0f;
        // Latched spoken-ride weight, 0 = configured Speed, 1 = the faster
        // dialogue ballistics. Ramped, so mid values are a real state.
        float spokenRideW         = 0.0f;
        // Floor is holding the ride without the gate being closed: the
        // spoken word-hole hang. Separate from gateActive so the gate's
        // own meaning stays "closed", but the UI can show both as
        // "FLOOR is holding" — the hang is the common case on speech.
        bool  floorHoldActive     = false;
    };

    void prepare (double sampleRate, int numChannels)
    {
        sr  = sanitizeSampleRate (sampleRate);
        sampleRate = sr;
        nch = std::clamp (numChannels, 0, kMaxChannels);
        kw.prepare (sampleRate, nch);

        // Slow detector for the AGC's loudness measurement. ~600 ms means the
        // reading averages over musical phrases instead of tracking every bar,
        // so chorus-vs-verse density swings don't make the AGC chase the
        // arrangement — it tracks the section-level arc instead.
        msCoef     = timeCoef (sampleRate, 0.600);   // ~600 ms
        // Fast detector for the gate decision so we freeze between phrases
        // before the AGC has time to push gain back up.
        gateMsCoef = timeCoef (sampleRate, 0.004);   // ~4 ms
        // Spoken ride detector. 600 ms is the section-level music loop;
        // a latched sermon needs to see an intensity drop in a couple
        // hundred ms, not after a phrase. 250 ms is slower than a
        // syllable so it does not pump, faster than Speed 5's music loop.
        spokenMsCoef = timeCoef (sampleRate, 0.250);
        // Peak detector for crest-factor measurement. Instant attack catches
        // every consonant; ~500 ms exponential release lets the peak hold
        // across a phrase so the crest reading reflects the program, not the
        // last sample.
        peakRelCoef = timeCoef (sampleRate, 0.500);  // ~500 ms
        // Dialog Bias smoothing. Out of a section the attack is slow
        // (~1.3 s) so a vocal-forward chorus is mostly over before bias
        // bites. Once a section is already latched, snap on (~0.35 s)
        // so the first sung phrase after a hole isn't playing against a
        // still-climbing sandbag (Mosaic Pat 13:40). Slow ~2.5 s release
        // so a syllable gap, short breath, or pastor pause doesn't drop
        // the bias and force a re-ramp. Cost: when a band slams in right
        // after a sermon, its first few seconds play against a target
        // still biased low until the bias drains. (The section ends fast
        // via bandOnset; the bias tail does not — see
        // updateDialogSectionState. A bandOnset-driven fast bias release
        // is the obvious future fix.)
        biasAttCoef = timeCoef (sampleRate, 1.3);
        biasAttCoefInSection = timeCoef (sampleRate, 0.35);
        biasRelCoef = timeCoef (sampleRate, 2.5);
        biasRelCoefFast = timeCoef (sampleRate, 0.40);

        // Voice-detection band: 200 Hz – 4 kHz speech band, one-pole HP and LP
        // chained. Crest factor is computed inside this band so kick drums and
        // bass synths don't disguise music as voice, and high-frequency
        // sibilance doesn't dominate either. K-weighting is preserved upstream
        // for the LUFS-spec detector — these filters are crest-path only.
        // Two parallel speech-band filters:
        //   bp (200-4000 Hz) drives speechFrac / M/S center-dominance.
        //   det (500-4000 Hz) drives mod and crest measurements. Tighter
        //     band excludes pad warmth and low-mid resonance that would
        //     otherwise confuse the detector circuit.
        constexpr float fcHp    = 200.0f;
        constexpr float fcLp    = 4000.0f;
        constexpr float fcHpDet = 500.0f;
        // The band bank runs at ~48 kHz regardless of host rate. These are
        // exp(-2*pi*f/sr) one-poles, and their top-octave response — the
        // 4 kHz LP shoulder, the 5 kHz HP leak the presence thresholds
        // were calibrated against — moves with the rate. At 96/192 kHz
        // that shifted speechFrac/hfFraction enough to move the gain ride
        // ~0.5–0.7 dB off the 48 kHz trajectory; decimating the bank to
        // the design rate brings it back under 0.1 dB. The band filters
        // see every bandDecim-th sample; the ms smoothers below keep
        // running every sample on the held frame, so their time
        // constants stay in seconds. At 44.1/48 kHz bandDecim is 1 and
        // nothing changes.
        bandDecim = std::max (1, (int) std::lround (sampleRate / 48000.0));
        const double bandRate = sampleRate / (double) bandDecim;
        configureBandAntiAlias (bandRate);
        hpCoef    = freqCoef (bandRate, fcHp);
        lpCoef    = freqCoef (bandRate, fcLp);
        hpDetCoef = freqCoef (bandRate, fcHpDet);
        // Modulation-depth detector for the speech band. Voice has strong
        // 2–8 Hz syllabic modulation; sustained music has very little.
        // envFast (~20 ms) tracks the syllabic envelope. modSlow (~250 ms)
        // averages over a few syllables to give a DC reference. The AC
        // component (envFast − modSlow) is the modulation; we square it,
        // average over ~250 ms, take sqrt, and normalize by the DC reference
        // to get a proper modulation index — voice ~0.3–0.5, music ~0.05–0.12.
        envFastCoef = timeCoef (sampleRate, 0.020);   // ~20 ms env
        modSlowCoef = timeCoef (sampleRate, 0.250);   // ~250 ms DC ref
        modVarCoef  = timeCoef (sampleRate, 0.250);   // ~250 ms variance
        modAvgCoef  = timeCoef (sampleRate, 0.300);   // ~300 ms output smoothing

        // Broadband music gate filters: LP at 80 Hz, HP at 5 kHz. Two
        // smoothing speeds, two jobs (v0.9.1):
        //   • subMs/hiMs at bandMsCoef (~250 ms) → the TRANSITION ratio
        //     (speechFrac): mismatched against the ~600 ms bpMs numerator on
        //     purpose, so speechFrac drops fast when a band comes in and
        //     recovers fast when it stops (bedPresent, bandOnset, applause).
        //   • subMsCls/hiMsCls at msCoef (~600 ms) → the CLASSIFICATION
        //     ratio (speechFracCls) used by the musicGate and depth cues.
        //     Matched smoothing reads the duty-weighted energy mix, so
        //     content that alternates sub-heavy and speech-band-heavy at
        //     hit rate (a cajon groove: bass thump / mid slap) can't spike
        //     the gate open per hit and pump scoreEnv through its instant
        //     attack. Measured: cajon speechFrac p75 drops 0.68 → 0.43
        //     (gate corner 0.55); every speech class moves ≤ 0.012.
        constexpr float fcSub = 80.0f;   // below male vocal fundamental band — voice's chest resonance counts as speech-band, not "music sub"
        constexpr float fcHi  = 5000.0f;
        // HF-presence numerator (consonant articulation / sibilance /
        // cymbals). NOTE: this is a one-pole HP, and its skirt leaks
        // in-band speech into hfMs (|H|^2 ~ 0.36 at 3 kHz, ~0.2 at 2 kHz),
        // so intelligible voice floors presence around 0.015-0.03 even with
        // zero true >4 kHz content — a telephone-band remote caller reads
        // ~0.02 (the intimate band), NOT below the 0.005 hfGuard. The
        // 0.005 / 0.03 / 0.10 presence thresholds are calibrated WITH that
        // leak included; replacing this with a steeper filter would shift
        // all of them.
        constexpr float fcHf  = 4000.0f;
        subLpCoef  = freqCoef (bandRate, fcSub);
        hiHpCoef   = freqCoef (bandRate, fcHi);
        hfHpCoef   = freqCoef (bandRate, fcHf);
        bandMsCoef = timeCoef (sampleRate, 0.250);
        // HF-presence smoother — asymmetric. Fast attack tracks a rising
        // delivery character (projected outburst lifts presence within the
        // phrase). Slow release holds presence through breath gaps and
        // inter-phrase pauses ≤ 1.5 s, so intimate-prayer breath modulation
        // doesn't drop presence into the music-suppression band on every
        // exhale (which was happening with the symmetric 500 ms EMA in v0.4.0
        // and produced ~3–4 LU of intimate-content under-lift vs v0.3.0).
        presenceAttCoef = timeCoef (sampleRate, 0.200);
        presenceRelCoef = timeCoef (sampleRate, 3.000);

        // Baseline LUFS — 45 s EMA on the slow LUFS reading. Tracks recent
        // program loudness; held through inter-phrase gaps and silence so a
        // breathy prayer pause doesn't drag baseline down. Drives the v0.5
        // sparseness signal: sparseness = (baseline − current) gated by
        // HF-presence so music drops don't read as sparse intimate dialog.
        baselineLufsOneMinusCoef = oneMinusTimeCoef (sampleRate, 45.0);
        // Slow smoother on subFrac so brief bass hits don't trip the
        // spectral-collapse freeze; a real lowpass effect lasts seconds.
        subFracSlowCoef = timeCoef (sampleRate, 1.5);

        // Score envelope release: instant attack (raw score follows up
        // immediately), 1.5 s release so brief inter-phrase mod dips and
        // longer pastor pauses (a few seconds with pad continuing) don't
        // drop the bias target. Bias smoother adds its own 2.5 s release
        // on top, so total perceived hold is well over a phrase.
        scoreRelCoef = timeCoef (sampleRate, 1.5);
        applauseAttCoef = timeCoef (sampleRate, 0.100);
        applauseRelCoef = timeCoef (sampleRate, 0.350);

        // Music-context EMA: ~30 s time constant. Reaches ~0.6 after 30 s of
        // pure music, decays back toward 0 over ~30 s of voice. It does NOT
        // decay through silence: the whole score path (this EMA included) is
        // frozen while the gate is active, so a quiet gap holds the last
        // music-context value rather than relaxing it. Used to scale the
        // engage-hold dwell so song drops don't trip DBIAS.
        musicCtxOneMinusCoef = (float) oneMinusTimeCoef (sampleRate, 30.0);
        // Duck-peak release ~4 s: a chorus plants the peak instantly, a
        // ducked bed falls off before the next phrase re-arms the long hold.
        duckPeakRelCoef = timeCoef (sampleRate, 4.0);
        // Chorus-level LUFS memory: ~2.5 s attack so a sustained hot chorus
        // plants the anchor without peak-holding a brief brass swell/stinger,
        // ~90 s release during music so a verse doesn't dump it, and a ~20 s
        // weight decay once dialog starts so the transition cushion settles
        // back to the operator's Voice Offset knob over ~30–45 s.
        musicAnchorAttCoef = timeCoef (sampleRate, 2.50);
        musicAnchorRelOneMinusCoef = oneMinusTimeCoef (sampleRate, 90.0);
        musicAnchorDialogRelOneMinusCoef = (float) oneMinusTimeCoef (sampleRate, 20.0);
        spokenRideHoldSamps = (int) (sampleRate * 2.5);
        // Ramp the latched ride in and out instead of stepping the cascade
        // coefficients. Gain stays continuous either way, but a step changes
        // the SLOPE of a ride already in flight, which reads as an
        // inflection. In is quick — the 2.5 s arming already supplies the
        // deliberation; out is slower so returning to music eases off.
        spokenRideAttCoef = timeCoef (sampleRate, 0.20);
        spokenRideRelCoef = timeCoef (sampleRate, 0.40);
        // Spoken floor hang: stay ungated through syllable/word holes so
        // a −50 Floor doesn't chatter. Split from 400 ms so intimate
        // prayer pauses actually close the gate. Real pauses still close
        // after this; sung and music still close immediately.
        spokenGateHangSamps = (int) (sampleRate * 0.30);

        // Harmonicity gate (v0.8.5). hfEnvFast reuses the 20 ms speech-band
        // envelope coefficient; the consonant-burst crest follows it with an
        // instant-attack / ~1 s-release peak over a ~1 s mean. The gate itself
        // smooths ~0.4 s so a momentary feature dropout can't re-open
        // suppression on a sustained tonal instrument.
        hfCrestRelCoef = timeCoef (sampleRate, 1.0);
        hfMeanCoef     = timeCoef (sampleRate, 1.0);
        harmGateCoef   = timeCoef (sampleRate, 0.4);
        transBoostWindowSamps = (int) (sampleRate * 1.0);

        // Gap-depth veto (v1.0.4): envFast is sampled on a ~1 ms grid into a
        // 1.5 s history; gapDepth = 1 − min/max over that window, smoothed
        // ~1 s at the grid rate. The window length in GRID slots is sample-
        // rate independent (kGapHistLen); only the decimation stride scales.
        gapBlockSamples = std::max (1, (int) std::lround (sampleRate * 0.001));
        gapAvgCoef      = timeCoef (1000.0, 1.0);

        // PhysicsHybrid neural probability smoothers and gated-pause decay delays.
        nnSpeechSlowAttCoef = timeCoef (sampleRate, 0.12);
        nnSpeechSlowRelCoef = timeCoef (sampleRate, 0.55);
        nnSingingCoef       = timeCoef (sampleRate, 0.25);
        nnApplauseCoef      = timeCoef (sampleRate, 0.15);
        nnSingingDecayDelaySamps    = (int) (sampleRate * 0.5);
        nnSpeechSlowDecayDelaySamps = (int) (sampleRate * 2.2);

        reset();
        updateBallistics();
        updateHold();
    }

    void reset()
    {
        kw.reset();
        envMs        = 1.0e-12f;
        gateEnvMs    = 1.0e-12f;
        spokenMs     = 1.0e-12f;
        gainDb       = 0.0f;
        gainDbStage1 = 0.0f;
        cachedGainDbForExp = 0.0f;   // matches gainDb=0 → cachedGainLin=1
        cachedGainLin      = 1.0f;
        transBoostSamps = 0;
        prevBandOnset   = false;
        lastBiasDb   = 0.0f;
        lastBiasAsymptoteDb = 0.0f;
        gated        = false;
        gatedSamples = 0;
        for (auto& v : hpY)     v = 0.0f;
        for (auto& v : hpX)     v = 0.0f;
        for (auto& v : lpY)     v = 0.0f;
        for (auto& v : hpDetY)  v = 0.0f;
        for (auto& v : hpDetX)  v = 0.0f;
        for (auto& v : lpDetY)  v = 0.0f;
        bpMs         = 1.0e-12f;
        detMs        = 1.0e-12f;
        detPeakLin   = 1.0e-6f;
        bandPhase    = 0;
        bandHeld     = BandFrame {};
        for (auto& sig : bandAaState)
            for (auto& sec : sig)
                for (auto& st : sec)
                    st = BiquadState {};
        envFast      = 0.0f;
        modSlowEnv   = 0.0f;
        modVarAvg    = 0.0f;
        modAvg       = 0.0f;
        for (auto& v : subY)    v = 0.0f;
        for (auto& v : hiY)     v = 0.0f;
        for (auto& v : hiX)     v = 0.0f;
        for (auto& v : hfHpY)   v = 0.0f;
        for (auto& v : hfHpX)   v = 0.0f;
        subMs        = 1.0e-12f;
        hiMs         = 1.0e-12f;
        subMsCls     = 1.0e-12f;
        hiMsCls      = 1.0e-12f;
        hfMs         = 1.0e-12f;
        rawMs        = 1.0e-12f;
        presenceEma  = 0.0f;
        // Initialise baseline at a typical program loudness rather than 0 dB
        // or −∞. The EMA converges in ~45 s to whatever the actual program
        // is; this prevents a transient sparseness=1 spike on first load.
        baselineLufs = -23.0f;
        lastSparseness = 0.0f;
        musicAnchorLufs = -120.0f;
        musicAnchorWeight = 0.0f;
        spokenRideEnv = 0.0f;
        spokenRideSamps = 0;
        spokenBelowFloorSamps = 0;
        holdGainForSpokenFloor = false;
        lastSungVoiceW = 0.0f;
       #if STREAM_LEVELER_PROCESSOR_TEST
        testSungVoiceWeight = -1.0f;
       #endif
        subFracSlow  = 0.0f;
        spectrallyCollapsed = false;
        MbpMs        = 1.0e-12f;
        SbpMs        = 1.0e-12f;
        modActive    = false;
        scoreEnv     = 0.0f;
        scoreEnvPrev = 0.0f;
        applauseEvidence = 0.0f;
        applauseCandidateActive = false;
        applauseProtectSamps = 0;
        applauseHoldActive = false;
        musicCtx     = 0.0f;
        duckPeakLufs = -120.0f;
        modAboveSamples = 0;
        // Cold start counts as "after long silence" for the mod cascade —
        // the DC reference starts at zero, so the first second of modIndex
        // is a denominator artifact, not measurement.
        modWarmupSamples = (int) (sr * 1.0);
        gatedRunSamples  = 0;
        dialogSectionActive = false;
        sectionGapActive    = false;
        lastVoicedUnderFloor = true;
        voicedFastPeakLufs = -120.0f;
        sectionEngageSamps  = 0;
        sectionDecaySamps   = 0;
        hfEnvFast    = 0.0f;
        hfPeakEnv    = 1.0e-6f;
        hfMeanEnv    = 1.0e-12f;
        // harmGate starts CLOSED (v0.9.1). The mod cascade always spikes for
        // ~1 s at cold start (modSlowEnv rises from 0, so modIndex blows up),
        // and with the gate starting open a tonal instrument could ride that
        // spike into a 20 s spurious section before the flatness EMA caught
        // up (measured: fingerpicked guitar hit 5.5 dB of transient bias).
        // Real speech re-opens the gate in well under a second — the flat
        // path re-primes on the first content frame and the 0.4 s gate
        // smoothing is small against the 2.5 s section latch.
        harmGate     = 0.0f;
        extFlatness  = 1.0f;
        extContrast  = 1.0f;
        extPSpeech   = 0.0f;
        extPSinging  = 0.0f;
        extPApplause = 0.0f;
        extNeuralValid  = false;
        nnSpeechSlowEnv = 0.0f;
        nnSingingEnv    = 0.0f;
        nnApplauseEnv   = 0.0f;
        gapSampleCount = 0;
        gapHistWrite   = 0;
        gapHistFill    = 0;
        // gapDepth starts at 0 ("no gaps seen"). Harmless at cold start:
        // musicCtx is also 0, so the veto has zero weight until real music
        // context accumulates, by which time the 1.5 s window is long full.
        gapDepthAvg    = 0.0f;
        diagnostics  = Diagnostics {};
        updateDiagnostics (0.0f);
    }

    void setParams (const Params& p)
    {
        params.targetLufs = finiteOr (p.targetLufs, -16.0f);
        params.targetLufs = std::clamp (params.targetLufs, -60.0f, 0.0f);
        params.attackMs   = std::clamp (finiteOr (p.attackMs,   800.0f), 1.0f, 10000.0f);
        params.releaseMs  = std::clamp (finiteOr (p.releaseMs, 3000.0f), 1.0f, 30000.0f);
        params.maxBoostDb = std::clamp (finiteOr (p.maxBoostDb, 12.0f),  0.0f, 36.0f);
        params.maxCutDb   = std::clamp (finiteOr (p.maxCutDb,   24.0f),  0.0f, 60.0f);
        params.gateLufs   = std::clamp (finiteOr (p.gateLufs,  -40.0f), -120.0f, 0.0f);
        params.gateHoldMs = std::clamp (finiteOr (p.gateHoldMs, 250.0f), 0.0f, 5000.0f);
        params.depth      = std::clamp (finiteOr (p.depth,        1.0f), 0.0f, 1.0f);
        params.dialogBias = std::clamp (finiteOr (p.dialogBias,   7.0f), 0.0f, 10.0f);
        updateBallistics();
        updateHold();
    }

    const Params& getParams() const noexcept { return params; }

    // Spectral features of the detector input, supplied each block by the
    // processor's SpectralFlatness FFT. Both feed the harmonicity gate that
    // suppresses solo tonal instruments mis-read as dialog; the third gate
    // input (consonant-burst crest) is measured internally.
    //   flatness — geomean/mean of the 500–4 kHz power spectrum, EMA-
    //     smoothed. 1.0 = fully broadband → flat path open; a flute reads
    //     ~0.00 with the v0.9.1 silence-hold.
    //   contrast — syllabic-rate modulation of the frame flatness (v0.9.1).
    //     Speech alternates voiced/unvoiced frames (≥ 0.026 across every
    //     measured speech class); onset-rich tonal instruments are static
    //     (guitar/piano ≤ 0.008). Gates the crest path so pick clicks and
    //     hammer attacks can't impersonate consonants.
    // Defaults (1.0, 1.0) keep both paths fully open, so a host that never
    // calls this leaves the detector at its pre-v0.8.5 behaviour.
    void setSpectralFlatness (float flatness, float contrast = 1.0f) noexcept
    {
        extFlatness = std::clamp (finiteOr (flatness, 1.0f), 0.0f, 1.0f);
        extContrast = std::clamp (finiteOr (contrast, 1.0f), 0.0f, 1.0f);
    }

    // Feed hop-updated NeuralVad class probabilities [0, 1]. Leaving valid = false
    // (or never calling this method) preserves the pure scalar v1.0.26 detector
    // for standalone AgcLoop callers and legacy tests.
    void setNeuralVoiceProbs (float pSpeech, float pSinging, float pApplause, bool valid = true) noexcept
    {
        extPSpeech     = std::clamp (finiteOr (pSpeech,   0.0f), 0.0f, 1.0f);
        extPSinging    = std::clamp (finiteOr (pSinging,  0.0f), 0.0f, 1.0f);
        extPApplause   = std::clamp (finiteOr (pApplause, 0.0f), 0.0f, 1.0f);
        extNeuralValid = valid;
    }

    template <typename ProbsLike>
    void setNeuralVoiceProbs (const ProbsLike& probs) noexcept
    {
        setNeuralVoiceProbs (probs.speech, probs.singing, probs.applause, probs.valid);
    }

   #if STREAM_LEVELER_PROCESSOR_TEST
    void setSungVoiceWeightForTest (float weight) noexcept
    {
        testSungVoiceWeight = std::clamp (finiteOr (weight, 0.0f), 0.0f, 1.0f);
    }

    // Drive the slow LUFS EMA steps directly, for the double-precision
    // convergence regression. Uses the production step helpers and the
    // coefficients set by prepare().
    void advanceBaselineLufsForTest (float lufs) noexcept { stepBaselineLufs (lufs); }
    void advanceMusicAnchorRelLufsForTest (float lufs) noexcept { stepMusicAnchorRelLufs (lufs); }
    double getBaselineLufsPreciseForTest() const noexcept { return baselineLufs; }
    double getMusicAnchorLufsForTest() const noexcept { return musicAnchorLufs; }
    float getMusicAnchorWeightForTest() const noexcept { return musicAnchorWeight; }
   #endif

    // Magnitude of the active Dialog Bias target offset, in dB (positive).
    float getLastBiasDb() const noexcept { return lastBiasDb; }

    // Where the bias is heading on the current content — confidence-weighted
    // DBIAS, ungated and unsmoothed. Learn calibrates against this; the live
    // lastBiasDb lags it by the section latch plus the bias attack.
    float getBiasAsymptoteDb() const noexcept { return lastBiasAsymptoteDb; }

    // True while the gate is freezing the AGC integrator.
    bool isGated() const noexcept { return gated; }

    // Per-sample tallies of what the floor did. The spoken hang lasts
    // ~300 ms and fires on nearly every word hole, so sampling the
    // instantaneous state at the UI's 30 Hz aliases into a picket fence.
    // A UI divides these deltas instead, which reads as density rather
    // than a strobe. Monotonic and free to wrap — only deltas are used,
    // and they are deliberately NOT cleared by reset() so a prepare
    // mid-session can't look like a wrap.
    struct FloorActivity
    {
        std::uint32_t gateHeldSamples  = 0;   // gate closed
        std::uint32_t hangHeldSamples  = 0;   // spoken word-hole hang, gate open
        std::uint32_t processedSamples = 0;
    };

    FloorActivity getFloorActivity() const noexcept { return floorActivity; }

    // True while the leveler's confidence-weighted detector says we're in a
    // dialog section. Used by the Vari Comp stage to crossfade to a speech-
    // tuned compressor when the user has Dialog Bias engaged.
    bool isDialogSection() const noexcept { return dialogSectionActive; }

    // HF-presence index (raw HF/total ratio, EMA-smoothed). Intimate dialog
    // reads ~0.03; projected ~0.08; handheld announcer ~0.15. Modulates the
    // dialog-floor offset internally; exposed for diagnostics/UI.
    float getPresence() const noexcept { return presenceEma; }

    // v0.5 sparseness signal: 0..1 score for "current loudness has dropped
    // below the recent program baseline AND voice content is present."
    // Drives DBIAS modulation internally. Exposed for diagnostics/UI.
    float getSparseness() const noexcept { return lastSparseness; }
    float getBaselineLufs() const noexcept { return (float) baselineLufs; }
    Diagnostics getDiagnostics() const noexcept { return diagnostics; }

    // Returns most recent gain reduction in dB (positive = attenuating).
    float process (float* const* io, int numSamples) noexcept
    {
        float lastGrDb = 0.0f;

        if (numSamples <= 0 || ! hasValidAudioPointers (io, nch))
        {
            updateDiagnostics (lastGrDb);
            return lastGrDb;
        }

        for (int n = 0; n < numSamples; ++n)
        {
            const float envMsBefore = envMs;
            const float gateEnvMsBefore = gateEnvMs;
            const float spokenMsBefore = spokenMs;
            const auto detectorFrame = updateDetectorFrame (io, n);
            float lufs = detectorFrame.lufs;
            const float gateLufs = detectorFrame.gateLufs;

            updateGateState (gateLufs);

            ++floorActivity.processedSamples;
            if (gated)
                ++floorActivity.gateHeldSamples;
            else if (holdGainForSpokenFloor)
                ++floorActivity.hangHeldSamples;

            if (! gated && ! spectrallyCollapsed)
            {
                const auto dialogScoreFrame = updateDialogScoreState();

                // applauseCandidateActive below is this sample's — score
                // state just ran. updateDetectorFrame already used last
                // sample's flag for freezeAgcLoudness. Do not hoist the
                // two voiceLikeRise sites into one helper.
                const bool voiceLikeRise =
                    detectorFrame.msInst > envMsBefore
                    && detectorFrame.instSpeechFrac >= kVoiceLikeSpeechFrac
                    && detectorFrame.instApplause < kVoiceLikeMaxApplause
                    && detectorFrame.instCenter >= kVoiceLikeMinCenter;
                if (dialogSectionActive && applauseCandidateActive && ! voiceLikeRise)
                {
                    envMs = envMsBefore;
                    gateEnvMs = gateEnvMsBefore;
                    spokenMs = spokenMsBefore;
                    // envMs was moved back — refresh lufs from it. In the common
                    // path envMs is untouched here, so detectorFrame.lufs (already
                    // lufsFromMeanSquare(envMs)) stands and the recompute is skipped.
                    lufs = lufsFromMeanSquare (envMs);
                }
                const bool inSectionGap = updateDialogSectionState (dialogScoreFrame.speechFrac, lufs);
                const float effTarget = updateEffectiveTarget (lufs, inSectionGap);
                // Spoken word-holes keep detectors live (so scoreEnv can
                // decay through a real pause) but freeze the integrator
                // so Pull doesn't suck up into the gap.
                if (! holdGainForSpokenFloor)
                    updateGainRide (lufs, effTarget, inSectionGap,
                                    dialogScoreFrame.centerGate, voiceLikeRise);
            }
            else if (! gated && spectrallyCollapsed && dialogSectionActive)
            {
                decayMusicAnchor();
            }

            lastGrDb = applyCurrentGain (io, n);
        }

        updateDiagnostics (lastGrDb);
        return lastGrDb;
    }

private:
    void updateGateState (float gateLufs) noexcept
    {
        constexpr float gateHystDb = 3.0f;
        holdGainForSpokenFloor = false;

        // Gate decision uses the FAST detector so we freeze within a few ms
        // of a phrase ending — before the slow AGC ballistics pull gain up.
        // Once gated, hold for at least gateHoldMs so a stray mouth click or
        // breath spike can't bounce the gate open mid-pause and let the AGC
        // creep up before the next phrase lands.
        if (gated)
        {
            spokenBelowFloorSamps = 0;
            // Count actual quiet, not time in the gated STATE: a long user
            // gateHold can keep the gate latched while loud content has
            // already resumed, and that must not count toward "modSlowEnv
            // has decayed" below.
            if (gateLufs < params.gateLufs + gateHystDb
                && gatedRunSamples < (int) (sr * 25.0))
                ++gatedRunSamples;
            if (extNeuralValid && gateLufs < params.gateLufs + gateHystDb)
            {
                // Expire pre-pause singing/applause memory within ~0.5 s so a sung note
                // doesn't drag an entering sermon, while holding speech slow memory across
                // normal < 2.2 s inter-sentence pauses before decaying on longer breaks.
                if (gatedRunSamples >= nnSingingDecayDelaySamps)
                {
                    nnSingingEnv  = smoothToward (nnSingingEnv,  nnSingingCoef,  0.0f);
                    nnApplauseEnv = smoothToward (nnApplauseEnv, nnApplauseCoef, 0.0f);
                    if (nnSingingEnv  < 1.0e-6f) nnSingingEnv  = 0.0f;
                    if (nnApplauseEnv < 1.0e-6f) nnApplauseEnv = 0.0f;
                }
                if (gatedRunSamples >= nnSpeechSlowDecayDelaySamps)
                {
                    nnSpeechSlowEnv = smoothToward (nnSpeechSlowEnv, nnSpeechSlowRelCoef, 0.0f);
                    if (nnSpeechSlowEnv < 1.0e-6f) nnSpeechSlowEnv = 0.0f;
                }
            }
            if ((dialogSectionActive || gatedRunSamples >= (int) (sr * 20.0))
                && musicAnchorWeight > 0.0f)
            {
                decayMusicAnchor();
            }
            if (gatedSamples < holdSamples) ++gatedSamples;
            else if (gateLufs > params.gateLufs + gateHystDb)
            {
                gated = false;
                // A dialog section is frozen while gated (its release clock
                // doesn't run), so after a silence at least as long as the
                // section's own 20 s release window the "known-dialog"
                // context is stale — expire it. Otherwise the frozen-high
                // scoreEnv biases the first post-silence content AND the
                // section exempts it from the mod warmup below. Prayer-gap
                // cadence (gaps well under 20 s) is untouched.
                if (gatedRunSamples >= (int) (sr * 20.0))
                {
                    dialogSectionActive = false;
                    sectionDecaySamps   = 0;
                    lastVoicedUnderFloor = true;
                }
                // Mod-cascade warmup (v0.9.1): after ≥1 s of gated quiet,
                // modSlowEnv has decayed toward 0, so modIndex blows up for
                // the first ~1 s of new content (tiny denominator, not real
                // syllabic modulation). Block NEW modActive latching while
                // the DC reference re-converges — an already-latched
                // modActive is untouched, so prayer-cadence resumes (pads
                // keep the gate open anyway) and mid-sentence gate blips
                // are unaffected.
                if (gatedRunSamples >= (int) (sr * 1.0))
                    modWarmupSamples = (int) (sr * 1.0);
                gatedRunSamples = 0;
            }
        }
        else
        {
            if (gateLufs < params.gateLufs)
            {
                // Floor is a noise hold, not a speech chop. The 4 ms
                // detector sees word holes at −80 even when Floor is
                // −60, so dragging the marker down does not unstick
                // them. In a latched spoken section, hang ~300 ms
                // before closing: detectors stay live, gain holds so
                // the hole isn't sucked up. Sung and music still
                // close immediately. After the hang, off-mic prayer
                // that still scores as voice keeps riding; a
                // show-level pause actually gates.
                const bool spokenSection = dialogSectionActive
                                        && lastSungVoiceW < 0.12f;
                if (spokenSection)
                {
                    if (spokenBelowFloorSamps < spokenGateHangSamps)
                        ++spokenBelowFloorSamps;

                    const bool shortDip = spokenBelowFloorSamps < spokenGateHangSamps;
                    if (shortDip)
                    {
                        holdGainForSpokenFloor = true;
                        return;
                    }
                    // Communion / off-mic prayer still needs to climb
                    // after the hang; show-level speech does not.
                    if (lastVoicedUnderFloor && scoreEnv >= kBiasSureScore)
                        return;
                }
                gated = true;
                gatedSamples = 0;
                spokenBelowFloorSamps = 0;
            }
            else
                spokenBelowFloorSamps = 0;
        }
    }

    float applyCurrentGain (float* const* io, int sampleIndex) noexcept
    {
        // Cache the dB→linear conversion: gainDb is bit-identical from sample
        // to sample through every gate / section-gap / spectral-collapse freeze,
        // so recompute the exp only when gainDb actually moves.
        if (! juce::exactlyEqual (gainDb, cachedGainDbForExp))
        {
            cachedGainDbForExp = gainDb;
            cachedGainLin      = std::exp (kLn10Over20 * gainDb);
        }
        const float gainLin = cachedGainLin;
        for (int ch = 0; ch < nch; ++ch)
        {
            const float x = sanitizeAudioSample (io[ch][sampleIndex]);
            io[ch][sampleIndex] = sanitizeAudioSample (x * gainLin);
        }

        return -gainDb;
    }

    // Slow LUFS EMA steps, factored so the precision regression test drives
    // the exact production expression instead of a copy. Both hold a value
    // near −23 LUFS with a step of ~1e-7, which float cannot accumulate.
    void stepBaselineLufs (float lufs) noexcept
    {
        baselineLufs = smoothTowardOM (baselineLufs, baselineLufsOneMinusCoef, (double) lufs);
    }

    void stepMusicAnchorRelLufs (float lufs) noexcept
    {
        musicAnchorLufs = smoothTowardOM (musicAnchorLufs, musicAnchorRelOneMinusCoef, (double) lufs);
    }

    // Decay the music-anchor handoff cushion on its 20 s TC. Once the
    // weight has faded below 0.15 (~38 s of dialog), also relax
    // musicAnchorLufs back toward targetLufs (90 s TC) without distorting
    // the active handoff curve; once weight drops below 1e-4, clear both so
    // a brief walk-out stinger after a long sermon cannot re-arm a stale
    // pre-sermon hot anchor.
    void decayMusicAnchor() noexcept
    {
        if (musicAnchorWeight <= 0.0f)
            return;
        musicAnchorWeight = smoothTowardOM (
            musicAnchorWeight, musicAnchorDialogRelOneMinusCoef, 0.0f);
        if (musicAnchorWeight < 0.15f && musicAnchorLufs > -80.0)
            stepMusicAnchorRelLufs (params.targetLufs);
        if (musicAnchorWeight < 1.0e-4f)
        {
            musicAnchorWeight = 0.0f;
            musicAnchorLufs = -120.0;
        }
    }

    float updateEffectiveTarget (float lufs, bool inSectionGap) noexcept
    {
        // HF-presence index update. Hold through section gaps so
        // the first phrase resuming after a 5–10 s pad-only pause
        // doesn't read pads-only HF (~0) and lose its dialog floor
        // until the EMA re-rises. Asymmetric: fast attack on rising
        // HF (200 ms), slow release on falling (3 s) — breath gaps
        // and inter-phrase pauses don't drop presence below the
        // music-suppression band on intimate prayer.
        const float hfRatioInst = hfMs / std::max (rawMs, 1.0e-12f);
        if (! inSectionGap && ! applauseCandidateActive)
        {
            const float pCoef = (hfRatioInst > presenceEma)
                                ? presenceAttCoef : presenceRelCoef;
            presenceEma = smoothToward (presenceEma, pCoef, hfRatioInst);
        }

        // Baseline LUFS update — 45 s EMA, gated on inSectionGap and
        // a hard −50 LUFS floor. Tracks recent program loudness;
        // intimate prayer eventually pulls baseline down once it's
        // sustained, so a 5 min prayer doesn't keep reading "very
        // sparse" forever — that's intentional. Sparseness reflects
        // *recent* contrast, not absolute level.
        if (! inSectionGap && ! applauseCandidateActive && lufs > -50.0f)
            stepBaselineLufs (lufs);

        // Chorus-level music memory. Track sustained band LUFS while the
        // program is non-voice music (no spoken section, score low, within
        // 6 LU of TRGT so pads/verses don't count). Seed no higher than TRGT
        // so a brief cold-open stinger/swell must sustain to climb into the
        // hot band. Once dialog engages, decay musicAnchorWeight on a ~20 s
        // time constant so the handoff cushion eases back to the user's
        // Voice Offset setting over ~30–45 s instead of pinning all show.
        constexpr float kMusicAnchorBandDb = 6.0f;
        if (! dialogSectionActive && ! applauseCandidateActive && ! gated
            && scoreEnv < 0.35f
            && lufs > params.targetLufs - kMusicAnchorBandDb)
        {
            if (musicAnchorLufs < -80.0f)
                musicAnchorLufs = std::min ((double) lufs, (double) params.targetLufs);
            if (lufs > musicAnchorLufs)
                musicAnchorLufs = smoothToward (musicAnchorLufs,
                                                (double) musicAnchorAttCoef,
                                                (double) lufs);
            else
                stepMusicAnchorRelLufs (lufs);
            musicAnchorWeight = smoothToward (musicAnchorWeight, musicAnchorAttCoef, 1.0f);
        }
        else if ((dialogSectionActive || scoreEnv >= kBiasUnsureScore)
                 && musicAnchorWeight > 0.0f)
        {
            decayMusicAnchor();
        }

        // Sparseness signal: how far below recent baseline the
        // current loudness sits, gated by HF-presence so music
        // drops (chorus → verse, song → song transition) don't
        // read as sparse intimate dialog. Validated offline on the
        // labeled Mosaic segments (analysis/v04/labels.py): intimate
        // prayer Δ=5–6 LU; projected sermon Δ ≈ −1; music drops with
        // high Δ are filtered by HF gate.
        //
        // Δ threshold of 3 LU keeps the signal at 0 for projected
        // dialog (Window B Δ=2.4 in measurement) and saturates at
        // 8 LU for deep intimate moments. HF gate threshold 0.005
        // matches the existing dialog-floor music-suppression guard.
        const float deltaLufs   = (float) (baselineLufs - lufs);
        const float deltaSpars  = normalise01 (deltaLufs, 3.0f, 8.0f);
        const float hfGate      = normalise01 (presenceEma, 0.005f, 0.020f);
        const float sparseness  = deltaSpars * hfGate;
        lastSparseness = sparseness;

        float effDialogBias = std::max (
            params.dialogBias * (1.0f - sparseness * kIntimateBiasRelief),
            0.0f);

        // Sit spoken versus the band, not versus TRGT alone.
        // Mosaic's chorus already lives at −14, so a projected sermon
        // that arrives at Voice Bias 5 (−19) feels a hair hot against
        // it. Springdale's chorus is a few LU hot going in; after the
        // music-near weight keeps that impact, the same −19 sit leaves
        // the pastor 1–2 dB small versus the band. Hold the last
        // chorus-level input LUFS through the spoken section and lean
        // Voice Bias with it. Sung keeps full bias either way.
        // Quiet prayer/communion stay far below sit, so the extra
        // Mosaic sandbag stays off.
        if (params.dialogBias > 0.0f && musicAnchorLufs > -80.0f
            && musicAnchorWeight > 1.0e-4f)
        {
            const float overTarget = (float) (musicAnchorLufs - params.targetLufs);
            const float hotT = smoothstep01 (overTarget, 0.8f, 3.5f);
            const float atTargetT = 1.0f - smoothstep01 (overTarget, 0.0f, 2.0f);
            const float speechMod = normalise01 (modAvg, 0.38f, 0.44f);
            constexpr float kHotMixBiasCut = 0.32f;
            effDialogBias *= (1.0f - musicAnchorWeight * kHotMixBiasCut * hotT * speechMod);

            const float sitLufs = params.targetLufs
                                - params.dialogBias * (1.0f - sparseness * kIntimateBiasRelief);
            const float belowSit = sitLufs - lufs;
            const float nearSitT = 1.0f - normalise01 (belowSit, 1.5f, 7.0f);
            constexpr float kAtTargetExtraBias = 0.85f;
            effDialogBias += musicAnchorWeight * kAtTargetExtraBias * atTargetT
                           * (1.0f - sparseness) * nearSitT;
            effDialogBias = std::clamp (effDialogBias, 0.0f, 10.0f);
        }
        const float voiceBand = normalise01 (diagnostics.speechFrac, 0.85f, 0.89f);
        // Spoken dialog still waits for a section. A dry sung line is
        // voice-band enough to sandbag immediately — otherwise Pull
        // walks each phrase toward TRGT before the 2.5 s latch.
        const float sectionBiasGate = dialogSectionActive ? 1.0f : voiceBand;
        const float biasConf = smoothstep01 (scoreEnv, kBiasUnsureScore, kBiasSureScore);
        const float biasTargetDb = effDialogBias * biasConf * sectionBiasGate;

        // Bias asymptote — where lastBiasDb settles if the content keeps
        // sounding like it does right now: confidence-weighted Voice Bias
        // with no attack smoothing. Learn averages against this instead
        // of lastBiasDb; the ~1.3 s bias attack otherwise makes a spoken
        // learn window read mostly "no bias" and calibrate dialog to TRGT
        // instead of SPEECH.
        lastBiasAsymptoteDb = effDialogBias * biasConf;

        // DBIAS = 0 short-circuits to a hard zero offset — no smoothing
        // tail, no detector influence on the AGC target. Pull the knob
        // to 0 and the perceptual layer is fully out of the chain.
        if (params.dialogBias <= 0.0f) lastBiasDb = 0.0f;
        else if (applauseCandidateActive && dialogSectionActive)
        {
            // Hold the existing dialog offset while close-mic claps/applause
            // are passing through an active spoken section.
        }
        else
        {
            const float biasAtt = dialogSectionActive ? biasAttCoefInSection : biasAttCoef;
            const bool fastNonSpeechRel = extNeuralValid
                                       && ! dialogSectionActive
                                       && nnSpeechSlowEnv < 0.25f
                                       && (nnSingingEnv > 0.35f || lufs > kPostSpeechBandOnsetLufs);
            const float biasRel = fastNonSpeechRel ? biasRelCoefFast : biasRelCoef;
            const float biasC   = (biasTargetDb > lastBiasDb) ? biasAtt : biasRel;
            lastBiasDb          = smoothToward (lastBiasDb, biasC, biasTargetDb);
        }

        return params.targetLufs - lastBiasDb;
    }

    void updateGainRide (float lufs, float effTarget, bool inSectionGap,
                         float centerGate, bool voiceLikeRise) noexcept
    {
        // Capture falling-score before this sample's bookkeeping overwrites
        // the previous envelope. Instant-attack scoreEnv only falls on the
        // 1.5 s release — that's phrase decay, not a held prayer word.
        const bool scoreFalling = scoreEnv < scoreEnvPrev;
        scoreEnvPrev = scoreEnv;

        // Leftover-boost freeze vs quiet-prayer climb. The slow 600 ms
        // LUFS still sees the hole behind a short pickup (Pat 13:34
        // RMS −30 after a −50 hole), so it looks "under floor" and
        // lets Pull suck up leftover for the next phrase. Latch from
        // the fast detector's peak while score is holding/rising:
        // show-level voice peaks within ~16 LU of TRGT; off-mic
        // communion (19:36) stays 20+ LU down.
        if (scoreEnv >= kDialogRideVoiceActive && ! scoreFalling)
        {
            const float fastLufs = lufsFromMeanSquare (gateEnvMs);
            voicedFastPeakLufs = std::max (voicedFastPeakLufs, fastLufs);
            lastVoicedUnderFloor = voicedFastPeakLufs < (params.targetLufs - 18.0f);
        }
        else if (scoreEnv < kBiasUnsureScore)
        {
            voicedFastPeakLufs = -120.0f;
        }

        // Real applause (not talking): hold gain, spoken-ride env, and
        // the rest of this sample. Voice-like rises skip this so leftover
        // boost can come down. Section-gap is boost-only further down —
        // it must not return here or cuts stay pinned.
        if (applauseCandidateActive && dialogSectionActive && ! voiceLikeRise)
            return;

        // Bed-aware depth: when audio sits well below target AND a
        // bed-like signal is present, scale depth down so quiet musical
        // beds aren't slammed to target. Three cues feed the detector:
        //
        //   1. low-density/low-crest content (pads, sustained beds)
        //   2. no-voice + low-density content (instrumental bed)
        //   3. stereo width while voice is present, or while low-density
        //      content is present (dialog-on-bed or wide pad)
        //
        // crestFactor ramps 0→1 over 5→9 dB. Pads run ~3-6 dB, voice
        // 10-14 dB, music 8-11 dB. So crest catches a pad alone even
        // when it's stereo (centerGate may be 0) or even mono (S=0).
        // Dense full-band music can be low because Input Trim was pulled
        // down; absence of voice alone must not make it a bed.
        //
        //   bedness = deficitFactor × max(cues)
        //   effDepth = depth * (1 - bednessCoef * bedness)
        constexpr float crestBedLow  = 5.0f;   // below: clearly pad-like
        constexpr float crestBedHigh = 9.0f;   // above: dynamic enough not to be a bed
        const float detPeakDb  = dbFromPeak (detPeakLin);
        const float detRmsDb   = dbFromPower (detMs);
        const float bedCrestDb = detPeakDb - detRmsDb;
        const float crestFactor = normalise01 (bedCrestDb, crestBedLow, crestBedHigh);

        // Aggressive bedness — sparse low-density content perceptually
        // sounds louder than dense content at the same LUFS, so we
        // need to leave it under target rather than chase to it.
        const float deficitDb     = effTarget - lufs;
        const float deficitFactor = normalise01 (deficitDb, 1.0f, 13.0f);
        const float lowDensityCue = 1.0f - crestFactor;
        const float noVoiceBedCue = (1.0f - scoreEnv) * lowDensityCue;
        const float stereoBedCue  = (1.0f - centerGate) * std::max (scoreEnv, lowDensityCue);
        const float bedness       = deficitFactor
                                    * std::max ({ lowDensityCue,
                                                  noVoiceBedCue,
                                                  stereoBedCue });

        // Dialog ride: in a confirmed dialog section with voice
        // sounding right now, pull at FULL depth toward effTarget
        // regardless of Pull. Pull governs the band/music ride; dialog
        // adherence to its target (already lowered by DBIAS, and by
        // the sparseness handling for intimate content) must not be
        // throttled by it — at Pull < 1 a board-level pastor or prayer
        // otherwise undershoots its own target by the Pull deficit
        // (e.g. 30 % short at Pull 0.7). Gated identically to the
        // dialog floor below, so music — which never enters a dialog
        // section — keeps the user's Pull setting and its dynamics.
        // Dialog-ride weight: a smoothstep over scoreEnv instead of a hard
        // flip at kDialogRideVoiceActive. The instant boolean stepped
        // rideDepth (params.depth → 1.0) and bednessCoef (0.95 → 0.50) in
        // one sample when scoreEnv crossed 0.45 — at Pull 7 / 10 LU deficit
        // that was a ~3 dB jump in gainTarget, audible as a grab on sung
        // vocal-over-pads that hovers right at the threshold. The ramp is
        // centred on the old 0.45 (band 0.40–0.50), so content clearly
        // above or below is unchanged; only the knee is removed. Gated by
        // dialogSectionActive, so music (never in a section) stays at
        // rideW = 0 and keeps the user's Pull and full bedness.
        // Voice Bias may sandbag a sung line (lower target). Don't then
        // grab each phrase toward that target at full dialog depth — and
        // don't use syllabic mod as the cue, because articulated lyrics
        // look like speech on the very notes that were +3 dB too loud.
        // Dry-voice-band + below-speech mod is the sung-verse texture;
        // prayer/sermon sit above 0.44 and keep the ride.
        const float speechMod = normalise01 (modAvg, 0.38f, 0.44f);
        const float voiceBandW = normalise01 (diagnostics.speechFrac, 0.85f, 0.89f);
        const float sungContextW = (dialogSectionActive || lastBiasDb > 0.25f)
                                   ? 1.0f
                                   : voiceBandW;
        const float nnSingingActive = normalise01 (nnSingingEnv, 0.35f, 0.65f);
        const float nnNotSpeaking   = 1.0f - normalise01 (nnSpeechSlowEnv, 0.20f, 0.55f);
        float sungVoiceW = extNeuralValid
            ? std::clamp (nnSingingActive * nnNotSpeaking * sungContextW, 0.0f, 1.0f)
            : (1.0f - speechMod) * voiceBandW;
       #if STREAM_LEVELER_PROCESSOR_TEST
        if (testSungVoiceWeight >= 0.0f)
            sungVoiceW = testSungVoiceWeight;
       #endif
        lastSungVoiceW = sungVoiceW;

        // Dialog ride/floor are for articulated speech. Voice Bias may
        // sandbag a sung line (lower target); the floor must not then
        // grab each phrase +3 dB toward that target. Scale rideW off so
        // sung inherits Pull / music-quiet instead of the dialog boost.
        const float rideW = dialogSectionActive
            ? smoothstep01 (scoreEnv, kDialogRideVoiceActive - 0.05f,
                                      kDialogRideVoiceActive + 0.05f) * (1.0f - sungVoiceW)
            : 0.0f;
        // Fast spoken ride must not leak onto a sung line that only
        // partially clears sungVoiceW (Mosaic 14:28 still had rideW
        // ~0.14 and grabbed +10 dB on the new Speed-10 path). Require
        // sungVoiceW near 0.
        const bool spokenEngage = dialogSectionActive
                               && sungVoiceW < 0.12f
                               && scoreEnv >= kBiasSureScore;
        const bool holdSpokenRide = inSectionGap && ! lastVoicedUnderFloor;
        if (! holdSpokenRide)
        {
            if (! dialogSectionActive || sungVoiceW >= 0.12f)
            {
                spokenRideEnv = 0.0f;
                spokenRideSamps = 0;
            }
            else if (spokenEngage)
            {
                if (spokenRideSamps < spokenRideHoldSamps)
                {
                    ++spokenRideSamps;
                    // A new phrase has not re-earned the fast ride yet. Keep
                    // releasing any weight left by the previous handoff instead
                    // of pinning it through the whole qualification window.
                    spokenRideEnv = smoothToward (spokenRideEnv, spokenRideRelCoef, 0.0f);
                }
                else
                    spokenRideEnv = smoothToward (spokenRideEnv, spokenRideAttCoef, 1.0f);
            }
            else
            {
                // Live content that no longer scores as spoken — instrumental
                // coming up under the last word, or an ambiguous handoff. Re-arm
                // from scratch, but ease the ballistics back rather than
                // stepping them: gain is continuous either way, so a step
                // changes the SLOPE of a ride already in flight.
                //
                // Note this is NOT the path a pause takes. A real pause closes
                // the gate, which freezes the detector, so scoreEnv and the
                // arming both hold — see testAgcSpokenRideSurvivesSilentPause.
                spokenRideSamps = 0;
                spokenRideEnv = smoothToward (spokenRideEnv, spokenRideRelCoef, 0.0f);
            }
        }
        // Quiet intimate prayer sits far under the band with a pad under
        // it. Speed-10 was grabbing those whispers so the next piano hit
        // inherited leftover boost. Dry show-level sermon (high crest,
        // low sparseness) keeps the fast path. Off-mic + sparse + pad
        // (low crest) slows boosts; cuts stay fast so a piano hit can
        // still pull gain down.
        const float intimateSlowW = lastVoicedUnderFloor
            ? smoothstep01 (lastSparseness, 0.55f, 0.85f)
              * (0.35f + 0.65f * (1.0f - crestFactor))
            : 0.0f;
        const float spokenFastW = rideW * spokenRideEnv;
        const float spokenBoostW = spokenFastW * (1.0f - intimateSlowW);
        // Spoken ride reads the 250 ms detector. The 600 ms loop still
        // sees the loud phrase after he settles, so Speed-5 attack was
        // cutting into the drop. Blend in with spokenBoostW so intimate
        // prayer and music/sung keep the slow section-level reading.
        const float spokenLufs = lufsFromMeanSquare (spokenMs);
        const float errLufs = lufs + spokenBoostW * (spokenLufs - lufs);
        const float rideDepth     = params.depth + (1.0f - params.depth) * rideW;
        // Ease the bedness throttle from the 0.95 music keeps toward 0.50 on
        // confirmed dialog. Voice over a music bed (a prayer with pads)
        // reads low-crest, so full bedness would hold its ride back and the
        // intimate prayer lands ~2 LU under the projected dialog. Partial
        // relief lifts it ~1 LU without the full bypass that slammed it into
        // the boost ceiling. Tuned on the Mosaic FOH-offset render.
        const float bednessCoef   = 0.95f - 0.45f * rideW;
        const float effDepth      = rideDepth * (1.0f - bednessCoef * bedness);

        // Comfort-band depth reduction (v0.5.4, scoreEnv-gated in
        // v0.5.5): when program sits within ~10 dB of effTarget in
        // either direction, reduce AGC depth so already-controlled
        // *dialog* content keeps more of its natural dynamic.
        // Sermon at −31 LUFS gets less aggressive lift → "hair too
        // hot" feel relaxes. Stingers / hot transients aren't
        // pulled toward target as aggressively. Extremes (intimate
        // prayer at −38, hot material 20+ LU above target) still
        // get full AGC treatment.
        //
        // scoreEnv gating: comfort effect scales with voice
        // confidence so MUSIC is unaffected. Music has its own
        // dynamics-preservation path via bedness, the music-quiet
        // logic below, and the distance weight on the music path
        // (near errors take less Pull so a chorus sitting at the
        // top of the choral range keeps impact).
        constexpr float comfortBandDb     = 10.0f;
        // 0.3 (v0.5.5) — half of v0.5.4's 0.6, per listening
        // feedback: sermon "relaxed too much" in v0.5.4. Halving
        // splits the difference between v0.5.1 hot sermon (−24.7)
        // and v0.5.4 relaxed sermon (−25.75) → target ~−25.2.
        constexpr float comfortMaxReduce  = 0.3f;
        const float distanceFromTarget    = std::abs (effTarget - errLufs);
        const float comfortT              = std::clamp (
            distanceFromTarget / comfortBandDb, 0.0f, 1.0f);
        const float comfortNorm           =
            1.0f - comfortT * comfortT * (3.0f - 2.0f * comfortT);
        const float comfortReduction     = comfortNorm * comfortMaxReduce * scoreEnv;

        // Distance-from-target weight on the music/sung path (rideW ≈ 0).
        // Voice comfort above already backs off close dialog, which is
        // why Springdale's pastor-vs-band gap (15+ LU, spoken, far)
        // evens out while Mosaic's already-tight music-vs-sermon gap
        // was still collapsing: a chorus 1–3 LU over TRGT took full
        // Pull. Near errors keep more of their offset; by ~5 LU the
        // weight is out of the way so a lowered chorus or quiet mix
        // still recovers. Spoken ride/floor (rideW → 1) is unchanged
        // — don't pick at communion prayer by stealing that lift.
        constexpr float musicNearStartDb   = 1.0f;
        constexpr float musicNearFullDb    = 5.0f;
        constexpr float musicNearMaxReduce = 0.40f;
        const float musicFarT = smoothstep01 (std::abs (effTarget - lufs),
                                              musicNearStartDb,
                                              musicNearFullDb);
        const float musicNearReduction = (1.0f - musicFarT) * musicNearMaxReduce
                                       * (1.0f - rideW);

        // Music-quiet dynamics preservation (v0.5.5): when content
        // sits well below target AND classifies as music (low
        // scoreEnv), additionally reduce depth so the natural
        // dynamic between quiet music sections (verse, breakdown,
        // bridge) and loud sections (chorus, climax) comes through.
        // Goal: chorus moments feel bigger relative to down moments
        // — bedness alone wasn't aggressive enough on the
        // chorus-vs-verse contrast.
        //
        // Engages between 8 and 14 LU below target; up to 55 %
        // additional depth reduction at full saturation for generic
        // quiet music. Sparse, transient, center-weighted music
        // (plucks/verse groove: higher modulation without a confirmed
        // dialog section) can extend that toward 95 % so verses don't get
        // pulled up as hard as dense choruses. A lighter sparse-only brake
        // starts earlier, covering the real "Input Trim pulled the song
        // 6 dB low" case where the chorus should recover but the verse
        // should still sit back. Composes multiplicatively with the
        // comfort-band above (and with bedness upstream).
        constexpr float musicQuietStartDb    = 8.0f;
        constexpr float musicQuietFullDb     = 14.0f;
        constexpr float musicQuietMaxReduce  = 0.55f;
        constexpr float sparseMusicExtraReduce = 0.40f;
        const float musicQuietDeficit = effTarget - lufs;
        const float musicQuietT = normalise01 (musicQuietDeficit,
                                               musicQuietStartDb,
                                               musicQuietFullDb);
        const float sparseMusicModCue = normalise01 (modAvg, 0.20f, 0.34f);
        const float sparseMusicBandCue = 1.0f - normalise01 (diagnostics.speechFrac, 0.58f, 0.78f);
        const float sparseMusicCenterCue = normalise01 (centerGate, 0.90f, 0.97f);
        const float sparseMusicCue = sparseMusicBandCue
                                     * std::clamp (0.65f * sparseMusicModCue
                                                   + 0.35f * sparseMusicCenterCue,
                                                   0.0f,
                                                   1.0f);
        constexpr float sparseMusicEarlyMaxReduce = 0.60f;
        const float sparseMusicEarlyT = normalise01 (musicQuietDeficit, 1.0f, 7.0f);
        // Music-quiet stays off only for *spoken* dialog. Sung inside a
        // still-latched section (prayer → piano-and-vocal verse) gets the
        // music-quiet brake so verse-chorus contrast survives. Intimate
        // prayer after music still has deep syllable gaps, so sungVoiceW
        // stays 0 and breath-gap scoreEnv dips do not pull lift down
        // (the v0.5.5/0.5.6 worship-pastor case). Ordinary dialog with
        // no recent music is untouched: sungVoiceW is 0.
        const float spokenHold = dialogSectionActive ? (1.0f - sungVoiceW) : 0.0f;
        const float musicQuietGate = (1.0f - spokenHold)
                                     * (dialogSectionActive ? 1.0f : (1.0f - scoreEnv));
        const float musicQuietReduction = musicQuietGate * musicQuietT
                                        * (musicQuietMaxReduce
                                           + sparseMusicExtraReduce * sparseMusicCue);
        const float sparseMusicEarlyReduction = musicQuietGate
                                              * sparseMusicEarlyT
                                              * sparseMusicEarlyMaxReduce
                                              * sparseMusicCue;
        // Sparse transient trains (solo kick/snare/click tracks) can sit far
        // below target by LUFS while already being peak-dominant. Do not let
        // the slow loop add boost to that kind of non-voice material; it only
        // spends limiter headroom and makes drum hits feel more forward. The
        // very-low speechFrac gate keeps dense music and sparse verses eligible
        // for their normal lift.
        constexpr float transientBoostMaxReduce = 0.90f;
        const float transientCrestCue = normalise01 (bedCrestDb, 12.0f, 20.0f);
        const float transientBandCue = 1.0f - normalise01 (diagnostics.speechFrac, 0.05f, 0.12f);
        const float sparseTransientCue = musicQuietGate * transientCrestCue * transientBandCue;

        const float effDepthFinal = effDepth
                                  * (1.0f - comfortReduction)
                                  * (1.0f - musicNearReduction)
                                  * (1.0f - musicQuietReduction)
                                  * (1.0f - sparseMusicEarlyReduction);

        float gainTarget = (effTarget - errLufs) * effDepthFinal;
        if (gainTarget > 0.0f)
        {
            gainTarget *= (1.0f - transientBoostMaxReduce * sparseTransientCue);
            // Sung-vocal boost brake: piano+vocal phrases sit a few LU
            // under TRGT. Pull walks each phrase up ~3 dB, then releases
            // to 0–1 dB in the gaps — the chorus at 0 dB then feels small.
            // Voice Bias sandbags the target; this brake stops leftover
            // Pull toward that target. Spoken (sungVoiceW = 0) is
            // unchanged. Boost-side only — a hot sung chorus still cuts.
            constexpr float sungBoostStartDb   = 0.5f;
            constexpr float sungBoostFullDb    = 3.0f;
            constexpr float sungBoostMaxReduce = 0.90f;
            const float sungBoostT = normalise01 (effTarget - lufs,
                                                  sungBoostStartDb,
                                                  sungBoostFullDb);
            gainTarget *= (1.0f - sungVoiceW * sungBoostT * sungBoostMaxReduce);
        }

        // Dialog floor: when in a confirmed dialog section AND voice
        // is sounding right now, ensure the gain target is at least
        // enough to lift output to (effTarget − floorOffsetLU).
        // Uses full params.depth (not bedness-suppressed) so the
        // floor actually pulls — bedness was the thing dragging
        // dialog way below intent. Pull still applies via
        // params.depth, so users at low Pull get a softer floor.
        //
        // v0.4: floor offset is HF-presence-modulated.
        //   intimate (HF ~0.03)  → 5 LU offset
        //   projected (HF ~0.08) → 5–7 LU offset
        //   handheld (HF ~0.15+) → 7 LU offset
        // Smaller offset = floor sits closer to target = more lift.
        // Intimate used to be 3 LU because the gate dropped quiet words.
        // Those words now reach the rider, so intimate sits next to
        // projected instead of above it.
        //
        // Below the HF guard (~0.015) the floor is suppressed entirely.
        // That band matches music with vocals where the dialog detector
        // might false-positive — better to no-op than lift music.
        constexpr float floorMinOffsetLU = 5.0f;   // intimate: slight extra vs projected
        constexpr float floorMaxOffsetLU = 7.0f;   // projected: less lift
        // Guard at 0.005 — well below real intimate dialog (0.020+
        // sustained) but above pure-music false-positives (0.000–0.003
        // for full-band chorus, down chorus, tender acoustic with no
        // articulation). v0.4.0 had this at 0.015 and the guard fired
        // on real intimate-prayer breath gaps, suppressing the floor
        // 27 % of the time → the regression we measured.
        constexpr float hfGuard          = 0.005f;
        constexpr float hfPresLow        = 0.03f;  // intimate threshold
        constexpr float hfPresHigh       = 0.10f;  // projected threshold
        // Same rideW weight as the depth/bedness ride above, so the floor
        // fades in over scoreEnv 0.40–0.50 instead of snapping on at 0.45.
        // The presence guard stays a hard precondition — it's the music-
        // false-positive suppressor, not part of the voice-activity ramp.
        // gainTarget is lerped UPWARD toward gainToFloor by rideW (the floor
        // only ever lifts): at rideW = 0 it's untouched, at rideW = 1 it's
        // max(gainTarget, gainToFloor) exactly as before.
        if (dialogSectionActive && presenceEma >= hfGuard && rideW > 0.0f)
        {
            const float pres = normalise01 (presenceEma, hfPresLow, hfPresHigh);
            const float floorOffsetLU = floorMinOffsetLU
                                      + (floorMaxOffsetLU - floorMinOffsetLU) * pres;
            const float floorLufs   = effTarget - floorOffsetLU;
            const float gainToFloor = (floorLufs - errLufs) * params.depth;
            // Pad-under-prayer: don't let the floor finish the last
            // couple dB of lift the sparseness path used to add.
            gainTarget += rideW * (1.0f - 0.35f * intimateSlowW)
                        * std::max (0.0f, gainToFloor - gainTarget);
        }

        float gainClamped = std::clamp (gainTarget, -params.maxCutDb, params.maxBoostDb);
        // Section-gap freeze: stop Pull sucking UP into a hole. Cuts
        // still land — leftover boost pinned through show-level talking
        // was the live failure. Skip the hold while still under the
        // floor so off-mic prayer can climb (Mosaic 19:36–20:20).
        if (inSectionGap && ! lastVoicedUnderFloor && gainClamped > gainDb)
            gainClamped = gainDb;
        // Phrase-decay hold: in a latched section, scoreEnv's release
        // still says "voice sounding" while the phrase is already dying.
        // Pull then sucks up leftover boost into the hole (Mosaic Pat
        // 13:34: +4.6 → +8.0 while score 0.88 → 0.47). Only freeze
        // boost-direction when the last voiced moment was already near
        // target; quiet prayer still climbing to the floor must keep
        // sucking up. Cuts still land either way.
        //
        // Spoken that is still scoring (sermon intensity drop, score
        // stays ≥ kBiasSureScore) must keep riding — that is the
        // pastor-settles-down case, not a hole. Sung leftover and
        // score decaying through the unsure band still freeze.
        if (dialogSectionActive && scoreFalling && ! lastVoicedUnderFloor
            && (scoreEnv < kBiasSureScore || sungVoiceW > 0.15f)
            && gainClamped > gainDb)
            gainClamped = gainDb;
        const bool reducing = gainClamped < gainDb;
        // Adaptive-transition boost: within ~1 s of a band onset, lerp the
        // cascade toward the 2×-faster coefficients so the gain change rides
        // the transition's masking. Weight decays linearly to 0 across the
        // window. Spoken ride sits halfway between the user's Speed and
        // Speed 10 (200 / 700 ms) on a latched sermon so intensity still
        // evens without the vocal-rider grab. Music keeps the user's
        // Speed. Quiet intimate prayer slows boosts only (spokenBoostW);
        // cuts stay fast so a piano hit can pull leftover gain down.
        // Sung stays on the slow cascade.
        float boostW = 0.0f;
        if (transBoostSamps > 0)
        {
            boostW = (float) transBoostSamps / (float) std::max (1, transBoostWindowSamps);
            --transBoostSamps;
        }
        const float c2att = att2Coef
                          + (att2CoefSpoken - att2Coef) * spokenFastW
                          + (att2CoefFast - att2Coef) * boostW * (1.0f - spokenFastW);
        const float c2rel = rel2Coef
                          + (rel2CoefSpoken - rel2Coef) * spokenBoostW
                          + (rel2CoefFast - rel2Coef) * boostW * (1.0f - spokenBoostW);

        // Two cascaded one-poles (S-curve): the first stage chases the
        // clamped target, the output chases the first stage. Both run at the
        // 0.65×-TC coefficient (see updateBallistics) so the gain leaves its
        // resting value with zero slope instead of a velocity step, while
        // the overall 10–90% settling matches the prior single pole.
        // Attack/release is selected on the OUTPUT crossing, as before.
        const float c2 = reducing ? c2att : c2rel;
        gainDbStage1 = smoothToward (gainDbStage1, c2, gainClamped);
        gainDb       = smoothToward (gainDb,       c2, gainDbStage1);
        if (! std::isfinite (gainDb) || ! std::isfinite (gainDbStage1))
            gainDb = gainDbStage1 = 0.0f;
    }

    DialogScoreFrame updateDialogScoreState() noexcept
    {
        // Dialog Bias: lower the effective target when the program is
        // voice-dominant so a soloed pastor doesn't punch perceptually
        // above the band at the same LUFS reading.
        //
        // The voice score is a product of four soft gates, each in [0,1];
        // any one can veto, only modNorm sets strength:
        //
        //   rawScore = modNorm * musicGate * centerWeight * harmGate
        //
        //   1. modNorm     — modulation depth at syllabic rates (~2–8 Hz),
        //                    hysteresis-gated. Voice 0.30–0.50; sustained
        //                    accompaniment caps ~0.18. The discriminator.
        //   2. musicGate   — speech-band fraction of in+out-of-band energy.
        //                    Voice ~0.85+; a music bed pulls it down.
        //   3. centerWeight— M/S center-dominance (stereo only; mono → 1).
        //                    Voice is mono-centered; pads/keys carry side.
        //   4. harmGate    — harmonicity gate (v0.8.5): suppresses sustained
        //                    solo tonal instruments that otherwise pass.
        //
        // Speech-band crest is NOT in the score. It used to be the score's
        // soft gate, but crest reads voice-class on sparse music too, so it
        // can't discriminate; it now drives only the bedness depth scaling
        // in updateGainRide.
        //
        // The Dialog Bias knob is a literal LU offset (0..10): knob 5
        // means "dialog should sit 5 LU under target". Score = 1.0 on
        // sustained dialog so the bias actually reaches the knob
        // value rather than hanging halfway.
        //
        // Mod thresholds calibrated against a real reference: mod p10 ≈ 0.37,
        // floor 0.18 sits at the music ceiling so sustained accompaniment
        // scores 0. Vocal-in-music is the false-positive we care about — on
        // a vocal-forward worship mix mod median 0.27, p75 0.34, so the
        // floor must sit above music p75. Dry voice mod p25 ≈ 0.40,
        // median ≈ 0.50, so we still saturate on real dialog.
        // Speech-band fraction of the in-band + out-of-band energy.
        // Voice ~0.85+; a music bed pulls it down (vocal-forward music
        // ~0.6-0.75). Two variants (see the filter setup in prepare()):
        // the fast ratio drives section/bed transition timing, the
        // matched-smoothing classification ratio drives the musicGate
        // and the depth cues.
        const float speechFrac = bpMs / std::max (bpMs + subMs + hiMs, 1.0e-12f);
        const float speechFracCls = bpMs / std::max (bpMs + subMsCls + hiMsCls, 1.0e-12f);

        // Update "recent program is music" memory: audio present
        // (above silence gate) AND mod sits at music levels (< 0.20).
        // EMA grows during music, decays during voice or silence.
        const bool looksLikeMusic = (! gated) && (modAvg < 0.20f);
        musicCtx = smoothTowardOM (musicCtx, musicCtxOneMinusCoef, looksLikeMusic ? 1.0f : 0.0f);

        // Modulation hysteresis with context-scaled engage hold.
        // Engage threshold 0.35, release 0.28. Once mod crosses the
        // engage threshold, we require sustained dwell before flipping
        // modActive — short with no recent music context (~0.5 s,
        // sermon transitions), long when music has been the program
        // (~10 s, song drops can't qualify).
        constexpr float modEngage  = 0.35f;
        constexpr float modRelease = 0.28f;
        constexpr float modHigh    = 0.45f;
        // The long, music-context-scaled hold stops a song's vocal
        // drop from masquerading as dialog — but it only matters while
        // a music bed is actually present. At a real song→speech
        // handoff the band stops (speechFrac jumps into the mid/high
        // 0.80s), so there is little music to mistake the voice for:
        // collapse the hold toward the fast base and engage promptly.
        // Without this, post-song announcements sat ~12 s too quiet
        // before being recognized as dialog. A vocal-forward song intro
        // or presenter-over-walk-on bed keeps more out-of-band energy
        // (speechFrac ~0.74-0.80), so it still gets extra dwell without
        // waiting like full-band music.
        constexpr float noBedSpeechFrac = 0.86f;
        constexpr float beddedSpeechFrac = 0.74f;
        const float bedPresent     = std::clamp ((noBedSpeechFrac - speechFrac)
                                                  / (noBedSpeechFrac - beddedSpeechFrac), 0.0f, 1.0f);
        // A ducked bed keeps out-of-band energy, so bedPresent stays high
        // and the 12 s hold would leave the incoming voice quiet. Track a
        // fast peak of program loudness; once the live level sits 6–12 dB
        // under it while modulation is already in the speech range, collapse
        // that hold. A vocal sitting in an unducked mix does not drop level,
        // so it keeps the long dwell.
        const float programLufs = lufsFromMeanSquare (envMs);
        if (programLufs > duckPeakLufs)
            duckPeakLufs = programLufs;
        else
            duckPeakLufs = smoothToward (duckPeakLufs, duckPeakRelCoef, programLufs);
        const float duckDb = duckPeakLufs - programLufs;
        const float duckHoldScale = (modAvg > modEngage)
            ? 1.0f - std::clamp ((duckDb - 6.0f) / 6.0f, 0.0f, 1.0f)
            : 1.0f;
        const float engageHoldSec  = 0.5f + 12.0f * musicCtx * bedPresent * duckHoldScale;
        const int   engageHoldSamps = (int) (sr * engageHoldSec);
        // Cold-start / post-silence warmup: modIndex is invalid while its
        // DC reference re-converges (see updateGateState) — hold the latch
        // counter at zero so the spike can't engage modActive. Inside a
        // confirmed dialog section the block is skipped: the context is
        // known-dialog, the guarded risk (tonal instrument cold-opening on
        // unknown content) doesn't apply, and blocking there delayed the
        // dialog floor ~1 s on prayer phrases resuming after deep gaps
        // (measured −1.2 LU dips on the Mosaic prayer window).
        const bool modWarmupBlocking = modWarmupSamples > 0 && ! dialogSectionActive;
        if (modWarmupSamples > 0)
        {
            --modWarmupSamples;
            if (modWarmupBlocking)
                modAboveSamples = 0;
        }

        if (modActive)
        {
            if (modAvg < modRelease) { modActive = false; modAboveSamples = 0; }
        }
        else
        {
            if (modAvg > modEngage && ! modWarmupBlocking)
            {
                if (modAboveSamples < engageHoldSamps) ++modAboveSamples;
                else                                   modActive = true;
            }
            else if (modAvg <= modEngage)
            {
                modAboveSamples = 0;
            }
        }

        // Voice-presence score (independent of the DBIAS knob, also
        // used to scale AGC depth on bed-like content below).
        const float modFloor  = modActive ? modRelease : modEngage;
        const float modNorm   = modActive
                                ? std::clamp ((modAvg - modFloor) / (modHigh - modFloor), 0.0f, 1.0f)
                                : 0.0f;

        // Broadband music gate: speech-band fraction of the in-band+
        // out-of-band sum. Voice ~0.85+; vocal-forward music ~0.70.
        // Uses the classification ratio (matched 600 ms smoothing) so
        // hit-rate band alternation can't strobe the gate (v0.9.1).
        constexpr float speechFracLow  = 0.55f;
        constexpr float speechFracHigh = 0.75f;
        const float musicGate  = normalise01 (speechFracCls, speechFracLow, speechFracHigh);

        // M/S center-dominance soft penalty (stereo only; mono → 1.0).
        // centerWeight floors at 0.5, so fully-decorrelated stereo voice
        // (centerGate → 0) caps rawScore at 0.5 — below sectionEngageScore
        // (0.55). Wide-stereo voice therefore cannot enter a dialog section
        // by construction; intended for FOH feeds. If sectionEngageScore is
        // ever lowered below 0.5, stereo content silently gains a path in.
        const float centerDomLow  = extNeuralValid ? 0.890f : 0.85f;
        const float centerDomHigh = extNeuralValid ? 0.955f : 0.95f;
        const float centerDom = MbpMs / std::max (MbpMs + SbpMs, 1.0e-12f);
        const float centerGate = normalise01 (centerDom, centerDomLow, centerDomHigh);
        const float centerWeight = extNeuralValid
                                 ? (0.45f + 0.55f * centerGate)
                                 : (0.5f + 0.5f * centerGate);
        // Diagnostics carry the classification ratio — its consumers
        // (sparseMusicBandCue, transientBandCue) are classification cues.
        diagnostics.speechFrac = speechFracCls;
        diagnostics.centerDominance = centerDom;

        // Harmonicity gate (v0.8.5, crest path tightened v0.9.1). A solo
        // melodic instrument — the motivating case is a Traditional
        // Chinese flute — modulates the 500–4k band at syllabic rates
        // (note onsets, not vibrato) and passes mod/speechFrac/center,
        // falsely reading as dialog and ducking the AGC target. Three
        // cheap features separate instruments from voice:
        //   • spectral flatness (extFlatness, from the processor FFT):
        //     a flute reads ~0.00, speech ≥ ~0.08 in every measured
        //     class (intimate p25 0.083; whisper 0.167; sermon 0.185).
        //   • HF consonant-burst crest (hfCrest): speech bursts in the
        //     >4 kHz consonant band; a sustained tone does not. BUT pick
        //     clicks and piano hammers burst there too — crest alone let
        //     a fingerpicked guitar ride at 6.4 dB of dialog bias.
        //   • flatness contrast (extContrast, v0.9.1): syllabic-rate
        //     swing of the frame flatness. Speech alternates voiced and
        //     unvoiced frames (all speech classes p25 ≥ 0.026); an
        //     onset-rich tonal instrument is statically tonal (guitar/
        //     piano p75 ≤ 0.008). Multiplies the crest path only, so
        //     bursty-HF content must ALSO articulate like speech.
        // Combiner: open when broadband-flat (flat path) OR when HF-
        // bursty AND flatness-alternating (crest·contrast path). The
        // flat path is what keeps whisper (0.167) and telephone-band
        // voice (0.092) alive — neither can be gated by contrast alone.
        // Endpoints validated against the adversarial corpus AND every
        // Mosaic dialog window (analysis/adversarial/measure_features.py).
        constexpr float flatGateLow     = 0.025f;
        constexpr float flatGateHigh    = 0.050f;
        constexpr float crestGateLow    = 1.8f;
        constexpr float crestGateHigh   = 2.8f;
        constexpr float contrastGateLow  = 0.010f;
        constexpr float contrastGateHigh = 0.022f;
        const float hfCrest   = hfPeakEnv / std::max (hfMeanEnv, 1.0e-12f);
        const float flatGate  = normalise01 (extFlatness, flatGateLow, flatGateHigh);
        const float crestGate = normalise01 (hfCrest, crestGateLow, crestGateHigh);
        const float contrastGate = normalise01 (extContrast, contrastGateLow, contrastGateHigh);
        const float harmTarget = std::max (flatGate, crestGate * contrastGate);
        harmGate = smoothToward (harmGate, harmGateCoef, harmTarget);

        // Gap-depth veto (v1.0.4): after recent music, require speech-like
        // envelope valleys before dialog evidence counts. Post-song a
        // cappella singing passes mod/speechFrac/center (it IS a solo,
        // centered, syllabically-modulated voice) but held vowels + room
        // tail keep the envelope floor up: gapDepth ≈ 0.79 on the Aug 15
        // a cappella verse vs ≈ 0.97 on the scripture/sermon that follows,
        // with every measured plain-speech window ≥ 0.93. Scaled by
        // musicCtx so ordinary dialog (no recent music) is untouched.
        // Bench (analysis/dialog_detector_gapatt.py): a cappella false
        // engages 6 → 0–1 (bias 1.9 → ≤0.15 LU); sermon entry +0.19 s;
        // TMM walk-on +0.04 s; full-capture section diff < 1% on both
        // TMM and Mosaic.
        const float gapOpen = normalise01 (gapDepthAvg, kGapDepthLow, kGapDepthHigh);
        const float gapCtxW = normalise01 (musicCtx, 0.15f, 0.35f);
        const float gapGate = 1.0f - gapCtxW * (1.0f - gapOpen);

        if (extNeuralValid)
        {
            const float nnSpSlowC = (extPSpeech > nnSpeechSlowEnv)
                                    ? nnSpeechSlowAttCoef
                                    : nnSpeechSlowRelCoef;
            nnSpeechSlowEnv = smoothToward (nnSpeechSlowEnv, nnSpSlowC,      extPSpeech);
            nnSingingEnv    = smoothToward (nnSingingEnv,    nnSingingCoef,  extPSinging);
            nnApplauseEnv   = smoothToward (nnApplauseEnv,   nnApplauseCoef, extPApplause);
        }

        // PhysicsHybrid keeps scalar harmGate, musicGate, centerWeight, and a
        // soft articulation floor (syllabic mod or envelope valleys) so sustained
        // mid-band orchestral ensembles cannot latch Voice Offset even in mono.
        // Substitutes attack-smoothed speech confidence damped by singing probability
        // instead of modNorm * gapGate, and never drives Voice Bias from nnSingingEnv.
        const float articGate = std::max (normalise01 (modAvg, 0.31f, 0.38f),
                                          normalise01 (gapDepthAvg, 0.87f, 0.93f));
        const float spokenScore = extNeuralValid
            ? nnSpeechSlowEnv * (1.0f - 0.55f * nnSingingEnv)
              * musicGate * centerWeight * harmGate * articGate
            : modNorm * musicGate * centerWeight * harmGate * gapGate;
        // Sung-voice path (scalar fallback ONLY — disabled when extNeuralValid
        // is true, because NeuralVad PhysicsHybrid intentionally rejects sung
        // verses from Voice Bias; pinned by Mosaic 14:28 sungVerse.avgBiasDb < 1.5).
        // Under scalar fallback, held vowels sit under modEngage so spokenScore
        // stays dark; requiring dry speechFrac (0.85+), vocal-phrase modulation,
        // contrastGate, and centerWeight guards against orchestral false triggers.
        const float voiceBand   = normalise01 (speechFracCls, 0.85f, 0.89f);
        const float sungModGate = normalise01 (modAvg, 0.25f, 0.31f);
        const float sungVoiceScore = extNeuralValid
            ? 0.0f
            : voiceBand * musicGate
                        * centerWeight
                        * harmGate
                        * contrastGate
                        * sungModGate;
        const float rawScore = std::max (spokenScore, sungVoiceScore);

        // Applause / broadband-noise detector. Applause crashes the
        // score because it has low speechFrac (broadband, not speech-
        // band) AND high HF fraction (clapping clicks are HF-rich).
        // Voice has speechFrac > 0.85 even when loud; music varies
        // but rarely combines moderate/low speechFrac, sustained high
        // HF energy, and a near-flat detector-band spectrum. Smooth +
        // hysteresis keeps a stray cymbal tick from holding
        // DBIAS, while real applause catches within ~100 ms and
        // releases over a few clap gaps.
        const float hiFrac = hiMs / std::max (bpMs + subMs + hiMs, 1.0e-12f);
        diagnostics.hfFraction = hiFrac;
        const float broadbandEvidence = std::clamp ((0.70f - speechFrac) / 0.20f, 0.0f, 1.0f);
        const float hfRichEvidence    = std::clamp ((hiFrac - 0.22f) / 0.12f, 0.0f, 1.0f);
        const float flatNoiseEvidence = std::clamp ((extFlatness - 0.20f) / 0.30f, 0.0f, 1.0f);
        const float scalarApplauseTarget = broadbandEvidence * hfRichEvidence * flatNoiseEvidence;
        float applauseTarget             = scalarApplauseTarget;
        if (extNeuralValid)
        {
            const float flatAppEvidence = std::max (
                normalise01 (extFlatness, 0.22f, 0.32f),
                normalise01 (hiFrac, 0.14f, 0.22f) * normalise01 (extFlatness, 0.15f, 0.24f));
            const float nnApplauseTarget = normalise01 (nnApplauseEnv, 0.35f, 0.70f)
                                         * (1.0f - normalise01 (nnSpeechSlowEnv, 0.45f, 0.75f))
                                         * flatAppEvidence;
            applauseTarget = std::max (scalarApplauseTarget, nnApplauseTarget);
        }
        const float applauseCoef      = (applauseTarget > applauseEvidence)
                                        ? applauseAttCoef
                                        : applauseRelCoef;
        applauseEvidence = smoothToward (applauseEvidence, applauseCoef, applauseTarget);
        diagnostics.applauseEvidence = applauseEvidence;
        if (applauseHoldActive)
        {
            if (applauseEvidence < 0.25f)
                applauseHoldActive = false;
        }
        else if (applauseEvidence > 0.55f)
        {
            applauseHoldActive = true;
        }
        const bool applauseCandidateNow = applauseHoldActive
                                       || applauseEvidence > 0.03f
                                       || applauseTarget > 0.03f;
        if (applauseCandidateNow)
            applauseProtectSamps = (int) (sr * 2.5);
        else if (applauseProtectSamps > 0)
            --applauseProtectSamps;
        applauseCandidateActive = applauseProtectSamps > 0;

        // Score hold: instant attack, 1.5 s release (scoreRelCoef) smooths
        // brief mod dips through inter-phrase pauses. Applause freeze
        // overrides the release so the score doesn't decay during
        // detected applause moments.
        //
        // Worth knowing how rarely this release actually runs: the whole
        // detector update is skipped while gated or spectrally collapsed,
        // so a real pause freezes the score instead of releasing it. This
        // line only moves on live, above-floor, non-applause content that
        // scores low — music coming in, essentially.
        if (rawScore >= scoreEnv)      scoreEnv = rawScore;
        else if (applauseHoldActive)   { /* hold scoreEnv — applause */ }
        else                           scoreEnv = smoothToward (scoreEnv, scoreRelCoef, rawScore);

        return { speechFrac, centerGate };
    }

    bool updateDialogSectionState (float speechFrac, float lufs) noexcept
    {
        // Dialog-section detection. Once voice has been confidently
        // detected for kSectionEngageHoldSec, enter "dialog section" —
        // and stay in it through inter-phrase gaps up to ~20 s. Two complementary
        // behaviors hang off this state:
        //
        //   1. Dialog floor (active when voice is sounding NOW within
        //      a section): lift the gain so output reaches at least
        //      (effTarget − dialogFloorOffsetLU), bypassing bedness
        //      suppression. Catches soft prayer-over-pad where the
        //      bedness logic was dragging dialog 10+ LU below intent.
        //
        //   2. Section gap freeze (active when voice is silent within
        //      a section): freeze the AGC integrator so gain doesn't
        //      ramp up during sparse-cadence pauses with continuing
        //      pads. When voice resumes, the gain is already where
        //      it was — no walk-up walk-down ride between sentences.
        //
        // scoreEnv has 1.5 s release, so it stays high for ~1.5 s
        // after voice stops. Section-gap freeze kicks in only after
        // sustained silence, not on inter-syllable gaps.
        constexpr float sectionEngageScore  = kSectionEngageScore;   // keep > 0.5 centerWeight floor (see updateDialogScoreState) or wide-stereo voice gains a section path
        constexpr float sectionReleaseScore = 0.25f;
        const bool fastSpeechEngage = extNeuralValid
                                   && nnSingingEnv < 0.12f
                                   && nnSpeechSlowEnv >= 0.70f
                                   && harmGate >= 0.75f
                                   && diagnostics.centerDominance >= 0.92f;
        const int sectionEngageHoldSamps  = fastSpeechEngage
                                          ? (int) (sr * 1.5)
                                          : (int) (sr * kSectionEngageHoldSec);   // confident voice → enter
        const int sectionReleaseHoldSamps = (int)(sr * 20.0);  // 20 s without voice → exit
        if (dialogSectionActive)
        {
            // Band-onset early release: a loud, music-spectral passage
            // (speechFrac collapsed below dialog levels, well above the
            // silence floor) means the band has come back in. End the
            // section in ~0.75 s instead of coasting the 20 s release
            // over a song start — that long hold froze the AGC at the
            // prior speech's boost and over-lifted the song's quiet
            // opening (the prechorus inversion). A prayer pause is quiet
            // pads (lufs low), so the loudness guard keeps it holding.
            // speechFrac must actually leave the dialog band (0.74, not
            // 0.78): light piano/pad under live prayer sits at −21 LUFS
            // with sf flickering 0.75–0.78 and is not a band.
            // Post-speech (musicCtx low): also accept a quieter
            // instrumental — harmGate closed, or sf already out of the
            // dialog band — so a piano intro after sermon is the band
            // coming back, not a 20 s hold then a dump on the next
            // register. Live prayer keeps harmGate open, so −21 pad
            // under voice still cannot take this path.
            const bool postSpeech = musicCtx < 0.25f;
            const float onsetLufs = postSpeech ? kPostSpeechBandOnsetLufs
                                               : kBandOnsetLufs;
            const bool spectralOnset = (speechFrac < kBandOnsetSpeechFrac)
                                    && (lufs > onsetLufs);
            const bool instrumentOnset = postSpeech
                                      && (lufs > kPostSpeechBandOnsetLufs)
                                      && (harmGate < kDialogRideVoiceActive
                                          || (extNeuralValid
                                              && nnSingingEnv > 0.35f
                                              && nnSpeechSlowEnv < 0.35f));
            const bool singingOnset = extNeuralValid
                                   && (nnSingingEnv > 0.55f)
                                   && (nnSpeechSlowEnv < 0.30f)
                                   && (lufs > kBandOnsetLufs);
            const bool bandOnset   = ! applauseCandidateActive
                                   && (spectralOnset || instrumentOnset || singingOnset);
            // Adaptive transition ballistics (v0.9.1, experimental): on the
            // RISING edge of a band onset, arm a ~1 s window during which the
            // gain smoother runs ~2× faster (see updateGainRide). The premise
            // is perceptual masking — when the band slams in, the listener's
            // attention is captured by the new material, so the gain cut that
            // chases the new level is least audible if it completes inside
            // that first second rather than walking down over the song's
            // quiet opening. Only the band-onset edge is armed (the clearest
            // music-after-speech transition); inter-phrase gate blips are not.
            if (bandOnset && ! prevBandOnset)
                transBoostSamps = (int) (sr * 1.0);
            prevBandOnset = bandOnset;
            // Ambiguous vocal-music release: sung voice over pads can sit in
            // the detector's mid-confidence band (above "gap", below confident
            // dialog) for a long time. Holding that as dialog pulls down-chorus
            // moments up toward speech level. True pauses stay on the long
            // section-gap hold. Speech-over-pad (prayer) keeps speechFrac in
            // the high 0.80s while score dips — do not take this 1 s path
            // unless the spectrum has also left the dialog band AND the
            // passage is still at show level. Quiet post-song prayer
            // collapses speechFrac at the noise floor; that is a pause,
            // not sung-over-pad (see kBandOnsetLufs).
            const bool recentMusicContext = musicCtx >= 0.25f;
            const bool ambiguousVocalMusic = recentMusicContext
                                           && ! applauseCandidateActive
                                           && scoreEnv < sectionEngageScore
                                           && scoreEnv >= sectionReleaseScore
                                           && speechFrac < kAmbiguousExitSpeechFrac
                                           && (lufs > kBandOnsetLufs);
            const int  releaseHold = bandOnset ? (int) (sr * 0.75)
                                   : ambiguousVocalMusic ? (int) (sr * 1.0)
                                                         : sectionReleaseHoldSamps;
            // Piano/pad after sermon can flicker scoreEnv above engage
            // (low-register hammers) without being voice. Only a
            // harmGate-open re-engage — real speech — resets the hold.
            const bool reengageOk = (harmGate >= kDialogRideVoiceActive)
                                 && (! extNeuralValid || nnSpeechSlowEnv >= 0.45f);
            if (scoreEnv >= sectionEngageScore && ! bandOnset && reengageOk)
                sectionDecaySamps = 0;
            else
            {
                ++sectionDecaySamps;
                if (sectionDecaySamps >= releaseHold)
                {
                    dialogSectionActive = false;
                    sectionDecaySamps   = 0;
                    lastVoicedUnderFloor = true;
                }
            }
        }
        else
        {
            if (scoreEnv >= sectionEngageScore)
            {
                ++sectionEngageSamps;
                if (sectionEngageSamps >= sectionEngageHoldSamps)
                {
                    dialogSectionActive = true;
                    sectionEngageSamps  = 0;
                    sectionDecaySamps   = 0;
                }
            }
            else
                sectionEngageSamps = 0;

            // No band onset is computed while out of a section; clear the
            // edge memory so re-entry detects a fresh rising edge.
            prevBandOnset = false;
        }

        // Section-gap freeze stays a boolean — freezing the integrator is
        // all-or-nothing, it can't crossfade. Enter below kBiasUnsureScore
        // (meter would be dark) and leave only above kBiasSureScore (full
        // Voice Bias), but only when the last voiced moment was already
        // near target. The old 0.28/0.32 band sat on sung inter-phrase
        // holes (Mosaic Pat 13:44, score 0.17–0.35), so the freeze
        // chattered off and Pull re-boosted +3 → +8 dB between phrases.
        // Applying that wide freeze unconditionally also locked Mosaic
        // communion 19:36 (still 10+ LU under the floor) at leftover
        // song gain. lastVoicedUnderFloor lets those holes keep climbing.
        if (! dialogSectionActive)
            sectionGapActive = false;
        else if (sectionGapActive)
        {
            if (scoreEnv > kBiasSureScore || lastVoicedUnderFloor)
                sectionGapActive = false;
        }
        else
        {
            if (scoreEnv < kBiasUnsureScore && ! lastVoicedUnderFloor)
                sectionGapActive = true;
        }
        return sectionGapActive;
    }

    DetectorFrame updateDetectorFrame (float* const* io, int sampleIndex) noexcept
    {
        float msInst    = 0.0f;
        const bool runBands = (++bandPhase >= bandDecim);
        if (runBands) { bandPhase = 0; bandHeld = BandFrame {}; }
        BandFrame& b = bandHeld;
        float& bpMsInst  = b.bpMsInst;
        float& detMsInst = b.detMsInst;
        float& detPeakInst = b.detPeakInst;
        float& detMonoAbs = b.detMonoAbs;
        float& subMsInst = b.subMsInst;
        float& hiMsInst  = b.hiMsInst;
        float& hfMsInst  = b.hfMsInst;
        float& hfMonoAbs = b.hfMonoAbs;
        float& rawMsInst = b.rawMsInst;
        for (int ch = 0; ch < nch; ++ch)
        {
            const float xRaw = sanitizeDetectorSample (io[ch][sampleIndex]);
            const float k = kw.processSample (ch, xRaw);
            msInst += k * k;
            // Band bank runs at ~48 kHz (see prepare). On high-rate hosts,
            // band-limit before the decimated filters so ultrasonic content
            // can't fold into the HF/presence bands.
            float kBand = k;
            float xBand = xRaw;
            if (bandDecim > 1)
            {
                kBand = processBandAntiAlias (0, ch, k);
                xBand = processBandAntiAlias (1, ch, xRaw);
            }
            if (! runBands) continue;

            // bp band (200-4000 Hz) for broadband classification:
            // speechFrac, M/S center-dominance.
            const float hp = hpCoef * (hpY[ch] + kBand - hpX[ch]);
            hpY[ch] = hp;
            hpX[ch] = kBand;
            lpY[ch] = (1.0f - lpCoef) * hp + lpCoef * lpY[ch];
            const float bp = lpY[ch];

            bpMsInst += bp * bp;

            // det band (500-4000 Hz) for mod and crest. Tighter HP excludes
            // pad warmth and male vocal fundamentals so the detector tracks
            // articulation, not body.
            const float hpDet = hpDetCoef * (hpDetY[ch] + kBand - hpDetX[ch]);
            hpDetY[ch] = hpDet;
            hpDetX[ch] = kBand;
            lpDetY[ch] = (1.0f - lpCoef) * hpDet + lpCoef * lpDetY[ch];
            const float det = lpDetY[ch];

            detMsInst += det * det;
            const float detAbs = std::abs (det);
            if (detAbs > detPeakInst) detPeakInst = detAbs;
            detMonoAbs += detAbs;

            // Out-of-band measurement on the RAW input (not K-weighted),
            // so the comparison to speech-band power isn't biased by the
            // K-weight curve. LP at 80 Hz and HP at 5 kHz, summed across
            // channels; their ms-smoothed sum is compared to bpMs to form
            // the music gate.
            subY[ch] = (1.0f - subLpCoef) * xBand + subLpCoef * subY[ch];
            subMsInst += subY[ch] * subY[ch];
            const float hi = hiHpCoef * (hiY[ch] + xBand - hiX[ch]);
            hiY[ch] = hi;
            hiX[ch] = xBand;
            hiMsInst += hi * hi;

            // HF-presence numerator (>4 kHz). Parallel to hi-band but
            // with a lower corner so consonant articulation around
            // 4–6 kHz contributes — that's the band that separates
            // intimate from projected dialog in the offline analysis.
            const float hf = hfHpCoef * (hfHpY[ch] + xBand - hfHpX[ch]);
            hfHpY[ch] = hf;
            hfHpX[ch] = xBand;
            hfMsInst += hf * hf;
            hfMonoAbs += std::abs (hf);   // for the consonant-burst crest
            // Raw broadband ms — total-power denominator for the
            // HF/total ratio. Not K-weighted; matches the offline
            // measurement that characterised the threshold values.
            rawMsInst += xBand * xBand;
        }
        const float instDen = std::max (bpMsInst + subMsInst + hiMsInst, 1.0e-12f);
        const float instSpeechFrac = bpMsInst / instDen;
        const float LbpInst = lpY[0];
        const float RbpInst = (nch >= 2) ? lpY[1] : LbpInst;
        const float MbpInst = 0.5f * (LbpInst + RbpInst);
        const float SbpInst = 0.5f * (LbpInst - RbpInst);
        const float instCenter = (MbpInst * MbpInst)
            / std::max (MbpInst * MbpInst + SbpInst * SbpInst, 1.0e-12f);
        const float hiFracInst = hiMsInst / instDen;
        float instApplause =
            std::clamp ((0.70f - instSpeechFrac) / 0.20f, 0.0f, 1.0f)
          * std::clamp ((hiFracInst - 0.22f) / 0.12f, 0.0f, 1.0f)
          * std::clamp ((extFlatness - 0.20f) / 0.30f, 0.0f, 1.0f);
        if (extNeuralValid && extPApplause > 0.45f && extPSpeech < 0.25f && extFlatness > 0.20f)
            instApplause = std::max (instApplause, extPApplause * (1.0f - extPSpeech));
        const bool freezeAgcLoudness = applauseCandidateActive && dialogSectionActive;
        // Same four predicates as the later process() copy. This site
        // still has last sample's applause flag — score state has not
        // run yet this sample. Do not share a helper with that site.
        const bool voiceLikeRise = (msInst > envMs)
                                && (instSpeechFrac >= kVoiceLikeSpeechFrac)
                                && (instApplause < kVoiceLikeMaxApplause)
                                && (instCenter >= kVoiceLikeMinCenter);
        // Applause holds the envelope against clap gaps so the ride
        // doesn't cut. Follow a rising, speech-band frame anyway —
        // that's talking, not a clap, and frozen-quiet envMs is what
        // kept leftover boost pinned while the operator was speaking.
        if (! freezeAgcLoudness || voiceLikeRise)
        {
            envMs     = smoothToward (envMs,     msCoef,     msInst);
            gateEnvMs = smoothToward (gateEnvMs, gateMsCoef, msInst);
            spokenMs  = smoothToward (spokenMs,  spokenMsCoef, msInst);
        }
        bpMs      = smoothToward (bpMs,      msCoef,     bpMsInst);
        detMs     = smoothToward (detMs,     msCoef,     detMsInst);
        subMs     = smoothToward (subMs,     bandMsCoef, subMsInst);
        hiMs      = smoothToward (hiMs,      bandMsCoef, hiMsInst);
        subMsCls  = smoothToward (subMsCls,  msCoef,     subMsInst);
        hiMsCls   = smoothToward (hiMsCls,   msCoef,     hiMsInst);
        hfMs      = smoothToward (hfMs,      bandMsCoef, hfMsInst);
        rawMs     = smoothToward (rawMs,     bandMsCoef, rawMsInst);

        // Consonant-burst crest on the >4 kHz band, for the harmonicity
        // gate. envFast (~20 ms) tracks the HF envelope; an instant-attack
        // / ~1 s-release peak over a ~1 s mean gives peak/mean. Speech
        // consonants spike this (~3+); a sustained tone — even a breathy
        // flute with membrane HF — stays low (~1.5). Updated every sample,
        // independent of the gate, so the reading is warm when voice lands.
        hfEnvFast = smoothToward (hfEnvFast, envFastCoef, hfMonoAbs);
        if (hfEnvFast > hfPeakEnv) hfPeakEnv = hfEnvFast;
        else                       hfPeakEnv = hfCrestRelCoef * hfPeakEnv;
        hfMeanEnv = smoothToward (hfMeanEnv, hfMeanCoef, hfEnvFast);

        // M/S in the speech band, derived from the per-channel bp outputs
        // we already computed (linear filter → M=(L+R)/2, S=(L-R)/2 are
        // valid post-filter). Mono input → S=0 → centerDom=1.0, gate
        // becomes a no-op which is the right behavior for mono plugin
        // instances.
        const float Lbp = lpY[0];
        const float Rbp = (nch >= 2) ? lpY[1] : Lbp;
        const float Mbp = 0.5f * (Lbp + Rbp);
        const float Sbp = 0.5f * (Lbp - Rbp);
        MbpMs = smoothToward (MbpMs, bandMsCoef, Mbp * Mbp);
        SbpMs = smoothToward (SbpMs, bandMsCoef, Sbp * Sbp);

        // Spectral-collapse detection: when the spectrum collapses to LF
        // (lowpass effect / outro pad / kick-only breakdown), LUFS
        // underreads perceptual loudness by 4–8 dB and the AGC would
        // otherwise apply a large boost — then slam down when the full
        // band returns. We freeze the AGC integrator the same way the
        // silence gate does so the section plays at whatever gain we had
        // entering it. The instantaneous subFrac swings on every kick
        // hit, so we threshold off a 1.5 s smoothed version — a real
        // lowpass effect sustains, a kick does not. Threshold sits well
        // above any tested non-effect music (Storm Tamer p95 ≈ 0.68);
        // a true lowpass-to-pad section reads 0.85+.
        constexpr float collapseEnter = 0.75f;
        constexpr float collapseExit  = 0.55f;
        const float subFracInst = subMs / std::max (subMs + bpMs + hiMs, 1.0e-12f);
        subFracSlow = smoothToward (subFracSlow, subFracSlowCoef, subFracInst);
        if (spectrallyCollapsed) { if (subFracSlow < collapseExit)  spectrallyCollapsed = false; }
        else                     { if (subFracSlow > collapseEnter) spectrallyCollapsed = true;  }

        // det peak — drives the bedness crest factor on 500-4000 band.
        if (detPeakInst > detPeakLin) detPeakLin = detPeakInst;
        else                          detPeakLin = peakRelCoef * detPeakLin;

        // Detector-band envelope follower → syllabic-modulation tracking
        // on the 500-4000 Hz band (vocal articulation, not low-mid body).
        // envFast chases the syllabic rate (~20 ms TC clean to ~8 Hz).
        // modSlowEnv smooths over ~250 ms — averages out a few syllables
        // for a DC reference. ac is the AC component of the envelope at
        // 2–8 Hz syllabic rates. We square, average over ~250 ms, sqrt,
        // and normalize by the DC reference: a proper RMS modulation
        // index. Voice scores ~0.3–0.5; sustained music ~0.05–0.12.
        envFast = smoothToward (envFast, envFastCoef, detMonoAbs);
        // Modulation index is AC/DC of this envelope. The variance EMA
        // decays as a square root and the DC reference decays linearly, so
        // once a pause collapses the reference the ratio runs away — tens,
        // then thousands — and the 300 ms average remembers that for
        // seconds after the program returns. Every consumer saturates by
        // ~0.45 (voice ~0.3–0.5, music ~0.05–0.12); anything above 1 is
        // the denominator, not syllabic depth. Freeze the cascade while
        // the gate or a spectral collapse already says "this isn't
        // program," and never let one sample pull the average past 1.
        // envFast itself keeps moving so the gap-depth window still sees
        // the valley.
        const bool modMeasure = ! gated && ! spectrallyCollapsed;
        if (modMeasure)
        {
            modSlowEnv = smoothToward (modSlowEnv, modSlowCoef, envFast);
            const float ac = envFast - modSlowEnv;
            modVarAvg = smoothToward (modVarAvg, modVarCoef, ac * ac);
            constexpr float kModRefFloor = 1.0e-5f;
            if (modSlowEnv >= kModRefFloor)
            {
                const float modRms = std::sqrt (std::max (modVarAvg, 0.0f));
                const float modIndex = std::min (modRms / modSlowEnv, 1.0f);
                modAvg = smoothToward (modAvg, modAvgCoef, modIndex);
            }
        }

        // Gap depth (v1.0.4): trailing 1.5 s valley/peak of envFast on a
        // ~1 ms grid. Speech articulation leaves near-silent inter-syllable
        // valleys (gapDepth → 1); held sung vowels, room tail, and beds keep
        // the envelope floor up (gapDepth → 0). Feeds the gap-depth veto in
        // updateDialogScoreState. The TRUE sliding-window min/max is load-
        // bearing: decay-tracker approximations were bench-tested and
        // collapse the speech/sung separation (sermon slid into the veto
        // range). Cost: 2×1500 comparisons per ms, ~60 compares per sample.
        // Runs every sample, independent of the gate, like hfPeakEnv, so
        // the reading is warm when the score path unfreezes.
        if (++gapSampleCount >= gapBlockSamples)
        {
            gapSampleCount = 0;
            gapHist[(size_t) gapHistWrite] = envFast;
            gapHistWrite = (gapHistWrite + 1) % kGapHistLen;
            if (gapHistFill < kGapHistLen) ++gapHistFill;
            float gapMin = gapHist[0];
            float gapMax = gapHist[0];
            for (int i = 1; i < gapHistFill; ++i)
            {
                const float v = gapHist[(size_t) i];
                gapMin = std::min (gapMin, v);
                gapMax = std::max (gapMax, v);
            }
            const float gapInst = 1.0f - gapMin / std::max (gapMax, 1.0e-12f);
            gapDepthAvg = smoothToward (gapDepthAvg, gapAvgCoef, gapInst);
        }

        return { lufsFromMeanSquare (envMs), lufsFromMeanSquare (gateEnvMs),
                 msInst, instSpeechFrac, instApplause, instCenter };
    }

    void updateDiagnostics (float levelerGrDb) noexcept
    {
        diagnostics.modulationIndex     = modAvg;
        diagnostics.voiceScore          = scoreEnv;
        diagnostics.spokenRideW         = spokenRideEnv;
        diagnostics.dialogBiasDb        = lastBiasDb;
        diagnostics.presence            = presenceEma;
        diagnostics.applauseEvidence    = applauseEvidence;
        diagnostics.sparseness          = lastSparseness;
        diagnostics.baselineLufs        = (float) baselineLufs;
        diagnostics.levelerGrDb         = levelerGrDb;
        diagnostics.gateActive          = gated;
        diagnostics.applauseHoldActive  = applauseHoldActive;
        diagnostics.spectrallyCollapsed = spectrallyCollapsed;
        diagnostics.dialogSectionActive = dialogSectionActive;
        diagnostics.gapDepth            = gapDepthAvg;
        diagnostics.floorHoldActive     = holdGainForSpokenFloor;
    }

    void updateBallistics()
    {
        attCoef = timeCoef (sr, params.attackMs * 0.001);
        relCoef = timeCoef (sr, params.releaseMs * 0.001);
        // Two-pole S-curve smoother on gainDb (see updateGainRide). A single
        // one-pole's step response has a discontinuous first derivative — the
        // gain velocity jumps from 0 to maximum the instant the target moves,
        // perceived as the leveler "grabbing" even on a modest excursion.
        // Cascading two poles makes the onset start at zero slope. Each stage
        // runs at 0.65× the time constant so the cascade's 10–90% settling
        // matches the original single pole: the goal is a smoother gain
        // trajectory, not a faster (or slower) AGC.
        constexpr double kCascadeTcScale = 0.65;
        att2Coef = timeCoef (sr, params.attackMs  * 0.001 * kCascadeTcScale);
        rel2Coef = timeCoef (sr, params.releaseMs * 0.001 * kCascadeTcScale);
        // Adaptive-transition coefficients: the same cascade at half the
        // time constant (2× faster). updateGainRide lerps toward these
        // during a band-onset boost window (see updateDialogSectionState).
        att2CoefFast = timeCoef (sr, params.attackMs  * 0.001 * kCascadeTcScale * 0.5);
        rel2CoefFast = timeCoef (sr, params.releaseMs * 0.001 * kCascadeTcScale * 0.5);
        // Latched spoken ride: halfway between the configured Speed and
        // Speed 10 (200 / 700 ms). Full Speed 10 was grabbing dialogue
        // a bit hard; music stays on the configured value.
        //
        // The min() enforces the invariant that this branch only ever
        // speeds the ride up. Averaging alone does that only while the
        // configured value is the slower of the two, and the Speed map
        // bottoms out at exactly 200 / 700, so nothing currently trips
        // the clamp. The retired Vocal Rider path did: it passed
        // 80 / 250 ms, which the average dragged out to 140 / 475 ms,
        // making speech slower than asked on the one branch meant to
        // quicken it. Kept because re-tuning the Speed endpoints or
        // adding another ballistics source reopens that trap silently.
        const double attS = params.attackMs  * 0.001;
        const double relS = params.releaseMs * 0.001;
        att2CoefSpoken = timeCoef (sr, std::min (attS, (attS + 0.200) * 0.5) * kCascadeTcScale);
        rel2CoefSpoken = timeCoef (sr, std::min (relS, (relS + 0.700) * 0.5) * kCascadeTcScale);
    }

    void updateHold()
    {
        holdSamples = (int) std::max (0.0, sr * params.gateHoldMs * 0.001);
    }

    double sr {48000.0};
    static constexpr int kMaxChannels = 2;
    int    nch {2};

    Params params;
    KWeighting kw;

    float msCoef     {0};
    float envMs      {1.0e-12f};
    float gateMsCoef {0};
    float gateEnvMs  {1.0e-12f};
    float spokenMsCoef {0};
    float spokenMs   {1.0e-12f};
    float peakRelCoef{0};
    float biasAttCoef{0};
    float biasAttCoefInSection{0};
    float biasRelCoef{0};
    float biasRelCoefFast{0};

    // Voice detector: parallel speech-band bandpasses.
    //   bp (200-4000 Hz): broadband classification (speechFrac, M/S).
    //   det (500-4000 Hz): mod and crest measurements (vocal articulation
    //                      band, excluding pad/warmth confounders).
    float hpCoef       {0};
    float lpCoef       {0};
    float hpDetCoef    {0};
    // Band-bank decimation (see prepare). bandHeld carries the last
    // computed instantaneous band frame across the skipped samples.
    struct BandFrame
    {
        float bpMsInst    = 0.0f;
        float detMsInst   = 0.0f;
        float detPeakInst = 0.0f;
        float detMonoAbs  = 0.0f;
        float subMsInst   = 0.0f;
        float hiMsInst    = 0.0f;
        float hfMsInst    = 0.0f;
        float hfMonoAbs   = 0.0f;
        float rawMsInst   = 0.0f;
    };
    int       bandDecim {1};
    int       bandPhase {0};
    BandFrame bandHeld  {};
    // 4th-order Butterworth low-pass (two biquads) ahead of band-bank
    // decimation, for the K-weighted [0] and raw [1] detector inputs.
    // Only runs when bandDecim > 1.
    struct BiquadCoefs { float b0 {1}, b1 {0}, b2 {0}, a1 {0}, a2 {0}; };
    struct BiquadState { float z1 {0}, z2 {0}; };
    BiquadCoefs bandAaCoefs[2] {};
    BiquadState bandAaState[2][2][kMaxChannels] {};

    void configureBandAntiAlias (double bandRate) noexcept
    {
        // Corner at 0.45 × the decimated rate: flat through the 16 kHz the
        // HF/presence bands were calibrated on, at least 29 dB down at what folds
        // onto 4–5 kHz.
        constexpr double kQ[2] { 0.54119610014619698, 1.3065629648763766 };
        const double fc = 0.45 * bandRate;
        const double kT = std::tan (juce::MathConstants<double>::pi * fc / sr);
        for (int s = 0; s < 2; ++s)
        {
            const double norm = 1.0 / (1.0 + kT / kQ[s] + kT * kT);
            const double b0 = kT * kT * norm;
            bandAaCoefs[s].b0 = (float) b0;
            bandAaCoefs[s].b1 = (float) (2.0 * b0);
            bandAaCoefs[s].b2 = (float) b0;
            bandAaCoefs[s].a1 = (float) (2.0 * (kT * kT - 1.0) * norm);
            bandAaCoefs[s].a2 = (float) ((1.0 - kT / kQ[s] + kT * kT) * norm);
        }
    }

    float processBandAntiAlias (int signal, int ch, float x) noexcept
    {
        for (int s = 0; s < 2; ++s)
        {
            const auto& c = bandAaCoefs[s];
            auto& st = bandAaState[signal][s][ch];
            const float y = c.b0 * x + st.z1;
            st.z1 = c.b1 * x - c.a1 * y + st.z2;
            st.z2 = c.b2 * x - c.a2 * y;
            x = y;
        }
        return x;
    }
    float hpY[2]       {0, 0};
    float hpX[2]       {0, 0};
    float lpY[2]       {0, 0};
    float hpDetY[2]    {0, 0};
    float hpDetX[2]    {0, 0};
    float lpDetY[2]    {0, 0};
    float bpMs         {1.0e-12f};
    float detMs        {1.0e-12f};
    float detPeakLin   {1.0e-6f};
    float envFastCoef  {0};
    float envFast      {0};
    float modSlowCoef  {0};
    float modVarCoef   {0};
    float modAvgCoef   {0};
    float modSlowEnv   {0};
    float modVarAvg    {0};
    float modAvg       {0};

    // Broadband music gate: measure energy below 80 Hz (kick/bass/lowpass) and above
    // 5 kHz (cymbals/air) on the raw input. Voice is concentrated in the
    // speech band (~85%+); music almost always has substantial out-of-band
    // content. Used as a multiplicative gate on voiceScore so a powerful
    // vocal-in-music chorus — where mod alone looks voice-like — is still
    // suppressed by the bass+cymbals around it.
    float subLpCoef    {0};
    float hiHpCoef     {0};
    float subY[2]      {0, 0};
    float hiY[2]       {0, 0};
    float hiX[2]       {0, 0};
    float bandMsCoef   {0};
    float subMs        {1.0e-12f};
    float hiMs         {1.0e-12f};
    // Classification-grade out-of-band smoothers (v0.9.1): same filter
    // outputs, msCoef (~600 ms) smoothing matched to bpMs. Feed the
    // musicGate / depth cues; the fast subMs/hiMs keep serving the
    // transition logic (bedPresent, bandOnset, applause, collapse).
    float subMsCls     {1.0e-12f};
    float hiMsCls      {1.0e-12f};
    float subFracSlowCoef {0};
    float subFracSlow  {0};
    bool  spectrallyCollapsed {false};

    // HF-presence index (v0.4). HP at 4 kHz on raw input → ms → ratio against
    // raw broadband ms → asymmetric EMA (200 ms attack, 3 s release).
    // Discriminates intimate from projected dialog (offline analysis showed
    // ~0.03 vs ~0.08 in real material) and is gated below 0.005 to no-op when
    // the dialog detector mis-fires on pure music. Held through section gaps
    // via the inSectionGap branch in process(), so the first phrase post-pause
    // keeps its floor.
    float hfHpCoef       {0};
    float hfHpY[2]       {0, 0};
    float hfHpX[2]       {0, 0};
    float hfMs           {1.0e-12f};
    float rawMs          {1.0e-12f};
    float presenceAttCoef{0};
    float presenceRelCoef{0};
    float presenceEma    {0.0f};

    // Harmonicity gate (v0.8.5, crest path tightened v0.9.1): suppresses
    // solo tonal instruments whose note-onset modulation otherwise reads as
    // dialog. Combiner: max(flatGate, crestGate · contrastGate).
    //   • extFlatness — 500–4k spectral flatness, fed in from the processor's
    //     SpectralFlatness FFT (tonal instrument low, speech high).
    //   • hfCrest — peak/mean of the >4 kHz envelope: consonant bursts spike
    //     it (speech high), a sustained tone does not — but pick clicks and
    //     piano hammers DO, hence:
    //   • extContrast — syllabic-rate flatness modulation (voiced/unvoiced
    //     alternation), also from the processor FFT. Gates the crest path
    //     so HF-bursty content must also articulate like speech.
    // The combined gate is EMA-smoothed (harmGate) and multiplies rawScore.
    float extFlatness    {1.0f};
    float extContrast    {1.0f};
    float extPSpeech     {0.0f};
    float extPSinging    {0.0f};
    float extPApplause   {0.0f};
    bool  extNeuralValid {false};
    float nnSpeechSlowAttCoef {0};
    float nnSpeechSlowRelCoef {0};
    float nnSingingCoef       {0};
    float nnApplauseCoef      {0};
    int   nnSingingDecayDelaySamps    {24000};
    int   nnSpeechSlowDecayDelaySamps {105600};
    float nnSpeechSlowEnv {0.0f};
    float nnSingingEnv    {0.0f};
    float nnApplauseEnv   {0.0f};
    float hfCrestRelCoef {0};
    float hfMeanCoef     {0};
    float harmGateCoef   {0};
    float hfEnvFast      {0.0f};
    float hfPeakEnv      {1.0e-6f};
    float hfMeanEnv      {1.0e-12f};
    float harmGate       {0.0f};   // starts closed — see reset()

    // v0.5 sparseness modulator: 45 s gated EMA on the slow LUFS reading
    // (baselineLufs), with the delta between baseline and current loudness
    // — gated on HF-presence — driving DBIAS. Held through inSectionGap so
    // a 5–10 s pad-only pause inside a prayer doesn't drag baseline down.
    // Initialised to a reasonable program loudness in reset() to avoid a
    // sparseness-spike on first load.
    double baselineLufsOneMinusCoef {0};   // stores (1−coef); see smoothTowardOM
    double baselineLufs     {-23.0f};
    float lastSparseness   {0.0f};
    // Last chorus-level input LUFS. See updateEffectiveTarget.
    float musicAnchorAttCoef {0};
    double musicAnchorRelOneMinusCoef {0};
    float musicAnchorDialogRelOneMinusCoef {0};
    double musicAnchorLufs {-120.0f};
    float musicAnchorWeight {0.0f};
    float spokenRideEnv {0.0f};
    int   spokenRideSamps {0};
    int   spokenRideHoldSamps {0};
    float spokenRideAttCoef {0};
    float spokenRideRelCoef {0};
    int   spokenBelowFloorSamps {0};
    int   spokenGateHangSamps {0};
    bool  holdGainForSpokenFloor {false};
    float lastSungVoiceW {0.0f};
   #if STREAM_LEVELER_PROCESSOR_TEST
    float testSungVoiceWeight {-1.0f};
   #endif
    FloorActivity floorActivity {};

    // M/S center-dominance for the speech band. Voice is mono and centered
    // (centerDom ~1.0); keys, pads, cymbals carry side energy. Used as a
    // soft penalty (centerWeight = 0.5 + 0.5*gate), not a hard gate, so
    // center-panned BGVs and stereo room ambience aren't fully zeroed and
    // a mono plugin instance (S=0 → centerDom=1.0) is unaffected.
    float MbpMs        {1.0e-12f};
    float SbpMs        {1.0e-12f};

    // Dialog-bias detector state: hysteresis on modGate (committed once mod
    // crosses engage threshold; only released when it falls below a lower
    // release threshold) plus a short hold on the score itself so brief
    // mod dips between phrases don't make the bias hiccup.
    bool  modActive    {false};
    float scoreEnv     {0.0f};
    float scoreEnvPrev {0.0f};
    float scoreRelCoef {0};
    float applauseAttCoef {0};
    float applauseRelCoef {0};
    float applauseEvidence {0.0f};
    bool  applauseCandidateActive {false};
    int   applauseProtectSamps {0};
    bool  applauseHoldActive {false};

    // "Recent program type" memory. Slow EMA over ~30s of "this looks like
    // music" (audio present + mod low). When high, voice detection requires
    // a longer dwell before engaging — so a song drop with solo vocal does
    // not flip DBIAS on for the few seconds before the band returns. After
    // sustained sermon (or silence), this decays and engagement is fast.
    float musicCtxOneMinusCoef {0};   // stores (1−coef); see smoothTowardOM
    float musicCtx     {0.0f};
    float duckPeakLufs { -120.0f };
    float duckPeakRelCoef {0};
    int   modAboveSamples {0};

    // Gap-depth veto state (v1.0.4): 1.5 s of envFast on a ~1 ms grid.
    // 1500 slots regardless of sample rate; gapBlockSamples is the stride.
    static constexpr int kGapHistLen = 1500;
    std::array<float, kGapHistLen> gapHist {};
    int   gapBlockSamples {48};
    int   gapSampleCount  {0};
    int   gapHistWrite    {0};
    int   gapHistFill     {0};
    float gapAvgCoef      {0};
    float gapDepthAvg     {0.0f};
    // Mod-cascade warmup (v0.9.1): blocks NEW modActive latching for ~1 s
    // after reset or after the gate reopens from ≥1 s of silence, while
    // the modulation detector's DC reference re-converges. See
    // updateGateState / updateDialogScoreState.
    int   modWarmupSamples {0};
    int   gatedRunSamples  {0};

    // Dialog-section state. Engages after ~2 s of confident voice, holds
    // through gaps up to ~20 s of low score before releasing. Drives the
    // dialog floor (gain lift) when voice is sounding inside a section,
    // and the section-gap freeze (integrator hold) when voice is silent
    // inside a section.
    bool dialogSectionActive {false};
    bool sectionGapActive    {false};   // hysteretic gap-freeze state
    bool lastVoicedUnderFloor {true};   // last ride-level voice still needed floor lift
    float voicedFastPeakLufs {-120.0f}; // fast-detector peak of the current phrase
    int  sectionEngageSamps  {0};
    int  sectionDecaySamps   {0};

    float attCoef    {0};
    float relCoef    {0};
    float att2Coef   {0};   // 0.65×-TC stage coefs for the S-curve cascade
    float rel2Coef   {0};
    float att2CoefFast {0}; // 2×-faster cascade coefs for the transition boost
    float rel2CoefFast {0};
    float att2CoefSpoken {0}; // midway Speed ↔ Speed-10 cascade for spoken ride
    float rel2CoefSpoken {0};
    float gainDb     {0};
    float gainDbStage1 {0};  // first pole of the gainDb S-curve cascade
    float cachedGainDbForExp {0}; // memo for exp(kLn10Over20·gainDb); 0 → 1.0f
    float cachedGainLin      {1};
    // Adaptive transition ballistics: band-onset arms transBoostSamps to the
    // window length; updateGainRide decays it and lerps the cascade faster.
    int   transBoostSamps {0};
    int   transBoostWindowSamps {0};
    bool  prevBandOnset   {false};
    float lastBiasDb {0};
    float lastBiasAsymptoteDb {0};
    Diagnostics diagnostics;

    bool gated        {false};
    int  holdSamples  {0};
    int  gatedSamples {0};
};
} // namespace mkc::dsp
