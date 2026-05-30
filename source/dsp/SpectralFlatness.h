#pragma once

#include "DspSafety.h"

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace mkc::dsp
{
// Spectral flatness (geometric mean / arithmetic mean of the power spectrum)
// of the 500–4000 Hz speech band, computed on the mono sum of the detector
// input via a 2048-pt Hann-windowed FFT at 50% overlap, then EMA-smoothed
// (~1.5 s). Flatness is scale-invariant, so input trim ahead of it doesn't
// matter.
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
        // Bin range covering 500–4000 Hz at this FFT size. Bin 0 (DC) is
        // always excluded.
        binLo = std::max (1,            (int) std::floor (500.0  * fftSize / sr));
        binHi = std::min (fftSize / 2,  (int) std::ceil  (4000.0 * fftSize / sr));
        // Per-hop EMA, ~1.5 s. A hop is fftSize/2 samples (50% overlap).
        const double hopSec = (double) (fftSize / 2) / sr;
        emaCoef = (float) std::exp (-hopSec / 1.5);
        reset();
    }

    void reset()
    {
        std::fill (fifo.begin(), fifo.end(), 0.0f);
        fifoPos  = 0;
        hopCount = 0;
        flatness = 1.0f;    // broadband (gate fully open) until the first frame
        primed   = false;
    }

    // Push a block of the detector input (stereo, pre-gain — the same samples
    // AgcLoop's detector reads). Updates the smoothed flatness whenever a hop
    // completes; returns the current smoothed value.
    float process (const float* const* io, int numSamples) noexcept
    {
        if (numSamples <= 0 || ! hasValidAudioPointers (io, 2))
            return flatness;

        for (int n = 0; n < numSamples; ++n)
        {
            fifo[(size_t) fifoPos] = 0.5f * (sanitizeDetectorSample (io[0][n])
                                           + sanitizeDetectorSample (io[1][n]));
            fifoPos = (fifoPos + 1) % fftSize;
            if (++hopCount >= fftSize / 2)
            {
                hopCount = 0;
                computeFrame();
            }
        }
        return flatness;
    }

    float getFlatness() const noexcept { return flatness; }

private:
    void computeFrame() noexcept
    {
        // Linearise the ring oldest→newest (fifoPos points at the oldest
        // sample) into the FFT scratch, then window and zero the imag half.
        for (int i = 0; i < fftSize; ++i)
            scratch[(size_t) i] = fifo[(size_t) ((fifoPos + i) % fftSize)];
        window.multiplyWithWindowingTable (scratch.data(), (size_t) fftSize);
        std::fill (scratch.begin() + fftSize, scratch.end(), 0.0f);
        fft.performRealOnlyForwardTransform (scratch.data());

        // Geometric vs arithmetic mean of band power → flatness in (0, 1].
        double logSum = 0.0, linSum = 0.0;
        int    count  = 0;
        for (int b = binLo; b <= binHi; ++b)
        {
            const float  re = scratch[(size_t) (2 * b)];
            const float  im = scratch[(size_t) (2 * b + 1)];
            const double p  = (double) re * re + (double) im * im + 1.0e-20;
            logSum += std::log (p);
            linSum += p;
            ++count;
        }
        const float frameFlat = (count > 0)
            ? (float) (std::exp (logSum / count) / (linSum / count))
            : 1.0f;

        if (! primed) { flatness = frameFlat; primed = true; }
        else            flatness = emaCoef * flatness + (1.0f - emaCoef) * frameFlat;
    }

    static constexpr int fftSize = 2048;

    double sr {48000.0};
    int    binLo {1}, binHi {1};

    juce::dsp::FFT fft { 11 };   // 2^11 = 2048
    juce::dsp::WindowingFunction<float> window
        { (size_t) fftSize, juce::dsp::WindowingFunction<float>::hann };

    std::vector<float> fifo    = std::vector<float> ((size_t) fftSize,     0.0f);
    std::vector<float> scratch = std::vector<float> ((size_t) fftSize * 2, 0.0f);
    int   fifoPos  {0};
    int   hopCount {0};
    float emaCoef  {0.0f};
    float flatness {1.0f};
    bool  primed   {false};
};
} // namespace mkc::dsp
