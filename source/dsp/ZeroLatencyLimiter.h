// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Michael Curtis (Produced by mkc)
#pragma once

#include "DspSafety.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <cmath>

namespace mkc::dsp
{
// Zero-latency sample-peak ceiling limiter.
// Causal per-sample instant-attack clamp with a 60 ms exponential release
// envelope. Reports 0 samples of latency and adds 0 samples of delay.
//
// Guarantees |output| <= ceilingLinear at every sample for any input. It does
// NOT bound inter-sample (true) peaks; that is what TruePeakLimiter is for.
class ZeroLatencyLimiter
{
public:
    struct Params
    {
        float ceilingDb = -1.0f;
        float releaseMs = 60.0f;
    };

    void prepare (double sampleRate, int numChannels, int /*maxBlockSize*/)
    {
        sr  = sanitizeSampleRate (sampleRate);
        nch = std::clamp (numChannels, 1, 64);
        updateDerivedCoefficients();
        reset();
    }

    void reset() noexcept
    {
        envelope = 1.0f;
        resetStartupSafety();
    }

    void setParams (const Params& p) noexcept
    {
        params.ceilingDb = std::clamp (finiteOr (p.ceilingDb, -1.0f), -60.0f, 0.0f);
        params.releaseMs = std::clamp (finiteOr (p.releaseMs, 60.0f), 1.0f, 10000.0f);
        updateDerivedCoefficients();
    }

    int getLatencySamples() const noexcept { return 0; }

    // Returns peak gain reduction in dB across the block (positive = cut).
    float process (juce::AudioBuffer<float>& buffer) noexcept
    {
        const int n = buffer.getNumSamples();
        if (n == 0 || buffer.getNumChannels() < nch)
            return 0.0f;

        float minEnv = 1.0f;

        for (int i = 0; i < n; ++i)
        {
            float peak = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
            {
                float* data = buffer.getWritePointer (ch);
                data[i] = sanitizeAudioSample (data[i]);
                peak = std::max (peak, std::abs (data[i]));
            }

            const float releaseCandidate = relCoef * envelope + (1.0f - relCoef);
            const float reqGain = (peak > ceilingLinear) ? (ceilingLinear / peak) : 1.0f;
            envelope = std::min (reqGain, releaseCandidate);   // instant attack, exponential release

            for (int ch = 0; ch < nch; ++ch)
            {
                float* data = buffer.getWritePointer (ch);
                float y = data[i] * envelope;
                if (std::abs (y) > ceilingLinear)
                    y = std::copysign (ceilingLinear, y);      // float rounding guard
                data[i] = y;
            }

            if (envelope < minEnv)
                minEnv = envelope;
        }

        float maxGrDb = (minEnv < 1.0f)
            ? -20.0f * std::log10 (std::max (minEnv, 1.0e-6f))
            : 0.0f;

        const float startupGain = applyStartupSafetyTrim (buffer);
        if (startupGain < 1.0f)
        {
            const float grDb = -20.0f * std::log10 (std::max (startupGain, 1.0e-6f));
            if (grDb > maxGrDb)
                maxGrDb = grDb;
        }

        return maxGrDb;
    }

private:
    static float finiteOr (float value, float fallback) noexcept
    {
        return std::isfinite (value) ? value : fallback;
    }

    void updateDerivedCoefficients() noexcept
    {
        ceilingLinear = std::exp (0.11512925465f * params.ceilingDb);
        relCoef = (float) std::exp (-1.0 / (sr * (double) params.releaseMs * 1.0e-3));
    }

    // Same cold-start safety window as TruePeakLimiter: latch loud/quiet once
    // on the first block against ceiling - 6 dB, hold -2 dB for 0.5 s on a
    // loud start, then ramp back to unity over the final 5 ms.
    float applyStartupSafetyTrim (juce::AudioBuffer<float>& buffer) noexcept
    {
        const int n = buffer.getNumSamples();
        if (startupSafetySamplesRemaining <= 0)
            return 1.0f;

        const int count = std::min (n, startupSafetySamplesRemaining);

        if (! startupSafetyDecided)
        {
            float peak = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
                for (int i = 0; i < count; ++i)
                    peak = std::max (peak, std::abs (buffer.getSample (ch, i)));

            const float loudStartupThreshold = std::exp (0.11512925465f * (params.ceilingDb - 6.0f));
            startupSafetyActive  = (peak >= loudStartupThreshold);
            startupSafetyDecided = true;
        }

        if (! startupSafetyActive)
        {
            startupSafetySamplesRemaining -= count;
            return 1.0f;
        }

        constexpr float kStartupSafetyGain = 0.79432823472f; // -2 dB
        float minGain = 1.0f;
        for (int i = 0; i < count; ++i)
        {
            const int fromEnd = startupSafetySamplesRemaining - i;   // window samples left, incl. this one
            const float g = (fromEnd >= startupSafetyRampSamples)
                ? kStartupSafetyGain
                : 1.0f - (1.0f - kStartupSafetyGain)
                         * ((float) fromEnd / (float) startupSafetyRampSamples);
            for (int ch = 0; ch < nch; ++ch)
                buffer.getWritePointer (ch)[i] *= g;
            minGain = std::min (minGain, g);
        }

        startupSafetySamplesRemaining -= count;
        return minGain;
    }

    void resetStartupSafety() noexcept
    {
        startupSafetySamplesRemaining = std::max (1, (int) std::ceil (sr * 0.5));
        startupSafetyRampSamples      = std::max (1, (int) std::ceil (sr * 0.005));   // 5 ms tail ramp
        startupSafetyDecided          = false;
        startupSafetyActive           = false;
    }

    double sr  {48000.0};
    int    nch {2};
    Params params;
    float  ceilingLinear {0.8912509f};
    float  relCoef       {0.0f};
    float  envelope      {1.0f};
    int    startupSafetySamplesRemaining {0};
    int    startupSafetyRampSamples      {1};
    bool   startupSafetyDecided          {false};
    bool   startupSafetyActive           {false};
};
} // namespace mkc::dsp
