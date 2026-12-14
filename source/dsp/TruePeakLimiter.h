// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Michael Curtis (Produced by mkc)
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

    static constexpr float kMinLookaheadMs = 0.1f;
    static constexpr float kMaxLookaheadMs = 10.0f;

    void prepare (double sampleRate, int numChannels, int maxBlockSize)
    {
        sr  = sanitizeSampleRate (sampleRate);
        nch = std::clamp (numChannels, 1, 64);

        preparedBlockSize = std::max (1, maxBlockSize);

        os = std::make_unique<juce::dsp::Oversampling<float>>(
                 (size_t) nch,
                 2u,   // 2^2 = 4× oversampling
                 juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple,
                 true,
                 true);

        os->initProcessing ((size_t) preparedBlockSize);
        os->reset();

        // Detector-only, but keep maximum quality: the standard FIR saves
        // just 13 samples of latency at 48 k and under-reads ISP by ~0.13 dB
        // against a maximum-quality meter, which eats half the post margin.
        postOs = std::make_unique<juce::dsp::Oversampling<float>>(
                     (size_t) nch,
                     2u,
                     juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple,
                     true,
                     true);
        postOs->initProcessing ((size_t) preparedBlockSize);
        postOs->reset();
        postScratch.setSize (nch, preparedBlockSize);
        postScratch.clear();

        osFactor = 4;
        configurePostStage();
        reserveLookaheadCapacity();
        configureLookaheadState();
        resetStartupSafety();
        updateReleaseCoef();
    }

    void reset()
    {
        if (os) os->reset();
        if (postOs) postOs->reset();
        postScratch.clear();
        osDelay.clear();
        delayWritePos = 0;
        std::fill (reqGainBuffer.begin(), reqGainBuffer.end(), 1.0f);
        gainWritePos = 0;
        currentMinReqGain = 1.0f;
        currentMinReqGainPos = 0;
        std::fill (smoothBuf1.begin(), smoothBuf1.end(), 1.0f);
        std::fill (smoothBuf2.begin(), smoothBuf2.end(), 1.0f);
        smoothSum1 = smoothSum2 = (double) smoothLen;
        smoothPos1 = smoothPos2 = 0;
        envelope = 1.0f;
        resetPostStageState();
        resetStartupSafety();
    }

    void setParams (const Params& p)
    {
        params.ceilingDb   = std::clamp (finiteOr (p.ceilingDb,   -1.0f), -60.0f, 0.0f);
        params.releaseMs   = std::clamp (finiteOr (p.releaseMs,   60.0f),   1.0f, 10000.0f);
        params.lookaheadMs = std::clamp (finiteOr (p.lookaheadMs,  1.0f),
                                         kMinLookaheadMs, kMaxLookaheadMs);

        // Storage is sized for kMaxLookaheadMs in prepare(), so this resize
        // never allocates and is safe from the audio thread.
        if (os != nullptr && computeLookaheadOsSamples() != lookaheadOsSamples)
            configureLookaheadState();

        updateReleaseCoef();
    }

    int getLatencySamples() const noexcept { return baseLatency; }

   #if STREAM_LEVELER_PROCESSOR_TEST
    const float* getLookaheadStorageForTest() const noexcept { return reqGainBuffer.data(); }
    const float* getLookaheadDelayStorageForTest() const noexcept { return osDelay.getReadPointer (0); }
   #endif

    // Returns peak gain reduction in dB across the block (positive = cut).
    float process (juce::AudioBuffer<float>& buffer) noexcept
    {
        const int n = buffer.getNumSamples();
        if (n == 0 || os == nullptr || buffer.getNumChannels() < nch) return 0.0f;

        if (preparedBlockSize > 0 && n > preparedBlockSize)
        {
            float peakGr = 0.0f;
            for (int offset = 0; offset < n; offset += preparedBlockSize)
            {
                const int todo = std::min (preparedBlockSize, n - offset);
                juce::AudioBuffer<float> slice (buffer.getArrayOfWritePointers(), nch, offset, todo);
                peakGr = std::max (peakGr, process (slice));
            }
            return peakGr;
        }

        // Oversampler is prepared for nch. Extra host channels used to
        // fail an exact-channel equality check and no-op the brickwall,
        // so AGC boost could hit the encoder unlimited. Wrap the first nch.
        juce::AudioBuffer<float> work (buffer.getArrayOfWritePointers(), nch, n);

        sanitizeBuffer (work);

        juce::dsp::AudioBlock<float> bbBlock (work);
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
        float       minEnv  = 1.0f;   // smallest gain envelope across the block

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

            // Attack smoothing (v0.9.1): two cascaded boxcars over the
            // running-min control, each ~half the lookahead. A raw min
            // control is a rectangular step — step gain is broadband
            // amplitude modulation, the classic lookahead-limiter "tick"
            // of sideband splatter around the program at the grab. The
            // cascade turns it into a triangular ramp with a continuous
            // derivative. The ceiling guarantee is preserved EXACTLY:
            // every term feeding the cascade at output time i is a min
            // over a window that still contains input sample i−L (total
            // cascade span 2·(L/2)−2 ≤ L), so each term — and therefore
            // the average — is ≤ the gain that sample requires, and full
            // depth lands exactly when the delayed peak plays. Release
            // behavior is unchanged: the 60 ms one-pole below acts on the
            // smoothed control, which only makes the release onset softer.
            smoothSum1 += (double) minReq - (double) smoothBuf1[(size_t) smoothPos1];
            smoothBuf1[(size_t) smoothPos1] = minReq;
            if (++smoothPos1 >= smoothLen)
            {
                smoothPos1 = 0;
                // Exact re-sum once per wrap: kills accumulator drift over
                // unbounded run time for amortized O(1) cost.
                smoothSum1 = 0.0;
                for (int k = 0; k < smoothLen; ++k)
                    smoothSum1 += (double) smoothBuf1[(size_t) k];
            }
            const float stage1 = (float) (smoothSum1 / (double) smoothLen);

            smoothSum2 += (double) stage1 - (double) smoothBuf2[(size_t) smoothPos2];
            smoothBuf2[(size_t) smoothPos2] = stage1;
            if (++smoothPos2 >= smoothLen)
            {
                smoothPos2 = 0;
                smoothSum2 = 0.0;
                for (int k = 0; k < smoothLen; ++k)
                    smoothSum2 += (double) smoothBuf2[(size_t) k];
            }
            const float ctrl = std::min (1.0f, (float) (smoothSum2 / (double) smoothLen));

            if (ctrl < envelope) envelope = ctrl;
            else                 envelope = relCoef * envelope + (1.0f - relCoef) * ctrl;

            int readPos = delayWritePos + 1;
            if (readPos > lookaheadOsSamples) readPos = 0;
            for (int ch = 0; ch < nch; ++ch)
            {
                float* d = osDelay.getWritePointer (ch);
                const float delayed = d[readPos];
                d[delayWritePos] = osBlock.getSample (ch, i);
                osBlock.setSample (ch, i, delayed * envelope);
            }

            // Ring wraps are all +1 with a fixed modulus — a compare-and-reset
            // is bit-identical to `% (lookaheadOsSamples + 1)` here (both indices
            // stay in [0, lookaheadOsSamples]) and avoids an integer divide per
            // oversampled sample.
            if (++delayWritePos > lookaheadOsSamples) delayWritePos = 0;
            if (++gainWritePos  > lookaheadOsSamples) gainWritePos  = 0;

            if (envelope < minEnv) minEnv = envelope;
        }

        // -20·log10 is monotonic decreasing, so the block's peak gain reduction
        // is the single conversion of the smallest envelope — one log10 for the
        // whole block instead of one per oversampled sample, bit-identical result.
        float maxGrDb = (minEnv < 1.0f) ? -20.0f * std::log10 (std::max (minEnv, 1.0e-6f))
                                        : 0.0f;

        os->processSamplesDown (bbBlock);
        const float postGain = applyPostDownsampleStage (work);
        if (postGain < 1.0f)
        {
            const float grDb = -20.0f * std::log10 (std::max (postGain, 1.0e-6f));
            if (grDb > maxGrDb) maxGrDb = grDb;
        }

        const float startupGain = applyStartupSafetyTrim (work);
        if (startupGain < 1.0f)
        {
            const float grDb = -20.0f * std::log10 (std::max (startupGain, 1.0e-6f));
            if (grDb > maxGrDb) maxGrDb = grDb;
        }

        return maxGrDb;
    }

private:
    float applyStartupSafetyTrim (juce::AudioBuffer<float>& buffer) noexcept
    {
        const int n = buffer.getNumSamples();
        if (startupSafetySamplesRemaining <= 0)
            return 1.0f;

        const int count = std::min (n, startupSafetySamplesRemaining);

        // Latch the loud/quiet decision ONCE for the whole 0.5 s window. Deciding
        // per block let program hovering around ceiling-6 dB toggle the 2 dB trim
        // on and off at block rate — the exact broadband amplitude modulation the
        // main gain path's attack-smoothing cascade exists to prevent.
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
            // Quiet cold start — no cushion needed; just drain the window.
            startupSafetySamplesRemaining -= count;
            return 1.0f;
        }

        // Loud cold start: the first oversampled block starts from silence, so
        // step-like transients can reconstruct above the steady-state post meter.
        // Hold -2 dB through the risky window, then ramp smoothly back to unity
        // over the final startupSafetyRampSamples so the trim RELEASES without an
        // instantaneous +2 dB step mid-program when the window expires.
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
        return minGain;   // deepest trim in the block, for the GR meter
    }

    // Second brickwall at the project rate. The main loop bounds every
    // OVERSAMPLED sample to the ceiling, but the decimation FIR that
    // follows is a linear-phase lowpass, and a lowpass can overshoot a
    // bounded input by up to its L1 norm (Gibbs) wherever the gain
    // envelope moves fast — measured up to +1.3 dB over the ceiling on a
    // hot band entrance, i.e. above 0 dBFS at a −1 dBTP setting.
    //
    // The previous version measured the re-upsampled ISP of the block and
    // applied one gain to the whole block. postOs is a stateful FIR with
    // ~40 samples of group delay, so at 32/64/128-sample buffers most of
    // what it measured belonged to the PREVIOUS block, and the trim landed
    // on the wrong samples. This stage delays the audio by that group
    // delay (calibrated by impulse in configurePostStage — the identity
    // tap of a half-band cascade lands exactly at the latency) plus a short
    // lookahead, then runs the same running-min → two-boxcar → release
    // structure as the main loop, per sample, at the base rate. Same
    // guarantee argument: with W = 2S + 2 and audio delay
    // D = ceil(Lu/4) + 2S − 1, every requirement within ±½ sample of the
    // delayed sample sits inside the intersection of the averaged
    // windows, so ctrl ≤ that requirement and full depth lands on the
    // peak. Block size no longer enters.
    //
    // NOTE: gating the upsample on a sub-ceiling block peak was tried for
    // a ~36% limiter speedup and rejected — postOs is stateful, so a gap
    // in its history makes the next loud block reconstruct through a
    // filter transient. The pass stays exact and unconditional.
    float applyPostDownsampleStage (juce::AudioBuffer<float>& buffer) noexcept
    {
        if (postOs == nullptr || postScratch.getNumChannels() != nch
            || postDelay.getNumChannels() != nch || postReqBuffer.empty())
            return 1.0f;

        const int n = buffer.getNumSamples();
        if (n <= 0 || postScratch.getNumSamples() < n)
            return 1.0f;

        for (int ch = 0; ch < nch; ++ch)
            postScratch.copyFrom (ch, 0, buffer, ch, 0, n);

        juce::dsp::AudioBlock<float> scratchBlock (postScratch);
        auto activeBlock = scratchBlock.getSubBlock (0, (size_t) n);
        auto osBlock = postOs->processSamplesUp (activeBlock);
        const int osN = (int) osBlock.getNumSamples();

        // Small margin for the residual this stage's own (slow) gain motion
        // can add on re-reconstruction; the main loop already carries 0.1.
        constexpr float kPostSafetyMarginDb = 0.25f;
        const float ceiling = std::exp (0.11512925465f
                                        * (params.ceilingDb - kPostSafetyMarginDb));
        float minEnv = 1.0f;

        for (int i = 0; i < n; ++i)
        {
            // Requirement for base index i: the four OS points that
            // reconstruct around it (identity tap + three interpolants).
            float peak = 0.0f;
            const int osBase = i * osFactor;
            for (int k = 0; k < osFactor; ++k)
            {
                const int idx = osBase + k;
                if (idx >= osN) break;
                for (int ch = 0; ch < nch; ++ch)
                    peak = std::max (peak, std::abs (osBlock.getSample (ch, idx)));
            }
            const float reqGain = (peak > ceiling) ? (ceiling / peak) : 1.0f;

            // Running min over the lookahead window (same expiry scheme as
            // the main loop).
            const int writePos = postReqWritePos;
            postReqBuffer[(size_t) writePos] = reqGain;
            if (reqGain <= postMinReq)
            {
                postMinReq = reqGain;
                postMinReqPos = writePos;
            }
            else if (writePos == postMinReqPos)
            {
                postMinReq = 1.0f;
                postMinReqPos = 0;
                for (int pos = 0; pos < (int) postReqBuffer.size(); ++pos)
                {
                    const float g = postReqBuffer[(size_t) pos];
                    if (g < postMinReq)
                    {
                        postMinReq = g;
                        postMinReqPos = pos;
                    }
                }
            }
            if (++postReqWritePos >= (int) postReqBuffer.size()) postReqWritePos = 0;

            // Two cascaded boxcars → continuous-slope control.
            postSum1 += (double) postMinReq - (double) postSmooth1[(size_t) postPos1];
            postSmooth1[(size_t) postPos1] = postMinReq;
            if (++postPos1 >= postSmoothLen)
            {
                postPos1 = 0;
                postSum1 = 0.0;
                for (int k = 0; k < postSmoothLen; ++k) postSum1 += (double) postSmooth1[(size_t) k];
            }
            const float stage1 = (float) (postSum1 / (double) postSmoothLen);

            postSum2 += (double) stage1 - (double) postSmooth2[(size_t) postPos2];
            postSmooth2[(size_t) postPos2] = stage1;
            if (++postPos2 >= postSmoothLen)
            {
                postPos2 = 0;
                postSum2 = 0.0;
                for (int k = 0; k < postSmoothLen; ++k) postSum2 += (double) postSmooth2[(size_t) k];
            }
            const float ctrl = std::min (1.0f, (float) (postSum2 / (double) postSmoothLen));

            if (ctrl < postEnvelope) postEnvelope = ctrl;
            else                     postEnvelope = postRelCoef * postEnvelope + (1.0f - postRelCoef) * ctrl;

            // Delayed audio × envelope.
            int readPos = postDelayWritePos + 1;
            if (readPos > postAudioDelay) readPos = 0;
            for (int ch = 0; ch < nch; ++ch)
            {
                float* d = postDelay.getWritePointer (ch);
                const float delayed = d[readPos];
                d[postDelayWritePos] = buffer.getSample (ch, i);
                buffer.setSample (ch, i, delayed * postEnvelope);
            }
            if (++postDelayWritePos > postAudioDelay) postDelayWritePos = 0;

            if (postEnvelope < minEnv) minEnv = postEnvelope;
        }

        return minEnv;
    }

    // Calibrate postOs's up-path group delay and size the post-stage
    // rings. Runs in prepare() only (allocates). The half-band cascade
    // passes the input through its centre taps unchanged, so an impulse's
    // argmax in the oversampled output IS the latency, in OS samples.
    void configurePostStage()
    {
        postUpLatencyOs = 0;
        if (postOs != nullptr && postScratch.getNumChannels() >= 1 && postScratch.getNumSamples() >= 1)
        {
            postOs->reset();
            const int probeBlock = std::max (1, std::min (postScratch.getNumSamples(), 64));
            const int probeOsSamples = 4096;   // ≫ any plausible FIR latency
            int   bestIdx = 0;
            float best    = 0.0f;
            int   base    = 0;
            bool  impulseSent = false;
            while (base < probeOsSamples)
            {
                postScratch.clear();
                if (! impulseSent)
                {
                    postScratch.setSample (0, 0, 1.0f);
                    impulseSent = true;
                }
                juce::dsp::AudioBlock<float> blk (postScratch);
                auto up = postOs->processSamplesUp (blk.getSubBlock (0, (size_t) probeBlock));
                for (int i = 0; i < (int) up.getNumSamples(); ++i)
                {
                    const float v = std::abs (up.getSample (0, i));
                    if (v > best) { best = v; bestIdx = base + i; }
                }
                base += probeBlock * osFactor;
            }
            postOs->reset();
            postScratch.clear();
            // A real identity tap reads ~1.0; anything else means the
            // oversampler isn't what we think it is — fall back to no
            // extra delay (the stage still bounds, just less precisely).
            if (best > 0.5f)
                postUpLatencyOs = bestIdx;
        }

        // ~0.25 ms smoothing per boxcar; lookahead and delay follow from it
        // (see the guarantee note on applyPostDownsampleStage).
        postSmoothLen  = std::max (1, (int) std::lround (sr * 0.00025));
        const int lookahead = 2 * postSmoothLen + 2;
        postAudioDelay = (postUpLatencyOs + osFactor - 1) / osFactor + 2 * postSmoothLen - 1;

        postDelay.setSize (nch, postAudioDelay + 1);
        postReqBuffer.assign ((size_t) (lookahead + 1), 1.0f);
        postSmooth1.assign ((size_t) postSmoothLen, 1.0f);
        postSmooth2.assign ((size_t) postSmoothLen, 1.0f);
        resetPostStageState();
    }

    void resetPostStageState() noexcept
    {
        postDelay.clear();
        postDelayWritePos = 0;
        std::fill (postReqBuffer.begin(), postReqBuffer.end(), 1.0f);
        postReqWritePos = 0;
        postMinReq      = 1.0f;
        postMinReqPos   = 0;
        std::fill (postSmooth1.begin(), postSmooth1.end(), 1.0f);
        std::fill (postSmooth2.begin(), postSmooth2.end(), 1.0f);
        postSum1 = postSum2 = (double) postSmoothLen;
        postPos1 = postPos2 = 0;
        postEnvelope = 1.0f;
    }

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
        return lookaheadOsSamplesFor (params.lookaheadMs);
    }

    int lookaheadOsSamplesFor (float lookaheadMs) const noexcept
    {
        const int raw = std::max (1, (int) std::ceil (getOversampledRate() * lookaheadMs * 1.0e-3));
        // Round up to a whole number of base-rate samples so the actual wet
        // delay (osLookahead os-samples), the dry-delay line, and the reported
        // latency (baseLatency = osLookahead / osFactor) are all exactly equal.
        // Otherwise the integer division truncates and the wet path lands
        // 0.25-0.5 sample late vs the latency-matched dry copy at 44.1 kHz-family
        // rates — a sub-sample HF comb on the bypass crossfade and a permanent
        // fractional-sample PDC error. Returned value is what both
        // configureLookaheadState() and setParams() compare against, so the
        // reconfigure test stays stable.
        return ((raw + osFactor - 1) / osFactor) * osFactor;
    }

    int computeStartupSafetySamples() const noexcept
    {
        return std::max (1, (int) std::ceil (sr * 0.5));
    }

    void resetStartupSafety() noexcept
    {
        startupSafetySamplesRemaining = computeStartupSafetySamples();
        startupSafetyRampSamples      = std::max (1, (int) std::ceil (sr * 0.005));   // 5 ms tail ramp
        startupSafetyDecided          = false;
        startupSafetyActive           = false;
    }

    void updateReleaseCoef() noexcept
    {
        const double osRate = getOversampledRate();
        relCoef     = (float) std::exp (-1.0 / (osRate * params.releaseMs * 1.0e-3));
        postRelCoef = (float) std::exp (-1.0 / (sr     * params.releaseMs * 1.0e-3));
    }

    // Allocates every lookahead-sized buffer at its kMaxLookaheadMs size.
    // configureLookaheadState() then only shrinks/grows within capacity.
    void reserveLookaheadCapacity()
    {
        const int maxOsLookahead = lookaheadOsSamplesFor (kMaxLookaheadMs);
        osDelay.setSize (nch, maxOsLookahead + 1);
        reqGainBuffer.reserve ((size_t) (maxOsLookahead + 1));
        smoothBuf1.reserve ((size_t) std::max (1, maxOsLookahead / 2));
        smoothBuf2.reserve ((size_t) std::max (1, maxOsLookahead / 2));
    }

    void configureLookaheadState()
    {
        const int osLookahead = computeLookaheadOsSamples();
        lookaheadOsSamples = osLookahead;

        osDelay.setSize (nch, osLookahead + 1, false, false, true);
        osDelay.clear();
        delayWritePos = 0;

        reqGainBuffer.assign ((size_t) (osLookahead + 1), 1.0f);
        gainWritePos = 0;
        currentMinReqGain = 1.0f;
        currentMinReqGainPos = 0;

        // Attack-smoothing cascade: each stage half the lookahead so the
        // total span stays within it (see the guarantee note in process()).
        smoothLen = std::max (1, osLookahead / 2);
        smoothBuf1.assign ((size_t) smoothLen, 1.0f);
        smoothBuf2.assign ((size_t) smoothLen, 1.0f);
        smoothSum1 = smoothSum2 = (double) smoothLen;
        smoothPos1 = smoothPos2 = 0;

        envelope = 1.0f;
        baseLatency = ((os != nullptr) ? (int) std::ceil (os->getLatencyInSamples()) : 0)
                    + (osLookahead / osFactor)
                    + postAudioDelay;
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
    int    preparedBlockSize {0};
    int    startupSafetySamplesRemaining {0};
    int    startupSafetyRampSamples {1};    // ~5 ms tail ramp back to unity
    bool   startupSafetyDecided {false};    // loud/quiet latched once per window
    bool   startupSafetyActive  {false};

    Params params;
    std::unique_ptr<juce::dsp::Oversampling<float>> os;
    std::unique_ptr<juce::dsp::Oversampling<float>> postOs;
    juce::AudioBuffer<float> osDelay;
    juce::AudioBuffer<float> postScratch;
    std::vector<float>       reqGainBuffer;

    // Attack-smoothing cascade state (see process()).
    std::vector<float> smoothBuf1, smoothBuf2;
    double smoothSum1 {0.0}, smoothSum2 {0.0};
    int    smoothPos1 {0},   smoothPos2 {0};
    int    smoothLen  {1};

    float envelope {1.0f};
    float currentMinReqGain {1.0f};
    float relCoef  {0};

    // Post-downsample stage (see applyPostDownsampleStage).
    int    postUpLatencyOs {0};      // postOs up-path group delay, OS samples
    int    postAudioDelay  {0};      // base-rate audio delay, samples
    int    postSmoothLen   {1};
    juce::AudioBuffer<float> postDelay;
    int    postDelayWritePos {0};
    std::vector<float> postReqBuffer;
    int    postReqWritePos {0};
    float  postMinReq      {1.0f};
    int    postMinReqPos   {0};
    std::vector<float> postSmooth1, postSmooth2;
    double postSum1 {0.0}, postSum2 {0.0};
    int    postPos1 {0},   postPos2 {0};
    float  postEnvelope {1.0f};
    float  postRelCoef  {0};
};
} // namespace mkc::dsp
