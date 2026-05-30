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
