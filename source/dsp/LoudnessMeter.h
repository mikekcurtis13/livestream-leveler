#pragma once

#include "DspSafety.h"
#include "KWeighting.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

namespace mkc::dsp
{
// Rectangular-window LUFS meter per BS.1770-4. Window length is configurable
// at prepare() time — pass 0.4 for a "momentary" (M) meter, 3.0 for a
// "short-term" (S) meter. Uses its own K-weighting filter so the meter is
// independent of the AGC loop.
class LoudnessMeter
{
public:
    void prepare (double sampleRate, int numChannels, double windowSeconds = 3.0)
    {
        const double sr = sanitizeSampleRate (sampleRate);
        const double safeWindowSeconds = std::isfinite (windowSeconds)
            ? std::clamp (windowSeconds, 0.001, 30.0)
            : 3.0;

        nch = std::clamp (numChannels, 0, 64);
        kw.prepare (sr, nch);

        const int windowSamples = std::max (1, (int) std::round (sr * safeWindowSeconds));
        buffer.assign ((size_t) windowSamples, 0.0f);
        writeIdx = 0;
        sumSq    = 0.0;
        currentLufs.store (-100.0f, std::memory_order_relaxed);
    }

    void process (const float* const* in, int numSamples) noexcept
    {
        if (numSamples <= 0 || ! hasValidAudioPointers (in, nch) || buffer.empty())
            return;

        const int windowSamples = (int) buffer.size();
        for (int n = 0; n < numSamples; ++n)
        {
            float msSample = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
            {
                const float k = kw.processSample (ch, in[ch][n]);
                msSample += k * k;
            }

            sumSq -= buffer[(size_t) writeIdx];
            buffer[(size_t) writeIdx] = msSample;
            sumSq += msSample;
            writeIdx = (writeIdx + 1) % windowSamples;
        }

        const double mean = sumSq / (double) windowSamples;
        const double lufs = -0.691 + 10.0 * std::log10 (std::max (mean, 1.0e-12));
        currentLufs.store ((float) lufs, std::memory_order_relaxed);
    }

    float getMomentaryLufs() const noexcept
    {
        return currentLufs.load (std::memory_order_relaxed);
    }

private:
    int    nch {2};
    KWeighting kw;
    std::vector<float> buffer;
    int    writeIdx {0};
    double sumSq    {0.0};
    std::atomic<float> currentLufs {-100.0f};
};
} // namespace mkc::dsp
