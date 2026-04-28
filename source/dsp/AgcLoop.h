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
        float gateLufs   = -55.0f;   // freeze below this loudness
        float depth      = 1.0f;     // 0..1: how much of the loudness error to correct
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

        reset();
        updateBallistics();
    }

    void reset()
    {
        kw.reset();
        envMs     = 1.0e-12f;
        gateEnvMs = 1.0e-12f;
        gainDb    = 0.0f;
        gated     = false;
    }

    void setParams (const Params& p)
    {
        params = p;
        updateBallistics();
    }

    const Params& getParams() const noexcept { return params; }

    // Returns most recent gain reduction in dB (positive = attenuating).
    float process (float* const* io, int numSamples) noexcept
    {
        constexpr float ln10over20 = 0.11512925465f;
        constexpr float gateHystDb = 3.0f;
        float lastGrDb = 0.0f;

        for (int n = 0; n < numSamples; ++n)
        {
            float msInst = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
            {
                const float k = kw.processSample (ch, io[ch][n]);
                msInst += k * k;
            }
            envMs     = msCoef     * envMs     + (1.0f - msCoef)     * msInst;
            gateEnvMs = gateMsCoef * gateEnvMs + (1.0f - gateMsCoef) * msInst;

            const float lufs     = -0.691f + 10.0f * std::log10 (std::max (envMs,     1.0e-12f));
            const float gateLufs = -0.691f + 10.0f * std::log10 (std::max (gateEnvMs, 1.0e-12f));

            // Gate decision uses the FAST detector so we freeze within a few ms
            // of a phrase ending — before the slow AGC ballistics pull gain up.
            if (gated)
            {
                if (gateLufs > params.gateLufs + gateHystDb) gated = false;
            }
            else
            {
                if (gateLufs < params.gateLufs) gated = true;
            }

            if (! gated)
            {
                // Depth scales how much of the loudness error we correct.
                // depth=1.0 → full leveling (output snaps to target).
                // depth=0.7 → 70% correction (preserves some original arc).
                // depth=0.0 → AGC does nothing.
                const float gainTarget  = (params.targetLufs - lufs) * params.depth;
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

    double sr {48000.0};
    int    nch {2};

    Params params;
    KWeighting kw;

    float msCoef     {0};
    float envMs      {1.0e-12f};
    float gateMsCoef {0};
    float gateEnvMs  {1.0e-12f};

    float attCoef {0};
    float relCoef {0};
    float gainDb  {0};

    bool gated {false};
};
} // namespace mkc::dsp
