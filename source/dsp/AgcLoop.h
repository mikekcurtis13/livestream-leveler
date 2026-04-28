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
        // momentary crest swing. Slow on the way up so the perceptual
        // pull-down eases in over a phrase; quicker on the way down so the
        // pastor isn't held quiet when the band kicks back in.
        biasAttCoef = (float) std::exp (-1.0 / (sampleRate * 3.0));    // ~3 s rising
        biasRelCoef = (float) std::exp (-1.0 / (sampleRate * 1.5));    // ~1.5 s falling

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

    // Returns most recent gain reduction in dB (positive = attenuating).
    float process (float* const* io, int numSamples) noexcept
    {
        constexpr float ln10over20 = 0.11512925465f;
        constexpr float gateHystDb = 3.0f;
        float lastGrDb = 0.0f;

        for (int n = 0; n < numSamples; ++n)
        {
            float msInst   = 0.0f;
            float peakInst = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
            {
                const float k = kw.processSample (ch, io[ch][n]);
                msInst += k * k;
                const float kAbs = std::abs (k);
                if (kAbs > peakInst) peakInst = kAbs;
            }
            envMs     = msCoef     * envMs     + (1.0f - msCoef)     * msInst;
            gateEnvMs = gateMsCoef * gateEnvMs + (1.0f - gateMsCoef) * msInst;

            // K-weighted peak: instant attack, exponential release.
            if (peakInst > peakKLin) peakKLin = peakInst;
            else                     peakKLin = peakRelCoef * peakKLin;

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
                // high-crest (voice-dominant) so a soloed pastor doesn't punch
                // perceptually above the band at the same LUFS reading. Crest
                // factor (peak above RMS, both K-weighted) is ~8 dB on dense
                // music, ~16-18 dB on dialog. Map that span to up to 5 LU of
                // target offset, scaled by the voiceBias amount.
                constexpr float crestLowDb   = 11.0f;   // dense / compressed music sits at ~6–10 dB
                constexpr float crestHighDb  = 18.0f;   // sustained dialog
                constexpr float maxOffsetDb  = 5.0f;
                const float peakDb     = 20.0f * std::log10 (std::max (peakKLin, 1.0e-6f));
                const float rmsDb      = 10.0f * std::log10 (std::max (envMs,    1.0e-12f));
                const float crestDb    = peakDb - rmsDb;
                const float crestNorm  = std::clamp ((crestDb - crestLowDb)
                                                       / (crestHighDb - crestLowDb), 0.0f, 1.0f);
                const float biasTargetDb = maxOffsetDb * params.voiceBias * crestNorm;
                const float biasC        = (biasTargetDb > lastBiasDb) ? biasAttCoef : biasRelCoef;
                lastBiasDb               = biasC * lastBiasDb + (1.0f - biasC) * biasTargetDb;
                const float effTarget    = params.targetLufs - lastBiasDb;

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

    float attCoef    {0};
    float relCoef    {0};
    float gainDb     {0};
    float lastBiasDb {0};

    bool gated        {false};
    int  holdSamples  {0};
    int  gatedSamples {0};
};
} // namespace mkc::dsp
