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
} // namespace mkc::dsp
