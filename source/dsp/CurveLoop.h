#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace mkc::dsp
{
// Per-sample nonlinear gain shaper. Ported from Airwindows "curve" by
// Chris Johnson (MIT). The original runs at fixed strength; this version
// exposes a depth control so it can be blended into the chain.
//
// Algorithm: feedback gain accumulator updated by  sin(|4x|) * x^4.
//   - quiet samples push gain toward 1
//   - loud samples crash gain down quickly
// No attack/release time constants — response is amplitude-dependent.
// Zero latency, broadband, sample-by-sample.
class CurveLoop
{
public:
    void prepare (int numChannels)
    {
        nch = numChannels;
        for (auto& g : gain) g = 1.0;
    }

    void reset()
    {
        for (auto& g : gain) g = 1.0;
    }

    // depth ∈ [0,1]. 0 = bypass, 1 = original Curve behavior.
    void setDepth (float d) noexcept { depth = std::clamp (d, 0.0f, 1.0f); }

    // Returns peak gain reduction in dB across the block (positive = cut).
    float process (float* const* io, int numSamples) noexcept
    {
        if (depth < 1.0e-3f)
            return 0.0f;

        const double d = (double) depth;
        float maxGrDb = 0.0f;

        for (int n = 0; n < numSamples; ++n)
        {
            double minGain = 1.0;
            for (int ch = 0; ch < nch; ++ch)
            {
                double x = (double) io[ch][n] * 0.5;   // pre-attenuate to algorithm's range
                double& g = gain[(size_t) ch];

                if (g < 0.0078125) g = 0.0078125;
                if (g > 1.0)       g = 1.0;

                x *= g;

                const double absX4 = std::abs (x * 4.0);
                const double arg   = absX4 > 1.0 ? 4.0 : absX4;
                const double x2    = x * x;
                g += d * std::sin (arg) * x2 * x2;

                io[ch][n] = (float) (x * 2.0);          // restore scale

                if (g < minGain) minGain = g;
            }
            const float grDb = -20.0f * (float) std::log10 (std::max (minGain, 1.0e-3));
            if (grDb > maxGrDb) maxGrDb = grDb;
        }

        return maxGrDb;
    }

private:
    int nch {2};
    std::array<double, 2> gain { 1.0, 1.0 };
    float depth {0.5f};
};
} // namespace mkc::dsp
