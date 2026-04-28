#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace mkc::dsp
{
// Five-stage cascaded compressor adapted from Airwindows Podcast by
// Chris Johnson (MIT). Designed for spoken-word leveling but works on
// program material too — five stages with different time constants gives
// a much smoother, edge-free response than a single-stage Curve.
//
// Each stage tracks its own gain factor `c`, updated by sin(|x|*4.7).
// The trigger is amplified 8× when negative (loud signals → fast pulldown)
// and shaped so quiet signals nudge `c` upward toward `compress` (the
// max-boost ceiling), while loud signals pull it back down. Cascading five
// of these stages with different time constants produces multi-rate
// dynamics that handle both transients and program-level swells without
// the "jumping" of a single-stage feedback compressor.
class PodcastLoop
{
public:
    void prepare (double sampleRate, int numChannels)
    {
        sr = sampleRate;
        nch = numChannels;
        overallscale = sampleRate / 44100.0;
        reset();
    }

    void reset()
    {
        for (auto& s : channels) s = ChannelState{};
    }

    // 0 = bypass (passthrough). Higher values both raise the per-stage
    // compression headroom and accelerate the stage time constants.
    void setSqueeze (float v) noexcept { squeeze = std::clamp (v, 0.0f, 1.0f); }

    // Returns approximate average gain reduction in dB (positive = cut).
    float process (float* const* io, int numSamples) noexcept
    {
        if (squeeze < 1.0e-3f) return 0.0f;

        const double a        = (double) squeeze;
        const double compress = 1.0 + a * a;          // 1.0 → 2.0
        const double speed1   = (64.0 / (compress * compress)) * overallscale;
        const double speed2   = speed1 * 1.4;
        const double speed3   = speed2 * 1.5;
        const double speed4   = speed3 * 1.6;
        const double speed5   = speed4 * 1.7;

        double sumGr = 0.0;
        int    count = 0;

        for (int n = 0; n < numSamples; ++n)
        {
            for (int ch = 0; ch < nch; ++ch)
            {
                auto& s = channels[(size_t) ch];

                const double drySample = (double) io[ch][n];
                double x = drySample;

                processStage (x, s.c1, speed5, compress);
                processStage (x, s.c2, speed4, compress);
                processStage (x, s.c3, speed3, compress);
                processStage (x, s.c4, speed2, compress);
                processStage (x, s.c5, speed1, compress);

                if (compress > 1.0)
                    x /= compress;

                io[ch][n] = (float) x;

                if (std::abs (drySample) > 1.0e-6)
                {
                    const double netGain = std::abs (x / drySample);
                    if (netGain < 1.0 - 1.0e-3)
                    {
                        sumGr += -20.0 * std::log10 (std::max (netGain, 1.0e-6));
                        ++count;
                    }
                }
            }
        }

        return count > 0 ? (float) (sumGr / count) : 0.0f;
    }

private:
    static inline void processStage (double& x, double& c, double speed, double compress) noexcept
    {
        x *= c;
        double trigger = std::abs (x) * 4.7;
        if (trigger > 4.7) trigger = 4.7;
        trigger = std::sin (trigger);
        if (trigger < 0.0)   trigger *= 8.0;
        if (trigger < -4.2)  trigger = -4.2;
        c += trigger / speed;
        if (c > compress) c = compress;
    }

    struct ChannelState
    {
        double c1 {1.0};
        double c2 {1.0};
        double c3 {1.0};
        double c4 {1.0};
        double c5 {1.0};
    };

    double sr           {48000.0};
    int    nch          {2};
    double overallscale {1.0};
    float  squeeze      {0.0f};
    std::array<ChannelState, 2> channels;
};
} // namespace mkc::dsp
