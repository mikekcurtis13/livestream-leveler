#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace mkc::dsp
{
// Bus-style soft compressor adapted from Airwindows ButterComp2 by Chris
// Johnson (MIT). The "butter" smoothness comes from three things:
//   1. Two interleaved control loops (A/B) updated on alternating samples,
//      averaged at the output — kills any single-sample edges.
//   2. Per-polarity detection: positive and negative excursions are tracked
//      independently, so asymmetric waveforms don't pump.
//   3. A dynamic divisor that slows the compressor's recovery when the recent
//      output was hot, which prevents the gain from chasing transients.
//
// Exposed as a single "Squeeze" parameter (0..1). The drive and compression
// curve always run at full strength so the character stays consistent; the
// knob blends the processed signal against the dry signal — low Squeeze =
// mostly dry, high Squeeze = mostly wet.
class ButterCompLoop
{
public:
    void prepare (double sampleRate, int numChannels)
    {
        sr           = sampleRate;
        nch          = numChannels;
        overallscale = sampleRate / 44100.0;
        for (auto& s : channels) s = ChannelState{};
        flip = false;
    }

    void reset()
    {
        for (auto& s : channels) s = ChannelState{};
        flip = false;
    }

    void setSqueeze (float v) noexcept { squeeze = std::clamp (v, 0.0f, 1.0f); }

    // Returns approximate average gain reduction in dB (positive = cut).
    float process (float* const* io, int numSamples) noexcept
    {
        if (squeeze < 1.0e-3f) return 0.0f;

        constexpr double fullDriveDb    = 14.0;
        constexpr double fullCompFactor = 0.012 / 135.0;

        const double inputGain  = std::pow (10.0, fullDriveDb / 20.0);
        const double compfactor = fullCompFactor;
        double       outputGain = (inputGain - 1.0) / 1.5 + 1.0;

        const double wet = (double) squeeze;
        const double dry = 1.0 - wet;

        double sumGr = 0.0;
        int    count = 0;

        for (int n = 0; n < numSamples; ++n)
        {
            for (int ch = 0; ch < nch; ++ch)
            {
                auto& s = channels[(size_t) ch];

                const double drySample = (double) io[ch][n];
                double       x         = drySample * inputGain;

                double divisor = compfactor / (1.0 + std::fabs (s.lastOutput));
                divisor /= overallscale;
                const double remainder = divisor;
                divisor = 1.0 - divisor;

                double inputPos = x + 1.0;
                if (inputPos < 0.0) inputPos = 0.0;
                double outputPos = inputPos * 0.5;
                if (outputPos > 1.0) outputPos = 1.0;
                inputPos *= inputPos;
                s.targetPos = s.targetPos * divisor + inputPos * remainder;
                const double calcPos = std::pow (1.0 / std::max (s.targetPos, 1.0e-12), 2.0);

                double inputNeg = -x + 1.0;
                if (inputNeg < 0.0) inputNeg = 0.0;
                double outputNeg = inputNeg * 0.5;
                if (outputNeg > 1.0) outputNeg = 1.0;
                inputNeg *= inputNeg;
                s.targetNeg = s.targetNeg * divisor + inputNeg * remainder;
                const double calcNeg = std::pow (1.0 / std::max (s.targetNeg, 1.0e-12), 2.0);

                if (x > 0.0)
                {
                    if (flip) s.controlAPos = s.controlAPos * divisor + calcPos * remainder;
                    else      s.controlBPos = s.controlBPos * divisor + calcPos * remainder;
                }
                else
                {
                    if (flip) s.controlANeg = s.controlANeg * divisor + calcNeg * remainder;
                    else      s.controlBNeg = s.controlBNeg * divisor + calcNeg * remainder;
                }

                const double totalMult = flip
                    ? (s.controlAPos * outputPos + s.controlANeg * outputNeg)
                    : (s.controlBPos * outputPos + s.controlBNeg * outputNeg);

                x *= totalMult;
                x /= outputGain;

                s.lastOutput = x;

                const double output = x * wet + drySample * dry;
                io[ch][n] = (float) output;

                if (std::abs (drySample) > 1.0e-6)
                {
                    const double netGain = std::abs (output / drySample);
                    if (netGain < 1.0 - 1.0e-3)
                    {
                        sumGr += -20.0 * std::log10 (std::max (netGain, 1.0e-6));
                        ++count;
                    }
                }
            }
            flip = !flip;
        }

        return count > 0 ? (float) (sumGr / count) : 0.0f;
    }

private:
    struct ChannelState
    {
        double targetPos   = 1.0;
        double targetNeg   = 1.0;
        double controlAPos = 1.0;
        double controlBPos = 1.0;
        double controlANeg = 1.0;
        double controlBNeg = 1.0;
        double lastOutput  = 0.0;
    };

    double sr           {48000.0};
    int    nch          {2};
    double overallscale {1.0};
    float  squeeze      {0.0f};
    bool   flip         {false};
    std::array<ChannelState, 2> channels;
};
} // namespace mkc::dsp
