#pragma once

#include <algorithm>
#include <cmath>

namespace mkc::dsp
{
inline double sanitizeSampleRate (double sampleRate) noexcept
{
    constexpr double kFallbackSampleRate = 48000.0;
    constexpr double kMinSampleRate = 8000.0;
    constexpr double kMaxSampleRate = 384000.0;

    if (! std::isfinite (sampleRate))
        return kFallbackSampleRate;

    return std::clamp (sampleRate, kMinSampleRate, kMaxSampleRate);
}

inline float sanitizeAudioSample (float sample) noexcept
{
    // Far above any meaningful audio level, but low enough to keep detector
    // energy math out of float overflow if an upstream plugin emits an
    // absurd finite value.
    constexpr float kMaxSafeSample = 1.0e6f;

    if (! std::isfinite (sample))
        return 0.0f;

    return std::clamp (sample, -kMaxSafeSample, kMaxSafeSample);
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
