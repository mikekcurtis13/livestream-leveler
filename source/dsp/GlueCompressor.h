#pragma once

#include <algorithm>
#include <cmath>

namespace mkc::dsp
{
// One-knob broadcast-glue compressor.
//
//   90 Hz HPF on detector  →  RMS envelope  →  fixed-ratio soft-knee comp
//                          →  GR-tracking auto-makeup.
//
// Sits between the AGC and the True-Peak limiter. The 90 Hz HPF keeps the
// detector from chasing kick/bass — without it the comp pumps on every hit.
// Audio path stays full-band; only the sidechain is filtered.
//
// The "amount" knob (0..1) drives threshold downward (so heavier amounts
// engage compression deeper into the program). Makeup is GR-tracking —
// a slow EMA of the actual gain reduction (envDb) plus a small fixed
// +1.5 dB "Glue character" lift — so net output loudness stays
// approximately constant across the knob's range regardless of program
// density. Empirical: a static linear makeup undershoots heavy settings
// by 2–4 LU on dense program, because auto-release dynamics push average
// GR higher than the static threshold/ratio math predicts. Tracking the
// actual envelope fixes this without fighting the comp's character.
//   0.00 : threshold above program, GR ≈ 0 — bypass-equivalent
//   0.25 : conservative default — comp begins to engage on dense peaks
//   0.50 : noticeable glue, ~2 dB avg GR on dense program
//   1.00 : aggressive broadcast squish, ~7 dB avg GR on dense program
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

        // Makeup tracker — slow EMA over the GR envelope (~2 s) so makeup
        // tracks the program's average density rather than fighting every
        // transient. Fast enough to follow chorus→verse changes; slow
        // enough to stay smooth across syllabic dynamics.
        makeupTrkCoef = (float) std::exp (-1.0 / (sampleRate * 2.0));   // 2 s

        // Fast tracking coefficient used briefly after a knob jump so the
        // makeup converges with the comp's own release rather than lagging
        // behind. ~200 ms — faster than the comp's slow release (600 ms)
        // so makeup catches up well within the release tail.
        makeupTrkCoefFast = (float) std::exp (-1.0 / (sampleRate * 0.2));   // 200 ms

        // Fast-tracking window: 1 s after a knob jump covers the comp's
        // worst-case release tail with margin.
        knobJumpDurationSamps = (int) (sampleRate * 1.0);

        reset();
    }

    void reset()
    {
        for (auto& v : hpY) v = 0.0f;
        for (auto& v : hpX) v = 0.0f;
        rmsMs         = 1.0e-12f;
        envDb         = 0.0f;
        grAvgDb       = 0.0f;
        grDb          = 0.0f;
        knobJumpSamps = 0;
    }

    void setParams (const Params& p)
    {
        // Any active change to the amount knob — discrete jumps (double-
        // click, click-to-position) AND continuous drags — triggers a
        // brief fast-tracking window on the makeup EMA so it follows the
        // comp's gain-reduction changes smoothly across the transition.
        // Each new change while moving refreshes the window, so fast
        // tracking persists for the full duration of a drag and ~1 s
        // beyond. Steady state (no movement) drops back to slow tracking
        // once the window expires. Threshold of 0.002/call is below the
        // per-block delta of any noticeable user drag (~0.005-0.05/block
        // depending on drag speed and block size) but above float-noise
        // and the slowest reasonable DAW automation.
        if (std::abs (p.amount - params.amount) > 0.002f)
            knobJumpSamps = knobJumpDurationSamps;
        params = p;
    }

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

        // amount → threshold (downward as knob rises). Makeup is GR-tracking
        // and computed per-sample below, not a static function of amount.
        //   0.00 : thr +6 dBFS (above program), no comp
        //   1.00 : thr -22 dBFS (deep into program), heavy comp
        const float thrDb = 6.0f - 28.0f * params.amount;

        // Baseline lift: the "Glue character" — a small +1.5 dB persistent
        // lift once any meaningful amount is dialed in. Soft-ramps 0 → 1.5
        // across amount 0 → 0.25 so coming off bypass is smooth, not stepped.
        // Beyond amount=0.25 the baseline plateaus and GR tracking takes
        // over as the variable component of makeup. The user has tuned
        // around the +1.5 dB feel at default Glue=3 (amount=0.3).
        const float baselineLiftDb = 1.5f * std::min (1.0f, params.amount * 4.0f);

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

            // EMA of the GR envelope. Drives the variable component of
            // makeup so the program stays at (bypass + baseline lift)
            // regardless of how hard the comp is currently working.
            // Adaptive time constant: 200 ms briefly after a knob jump
            // (so makeup tracks the comp's own release smoothly through
            // the transition) and 2 s otherwise (steady-state smoothing).
            const float trkCoef = (knobJumpSamps > 0) ? makeupTrkCoefFast
                                                       : makeupTrkCoef;
            if (knobJumpSamps > 0) --knobJumpSamps;
            grAvgDb = trkCoef * grAvgDb + (1.0f - trkCoef) * envDb;

            const float makeupDb  = baselineLiftDb + grAvgDb;
            const float makeupLin = std::exp (ln10over20 * makeupDb);
            const float gainLin   = std::exp (-ln10over20 * envDb) * makeupLin;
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

    // GR tracker — slow EMA of envDb that drives the variable component
    // of makeup. ~2 s steady-state, briefly fast (~200 ms) after a knob
    // jump so makeup follows the comp's release smoothly through the
    // transition. See prepare() and setParams().
    float makeupTrkCoef     {0};
    float makeupTrkCoefFast {0};
    float grAvgDb           {0};
    int   knobJumpDurationSamps {0};
    int   knobJumpSamps         {0};
};
} // namespace mkc::dsp
