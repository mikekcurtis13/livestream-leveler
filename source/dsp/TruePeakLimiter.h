#pragma once

#include "DspSafety.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace mkc::dsp
{
// True-peak limiter with 4× linear-phase oversampled detection.
// Detection and gain application happen in the oversampled domain so that
// inter-sample peaks (per ITU-R BS.1770-4 Annex 2) are respected.
//
// Total reported latency = oversampler latency + lookahead.
class TruePeakLimiter
{
public:
    struct Params
    {
        float ceilingDb   = -1.0f;
        float releaseMs   = 60.0f;
        float lookaheadMs = 1.0f;
    };

    void prepare (double sampleRate, int numChannels, int maxBlockSize)
    {
        sr  = sanitizeSampleRate (sampleRate);
        nch = std::clamp (numChannels, 1, 64);

        os = std::make_unique<juce::dsp::Oversampling<float>>(
                 (size_t) nch,
                 2u,   // 2^2 = 4× oversampling
                 juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple,
                 true,
                 true);

        os->initProcessing ((size_t) std::max (1, maxBlockSize));
        os->reset();

        osFactor = 4;
        configureLookaheadState();
        updateReleaseCoef();
    }

    void reset()
    {
        if (os) os->reset();
        osDelay.clear();
        delayWritePos = 0;
        std::fill (reqGainBuffer.begin(), reqGainBuffer.end(), 1.0f);
        gainWritePos = 0;
        currentMinReqGain = 1.0f;
        currentMinReqGainPos = 0;
        envelope = 1.0f;
    }

    void setParams (const Params& p)
    {
        params.ceilingDb   = std::clamp (finiteOr (p.ceilingDb,   -1.0f), -60.0f, 0.0f);
        params.releaseMs   = std::clamp (finiteOr (p.releaseMs,   60.0f),   1.0f, 10000.0f);
        params.lookaheadMs = std::clamp (finiteOr (p.lookaheadMs,  1.0f),   0.1f, 10.0f);

        if (os != nullptr && computeLookaheadOsSamples() != lookaheadOsSamples)
            configureLookaheadState();

        updateReleaseCoef();
    }

    int getLatencySamples() const noexcept { return baseLatency; }

    // Returns peak gain reduction in dB across the block (positive = cut).
    float process (juce::AudioBuffer<float>& buffer) noexcept
    {
        const int n = buffer.getNumSamples();
        if (n == 0 || os == nullptr || buffer.getNumChannels() != nch) return 0.0f;

        sanitizeBuffer (buffer);

        juce::dsp::AudioBlock<float> bbBlock (buffer);
        auto osBlock = os->processSamplesUp (bbBlock);

        const int   osN     = (int) osBlock.getNumSamples();
        // Safety margin for downsample filter ripple. The 4× equiripple
        // half-band FIR has small passband overshoot (~0.05–0.1 dB) that
        // can let discrete-sample peaks at the project rate land slightly
        // above the ISP-domain clamp. Internal ceiling sits 0.1 dB below
        // the user-set value so post-downsample peaks land at the ceiling
        // (or below) on actual renders. Empirical: Reaper renders at
        // user ceiling −1.0 dBTP previously read −0.9 dBFS; with this
        // margin they read ~−1.0 dBFS.
        constexpr float kCeilingSafetyMarginDb = 0.1f;
        const float ceiling = std::exp (0.11512925465f
                                        * (params.ceilingDb - kCeilingSafetyMarginDb));
        float       maxGrDb = 0.0f;

        for (int i = 0; i < osN; ++i)
        {
            float peak = 0.0f;
            for (int ch = 0; ch < nch; ++ch)
                peak = std::max (peak, std::abs (osBlock.getSample (ch, i)));

            const float reqGain = (peak > ceiling) ? (ceiling / peak) : 1.0f;

            const int writePos = gainWritePos;
            reqGainBuffer[(size_t) writePos] = reqGain;

            if (reqGain <= currentMinReqGain)
            {
                currentMinReqGain = reqGain;
                currentMinReqGainPos = writePos;
            }
            else if (writePos == currentMinReqGainPos)
            {
                currentMinReqGain = 1.0f;
                currentMinReqGainPos = 0;

                for (int pos = 0; pos <= lookaheadOsSamples; ++pos)
                {
                    const float g = reqGainBuffer[(size_t) pos];
                    if (g < currentMinReqGain)
                    {
                        currentMinReqGain = g;
                        currentMinReqGainPos = pos;
                    }
                }
            }

            const float minReq = currentMinReqGain;

            if (minReq < envelope) envelope = minReq;
            else                   envelope = relCoef * envelope + (1.0f - relCoef) * minReq;

            const int readPos = (delayWritePos + 1) % (lookaheadOsSamples + 1);
            for (int ch = 0; ch < nch; ++ch)
            {
                float* d = osDelay.getWritePointer (ch);
                const float delayed = d[readPos];
                d[delayWritePos] = osBlock.getSample (ch, i);
                osBlock.setSample (ch, i, delayed * envelope);
            }

            delayWritePos = (delayWritePos + 1) % (lookaheadOsSamples + 1);
            gainWritePos  = (gainWritePos  + 1) % (lookaheadOsSamples + 1);

            if (envelope < 1.0f)
            {
                const float grDb = -20.0f * std::log10 (std::max (envelope, 1.0e-6f));
                if (grDb > maxGrDb) maxGrDb = grDb;
            }
        }

        os->processSamplesDown (bbBlock);
        return maxGrDb;
    }

private:
    static float finiteOr (float value, float fallback) noexcept
    {
        return std::isfinite (value) ? value : fallback;
    }

    double getOversampledRate() const noexcept
    {
        return sr * (double) osFactor;
    }

    int computeLookaheadOsSamples() const noexcept
    {
        return std::max (1, (int) std::ceil (getOversampledRate() * params.lookaheadMs * 1.0e-3));
    }

    void updateReleaseCoef() noexcept
    {
        const double osRate = getOversampledRate();
        relCoef = (float) std::exp (-1.0 / (osRate * params.releaseMs * 1.0e-3));
    }

    void configureLookaheadState()
    {
        const int osLookahead = computeLookaheadOsSamples();
        lookaheadOsSamples = osLookahead;

        osDelay.setSize (nch, osLookahead + 1);
        osDelay.clear();
        delayWritePos = 0;

        reqGainBuffer.assign ((size_t) (osLookahead + 1), 1.0f);
        gainWritePos = 0;
        currentMinReqGain = 1.0f;
        currentMinReqGainPos = 0;

        envelope = 1.0f;
        baseLatency = ((os != nullptr) ? (int) std::ceil (os->getLatencyInSamples()) : 0)
                    + (osLookahead / osFactor);
    }

    static void sanitizeBuffer (juce::AudioBuffer<float>& buffer) noexcept
    {
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        {
            float* samples = buffer.getWritePointer (ch);
            for (int n = 0; n < buffer.getNumSamples(); ++n)
                samples[n] = sanitizeAudioSample (samples[n]);
        }
    }

    double sr {48000.0};
    int    nch {2};
    int    osFactor {4};
    int    lookaheadOsSamples {0};
    int    delayWritePos {0};
    int    gainWritePos {0};
    int    currentMinReqGainPos {0};
    int    baseLatency {0};

    Params params;
    std::unique_ptr<juce::dsp::Oversampling<float>> os;
    juce::AudioBuffer<float> osDelay;
    std::vector<float>       reqGainBuffer;

    float envelope {1.0f};
    float currentMinReqGain {1.0f};
    float relCoef  {0};
};
} // namespace mkc::dsp
