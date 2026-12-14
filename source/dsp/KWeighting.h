// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Michael Curtis (Produced by mkc)
#pragma once

#include "DspSafety.h"

#include <array>
#include <algorithm>
#include <cmath>
#include <vector>

namespace mkc::dsp
{
// Two-stage K-weighting filter per ITU-R BS.1770-4.
// Coefficients are derived per sample-rate from the analog prototype using the
// bilinear transform with prewarping at the listed corner frequencies.
class KWeighting
{
public:
    void prepare (double sampleRate, int numChannels)
    {
        const double sr = sanitizeSampleRate (sampleRate);
        designStage1 (sr);
        designStage2 (sr);
        channels.assign ((size_t) std::clamp (numChannels, 0, 64), ChannelState{});
    }

    void reset()
    {
        for (auto& c : channels)
            c = {};
    }

    inline float processSample (int ch, float xf) noexcept
    {
        if (ch < 0 || ch >= (int) channels.size())
            return 0.0f;

        // Recurse in double. Stage 2's high-pass poles sit ~1e-4 from z=1 at
        // 352.8/384 kHz, where float coefficients and float state perturb the
        // pole position by tens of percent (up to ~0.29 dB at 20 Hz vs BS.1770).
        // Double coefficients + double state cost nothing measurable next to the
        // rest of the chain and keep every LUFS meter on the reference curve.
        const double x = (double) sanitizeAudioSample (xf);

        auto& s = channels[(size_t) ch];

        const double y1 = s1.b0 * x + s1.b1 * s.x1_1 + s1.b2 * s.x1_2
                        - s1.a1 * s.y1_1 - s1.a2 * s.y1_2;
        s.x1_2 = s.x1_1; s.x1_1 = x;
        s.y1_2 = s.y1_1; s.y1_1 = y1;

        const double y2 = s2.b0 * y1 + s2.b1 * s.x2_1 + s2.b2 * s.x2_2
                        - s2.a1 * s.y2_1 - s2.a2 * s.y2_2;
        s.x2_2 = s.x2_1; s.x2_1 = y1;
        s.y2_2 = s.y2_1; s.y2_1 = y2;

        return (float) y2;
    }

private:
    struct Coefs { double b0 {1}, b1 {0}, b2 {0}, a1 {0}, a2 {0}; };
    struct ChannelState
    {
        double x1_1 {0}, x1_2 {0}, y1_1 {0}, y1_2 {0};
        double x2_1 {0}, x2_2 {0}, y2_1 {0}, y2_2 {0};
    };

    Coefs s1, s2;
    std::vector<ChannelState> channels;

    void designStage1 (double fs)
    {
        // High-shelf @ 1681.974450955533 Hz, +3.999843853973347 dB, Q=0.7071752369554196
        constexpr double f0 = 1681.974450955533;
        constexpr double G  = 3.999843853973347;
        constexpr double Q  = 0.7071752369554196;
        const double K  = std::tan (M_PI * f0 / fs);
        const double Vh = std::pow (10.0, G / 20.0);
        const double Vb = std::pow (Vh, 0.499666774155);
        const double a0 = 1.0 + K / Q + K * K;
        s1.b0 = (Vh + Vb * K / Q + K * K) / a0;
        s1.b1 = (2.0 * (K * K - Vh)) / a0;
        s1.b2 = (Vh - Vb * K / Q + K * K) / a0;
        s1.a1 = (2.0 * (K * K - 1.0)) / a0;
        s1.a2 = (1.0 - K / Q + K * K) / a0;
    }

    void designStage2 (double fs)
    {
        // High-pass @ 38.13547087602444 Hz, Q=0.5003270373238773
        constexpr double f0 = 38.13547087602444;
        constexpr double Q  = 0.5003270373238773;
        const double K  = std::tan (M_PI * f0 / fs);
        const double a0 = 1.0 + K / Q + K * K;
        s2.b0 = 1.0 / a0;
        s2.b1 = -2.0 / a0;
        s2.b2 = 1.0 / a0;
        s2.a1 = (2.0 * (K * K - 1.0)) / a0;
        s2.a2 = (1.0 - K / Q + K * K) / a0;
    }
};
} // namespace mkc::dsp
