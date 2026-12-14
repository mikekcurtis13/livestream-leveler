// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Michael Curtis (Produced by mkc)
#pragma once

#include "DspSafety.h"
#include "NeuralVadWeights.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace mkc::dsp
{
// Causal depthwise-separable 1D-CNN (DS-TCN) for real-time speech / singing /
// applause detection. Shares SpectralFlatness's rate-adaptive Hann FFT hop
// (~23.4 Hz bins, ~21.33 ms hop at 48/96/192 kHz, ~23.22 ms at 44.1 kHz) and
// runs strictly allocation-free on the audio thread.
//
// Input channels (C_in = 35):
//   [0..31] 32 area-normalized HTK log-mel bands (80 Hz - 8 kHz), normalized via
//           silence-frozen ~3 s broadband-energy EMA subtraction + training mean/std
//   [32]    M/S center_ratio mapped to [-1, +1] (0.0 when !active)
//   [33]    normalized 500-4000 Hz spectral flatness EMA (0.0 when !active)
//   [34]    normalized 500-4000 Hz flatness contrast EMA (0.0 when !active)
//
// Outputs 3 independent sigmoid probabilities [speech, singing, applause].
class NeuralVad
{
public:
    struct Probs
    {
        float speech   = 0.0f;
        float singing  = 0.0f;
        float applause = 0.0f;
        bool  valid    = false;
    };

    static constexpr int kNumMelBands    = NeuralVadWeights::kNumMelBands;
    static constexpr int kInChannels     = NeuralVadWeights::kInChannels;
    static constexpr int kChannels       = NeuralVadWeights::kChannels;
    static constexpr int kHiddenChannels = NeuralVadWeights::kHiddenChannels;
    static constexpr int kKernelSize     = NeuralVadWeights::kKernelSize;
    static constexpr int kNumBlocks      = NeuralVadWeights::kNumBlocks;
    static constexpr int kHeadHidden     = NeuralVadWeights::kHeadHidden;
    static constexpr int kNumClasses     = NeuralVadWeights::kNumClasses;

    static float finiteOr (float x, float fallback) noexcept
    {
        return std::isfinite (x) ? x : fallback;
    }

    void prepare (double sampleRate, int fftSizeIn = 0)
    {
        sr = sanitizeSampleRate (sampleRate);

        if (fftSizeIn <= 0)
        {
            constexpr double targetBinHz = 48000.0 / 2048.0;
            const int rawOrder = (int) std::lround (std::log2 (sr / targetBinHz));
            const int fftOrder = std::clamp (rawOrder, 8, 13);
            fftSize = 1 << fftOrder;
        }
        else
        {
            fftSize = std::max (256, fftSizeIn);
        }

        numFftBins = fftSize / 2 + 1;
        constexpr double kTrainedHopSec = 1024.0 / 48000.0;
        const double hopSec = (double) (fftSize / 2) / sr;
        rateSupported = (sr >= 16000.0)
                        && (std::abs (hopSec - kTrainedHopSec) / kTrainedHopSec <= 0.15);
        emaBaseCoef = (float) std::exp (-hopSec / 3.0);

        // Scale bin power relative to the 2048-pt FFT at 48 kHz so higher-rate
        // FFT sizes (4096 @ 96 kHz, 8192 @ 192 kHz) keep identical mel_db scale.
        const double fftScale = 2048.0 / (double) fftSize;
        powerScale = (float) (fftScale * fftScale);

        buildMelFilterbank();

        for (int m = 0; m < kNumMelBands; ++m)
            invNormStd[(size_t) m] = 1.0f / std::max (NeuralVadWeights::normStd[m], 1.0e-4f);
        invFlatStd     = 1.0f / std::max (NeuralVadWeights::flatStd, 1.0e-4f);
        invContrastStd = 1.0f / std::max (NeuralVadWeights::contrastStd, 1.0e-4f);

        prepared = true;
        reset();
    }

    void reset() noexcept
    {
        ringBuffer.fill (0.0f);
        ringPos.fill (0);
        emaLevel  = 0.0f;
        emaPrimed = false;
        lastProbs = Probs {};
    }

    bool isRateSupported() const noexcept { return rateSupported; }
    int getMaxMelBin() const noexcept { return maxMelBin; }
    float getPowerScale() const noexcept { return powerScale; }
    Probs getLastProbs() const noexcept { return lastProbs; }

    // Advance one hop frame using the FFT power spectrum (already scaled by
    // getPowerScale() + 1e-20f, length >= min(numFftBins, maxMelBin + 1)),
    // or pass nullptr / 0 during digital silence to fast-path -180 dB mel bands
    // while advancing the causal TCN ring buffers identically to Python.
    Probs processFrame (const float* powerSpectrum,
                        int numBins,
                        float centerRatio,
                        float flatness,
                        float contrast,
                        bool active,
                        bool reprimeEdge) noexcept
    {
        if (! prepared || ! rateSupported)
        {
            lastProbs = Probs {};
            return lastProbs;
        }

        std::array<float, kNumMelBands> melDb;
        if (powerSpectrum == nullptr || numBins <= 0)
        {
            melDb.fill (-180.0f);   // 10 * log10(1e-18)
        }
        else
        {
            for (int m = 0; m < kNumMelBands; ++m)
            {
                const int b0 = bandBinStart[(size_t) m];
                const int b1 = std::min (bandBinEnd[(size_t) m], numBins);
                const float* w = melWeights.data() + bandWeightOffset[(size_t) m];
                float sum = 0.0f;
                for (int b = b0; b < b1; ++b)
                    sum += powerSpectrum[b] * w[b - b0];
                const float cleanSum = (std::isfinite (sum) && sum >= 0.0f) ? sum : 0.0f;
                const float melPow   = std::max (cleanSum, 1.0e-18f);
                melDb[(size_t) m] = 10.0f * std::log10 (melPow);
            }
        }

        if (active)
        {
            float lvlSum = 0.0f;
            for (int m = 0; m < kNumMelBands; ++m)
                lvlSum += melDb[(size_t) m];
            const float lvl = finiteOr (lvlSum * (1.0f / (float) kNumMelBands), -180.0f);
            if (! emaPrimed || reprimeEdge)
            {
                emaLevel  = lvl;
                emaPrimed = true;
            }
            else
            {
                emaLevel = emaBaseCoef * emaLevel + (1.0f - emaBaseCoef) * lvl;
            }
        }

        std::array<float, kInChannels> feat {};
        for (int m = 0; m < kNumMelBands; ++m)
        {
            const float rel = (active || emaPrimed)
                ? std::clamp (finiteOr (melDb[(size_t) m] - emaLevel, -60.0f), -60.0f, 30.0f)
                : -60.0f;
            const float z = (rel - NeuralVadWeights::normMean[m]) * invNormStd[(size_t) m];
            feat[(size_t) m] = std::clamp (finiteOr (z, 0.0f), -10.0f, 10.0f);
        }

        if (active)
        {
            const float cr = std::clamp (finiteOr (centerRatio, 0.5f), 0.0f, 1.0f);
            const float fl = finiteOr (flatness, NeuralVadWeights::flatMean);
            const float ct = finiteOr (contrast, NeuralVadWeights::contrastMean);
            feat[32] = 2.0f * cr - 1.0f;
            feat[33] = std::clamp ((fl - NeuralVadWeights::flatMean) * invFlatStd, -10.0f, 10.0f);
            feat[34] = std::clamp ((ct - NeuralVadWeights::contrastMean) * invContrastStd, -10.0f, 10.0f);
        }
        else
        {
            feat[32] = 0.0f;
            feat[33] = 0.0f;
            feat[34] = 0.0f;
        }

        return stepTcn (feat);
    }

private:
    static constexpr std::array<int, kNumBlocks> kRingLens = []() constexpr noexcept
    {
        std::array<int, kNumBlocks> lens {};
        for (int b = 0; b < kNumBlocks; ++b)
            lens[(size_t) b] = (kKernelSize - 1) * NeuralVadWeights::kDilations[b] + 1;
        return lens;
    }();

    static constexpr std::array<int, kNumBlocks> kRingOffsets = []() constexpr noexcept
    {
        std::array<int, kNumBlocks> offs {};
        int acc = 0;
        for (int b = 0; b < kNumBlocks; ++b)
        {
            offs[(size_t) b] = acc;
            acc += (kKernelSize - 1) * NeuralVadWeights::kDilations[b] + 1;
        }
        return offs;
    }();

    static constexpr int kTotalRingSlots = []() constexpr noexcept
    {
        int acc = 0;
        for (int b = 0; b < kNumBlocks; ++b)
            acc += (kKernelSize - 1) * NeuralVadWeights::kDilations[b] + 1;
        return acc;
    }();

    static_assert (kKernelSize >= 1 && kTotalRingSlots > 0,
                   "NeuralVad ring buffer layout must be valid for exported weights");

    static double hzToMel (double hz) noexcept
    {
        return 2595.0 * std::log10 (1.0 + hz / 700.0);
    }

    static double melToHz (double mel) noexcept
    {
        return 700.0 * (std::pow (10.0, mel / 2595.0) - 1.0);
    }

    void buildMelFilterbank()
    {
        constexpr double fMin = 80.0;
        constexpr double fMax = 8000.0;

        const double mLo = hzToMel (fMin);
        const double mHi = hzToMel (fMax);
        std::array<double, kNumMelBands + 2> hzPts {};
        for (int k = 0; k < kNumMelBands + 2; ++k)
        {
            const double mel = mLo + (mHi - mLo) * (double) k / (double) (kNumMelBands + 1);
            hzPts[(size_t) k] = melToHz (mel);
        }

        const double binHz = sr / (double) fftSize;
        melWeights.clear();
        melWeights.reserve ((size_t) numFftBins * 2);
        std::vector<double> tri ((size_t) numFftBins, 0.0);
        maxMelBin = 0;

        for (int m = 0; m < kNumMelBands; ++m)
        {
            const double fL = hzPts[(size_t) m];
            const double fC = hzPts[(size_t) (m + 1)];
            const double fR = hzPts[(size_t) (m + 2)];
            const double invUp   = 1.0 / std::max (fC - fL, 1.0e-12);
            const double invDown = 1.0 / std::max (fR - fC, 1.0e-12);

            double s = 0.0;
            int firstNz = -1;
            int lastNz  = -1;
            for (int b = 0; b < numFftBins; ++b)
            {
                const double freq = (double) b * binHz;
                const double up   = (freq - fL) * invUp;
                const double down = (fR - freq) * invDown;
                const double v    = std::max (0.0, std::min (up, down));
                tri[(size_t) b] = v;
                if (v > 0.0)
                {
                    if (firstNz < 0)
                        firstNz = b;
                    lastNz = b;
                    s += v;
                }
            }

            bandWeightOffset[(size_t) m] = (int) melWeights.size();
            if (s <= 0.0)
            {
                int nearest = 0;
                double bestDist = std::abs (0.0 - fC);
                for (int b = 1; b < numFftBins; ++b)
                {
                    const double d = std::abs ((double) b * binHz - fC);
                    if (d < bestDist)
                    {
                        bestDist = d;
                        nearest = b;
                    }
                }
                bandBinStart[(size_t) m] = nearest;
                bandBinEnd[(size_t) m]   = nearest + 1;
                melWeights.push_back (1.0f);
                maxMelBin = std::max (maxMelBin, nearest);
            }
            else
            {
                bandBinStart[(size_t) m] = firstNz;
                bandBinEnd[(size_t) m]   = lastNz + 1;
                const double invS = 1.0 / s;
                for (int b = firstNz; b <= lastNz; ++b)
                    melWeights.push_back ((float) (tri[(size_t) b] * invS));
                maxMelBin = std::max (maxMelBin, lastNz);
            }
        }
    }

    Probs stepTcn (const std::array<float, kInChannels>& feat) noexcept
    {
        std::array<float, kChannels> h;
        for (int c = 0; c < kChannels; ++c)
        {
            float acc = NeuralVadWeights::stemB[c];
            const float* w = NeuralVadWeights::stemW + c * kInChannels;
            for (int i = 0; i < kInChannels; ++i)
                acc += w[i] * feat[(size_t) i];
            h[(size_t) c] = acc > 0.0f ? acc : 0.0f;
        }

        std::array<float, kChannels> dwAcc;
        std::array<float, kHiddenChannels> mid;
        for (int b = 0; b < kNumBlocks; ++b)
        {
            const int dil  = NeuralVadWeights::kDilations[b];
            const int rlen = kRingLens[(size_t) b];
            const int pos  = ringPos[(size_t) b];
            float* ring    = ringBuffer.data() + kRingOffsets[(size_t) b] * kChannels;

            float* dst = ring + pos * kChannels;
            for (int c = 0; c < kChannels; ++c)
                dst[c] = h[(size_t) c];

            for (int c = 0; c < kChannels; ++c)
                dwAcc[(size_t) c] = NeuralVadWeights::blockDwB[b][c];

            const float* dwW = NeuralVadWeights::blockDwW[b];
            for (int k = 0; k < kKernelSize; ++k)
            {
                int tap = pos - (kKernelSize - 1 - k) * dil;
                if (tap < 0)
                    tap += rlen;
                const float* src = ring + tap * kChannels;
                const float* wk  = dwW + k * kChannels;
                for (int c = 0; c < kChannels; ++c)
                    dwAcc[(size_t) c] += wk[c] * src[c];
            }

            ringPos[(size_t) b] = (pos + 1 < rlen) ? (pos + 1) : 0;

            const float* pw1W = NeuralVadWeights::blockPw1W[b];
            const float* pw1B = NeuralVadWeights::blockPw1B[b];
            for (int m = 0; m < kHiddenChannels; ++m)
            {
                float acc = pw1B[m];
                const float* row = pw1W + m * kChannels;
                for (int c = 0; c < kChannels; ++c)
                    acc += row[c] * dwAcc[(size_t) c];
                mid[(size_t) m] = acc > 0.0f ? acc : 0.0f;
            }

            const float* pw2W = NeuralVadWeights::blockPw2W[b];
            const float* pw2B = NeuralVadWeights::blockPw2B[b];
            for (int c = 0; c < kChannels; ++c)
            {
                float acc = pw2B[c];
                const float* row = pw2W + c * kHiddenChannels;
                for (int m = 0; m < kHiddenChannels; ++m)
                    acc += row[m] * mid[(size_t) m];
                h[(size_t) c] += acc;
            }
        }

        std::array<float, kHeadHidden> h1;
        for (int i = 0; i < kHeadHidden; ++i)
        {
            float acc = NeuralVadWeights::head1B[i];
            const float* row = NeuralVadWeights::head1W + i * kChannels;
            for (int c = 0; c < kChannels; ++c)
                acc += row[c] * h[(size_t) c];
            h1[(size_t) i] = acc > 0.0f ? acc : 0.0f;
        }

        std::array<float, kNumClasses> outProbs {};
        for (int cls = 0; cls < kNumClasses; ++cls)
        {
            float acc = NeuralVadWeights::head2B[cls];
            const float* row = NeuralVadWeights::head2W + cls * kHeadHidden;
            for (int i = 0; i < kHeadHidden; ++i)
                acc += row[i] * h1[(size_t) i];
            const float cleanAcc = finiteOr (acc, -40.0f);
            const float clamped  = std::clamp (cleanAcc, -40.0f, 40.0f);
            const float prob     = 1.0f / (1.0f + std::exp (-clamped));
            outProbs[(size_t) cls] = std::isfinite (prob) ? std::clamp (prob, 0.0f, 1.0f) : 0.0f;
        }

        lastProbs = Probs { outProbs[0], outProbs[1], outProbs[2], true };
        return lastProbs;
    }

    double sr           { 48000.0 };
    int    fftSize      { 2048 };
    int    numFftBins   { 1025 };
    int    maxMelBin    { 0 };
    float  emaBaseCoef  { 0.0f };
    float  powerScale   { 1.0f };
    bool   prepared     { false };
    bool   rateSupported { true };

    std::array<int, kNumMelBands> bandBinStart {};
    std::array<int, kNumMelBands> bandBinEnd {};
    std::array<int, kNumMelBands> bandWeightOffset {};
    std::vector<float> melWeights;

    std::array<float, kNumMelBands> invNormStd {};
    float invFlatStd     { 1.0f };
    float invContrastStd { 1.0f };

    std::array<float, kTotalRingSlots * kChannels> ringBuffer {};
    std::array<int, kNumBlocks> ringPos {};
    float emaLevel  { 0.0f };
    bool  emaPrimed { false };
    Probs lastProbs {};
};
} // namespace mkc::dsp
