// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Michael Curtis (Produced by mkc)
// Portions adapted from Airwindows (Copyright (c) Chris Johnson, MIT License)
#pragma once

#include "DspSafety.h"

#include <algorithm>
#include <cmath>

namespace mkc::dsp
{
// One-knob broadcast compressor — v0.7 architecture, renamed Vari Comp
// at v0.7.2. Double-meaning name: vari-mu-style release modulation in the
// RMS detector, AND parameter set varies with content (DBIAS-modulated HPF
// corner / peak attack / peak release / RMS release / blend curve).
//
//   HPF on detector  →  parallel peak + RMS detectors  →  crest-blended
//   envelope  →  soft-knee gain computer  →  attack/release ballistics
//   with A/B flip smoothing  →  GR-tracking auto-makeup
//
// Single audio path. Single voicing. DBIAS modulates a set of detector
// parameters between a "music" endpoint (transparent, peak-led on
// transient material, RMS-led on density) and a "dialog" endpoint
// (active syllabic leveling, peak detector aggressive, faster RMS
// release). The two-instance crossfade architecture from v0.6 is gone.
//
// Reference: TDR Kotelnikov GE "Mastering – Smooth" (music endpoint)
// and "Vocal Bus – Tight" (dialog endpoint), validated by ear against
// real program. Borrowed concepts: dual-detector sidechain (Kotelnikov),
// crest-adaptive blend (Kotelnikov), A/B flip envelope smoothing
// (Airwindows ButterComp2), vari-mu RMS-release coefficient evolution
// (Airwindows Pressure6 / PurestSquish — see process() loop).
//
// **Threshold is target-relative.** thrDb = targetLufs + thrOffsetDb.
// v0.6's absolute thresholds were tuned at the default −14 LUFS target;
// running a different target shifted post-AGC program but not the
// threshold, breaking comp engagement character. v0.7 fixes this.
//
// Sits between the AGC and the True-Peak limiter. The 60 Hz HPF
// (modulated up to 250 Hz on dialog) keeps the detector from chasing
// kick/bass — without it the comp pumps on every hit. Audio path stays
// full-band; only the sidechain is filtered.
//
// The "amount" knob (0..1) drives threshold downward (heavier amounts
// engage compression deeper into the program). Makeup is GR-tracking —
// a slow EMA of the actual GR — so net output loudness stays
// approximately constant across the knob's range regardless of program
// density.
//   0.00 : threshold above program, GR ≈ 0 — bypass-equivalent
//   0.30 : Vari Comp=3 default — ~2.5 dB GR on dense program
//   0.50 : Vari Comp=5 — ~4 dB GR on dense program
//   1.00 : aggressive broadcast squish, ~7+ dB GR on dense program
class VariComp
{
public:
    struct Params
    {
        float amount     = 0.0f;     // 0..1; 0 = effective bypass
        float dbiasNorm  = 0.0f;     // 0..1; 0 = music endpoint, 1 = dialog endpoint
        float targetLufs = -14.0f;   // post-AGC LUFS target — threshold scales with this
    };

    void prepare (double sampleRate, int numChannels)
    {
        sr  = sanitizeSampleRate (sampleRate);
        sampleRate = sr;
        nch = std::clamp (numChannels, 0, kMaxChannels);

        // RMS smoother attack — fast enough that transients still
        // contribute to the RMS reading, slow enough that it averages
        // syllabic energy rather than per-sample.
        rmsAttCoef = (float) std::exp (-1.0 / (sampleRate * 0.030));   // 30 ms

        // Crest smoothing — peak-vs-RMS difference is noisy at sample
        // rate; 50 ms EMA stabilises the blend curve.
        crestSmoothCoef = (float) std::exp (-1.0 / (sampleRate * 0.050));

        // Makeup tracker — slow EMA over the GR envelope (~2 s) so makeup
        // tracks the program's average density rather than fighting every
        // transient. Same as v0.6.
        makeupTrkCoef = (float) std::exp (-1.0 / (sampleRate * 2.0));

        // Fast tracking coefficient used briefly after a knob jump so the
        // makeup converges with the comp's own release rather than lagging
        // behind. ~200 ms — same as v0.6.
        makeupTrkCoefFast = (float) std::exp (-1.0 / (sampleRate * 0.2));

        // Fast-tracking window: 1 s after a knob jump.
        knobJumpDurationSamps = (int) (sampleRate * 1.0);

        // Initial setParams() call will recompute the modulated coefs
        // before the first process() runs.
        recomputeModulatedCoefs();

        reset();
    }

    void reset()
    {
        for (auto& v : hpY) v = 0.0f;
        for (auto& v : hpX) v = 0.0f;
        envPeakLin    = 1.0e-12f;
        envRmsMs      = 1.0e-12f;
        crestSmDb     = 0.0f;
        envDbA        = 0.0f;
        envDbB        = 0.0f;
        flipAB        = false;
        grAvgDb       = 0.0f;
        grDb          = 0.0f;
        knobJumpSamps = 0;

        // Vari-mu state starts at the fast end (matches fixed-coef release).
        // adjSpdBase is recomputed in recomputeModulatedCoefs() before the
        // first sample runs.
        muSpd = (adjSpdBase > 1.0f) ? adjSpdBase : 2.0f;
    }

    void setParams (const Params& p)
    {
        Params sanitized;
        sanitized.amount     = std::clamp (finiteOr (p.amount,     0.0f), 0.0f, 1.0f);
        sanitized.dbiasNorm  = std::clamp (finiteOr (p.dbiasNorm,  0.0f), 0.0f, 1.0f);
        sanitized.targetLufs = std::clamp (finiteOr (p.targetLufs, -14.0f), -60.0f, 0.0f);

        // Knob-jump detection — same threshold as v0.6 (0.002/call).
        if (std::abs (sanitized.amount - params.amount) > 0.002f)
            knobJumpSamps = knobJumpDurationSamps;

        params = sanitized;
        recomputeModulatedCoefs();
    }

    // Returns most recent gain reduction in dB (positive = attenuating).
    float process (float* const* io, int numSamples) noexcept
    {
        if (numSamples <= 0 || ! hasValidAudioPointers (io, nch)) return 0.0f;

        // Knob fully off: short-circuit. Saves the detector's per-sample cost
        // and prevents stale envelope state from nudging the next attack.
        if (params.amount <= 1.0e-4f)
        {
            reset();
            return 0.0f;
        }

        constexpr float ln10over20 = 0.11512925465f;

        // Fixed gain-computer params (target-relative threshold).
        constexpr float ratio      = 2.5f;
        constexpr float kneeDb     = 4.0f;
        constexpr float halfKnee   = 0.5f * kneeDb;
        constexpr float oneOverRat = 1.0f / ratio;
        constexpr float slope      = 1.0f - oneOverRat;

        // Threshold offset curve — same shape and slope as v0.6.2 (which
        // the user tuned to feel right by ear on real program), now
        // target-relative so the curve scales with LUFS target.
        //   amount 0/3/5/10  : offset +12 / +6.3 / +2.5 / -7  (dB from target)
        //   at target=-14    : thr   -2 / -7.7 / -11.5 / -21  dBFS  (= v0.6.2 music)
        // Tried -6 dB lower at default to match the user's Kotelnikov
        // "Mastering – Smooth" reference (−16 dBFS), but the dual-detector
        // blended envelope reads ~2 dB hotter than v0.6's pure-RMS
        // detector, so the same threshold-relative-to-envelope feel needs
        // a threshold near v0.6's, not Kotelnikov's. Kotelnikov's threshold
        // numbers aren't directly transferable because its sidechain
        // architecture is different.
        const float thrOffsetDb = 12.0f - 19.0f * params.amount;
        const float thrDb       = params.targetLufs + thrOffsetDb;

        // Snapshot modulated coefs (recomputed in setParams each block).
        const float hpCoefLocal       = hpCoef;
        const float peakAttCoefLocal  = peakAttCoef;
        const float peakRelSlowLocal  = peakRelCoefSlow;
        const float peakRelFastLocal  = peakRelCoefFast;
        const float rmsRelCoefLocal   = rmsRelCoef;
        const float peakBiasModLocal  = peakBiasMod;
        const float attCoefLocal      = grAttCoef;

        // Vari-mu RMS release evolution. adjSpdBase = 1/(1-rmsRelCoef) is
        // the muSpd state floor where the effective release coef matches
        // a fixed-coef release at the DBIAS-modulated time constant.
        // Cap at 2*adjSpdBase: muSpd at the cap → coef ≈ 1 - 1/(2*adjSpd) →
        // ~2x slower release ("hold through density"). Drive sensitivity is
        // 1.0 of muSpd growth per sample per 6 dB above threshold.
        const float adjSpdLocal = adjSpdBase;
        const float adjSpdUpper = 2.0f * adjSpdBase;
        constexpr float drivePerDbScale = 1.0f / 6.0f;

        float lastGrDb = 0.0f;

        // The RMS detector's "previous-sample dB" reading is just the
        // dB value computed at the end of the prior iteration — envRmsMs
        // is untouched between. Carry it instead of recomputing log10
        // every sample. Seed from the current state for the first sample.
        float envRmsDbCarry = 10.0f * std::log10 (std::max (envRmsMs, 1.0e-12f));

        for (int n = 0; n < numSamples; ++n)
        {
            // Sidechain: HPF each channel. Audio path untouched until gain step.
            float scInstSq  = 0.0f;
            float scInstAbs = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
            {
                const float x  = sanitizeAudioSample (io[ch][n]);
                const float hp = hpCoefLocal * (hpY[ch] + x - hpX[ch]);
                hpY[ch] = hp;
                hpX[ch] = x;
                const float a = std::abs (hp);
                scInstSq  += hp * hp;
                if (a > scInstAbs) scInstAbs = a;
            }

            // --- Peak detector (envelope follower with att/rel) ---
            // Peak rises fast on attack; release is crest-adaptive (lerped
            // between slow and fast endpoints based on the blend weight,
            // computed below — but the previous sample's blend is good
            // enough for the release decision).
            const float curW = lastWPeak;
            const float peakRelCoefEff = peakRelSlowLocal
                + curW * (peakRelFastLocal - peakRelSlowLocal);

            float peakC;
            if (scInstAbs > envPeakLin) peakC = peakAttCoefLocal;
            else                         peakC = peakRelCoefEff;
            envPeakLin = peakC * envPeakLin + (1.0f - peakC) * scInstAbs;
            const float envPeakDb = 20.0f * std::log10 (std::max (envPeakLin, 1.0e-12f));

            // --- RMS detector (energy averager with attack + vari-mu release) ---
            // Release coefficient evolves with how far the previous-sample
            // RMS reading sits above threshold. Above-threshold drives muSpd
            // upward (slower release; holds GR through density); at-or-below
            // -threshold drains it back to the floor (fast recovery matching
            // the DBIAS-modulated fixed-coef time constant). Pressure6/
            // PurestSquish single-stage form, no parallel µ-averaging.
            const float envRmsDbPrev   = envRmsDbCarry;
            const float rmsOverThrDb   = envRmsDbPrev - thrDb;
            const float drive          = rmsOverThrDb > 0.0f ? rmsOverThrDb * drivePerDbScale : 0.0f;

            // muSpd_new = muSpd - 1 + drive*adjSpd/muSpd  (from Pressure6:
            //   ((muSpd*(muSpd-1)) + drive*adjSpd) / muSpd). Clamped to
            //   [adjSpdLocal, adjSpdUpper].
            float newMuSpd = muSpd - 1.0f + (drive * adjSpdLocal) / muSpd;
            if (newMuSpd < adjSpdLocal)      newMuSpd = adjSpdLocal;
            else if (newMuSpd > adjSpdUpper) newMuSpd = adjSpdUpper;
            muSpd = newMuSpd;

            const float rmsRelCoefEff = (muSpd - 1.0f) / muSpd;

            float rmsC;
            if (scInstSq > envRmsMs) rmsC = rmsAttCoef;
            else                      rmsC = rmsRelCoefEff;
            envRmsMs = rmsC * envRmsMs + (1.0f - rmsC) * scInstSq;
            const float envRmsDb = 10.0f * std::log10 (std::max (envRmsMs, 1.0e-12f));
            envRmsDbCarry = envRmsDb;   // feeds next sample's rmsOverThrDb

            // --- Crest factor (smoothed) ---
            const float crestInst = envPeakDb - envRmsDb;
            crestSmDb = crestSmoothCoef * crestSmDb + (1.0f - crestSmoothCoef) * crestInst;

            // --- Crest-to-blend mapping with DBIAS modulation ---
            // Base curve: crestLow=3 dB → fully RMS, crestHigh=14 dB → fully peak.
            // DBIAS pulls the blend RMS-ward by up to 0.35 at full dialog.
            constexpr float crestLow  = 3.0f;
            constexpr float crestHigh = 14.0f;
            float wPeakBase = (crestSmDb - crestLow) / (crestHigh - crestLow);
            if (wPeakBase < 0.0f) wPeakBase = 0.0f;
            else if (wPeakBase > 1.0f) wPeakBase = 1.0f;
            float wPeak = wPeakBase + peakBiasModLocal;
            if (wPeak < 0.0f) wPeak = 0.0f;
            else if (wPeak > 1.0f) wPeak = 1.0f;
            lastWPeak = wPeak;

            // --- Blended envelope drives the gain computer ---
            const float envBlendedDb = (1.0f - wPeak) * envRmsDb + wPeak * envPeakDb;

            // --- Soft-knee gain computer (target-relative threshold) ---
            const float overDb = envBlendedDb - thrDb;
            float reductionDb;
            if (overDb <= -halfKnee)        reductionDb = 0.0f;
            else if (overDb >= halfKnee)    reductionDb = slope * overDb;
            else
            {
                const float k = overDb + halfKnee;
                reductionDb = slope * (k * k) / (2.0f * kneeDb);
            }

            // --- GR envelope ballistics with A/B flip smoothing ---
            // Attack from DBIAS-modulated coef. Release is crest-adaptive,
            // lerped between RMS-release (dense) and peak-release-fast
            // (sparse) based on blend weight.
            const float relCoefEff = rmsRelCoefLocal
                + wPeak * (peakRelFastLocal - rmsRelCoefLocal);

            // A/B flip: each sample only one of the two envelopes updates.
            // The applied GR is the average. Sub-sample smoothing at zero
            // structural cost.
            float c;
            if (flipAB)
            {
                c = (reductionDb > envDbA) ? attCoefLocal : relCoefEff;
                envDbA = c * envDbA + (1.0f - c) * reductionDb;
                if (envDbA < 0.0f) envDbA = 0.0f;
            }
            else
            {
                c = (reductionDb > envDbB) ? attCoefLocal : relCoefEff;
                envDbB = c * envDbB + (1.0f - c) * reductionDb;
                if (envDbB < 0.0f) envDbB = 0.0f;
            }
            flipAB = !flipAB;
            const float finalGrDb = 0.5f * (envDbA + envDbB);

            // --- GR-tracking makeup (same as v0.6) ---
            const float trkCoef = (knobJumpSamps > 0) ? makeupTrkCoefFast
                                                       : makeupTrkCoef;
            if (knobJumpSamps > 0) --knobJumpSamps;
            grAvgDb = trkCoef * grAvgDb + (1.0f - trkCoef) * finalGrDb;

            // gainLin = exp(-k·GR) · exp(k·makeup) = exp(k·(makeup − GR)):
            // one exp instead of two, exact same result.
            const float makeupDb  = grAvgDb;
            const float gainLin   = std::exp (ln10over20 * (makeupDb - finalGrDb));
            for (int ch = 0; ch < nch; ++ch)
            {
                const float x = sanitizeAudioSample (io[ch][n]);
                io[ch][n] = sanitizeAudioSample (x * gainLin);
            }

            lastGrDb = finalGrDb;
        }

        grDb = lastGrDb;
        return lastGrDb;
    }

    float getLastGrDb() const noexcept { return grDb; }

private:
    static float finiteOr (float value, float fallback) noexcept
    {
        return std::isfinite (value) ? value : fallback;
    }

    void recomputeModulatedCoefs() noexcept
    {
        // Lerp detector parameters between music (DBIAS=0) and dialog
        // (DBIAS=1) endpoints, then convert each to its EMA coefficient.
        const float t = params.dbiasNorm;
        auto lerp = [] (float a, float b, float x) { return a + (b - a) * x; };

        // HPF corner: 60 Hz music → 250 Hz dialog. 1-pole, 6 dB/oct fixed.
        const float hpfHz = lerp (60.0f, 250.0f, t);
        hpCoef = (float) std::exp (-2.0 * M_PI * hpfHz / sr);

        // Peak attack: 6 ms music → 1 ms dialog.
        const float peakAttMs = lerp (6.0f, 1.0f, t);
        peakAttCoef = (float) std::exp (-1.0 / (sr * peakAttMs * 0.001));

        // Peak release endpoints: slow 150→60 ms, fast 60→20 ms.
        // (Effective release is crest-blended between these two endpoints.)
        const float peakRelSlowMs = lerp (150.0f, 60.0f, t);
        const float peakRelFastMs = lerp ( 60.0f, 20.0f, t);
        peakRelCoefSlow = (float) std::exp (-1.0 / (sr * peakRelSlowMs * 0.001));
        peakRelCoefFast = (float) std::exp (-1.0 / (sr * peakRelFastMs * 0.001));

        // RMS effective release: 400 ms music → 180 ms dialog.
        const float rmsRelMs = lerp (400.0f, 180.0f, t);
        rmsRelCoef = (float) std::exp (-1.0 / (sr * rmsRelMs * 0.001));

        // Vari-mu adjSpd floor — chosen so muSpd at the floor reproduces the
        // fixed-coef rmsRelCoef exactly. Coef in the vari-mu form is
        // (muSpd-1)/muSpd, so muSpd = 1/(1-coef). At the cap (2*adjSpd) the
        // effective coef approaches 1-1/(2*adjSpd), which is roughly twice as
        // slow as rmsRelCoef (i.e., ~800 ms music / ~360 ms dialog).
        const float oneMinusCoef = std::max (1.0e-6f, 1.0f - rmsRelCoef);
        adjSpdBase = 1.0f / oneMinusCoef;

        // GR envelope attack — tracks peak attack so the comp's perceived
        // attack matches the detector's. Same lerp range.
        grAttCoef = peakAttCoef;

        // Blend curve peakBias modulation: -0.35 at full dialog, 0 at music.
        peakBiasMod = -0.35f * t;
    }

    Params params;

    double sr  {48000.0};
    static constexpr int kMaxChannels = 2;
    int    nch {2};

    // Modulated coefs — recomputed in setParams() each call.
    float hpCoef           {0};
    float peakAttCoef      {0};
    float peakRelCoefSlow  {0};
    float peakRelCoefFast  {0};
    float rmsRelCoef       {0};
    float grAttCoef        {0};
    float peakBiasMod      {0};

    // Vari-mu RMS release state. adjSpdBase is the muSpd floor (= the
    // fixed-coef release the DBIAS lerp would have produced); muSpd is
    // bounded between adjSpdBase and 2*adjSpdBase, evolving with input
    // overshoot above threshold.
    float adjSpdBase {2.0f};
    float muSpd      {2.0f};

    // Fixed coefs.
    float rmsAttCoef       {0};
    float crestSmoothCoef  {0};
    float makeupTrkCoef    {0};
    float makeupTrkCoefFast {0};

    // Sidechain HPF state per channel.
    float hpY[2]  {0, 0};
    float hpX[2]  {0, 0};

    // Detector state.
    float envPeakLin {1.0e-12f};
    float envRmsMs   {1.0e-12f};
    float crestSmDb  {0};
    float lastWPeak  {0};

    // GR envelope — A/B flip pair, average is the applied GR.
    float envDbA     {0};
    float envDbB     {0};
    bool  flipAB     {false};

    // Output state.
    float grDb       {0};

    // Makeup tracking.
    float grAvgDb    {0};
    int   knobJumpDurationSamps {0};
    int   knobJumpSamps         {0};
};
} // namespace mkc::dsp
