// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Michael Curtis (Produced by mkc)
#pragma once

#include <algorithm>
#include <cmath>

namespace mkc::dsp
{
inline double sanitizeSampleRate (double sampleRate) noexcept
{
    // Supported sample-rate range is 8–384 kHz; rates outside this range
    // (including non-finite inputs) are clamped so filter/window sizing stays bounded.
    constexpr double kFallbackSampleRate = 48000.0;
    constexpr double kMinSampleRate = 8000.0;
    constexpr double kMaxSampleRate = 384000.0;

    if (! std::isfinite (sampleRate))
        return kFallbackSampleRate;

    return std::clamp (sampleRate, kMinSampleRate, kMaxSampleRate);
}

inline float sanitizeAudioSample (float sample) noexcept
{
    // Far above any meaningful audio level (+36 dBFS), but low enough that an
    // upstream finite-value glitch cannot masquerade as minutes of explosive
    // program loudness in the slow detector state.
    constexpr float kMaxSafeSample = 64.0f;

    if (! std::isfinite (sample))
        return 0.0f;

    return std::clamp (sample, -kMaxSafeSample, kMaxSafeSample);
}

inline float sanitizeDetectorSample (float sample) noexcept
{
    // Long-window detectors should survive impossible one-sample glitches
    // without treating them as real program loudness.
    constexpr float kMaxDetectorSample = 8.0f;
    return std::clamp (sanitizeAudioSample (sample), -kMaxDetectorSample, kMaxDetectorSample);
}

template <typename AudioPointerArray>
inline bool hasValidAudioPointers (AudioPointerArray io, int numChannels) noexcept
{
    if (io == nullptr || numChannels < 1)
        return false;

    for (int ch = 0; ch < numChannels; ++ch)
        if (io[ch] == nullptr)
            return false;

    return true;
}
} // namespace mkc::dsp
