#include "PluginProcessor.h"
#include "dsp/AgcLoop.h"
#include "dsp/NeuralVad.h"
#include "dsp/SpectralFlatness.h"
#include "dsp/TruePeakLimiter.h"
#include "dsp/VariComp.h"
#include "dsp/VariSaturator.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace
{
    constexpr double kSampleRate = 48000.0;
    constexpr double kPi = 3.14159265358979323846;
    constexpr int kBlockSize = 512;
    constexpr int kSourceBlocks = 128;
    constexpr int kRepeats = 128;

    volatile double gSink = 0.0;

    float dbToGain (float db)
    {
        return std::pow (10.0f, db / 20.0f);
    }

    float nextNoise (uint32_t& state)
    {
        state = state * 1664525u + 1013904223u;
        const auto shifted = (int32_t) (state >> 8) - 8388608;
        return (float) shifted * (1.0f / 8388608.0f);
    }

    void fillProgramBlock (juce::AudioBuffer<float>& buffer, int blockIndex)
    {
        static double musicPhase = 0.0;
        static double speechPhase = 0.0;
        static uint32_t noiseState = 0x12345678u;

        const double musicInc = 2.0 * kPi * 997.0 / kSampleRate;
        const double bassInc = 2.0 * kPi * 73.0 / kSampleRate;
        const double speechInc = 2.0 * kPi * 181.0 / kSampleRate;

        const bool speechLike = (blockIndex % 7) >= 4;
        const float gain = speechLike ? dbToGain (-24.0f) : dbToGain (-12.0f);

        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const float slowMod = 0.65f + 0.35f * (float) std::sin (speechPhase * 0.031);
            const float fastMod = 0.75f + 0.25f * (float) std::sin (speechPhase * 0.173);
            const float noise = nextNoise (noiseState);

            float x;
            if (speechLike)
            {
                x = gain * slowMod * fastMod
                    * ((float) std::sin (speechPhase)
                       + 0.30f * (float) std::sin (speechPhase * 2.03)
                       + 0.12f * noise);
                speechPhase += speechInc;
            }
            else
            {
                x = gain * ((float) std::sin (musicPhase)
                            + 0.35f * (float) std::sin (musicPhase * 0.073)
                            + 0.12f * noise);
                musicPhase += musicInc;
            }

            buffer.setSample (0, n, x);
            buffer.setSample (1, n, 0.96f * x + 0.04f * gain * (float) std::sin (musicPhase * 0.5 + bassInc * n));
        }
    }

    std::vector<juce::AudioBuffer<float>> makeSourceBlocks (bool injectUnsafeSamples)
    {
        std::vector<juce::AudioBuffer<float>> blocks;
        blocks.reserve ((size_t) kSourceBlocks);

        for (int i = 0; i < kSourceBlocks; ++i)
        {
            blocks.emplace_back (2, kBlockSize);
            fillProgramBlock (blocks.back(), i);

            if (injectUnsafeSamples && (i % 16) == 0)
            {
                blocks.back().setSample (0, 0, std::numeric_limits<float>::quiet_NaN());
                blocks.back().setSample (1, 1, std::numeric_limits<float>::infinity());
                blocks.back().setSample (0, 2, 1.0e30f);
                blocks.back().setSample (1, 3, -1.0e30f);
            }
        }

        return blocks;
    }

    struct BenchResult
    {
        std::string name;
        double elapsedSec = 0.0;
        double realtimeFactor = 0.0;
        double usPerBlock = 0.0;
        double nsPerFrame = 0.0;
    };

    template <typename ProcessBlock>
    BenchResult runBench (const std::string& name,
                          const std::vector<juce::AudioBuffer<float>>& sourceBlocks,
                          ProcessBlock&& processBlock)
    {
        juce::AudioBuffer<float> work (2, kBlockSize);
        double sink = 0.0;

        const auto start = std::chrono::steady_clock::now();
        for (int repeat = 0; repeat < kRepeats; ++repeat)
        {
            for (const auto& source : sourceBlocks)
            {
                work.makeCopyOf (source, true);
                processBlock (work);
                sink += work.getSample (0, 0);
            }
        }
        const auto stop = std::chrono::steady_clock::now();

        gSink += sink;

        const auto elapsed = std::chrono::duration<double> (stop - start).count();
        const double processedFrames = (double) kRepeats * (double) sourceBlocks.size() * (double) kBlockSize;
        const double processedSec = processedFrames / kSampleRate;

        BenchResult result;
        result.name = name;
        result.elapsedSec = elapsed;
        result.realtimeFactor = processedSec / elapsed;
        result.usPerBlock = elapsed * 1.0e6 / ((double) kRepeats * (double) sourceBlocks.size());
        result.nsPerFrame = elapsed * 1.0e9 / processedFrames;
        return result;
    }

    void printResult (const BenchResult& r)
    {
        std::cout << r.name
                  << ": " << r.realtimeFactor << "x realtime"
                  << ", " << r.usPerBlock << " us/block"
                  << ", " << r.nsPerFrame << " ns/stereo-frame"
                  << '\n';
    }

    mkc::dsp::AgcLoop::Params defaultAgcParams()
    {
        mkc::dsp::AgcLoop::Params params;
        params.targetLufs = -14.0f;
        params.attackMs = 1000.0f;
        params.releaseMs = 2366.0f;
        params.maxBoostDb = 15.0f;
        params.maxCutDb = 24.0f;
        params.gateLufs = -55.0f;
        params.gateHoldMs = 250.0f;
        params.depth = 0.8f;
        params.dialogBias = 7.0f;
        return params;
    }
}

int main()
{
    const auto cleanBlocks = makeSourceBlocks (false);
    const auto unsafeBlocks = makeSourceBlocks (true);

    printResult (runBench ("Copy baseline", cleanBlocks,
        [] (juce::AudioBuffer<float>&) {}));

    {
        mkc::dsp::NeuralVad neuralVad;
        neuralVad.prepare (kSampleRate, 2048);
        const int numBins = 1025;
        std::vector<float> power ((size_t) numBins, 1.0e-5f);
        for (int b = 4; b < 400; ++b)
            power[(size_t) b] = 0.05f / (float) (b + 1);

        const int totalHops = kRepeats * (kSourceBlocks / 2);
        double sink = 0.0;
        const auto start = std::chrono::steady_clock::now();
        for (int h = 0; h < totalHops; ++h)
        {
            const auto p = neuralVad.processFrame (
                power.data(), numBins, 0.85f, 0.14f, 0.03f, true, (h == 0));
            sink += p.speech + p.singing + p.applause;
        }
        const auto stop = std::chrono::steady_clock::now();
        gSink += sink;
        const double elapsedSec = std::chrono::duration<double> (stop - start).count();
        const double usPerHop   = elapsedSec * 1.0e6 / (double) totalHops;
        const double hopBudgetSec = 1024.0 / kSampleRate;
        const double rtFactor     = ((double) totalHops * hopBudgetSec) / elapsedSec;
        std::cout << "NeuralVad hop-only (21.33 ms hop): "
                  << rtFactor << "x realtime, "
                  << usPerHop << " us/hop\n";
    }

    {
        mkc::dsp::SpectralFlatness flatness;
        mkc::dsp::AgcLoop agc;
        flatness.prepare (kSampleRate);
        agc.prepare (kSampleRate, 2);
        agc.setParams (defaultAgcParams());

        const auto agcVadRes = runBench ("AGC + flatness + NeuralVad", cleanBlocks,
            [&] (juce::AudioBuffer<float>& buffer)
            {
                float* io[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
                flatness.process (io, buffer.getNumSamples());
                agc.setSpectralFlatness (flatness.getFlatness(), flatness.getContrast());
                agc.setNeuralVoiceProbs (flatness.getNeuralProbs());
                agc.process (io, buffer.getNumSamples());
            });
        printResult (agcVadRes);
        std::cout << "AGC + flatness + NeuralVad amortized: "
                  << (agcVadRes.usPerBlock * 2.0) << " us per 1024-sample hop\n";
    }

    {
        mkc::dsp::VariComp comp;
        mkc::dsp::VariSaturator sat;
        comp.prepare (kSampleRate, 2);
        sat.prepare (kSampleRate, 2);

        mkc::dsp::VariComp::Params compParams;
        compParams.amount = 0.5f;
        compParams.dbiasNorm = 0.3f;
        compParams.targetLufs = -14.0f;
        comp.setParams (compParams);

        mkc::dsp::VariSaturator::Params satParams;
        satParams.amount = 0.3f;
        satParams.dbiasNorm = 0.3f;
        satParams.targetLufs = -14.0f;
        sat.setParams (satParams);

        printResult (runBench ("Vari Comp + Sat", cleanBlocks,
            [&] (juce::AudioBuffer<float>& buffer)
            {
                float* io[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
                comp.process (io, buffer.getNumSamples());
                sat.process (io, buffer.getNumSamples());
            }));
    }

    {
        mkc::dsp::TruePeakLimiter limiter;
        limiter.prepare (kSampleRate, 2, kBlockSize);

        mkc::dsp::TruePeakLimiter::Params params;
        params.ceilingDb = -1.0f;
        params.releaseMs = 60.0f;
        params.lookaheadMs = 1.0f;
        limiter.setParams (params);

        printResult (runBench ("True-peak limiter", cleanBlocks,
            [&] (juce::AudioBuffer<float>& buffer)
            {
                limiter.process (buffer);
            }));
    }

    auto runFullChain = [] (const std::string& name,
                            const std::vector<juce::AudioBuffer<float>>& sourceBlocks)
    {
        mkc::dsp::SpectralFlatness flatness;
        mkc::dsp::AgcLoop agc;
        mkc::dsp::VariComp comp;
        mkc::dsp::VariSaturator sat;
        mkc::dsp::TruePeakLimiter limiter;

        flatness.prepare (kSampleRate);
        agc.prepare (kSampleRate, 2);
        comp.prepare (kSampleRate, 2);
        sat.prepare (kSampleRate, 2);
        limiter.prepare (kSampleRate, 2, kBlockSize);

        agc.setParams (defaultAgcParams());

        mkc::dsp::VariComp::Params compParams;
        compParams.amount = 0.5f;
        compParams.dbiasNorm = 0.3f;
        compParams.targetLufs = -14.0f;
        comp.setParams (compParams);

        mkc::dsp::VariSaturator::Params satParams;
        satParams.amount = 0.3f;
        satParams.dbiasNorm = 0.3f;
        satParams.targetLufs = -14.0f;
        sat.setParams (satParams);

        mkc::dsp::TruePeakLimiter::Params limiterParams;
        limiterParams.ceilingDb = -1.0f;
        limiterParams.releaseMs = 60.0f;
        limiterParams.lookaheadMs = 1.0f;
        limiter.setParams (limiterParams);

        printResult (runBench (name, sourceBlocks,
            [&] (juce::AudioBuffer<float>& buffer)
            {
                float* io[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
                flatness.process (io, buffer.getNumSamples());
                agc.setSpectralFlatness (flatness.getFlatness(), flatness.getContrast());
                agc.setNeuralVoiceProbs (flatness.getNeuralProbs());
                agc.process (io, buffer.getNumSamples());
                comp.process (io, buffer.getNumSamples());
                sat.process (io, buffer.getNumSamples());
                limiter.process (buffer);
            }));
    };

    runFullChain ("Full chain", cleanBlocks);
    runFullChain ("Full chain + unsafe spikes", unsafeBlocks);

    auto runFullProcessor = [] (const std::string& name,
                                const std::vector<juce::AudioBuffer<float>>& sourceBlocks)
    {
        LivestreamLevelerProcessor processor;
        processor.setLicensedForTest (true);
        processor.setRateAndBufferSizeDetails (kSampleRate, kBlockSize);
        processor.prepareToPlay (kSampleRate, kBlockSize);
        juce::MidiBuffer midi;

        printResult (runBench (name, sourceBlocks,
            [&] (juce::AudioBuffer<float>& buffer)
            {
                processor.processBlock (buffer, midi);
            }));
    };

    runFullProcessor ("Full processor (processBlock + meters + dry delay)", cleanBlocks);
    runFullProcessor ("Full processor + unsafe spikes", unsafeBlocks);

    std::cout << "sink=" << gSink << '\n';
    return 0;
}
