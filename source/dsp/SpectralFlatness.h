// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Michael Curtis (Produced by mkc)
#pragma once

#include "DspSafety.h"
#include "NeuralVad.h"

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace mkc::dsp
{
// Spectral flatness (geometric mean / arithmetic mean of the power spectrum)
// of the 500–4000 Hz speech band, computed on the mono sum of the detector
// input via a Hann-windowed FFT at 50% overlap, then EMA-smoothed (~1.5 s).
// Flatness is scale-invariant, so input trim ahead of it doesn't matter.
//
// Stereo phase safety: a mono sum cancels near-anti-phase content (L ≈ −R),
// which presents the FFT with silence — the frame is held and flatness stays
// at its initial 1.0 ("broadband", gate open), so anti-phase dialog would ride
// the gate as if it were noise. The detector keeps both channels' history and
// transforms the mono sum only while it carries real power; if the sum has
// collapsed against the channels, the louder channel is transformed instead.
// One FFT per hop either way, and in-phase/mono content takes the exact same
// path as before (L == R ⇒ sum == L).
//
// The FFT size is rate-adaptive (2048-pt at 44.1/48 kHz, scaled up at higher
// rates) so the analysis bin width stays ~23 Hz regardless of sample rate —
// see prepare(). The tonal-vs-broadband separation that the harmonicity gate
// depends on is a function of bin width, not just frequency, so a fixed size
// would let a tonal instrument's flatness creep up at 96 k and silently
// defeat the gate.
//
// Silence handling (v0.9.1): frames whose band power sits >60 dB below a
// slow-decaying running peak (or below an absolute digital-silence floor)
// do NOT update the smoothers — the last verdict holds, matching how the
// AgcLoop gate freezes the rest of the detector through quiet gaps. Without
// this, near-silence reads as broadband (flatness → 1.0), so every pause
// dragged the EMA toward "gate open" and a tonal instrument's entrance ran
// unsuppressed for the first ~2 s (measured: flute EMA median 0.017 with
// silence frames included vs 0.000 held). After >3 s of held frames the
// next active frame re-primes the smoothers directly, so content after a
// long silence is judged on its own first frame instead of fading in from
// the previous program's verdict.
//
// Flatness contrast (v0.9.1): EMA(~1 s) of |fastFlat(0.25 s) − slowFlat(2 s)|.
// Speech alternates voiced (tonal-low) and unvoiced (broadband-high) frames
// at syllabic rate, so its frame flatness swings; an onset-rich tonal
// instrument (fingerpicked guitar, piano) is statically tonal. Measured on
// the adversarial corpus + Mosaic labels (analysis/adversarial): all speech
// classes p25 ≥ 0.026 (whisper 0.026, telephone 0.026, intimate 0.032,
// projected 0.052); guitar/piano/flute p75 ≤ 0.008. Gates the harmonicity
// gate's crest path in AgcLoop — pick clicks and hammer attacks open the
// HF-crest just like consonants do, and this is what tells them apart.
//
// Feeds the AgcLoop harmonicity gate. A near-tonal solo instrument — a flute,
// say, with a few harmonics and deep nulls between them — reads ~0.01; speech,
// with formants and consonant noise filling the band, reads ~0.15. That gap is
// what lets the gate stop a melodic instrument's syllable-like modulation from
// being mistaken for dialog. Measured against real material in analysis/v04.
//
// JUCE-side companion to the otherwise self-contained AgcLoop: the detector
// stays per-sample and FFT-free; this owns the only block/frame-level spectral
// work and hands AgcLoop a single scalar via setSpectralFlatness().
class SpectralFlatness
{
public:
    void prepare (double sampleRate)
    {
        sr = sanitizeSampleRate (sampleRate);

        // Hold the analysis bin width ~constant across sample rates. The
        // tonal-vs-broadband flatness separation was calibrated at 48 kHz,
        // where 2048 pts give 48000/2048 = 23.4375 Hz bins — narrow enough to
        // resolve the nulls between a flute's harmonics (flatness ~0.01).
        // Doubling sr with a fixed size doubles bin width, leakage fills those
        // nulls, and the tonal instrument's measured flatness climbs past the
        // gate threshold. So scale the FFT size with sr to keep ~23 Hz bins:
        // round sr / 23.4375 to the nearest power of two. The order caps at
        // 2^13 (8192 pt — exact bins through 192 kHz): the FFT runs inline
        // on the audio thread when a hop boundary lands, and real-time
        // safety is about the worst single callback, not the amortized
        // cost. A 16384-pt transform on JUCE's fallback engine could eat
        // most of a small-buffer deadline, so 352.8/384 kHz sessions get
        // 46.9 Hz bins (documented drift) instead of a callback spike.
        constexpr double targetBinHz = 48000.0 / 2048.0;   // 23.4375 Hz
        const int rawOrder = (int) std::lround (std::log2 (sr / targetBinHz));
        fftOrder = std::clamp (rawOrder, 8, 13);            // 2^8 .. 2^13 pt
        fftSize  = 1 << fftOrder;

        fft = juce::dsp::FFT (fftOrder);
        window.fillWindowingTables ((size_t) fftSize,
                                    juce::dsp::WindowingFunction<float>::hann);
        fifoL.assign   ((size_t) fftSize,     0.0f);
        fifoR.assign   ((size_t) fftSize,     0.0f);
        scratch.assign ((size_t) fftSize * 2, 0.0f);

        // Bin range covering 500–4000 Hz at this FFT size. Bin 0 (DC) is
        // always excluded.
        binLo = std::max (1,            (int) std::floor (500.0  * fftSize / sr));
        binHi = std::min (fftSize / 2,  (int) std::ceil  (4000.0 * fftSize / sr));

        neuralVad.prepare (sr, fftSize);
        const int powerBins = std::min (fftSize / 2 + 1,
                                        std::max (binHi, neuralVad.getMaxMelBin()) + 1);
        powerScratch.assign ((size_t) powerBins, 0.0f);
        // Per-hop EMAs. A hop is fftSize/2 samples (50% overlap).
        const double hopSec = (double) (fftSize / 2) / sr;
        emaCoef       = (float) std::exp (-hopSec / 1.5);
        fastCoef      = (float) std::exp (-hopSec / 0.25);
        slowCoef      = (float) std::exp (-hopSec / 2.0);
        contrastCoef  = (float) std::exp (-hopSec / 1.0);
        peakDecayCoef = (float) std::exp (-hopSec / 30.0);
        reprimeFrames = (int) std::ceil (3.0 / hopSec);
        warmupFrames  = (int) std::ceil (4.0 / hopSec);
        fastConvFrames = (int) std::ceil (1.5 / hopSec);
        fastConvCoef   = (float) std::exp (-hopSec / 0.3);
        reset();
    }

    void reset()
    {
        std::fill (fifoL.begin(), fifoL.end(), 0.0f);
        std::fill (fifoR.begin(), fifoR.end(), 0.0f);
        fifoPos  = 0;
        hopCount = 0;
        flatness = 1.0f;    // broadband (gate fully open) until the first frame
        fastFlat = 1.0f;
        slowFlat = 1.0f;
        contrast = 0.0f;    // crest path closed until real frames accumulate
        runningPeak = 1.0e-20f;
        heldFrames  = 0;
        activeFrames = 0;
        primed   = false;
        neuralVad.reset();
    }

    // Push a block of the detector input (pre-gain — the same samples
    // AgcLoop's detector reads). Mono sums as itself; stereo sums L+R.
    // Updates the smoothed flatness whenever a hop completes; returns
    // the current smoothed value.
    float process (const float* const* io, int numSamples, int numChannels = 2) noexcept
    {
        const int nch = std::clamp (numChannels, 1, 2);
        if (numSamples <= 0 || ! hasValidAudioPointers (io, nch))
            return flatness;

        for (int n = 0; n < numSamples; ++n)
        {
            const float l = sanitizeDetectorSample (io[0][n]);
            const float r = (nch > 1) ? sanitizeDetectorSample (io[1][n]) : l;
            fifoL[(size_t) fifoPos] = l;
            fifoR[(size_t) fifoPos] = r;
            if (++fifoPos >= fftSize)
                fifoPos = 0;
            if (++hopCount >= fftSize / 2)
            {
                hopCount = 0;
                computeFrame();
            }
        }
        return flatness;
    }

    float getFlatness() const noexcept { return flatness; }
    float getContrast() const noexcept { return contrast; }
    NeuralVad::Probs getNeuralProbs() const noexcept { return neuralVad.getLastProbs(); }

    // Samples remaining until the next analysis hop completes. Used by
    // PluginProcessor to step flatness + AgcLoop in hop-bounded spans so
    // newly completed predictions never apply retroactively to earlier samples
    // in a host buffer and multi-hop buffers never drop intermediate hops.
    int samplesUntilNextHop() const noexcept
    {
        const int hop = std::max (1, fftSize / 2);
        return std::max (1, hop - hopCount);
    }

private:
    void computeFrame() noexcept
    {
        // Pick the analysis source for this frame. Normally the mono sum; if
        // it has collapsed against the channel powers (near-anti-phase
        // content the sum cancels), transform the louder channel so the FFT
        // still sees real spectral content. Threshold is on frame energy:
        // in-phase/mono gives sum power == channel power (ratio 1); only
        // pathological cancellation drops below 5%.
        double sumMid2 = 0.0, sumL2 = 0.0, sumR2 = 0.0;
        for (int i = 0; i < fftSize; ++i)
        {
            const size_t idx = (size_t) ((fifoPos + i) % fftSize);
            const double l = (double) fifoL[idx];
            const double r = (double) fifoR[idx];
            const double m = 0.5 * (l + r);
            sumL2 += l * l;
            sumR2 += r * r;
            sumMid2 += m * m;
        }
        if (sumL2 + sumR2 <= 0.0)
        {
            runningPeak = std::max (1.0e-20f, runningPeak * peakDecayCoef);
            if (heldFrames <= reprimeFrames)
                ++heldFrames;
            neuralVad.processFrame (nullptr, 0, 0.5f, flatness, contrast, false, false);
            return;
        }
        const double totalLR = sumL2 + sumR2;
        const float centerRatio = (float) std::clamp (
            sumMid2 / std::max (0.5 * totalLR, 1.0e-20), 0.0, 1.0);
        const bool midCollapsed = sumMid2 < 0.05 * std::max (sumL2, sumR2);
        const bool useL = sumL2 >= sumR2;

        // Linearise the ring oldest→newest (fifoPos points at the oldest
        // sample) into the FFT scratch, then window and zero the imag half.
        for (int i = 0; i < fftSize; ++i)
        {
            const size_t idx = (size_t) ((fifoPos + i) % fftSize);
            scratch[(size_t) i] = midCollapsed
                ? (useL ? fifoL[idx] : fifoR[idx])
                : 0.5f * (fifoL[idx] + fifoR[idx]);
        }
        window.multiplyWithWindowingTable (scratch.data(), (size_t) fftSize);
        std::fill (scratch.begin() + fftSize, scratch.end(), 0.0f);
        fft.performRealOnlyForwardTransform (scratch.data());

        // Geometric vs arithmetic mean of band power → flatness in (0, 1], plus
        // scaled power spectrum for the shared-FFT NeuralVad mel front-end.
        const int numPowerBins = (int) powerScratch.size();
        const double pScale    = (double) neuralVad.getPowerScale();
        double logSum = 0.0, linSum = 0.0;
        int    count  = 0;
        for (int b = 0; b < numPowerBins; ++b)
        {
            const float  re   = scratch[(size_t) (2 * b)];
            const float  im   = scratch[(size_t) (2 * b + 1)];
            const double rawP = (double) re * re + (double) im * im;
            powerScratch[(size_t) b] = (float) (rawP * pScale + 1.0e-20);
            if (b >= binLo && b <= binHi)
            {
                const double p = rawP + 1.0e-20;
                logSum += std::log (p);
                linSum += p;
                ++count;
            }
        }
        if (count <= 0)
            return;
        const float frameFlat = (float) (std::exp (logSum / count)
                                         / (linSum / count));
        const float framePow  = (float) (linSum / count);

        // Silence hold: only frames with real band energy update the
        // verdict. Threshold is peak-relative (−60 dB) so it tracks the
        // program level instead of assuming a trim; the absolute floor
        // catches digital silence before any program has set the peak.
        runningPeak = std::max (framePow, runningPeak * peakDecayCoef);
        const bool active = framePow > runningPeak * 1.0e-6f
                         && framePow > 1.0e-15f;
        if (! active)
        {
            // Saturate just past the re-prime threshold — an idle channel on
            // a set-and-forget install would otherwise overflow (UB) after
            // ~2^31 hops. The only consumer is the strict > test below.
            if (heldFrames <= reprimeFrames)
                ++heldFrames;
            neuralVad.processFrame (powerScratch.data(), numPowerBins,
                                    centerRatio, flatness, contrast, false, false);
            return;
        }

        const bool reprimeEdge = (! primed || heldFrames > reprimeFrames);
        if (reprimeEdge)
        {
            // First content frame (or first after a long silence): judge it
            // on its own terms rather than blending out of the stale state.
            flatness = frameFlat;
            fastFlat = frameFlat;
            slowFlat = frameFlat;
            contrast = 0.0f;
            activeFrames = 0;
            primed   = true;
        }
        else
        {
            // Fresh state converges fast (τ ~0.3 s for the first ~1.5 s
            // after a prime), then settles to the steady 1.5 s EMA. The
            // first frames of plucked/struck notes are their broadband
            // excitation — a guitar's opening second reads flat-high and a
            // 1.5 s EMA carries that long enough for the cold-start mod
            // spike to latch a spurious dialog section (measured ~5.5 dB
            // of transient bias). Converging to the content's true verdict
            // inside ~1 s closes that window without suppressing anything.
            const float fc = (activeFrames <= fastConvFrames) ? fastConvCoef
                                                              : emaCoef;
            flatness = fc * flatness + (1.0f - fc) * frameFlat;
            fastFlat = fastCoef * fastFlat + (1.0f - fastCoef) * frameFlat;
            slowFlat = slowCoef * slowFlat + (1.0f - slowCoef) * frameFlat;
            // Contrast warmup: until slowFlat has converged (~4 s, ~86%),
            // |fast − slow| measures convergence, not voiced/unvoiced
            // alternation — ANY content reads "alternating" in its first
            // seconds, which let a fingerpicked guitar's pick-click crest
            // ride the warmup into ~5 dB of transient bias. Alternation is
            // unmeasurable before the slow reference exists, so the crest
            // path stays shut; speech is unaffected because its flat path
            // opens on the first primed frame. The counter saturates just
            // past its largest threshold (warmupFrames > fastConvFrames at
            // every rate) — continuous 24/7 program would otherwise
            // overflow it (UB) after ~2^31 hops.
            activeFrames = std::min (activeFrames + 1, warmupFrames + 1);
            if (activeFrames > warmupFrames)
                contrast = contrastCoef * contrast
                         + (1.0f - contrastCoef) * std::abs (fastFlat - slowFlat);
        }
        heldFrames = 0;
        neuralVad.processFrame (powerScratch.data(), numPowerBins,
                                centerRatio, flatness, contrast, true, reprimeEdge);
    }

    // FFT size adapts to sample rate in prepare() to hold bin width ~constant
    // (~23 Hz). Initialised here for 48 kHz; prepare() overwrites the size and
    // rebuilds the FFT/window/buffers before any audio is processed.
    int    fftOrder {11};
    int    fftSize  {2048};   // 1 << fftOrder

    double sr {48000.0};
    int    binLo {1}, binHi {1};

    juce::dsp::FFT fft { 11 };
    juce::dsp::WindowingFunction<float> window
        { (size_t) 2048, juce::dsp::WindowingFunction<float>::hann };

    std::vector<float> fifoL   = std::vector<float> (2048,     0.0f);
    std::vector<float> fifoR   = std::vector<float> (2048,     0.0f);
    std::vector<float> scratch = std::vector<float> (2048 * 2, 0.0f);
    std::vector<float> powerScratch = std::vector<float> (1025, 0.0f);
    NeuralVad neuralVad;
    int   fifoPos  {0};
    int   hopCount {0};
    float emaCoef       {0.0f};
    float fastCoef      {0.0f};
    float slowCoef      {0.0f};
    float contrastCoef  {0.0f};
    float peakDecayCoef {0.0f};
    int   reprimeFrames {141};
    int   warmupFrames  {188};
    int   fastConvFrames {71};
    float fastConvCoef   {0.0f};
    float flatness {1.0f};
    float fastFlat {1.0f};
    float slowFlat {1.0f};
    float contrast {0.0f};
    float runningPeak {1.0e-20f};
    int   heldFrames  {0};
    int   activeFrames {0};
    bool  primed   {false};
};
} // namespace mkc::dsp
