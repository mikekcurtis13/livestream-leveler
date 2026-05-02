#pragma once

#include <algorithm>
#include <cmath>

namespace mkc::dsp
{
// One-knob broadcast-glue compressor.
//
//   90 Hz HPF on detector  →  RMS envelope  →  fixed-ratio soft-knee comp
//                          →  auto-makeup proportional to amount.
//
// Sits between the AGC and the True-Peak limiter. The 90 Hz HPF keeps the
// detector from chasing kick/bass — without it the comp pumps on every hit.
// Audio path stays full-band; only the sidechain is filtered.
//
// The "amount" knob (0..1) drives threshold downward and auto-makeup upward
// in lockstep so output loudness stays roughly constant across the range and
// the AGC's measurement-of-record continues to mean what it means.
//   0.00 : threshold above program, GR ≈ 0 — bypass-equivalent
//   0.25 : conservative default — ~0.5–1 dB avg GR on dense program
//   0.50 : noticeable glue, ~2 dB avg GR
//   1.00 : aggressive broadcast squish, ~5 dB avg GR
class GlueCompressor
{
public:
    struct Params
    {
        float amount = 0.0f;   // 0..1; 0 = effective bypass
    };

    void prepare (double sampleRate, int numChannels)
    {
        sr  = sampleRate;
        nch = numChannels;

        // 1-pole 90 Hz high-pass on the detector. Coefficient form matches
        // the project's existing convention (see AgcLoop):
        //   y[n] = a * (y[n-1] + x[n] - x[n-1]),  a = exp(-2π fc / fs)
        constexpr float fcHp = 90.0f;
        hpCoef = (float) std::exp (-2.0 * M_PI * fcHp / sampleRate);

        // RMS smoother — short window so transients still contribute, but
        // long enough to ride syllable-scale energy rather than per-sample.
        rmsCoef = (float) std::exp (-1.0 / (sampleRate * 0.010));   // ~10 ms

        // Single attack, dual release. Auto-release blends between fast and
        // slow based on how much GR is currently engaged: light GR releases
        // fast (punchy on transients), heavy GR releases slow (smooth on
        // sustained density). Optimod / classic broadcast-processor behavior.
        attCoef     = (float) std::exp (-1.0 / (sampleRate * 0.010));   // 10 ms
        relCoefFast = (float) std::exp (-1.0 / (sampleRate * 0.080));   // 80 ms
        relCoefSlow = (float) std::exp (-1.0 / (sampleRate * 0.600));   // 600 ms

        reset();
    }

    void reset()
    {
        for (auto& v : hpY) v = 0.0f;
        for (auto& v : hpX) v = 0.0f;
        rmsMs = 1.0e-12f;
        envDb = 0.0f;
        grDb  = 0.0f;
    }

    void setParams (const Params& p) { params = p; }

    // Returns most recent gain reduction in dB (positive = attenuating).
    float process (float* const* io, int numSamples) noexcept
    {
        if (numSamples == 0 || nch < 1) return 0.0f;

        // Knob fully off: short-circuit. Saves the detector's per-sample cost
        // and prevents stale envelope state from nudging the next attack.
        if (params.amount <= 1.0e-4f)
        {
            grDb = 0.0f;
            return 0.0f;
        }

        constexpr float ln10over20 = 0.11512925465f;
        constexpr float ratio      = 3.0f;
        constexpr float kneeDb     = 6.0f;
        constexpr float halfKnee   = 0.5f * kneeDb;
        constexpr float oneOverRat = 1.0f / ratio;
        constexpr float slope      = 1.0f - oneOverRat;

        // amount → threshold and auto-makeup.
        //   0.00 : thr +6 dBFS (above program), makeup 0 dB
        //   1.00 : thr -22 dBFS (deep into program), makeup +5 dB
        const float thrDb     = 6.0f - 28.0f * params.amount;
        const float makeupLin = std::exp (ln10over20 * (5.0f * params.amount));

        float lastGrDb = 0.0f;

        for (int n = 0; n < numSamples; ++n)
        {
            // Sidechain: HPF each channel, sum-of-squares for stereo-linked
            // detection. Audio path stays untouched until the gain step.
            float scInst = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
            {
                const float x = io[ch][n];
                const float hp = hpCoef * (hpY[ch] + x - hpX[ch]);
                hpY[ch] = hp;
                hpX[ch] = x;
                scInst += hp * hp;
            }

            rmsMs = rmsCoef * rmsMs + (1.0f - rmsCoef) * scInst;
            const float scDb = 10.0f * std::log10 (std::max (rmsMs, 1.0e-12f));

            // Soft-knee gain computer. Below thr - kneeW/2: 0 GR. Above
            // thr + kneeW/2: linear (1 - 1/ratio) reduction. In between: a
            // smooth quadratic that matches slope at the upper boundary.
            const float overDb = scDb - thrDb;
            float reductionDb;
            if (overDb <= -halfKnee)        reductionDb = 0.0f;
            else if (overDb >= halfKnee)    reductionDb = slope * overDb;
            else
            {
                const float k = overDb + halfKnee;        // 0..kneeDb
                reductionDb = slope * (k * k) / (2.0f * kneeDb);
            }

            // Ballistics on the GR envelope (positive number, dB of attenuation).
            // Auto-release: blend fast→slow as GR climbs. Below 1 dB GR we use
            // the fast coefficient; above 6 dB GR we sit on the slow one.
            // Attack stays fixed.
            float c;
            if (reductionDb > envDb)
            {
                c = attCoef;
            }
            else
            {
                constexpr float relBlendLo = 1.0f;
                constexpr float relBlendHi = 6.0f;
                const float t = (envDb - relBlendLo) / (relBlendHi - relBlendLo);
                const float tc = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
                c = relCoefFast + tc * (relCoefSlow - relCoefFast);
            }
            envDb = c * envDb + (1.0f - c) * reductionDb;
            if (envDb < 0.0f) envDb = 0.0f;

            const float gainLin = std::exp (-ln10over20 * envDb) * makeupLin;
            for (int ch = 0; ch < nch; ++ch)
                io[ch][n] *= gainLin;

            lastGrDb = envDb;
        }

        grDb = lastGrDb;
        return lastGrDb;
    }

    float getLastGrDb() const noexcept { return grDb; }

private:
    Params params;

    double sr  {48000.0};
    int    nch {2};

    float hpCoef  {0};
    float hpY[2]  {0, 0};
    float hpX[2]  {0, 0};

    float rmsCoef {0};
    float rmsMs   {1.0e-12f};

    float attCoef     {0};
    float relCoefFast {0};
    float relCoefSlow {0};
    float envDb       {0};
    float grDb        {0};
};
} // namespace mkc::dsp
