#pragma once

#include "KWeighting.h"

#include <algorithm>
#include <cmath>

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
public:
    struct Params
    {
        float targetLufs = -16.0f;
        float attackMs   = 800.0f;
        float releaseMs  = 3000.0f;
        float maxBoostDb = 12.0f;
        float maxCutDb   = 24.0f;
        float gateLufs   = -45.0f;   // freeze below this loudness
        float gateHoldMs = 250.0f;   // once gated, stay gated at least this long
        float depth      = 1.0f;     // 0..1: how much of the loudness error to correct
        float voiceBias  = 0.5f;     // 0..1: how much to lower target on high-crest content
    };

    void prepare (double sampleRate, int numChannels)
    {
        sr  = sampleRate;
        nch = numChannels;
        kw.prepare (sampleRate, numChannels);

        // Slow detector for the AGC's loudness measurement. ~600 ms means the
        // reading averages over musical phrases instead of tracking every bar,
        // so chorus-vs-verse density swings don't make the AGC chase the
        // arrangement — it tracks the section-level arc instead.
        msCoef     = (float) std::exp (-1.0 / (sampleRate * 0.600));   // ~600 ms
        // Fast detector for the gate decision so we freeze between phrases
        // before the AGC has time to push gain back up.
        gateMsCoef = (float) std::exp (-1.0 / (sampleRate * 0.004));   // ~4 ms
        // Peak detector for crest-factor measurement. Instant attack catches
        // every consonant; ~500 ms exponential release lets the peak hold
        // across a phrase so the crest reading reflects the program, not the
        // last sample.
        peakRelCoef = (float) std::exp (-1.0 / (sampleRate * 0.500));  // ~500 ms
        // Voice Bias smoothing — keeps the bias offset from chasing every
        // momentary crest swing. Quicker rise than before so VBIAS actually
        // reaches its working value during a sustained phrase; release a
        // touch quicker too so the pastor isn't held quiet when the band
        // re-enters.
        biasAttCoef = (float) std::exp (-1.0 / (sampleRate * 1.0));    // ~1.0 s rising
        biasRelCoef = (float) std::exp (-1.0 / (sampleRate * 0.8));    // ~0.8 s falling

        // Voice-detection band: 200 Hz – 4 kHz speech band, one-pole HP and LP
        // chained. Crest factor is computed inside this band so kick drums and
        // bass synths don't disguise music as voice, and high-frequency
        // sibilance doesn't dominate either. K-weighting is preserved upstream
        // for the LUFS-spec detector — these filters are crest-path only.
        constexpr float fcHp = 200.0f;
        constexpr float fcLp = 4000.0f;
        hpCoef = (float) std::exp (-2.0 * M_PI * fcHp / sampleRate);
        lpCoef = (float) std::exp (-2.0 * M_PI * fcLp / sampleRate);
        // Modulation-depth detector for the speech band. Voice has strong
        // 2–8 Hz syllabic modulation; sustained music has very little.
        // envFast (~20 ms) tracks the syllabic envelope. modSlow (~250 ms)
        // averages over a few syllables to give a DC reference. The AC
        // component (envFast − modSlow) is the modulation; we square it,
        // average over ~250 ms, take sqrt, and normalize by the DC reference
        // to get a proper modulation index — voice ~0.3–0.5, music ~0.05–0.12.
        envFastCoef = (float) std::exp (-1.0 / (sampleRate * 0.020));   // ~20 ms env
        modSlowCoef = (float) std::exp (-1.0 / (sampleRate * 0.250));   // ~250 ms DC ref
        modVarCoef  = (float) std::exp (-1.0 / (sampleRate * 0.250));   // ~250 ms variance
        modAvgCoef  = (float) std::exp (-1.0 / (sampleRate * 0.300));   // ~300 ms output smoothing

        reset();
        updateBallistics();
        updateHold();
    }

    void reset()
    {
        kw.reset();
        envMs        = 1.0e-12f;
        gateEnvMs    = 1.0e-12f;
        peakKLin     = 1.0e-6f;
        gainDb       = 0.0f;
        gated        = false;
        gatedSamples = 0;
        for (auto& v : hpY)     v = 0.0f;
        for (auto& v : hpX)     v = 0.0f;
        for (auto& v : lpY)     v = 0.0f;
        bpMs         = 1.0e-12f;
        bpPeakLin    = 1.0e-6f;
        envFast      = 0.0f;
        modSlowEnv   = 0.0f;
        modVarAvg    = 0.0f;
        modAvg       = 0.0f;
    }

    void setParams (const Params& p)
    {
        params = p;
        updateBallistics();
        updateHold();
    }

    const Params& getParams() const noexcept { return params; }

    // Magnitude of the active Voice Bias target offset, in dB (positive).
    float getLastBiasDb() const noexcept { return lastBiasDb; }

    // True while the gate is freezing the AGC integrator.
    bool isGated() const noexcept { return gated; }

    // Returns most recent gain reduction in dB (positive = attenuating).
    float process (float* const* io, int numSamples) noexcept
    {
        constexpr float ln10over20 = 0.11512925465f;
        constexpr float gateHystDb = 3.0f;
        float lastGrDb = 0.0f;

        for (int n = 0; n < numSamples; ++n)
        {
            float msInst    = 0.0f;
            float peakInst  = 0.0f;
            float bpMsInst  = 0.0f;
            float bpPeakInst= 0.0f;
            float bpMonoAbs = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
            {
                const float k = kw.processSample (ch, io[ch][n]);
                msInst += k * k;
                const float kAbs = std::abs (k);
                if (kAbs > peakInst) peakInst = kAbs;

                // Speech-band bandpass on the K-weighted signal: one-pole HP
                // at 200 Hz then one-pole LP at 4 kHz. Used only for the
                // voice-detection path.
                const float hp = hpCoef * (hpY[ch] + k - hpX[ch]);
                hpY[ch] = hp;
                hpX[ch] = k;
                lpY[ch] = (1.0f - lpCoef) * hp + lpCoef * lpY[ch];
                const float bp = lpY[ch];

                bpMsInst += bp * bp;
                const float bpAbs = std::abs (bp);
                if (bpAbs > bpPeakInst) bpPeakInst = bpAbs;
                bpMonoAbs += bpAbs;
            }
            envMs     = msCoef     * envMs     + (1.0f - msCoef)     * msInst;
            gateEnvMs = gateMsCoef * gateEnvMs + (1.0f - gateMsCoef) * msInst;
            bpMs      = msCoef     * bpMs      + (1.0f - msCoef)     * bpMsInst;

            // K-weighted peak: instant attack, exponential release.
            if (peakInst > peakKLin) peakKLin = peakInst;
            else                     peakKLin = peakRelCoef * peakKLin;
            // Speech-band peak (parallel detector for the crest reading).
            if (bpPeakInst > bpPeakLin) bpPeakLin = bpPeakInst;
            else                        bpPeakLin = peakRelCoef * bpPeakLin;

            // Speech-band envelope follower → syllabic-modulation tracking.
            // envFast chases the syllabic rate (~20 ms TC clean to ~8 Hz).
            // modSlowEnv smooths over ~250 ms — averages out a few syllables
            // for a DC reference. ac is the AC component of the envelope at
            // 2–8 Hz syllabic rates. We square, average over ~250 ms, sqrt,
            // and normalize by the DC reference: a proper RMS modulation
            // index. Voice scores ~0.3–0.5; sustained music ~0.05–0.12.
            envFast    = envFastCoef * envFast    + (1.0f - envFastCoef) * bpMonoAbs;
            modSlowEnv = modSlowCoef * modSlowEnv + (1.0f - modSlowCoef) * envFast;
            const float ac = envFast - modSlowEnv;
            modVarAvg = modVarCoef * modVarAvg + (1.0f - modVarCoef) * (ac * ac);
            const float modRms   = std::sqrt (std::max (modVarAvg, 0.0f));
            const float modIndex = modRms / std::max (modSlowEnv, 1.0e-9f);
            modAvg = modAvgCoef * modAvg + (1.0f - modAvgCoef) * modIndex;

            const float lufs     = -0.691f + 10.0f * std::log10 (std::max (envMs,     1.0e-12f));
            const float gateLufs = -0.691f + 10.0f * std::log10 (std::max (gateEnvMs, 1.0e-12f));

            // Gate decision uses the FAST detector so we freeze within a few ms
            // of a phrase ending — before the slow AGC ballistics pull gain up.
            // Once gated, hold for at least gateHoldMs so a stray mouth click or
            // breath spike can't bounce the gate open mid-pause and let the AGC
            // creep up before the next phrase lands.
            if (gated)
            {
                if (gatedSamples < holdSamples) ++gatedSamples;
                else if (gateLufs > params.gateLufs + gateHystDb) gated = false;
            }
            else
            {
                if (gateLufs < params.gateLufs) { gated = true; gatedSamples = 0; }
            }

            if (! gated)
            {
                // Voice Bias: lower the effective target when the program is
                // voice-dominant so a soloed pastor doesn't punch perceptually
                // above the band at the same LUFS reading. Two features
                // combine multiplicatively the way broadcast voice detectors
                // gate dialnorm:
                //   1. Speech-band crest factor (peak vs RMS, 200–4000 Hz):
                //      ~10–12 dB on music, ~15–16 dB on dialog.
                //   2. Modulation depth at syllabic rates (~2–8 Hz): high on
                //      speech, low on sustained music.
                // Either one alone → low score. Both high → voice.
                constexpr float crestLowDb   = 7.0f;    // measured: voice speech-band crest sits ~7–14 dB
                constexpr float crestHighDb  = 10.0f;   // voice median 9.1 dB → full score around p65
                constexpr float modLow       = 0.10f;   // measured: voice mod p10 0.30; music ~0.05–0.10
                constexpr float modHigh      = 0.25f;   // voice median 0.51 → fully clipped at modNorm=1
                constexpr float maxOffsetDb  = 12.0f;
                float biasTargetDb = 0.0f;
                if (params.voiceBias > 0.0f)
                {
                    const float peakDb     = 20.0f * std::log10 (std::max (bpPeakLin, 1.0e-6f));
                    const float rmsDb      = 10.0f * std::log10 (std::max (bpMs,     1.0e-12f));
                    const float crestDb    = peakDb - rmsDb;
                    const float crestNorm  = std::clamp ((crestDb - crestLowDb)
                                                           / (crestHighDb - crestLowDb), 0.0f, 1.0f);
                    const float modNorm    = std::clamp ((modAvg - modLow)
                                                           / (modHigh - modLow), 0.0f, 1.0f);
                    const float voiceScore = crestNorm * modNorm;
                    biasTargetDb = maxOffsetDb * params.voiceBias * voiceScore;
                }
                // VBIAS = 0 short-circuits to a hard zero offset — no smoothing
                // tail, no detector influence on the AGC target. Pull the knob
                // to 0 and the perceptual layer is fully out of the chain.
                if (params.voiceBias <= 0.0f) lastBiasDb = 0.0f;
                else
                {
                    const float biasC = (biasTargetDb > lastBiasDb) ? biasAttCoef : biasRelCoef;
                    lastBiasDb        = biasC * lastBiasDb + (1.0f - biasC) * biasTargetDb;
                }
                const float effTarget = params.targetLufs - lastBiasDb;

                // Depth scales how much of the loudness error we correct.
                // depth=1.0 → full leveling (output snaps to target).
                // depth=0.7 → 70% correction (preserves some original arc).
                // depth=0.0 → AGC does nothing.
                const float gainTarget  = (effTarget - lufs) * params.depth;
                const float gainClamped = std::clamp (gainTarget, -params.maxCutDb, params.maxBoostDb);
                const bool  reducing    = gainClamped < gainDb;
                const float c           = reducing ? attCoef : relCoef;
                gainDb = c * gainDb + (1.0f - c) * gainClamped;
            }

            const float gainLin = std::exp (ln10over20 * gainDb);
            for (int ch = 0; ch < nch; ++ch)
                io[ch][n] *= gainLin;

            lastGrDb = -gainDb;
        }
        return lastGrDb;
    }

private:
    void updateBallistics()
    {
        attCoef = (float) std::exp (-1.0 / (sr * params.attackMs  * 0.001));
        relCoef = (float) std::exp (-1.0 / (sr * params.releaseMs * 0.001));
    }

    void updateHold()
    {
        holdSamples = (int) std::max (0.0, sr * params.gateHoldMs * 0.001);
    }

    double sr {48000.0};
    int    nch {2};

    Params params;
    KWeighting kw;

    float msCoef     {0};
    float envMs      {1.0e-12f};
    float gateMsCoef {0};
    float gateEnvMs  {1.0e-12f};
    float peakRelCoef{0};
    float peakKLin   {1.0e-6f};
    float biasAttCoef{0};
    float biasRelCoef{0};

    // Voice detector: speech-band bandpass + modulation tracking.
    float hpCoef       {0};
    float lpCoef       {0};
    float hpY[2]       {0, 0};
    float hpX[2]       {0, 0};
    float lpY[2]       {0, 0};
    float bpMs         {1.0e-12f};
    float bpPeakLin    {1.0e-6f};
    float envFastCoef  {0};
    float envFast      {0};
    float modSlowCoef  {0};
    float modVarCoef   {0};
    float modAvgCoef   {0};
    float modSlowEnv   {0};
    float modVarAvg    {0};
    float modAvg       {0};

    float attCoef    {0};
    float relCoef    {0};
    float gainDb     {0};
    float lastBiasDb {0};

    bool gated        {false};
    int  holdSamples  {0};
    int  gatedSamples {0};
};
} // namespace mkc::dsp
