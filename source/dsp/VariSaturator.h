// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Michael Curtis (Produced by mkc)
// Portions adapted from Airwindows (Copyright (c) Chris Johnson, MIT License)
#pragma once

#include "DspSafety.h"

#include <algorithm>
#include <cmath>

namespace mkc::dsp
{
// Vari Sat is intentionally subtle: a low-end translation helper after
// Vari Comp, before the True-Peak limiter. It adds controlled 2nd-harmonic
// residue so bass fundamentals remain perceptible on small speakers without
// turning the processor into a broad color box.
//
// Vari Comp owns dynamics. Vari Sat supplies only the small harmonic assist
// that helps low end survive phones, laptops, and car dashboards.
//
// Hybrid of two Airwindows ideas:
//   - Density2's structural skeleton: half-sample interpolation, ATA
//     filtering, dry + filtered-residue reconstruction. Suppresses aliasing
//     and keeps the output bounded.
//   - Tube2's asymmetric sqrt shaper at the core. Asymmetric clipping
//     generates 2nd harmonic on bass, which is the perceived octave a phone
//     or laptop speaker can actually reproduce — the same psychoacoustic
//     mechanism behind RBass / Maxx Bass / Renaissance Bass.
//
// What was deliberately left out of Tube2: the polynomial tube stage and
// the spiky-fuzz stage, which are the parts that misbehave on hot
// post-Vari Comp transients. Density2's symmetric sin() bridge rectifier is
// also gone — that produces mostly odd harmonics, the wrong palette for
// the low-end-pop effect.
//
// A DC blocker on the residue path is mandatory: asymmetric shaping by
// construction produces a DC component, and the ATA filter actually
// amplifies DC by ~11x. Without the blocker the dry sum drifts.
//
// Knob is 0..1 internally (0..10 in the UI to match Vari Comp/Speed/etc).
//   0.00 : short-circuit bypass — DSP fully off
//   0.30 : default — gentle 2nd-harmonic add, transparent on voice
//   1.00 : maximum asymmetric shape, strongest low-end translation assist
class VariSaturator
{
public:
    struct Params
    {
        float amount     = 0.0f;     // 0..1; 0 = effective bypass
        float targetLufs = -14.0f;   // post-AGC LUFS target — saturation drive
                                     // scales inversely so the relative
                                     // shaping stays consistent across targets
        // Dialog-bias modulation, fed by the same variDialogMix the
        // Vari Comp uses. 0 = music endpoint (full low-end translation
        // assist); 1 = dialog endpoint (shaper input hard-capped well
        // below its pre-clamp so dialog gets a subtle harmonic assist with
        // no audible distortion, and the input spectrum tilts toward upper
        // mids so the harmonics that are generated land in the vocal-
        // presence band). Lerps continuously along that axis so the
        // saturator and comp shift together as program content moves
        // between music and dialog.
        float dbiasNorm  = 0.0f;     // 0..1
    };

    void prepare (double sampleRate, int numChannels)
    {
        sampleRate = sanitizeSampleRate (sampleRate);
        nch = std::clamp (numChannels, 0, kMaxChannels);

        // ~5 Hz DC blocker on the residue path. Subsonic — no audible
        // effect on program, but catches the DC offset the asymmetric
        // shaper produces by construction.
        constexpr float fcDc = 5.0f;
        dcCoef = 1.0f - (float) std::exp (-2.0 * M_PI * fcDc / sampleRate);

        // Pre-emphasis low-shelf cut (complementary one-pole): low-pass
        // at ~1.5 kHz feeds a band that we *subtract* from the shaper
        // input, scaled by dbiasNorm. At dbias=0 the shaper sees the
        // dry signal untouched; at dbias=1 it sees the signal with
        // half its sub-1.5 kHz content removed (≈ −6 dB low-shelf).
        // Same dialog-tilt outcome as a +HF boost — the shaper's
        // input spectrum is weighted toward upper mids, so the
        // generated harmonics fall in the vocal-presence band — but
        // implemented as an LF cut so the total level into the shaper
        // *drops* on dialog rather than rising. Less low-end harmonic
        // generation, less risk of pushing the shaper harder on
        // already-loud dialog material. Music endpoint leaves the
        // input untouched.
        constexpr float fcEmph = 1500.0f;
        emphLpCoef = 1.0f - (float) std::exp (-2.0 * M_PI * fcEmph / sampleRate);

        // Saturation-level envelope follower for the editor's Vari Sat
        // inner-disc glow. Tracks the magnitude of the harmonic residue
        // being added to the signal — fast enough to catch peaks (~20 ms
        // attack), slow enough to read smoothly (~200 ms release).
        satLevelAttCoef = (float) std::exp (-1.0 / (sampleRate * 0.020));
        satLevelRelCoef = (float) std::exp (-1.0 / (sampleRate * 0.200));

        reset();
    }

    void reset()
    {
        satLevelLin = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
        {
            last1[ch] = last2[ch] = last3[ch] = 0.0f;
            ataA[ch]  = ataB[ch]  = 0.0f;
            lastDiff[ch] = 0.0f;
            dcLp[ch] = 0.0f;
            emphLp[ch] = 0.0f;
        }
    }

    void setParams (const Params& p)
    {
        params.amount     = std::clamp (finiteOr (p.amount,     0.0f), 0.0f, 1.0f);
        params.targetLufs = std::clamp (finiteOr (p.targetLufs, -14.0f), -60.0f, 0.0f);
        params.dbiasNorm  = std::clamp (finiteOr (p.dbiasNorm,  0.0f), 0.0f, 1.0f);
    }

    void process (float* const* io, int numSamples) noexcept
    {
        if (numSamples <= 0 || ! hasValidAudioPointers (io, nch)) return;

        // Below the threshold: fully bypass. Same pattern as VariComp —
        // saves the per-sample cost and prevents stale state from leaking
        // into the next non-zero block.
        if (params.amount <= 1.0e-4f)
        {
            reset();   // wipe the ATA/history so we start clean next time
            return;
        }

        // dbias drives two things on dialog content: the pre-emphasis HF
        // shelf (below) that tilts the saturator's harmonic spectrum
        // toward upper mids, and the dialogDrive attenuation (below)
        // that backs the shaper input down so big dialog peaks don't
        // clip on shapeAsym's ±1 pre-clamp.
        const float dbias = std::clamp (params.dbiasNorm, 0.0f, 1.0f);

        // Global saturation trim: the asymmetric shaper runs at 80% of
        // the knob's nominal drive — knob at 10 lands at an effective
        // 0.8 amount. Pulls the whole Vari Sat range back without
        // changing the knob's feel or the 0 = bypass behaviour above.
        constexpr float kAmountTrim = 0.8f;
        const float effAmount = params.amount * kAmountTrim;

        // effAmount → asymPad. effAmount=0 → asymPad=10 (very mild
        // shaping), effAmount=1 → asymPad=1 (max shape). Same
        // parameterisation Tube2 uses for its asymmetric stage; gives a
        // natural taper because the sqrt nonlinearity doesn't kick in
        // hard until asymPad gets close to the input amplitude.
        const float asymPad    = 1.0f + 9.0f * (1.0f - effAmount);
        const float invAsymPad = 1.0f / asymPad;

        // Target-relative drive scaling. Reference is −14 LUFS — at that
        // target driveScale = 1.0 and the saturator behaves as before.
        // At hotter targets (−10, −8) the post-AGC program is louder, so
        // without this scaling the same "amount" knob hits the shaper's
        // nonlinear region harder and produces more distortion. driveScale
        // pre-attenuates the input into the shaper to match the −14 LUFS
        // operating point; invDriveScale post-amplifies the residue so
        // the final shaped contribution sits at the actual program level.
        // Net: the user feels the same relative saturation at any target.
        constexpr float kReferenceLufs = -14.0f;
        const float headroomFromRef    = kReferenceLufs - params.targetLufs;   // <0 hotter, >0 quieter
        const float driveScale    = std::exp (0.11512925465f * headroomFromRef);
        const float invDriveScale = 1.0f / driveScale;

        // Dialog drive ceiling. shapeAsym distorts when its input reaches
        // the ±1 pre-clamp — an acceptable safety net on music transients,
        // but on dialog we want subtle warming and zero audible
        // distortion. At quieter-than-reference targets driveScale
        // pre-amplifies the input (×1.26 at −16, ×2 at −20), so big dialog
        // peaks were landing on the clamp (beta report: −16 LUFS target
        // on a podcast dialog bus).
        //
        // A fixed percentage reduction can't guarantee this — the needed
        // amount depends on the target. Instead, hard-cap the shaper input
        // on dialog to kDialogShaperCeil of full scale, regardless of
        // target: dialogDriveFull cancels driveScale's amplification and
        // never boosts (min with 1.0), so a full-scale peak lands at
        // ~0.7 into the shaper — deep in the smooth region, no clamp
        // interaction, peaks up to ≈1.4× full scale still stay clean.
        // Lerp in with dbias so the music endpoint (dbias=0) keeps full
        // drive for the bass-pop voicing. The dry path is untouched —
        // only the harmonic residue shrinks.
        constexpr float kDialogShaperCeil = 0.7f;
        const float dialogDriveFull = std::min (1.0f, kDialogShaperCeil / driveScale);
        const float dialogDrive     = 1.0f + dbias * (dialogDriveFull - 1.0f);

        for (int n = 0; n < numSamples; ++n)
        {
            float frameMaxRes = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
            {
                // Pre-scale into the saturator's −14 LUFS-equivalent
                // operating point. The dry path still sees the original
                // input level via the post-scale below.
                const float inputSample = sanitizeAudioSample (io[ch][n]);
                const float drySample = sanitizeAudioSample (inputSample * driveScale);

                // Pre-emphasis low-shelf cut: subtract the LP'd signal,
                // scaled by dbias. At dbias=0 the shaper sees drySample
                // untouched; at dbias=1, half the sub-1.5 kHz content is
                // removed (≈ −6 dB low-shelf into the shaper) and the
                // whole input is scaled by dialogDrive so the shaper
                // isn't driven into its pre-clamp on dialog peaks. Tilts
                // the spectrum toward upper mids and lowers drive without
                // touching the dry path used in the output sum.
                emphLp[ch] += emphLpCoef * (drySample - emphLp[ch]);
                const float emphSample =
                    (drySample - 0.5f * dbias * emphLp[ch]) * dialogDrive;

                // 2x oversampling: synthesise a half-step sample via the
                // same 4-tap interpolator Density2 uses. Coefficient
                // 0.04142... = √2 - 1, gives a smooth half-band response.
                // History stores the *emphasised* signal so the half-
                // step matches the spectrum the shaper sees.
                const float halfwaySample =
                    (emphSample + last1[ch]
                     + (-last2[ch] + last3[ch]) * 0.04142135623730951f)
                    * 0.5f;

                last3[ch] = last2[ch];
                last2[ch] = last1[ch];
                last1[ch] = emphSample;

                // Asymmetric shaper on the half-step sample.
                const float halfShaped = shapeAsym (halfwaySample, asymPad, invAsymPad);

                // ATA filter on the half-path residue. ataA / ataB are
                // shared with the full path below; the cross-coupling is
                // what creates the interleaved anti-aliasing effect.
                float halfAtaC = halfShaped - halfwaySample;
                ataA[ch] *= 0.915965594177219f;
                ataB[ch] *= 0.915965594177219f;
                ataB[ch] += halfAtaC;
                ataA[ch] -= halfAtaC;
                halfAtaC = ataB[ch];
                const float halfDiffSample = halfAtaC * 0.915965594177219f;

                // Asymmetric shaper on the full-step sample (emphasised).
                const float fullShaped = shapeAsym (emphSample, asymPad, invAsymPad);

                // ATA filter on the full-path residue — opposite cross-
                // coupling from the half path (A and B swap roles).
                float ataC = fullShaped - emphSample;
                ataA[ch] *= 0.915965594177219f;
                ataB[ch] *= 0.915965594177219f;
                ataA[ch] += ataC;
                ataB[ch] -= ataC;
                ataC = ataA[ch];
                const float diffSample = ataC * 0.915965594177219f;

                // Combine residues. The (diff + halfDiff + lastDiff) / 1.187
                // average is Density2's reconstruction — sums the current
                // full-step, the half-step, and a smoothed previous full-step
                // for a quasi-continuous saturation envelope.
                float diffSum = (diffSample + halfDiffSample + lastDiff[ch])
                              * (1.0f / 1.187f);
                lastDiff[ch] = diffSample * 0.5f;

                // 1-pole DC blocker on the residue, in LP-then-subtract form
                // (mirrors AgcLoop / VariComp convention). Without
                // this, asymmetric shape DC + ATA gain piles up on the dry.
                dcLp[ch] += dcCoef * (diffSum - dcLp[ch]);
                const float diffSumDcBlocked = diffSum - dcLp[ch];

                // Post-scale the entire saturated signal back to the
                // original level. drySample passes through unchanged
                // (drySample * invDriveScale = io_orig), and the residue
                // gets amplified by invDriveScale to land at the actual
                // program level rather than the −14 LUFS-equivalent level.
                io[ch][n] = sanitizeAudioSample ((drySample + diffSumDcBlocked) * invDriveScale);

                // Track the max residue magnitude across channels for
                // the editor's saturation-level glow. Use the post-scale
                // value so the meter reads against actual program level.
                const float resAbs = std::abs (diffSumDcBlocked * invDriveScale);
                if (resAbs > frameMaxRes) frameMaxRes = resAbs;
            }

            // Update saturation-level envelope follower once per frame
            // using the max across channels. Fast attack catches peaks;
            // slower release smooths the visual.
            const float c = (frameMaxRes > satLevelLin) ? satLevelAttCoef : satLevelRelCoef;
            satLevelLin = c * satLevelLin + (1.0f - c) * frameMaxRes;
        }
    }

    // Smoothed envelope of the harmonic residue magnitude — the
    // "saturation level" the saturator is currently producing. Linear
    // amplitude (0..~1, typically far below 1 in normal use). Used by
    // the editor's Vari Sat inner-disc glow.
    float getSatLevel() const noexcept { return satLevelLin; }

private:
    static float finiteOr (float value, float fallback) noexcept
    {
        return std::isfinite (value) ? value : fallback;
    }

    // Tube2's asymmetric sqrt shaper, isolated. Continuous, bounded, and
    // produces no extra harmonics beyond what the asymmetry generates —
    // unlike a polynomial waveshaper that would also add odd-order
    // products at the same drive.
    //
    // Mechanism: scale x down by asymPad to keep the sqrt argument small,
    // then bend the curve by `x * |x| * (1 ± √|x|) * 0.25`. The ± picks
    // whether the bend pulls the wave inward (positive lobe) or stretches
    // it outward (negative lobe). Different curvature on each lobe = even
    // harmonics, dominated by the 2nd. Final ×asymPad restores level.
    static float shapeAsym (float x, float asymPad, float invAsymPad) noexcept
    {
        // Pre-clamp: outside ±1 the sqrt asymmetry would explode. Hot
        // post-Vari Comp transients can land outside, so this isn't optional.
        if (x >  1.0f) x =  1.0f;
        if (x < -1.0f) x = -1.0f;

        x *= invAsymPad;

        // sharpen depends on the sign of x — that's where the asymmetry
        // lives. For positive x, sharpen < 1 (wave gets pulled in less).
        // For negative x, sharpen > 1 (wave gets pulled in more). Net
        // result: harder squashing on the negative half.
        const float negX = -x;
        const float sharpen = (negX > 0.0f)
            ? 1.0f + std::sqrt ( negX)
            : 1.0f - std::sqrt (-negX);

        x -= x * std::abs (x) * sharpen * 0.25f;
        x *= asymPad;
        return x;
    }

    Params params;

    static constexpr int kMaxChannels = 2;
    int    nch {2};

    // 4-tap interpolator history for the half-step path.
    float last1[2] {0.0f, 0.0f};
    float last2[2] {0.0f, 0.0f};
    float last3[2] {0.0f, 0.0f};

    // Cross-coupled ATA filter state (shared between half and full paths).
    float ataA[2] {0.0f, 0.0f};
    float ataB[2] {0.0f, 0.0f};

    // Density2's per-sample residue smoother.
    float lastDiff[2] {0.0f, 0.0f};

    // DC blocker on the residue path.
    float dcCoef {0.0f};
    float dcLp[2] {0.0f, 0.0f};

    // Pre-emphasis low-pass state (one-pole). Combined with input −
    // low-pass = above-shelf, scaled by dbiasNorm, this builds a
    // dialog-modulated high-shelf into the shaper-input path.
    float emphLpCoef {0.0f};
    float emphLp[2]  {0.0f, 0.0f};

    // Saturation-level envelope follower for the editor's Vari Sat glow.
    // Tracks max-across-channels residue magnitude with asymmetric
    // ballistics (fast attack, slow release).
    float satLevelLin     {0.0f};
    float satLevelAttCoef {0.0f};
    float satLevelRelCoef {0.0f};
};
} // namespace mkc::dsp
