#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace mkc::dsp
{
// Conservative soft-clip safety net, ported from Airwindows ADClip9 / ClipOnly3
// by Chris Johnson (MIT). The original plugin combines clip+input-gain+match;
// this port keeps only the soft-clip core, with no input boost. It catches
// samples that overshoot the AGC's ballistic envelope before they slam Curve.
//
// Defaults are tuned to be near-transparent on already-mixed musical material:
// the soft knee opens within ~0.3 dB of digital full scale.
class AdClipper
{
public:
    void prepare (double sampleRate, int numChannels)
    {
        sr  = sampleRate;
        nch = numChannels;
        spacing = std::clamp ((int) std::floor (sampleRate / 44100.0), 1, 16);

        for (int i = 0; i < (int) channels.size(); ++i)
        {
            channels[(size_t) i].lastSample = 0.0;
            channels[(size_t) i].wasPosClip = false;
            channels[(size_t) i].wasNegClip = false;
            channels[(size_t) i].intermediate.assign ((size_t)(spacing + 1), 0.0);
            channels[(size_t) i].slew.assign         ((size_t)(2 * spacing + 1), 0.0);
        }
        rng = 0xCAFEBABEu;
    }

    int getLatencySamples() const noexcept { return spacing; }

    // 0 = bypass, 1 = full effect. Default 0.3 keeps musical mixes intact.
    void setDrive (float d) noexcept { drive = std::clamp (d, 0.0f, 1.0f); }

    void process (float* const* io, int numSamples) noexcept
    {
        if (drive < 1.0e-3f) return;

        const double ceiling    = 0.99;                      // ~ -0.087 dBFS
        const double noiseLevel = 0.99 - 0.14 * (double) drive;   // 0.99 → 0.85

        for (int n = 0; n < numSamples; ++n)
            for (int ch = 0; ch < nch; ++ch)
                io[ch][n] = (float) processSample ((double) io[ch][n],
                                                   channels[(size_t) ch],
                                                   noiseLevel, ceiling);
    }

private:
    struct ChannelState
    {
        double lastSample {0.0};
        bool   wasPosClip {false};
        bool   wasNegClip {false};
        std::vector<double> intermediate;
        std::vector<double> slew;
    };

    double processSample (double in, ChannelState& s, double noiseLevel, double ceiling) noexcept
    {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        const double rand01 = (double) rng / 4294967295.0;
        const double noise  = 1.0 - rand01 * (1.0 - noiseLevel);

        if (s.wasPosClip)
        {
            if (in < s.lastSample) s.lastSample = noiseLevel * noise + in * (1.0 - noise);
            else                   s.lastSample = ceiling;
        }
        s.wasPosClip = false;
        if (in > noiseLevel)
        {
            s.wasPosClip = true;
            in = noiseLevel * noise + s.lastSample * (1.0 - noise);
        }

        if (s.wasNegClip)
        {
            if (in > s.lastSample) s.lastSample = -noiseLevel * noise + in * (1.0 - noise);
            else                   s.lastSample = -ceiling;
        }
        s.wasNegClip = false;
        if (in < -noiseLevel)
        {
            s.wasNegClip = true;
            in = -noiseLevel * noise + s.lastSample * (1.0 - noise);
        }

        s.slew[(size_t)(2 * spacing)] = std::abs (s.lastSample - in);
        for (int i = 2 * spacing; i > 0; --i)
            s.slew[(size_t)(i - 1)] = s.slew[(size_t) i];

        s.intermediate[(size_t) spacing] = in;
        in = s.lastSample;
        for (int i = spacing; i > 0; --i)
            s.intermediate[(size_t)(i - 1)] = s.intermediate[(size_t) i];
        s.lastSample = s.intermediate[0];

        if (s.wasPosClip || s.wasNegClip)
        {
            for (int i = spacing; i > 0; --i)
                s.lastSample += s.intermediate[(size_t) i];
            s.lastSample /= (double) spacing;
        }

        double finalSlew = 0.0;
        for (int i = 0; i <= 2 * spacing; ++i)
            if (s.slew[(size_t) i] > finalSlew) finalSlew = s.slew[(size_t) i];

        const double postclip = ceiling / (1.0 + finalSlew * 1.3986013);
        if (in >  postclip) in =  postclip;
        if (in < -postclip) in = -postclip;
        return in;
    }

    double sr {48000.0};
    int    nch {2};
    int    spacing {1};
    float  drive {0.0f};
    std::array<ChannelState, 2> channels;
    std::uint32_t rng {0xCAFEBABEu};
};
} // namespace mkc::dsp
