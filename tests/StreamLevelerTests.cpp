#include "ActivationConfig.h"
#include "FactoryPresets.h"
#include "LicenseGate.h"
#include "OscBridge.h"
#include "PluginProcessor.h"
#include "StandaloneDeviceLock.h"
#include "TrialConfig.h"
#include "TruePeakCeilings.h"
#include "dsp/AgcLoop.h"
#include "dsp/KWeighting.h"
#include "dsp/LoudnessMeter.h"
#include "dsp/SpectralFlatness.h"
#include "dsp/TruePeakLimiter.h"
#include "dsp/ZeroLatencyLimiter.h"
#include "dsp/VariComp.h"
#include "dsp/VariSaturator.h"
#include "NeuralVadParityFixture.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace
{
    thread_local bool gTrapRealtimeAllocations = false;
    std::atomic<std::size_t> gRealtimeAllocationCount { 0 };

    struct ScopedRealtimeAllocationTrap
    {
        ScopedRealtimeAllocationTrap() noexcept
        {
            gRealtimeAllocationCount.store (0, std::memory_order_relaxed);
            gTrapRealtimeAllocations = true;
        }

        ~ScopedRealtimeAllocationTrap() noexcept
        {
            gTrapRealtimeAllocations = false;
        }
    };
}

void* operator new (std::size_t size)
{
    if (gTrapRealtimeAllocations)
        gRealtimeAllocationCount.fetch_add (1, std::memory_order_relaxed);

    if (void* ptr = std::malloc (size == 0 ? 1 : size))
        return ptr;

    throw std::bad_alloc();
}

void operator delete (void* ptr) noexcept
{
    std::free (ptr);
}

void operator delete (void* ptr, std::size_t) noexcept
{
    std::free (ptr);
}

void* operator new[] (std::size_t size)
{
    if (gTrapRealtimeAllocations)
        gRealtimeAllocationCount.fetch_add (1, std::memory_order_relaxed);

    if (void* ptr = std::malloc (size == 0 ? 1 : size))
        return ptr;

    throw std::bad_alloc();
}

void operator delete[] (void* ptr) noexcept
{
    std::free (ptr);
}

void operator delete[] (void* ptr, std::size_t) noexcept
{
    std::free (ptr);
}

namespace
{
    int gFailures = 0;

    void check (bool condition, const char* expr, const char* file, int line)
    {
        if (condition)
            return;

        ++gFailures;
        std::cerr << file << ":" << line << ": CHECK failed: " << expr << '\n';
    }

    void checkGreaterThan (double actual, double expected,
                           const char* expr, const char* file, int line)
    {
        if (actual > expected)
            return;

        ++gFailures;
        std::cerr << file << ":" << line << ": CHECK_GT failed: " << expr
                  << " actual=" << actual
                  << " expected > " << expected << '\n';
    }

    void checkLessThan (double actual, double expected,
                        const char* expr, const char* file, int line)
    {
        if (actual < expected)
            return;

        ++gFailures;
        std::cerr << file << ":" << line << ": CHECK_LT failed: " << expr
                  << " actual=" << actual
                  << " expected < " << expected << '\n';
    }

    void checkLessOrEqual (double actual, double expected,
                           const char* expr, const char* file, int line)
    {
        if (actual <= expected)
            return;

        ++gFailures;
        std::cerr << file << ":" << line << ": CHECK_LE failed: " << expr
                  << " actual=" << actual
                  << " expected <= " << expected << '\n';
    }

    #define CHECK(expr) check ((expr), #expr, __FILE__, __LINE__)
    #define CHECK_GT(actual, expected) \
        checkGreaterThan ((actual), (expected), #actual, __FILE__, __LINE__)
    #define CHECK_LT(actual, expected) \
        checkLessThan ((actual), (expected), #actual, __FILE__, __LINE__)
    #define CHECK_LE(actual, expected) \
        checkLessOrEqual ((actual), (expected), #actual, __FILE__, __LINE__)

    constexpr double kSampleRate = 48000.0;
    constexpr double kPi = 3.14159265358979323846;
    constexpr int kBlockSize = 512;

    float dbToGain (float db)
    {
        return std::pow (10.0f, db / 20.0f);
    }

    bool setProcessorParameter (LivestreamLevelerProcessor& processor,
                                const char* id,
                                float value)
    {
        if (auto* param = processor.findParameter (id))
        {
            const auto norm = param->getNormalisableRange().convertTo0to1 (value);
            param->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, norm));
            return true;
        }

        return false;
    }

    bool setTruePeakDb (LivestreamLevelerProcessor& processor, float db)
    {
        return setProcessorParameter (
            processor, "truePeak",
            (float) mkc::TruePeakCeilings::indexFromDb (db));
    }

    float readProcessorParameter (LivestreamLevelerProcessor& processor,
                                  const char* id,
                                  float fallback)
    {
        if (auto* param = processor.findParameter (id))
        {
            const float value = param->convertFrom0to1 (param->getValue());
            if (std::isfinite (value))
                return value;
        }

        return fallback;
    }

    juce::XmlElement* findParameterXml (juce::XmlElement& root, const char* id)
    {
        for (auto* child : root.getChildIterator())
            if (child->hasTagName ("PARAM") && child->getStringAttribute ("id") == id)
                return child;

        return nullptr;
    }

    mkc::dsp::AgcLoop::Params defaultAgcParams()
    {
        mkc::dsp::AgcLoop::Params p;
        p.targetLufs = -14.0f;
        p.attackMs = 1000.0f;
        p.releaseMs = 2366.0f;
        p.maxBoostDb = 15.0f;
        p.maxCutDb = 24.0f;
        p.gateLufs = -55.0f;
        p.gateHoldMs = 250.0f;
        p.depth = 0.7f;
        p.dialogBias = 7.0f;
        return p;
    }

    void fillSine (juce::AudioBuffer<float>& buffer, double& phase,
                   double freq, float gain)
    {
        const double phaseInc = 2.0 * kPi * freq / kSampleRate;
        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const float x = gain * (float) std::sin (phase);
            phase += phaseInc;
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                buffer.setSample (ch, n, x);
        }
    }

    // Speech model shared by fill/addSpeechLike. Each ~238 ms syllable cycle
    // opens with a ~52 ms unvoiced consonant burst (broadband noise) and
    // sustains a voiced harmonic carrier for the rest — the voiced/unvoiced
    // alternation is what the v0.9.1 detector keys on (flatness contrast),
    // so a fixture without it correctly classifies as a tonal instrument,
    // not speech. Noise is hashed from the running phase so the signature
    // stays deterministic without threading an LCG state through callers.
    float speechLikeSample (double phase)
    {
        const double t = phase / kSampleRate;
        const double sylPhase = std::fmod (4.2 * t, 1.0);

        // Murmur3 finalizer: a single multiply+shift leaves a Weyl sequence
        // (quasi-tonal line spectrum) and the detector then rightly reads
        // the "consonants" as an instrument; the full finalizer is white.
        std::uint32_t h = (std::uint32_t) (std::uint64_t) phase;
        h ^= h >> 16;
        h *= 0x85ebca6bu;
        h ^= h >> 13;
        h *= 0xc2b2ae35u;
        h ^= h >> 16;
        const float noise = ((float) (h & 0x00ffffffu) / 8388607.5f) - 1.0f;

        if (sylPhase < 0.22)
        {
            // consonant: broadband burst with a fast decay into the vowel
            const float env = std::exp ((float) (-sylPhase / 0.10));
            return 0.55f * env * noise;
        }

        // vowel: harmonic carrier under the syllable envelope
        const float vowelPos = (float) ((sylPhase - 0.22) / 0.78);
        const float syllable = 0.15f + 0.85f * (float) std::sin (kPi * (double) vowelPos);
        const float carrier = (float) (
            0.45 * std::sin (2.0 * kPi *  700.0 * t)
          + 0.30 * std::sin (2.0 * kPi * 1350.0 * t)
          + 0.18 * std::sin (2.0 * kPi * 2700.0 * t)
          + 0.07 * std::sin (2.0 * kPi * 5200.0 * t));
        return syllable * (carrier + 0.06f * noise);
    }

    void fillSpeechLike (juce::AudioBuffer<float>& buffer, double& phase, float gain)
    {
        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const float x = gain * speechLikeSample (phase);
            phase += 1.0;
            buffer.setSample (0, n, x);
            buffer.setSample (1, n, x);
        }
    }

    // Held sung vowel: continuous harmonics, no inter-syllable silence.
    // gapDepth stays in the sung band (~0.79) so the boost brake can
    // distinguish this from fillSpeechLike (gapDepth ≥ 0.93).
    void addHeldVowelLike (juce::AudioBuffer<float>& buffer, double& phase, float gain)
    {
        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const double t = phase / kSampleRate;
            const double vibrato = 1.0 + 0.012 * std::sin (2.0 * kPi * 5.2 * t);
            const double f0 = 220.0 * vibrato;
            const float x = gain * (float) (
                0.55 * std::sin (2.0 * kPi * f0 * t)
              + 0.28 * std::sin (4.0 * kPi * f0 * t)
              + 0.12 * std::sin (6.0 * kPi * f0 * t));
            phase += 1.0;
            buffer.addSample (0, n, x);
            buffer.addSample (1, n, x);
        }
    }

    void addSpeechLike (juce::AudioBuffer<float>& buffer, double& phase, float gain)
    {
        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const float x = gain * speechLikeSample (phase);
            phase += 1.0;
            buffer.addSample (0, n, x);
            buffer.addSample (1, n, x);
        }
    }

    // Formant-filtered glottal pulse-train speech proxy at time t (seconds):
    // time-invariant syllabic F0 inflection (using analytic phase modulation so
    // instantaneous frequency never drifts with t), syllable-varying F1/F2/F3
    // formants, and soft consonant fricatives. Stays speech-like at any duration
    // (0..60+ s) for NeuralVad while preserving legacy RMS/mod/gap cues.
    float naturalSpeechSampleAtTime (double t)
    {
        const double sylCount = std::floor (4.2 * t);
        const double sylPhase = 4.2 * t - sylCount;

        auto hashAt = [] (std::uint64_t idx)
        {
            auto h = (std::uint32_t) idx;
            h ^= h >> 16; h *= 0x85ebca6bu;
            h ^= h >> 13; h *= 0xc2b2ae35u;
            h ^= h >> 16;
            return ((float) (h & 0x00ffffffu) / 8388607.5f) - 1.0f;
        };
        auto noiseAtSec = [&] (double sec)
        {
            return hashAt ((std::uint64_t) std::max (0.0, std::floor (sec * kSampleRate)));
        };
        const float softNoise = 0.25f * noiseAtSec (t)
                              + 0.50f * noiseAtSec (t - 1.0 / kSampleRate)
                              + 0.25f * noiseAtSec (t - 2.0 / kSampleRate);

        if (sylPhase < 0.22)
        {
            const float env = std::exp ((float) (-sylPhase / 0.10));
            return 0.32f * env * softNoise;
        }

        const double stress = 0.72 + 0.28 * std::sin (1.9 * sylCount);
        const float vowelPos = (float) ((sylPhase - 0.22) / 0.78);
        const float syllable = (float) stress * (0.12f + 0.88f * (float) std::sin (kPi * (double) vowelPos));
        const double f0 = 128.0 + 18.0 * std::sin (1.7 * sylCount);
        const double f1 = 520.0 + 190.0 * std::sin (2.1 * sylCount);
        const double f2 = 1420.0 + 380.0 * std::cos (1.7 * sylCount);
        const double f3 = 2600.0 + 250.0 * std::sin (2.9 * sylCount);
        const double phi0 = 2.0 * kPi * f0 * t + 0.65 * std::sin (2.0 * kPi * 1.15 * t);
        double acc = 0.0;
        for (int k = 1; k <= 24; ++k)
        {
            const double fk = (double) k * f0;
            const double d1 = (fk - f1) / 130.0;
            const double d2 = (fk - f2) / 210.0;
            const double d3 = (fk - f3) / 320.0;
            const double envF = 0.55 / (1.0 + d1 * d1)
                              + 0.40 / (1.0 + d2 * d2)
                              + 0.22 / (1.0 + d3 * d3)
                              + 0.10 / std::sqrt ((double) k);
            acc += envF * std::sin ((double) k * phi0 + 0.37 * (double) (k * k));
        }
        return syllable * (0.50f * (float) acc + 0.04f * softNoise);
    }

    void fillNaturalSpeechLike (juce::AudioBuffer<float>& buffer, double& phase, float gain)
    {
        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const float x = gain * naturalSpeechSampleAtTime (phase / kSampleRate);
            phase += 1.0;
            buffer.setSample (0, n, x);
            buffer.setSample (1, n, x);
        }
    }

    void addNaturalSpeechLike (juce::AudioBuffer<float>& buffer, double& phase, float gain)
    {
        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const float x = gain * naturalSpeechSampleAtTime (phase / kSampleRate);
            phase += 1.0;
            buffer.addSample (0, n, x);
            buffer.addSample (1, n, x);
        }
    }

    float nextNoiseSample (std::uint32_t& state)
    {
        state = state * 1664525u + 1013904223u;
        return ((float) ((state >> 8) & 0x00ffffffu) / 8388607.5f) - 1.0f;
    }

    void fillApplauseLike (juce::AudioBuffer<float>& buffer,
                           double& sampleClock,
                           std::uint32_t& noiseState,
                           float gain)
    {
        constexpr int clapPeriodSamples = (int) (kSampleRate * 0.050);
        constexpr int clapBurstSamples = (int) (kSampleRate * 0.010);

        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const int pos = ((int) sampleClock) % clapPeriodSamples;
            const float clapEnv = (pos < clapBurstSamples)
                ? std::exp ((float) -pos / (float) (kSampleRate * 0.0025))
                : 0.0f;
            const float env = 0.18f + clapEnv;
            const float l = gain * env * nextNoiseSample (noiseState);
            const float r = gain * env * nextNoiseSample (noiseState);

            buffer.setSample (0, n, l);
            buffer.setSample (1, n, r);
            sampleClock += 1.0;
        }
    }

    void addApplauseLike (juce::AudioBuffer<float>& buffer,
                          double& sampleClock,
                          std::uint32_t& noiseState,
                          float gain)
    {
        constexpr int clapPeriodSamples = (int) (kSampleRate * 0.050);
        constexpr int clapBurstSamples = (int) (kSampleRate * 0.010);

        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const int pos = ((int) sampleClock) % clapPeriodSamples;
            const float clapEnv = (pos < clapBurstSamples)
                ? std::exp ((float) -pos / (float) (kSampleRate * 0.0025))
                : 0.0f;
            const float env = 0.18f + clapEnv;
            buffer.addSample (0, n, gain * env * nextNoiseSample (noiseState));
            buffer.addSample (1, n, gain * env * nextNoiseSample (noiseState));
            sampleClock += 1.0;
        }
    }

    void fillIsolatedClap (juce::AudioBuffer<float>& buffer,
                           double& sampleClock,
                           std::uint32_t& noiseState,
                           float gain)
    {
        constexpr int clapBurstSamples = (int) (kSampleRate * 0.026);

        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const float env = (sampleClock < (double) clapBurstSamples)
                ? std::exp ((float) -sampleClock / (float) (kSampleRate * 0.0045))
                : 0.0f;
            const float l = gain * env * nextNoiseSample (noiseState);
            const float r = gain * 0.95f * env * nextNoiseSample (noiseState);
            buffer.setSample (0, n, l);
            buffer.setSample (1, n, r);
            sampleClock += 1.0;
        }
    }

    void fillLavClapTrain (juce::AudioBuffer<float>& buffer,
                           double& sampleClock,
                           std::uint32_t& noiseState,
                           float gain)
    {
        constexpr int clapPeriodSamples = (int) (kSampleRate * 0.350);
        constexpr int clapBurstSamples = (int) (kSampleRate * 0.026);

        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const int pos = ((int) sampleClock) % clapPeriodSamples;
            const float env = (pos < clapBurstSamples)
                ? std::exp ((float) -pos / (float) (kSampleRate * 0.0045))
                : 0.0f;
            const float slap = (pos > (int) (kSampleRate * 0.008) && pos < clapBurstSamples)
                ? 0.35f * std::exp ((float) -(pos - (int) (kSampleRate * 0.008))
                                    / (float) (kSampleRate * 0.006))
                : 0.0f;
            const float l = gain * (env + slap) * nextNoiseSample (noiseState);
            const float r = gain * (0.95f * env + 0.8f * slap) * nextNoiseSample (noiseState);

            buffer.setSample (0, n, l);
            buffer.setSample (1, n, r);
            sampleClock += 1.0;
        }
    }

    void fillKickSnareGroove (juce::AudioBuffer<float>& buffer,
                              double& sampleClock,
                              std::uint32_t& noiseState,
                              float gain)
    {
        constexpr int beatSamples = (int) (kSampleRate * 0.500);
        constexpr int kickSamples = (int) (kSampleRate * 0.080);
        constexpr int snareStartSamples = (int) (kSampleRate * 0.250);
        constexpr int snareSamples = (int) (kSampleRate * 0.055);

        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const int pos = ((int) sampleClock) % beatSamples;
            float kick = 0.0f;
            if (pos < kickSamples)
            {
                const float t = (float) pos / (float) kSampleRate;
                kick = std::sin (2.0f * (float) kPi * 58.0f * t)
                     * std::exp (-t / 0.035f);
            }

            float snare = 0.0f;
            const int snarePos = pos - snareStartSamples;
            if (snarePos >= 0 && snarePos < snareSamples)
                snare = nextNoiseSample (noiseState)
                      * std::exp ((float) -snarePos / (float) (kSampleRate * 0.012));

            const float hat = 0.12f * nextNoiseSample (noiseState);
            const float x = gain * (1.25f * kick + 0.65f * snare + hat);
            buffer.setSample (0, n, x);
            buffer.setSample (1, n, 0.92f * x);
            sampleClock += 1.0;
        }
    }

    void fillDenseChorusLike (juce::AudioBuffer<float>& buffer,
                              double& sampleClock,
                              std::uint32_t& noiseState,
                              float gain)
    {
        constexpr int beatSamples = (int) (kSampleRate * 0.500);

        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const double t = sampleClock / kSampleRate;
            const int pos = ((int) sampleClock) % beatSamples;

            const float pulse = 0.78f + 0.22f * (float) std::pow (
                0.5 + 0.5 * std::sin (2.0 * kPi * 2.0 * t), 2.0);
            const float bass = 0.42f * (float) std::sin (2.0 * kPi * 55.0 * t)
                             + 0.18f * (float) std::sin (2.0 * kPi * 110.0 * t);
            const float chordL = 0.24f * (float) std::sin (2.0 * kPi * 220.0 * t)
                               + 0.20f * (float) std::sin (2.0 * kPi * 330.0 * t)
                               + 0.16f * (float) std::sin (2.0 * kPi * 554.0 * t)
                               + 0.12f * (float) std::sin (2.0 * kPi * 880.0 * t)
                               + 0.08f * (float) std::sin (2.0 * kPi * 1760.0 * t);
            const float chordR = 0.22f * (float) std::sin (2.0 * kPi * 221.5 * t + 0.3)
                               + 0.18f * (float) std::sin (2.0 * kPi * 333.0 * t + 0.2)
                               + 0.16f * (float) std::sin (2.0 * kPi * 557.0 * t + 0.5)
                               + 0.10f * (float) std::sin (2.0 * kPi * 884.0 * t + 0.1)
                               + 0.08f * (float) std::sin (2.0 * kPi * 1768.0 * t + 0.4);

            float kick = 0.0f;
            if (pos < (int) (kSampleRate * 0.070))
            {
                const float kt = (float) pos / (float) kSampleRate;
                kick = 0.85f * std::sin (2.0f * (float) kPi * 58.0f * kt)
                     * std::exp (-kt / 0.030f);
            }

            float snare = 0.0f;
            const int snarePos = pos - (int) (kSampleRate * 0.250);
            if (snarePos >= 0 && snarePos < (int) (kSampleRate * 0.050))
                snare = 0.30f * nextNoiseSample (noiseState)
                      * std::exp ((float) -snarePos / (float) (kSampleRate * 0.011));

            const float hat = 0.035f * nextNoiseSample (noiseState);
            buffer.setSample (0, n, gain * (bass + pulse * chordL + kick + snare + hat));
            buffer.setSample (1, n, gain * (0.92f * bass + pulse * chordR + 0.95f * kick + snare - hat));
            sampleClock += 1.0;
        }
    }

    void fillSparseVerseLike (juce::AudioBuffer<float>& buffer,
                              double& sampleClock,
                              std::uint32_t& noiseState,
                              float gain)
    {
        constexpr int beatSamples = (int) (kSampleRate * 0.500);

        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const double t = sampleClock / kSampleRate;
            const int pos = ((int) sampleClock) % beatSamples;

            const float bass = 0.24f * (float) std::sin (2.0 * kPi * 55.0 * t);
            const int pluckPos = pos % (int) (kSampleRate * 0.250);
            const float pluckEnv = std::exp ((float) -pluckPos / (float) (kSampleRate * 0.040));
            const float pluckGate = (pluckPos < (int) (kSampleRate * 0.120)) ? 1.0f : 0.0f;
            const float chordL = pluckGate * pluckEnv
                               * (0.22f * (float) std::sin (2.0 * kPi * 330.0 * t)
                                  + 0.16f * (float) std::sin (2.0 * kPi * 660.0 * t)
                                  + 0.10f * (float) std::sin (2.0 * kPi * 990.0 * t));
            const float chordR = pluckGate * pluckEnv
                               * (0.20f * (float) std::sin (2.0 * kPi * 333.0 * t + 0.2)
                                  + 0.14f * (float) std::sin (2.0 * kPi * 666.0 * t + 0.4)
                                  + 0.10f * (float) std::sin (2.0 * kPi * 999.0 * t + 0.1));

            float kick = 0.0f;
            if (pos < (int) (kSampleRate * 0.060))
            {
                const float kt = (float) pos / (float) kSampleRate;
                kick = 0.32f * std::sin (2.0f * (float) kPi * 58.0f * kt)
                     * std::exp (-kt / 0.035f);
            }

            const float air = 0.012f * nextNoiseSample (noiseState);
            buffer.setSample (0, n, gain * (bass + chordL + kick + air));
            buffer.setSample (1, n, gain * (0.92f * bass + chordR + 0.9f * kick - air));
            sampleClock += 1.0;
        }
    }

    // Solo piano intro after speech: tonal, stereo, no kick. Quieter than
    // the dense walk-on so it sits under the show-level −25 LUFS band-onset
    // guard and used to hold the dialog section until a louder hit.
    void fillPianoLike (juce::AudioBuffer<float>& buffer, double& sampleClock, float gain)
    {
        constexpr int noteSamples = (int) (kSampleRate * 0.85);

        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const double t = sampleClock / kSampleRate;
            const int pos = ((int) sampleClock) % noteSamples;
            const float env = 0.70f + 0.30f * std::exp ((float) -pos / (float) (kSampleRate * 0.45));
            const float l = env
                * (0.40f * (float) std::sin (2.0 * kPi * 110.0 * t)
                   + 0.45f * (float) std::sin (2.0 * kPi * 220.0 * t)
                   + 0.22f * (float) std::sin (2.0 * kPi * 440.0 * t)
                   + 0.10f * (float) std::sin (2.0 * kPi * 880.0 * t));
            const float r = env
                * (0.36f * (float) std::sin (2.0 * kPi * 164.8 * t + 0.2)
                   + 0.42f * (float) std::sin (2.0 * kPi * 277.2 * t + 0.3)
                   + 0.20f * (float) std::sin (2.0 * kPi * 554.4 * t + 0.2)
                   + 0.10f * (float) std::sin (2.0 * kPi * 1108.7 * t + 0.4));
            buffer.setSample (0, n, gain * l);
            buffer.setSample (1, n, gain * r);
            sampleClock += 1.0;
        }
    }

    void addNatMicWash (juce::AudioBuffer<float>& buffer,
                        std::uint32_t& noiseState,
                        float gain)
    {
        float roomL = 0.0f;
        float roomR = 0.0f;

        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            roomL = 0.985f * roomL + 0.015f * nextNoiseSample (noiseState);
            roomR = 0.985f * roomR + 0.015f * nextNoiseSample (noiseState);
            const float diffuse = 0.5f * (roomL + roomR);
            buffer.addSample (0, n, gain * (0.55f * diffuse + 0.45f * roomL));
            buffer.addSample (1, n, gain * (0.55f * diffuse + 0.45f * roomR));
        }
    }

    float maxAbsSample (const juce::AudioBuffer<float>& buffer)
    {
        float maxAbs = 0.0f;
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            for (int n = 0; n < buffer.getNumSamples(); ++n)
                maxAbs = std::max (maxAbs, std::abs (buffer.getSample (ch, n)));
        return maxAbs;
    }

    bool allSamplesFinite (const juce::AudioBuffer<float>& buffer)
    {
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            for (int n = 0; n < buffer.getNumSamples(); ++n)
                if (! std::isfinite (buffer.getSample (ch, n)))
                    return false;

        return true;
    }

    float processAgcBlock (mkc::dsp::AgcLoop& agc, juce::AudioBuffer<float>& buffer)
    {
        float* io[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
        return agc.process (io, buffer.getNumSamples());
    }

    bool buffersMatch (const juce::AudioBuffer<float>& a,
                       const juce::AudioBuffer<float>& b,
                       float tolerance)
    {
        if (a.getNumChannels() != b.getNumChannels()
            || a.getNumSamples() != b.getNumSamples())
            return false;

        for (int ch = 0; ch < a.getNumChannels(); ++ch)
            for (int n = 0; n < a.getNumSamples(); ++n)
                if (std::abs (a.getSample (ch, n) - b.getSample (ch, n)) > tolerance)
                    return false;

        return true;
    }

    bool channelMatches (const juce::AudioBuffer<float>& a,
                         const juce::AudioBuffer<float>& b,
                         int channel,
                         float tolerance)
    {
        if (channel >= a.getNumChannels()
            || channel >= b.getNumChannels()
            || a.getNumSamples() != b.getNumSamples())
            return false;

        for (int n = 0; n < a.getNumSamples(); ++n)
            if (std::abs (a.getSample (channel, n) - b.getSample (channel, n)) > tolerance)
                return false;

        return true;
    }

    void testTrialStateHelpers()
    {
        const juce::int64 now = 1'700'000'000'000LL;
        constexpr juce::int64 day = 24LL * 60 * 60 * 1000;

        CHECK (mkc::trial::parse ({}).startMs == 0);
        CHECK (! mkc::trial::parse ({}).tampered);
        CHECK (! mkc::trial::hasStarted (mkc::trial::parse ({})));
        CHECK (! mkc::trial::isExpired (mkc::trial::parse ({}), now));

        const auto garbage = mkc::trial::parse ("abc");
        CHECK (garbage.tampered);
        CHECK (! mkc::trial::hasStarted (garbage));
        CHECK (mkc::trial::isExpired (garbage, now));
        CHECK (mkc::trial::parse ("12").tampered);
        CHECK (mkc::trial::parse ("0|0").tampered);

        // touch() on a not-started state must NOT mint a start.
        const auto untouched = mkc::trial::touch ({}, now);
        CHECK (! mkc::trial::hasStarted (untouched));
        CHECK (untouched.startMs == 0);

        const auto minted = mkc::trial::begin (now);
        CHECK (minted.startMs == now);
        CHECK (minted.lastSeenMs == now);
        CHECK (! minted.tampered);
        CHECK (mkc::trial::hasStarted (minted));
        CHECK (mkc::trial::isActive (minted, now));
        CHECK (! mkc::trial::isExpired (minted, now));
        CHECK (mkc::trial::remainingMs (minted, now) == mkc::trial::kDurationMs);
        CHECK (mkc::trial::remainingWholeDays (mkc::trial::remainingMs (minted, now)) == 14);
        CHECK (mkc::trial::remainingWholeDays (mkc::trial::remainingMs (minted, now + 7 * day)) == 7);
        CHECK (mkc::trial::remainingWholeDays (mkc::trial::remainingMs (minted, now + 13 * day + 1)) == 1);

        CHECK (mkc::trial::isExpired (minted, now + mkc::trial::kDurationMs));
        CHECK (mkc::trial::remainingMs (minted, now + mkc::trial::kDurationMs) == 0);
        CHECK (mkc::trial::remainingWholeDays (0) == 0);

        // Large clock rollback → tampered / expired.
        mkc::trial::State prior;
        prior.startMs    = now;
        prior.lastSeenMs = now + 10 * day;
        const auto rolled = mkc::trial::touch (prior, now);
        CHECK (rolled.tampered);
        CHECK (rolled.lastSeenMs == prior.lastSeenMs);   // watermark not laundered
        CHECK (mkc::trial::isExpired (rolled, now));

        // Small rollback within tolerance is not tampering, but it must not
        // lower the watermark either.
        const auto thirtyMin = 30LL * 60 * 1000;
        const auto mild = mkc::trial::touch (prior, prior.lastSeenMs - thirtyMin);
        CHECK (! mild.tampered);
        CHECK (mild.lastSeenMs == prior.lastSeenMs);

        // Repeated sub-tolerance rollbacks can't walk the watermark back:
        // stepping the clock back 30 min three times in a row is a 90 min
        // rollback, which trips the tamper check on the last step.
        auto walked = prior;
        for (int step = 1; step <= 3; ++step)
            walked = mkc::trial::touch (walked, prior.lastSeenMs - step * thirtyMin);
        CHECK (walked.tampered);
        CHECK (walked.lastSeenMs == prior.lastSeenMs);

        // Forward time still advances it.
        const auto ahead = mkc::trial::touch (prior, prior.lastSeenMs + day);
        CHECK (ahead.lastSeenMs == prior.lastSeenMs + day);

        const auto text  = mkc::trial::serialise (minted);
        const auto again = mkc::trial::parse (text);
        CHECK (again.startMs == minted.startMs);
        CHECK (again.lastSeenMs == minted.lastSeenMs);

        // tryAdoptStarted: not-started → false (caller may mint).
        mkc::trial::State adopted;
        CHECK (! mkc::trial::tryAdoptStarted ({}, now, adopted));
        CHECK (adopted.startMs == 0);

        // Corrupt stamp → adopt as tampered; caller must not mint.
        mkc::trial::State adoptedCorrupt;
        CHECK (mkc::trial::tryAdoptStarted (garbage, now, adoptedCorrupt));
        CHECK (adoptedCorrupt.tampered);

        // Started prior → adopt + touch lastSeen; never mint a new start.
        CHECK (mkc::trial::tryAdoptStarted (minted, now + day, adopted));
        CHECK (adopted.startMs == minted.startMs);
        CHECK (adopted.lastSeenMs == now + day);
        CHECK (! adopted.tampered);
    }

    void testProcessorTrialStartsFreshAndForceExpiryWorks()
    {
        LivestreamLevelerProcessor processor;
        processor.setLicensedForTest (false);
        CHECK (! processor.isTrialStarted());
        CHECK (! processor.isDemoExpired());
        CHECK (processor.getDemoRemainingMs() == 0);
        CHECK (processor.shouldPassthrough());

        processor.startTrial();
        CHECK (processor.isTrialStarted());
        CHECK (! processor.isDemoExpired());
        CHECK (! processor.shouldPassthrough());
        CHECK (processor.getDemoRemainingMs() > 13LL * 24 * 60 * 60 * 1000);
        CHECK (mkc::trial::remainingWholeDays (processor.getDemoRemainingMs()) == 14);

        processor.forceDemoExpiredForTest();
        CHECK (processor.isDemoExpired());
        CHECK (processor.getDemoRemainingMs() == 0);
        CHECK (processor.shouldPassthrough());

        // A corrupt/tampered trial stamp must refuse startTrial() and stay in passthrough.
        LivestreamLevelerProcessor tamperedProc;
        tamperedProc.setLicensedForTest (false);
        tamperedProc.setTrialTamperedForTest (true);
        CHECK (tamperedProc.isTrialTampered());
        CHECK (! tamperedProc.isTrialStarted());
        CHECK (tamperedProc.isDemoExpired());
        CHECK (tamperedProc.shouldPassthrough());
        tamperedProc.startTrial();
        CHECK (! tamperedProc.isTrialStarted());
        CHECK (tamperedProc.isTrialTampered());
        CHECK (tamperedProc.shouldPassthrough());
    }

    void testProcessorActiveStartupRespectsCeiling()
    {
        // A fresh insert (or a re-prepare) of an active plugin on a hot input
        // must sit behind the ceiling limiter from the first emitted audio.
        // The old startup blended the raw, unlimited dry copy for ~50 ms, so a
        // hot signal sailed through over the selected ceiling.
        constexpr double sr = kSampleRate;
        constexpr float hotAmplitude = 2.0f;   // +6 dBFS, far over any ceiling
        constexpr float ceilingDb = -3.0f;
        const float ceilingLin = dbToGain (ceilingDb);

        auto maxPeakAfterHotStartup = [&] (int mode, bool rePrepareMidStream)
        {
            LivestreamLevelerProcessor processor;
            processor.setLicensedForTest (true);
            CHECK (setProcessorParameter (processor, "limiterMode", (float) mode));
            setTruePeakDb (processor, ceilingDb);
            processor.prepareToPlay (sr, kBlockSize);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            juce::MidiBuffer midi;
            float maxPeak = 0.0f;

            // ~70 ms of hot input, comfortably longer than the 50 ms crossfade.
            const int blocks = (int) std::ceil (sr * 0.070 / kBlockSize);
            for (int b = 0; b < blocks; ++b)
            {
                if (rePrepareMidStream && b == 2)
                    processor.prepareToPlay (sr, kBlockSize);

                for (int n = 0; n < kBlockSize; ++n)
                {
                    buffer.setSample (0, n, hotAmplitude);
                    buffer.setSample (1, n, hotAmplitude);
                }

                processor.processBlock (buffer, midi);
                maxPeak = std::max (maxPeak, maxAbsSample (buffer));
            }

            return maxPeak;
        };

        // Zero Latency: sample-peak clamp lands from the very first sample.
        const float zlFreshPeak = maxPeakAfterHotStartup (0, false);
        const float zlRePrepPeak = maxPeakAfterHotStartup (0, true);

        // True Peak: oversampled brickwall, allowed the lookahead settling window.
        const float tpFreshPeak = maxPeakAfterHotStartup (1, false);
        const float tpRePrepPeak = maxPeakAfterHotStartup (1, true);

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
            std::cout << "Startup ceiling zlFresh=" << zlFreshPeak
                      << " zlRePrep=" << zlRePrepPeak
                      << " tpFresh=" << tpFreshPeak
                      << " tpRePrep=" << tpRePrepPeak
                      << " ceilingLin=" << ceilingLin << '\n';

        // Zero Latency must never exceed the ceiling by more than float rounding.
        CHECK_LE (zlFreshPeak, ceilingLin * 1.0001f);
        CHECK_LE (zlRePrepPeak, ceilingLin * 1.0001f);

        // A short settling window is allowed for the oversampled mode (limiter
        // lookahead fills), but the 50 ms dry leak would leave ~hotAmplitude
        // here and blow past this.
        CHECK_LE (tpFreshPeak, ceilingLin * 1.10f);
        CHECK_LE (tpRePrepPeak, ceilingLin * 1.10f);
    }

    void testLegacyLicenseRoundTrip()
    {
        const auto key = mkc::license::makeKey ("Michael Curtis");
        CHECK (key.startsWith ("SLVL-MICHAELCURTIS-"));

        // The symmetric layer itself always round-trips — the keygen CLI
        // depends on it regardless of build flavour.
        CHECK (mkc::license::symmetric::validate (key).has_value());

       #if STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS
        const auto slug = mkc::license::validate (key);
        CHECK (slug.has_value());
        CHECK (*slug == "MICHAELCURTIS");
       #else
        // Paid/release configuration: a well-formed legacy beta key must
        // NOT license the plugin. The beta expiry is compiled out in this
        // configuration, so accepting SLVL- here would grant a permanent
        // license to anyone with a beta key (or the embedded secret).
        CHECK (! mkc::license::validate (key).has_value());
       #endif

        CHECK (! mkc::license::validate ("SLVL-MICHAELCURTIS-000000000000").has_value());
        CHECK (! mkc::license::validate ("not-a-real-key").has_value());
    }

    void testMachineIdHelpers()
    {
        CHECK (! mkc::activation::matchesThisMachine ({}));

        const auto currentId = mkc::activation::getMachineId();
        if (currentId.isNotEmpty())
            CHECK (mkc::activation::matchesThisMachine (currentId));

        const auto legacyId = mkc::activation::getLegacyMachineId();
        if (legacyId.isNotEmpty())
            CHECK (mkc::activation::matchesThisMachine (legacyId));
    }

    void testDeactivationMachineIdResolveFailsClosed()
    {
        using Proc = LivestreamLevelerProcessor;
        juce::String err;

        // Missing / forged tokens never produce a machine ID to POST.
        CHECK (Proc::resolveDeactivationMachineId ({}, "MKCL-TEST-01-x", err).isEmpty());
        CHECK (err.isNotEmpty());

        err = {};
        CHECK (Proc::resolveDeactivationMachineId (
                   "ACTV-TESTER-01-AABBCCDD-Zm9yZ2Vk", "MKCL-TESTER-01-x", err).isEmpty());
        CHECK (err.isNotEmpty());

        // A well-formed key string still fails without a verified token —
        // resolve never falls back to getMachineId() on a bad token.
        err = {};
        const auto resolved = Proc::resolveDeactivationMachineId (
            "not-a-token", "MKCL-FAKE-01-sig", err);
        CHECK (resolved.isEmpty());
        CHECK (err.isNotEmpty());
        if (const auto currentId = mkc::activation::getMachineId(); currentId.isNotEmpty())
            CHECK (resolved != currentId);
    }

    // parseActivationResponse is the pure stage between the size-capped
    // network read and the license-file writes. Feed it what a hostile or
    // broken network actually produces: proxy HTML, truncated JSON,
    // server rejections, forged tokens, absurd seat values.
    void testActivationResponseParsing()
    {
        using Proc = LivestreamLevelerProcessor;
        const juce::String slug = "TESTER", nonce = "01", machine = "AABBCCDD";

        // Non-2xx must produce a stable message that never echoes the body.
        {
            const auto r = Proc::parseActivationResponse (
                503, "<html><body>Bad gateway</body></html>", slug, nonce, machine);
            CHECK (! r.ok);
            CHECK (r.errorMessage.contains ("503"));
            CHECK (! r.errorMessage.containsIgnoreCase ("html"));
            CHECK (! r.errorMessage.containsIgnoreCase ("gateway"));
        }

        // Non-JSON / truncated / wrong-shaped 200 bodies all fail closed.
        CHECK (! Proc::parseActivationResponse (200, "<html>sign in</html>", slug, nonce, machine).ok);
        CHECK (! Proc::parseActivationResponse (200, "{\"ok\":true,",         slug, nonce, machine).ok);
        CHECK (! Proc::parseActivationResponse (200, "",                       slug, nonce, machine).ok);
        CHECK (! Proc::parseActivationResponse (200, "42",                     slug, nonce, machine).ok);

        // Server-side rejection: the short error string surfaces...
        {
            const auto r = Proc::parseActivationResponse (
                200, "{\"ok\":false,\"error\":\"Seat limit reached\"}", slug, nonce, machine);
            CHECK (! r.ok);
            CHECK (r.errorMessage.contains ("Seat limit reached"));
        }
        // ...but an oversized one (someone else answering on that URL) is replaced.
        {
            juce::String longError;
            for (int i = 0; i < 50; ++i) longError << "very long ";
            const auto r = Proc::parseActivationResponse (
                200, "{\"ok\":false,\"error\":\"" + longError + "\"}", slug, nonce, machine);
            CHECK (! r.ok);
            CHECK (! r.errorMessage.contains ("very long"));
        }

        // ok:true with a forged token fails verification even when the
        // seat fields try to smuggle garbage through.
        {
            const auto r = Proc::parseActivationResponse (200,
                "{\"ok\":true,\"activationToken\":\"ACTV-TESTER-01-AABBCCDD-Zm9yZ2Vk\","
                "\"seatCount\":999999999,\"seatLimit\":-3,\"withinLimit\":\"yes\"}",
                slug, nonce, machine);
            CHECK (! r.ok);
            CHECK (r.errorMessage.contains ("verification"));
        }

        // Wrapped pasted keys must compact internal spaces, tabs, CR, and LF.
        CHECK (mkc::license::asymmetric::compactKey (" \tMKCL-TESTER-01-\r\nabcd \t\n ef==\r ")
               == "MKCL-TESTER-01-abcdef==");

        // Seat-field sanitizer: finite numbers in [0, 10000] pass through,
        // everything else falls back.
        CHECK (Proc::sanitizeSeatField (juce::var (3),      -1) == 3);
        CHECK (Proc::sanitizeSeatField (juce::var (0),      -1) == 0);
        CHECK (Proc::sanitizeSeatField (juce::var (10000),  -1) == 10000);
        CHECK (Proc::sanitizeSeatField (juce::var (10001),  -1) == -1);
        CHECK (Proc::sanitizeSeatField (juce::var (-5),     -1) == -1);
        CHECK (Proc::sanitizeSeatField (juce::var ("lots"), -1) == -1);
        CHECK (Proc::sanitizeSeatField (juce::var(),        -1) == -1);
    }

    void testKWeightingProducesFiniteOutput()
    {
        mkc::dsp::KWeighting kw;
        kw.prepare (kSampleRate, 2);

        double phase = 0.0;
        double sumSq = 0.0;
        constexpr double freq = 1000.0;
        constexpr double phaseInc = 2.0 * kPi * freq / kSampleRate;

        for (int n = 0; n < 48000; ++n)
        {
            const float x = (float) (0.1 * std::sin (phase));
            phase += phaseInc;

            const float l = kw.processSample (0, x);
            const float r = kw.processSample (1, -x);

            CHECK (std::isfinite (l));
            CHECK (std::isfinite (r));
            sumSq += (double) l * (double) l + (double) r * (double) r;
        }

        CHECK_GT (sumSq, 0.0);

        // Verify BS.1770-4 frequency shaping rather than unity passthrough:
        // 20 Hz is attenuated by the stage-2 high-pass (~-13.7 dB -> ~0.21x),
        // and 4 kHz is boosted by the stage-1 high-shelf (~+4.0 dB -> ~1.58x).
        auto measureGainRatioAt = [] (double testFreqHz)
        {
            mkc::dsp::KWeighting filter;
            filter.prepare (kSampleRate, 1);
            double ph = 0.0;
            const double inc = 2.0 * kPi * testFreqHz / kSampleRate;
            double inSq = 0.0, outSq = 0.0;
            constexpr int total = 48000;
            for (int n = 0; n < total; ++n)
            {
                const float x = (float) (0.1 * std::sin (ph));
                ph += inc;
                const float y = filter.processSample (0, x);
                if (n >= total / 2)
                {
                    inSq  += (double) x * (double) x;
                    outSq += (double) y * (double) y;
                }
            }
            return std::sqrt (outSq / std::max (inSq, 1.0e-18));
        };

        const double ratio20Hz = measureGainRatioAt (20.0);
        const double ratio4kHz = measureGainRatioAt (4000.0);
        CHECK_GT (ratio20Hz, 0.15);
        CHECK_LT (ratio20Hz, 0.30);
        CHECK_GT (ratio4kHz, 1.45);
        CHECK_LT (ratio4kHz, 1.70);
    }

    void testKWeightingRejectsInvalidSamples()
    {
        mkc::dsp::KWeighting kw;
        kw.prepare (kSampleRate, 2);

        CHECK_LT (std::abs (kw.processSample (-1, 0.5f)), 1.0e-6f);
        CHECK_LT (std::abs (kw.processSample (2, 0.5f)), 1.0e-6f);

        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        CHECK (std::isfinite (kw.processSample (0, nan)));
        CHECK (std::isfinite (kw.processSample (1, inf)));
        CHECK (std::isfinite (kw.processSample (0, 1.0e30f)));

        double phase = 0.0;
        double sumSq = 0.0;
        constexpr double freq = 1000.0;
        constexpr double phaseInc = 2.0 * kPi * freq / kSampleRate;
        for (int n = 0; n < 4800; ++n)
        {
            const float x = (float) (0.1 * std::sin (phase));
            phase += phaseInc;
            const float y = kw.processSample (0, x);
            CHECK (std::isfinite (y));
            sumSq += (double) y * (double) y;
        }

        CHECK_GT (sumSq, 0.0);
    }

    void testLoudnessMeterSanity()
    {
        mkc::dsp::LoudnessMeter silenceMeter;
        silenceMeter.prepare (kSampleRate, 2, 0.4);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        buffer.clear();
        const float* silencePtrs[2] = { buffer.getReadPointer (0), buffer.getReadPointer (1) };

        for (int i = 0; i < 100; ++i)
            silenceMeter.process (silencePtrs, buffer.getNumSamples());

        CHECK_LT (silenceMeter.getMomentaryLufs(), -100.0f);

        mkc::dsp::LoudnessMeter sineMeter;
        sineMeter.prepare (kSampleRate, 2, 0.4);

        double phase = 0.0;
        constexpr double freq = 1000.0;
        constexpr double phaseInc = 2.0 * kPi * freq / kSampleRate;

        for (int block = 0; block < 100; ++block)
        {
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const float x = (float) (0.1 * std::sin (phase));
                phase += phaseInc;
                buffer.setSample (0, n, x);
                buffer.setSample (1, n, x);
            }

            const float* sinePtrs[2] = { buffer.getReadPointer (0), buffer.getReadPointer (1) };
            sineMeter.process (sinePtrs, buffer.getNumSamples());
        }

        const float lufs = sineMeter.getMomentaryLufs();
        CHECK (std::isfinite (lufs));
        CHECK_GT (lufs, -35.0f);
        CHECK_LT (lufs, -10.0f);
    }

    void testLoudnessMeterResetClearsWindow()
    {
        mkc::dsp::IntegratedLoudnessMeter meter;
        meter.prepare (kSampleRate, 2);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;
        constexpr double phaseInc = 2.0 * kPi * 1000.0 / kSampleRate;
        const float* ptrs[2] = { buffer.getReadPointer (0), buffer.getReadPointer (1) };

        for (int block = 0; block < 80; ++block)
        {
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const float x = (float) (0.2 * std::sin (phase));
                phase += phaseInc;
                buffer.setSample (0, n, x);
                buffer.setSample (1, n, x);
            }
            meter.process (ptrs, buffer.getNumSamples());
        }

        const float before = meter.getIntegratedLufs();
        CHECK_GT (before, -30.0f);

        meter.requestReset();
        buffer.clear();
        meter.process (ptrs, buffer.getNumSamples());
        CHECK_LT (meter.getIntegratedLufs(), -90.0f);

        const int silenceBlocks = (int) (kSampleRate * 0.5 / kBlockSize);
        for (int block = 0; block < silenceBlocks; ++block)
            meter.process (ptrs, buffer.getNumSamples());

        CHECK_LT (meter.getIntegratedLufs(), -90.0f);

        // processPreWeighted must reject NaN/Inf/negative mean-square samples
        // without poisoning sumSq or the integrated histogram, and re-sum on
        // ring wrap so multi-hour runs never drift.
        {
            mkc::dsp::LoudnessMeter mom;
            mkc::dsp::IntegratedLoudnessMeter integ;
            mom.prepare (kSampleRate, 2, 0.4);
            integ.prepare (kSampleRate, 2);

            std::vector<float> badBlock ((size_t) kBlockSize, 0.01f);
            badBlock[0] = std::numeric_limits<float>::quiet_NaN();
            badBlock[1] = std::numeric_limits<float>::infinity();
            badBlock[2] = -std::numeric_limits<float>::infinity();
            badBlock[3] = -5.0f;
            mom.processPreWeighted (badBlock.data(), kBlockSize);
            integ.processPreWeighted (badBlock.data(), kBlockSize);

            std::vector<float> cleanBlock ((size_t) kBlockSize, 0.01f);
            for (int b = 0; b < 80; ++b)
            {
                mom.processPreWeighted (cleanBlock.data(), kBlockSize);
                integ.processPreWeighted (cleanBlock.data(), kBlockSize);
            }

            const float expectedLufs = (float) (-0.691 + 10.0 * std::log10 (0.01));
            CHECK (std::isfinite (mom.getMomentaryLufs()));
            CHECK (std::isfinite (integ.getIntegratedLufs()));
            CHECK_LT (std::abs (mom.getMomentaryLufs() - expectedLufs), 0.05f);
            CHECK_LT (std::abs (integ.getIntegratedLufs() - expectedLufs), 0.15f);
        }
    }

    void testTruePeakLimiterCeiling()
    {
        mkc::dsp::TruePeakLimiter limiter;
        constexpr int blockSize = kBlockSize;
        limiter.prepare (kSampleRate, 2, blockSize);

        mkc::dsp::TruePeakLimiter::Params params;
        params.ceilingDb = -3.0f;
        params.releaseMs = 20.0f;
        params.lookaheadMs = 1.0f;
        limiter.setParams (params);

        juce::AudioBuffer<float> buffer (2, blockSize);
        double phase = 0.0;
        constexpr double freq = 997.0;
        constexpr double phaseInc = 2.0 * kPi * freq / kSampleRate;

        float maxPeak = 0.0f;
        float maxGr = 0.0f;

        for (int block = 0; block < 64; ++block)
        {
            for (int n = 0; n < blockSize; ++n)
            {
                const float x = (float) (2.0 * std::sin (phase));
                phase += phaseInc;
                buffer.setSample (0, n, x);
                buffer.setSample (1, n, x);
            }

            maxGr = std::max (maxGr, limiter.process (buffer));

            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                for (int n = 0; n < buffer.getNumSamples(); ++n)
                    maxPeak = std::max (maxPeak, std::abs (buffer.getSample (ch, n)));
        }

        const double ceilingLin = std::pow (10.0, params.ceilingDb / 20.0);
        CHECK_GT (maxGr, 6.0f);
        CHECK_LE (maxPeak, (float) (ceilingLin * 1.02));
    }

    void testTruePeakLimiterTortureInputs()
    {
        auto runFixture = [] (auto&& fillBlock, float expectedMinGrDb)
        {
            mkc::dsp::TruePeakLimiter limiter;
            limiter.prepare (kSampleRate, 2, kBlockSize);

            mkc::dsp::TruePeakLimiter::Params params;
            params.ceilingDb = -1.0f;
            params.releaseMs = 25.0f;
            params.lookaheadMs = 1.0f;
            limiter.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            float maxPeak = 0.0f;
            float maxGr = 0.0f;

            for (int block = 0; block < 48; ++block)
            {
                fillBlock (buffer, block);
                maxGr = std::max (maxGr, limiter.process (buffer));
                CHECK (allSamplesFinite (buffer));
                maxPeak = std::max (maxPeak, maxAbsSample (buffer));
            }

            const float ceilingLin = dbToGain (params.ceilingDb);
            CHECK_GT (maxGr, expectedMinGrDb);
            CHECK_LE (maxPeak, ceilingLin * 1.08f);
        };

        runFixture ([] (juce::AudioBuffer<float>& buffer, int)
        {
            buffer.clear();
            buffer.setSample (0, 0, 24.0f);
            buffer.setSample (1, 0, -24.0f);
        }, 20.0f);

        runFixture ([] (juce::AudioBuffer<float>& buffer, int)
        {
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                for (int n = 0; n < buffer.getNumSamples(); ++n)
                    buffer.setSample (ch, n, (n & 1) ? -4.0f : 4.0f);
        }, 10.0f);

        runFixture ([] (juce::AudioBuffer<float>& buffer, int)
        {
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                for (int n = 0; n < buffer.getNumSamples(); ++n)
                    buffer.setSample (ch, n, ch == 0 ? 3.0f : -3.0f);
        }, 8.0f);

        {
            mkc::dsp::TruePeakLimiter limiter;
            limiter.prepare (kSampleRate, 2, kBlockSize);

            mkc::dsp::TruePeakLimiter::Params params;
            params.ceilingDb = -1.0f;
            limiter.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            buffer.clear();
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                for (int n = 0; n < buffer.getNumSamples(); ++n)
                    buffer.setSample (ch, n, 0.01f);

            const float gr = limiter.process (buffer);
            CHECK_LT (gr, 1.0e-6f);
            CHECK_GT (maxAbsSample (buffer), 0.009f);
        }

        {
            mkc::dsp::TruePeakLimiter limiter;
            limiter.prepare (kSampleRate, 2, kBlockSize);

            mkc::dsp::TruePeakLimiter::Params params;
            params.ceilingDb = -1.0f;
            params.releaseMs = 25.0f;
            params.lookaheadMs = 1.0f;
            limiter.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            float maxPeak = 0.0f;
            float maxGr = 0.0f;
            const int pulsePeriodSamples = (int) (kSampleRate / 2.0);

            for (int block = 0; block < 96; ++block)
            {
                buffer.clear();

                for (int n = 0; n < kBlockSize; ++n)
                {
                    const int absoluteSample = block * kBlockSize + n;
                    const int phase = absoluteSample % pulsePeriodSamples;
                    if (phase < 800)
                    {
                        buffer.setSample (0, n, 0.80f);
                        buffer.setSample (1, n, -0.80f);
                    }
                }

                maxGr = std::max (maxGr, limiter.process (buffer));
                CHECK (allSamplesFinite (buffer));
                maxPeak = std::max (maxPeak, maxAbsSample (buffer));
            }

            CHECK_GT (maxGr, 0.1f);
            CHECK_LE (maxPeak, dbToGain (params.ceilingDb) * 1.02f);
        }

        {
            mkc::dsp::TruePeakLimiter limiter;
            limiter.prepare (kSampleRate, 2, kBlockSize);

            mkc::dsp::TruePeakLimiter::Params params;
            params.ceilingDb = -1.0f;
            params.releaseMs = 25.0f;
            params.lookaheadMs = 1.0f;
            limiter.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            for (int block = 0; block < 12; ++block)
            {
                for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                    for (int n = 0; n < buffer.getNumSamples(); ++n)
                        buffer.setSample (ch, n, (n & 1) ? -4.0f : 4.0f);
                limiter.process (buffer);
                CHECK (allSamplesFinite (buffer));
            }

            float tailPeak = 1.0f;
            for (int block = 0; block < 24; ++block)
            {
                buffer.clear();
                limiter.process (buffer);
                CHECK (allSamplesFinite (buffer));
                tailPeak = maxAbsSample (buffer);
            }

            CHECK_LE (tailPeak, 1.0e-4f);
        }

        {
            mkc::dsp::TruePeakLimiter limiter;
            limiter.prepare (kSampleRate, 2, kBlockSize);

            juce::AudioBuffer<float> mono (1, kBlockSize);
            for (int n = 0; n < kBlockSize; ++n)
                mono.setSample (0, n, 2.0f);

            CHECK_LT (limiter.process (mono), 1.0e-6f);
            CHECK (allSamplesFinite (mono));
            CHECK_GT (maxAbsSample (mono), 1.9f);
        }

        {
            mkc::dsp::TruePeakLimiter limiter;
            limiter.prepare (kSampleRate, 2, kBlockSize);

            mkc::dsp::TruePeakLimiter::Params params;
            params.ceilingDb = -1.0f;
            params.releaseMs = 25.0f;
            params.lookaheadMs = 1.0f;
            limiter.setParams (params);

            juce::AudioBuffer<float> surroundish (3, kBlockSize);
            float maxGr = 0.0f;
            float maxLR = 0.0f;
            float maxExtra = 0.0f;

            for (int block = 0; block < 48; ++block)
            {
                for (int n = 0; n < kBlockSize; ++n)
                {
                    surroundish.setSample (0, n, 2.0f);
                    surroundish.setSample (1, n, -2.0f);
                    surroundish.setSample (2, n, 0.5f);
                }

                maxGr = std::max (maxGr, limiter.process (surroundish));
                CHECK (allSamplesFinite (surroundish));

                for (int n = 0; n < kBlockSize; ++n)
                {
                    maxLR = std::max (maxLR, std::abs (surroundish.getSample (0, n)));
                    maxLR = std::max (maxLR, std::abs (surroundish.getSample (1, n)));
                    maxExtra = std::max (maxExtra, std::abs (surroundish.getSample (2, n)));
                }
            }

            const float ceilingLin = dbToGain (params.ceilingDb);
            CHECK_GT (maxGr, 6.0f);
            CHECK_LE (maxLR, ceilingLin * 1.08f);
            CHECK_GT (maxExtra, 0.49f);
            CHECK_LT (maxExtra, 0.51f);
        }

        {
            mkc::dsp::TruePeakLimiter limiter;
            limiter.prepare (kSampleRate, 2, kBlockSize);

            mkc::dsp::TruePeakLimiter::Params params;
            params.ceilingDb = -1.0f;
            params.releaseMs = 25.0f;
            params.lookaheadMs = 1.0f;
            limiter.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            buffer.clear();
            buffer.setSample (0, 0, std::numeric_limits<float>::quiet_NaN());
            buffer.setSample (1, 1, std::numeric_limits<float>::infinity());
            buffer.setSample (0, 2, 1.0e30f);
            buffer.setSample (1, 3, -1.0e30f);

            const float gr = limiter.process (buffer);
            CHECK (std::isfinite (gr));
            CHECK (allSamplesFinite (buffer));
            CHECK_LE (maxAbsSample (buffer), 64.0f);

            // After the sanitized spike flushes through lookahead, the limiter
            // must still hold the configured ceiling on subsequent hot audio.
            double phase = 0.0;
            float maxPostSpike = 0.0f;
            for (int block = 0; block < 16; ++block)
            {
                fillSine (buffer, phase, 997.0, 2.0f);
                const float postGr = limiter.process (buffer);
                CHECK (std::isfinite (postGr));
                CHECK (allSamplesFinite (buffer));
                if (block >= 4)
                    maxPostSpike = std::max (maxPostSpike, maxAbsSample (buffer));
            }
            CHECK_LE (maxPostSpike, dbToGain (params.ceilingDb) * 1.05f);
        }
    }

    // The decimation FIR after the oversampled gain stage can overshoot a
    // bounded input (Gibbs) wherever the envelope moves fast. The post-
    // downsample stage exists to catch that, and it used to apply ONE gain
    // per block from a peak measured through a ~40-sample-delayed FIR — so
    // at 32/64/128-sample live buffers it trimmed the wrong samples and a
    // hot entrance passed up to +1.3 dB over the ceiling. Every other
    // limiter test runs at 512 and never saw it. Step from silence into
    // hot broadband at small blocks, mono and stereo, and require the
    // project-rate output to stay under the ceiling on every sample.
    void testTruePeakLimiterCeilingHoldsAtSmallBlocks()
    {
        for (const int blockSize : { 32, 64, 128 })
            for (const int nch : { 1, 2 })
            {
                mkc::dsp::TruePeakLimiter limiter;
                limiter.prepare (kSampleRate, nch, blockSize);

                mkc::dsp::TruePeakLimiter::Params params;
                params.ceilingDb = -1.0f;
                params.releaseMs = 60.0f;
                params.lookaheadMs = 1.0f;
                limiter.setParams (params);

                juce::AudioBuffer<float> buffer (nch, blockSize);
                std::uint32_t noise = 0x1234567u;
                float maxPeak = 0.0f;
                const int blocksPerSecond = (int) (kSampleRate / blockSize);

                for (int block = 0; block < 3 * blocksPerSecond; ++block)
                {
                    // 1 s silence, then full-scale white noise, then a square.
                    if (block < blocksPerSecond)
                        buffer.clear();
                    else if (block < 2 * blocksPerSecond)
                        for (int n = 0; n < blockSize; ++n)
                            for (int ch = 0; ch < nch; ++ch)
                                buffer.setSample (ch, n, nextNoiseSample (noise));
                    else
                        for (int n = 0; n < blockSize; ++n)
                            for (int ch = 0; ch < nch; ++ch)
                                buffer.setSample (ch, n, (((block * blockSize + n) / 247) & 1) ? 1.0f : -1.0f);

                    limiter.process (buffer);
                    CHECK (allSamplesFinite (buffer));
                    maxPeak = std::max (maxPeak, maxAbsSample (buffer));
                }

                CHECK_LE (maxPeak, dbToGain (params.ceilingDb) * 1.001f);
            }
    }

    void testTruePeakLimiterSlicesOversizeBlocks()
    {
        // Oversampler stage buffers are sized in prepare(). A caller handing
        // over a much larger block must be sliced internally instead of
        // running past the prepared size; the ceiling must hold across slices.
        for (const int preparedSize : { 64, 128 })
        {
            mkc::dsp::TruePeakLimiter limiter;
            limiter.prepare (kSampleRate, 2, preparedSize);

            mkc::dsp::TruePeakLimiter::Params params;
            params.ceilingDb = -1.0f;
            limiter.setParams (params);

            constexpr int oversize = 1024;
            juce::AudioBuffer<float> buffer (2, oversize);
            std::uint32_t noise = 0x5eed1234u;
            float maxPeak = 0.0f;
            float maxGr   = 0.0f;

            for (int block = 0; block < 200; ++block)
            {
                if (block < 20)
                    buffer.clear();
                else
                    for (int n = 0; n < oversize; ++n)
                        for (int ch = 0; ch < 2; ++ch)
                            buffer.setSample (ch, n, nextNoiseSample (noise));

                const float gr = limiter.process (buffer);
                CHECK (std::isfinite (gr));
                CHECK (allSamplesFinite (buffer));
                maxPeak = std::max (maxPeak, maxAbsSample (buffer));
                maxGr   = std::max (maxGr, gr);
            }

            CHECK_GT (maxGr, 0.0f);
            CHECK_LE (maxPeak, dbToGain (params.ceilingDb) * 1.001f);
        }
    }

    void testTruePeakLimiterReconfiguresLookahead()
    {
        mkc::dsp::TruePeakLimiter limiter;
        limiter.prepare (kSampleRate, 2, kBlockSize);

        mkc::dsp::TruePeakLimiter::Params params;
        params.ceilingDb = -3.0f;
        params.releaseMs = 20.0f;
        params.lookaheadMs = 0.1f;
        limiter.setParams (params);

        const int shortLatency = limiter.getLatencySamples();

        params.lookaheadMs = 5.0f;
        limiter.setParams (params);

        const int longLatency = limiter.getLatencySamples();
        CHECK_GT (longLatency, shortLatency);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;
        float maxGr = 0.0f;

        for (int block = 0; block < 16; ++block)
        {
            fillSine (buffer, phase, 997.0, 1.5f);
            maxGr = std::max (maxGr, limiter.process (buffer));
            CHECK (allSamplesFinite (buffer));
        }

        CHECK_GT (maxGr, 3.0f);

        params.lookaheadMs = 0.1f;
        limiter.setParams (params);

        CHECK_LT (limiter.getLatencySamples(), longLatency);
        buffer.clear();
        CHECK (std::isfinite (limiter.process (buffer)));
        CHECK (allSamplesFinite (buffer));
    }

    // Inter-sample peaks: the other limiter tests assert sample peak only,
    // which under-reads true peak by up to ~3 dB on fs/4-ish content. Meter
    // the output through an independent 8x linear-phase FIR oversampler (the
    // BS.1770 true-peak method; min-phase IIR meters ring and report false
    // overs) and hold the ceiling at live buffer sizes.
    void testTruePeakLimiterHoldsTruePeakCeiling()
    {
        constexpr float kCeilingDb = -1.0f;
        constexpr float kMeterToleranceDb = 0.05f;
        float worstDbtp = -120.0f;

        for (const int blockSize : { 32, 64, 128, 512 })
            for (const int nch : { 1, 2 })
            {
                mkc::dsp::TruePeakLimiter limiter;
                limiter.prepare (kSampleRate, nch, blockSize);
                mkc::dsp::TruePeakLimiter::Params params;
                params.ceilingDb = kCeilingDb;
                limiter.setParams (params);

                juce::dsp::Oversampling<float> meter (
                    (size_t) nch, 3,
                    juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple,
                    true, false);
                meter.initProcessing ((size_t) blockSize);

                juce::AudioBuffer<float> buffer (nch, blockSize);
                std::uint32_t noise = 0x7e57da7au;
                const int blocksPerSecond = (int) (kSampleRate / blockSize);
                float maxTruePeak = 0.0f;

                for (int block = 0; block < 4 * blocksPerSecond; ++block)
                {
                    for (int n = 0; n < blockSize; ++n)
                    {
                        const auto i = (std::int64_t) block * blockSize + n;
                        for (int ch = 0; ch < nch; ++ch)
                        {
                            float x = 0.0f;
                            if (block < blocksPerSecond)
                                x = 0.0f;
                            else if (block < 2 * blocksPerSecond)
                                x = 4.0f * nextNoiseSample (noise);
                            else if (block < 3 * blocksPerSecond)
                                // fs/4 at 45 degrees: every sample lands at
                                // 0.707 of the waveform peak.
                                x = 2.0f * (float) std::sin (0.5 * kPi * (double) i + 0.25 * kPi);
                            else
                                // Square at the ceiling: max Gibbs overshoot.
                                x = ((i / 37) & 1) ? 1.0f : -1.0f;
                            buffer.setSample (ch, n, x);
                        }
                    }

                    limiter.process (buffer);
                    CHECK (allSamplesFinite (buffer));

                    juce::dsp::AudioBlock<float> block2 (buffer);
                    const auto up = meter.processSamplesUp (block2);
                    for (size_t ch = 0; ch < up.getNumChannels(); ++ch)
                        for (size_t n = 0; n < up.getNumSamples(); ++n)
                            maxTruePeak = std::max (maxTruePeak, std::abs (up.getSample ((int) ch, (int) n)));
                }

                const float dbtp = 20.0f * std::log10 (std::max (maxTruePeak, 1.0e-9f));
                worstDbtp = std::max (worstDbtp, dbtp);
                CHECK_LE (dbtp, kCeilingDb + kMeterToleranceDb);
            }

        std::cout << "limiter worst true peak: " << worstDbtp << " dBTP (ceiling "
                  << kCeilingDb << ")" << std::endl;
    }

    void testTruePeakLimiterLookaheadChangeDoesNotReallocate()
    {
        // setParams runs on the audio thread. Lookahead storage is sized for
        // the maximum in prepare(), so any lookahead change must reuse it.
        mkc::dsp::TruePeakLimiter limiter;
        limiter.prepare (kSampleRate, 2, kBlockSize);
        const float* gainStorage  = limiter.getLookaheadStorageForTest();
        const float* delayStorage = limiter.getLookaheadDelayStorageForTest();

        mkc::dsp::TruePeakLimiter::Params params;
        for (const float ms : { mkc::dsp::TruePeakLimiter::kMaxLookaheadMs,
                                mkc::dsp::TruePeakLimiter::kMinLookaheadMs,
                                5.0f, 1.0f })
        {
            params.lookaheadMs = ms;
            limiter.setParams (params);
            CHECK (limiter.getLookaheadStorageForTest() == gainStorage);
            CHECK (limiter.getLookaheadDelayStorageForTest() == delayStorage);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            double phase = 0.0;
            fillSine (buffer, phase, 997.0, 1.5f);
            CHECK (std::isfinite (limiter.process (buffer)));
            CHECK (allSamplesFinite (buffer));
            CHECK_LE (maxAbsSample (buffer), dbToGain (params.ceilingDb) * 1.001f);
        }
    }

    void testZeroLatencyLimiterClampsSamplePeakAtZeroDelay()
    {
        constexpr float kCeilingDb = -1.0f;
        const float ceilingLin = dbToGain (kCeilingDb);

        for (const double sr : { 44100.0, 48000.0, 96000.0, 192000.0 })
        {
            for (const int nch : { 1, 2 })
            {
                mkc::dsp::ZeroLatencyLimiter limiter;
                limiter.prepare (sr, nch, 64);
                mkc::dsp::ZeroLatencyLimiter::Params params;
                params.ceilingDb = kCeilingDb;
                limiter.setParams (params);
                CHECK (limiter.getLatencySamples() == 0);

                // Oversize block relative to prepared maxBlockSize: no slicing needed.
                juce::AudioBuffer<float> hot (nch, 512);
                for (int n = 0; n < hot.getNumSamples(); ++n)
                    for (int ch = 0; ch < nch; ++ch)
                        hot.setSample (ch, n, ((n / 17) & 1) ? 3.0f : -3.0f);

                const float gr = limiter.process (hot);
                CHECK_GT (gr, 1.0f);
                CHECK (allSamplesFinite (hot));
                for (int ch = 0; ch < nch; ++ch)
                    for (int n = 0; n < hot.getNumSamples(); ++n)
                        CHECK_LE (std::abs (hot.getSample (ch, n)), ceilingLin * 1.00001f);

                // Impulse below ceiling and below the startup threshold leaves at sample 0.
                mkc::dsp::ZeroLatencyLimiter fresh;
                fresh.prepare (sr, nch, 64);
                fresh.setParams (params);
                juce::AudioBuffer<float> impulse (nch, 64);
                impulse.clear();
                impulse.setSample (0, 0, 0.25f);
                fresh.process (impulse);
                CHECK_LE (std::abs (impulse.getSample (0, 0) - 0.25f), 1.0e-6f);
                for (int n = 1; n < impulse.getNumSamples(); ++n)
                    CHECK_LE (std::abs (impulse.getSample (0, n)), 1.0e-7f);
            }
        }
    }

    void testZeroLatencyLimiterStereoLinksAndReleases()
    {
        constexpr float kCeilingDb = -1.0f;
        const float ceilingLin = dbToGain (kCeilingDb);

        mkc::dsp::ZeroLatencyLimiter limiter;
        limiter.prepare (48000.0, 2, 256);
        mkc::dsp::ZeroLatencyLimiter::Params params;
        params.ceilingDb = kCeilingDb;
        params.releaseMs = 60.0f;
        limiter.setParams (params);

        juce::AudioBuffer<float> one (2, 1);
        one.setSample (0, 0, 2.0f);
        one.setSample (1, 0, 0.2f);
        limiter.process (one);

        const float leftGain  = one.getSample (0, 0) / 2.0f;
        const float rightGain = one.getSample (1, 0) / 0.2f;
        CHECK_LE (std::abs (one.getSample (0, 0)), ceilingLin * 1.00001f);
        CHECK_LE (std::abs (leftGain - rightGain), 1.0e-5f);
        CHECK_LT (rightGain, 0.5f);

        // ~501 ms of quiet input lets the 60 ms release approach unity.
        juce::AudioBuffer<float> quiet (2, 256);
        for (int block = 0; block < 94; ++block)
        {
            for (int n = 0; n < 256; ++n)
            {
                quiet.setSample (0, n, 0.1f);
                quiet.setSample (1, n, 0.1f);
            }
            limiter.process (quiet);
        }
        const float recoveredGain = quiet.getSample (0, 255) / 0.1f;
        CHECK_GT (recoveredGain, 0.999f);
        CHECK_LE (recoveredGain, 1.00001f);

        // A new peak during release still cannot cross the ceiling.
        juce::AudioBuffer<float> again (2, 1);
        again.setSample (0, 0, 4.0f);
        again.setSample (1, 0, -4.0f);
        limiter.process (again);
        CHECK_LE (std::abs (again.getSample (0, 0)), ceilingLin * 1.00001f);
        CHECK_LE (std::abs (again.getSample (1, 0)), ceilingLin * 1.00001f);
    }

    void testZeroLatencyLimiterIsBlockSizeInvariant()
    {
        // Strictly causal per-sample limiter: identical startup audio split across
        // different callback sizes (64 vs 512) must render identically.
        constexpr float kCeilingDb = -1.0f;
        constexpr int kTotalSamples = 1024;

        juce::AudioBuffer<float> src (2, kTotalSamples);
        for (int i = 0; i < kTotalSamples; ++i)
        {
            const float x = (i < 64)  ? 0.2f
                          : (i < 160) ? 0.8f
                          : (i < 320) ? 2.0f
                          :             0.1f;
            src.setSample (0, i, x);
            src.setSample (1, i, -0.5f * x);
        }

        auto renderAtBlockSize = [&] (int blockSize)
        {
            mkc::dsp::ZeroLatencyLimiter limiter;
            limiter.prepare (48000.0, 2, blockSize);
            mkc::dsp::ZeroLatencyLimiter::Params params;
            params.ceilingDb = kCeilingDb;
            params.releaseMs = 60.0f;
            limiter.setParams (params);

            juce::AudioBuffer<float> out (2, kTotalSamples);
            out.makeCopyOf (src);
            for (int off = 0; off < kTotalSamples; off += blockSize)
            {
                const int todo = std::min (blockSize, kTotalSamples - off);
                juce::AudioBuffer<float> slice (out.getArrayOfWritePointers(), 2, off, todo);
                limiter.process (slice);
            }
            return out;
        };

        const auto out64  = renderAtBlockSize (64);
        const auto out512 = renderAtBlockSize (512);
        CHECK (buffersMatch (out64, out512, 1.0e-6f));
        // Quiet sample 0 must not be retroactively trimmed by a louder sample 100.
        CHECK_LE (std::abs (out512.getSample (0, 0) - 0.2f), 1.0e-6f);
    }

    void testZeroLatencyLimiterDoesNotAllocateInProcess()
    {
        mkc::dsp::ZeroLatencyLimiter limiter;
        limiter.prepare (48000.0, 2, 256);
        mkc::dsp::ZeroLatencyLimiter::Params params;
        juce::AudioBuffer<float> buffer (2, 256);
        double phase = 0.0;
        fillSine (buffer, phase, 997.0, 1.5f);
        std::size_t allocations = 0;
        {
            ScopedRealtimeAllocationTrap trap;
            limiter.setParams (params);
            for (int b = 0; b < 32; ++b)
            {
                fillSine (buffer, phase, 997.0, 1.5f);
                limiter.process (buffer);
            }
            allocations = gRealtimeAllocationCount.load (std::memory_order_relaxed);
        }
        CHECK (allocations == 0);
    }

    void testZeroLatencyLimiterSanitizesHostileInput()
    {
        mkc::dsp::ZeroLatencyLimiter limiter;
        limiter.prepare (48000.0, 2, 64);
        mkc::dsp::ZeroLatencyLimiter::Params params;
        params.ceilingDb = -1.0f;
        limiter.setParams (params);

        juce::AudioBuffer<float> buffer (2, 4);
        buffer.setSample (0, 0, std::numeric_limits<float>::quiet_NaN());
        buffer.setSample (1, 0, std::numeric_limits<float>::infinity());
        buffer.setSample (0, 1, 1.0e20f);
        buffer.setSample (1, 1, -1.0e20f);
        buffer.setSample (0, 2, 3.0f);
        buffer.setSample (1, 2, -3.0f);
        buffer.setSample (0, 3, 0.0f);
        buffer.setSample (1, 3, 0.0f);

        limiter.process (buffer);
        CHECK (allSamplesFinite (buffer));
        for (int ch = 0; ch < 2; ++ch)
            for (int n = 0; n < 4; ++n)
                CHECK_LE (std::abs (buffer.getSample (ch, n)), dbToGain (-1.0f) * 1.00001f);
    }

    void testZeroLatencyLimiterInterSampleOvershootCharacterization()
    {
        // Not a guarantee. Prints what an 8x meter sees on known torture signals
        // and gates only a loose bound so regressions show up.
        constexpr float kCeilingDb = -1.0f;
        float worstDbtp = -120.0f;

        for (const int blockSize : { 32, 64, 128, 512 })
        {
            mkc::dsp::ZeroLatencyLimiter limiter;
            limiter.prepare (kSampleRate, 2, blockSize);
            mkc::dsp::ZeroLatencyLimiter::Params params;
            params.ceilingDb = kCeilingDb;
            limiter.setParams (params);

            juce::dsp::Oversampling<float> meter (
                2, 3, juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple, true, false);
            meter.initProcessing ((size_t) blockSize);

            juce::AudioBuffer<float> buffer (2, blockSize);
            std::uint32_t noise = 0x7e57da7au;
            const int blocksPerSecond = (int) (kSampleRate / blockSize);

            for (int block = 0; block < 4 * blocksPerSecond; ++block)
            {
                for (int n = 0; n < blockSize; ++n)
                {
                    const auto i = (std::int64_t) block * blockSize + n;
                    float x = 0.0f;
                    if (block < blocksPerSecond)
                        x = 0.0f;
                    else if (block < 2 * blocksPerSecond)
                        x = 4.0f * nextNoiseSample (noise);
                    else if (block < 3 * blocksPerSecond)
                        x = 2.0f * (float) std::sin (0.5 * kPi * (double) i + 0.25 * kPi);
                    else
                        x = ((i / 37) & 1) ? 1.0f : -1.0f;

                    buffer.setSample (0, n, x);
                    buffer.setSample (1, n, x);
                }

                limiter.process (buffer);
                CHECK (allSamplesFinite (buffer));

                juce::dsp::AudioBlock<float> block2 (buffer);
                const auto up = meter.processSamplesUp (block2);
                float maxTruePeak = 0.0f;
                for (size_t ch = 0; ch < up.getNumChannels(); ++ch)
                    for (size_t n = 0; n < up.getNumSamples(); ++n)
                        maxTruePeak = std::max (maxTruePeak, std::abs (up.getSample ((int) ch, (int) n)));
                const float dbtp = 20.0f * std::log10 (std::max (maxTruePeak, 1.0e-9f));
                worstDbtp = std::max (worstDbtp, dbtp);
                // Characterization only: 4x-overdriven clipped noise/square
                // content measures ~+4.35 dBTP at a -1 dBFS sample ceiling.
                // Gate at ceiling + 6 dB (+5.0 dBTP), ~0.65 dB above the
                // measured worst case, so regressions show up without
                // pretending this is a true-peak guarantee.
                CHECK_LE (dbtp, kCeilingDb + 6.0f);
            }
        }

        std::cout << "zero-latency limiter worst true peak: " << worstDbtp
                  << " dBTP (sample ceiling " << kCeilingDb << " dBFS)" << std::endl;
    }

    void testAgcGeneratedGainDirection()
    {
        struct AgcGeneratedResult
        {
            float lastGrDb = 0.0f;
            mkc::dsp::AgcLoop::Diagnostics diagnostics;
        };

        auto runAgcOnGenerated = [] (float gainDb, float targetLufs, bool speechLike)
        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 2);

            auto params = defaultAgcParams();
            params.targetLufs = targetLufs;
            params.attackMs = 80.0f;
            params.releaseMs = 250.0f;
            params.depth = 1.0f;
            params.gateLufs = -80.0f;
            params.dialogBias = 0.0f;
            agc.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            double phase = 0.0;
            float lastGrDb = 0.0f;
            constexpr int totalBlocks = (int) (kSampleRate * 4.0 / kBlockSize);

            for (int block = 0; block < totalBlocks; ++block)
            {
                if (speechLike)
                    fillSpeechLike (buffer, phase, dbToGain (gainDb));
                else
                    fillSine (buffer, phase, 997.0, dbToGain (gainDb));
                float* io[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
                lastGrDb = agc.process (io, buffer.getNumSamples());
            }

            const auto diagnostics = agc.getDiagnostics();
            CHECK (std::isfinite (diagnostics.modulationIndex));
            CHECK (std::isfinite (diagnostics.speechFrac));
            CHECK (std::isfinite (diagnostics.centerDominance));
            CHECK (std::isfinite (diagnostics.voiceScore));
            CHECK (std::isfinite (diagnostics.baselineLufs));
            CHECK (std::isfinite (diagnostics.levelerGrDb));
            CHECK (std::isfinite (diagnostics.hfFraction));
            CHECK (std::isfinite (diagnostics.applauseEvidence));
            CHECK (diagnostics.speechFrac >= 0.0f && diagnostics.speechFrac <= 1.0f);
            CHECK (diagnostics.centerDominance >= 0.0f && diagnostics.centerDominance <= 1.0f);

            return AgcGeneratedResult { lastGrDb, diagnostics };
        };

        const auto boosted = runAgcOnGenerated (-42.0f, -20.0f, true);
        CHECK_LT (boosted.lastGrDb, -6.0f);
        CHECK_GT (boosted.diagnostics.modulationIndex, 0.05f);

        const auto cut = runAgcOnGenerated (-6.0f, -30.0f, false);
        CHECK_GT (cut.lastGrDb, 6.0f);
    }

    void testAgcApplauseHoldsDialogScore()
    {
        auto makeAgc = []
        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 2);

            auto params = defaultAgcParams();
            params.attackMs = 80.0f;
            params.releaseMs = 250.0f;
            params.gateLufs = -80.0f;
            agc.setParams (params);
            return agc;
        };

        auto warmWithSpeech = [] (mkc::dsp::AgcLoop& agc)
        {
            juce::AudioBuffer<float> buffer (2, kBlockSize);
            double phase = 0.0;
            constexpr int totalBlocks = (int) (kSampleRate * 5.0 / kBlockSize);
            for (int block = 0; block < totalBlocks; ++block)
            {
                fillSpeechLike (buffer, phase, dbToGain (-24.0f));
                float* io[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
                agc.setSpectralFlatness (0.15f);
                agc.process (io, buffer.getNumSamples());
            }
        };

        auto applauseAgc = makeAgc();
        auto toneAgc = makeAgc();
        warmWithSpeech (applauseAgc);
        warmWithSpeech (toneAgc);

        const auto speechDiagnostics = applauseAgc.getDiagnostics();
        CHECK_GT (speechDiagnostics.voiceScore, 0.55f);
        CHECK (speechDiagnostics.dialogSectionActive);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double applauseClock = 0.0;
        std::uint32_t noiseState = 0x12345678u;
        double tonePhase = 0.0;
        constexpr int tailBlocks = (int) (kSampleRate * 2.0 / kBlockSize);
        for (int block = 0; block < tailBlocks; ++block)
        {
            fillApplauseLike (buffer, applauseClock, noiseState, dbToGain (-12.0f));
            float* applauseIo[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
            applauseAgc.setSpectralFlatness (1.0f);
            applauseAgc.process (applauseIo, buffer.getNumSamples());

            fillSine (buffer, tonePhase, 997.0, dbToGain (-12.0f));
            float* toneIo[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
            toneAgc.setSpectralFlatness (0.01f);
            toneAgc.process (toneIo, buffer.getNumSamples());
        }

        const auto applauseDiagnostics = applauseAgc.getDiagnostics();
        const auto toneDiagnostics = toneAgc.getDiagnostics();
        CHECK_LT (applauseDiagnostics.speechFrac, 0.70f);
        CHECK_GT (applauseDiagnostics.hfFraction, 0.22f);
        CHECK_GT (applauseDiagnostics.applauseEvidence, 0.55f);
        CHECK (applauseDiagnostics.applauseHoldActive);
        CHECK_GT (applauseDiagnostics.voiceScore, 0.50f);
        CHECK_LT (toneDiagnostics.voiceScore, 0.50f);
        CHECK_GT (applauseDiagnostics.voiceScore, toneDiagnostics.voiceScore + 0.20f);
    }

    void testAgcLavClapTrainDoesNotDragGainRide()
    {
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -18.0f;
        params.attackMs = 80.0f;
        params.releaseMs = 250.0f;
        params.maxBoostDb = 18.0f;
        params.maxCutDb = 24.0f;
        params.depth = 1.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        constexpr int speechBlocks = (int) (kSampleRate * 5.0 / kBlockSize);
        float speechGrDb = 0.0f;
        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-12.0f));
            agc.setSpectralFlatness (0.15f);
            speechGrDb = processAgcBlock (agc, buffer);
        }

        const auto speechDiagnostics = agc.getDiagnostics();
        CHECK (speechDiagnostics.dialogSectionActive);
        CHECK_GT (speechDiagnostics.voiceScore, 0.55f);

        double clapClock = 0.0;
        std::uint32_t noiseState = 0x2468ace0u;
        constexpr int clapBlocks = (int) (kSampleRate * 8.0 / kBlockSize);
        float maxAdditionalCutDb = 0.0f;
        for (int block = 0; block < clapBlocks; ++block)
        {
            const double blockStart = clapClock;
            fillLavClapTrain (buffer, clapClock, noiseState, 8.0f);
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const double sampleClock = blockStart + (double) n;
                const float bed = dbToGain (-24.0f)
                    * (0.55f * (float) std::sin (2.0 * kPi * 73.0 * sampleClock / kSampleRate)
                       + 0.35f * (float) std::sin (2.0 * kPi * 997.0 * sampleClock / kSampleRate));
                buffer.addSample (0, n, bed);
                buffer.addSample (1, n, 0.85f * bed);
            }
            agc.setSpectralFlatness (1.0f);
            const float grDb = processAgcBlock (agc, buffer);
            maxAdditionalCutDb = std::max (maxAdditionalCutDb, grDb - speechGrDb);
        }

        const auto clapDiagnostics = agc.getDiagnostics();
        CHECK (clapDiagnostics.applauseHoldActive);
        CHECK (clapDiagnostics.dialogSectionActive);
        CHECK_GT (clapDiagnostics.applauseEvidence, 0.55f);
        CHECK_LT (maxAdditionalCutDb, 2.0f);

        float recoveredGrDb = 0.0f;
        constexpr int recoveryBlocks = (int) (kSampleRate * 2.0 / kBlockSize);
        for (int block = 0; block < recoveryBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            recoveredGrDb = processAgcBlock (agc, buffer);
        }

        CHECK_LT (std::abs (recoveredGrDb - speechGrDb), 1.5f);
        CHECK (agc.getDiagnostics().dialogSectionActive);
    }

    void testAgcKickSnareGrooveDoesNotActLikeApplause()
    {
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -18.0f;
        params.attackMs = 80.0f;
        params.releaseMs = 250.0f;
        params.maxBoostDb = 18.0f;
        params.maxCutDb = 24.0f;
        params.depth = 1.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double musicPhase = 0.0;
        constexpr int musicBlocks = (int) (kSampleRate * 8.0 / kBlockSize);
        float preGrooveGrDb = 0.0f;
        for (int block = 0; block < musicBlocks; ++block)
        {
            fillSine (buffer, musicPhase, 997.0, dbToGain (-18.0f));
            agc.setSpectralFlatness (0.01f);
            preGrooveGrDb = processAgcBlock (agc, buffer);
        }

        CHECK (! agc.getDiagnostics().dialogSectionActive);

        double grooveClock = 0.0;
        std::uint32_t noiseState = 0x13579bdfu;
        constexpr int grooveBlocks = (int) (kSampleRate * 8.0 / kBlockSize);
        bool sawApplauseHold = false;
        float postGrooveGrDb = preGrooveGrDb;
        for (int block = 0; block < grooveBlocks; ++block)
        {
            fillKickSnareGroove (buffer, grooveClock, noiseState, dbToGain (-10.0f));
            agc.setSpectralFlatness (0.02f);
            postGrooveGrDb = processAgcBlock (agc, buffer);
            sawApplauseHold = sawApplauseHold || agc.getDiagnostics().applauseHoldActive;
        }

        CHECK (! sawApplauseHold);
        CHECK (! agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (std::abs (postGrooveGrDb - preGrooveGrDb), 0.25f);
    }

    void testAgcSparseDrumImpulsesDoNotGetLifted()
    {
        mkc::dsp::AgcLoop agc;
        mkc::dsp::SpectralFlatness flatness;
        agc.prepare (kSampleRate, 2);
        flatness.prepare (kSampleRate);

        auto params = defaultAgcParams();
        params.targetLufs = -14.0f;
        params.attackMs = 80.0f;
        params.releaseMs = 250.0f;
        params.maxBoostDb = 15.0f;
        params.maxCutDb = 24.0f;
        params.depth = 0.7f;
        params.gateLufs = -55.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        constexpr int hitPeriodSamples = (int) (kSampleRate * 0.5);
        constexpr int hitLengthSamples = 800;
        constexpr int totalBlocks = (int) (kSampleRate * 12.0 / kBlockSize);

        float minGrDb = 0.0f;
        float maxGrDb = 0.0f;
        bool sawDialog = false;
        bool sawApplauseHold = false;

        for (int block = 0; block < totalBlocks; ++block)
        {
            const int blockStartSample = block * kBlockSize;
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const int hitPos = (blockStartSample + n) % hitPeriodSamples;
                const float x = (hitPos < hitLengthSamples) ? 0.8f : 0.0f;
                buffer.setSample (0, n, x);
                buffer.setSample (1, n, x);
            }

            float* io[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
            flatness.process (io, buffer.getNumSamples());
            agc.setSpectralFlatness (flatness.getFlatness(), flatness.getContrast());
            agc.setNeuralVoiceProbs (flatness.getNeuralProbs());
            const float grDb = agc.process (io, buffer.getNumSamples());
            minGrDb = std::min (minGrDb, grDb);
            maxGrDb = std::max (maxGrDb, grDb);
            sawDialog = sawDialog || agc.getDiagnostics().dialogSectionActive;
            sawApplauseHold = sawApplauseHold || agc.getDiagnostics().applauseHoldActive;
        }

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            const auto diagnostics = agc.getDiagnostics();
            std::cout << "Sparse drum impulse AGC"
                      << " minGrDb=" << minGrDb
                      << " maxGrDb=" << maxGrDb
                      << " voiceScore=" << diagnostics.voiceScore
                      << " speechFrac=" << diagnostics.speechFrac
                      << " applauseEvidence=" << diagnostics.applauseEvidence
                      << " dialog=" << diagnostics.dialogSectionActive
                      << '\n';
        }

        CHECK_GT (minGrDb, -0.5f);
        CHECK_LT (maxGrDb, 1.5f);
        CHECK (! sawDialog);
        CHECK (! sawApplauseHold);
        CHECK_LT (agc.getDiagnostics().voiceScore, 0.30f);
    }

    void testAgcDenseMusicBelowTargetGetsUsefulLift()
    {
        struct MusicResult
        {
            float boostDb = 0.0f;
            mkc::dsp::AgcLoop::Diagnostics diagnostics;
        };

        enum class MusicTexture
        {
            denseChorus,
            sparseVerse,
            sustainedBed
        };

        auto runMusic = [] (MusicTexture texture)
        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 2);

            auto params = defaultAgcParams();
            params.targetLufs = -14.0f;
            params.attackMs = 80.0f;
            params.releaseMs = 250.0f;
            params.depth = 0.7f;
            params.maxBoostDb = 15.0f;
            params.maxCutDb = 24.0f;
            params.gateLufs = -80.0f;
            params.dialogBias = 0.0f;
            agc.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            double phase = 0.0;
            std::uint32_t noiseState = 0xdecafbadu;
            float grDb = 0.0f;
            constexpr int totalBlocks = (int) (kSampleRate * 8.0 / kBlockSize);

            for (int block = 0; block < totalBlocks; ++block)
            {
                if (texture == MusicTexture::denseChorus)
                {
                    fillDenseChorusLike (buffer, phase, noiseState, dbToGain (-15.0f));
                    agc.setSpectralFlatness (0.08f);
                }
                else if (texture == MusicTexture::sparseVerse)
                {
                    fillSparseVerseLike (buffer, phase, noiseState, dbToGain (-15.0f));
                    agc.setSpectralFlatness (0.04f);
                }
                else
                {
                    fillSine (buffer, phase, 440.0, dbToGain (-30.0f));
                    agc.setSpectralFlatness (0.01f);
                }

                grDb = processAgcBlock (agc, buffer);
            }

            CHECK (! agc.getDiagnostics().dialogSectionActive);
            return MusicResult { -grDb, agc.getDiagnostics() };
        };

        const auto dense = runMusic (MusicTexture::denseChorus);
        const auto sparse = runMusic (MusicTexture::sparseVerse);
        const auto bed = runMusic (MusicTexture::sustainedBed);

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            auto printMusic = [] (const char* label, const MusicResult& result)
            {
                std::cout << label
                          << " boostDb=" << result.boostDb
                          << " mod=" << result.diagnostics.modulationIndex
                          << " speechFrac=" << result.diagnostics.speechFrac
                          << " center=" << result.diagnostics.centerDominance
                          << " voiceScore=" << result.diagnostics.voiceScore
                          << " presence=" << result.diagnostics.presence
                          << " sparseness=" << result.diagnostics.sparseness
                          << '\n';
            };

            printMusic ("Dense chorus synthetic", dense);
            printMusic ("Sparse verse synthetic", sparse);
            printMusic ("Sustained bed synthetic", bed);
        }

        CHECK_GT (dense.boostDb, 3.0f);
        CHECK_LT (sparse.boostDb, dense.boostDb - 0.75f);
        CHECK_LT (bed.boostDb, 2.0f);
        CHECK_GT (dense.boostDb, bed.boostDb + 1.5f);
        CHECK_GT (sparse.boostDb, bed.boostDb + 0.2f);
    }

    void testAgcNearMusicErrorGetsLessPullThanFar()
    {
        // Chorus sitting 1–3 LU off TRGT should keep impact; a chorus
        // 8+ LU low should still recover. Same texture, two input levels.
        auto runChorus = [] (float inputDb) -> float
        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 2);

            auto params = defaultAgcParams();
            params.targetLufs = -14.0f;
            params.attackMs = 80.0f;
            params.releaseMs = 250.0f;
            params.depth = 0.8f;
            params.maxBoostDb = 15.0f;
            params.gateLufs = -80.0f;
            params.dialogBias = 0.0f;
            agc.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            double phase = 0.0;
            std::uint32_t noiseState = 0x6eaa11u;
            float grDb = 0.0f;
            constexpr int totalBlocks = (int) (kSampleRate * 8.0 / kBlockSize);
            for (int block = 0; block < totalBlocks; ++block)
            {
                fillDenseChorusLike (buffer, phase, noiseState, dbToGain (inputDb));
                agc.setSpectralFlatness (0.08f);
                grDb = processAgcBlock (agc, buffer);
            }

            CHECK (! agc.getDiagnostics().dialogSectionActive);
            return -grDb;
        };

        const float nearBoost = runChorus (-6.0f);
        const float farBoost  = runChorus (-15.0f);
        CHECK_GT (farBoost, 3.0f);
        CHECK_LT (nearBoost, farBoost - 1.0f);
    }

    void testAgcSpokenSitFollowsRecentMusicLevel()
    {
        // After a hot chorus, spoken takes less Voice Bias (sit closer
        // to the band). After a chorus already at TRGT, spoken that's
        // near sit takes a hair more. Same speech, two music levels.
        auto run = [] (float chorusDb) -> float
        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 2);

            auto params = defaultAgcParams();
            params.targetLufs = -14.0f;
            params.attackMs = 80.0f;
            params.releaseMs = 250.0f;
            params.depth = 0.8f;
            params.dialogBias = 5.0f;
            params.gateLufs = -80.0f;
            agc.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            double musicClock = 0.0;
            double speechPhase = 0.0;
            std::uint32_t noiseState = 0x51e11e55u;
            constexpr int prerollBlocks = (int) (kSampleRate * 12.0 / kBlockSize);
            constexpr int speechBlocks = (int) (kSampleRate * 10.0 / kBlockSize);

            for (int block = 0; block < prerollBlocks; ++block)
            {
                fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (chorusDb));
                agc.setSpectralFlatness (0.08f);
                processAgcBlock (agc, buffer);
            }

            for (int block = 0; block < speechBlocks; ++block)
            {
                fillSpeechLike (buffer, speechPhase, dbToGain (-20.0f));
                agc.setSpectralFlatness (0.15f);
                processAgcBlock (agc, buffer);
            }

            CHECK (agc.getDiagnostics().dialogSectionActive);
            return agc.getLastBiasDb();
        };

        const float hotBias = run (0.0f);
        const float atTargetBias = run (-14.0f);

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
            std::cout << "spoken sit vs music: hotBias=" << hotBias
                      << " atTargetBias=" << atTargetBias << '\n';

        CHECK_GT (atTargetBias, 3.5f);
        CHECK_LT (hotBias, atTargetBias - 0.6f);
    }

    void testAgcHotMusicBiasCompensationSettlesBackToKnob()
    {
        // A hot chorus cushions the initial handoff into speech (~4.8–5.8 LU
        // on a 7.0 knob), then relaxes over ~30–45 s so the speaker and the
        // VOICE meter return to the operator's 7.0 setting instead of
        // staying pinned near ~5 for the rest of the show.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -14.0f;
        params.attackMs = 200.0f;
        params.releaseMs = 700.0f;
        params.depth = 0.8f;
        params.dialogBias = 7.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double musicClock = 0.0;
        double speechPhase = 0.0;
        std::uint32_t noiseState = 0x51e11e55u;

        constexpr int hotChorusBlocks = (int) (kSampleRate * 12.0 / kBlockSize);
        for (int block = 0; block < hotChorusBlocks; ++block)
        {
            fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (0.0f));
            agc.setSpectralFlatness (0.08f);
            processAgcBlock (agc, buffer);
        }

        float biasAt8s = 0.0f;
        bool dialogAt8s = false;
        float biasAt45s = 0.0f;
        float biasAt75s = 0.0f;
        constexpr int block8s  = (int) (kSampleRate * 8.0 / kBlockSize);
        constexpr int block45s = (int) (kSampleRate * 45.0 / kBlockSize);
        constexpr int totalSpeechBlocks = (int) (kSampleRate * 75.0 / kBlockSize);

        for (int block = 0; block < totalSpeechBlocks; ++block)
        {
            // Show-level speech near sit so baselineLufs converges without
            // ongoing sparseness relief masking the knob target.
            fillSpeechLike (buffer, speechPhase, dbToGain (-12.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);

            if (block + 1 == block8s)
            {
                biasAt8s = agc.getLastBiasDb();
                dialogAt8s = agc.getDiagnostics().dialogSectionActive;
            }
            else if (block + 1 == block45s)
                biasAt45s = agc.getLastBiasDb();
        }
        biasAt75s = agc.getLastBiasDb();

        // Short-swell (< 2.5 s) regression guard: a 1.0 s hot stinger must not
        // plant a full hot anchor (catches regressions back to 0.40 s attack).
        mkc::dsp::AgcLoop agcShort;
        agcShort.prepare (kSampleRate, 2);
        agcShort.setParams (params);
        double shortMusicClock = 0.0;
        double shortSpeechPhase = 0.0;
        std::uint32_t shortNoiseState = 0x51e11e55u;
        constexpr int shortSwellBlocks = (int) (kSampleRate * 1.0 / kBlockSize);
        for (int block = 0; block < shortSwellBlocks; ++block)
        {
            fillDenseChorusLike (buffer, shortMusicClock, shortNoiseState, dbToGain (0.0f));
            agcShort.setSpectralFlatness (0.08f);
            processAgcBlock (agcShort, buffer);
        }
        float shortSwellBiasAt8s = 0.0f;
        for (int block = 0; block < block8s; ++block)
        {
            fillSpeechLike (buffer, shortSpeechPhase, dbToGain (-12.0f));
            agcShort.setSpectralFlatness (0.15f);
            processAgcBlock (agcShort, buffer);
        }
        shortSwellBiasAt8s = agcShort.getLastBiasDb();

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            std::cout << "hot music bias decay: at8s=" << biasAt8s
                      << " shortSwellAt8s=" << shortSwellBiasAt8s
                      << " at45s=" << biasAt45s
                      << " at75s=" << biasAt75s << '\n';
        }

        CHECK (dialogAt8s);
        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (biasAt8s, 4.0f);
        CHECK_LT (biasAt8s, 6.2f);
        CHECK_GT (shortSwellBiasAt8s, biasAt8s + 0.35f);
        CHECK_GT (biasAt45s, 6.4f);
        CHECK_GT (biasAt75s, 6.8f);
        CHECK_LT (biasAt75s, 7.15f);
    }

    void testAgcMusicAnchorHandoffAndDecay()
    {
        auto makeAgc = [] (float gateLufs)
        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 2);
            auto params = defaultAgcParams();
            params.targetLufs = -14.0f;
            params.attackMs = 200.0f;
            params.releaseMs = 700.0f;
            params.depth = 0.8f;
            params.dialogBias = 7.0f;
            params.gateLufs = gateLufs;
            agc.setParams (params);
            return agc;
        };

        juce::AudioBuffer<float> buffer (2, kBlockSize);

        // 1. Stale hot anchor must clear during a long sermon so brief
        //    at-target walk-out music cannot re-arm the old hot anchor.
        {
            auto agc = makeAgc (-40.0f);
            double musicClock = 0.0, speechPhase = 0.0;
            std::uint32_t noiseState = 0x51e11e55u;
            for (int b = 0; b < (int) (kSampleRate * 12.0 / kBlockSize); ++b)
            {
                fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (0.0f));
                agc.setSpectralFlatness (0.08f);
                processAgcBlock (agc, buffer);
            }
            const double plantedHotAnchor = agc.getMusicAnchorLufsForTest();
            CHECK_GT (plantedHotAnchor, -11.5);
            CHECK_GT (agc.getMusicAnchorWeightForTest(), 0.90f);

            // 190 s of speech (~9.5 time constants) clears weight + stale anchor.
            for (int b = 0; b < (int) (kSampleRate * 190.0 / kBlockSize); ++b)
            {
                fillSpeechLike (buffer, speechPhase, dbToGain (-12.0f));
                agc.setSpectralFlatness (0.15f);
                processAgcBlock (agc, buffer);
            }
            CHECK_LE (agc.getMusicAnchorWeightForTest(), 1.0e-6f);
            CHECK_LT (agc.getMusicAnchorLufsForTest(), -80.0);

            // 6 s of at-target walk-out music (~-14.5 LUFS): enough to exit
            // dialogSectionActive via bandOnset and plant a fresh anchor.
            // Assert it actually seeded (non-vacuous) AND stayed <= -13.5 LUFS.
            for (int b = 0; b < (int) (kSampleRate * 6.0 / kBlockSize); ++b)
            {
                fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (-6.5f));
                agc.setSpectralFlatness (0.08f);
                processAgcBlock (agc, buffer);
            }
            CHECK_GT (agc.getMusicAnchorWeightForTest(), 0.25f);
            CHECK_GT (agc.getMusicAnchorLufsForTest(), -20.0);
            CHECK_LE (agc.getMusicAnchorLufsForTest(), -13.5);
        }

        // 2. Pre-dialog dead air (< 20 s) preserves the handoff cushion;
        //    sustained dead air (>= 20 s) decays it out.
        {
            auto agc = makeAgc (-40.0f);
            double musicClock = 0.0;
            std::uint32_t noiseState = 0x51e11e55u;
            for (int b = 0; b < (int) (kSampleRate * 12.0 / kBlockSize); ++b)
            {
                fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (0.0f));
                agc.setSpectralFlatness (0.08f);
                processAgcBlock (agc, buffer);
            }
            const float wPlanted = agc.getMusicAnchorWeightForTest();
            CHECK_GT (wPlanted, 0.90f);

            buffer.clear();
            for (int b = 0; b < (int) (kSampleRate * 8.0 / kBlockSize); ++b)
                processAgcBlock (agc, buffer);
            CHECK (agc.isGated());
            CHECK (! agc.getDiagnostics().dialogSectionActive);
            CHECK_GT (agc.getMusicAnchorWeightForTest(), wPlanted * 0.98f);

            for (int b = 0; b < (int) (kSampleRate * 25.0 / kBlockSize); ++b)
                processAgcBlock (agc, buffer);
            CHECK_LT (agc.getMusicAnchorWeightForTest(), wPlanted * 0.70f);
        }

        // 3. In-dialog 1-4 s gated pauses decay musicAnchorWeight in wall-clock time.
        {
            auto agc = makeAgc (-40.0f);
            double musicClock = 0.0, speechPhase = 0.0;
            std::uint32_t noiseState = 0x51e11e55u;
            for (int b = 0; b < (int) (kSampleRate * 12.0 / kBlockSize); ++b)
            {
                fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (0.0f));
                agc.setSpectralFlatness (0.08f);
                processAgcBlock (agc, buffer);
            }
            for (int b = 0; b < (int) (kSampleRate * 6.0 / kBlockSize); ++b)
            {
                fillSpeechLike (buffer, speechPhase, dbToGain (-12.0f));
                agc.setSpectralFlatness (0.15f);
                processAgcBlock (agc, buffer);
            }
            CHECK (agc.getDiagnostics().dialogSectionActive);
            const float wBeforePause = agc.getMusicAnchorWeightForTest();
            CHECK_GT (wBeforePause, 0.40f);

            buffer.clear();
            for (int b = 0; b < (int) (kSampleRate * 4.0 / kBlockSize); ++b)
                processAgcBlock (agc, buffer);
            CHECK_LT (agc.getMusicAnchorWeightForTest(), wBeforePause * 0.88f);
        }

        // 4. Mid-dialog applause hold must not freeze musicAnchorWeight decay.
        {
            auto agc = makeAgc (-40.0f);
            double musicClock = 0.0, speechPhase = 0.0;
            std::uint32_t noiseState = 0x51e11e55u;
            for (int b = 0; b < (int) (kSampleRate * 12.0 / kBlockSize); ++b)
            {
                fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (0.0f));
                agc.setSpectralFlatness (0.08f);
                processAgcBlock (agc, buffer);
            }
            for (int b = 0; b < (int) (kSampleRate * 6.0 / kBlockSize); ++b)
            {
                fillSpeechLike (buffer, speechPhase, dbToGain (-12.0f));
                agc.setSpectralFlatness (0.15f);
                processAgcBlock (agc, buffer);
            }
            CHECK (agc.getDiagnostics().dialogSectionActive);
            float wAtHoldStart = -1.0f;
            float wAtHoldEnd = -1.0f;
            int holdBlocks = 0;
            std::uint32_t clapRng = 0x12345678u;
            for (int b = 0; b < (int) (kSampleRate * 6.0 / kBlockSize); ++b)
            {
                for (int n = 0; n < kBlockSize; ++n)
                {
                    clapRng = clapRng * 1664525u + 1013904223u;
                    const float white = ((float) (clapRng >> 8) / 8388608.0f - 1.0f) * dbToGain (-12.0f);
                    buffer.setSample (0, n, white);
                    buffer.setSample (1, n, white);
                }
                agc.setSpectralFlatness (0.60f);
                processAgcBlock (agc, buffer);
                if (agc.getDiagnostics().applauseHoldActive)
                {
                    if (wAtHoldStart < 0.0f)
                        wAtHoldStart = agc.getMusicAnchorWeightForTest();
                    wAtHoldEnd = agc.getMusicAnchorWeightForTest();
                    ++holdBlocks;
                }
            }
            CHECK_GT (holdBlocks, (int) (kSampleRate * 4.0 / kBlockSize));
            CHECK_LT (wAtHoldEnd, wAtHoldStart * 0.85f);
        }
    }

    void testAgcOrchestralMidBandEnsembleDoesNotEngageVoiceOffset()
    {
        // Orchestral march / chorale (Pomp and Circumstance failure mode):
        // brass + strings + woodwinds live almost entirely in 150 Hz–3.8 kHz
        // (no <80 Hz kick/sub, no >5 kHz rock cymbals → speechFrac > 0.89),
        // and multi-voice ensemble detuning + hall wash fill 500–4k densely
        // enough to open flatGate (>0.05) through the real FFT. Must not
        // false-trigger Voice Offset in either stereo or mono playback.
        auto runOrchestra = [] (bool monoFeed, bool useNeural)
        {
            mkc::dsp::AgcLoop agc;
            mkc::dsp::SpectralFlatness flatness;
            agc.prepare (kSampleRate, 2);
            flatness.prepare (kSampleRate);

            auto params = defaultAgcParams();
            params.targetLufs = -14.0f;
            params.dialogBias = 7.0f;
            params.gateLufs = -55.0f;
            agc.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            double sampleClock = 0.0;
            std::uint32_t noiseL = 0x2468ace1u;
            std::uint32_t noiseR = 0x13579bdfu;
            float bpL = 0.0f, bpR = 0.0f;
            float lp1L = 0.0f, lp1R = 0.0f;
            float lp2L = 0.0f, lp2R = 0.0f;
            float lp3L = 0.0f, lp3R = 0.0f;

            // Band-limited hall/bowing ensemble wash inside 600–2200 Hz (3-pole
            // roll-off) plus treble-register strings/brass/winds so K-weighted
            // speechFrac sits >0.90 and FFT flatness clears 0.05, hitting the
            // exact regime that defeated musicGate and flatGate before this fix.
            const float hpWash = (float) std::exp (-2.0 * kPi * 700.0 / kSampleRate);
            const float lpWash = (float) std::exp (-2.0 * kPi * 1700.0 / kSampleRate);
            float prevWashL = 0.0f, prevWashR = 0.0f;

            constexpr double chordRoots[4] { 523.25, 587.33, 659.25, 698.46 };
            constexpr int barSamples = (int) (kSampleRate * 1.2);
            constexpr int totalBlocks = (int) (kSampleRate * 14.0 / kBlockSize);

            float maxBiasDb = 0.0f;
            bool sawDialogSection = false;

            for (int block = 0; block < totalBlocks; ++block)
            {
                for (int n = 0; n < kBlockSize; ++n)
                {
                    const double t = sampleClock / kSampleRate;
                    const int barIdx = ((int) sampleClock / barSamples) & 3;
                    const int barPos = ((int) sampleClock) % barSamples;
                    const double root = chordRoots[barIdx];

                    // Gentle legato swell across each bar (typical orchestral phrasing).
                    const float barPhase = (float) barPos / (float) barSamples;
                    const float swell = 0.72f + 0.28f * std::sin ((float) kPi * barPhase);
                    const double vib1 = 1.0 + 0.004 * std::sin (2.0 * kPi * 5.1 * t);
                    const double vib2 = 1.0 + 0.004 * std::sin (2.0 * kPi * 5.6 * t + 1.1);

                    float brassStringsL = 0.0f;
                    float brassStringsR = 0.0f;
                    constexpr double ratios[6] { 1.0, 1.25, 1.5, 2.0, 2.5, 3.0 };
                    constexpr float amps[6] { 0.30f, 0.24f, 0.26f, 0.20f, 0.14f, 0.10f };
                    for (int h = 0; h < 6; ++h)
                    {
                        const double fL = root * ratios[h] * vib1;
                        const double fR = root * ratios[h] * 1.003 * vib2;
                        brassStringsL += amps[h] * (float) (
                            std::sin (2.0 * kPi * fL * t + 0.3 * h)
                          + 0.35 * std::sin (2.0 * kPi * fL * t + 0.7 * h));
                        brassStringsR += amps[h] * (float) (
                            std::sin (2.0 * kPi * fR * t + 1.2 + 0.5 * h)
                          + 0.35 * std::sin (2.0 * kPi * fR * t + 0.4 + 0.9 * h));
                    }

                    const float wL = nextNoiseSample (noiseL);
                    const float wR = nextNoiseSample (noiseR);
                    bpL = hpWash * (bpL + wL - prevWashL);
                    prevWashL = wL;
                    lp1L = (1.0f - lpWash) * bpL  + lpWash * lp1L;
                    lp2L = (1.0f - lpWash) * lp1L + lpWash * lp2L;
                    lp3L = (1.0f - lpWash) * lp2L + lpWash * lp3L;
                    bpR = hpWash * (bpR + wR - prevWashR);
                    prevWashR = wR;
                    lp1R = (1.0f - lpWash) * bpR  + lpWash * lp1R;
                    lp2R = (1.0f - lpWash) * lp1R + lpWash * lp2R;
                    lp3R = (1.0f - lpWash) * lp2R + lpWash * lp3R;

                    const float g = dbToGain (-16.0f) * swell;
                    float outL = g * (0.75f * brassStringsL + 0.25f * brassStringsR + 0.45f * lp3L);
                    float outR = g * (0.25f * brassStringsL + 0.75f * brassStringsR + 0.45f * lp3R);
                    if (monoFeed)
                    {
                        const float mono = 0.5f * (outL + outR);
                        outL = mono;
                        outR = mono;
                    }

                    buffer.setSample (0, n, outL);
                    buffer.setSample (1, n, outR);
                    sampleClock += 1.0;
                }

                const float* const* rd = buffer.getArrayOfReadPointers();
                flatness.process (rd, kBlockSize, 2);
                agc.setSpectralFlatness (flatness.getFlatness(), flatness.getContrast());
                if (useNeural)
                    agc.setNeuralVoiceProbs (flatness.getNeuralProbs());
                processAgcBlock (agc, buffer);

                maxBiasDb = std::max (maxBiasDb, agc.getLastBiasDb());
                sawDialogSection = sawDialogSection || agc.getDiagnostics().dialogSectionActive;
            }

            const auto diag = agc.getDiagnostics();
            if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
            {
                std::cout << "orchestral (" << (monoFeed ? "mono" : "stereo") << ")"
                          << " speechFrac=" << diag.speechFrac
                          << " flat=" << flatness.getFlatness()
                          << " contrast=" << flatness.getContrast()
                          << " mod=" << diag.modulationIndex
                          << " gapDepth=" << diag.gapDepth
                          << " score=" << diag.voiceScore
                          << " maxBias=" << maxBiasDb << '\n';
            }

            // Guard against a vacuous pass: the fixture must genuinely hit
            // the mid-band + broadband-flat + open-contrast regime that
            // defeated musicGate, flatGate, and contrastGate, proving
            // sungModGate (scalar) and NeuralVad (neural) reject it.
            CHECK_GT (diag.speechFrac, 0.89f);
            CHECK_GT (flatness.getFlatness(), 0.055f);
            CHECK_GT (flatness.getContrast(), 0.022f);
            CHECK_LT (diag.modulationIndex, 0.25f);
            CHECK (! sawDialogSection);
            CHECK_LT (maxBiasDb, 0.25f);
            CHECK_LT (agc.getLastBiasDb(), 0.10f);
        };

        runOrchestra (false, true);
        runOrchestra (true,  true);
        runOrchestra (false, false);
        runOrchestra (true,  false);
    }

    void testAgcSungVerseGetsLessBoostThanSpeech()
    {
        struct SungVsSpeechResult
        {
            float lastGrDb = 0.0f;
            mkc::dsp::AgcLoop::Diagnostics diagnostics;
        };

        auto run = [] (bool sungOverPiano) -> SungVsSpeechResult
        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 2);

            auto params = defaultAgcParams();
            params.targetLufs = -14.0f;
            params.attackMs = 80.0f;
            params.releaseMs = 250.0f;
            params.depth = 0.8f;
            params.dialogBias = 5.0f;
            params.gateLufs = -80.0f;
            agc.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            double musicClock = 0.0;
            double voicePhase = 0.0;
            double pianoClock = 0.0;
            std::uint32_t noiseState = 0x51e11e55u;
            float lastGrDb = 0.0f;
            // Spoken lift is the cold-dialog case Michael wants to keep.
            // Piano+vocal at Mosaic 14:08 sits after a chorus, so only
            // the sung path prerolls music to raise musicCtx.
            constexpr int prerollBlocks = (int) (kSampleRate * 14.0 / kBlockSize);
            constexpr int totalBlocks = (int) (kSampleRate * 8.0 / kBlockSize);

            if (sungOverPiano)
            {
                for (int block = 0; block < prerollBlocks; ++block)
                {
                    fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (-15.0f));
                    agc.setSpectralFlatness (0.08f);
                    processAgcBlock (agc, buffer);
                }
            }

            for (int block = 0; block < totalBlocks; ++block)
            {
                if (sungOverPiano)
                {
                    fillPianoLike (buffer, pianoClock, dbToGain (-22.0f));
                    addHeldVowelLike (buffer, voicePhase, dbToGain (-18.0f));
                    agc.setSpectralFlatness (0.04f, 0.025f);
                }
                else
                {
                    fillSpeechLike (buffer, voicePhase, dbToGain (-24.0f));
                    agc.setSpectralFlatness (0.08f, 0.045f);
                }
                lastGrDb = processAgcBlock (agc, buffer);
            }

            return { lastGrDb, agc.getDiagnostics() };
        };

        const auto speech = run (false);
        const auto sung = run (true);

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            auto print = [] (const char* label, const SungVsSpeechResult& result)
            {
                std::cout << label
                          << " gr=" << result.lastGrDb
                          << " gapDepth=" << result.diagnostics.gapDepth
                          << " mod=" << result.diagnostics.modulationIndex
                          << " speechFrac=" << result.diagnostics.speechFrac
                          << " score=" << result.diagnostics.voiceScore
                          << " section=" << result.diagnostics.dialogSectionActive
                          << " sparseness=" << result.diagnostics.sparseness
                          << '\n';
            };
            print ("Cold speech", speech);
            print ("Post-chorus piano+vowel", sung);
        }

        CHECK_LT (speech.lastGrDb, -4.0f);
        CHECK_GT (sung.lastGrDb, speech.lastGrDb + 1.5f);
    }

    void testAgcDialogToWalkOnWithNatsReleasesSection()
    {
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);
        agc.setParams (defaultAgcParams());

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        std::uint32_t noiseState = 0x7a17c9edu;
        constexpr int speechBlocks = (int) (kSampleRate * 7.0 / kBlockSize);

        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-12.0f));
            addNatMicWash (buffer, noiseState, dbToGain (-28.0f));
            agc.setSpectralFlatness (0.06f);
            processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (agc.getLastBiasDb(), 3.0f);

        double musicClock = 0.0;
        double releaseSec = -1.0;
        double biasBelowTwoSec = -1.0;
        float finalBiasDb = agc.getLastBiasDb();
        float finalGrDb = 0.0f;
        constexpr int musicBlocks = (int) (kSampleRate * 8.0 / kBlockSize);

        for (int block = 0; block < musicBlocks; ++block)
        {
            fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (-12.0f));
            addNatMicWash (buffer, noiseState, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.14f);
            finalGrDb = processAgcBlock (agc, buffer);

            const double elapsedSec = (double) ((block + 1) * kBlockSize) / kSampleRate;
            const auto diagnostics = agc.getDiagnostics();
            finalBiasDb = agc.getLastBiasDb();

            if (releaseSec < 0.0 && ! diagnostics.dialogSectionActive)
                releaseSec = elapsedSec;
            if (biasBelowTwoSec < 0.0 && finalBiasDb < 2.0f)
                biasBelowTwoSec = elapsedSec;
        }

        CHECK_GT (releaseSec, 0.0);
        CHECK_LT (releaseSec, 2.0);
        CHECK_GT (biasBelowTwoSec, 0.0);
        CHECK_LT (biasBelowTwoSec, 6.0);
        CHECK (! agc.getDiagnostics().dialogSectionActive);
        CHECK_LT (finalBiasDb, 1.0f);
        CHECK (std::isfinite (finalGrDb));
    }

    void testAgcDialogToQuietPianoIntroReleasesSection()
    {
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);
        agc.setParams (defaultAgcParams());

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        constexpr int speechBlocks = (int) (kSampleRate * 7.0 / kBlockSize);

        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);

        double pianoClock = 0.0;
        double releaseSec = -1.0;
        constexpr int pianoBlocks = (int) (kSampleRate * 4.0 / kBlockSize);

        for (int block = 0; block < pianoBlocks; ++block)
        {
            fillPianoLike (buffer, pianoClock, dbToGain (-22.0f));
            agc.setSpectralFlatness (0.00f, 0.004f);
            processAgcBlock (agc, buffer);

            const double elapsedSec = (double) ((block + 1) * kBlockSize) / kSampleRate;
            if (releaseSec < 0.0 && ! agc.getDiagnostics().dialogSectionActive)
                releaseSec = elapsedSec;
        }

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            std::cout << "Quiet piano intro releaseSec=" << releaseSec
                      << " dialog=" << agc.getDiagnostics().dialogSectionActive
                      << " speechFrac=" << agc.getDiagnostics().speechFrac
                      << '\n';
        }

        CHECK_GT (releaseSec, 0.0);
        CHECK_LT (releaseSec, 2.0);
        CHECK (! agc.getDiagnostics().dialogSectionActive);
    }

    void testAgcQuietPauseAfterDialogKeepsSection()
    {
        // Quiet above the gate (Mosaic Pat 13:36 leftover suck) must not
        // dump the section or climb leftover boost. Do not use HF-flat
        // noise — that reads as applause and freezes the score. Inject
        // speech-band flatness so the detector stays live; broadband
        // content still scores low as voice, so scoreEnv can actually
        // release instead of pinning.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);
        agc.setParams (defaultAgcParams());

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        std::uint32_t noiseState = 0x51e11e55u;
        constexpr int speechBlocks = (int) (kSampleRate * 7.0 / kBlockSize);

        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        const float grAfterSpeech = agc.getDiagnostics().levelerGrDb;
        const float scoreAfterSpeech = agc.getDiagnostics().voiceScore;
        CHECK_GT (scoreAfterSpeech, 0.50f);

        bool dumped = false;
        bool sawApplause = false;
        bool sawGate = false;
        bool sawCollapsed = false;
        float scoreAtEnd = scoreAfterSpeech;
        constexpr int pauseBlocks = (int) (kSampleRate * 3.0 / kBlockSize);
        for (int block = 0; block < pauseBlocks; ++block)
        {
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const float x = dbToGain (-38.0f) * nextNoiseSample (noiseState);
                buffer.setSample (0, n, x);
                buffer.setSample (1, n, 0.95f * x);
            }
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
            const auto d = agc.getDiagnostics();
            dumped = dumped || ! d.dialogSectionActive;
            sawApplause = sawApplause || d.applauseHoldActive;
            sawGate = sawGate || d.gateActive;
            sawCollapsed = sawCollapsed || d.spectrallyCollapsed;
            scoreAtEnd = d.voiceScore;
        }

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            std::cout << "Quiet pause after dialog"
                      << " scoreAfterSpeech=" << scoreAfterSpeech
                      << " scoreAtEnd=" << scoreAtEnd
                      << " applause=" << sawApplause
                      << " gate=" << sawGate
                      << " collapsed=" << sawCollapsed
                      << " dumped=" << dumped
                      << " grAfter=" << grAfterSpeech
                      << " grEnd=" << agc.getDiagnostics().levelerGrDb
                      << '\n';
        }

        CHECK (! sawApplause);
        CHECK (! sawGate);
        CHECK (! sawCollapsed);
        CHECK_LT (scoreAtEnd, scoreAfterSpeech - 0.05f);
        CHECK (! dumped);
        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (agc.getDiagnostics().levelerGrDb, grAfterSpeech - 0.5f);
    }

    void testAgcApplauseToWalkOnWithNatsReleasesSection()
    {
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);
        agc.setParams (defaultAgcParams());

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        std::uint32_t noiseState = 0x5eed1234u;
        constexpr int speechBlocks = (int) (kSampleRate * 7.0 / kBlockSize);

        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
            addNatMicWash (buffer, noiseState, dbToGain (-29.0f));
            agc.setSpectralFlatness (0.06f);
            processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (agc.getLastBiasDb(), 3.0f);

        double applauseClock = 0.0;
        std::uint32_t applauseNoise = 0xabcddcbau;
        constexpr int applauseOnlyBlocks = (int) (kSampleRate * 2.0 / kBlockSize);

        for (int block = 0; block < applauseOnlyBlocks; ++block)
        {
            fillApplauseLike (buffer, applauseClock, applauseNoise, dbToGain (-12.0f));
            agc.setSpectralFlatness (1.0f);
            processAgcBlock (agc, buffer);
        }

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            const auto diagnostics = agc.getDiagnostics();
            std::cout << "Applause lead-in"
                      << " evidence=" << diagnostics.applauseEvidence
                      << " hold=" << diagnostics.applauseHoldActive
                      << " speechFrac=" << diagnostics.speechFrac
                      << " hf=" << diagnostics.hfFraction
                      << " voiceScore=" << diagnostics.voiceScore
                      << " dialog=" << diagnostics.dialogSectionActive
                      << '\n';
        }

        CHECK (agc.getDiagnostics().applauseHoldActive);
        CHECK (agc.getDiagnostics().dialogSectionActive);

        double musicClock = 0.0;
        double releaseSec = -1.0;
        double applauseReleaseSec = -1.0;
        double biasBelowTwoSec = -1.0;
        float finalBiasDb = agc.getLastBiasDb();
        float finalGrDb = 0.0f;
        constexpr int walkOnBlocks = (int) (kSampleRate * 8.0 / kBlockSize);

        for (int block = 0; block < walkOnBlocks; ++block)
        {
            fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (-12.0f));
            addApplauseLike (buffer, applauseClock, applauseNoise, dbToGain (-18.0f));
            addNatMicWash (buffer, noiseState, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.55f);
            finalGrDb = processAgcBlock (agc, buffer);

            const double elapsedSec = (double) ((block + 1) * kBlockSize) / kSampleRate;
            const auto diagnostics = agc.getDiagnostics();
            finalBiasDb = agc.getLastBiasDb();

            if (releaseSec < 0.0 && ! diagnostics.dialogSectionActive)
                releaseSec = elapsedSec;
            if (applauseReleaseSec < 0.0 && ! diagnostics.applauseHoldActive)
                applauseReleaseSec = elapsedSec;
            if (biasBelowTwoSec < 0.0 && finalBiasDb < 2.0f)
                biasBelowTwoSec = elapsedSec;
        }

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            std::cout << "Applause walk-on transition"
                      << " releaseSec=" << releaseSec
                      << " applauseReleaseSec=" << applauseReleaseSec
                      << " biasBelowTwoSec=" << biasBelowTwoSec
                      << " finalBiasDb=" << finalBiasDb
                      << " finalGrDb=" << finalGrDb
                      << '\n';
        }

        CHECK_GT (releaseSec, 0.0);
        CHECK_LT (releaseSec, 4.0);
        CHECK_GT (applauseReleaseSec, 0.0);
        CHECK_LT (applauseReleaseSec, 5.0);
        CHECK_GT (biasBelowTwoSec, 0.0);
        CHECK_LT (biasBelowTwoSec, 7.0);
        CHECK (! agc.getDiagnostics().dialogSectionActive);
        CHECK (! agc.getDiagnostics().applauseHoldActive);
        CHECK_LT (finalBiasDb, 1.0f);
        CHECK (std::isfinite (finalGrDb));
    }

    void testAgcWalkOnToBoardDialogWithNatsEngagesSection()
    {
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);
        agc.setParams (defaultAgcParams());

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double musicClock = 0.0;
        double speechPhase = 0.0;
        std::uint32_t noiseState = 0x31415926u;
        constexpr int walkOnBlocks = (int) (kSampleRate * 6.0 / kBlockSize);

        for (int block = 0; block < walkOnBlocks; ++block)
        {
            fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (-12.0f));
            addNatMicWash (buffer, noiseState, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.14f);
            processAgcBlock (agc, buffer);
        }

        CHECK (! agc.getDiagnostics().dialogSectionActive);
        CHECK_LT (agc.getLastBiasDb(), 1.0f);

        double engageSec = -1.0;
        double biasAboveTwoSec = -1.0;
        float finalBiasDb = 0.0f;
        float finalGrDb = 0.0f;
        constexpr int presenterBlocks = (int) (kSampleRate * 8.0 / kBlockSize);

        for (int block = 0; block < presenterBlocks; ++block)
        {
            fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (-22.0f));
            addSpeechLike (buffer, speechPhase, dbToGain (-16.0f));
            addNatMicWash (buffer, noiseState, dbToGain (-27.0f));
            agc.setSpectralFlatness (0.08f);
            finalGrDb = processAgcBlock (agc, buffer);

            const double elapsedSec = (double) ((block + 1) * kBlockSize) / kSampleRate;
            const auto diagnostics = agc.getDiagnostics();
            finalBiasDb = agc.getLastBiasDb();

            if (engageSec < 0.0 && diagnostics.dialogSectionActive)
                engageSec = elapsedSec;
            if (biasAboveTwoSec < 0.0 && finalBiasDb > 2.0f)
                biasAboveTwoSec = elapsedSec;
        }

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            const auto diagnostics = agc.getDiagnostics();
            std::cout << "Walk-on to board dialog transition"
                      << " engageSec=" << engageSec
                      << " biasAboveTwoSec=" << biasAboveTwoSec
                      << " finalBiasDb=" << finalBiasDb
                      << " finalGrDb=" << finalGrDb
                      << " voiceScore=" << diagnostics.voiceScore
                      << " speechFrac=" << diagnostics.speechFrac
                      << " dialog=" << diagnostics.dialogSectionActive
                      << '\n';
        }

        CHECK_GT (engageSec, 0.0);
        // 2.5 s section hold plus scoreEnv attack; must still beat the 8 s
        // presenter window. 4 s was the 1.5 s-hold bound.
        CHECK_LT (engageSec, 6.5);
        CHECK_GT (biasAboveTwoSec, 0.0);
        CHECK_LT (biasAboveTwoSec, 7.5);
        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (finalBiasDb, 3.0f);
        CHECK (std::isfinite (finalGrDb));
    }

    void testAgcPresenterVideoRollPresenterRoundTrip()
    {
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -11.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        double musicClock = 0.0;
        std::uint32_t noiseState = 0x76543210u;

        constexpr int presenterBlocks = (int) (kSampleRate * 8.0 / kBlockSize);
        for (int block = 0; block < presenterBlocks; ++block)
        {
            fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (-26.0f));
            addSpeechLike (buffer, speechPhase, dbToGain (-18.0f));
            addNatMicWash (buffer, noiseState, dbToGain (-30.0f));
            agc.setSpectralFlatness (0.08f);
            processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (agc.getLastBiasDb(), 3.0f);

        double videoReleaseSec = -1.0;
        double videoBiasBelowTwoSec = -1.0;
        float videoGrDb = 0.0f;
        float videoBiasDb = agc.getLastBiasDb();
        constexpr int videoBlocks = (int) (kSampleRate * 8.0 / kBlockSize);
        for (int block = 0; block < videoBlocks; ++block)
        {
            fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (-8.0f));
            addNatMicWash (buffer, noiseState, dbToGain (-23.0f));
            agc.setSpectralFlatness (0.16f);
            videoGrDb = processAgcBlock (agc, buffer);

            const double elapsedSec = (double) ((block + 1) * kBlockSize) / kSampleRate;
            const auto diagnostics = agc.getDiagnostics();
            videoBiasDb = agc.getLastBiasDb();

            if (videoReleaseSec < 0.0 && ! diagnostics.dialogSectionActive)
                videoReleaseSec = elapsedSec;
            if (videoBiasBelowTwoSec < 0.0 && videoBiasDb < 2.0f)
                videoBiasBelowTwoSec = elapsedSec;
        }

        CHECK_GT (videoReleaseSec, 0.0);
        CHECK_LT (videoReleaseSec, 4.0);
        CHECK_GT (videoBiasBelowTwoSec, 0.0);
        CHECK_LT (videoBiasBelowTwoSec, 7.0);
        CHECK (! agc.getDiagnostics().dialogSectionActive);
        CHECK_LT (videoBiasDb, 1.0f);
        CHECK (std::isfinite (videoGrDb));

        double reengageSec = -1.0;
        double rebiasSec = -1.0;
        float presenterGrDb = 0.0f;
        float presenterBiasDb = 0.0f;
        for (int block = 0; block < presenterBlocks; ++block)
        {
            fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (-27.0f));
            addSpeechLike (buffer, speechPhase, dbToGain (-18.5f));
            addNatMicWash (buffer, noiseState, dbToGain (-30.0f));
            agc.setSpectralFlatness (0.08f);
            presenterGrDb = processAgcBlock (agc, buffer);

            const double elapsedSec = (double) ((block + 1) * kBlockSize) / kSampleRate;
            const auto diagnostics = agc.getDiagnostics();
            presenterBiasDb = agc.getLastBiasDb();

            if (reengageSec < 0.0 && diagnostics.dialogSectionActive)
                reengageSec = elapsedSec;
            if (rebiasSec < 0.0 && presenterBiasDb > 2.0f)
                rebiasSec = elapsedSec;
        }

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            std::cout << "Presenter/video/presenter transition"
                      << " videoReleaseSec=" << videoReleaseSec
                      << " videoBiasBelowTwoSec=" << videoBiasBelowTwoSec
                      << " reengageSec=" << reengageSec
                      << " rebiasSec=" << rebiasSec
                      << " presenterBiasDb=" << presenterBiasDb
                      << " presenterGrDb=" << presenterGrDb
                      << '\n';
        }

        CHECK_GT (reengageSec, 0.0);
        CHECK_LT (reengageSec, 5.0);
        CHECK_GT (rebiasSec, 0.0);
        CHECK_LT (rebiasSec, 7.0);
        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (presenterBiasDb, 3.0f);
        CHECK (std::isfinite (presenterGrDb));
    }

    void testAgcNoiseFloorDoesNotCrawlUp()
    {
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -14.0f;
        params.attackMs = 80.0f;
        params.releaseMs = 250.0f;
        params.maxBoostDb = 18.0f;
        params.depth = 1.0f;
        params.gateLufs = -55.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        constexpr int speechBlocks = (int) (kSampleRate * 5.0 / kBlockSize);
        float speechGrDb = 0.0f;
        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            speechGrDb = processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);

        std::uint32_t noiseState = 0x0badc0deu;
        int gateBlocks = 0;
        float maxDriftDb = 0.0f;
        float finalGrDb = speechGrDb;
        constexpr int floorBlocks = (int) (kSampleRate * 12.0 / kBlockSize);
        constexpr int pulsePeriodSamples = (int) kSampleRate;
        constexpr int pulseLengthSamples = (int) (kSampleRate * 0.004);

        for (int block = 0; block < floorBlocks; ++block)
        {
            const int blockStartSample = block * kBlockSize;
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const int pulsePos = (blockStartSample + n) % pulsePeriodSamples;
                const float pulse = (pulsePos < pulseLengthSamples)
                    ? dbToGain (-58.0f) * std::exp ((float) -pulsePos / (float) (kSampleRate * 0.001))
                    : 0.0f;
                const float noise = dbToGain (-72.0f) * nextNoiseSample (noiseState);
                const float x = noise + pulse;
                buffer.setSample (0, n, x);
                buffer.setSample (1, n, 0.95f * x);
            }

            agc.setSpectralFlatness (0.80f);
            finalGrDb = processAgcBlock (agc, buffer);
            maxDriftDb = std::max (maxDriftDb, std::abs (finalGrDb - speechGrDb));
            if (agc.getDiagnostics().gateActive)
                ++gateBlocks;
        }

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            std::cout << "Noise-floor crawl"
                      << " speechGrDb=" << speechGrDb
                      << " finalGrDb=" << finalGrDb
                      << " maxDriftDb=" << maxDriftDb
                      << " gateFraction=" << ((double) gateBlocks / (double) floorBlocks)
                      << '\n';
        }

        CHECK_GT (gateBlocks, floorBlocks / 2);
        CHECK_LT (maxDriftDb, 1.0f);
        CHECK (std::isfinite (finalGrDb));
    }

    void testAgcSectionGapFreezesGainRide()
    {
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -18.0f;
        params.attackMs = 80.0f;
        params.releaseMs = 250.0f;
        params.maxBoostDb = 18.0f;
        params.depth = 1.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        constexpr int speechBlocks = (int) (kSampleRate * 5.0 / kBlockSize);
        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-32.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (agc.getDiagnostics().voiceScore, 0.50f);

        double padPhase = 0.0;
        bool foundGap = false;
        float heldGrDb = 0.0f;
        constexpr int seekGapBlocks = (int) (kSampleRate * 5.0 / kBlockSize);
        for (int block = 0; block < seekGapBlocks; ++block)
        {
            fillSine (buffer, padPhase, 440.0, dbToGain (-42.0f));
            agc.setSpectralFlatness (0.01f);
            const float grDb = processAgcBlock (agc, buffer);
            const auto diagnostics = agc.getDiagnostics();
            if (diagnostics.dialogSectionActive && diagnostics.voiceScore < 0.25f)
            {
                foundGap = true;
                heldGrDb = grDb;
                break;
            }
        }

        CHECK (foundGap);
        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_LT (agc.getDiagnostics().voiceScore, 0.30f);

        float maxDriftDb = 0.0f;
        constexpr int holdBlocks = (int) (kSampleRate * 2.0 / kBlockSize);
        for (int block = 0; block < holdBlocks; ++block)
        {
            fillSine (buffer, padPhase, 440.0, dbToGain (-42.0f));
            agc.setSpectralFlatness (0.01f);
            const float grDb = processAgcBlock (agc, buffer);
            maxDriftDb = std::max (maxDriftDb, std::abs (grDb - heldGrDb));
        }

        CHECK_LT (maxDriftDb, 0.05f);
        CHECK (agc.getDiagnostics().dialogSectionActive);
    }

    void testAgcSectionGapFreezeStillAllowsCuts()
    {
        // Applause freeze used to hold leftover boost in both directions
        // and freeze the LUFS envelope, so show-level talking could not
        // pull the ride down (live Voice Only recording). Cuts must land
        // on speech; clap trains still must not drag GR (see
        // testAgcLavClapTrainDoesNotDragGainRide).
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -18.0f;
        params.attackMs = 80.0f;
        params.releaseMs = 250.0f;
        params.maxBoostDb = 18.0f;
        params.dialogBias = 0.0f;
        params.depth = 1.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        float leftoverGrDb = 0.0f;
        constexpr int speechBlocks = (int) (kSampleRate * 6.0 / kBlockSize);
        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-36.0f));
            agc.setSpectralFlatness (0.15f);
            leftoverGrDb = processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_LT (leftoverGrDb, -4.0f);

        double clapClock = 0.0;
        std::uint32_t noiseState = 0x51e11e55u;
        constexpr int clapBlocks = (int) (kSampleRate * 1.0 / kBlockSize);
        for (int block = 0; block < clapBlocks; ++block)
        {
            fillApplauseLike (buffer, clapClock, noiseState, dbToGain (-12.0f));
            agc.setSpectralFlatness (1.0f);
            leftoverGrDb = processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().applauseHoldActive);
        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_LT (leftoverGrDb, -4.0f);

        float recoveredGrDb = leftoverGrDb;
        constexpr int talkBlocks = (int) (kSampleRate * 2.0 / kBlockSize);
        for (int block = 0; block < talkBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-12.0f));
            agc.setSpectralFlatness (0.15f);
            recoveredGrDb = processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (recoveredGrDb, leftoverGrDb + 2.0f);
    }

    void testAgcMixedModeLeftoverBoostComesDownAfterClaps()
    {
        // Live leftover-boost failure showed up in Voice Only, but that
        // path zeros dialogBias in the processor. The dialogBias=0 test
        // already covers that ride; this one keeps the factory Mixed
        // Voice Bias sit (7) so freeze still has to let cuts land.
        // Hold latches during applause and releases during talk — do
        // not require applauseHoldActive at the recovery CHECK.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -18.0f;
        params.attackMs = 80.0f;
        params.releaseMs = 250.0f;
        params.maxBoostDb = 18.0f;
        params.depth = 1.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        float leftoverGrDb = 0.0f;
        constexpr int speechBlocks = (int) (kSampleRate * 6.0 / kBlockSize);
        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-36.0f));
            agc.setSpectralFlatness (0.15f);
            leftoverGrDb = processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_LT (leftoverGrDb, -4.0f);
        CHECK_GT (agc.getLastBiasDb(), 3.0f);

        double clapClock = 0.0;
        std::uint32_t noiseState = 0x7e1e7e1eu;
        constexpr int clapBlocks = (int) (kSampleRate * 1.0 / kBlockSize);
        for (int block = 0; block < clapBlocks; ++block)
        {
            fillApplauseLike (buffer, clapClock, noiseState, dbToGain (-12.0f));
            agc.setSpectralFlatness (1.0f);
            leftoverGrDb = processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().applauseHoldActive);
        CHECK_LT (leftoverGrDb, -4.0f);

        float recoveredGrDb = leftoverGrDb;
        constexpr int talkBlocks = (int) (kSampleRate * 1.0 / kBlockSize);
        for (int block = 0; block < talkBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-12.0f));
            agc.setSpectralFlatness (0.15f);
            recoveredGrDb = processAgcBlock (agc, buffer);
        }

        const auto afterTalk = agc.getDiagnostics();
        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            std::cout << "Mixed-mode leftover after claps"
                      << " leftoverGrDb=" << leftoverGrDb
                      << " recoveredGrDb=" << recoveredGrDb
                      << " hold=" << afterTalk.applauseHoldActive
                      << " bias=" << agc.getLastBiasDb()
                      << " score=" << afterTalk.voiceScore
                      << '\n';
        }

        CHECK (afterTalk.dialogSectionActive);
        CHECK_GT (recoveredGrDb, leftoverGrDb + 2.0f);
    }

    void testAgcIsolatedClapThenTalkStillCuts()
    {
        // A 26 ms burst can still latch applause hold. Talk in the
        // 2.5 s protect window has to pull leftover boost down anyway.
        // sawHold is print-only — this test is the recovery, not the
        // hold-latch vs protect-window distinction.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -18.0f;
        params.attackMs = 80.0f;
        params.releaseMs = 250.0f;
        params.maxBoostDb = 18.0f;
        params.depth = 1.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        float leftoverGrDb = 0.0f;
        constexpr int speechBlocks = (int) (kSampleRate * 6.0 / kBlockSize);
        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-36.0f));
            agc.setSpectralFlatness (0.15f);
            leftoverGrDb = processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_LT (leftoverGrDb, -4.0f);

        double clapClock = 0.0;
        std::uint32_t noiseState = 0x0c1a0c1au;
        constexpr int clapBlocks = (int) (kSampleRate * 0.12 / kBlockSize);
        bool sawHold = false;
        for (int block = 0; block < std::max (1, clapBlocks); ++block)
        {
            fillIsolatedClap (buffer, clapClock, noiseState, dbToGain (-6.0f));
            agc.setSpectralFlatness (1.0f);
            leftoverGrDb = processAgcBlock (agc, buffer);
            sawHold = sawHold || agc.getDiagnostics().applauseHoldActive;
        }

        CHECK_LT (leftoverGrDb, -4.0f);

        float recoveredGrDb = leftoverGrDb;
        constexpr int talkBlocks = (int) (kSampleRate * 1.0 / kBlockSize);
        for (int block = 0; block < talkBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-12.0f));
            agc.setSpectralFlatness (0.15f);
            recoveredGrDb = processAgcBlock (agc, buffer);
        }

        const auto afterTalk = agc.getDiagnostics();
        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            std::cout << "Isolated clap then talk"
                      << " leftoverGrDb=" << leftoverGrDb
                      << " recoveredGrDb=" << recoveredGrDb
                      << " sawHold=" << sawHold
                      << " hold=" << afterTalk.applauseHoldActive
                      << " evidence=" << afterTalk.applauseEvidence
                      << " score=" << afterTalk.voiceScore
                      << '\n';
        }

        CHECK (afterTalk.dialogSectionActive);
        CHECK_GT (recoveredGrDb, leftoverGrDb + 2.0f);
    }

    void testAgcSectionDoesNotSuckUpWhileScoreFalls()
    {
        // Mosaic Pat 13:34: scoreEnv's 1.5 s release still said "voice
        // sounding" (0.88 → 0.47) while Pull sucked +4.6 → +8.0 dB into
        // the decaying phrase. Freeze boost-direction on a falling score
        // inside a latched section; don't wait for the gap threshold.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -18.0f;
        params.attackMs = 80.0f;
        params.releaseMs = 250.0f;
        params.maxBoostDb = 18.0f;
        params.depth = 1.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        constexpr int speechBlocks = (int) (kSampleRate * 5.0 / kBlockSize);
        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-32.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (agc.getDiagnostics().voiceScore, 0.70f);

        double padPhase = 0.0;
        float grAtDecayStart = 0.0f;
        bool sawDecayStart = false;
        bool sawMidDecay = false;
        float grAtMidDecay = 0.0f;
        constexpr int decayBlocks = (int) (kSampleRate * 3.0 / kBlockSize);
        for (int block = 0; block < decayBlocks; ++block)
        {
            fillSine (buffer, padPhase, 440.0, dbToGain (-42.0f));
            agc.setSpectralFlatness (0.01f);
            const float grDb = processAgcBlock (agc, buffer);
            const float score = agc.getDiagnostics().voiceScore;
            if (! sawDecayStart && score < 0.75f && score > 0.55f)
            {
                sawDecayStart = true;
                grAtDecayStart = grDb;
            }
            if (sawDecayStart && ! sawMidDecay && score < 0.55f && score >= 0.50f)
            {
                sawMidDecay = true;
                grAtMidDecay = grDb;
                break;
            }
        }

        CHECK (sawDecayStart);
        CHECK (sawMidDecay);
        CHECK (agc.getDiagnostics().dialogSectionActive);
        // More negative GR = more boost. Score is still above the gap
        // enter (0.50), so only the falling-score hold is keeping this
        // from sucking up.
        CHECK_GT (grAtMidDecay, grAtDecayStart - 0.35f);
    }

    void testAgcSpokenIntensityDropCatchesUp()
    {
        // Springdale 52:20 / 53:20: pastor settles down inside an
        // already-latched sermon. Voice mode should add boost within
        // about a second, not wait out Speed 5's slow music release.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -14.0f;
        params.attackMs = 1000.0f;
        params.releaseMs = 2366.0f;
        params.depth = 0.8f;
        params.dialogBias = 5.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        constexpr int loudBlocks = (int) (kSampleRate * 7.0 / kBlockSize);
        float grLoud = 0.0f;
        for (int block = 0; block < loudBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            grLoud = processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (agc.getDiagnostics().voiceScore, 0.70f);

        constexpr int quietBlocks = (int) (kSampleRate * 1.5 / kBlockSize);
        float grQuiet = grLoud;
        for (int block = 0; block < quietBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-32.0f));
            agc.setSpectralFlatness (0.15f);
            grQuiet = processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (agc.getDiagnostics().voiceScore, 0.60f);
        // More negative GR = more boost. 8 dB quieter speech should
        // pick up on the midway spoken ride within 1.5 s — slower than
        // Speed 10, still faster than Speed 5's ~2.4 s release.
        CHECK_LT (grQuiet, grLoud - 0.3f);
    }

    void testAgcSpokenRideNeverSlowerThanOperatorSpeed()
    {
        // The spoken ride averages the operator's Speed with Speed 10
        // (200 / 700 ms). Vocal Rider pins 80 / 250 ms — quicker than
        // Speed 10 — so an unclamped average would DRAG speech back to
        // 140 / 475 ms, on the one content type Vocal Rider is for.
        // Rider must track the same intensity drop faster than Speed 10,
        // by the margin its own 250 ms release earns.
        auto trackDrop = [] (float attackMs, float releaseMs) -> float
        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 2);

            auto params = defaultAgcParams();
            params.targetLufs = -14.0f;
            params.attackMs = attackMs;
            params.releaseMs = releaseMs;
            params.depth = 0.8f;
            params.dialogBias = 5.0f;
            params.gateLufs = -80.0f;
            agc.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            double speechPhase = 0.0;
            // 7 s latches the section and clears the 2.5 s spoken-ride hold.
            constexpr int loudBlocks = (int) (kSampleRate * 7.0 / kBlockSize);
            float grLoud = 0.0f;
            for (int block = 0; block < loudBlocks; ++block)
            {
                fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
                agc.setSpectralFlatness (0.15f);
                grLoud = processAgcBlock (agc, buffer);
            }

            CHECK (agc.getDiagnostics().dialogSectionActive);

            // Both settings dip the wrong way for ~0.3 s (the level step
            // reaches the detector before the loop answers), then climb.
            // 1 s in, a 250 ms release and a 475 ms one are far apart and
            // neither has settled — this reads ballistics, not end gain.
            constexpr int dropBlocks = (int) (kSampleRate * 1.0 / kBlockSize);
            float grQuiet = grLoud;
            for (int block = 0; block < dropBlocks; ++block)
            {
                fillSpeechLike (buffer, speechPhase, dbToGain (-32.0f));
                agc.setSpectralFlatness (0.15f);
                grQuiet = processAgcBlock (agc, buffer);
            }

            return grLoud - grQuiet;   // dB of extra boost picked up
        };

        const float riderPickup  = trackDrop (80.0f, 250.0f);
        const float speed10Pickup = trackDrop (200.0f, 700.0f);

        std::cout << "spoken ride vs operator Speed: rider(80/250)=" << riderPickup
                  << " speed10(200/700)=" << speed10Pickup << std::endl;

        // Measured at 1 s: rider ≈ 1.6 dB, Speed 10 ≈ 0.2 dB. Unclamped,
        // rider blended to 475 ms and picked up ≈ 0.8 dB — between the
        // two, and below its own setting. 1.2 dB brackets that.
        CHECK_GT (riderPickup, speed10Pickup);
        CHECK_GT (riderPickup, 1.2f);
    }

    void testAgcSpokenRideSurvivesSilentPause()
    {
        // The latched fast-dialogue ballistics arm after 2.5 s of confirmed
        // speech. This pins WHY a pause between sentences doesn't cost that
        // arming, because the reason is indirect and easy to break: a pause
        // drops below the floor, the gate closes, and a closed gate skips
        // the whole detector update. scoreEnv and the arming both freeze
        // rather than decaying, so the next sentence resumes at full speed.
        //
        // Without the freeze this would be a real problem. scoreEnv releases
        // over 1.5 s, so from a sermon's ~0.9 only about 0.6 s of decay
        // crosses the engage corner — well inside a normal beat between
        // sentences — and every sentence would re-earn the full 2.5 s.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -14.0f;
        params.depth = 0.8f;
        params.dialogBias = 5.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;

        auto runSpeech = [&] (double seconds, float levelDb)
        {
            const int blocks = (int) (kSampleRate * seconds / kBlockSize);
            for (int b = 0; b < blocks; ++b)
            {
                fillSpeechLike (buffer, speechPhase, dbToGain (levelDb));
                agc.setSpectralFlatness (0.15f);
                processAgcBlock (agc, buffer);
            }
        };

        runSpeech (7.0, -24.0f);
        const auto armed = agc.getDiagnostics();
        CHECK (armed.dialogSectionActive);
        CHECK_GT (armed.spokenRideW, 0.9f);

        // 1.5 s of pause — well past the ~0.6 s that would cross the engage
        // corner if the score were free to decay.
        const int pauseBlocks = (int) (kSampleRate * 1.5 / kBlockSize);
        for (int b = 0; b < pauseBlocks; ++b)
        {
            buffer.clear();
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }
        const auto paused = agc.getDiagnostics();

        std::cout << "spoken ride across a silent pause: armed=" << armed.spokenRideW
                  << " paused=" << paused.spokenRideW
                  << " (score " << paused.voiceScore
                  << ", gate " << paused.gateActive
                  << ", section " << paused.dialogSectionActive << ")" << std::endl;

        // The gate must be what protects this. If a future change keeps the
        // detector live through pauses, this is the assertion that fires.
        CHECK (paused.gateActive);
        CHECK (paused.dialogSectionActive);
        CHECK_LT (std::abs (paused.voiceScore - armed.voiceScore), 0.001f);
        CHECK_GT (paused.spokenRideW, 0.9f);
    }

    void testAgcModulationIndexSurvivesSilentPause()
    {
        // The modulation index is a ratio. Left running through a closed
        // gate, the DC reference collapses faster than the variance and
        // the ratio runs away into the thousands; the 300 ms average then
        // still reads "voice" seconds after a tone comes back. A pause
        // must hold the last real reading, and nothing the detector
        // reports may leave the range real program occupies.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;

        const int speechBlocks = (int) (kSampleRate * 5.0 / kBlockSize);
        for (int b = 0; b < speechBlocks; ++b)
        {
            fillSpeechLike (buffer, phase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }

        const float speechMod = agc.getDiagnostics().modulationIndex;
        CHECK_GT (speechMod, 0.20f);
        CHECK_LT (speechMod, 1.0f);

        // The spoken floor hang (~300 ms) still measures the falling
        // envelope, so the index may rise until the gate actually shuts.
        // It must stop there. Left live, four seconds of silence drives
        // it into the thousands.
        const int settleBlocks = (int) (kSampleRate * 0.5 / kBlockSize);
        for (int b = 0; b < settleBlocks; ++b)
        {
            buffer.clear();
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }
        const auto settled = agc.getDiagnostics();
        const float settledMod = settled.modulationIndex;

        const int restBlocks = (int) (kSampleRate * 3.5 / kBlockSize);
        for (int b = 0; b < restBlocks; ++b)
        {
            buffer.clear();
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }

        const auto paused = agc.getDiagnostics();
        std::cout << "mod index across a silent pause: speech=" << speechMod
                  << " settled=" << settledMod
                  << " paused=" << paused.modulationIndex
                  << " (gate " << paused.gateActive << ")" << std::endl;

        CHECK (settled.gateActive);
        CHECK (paused.gateActive);
        CHECK (std::isfinite (paused.modulationIndex));
        CHECK_GT (paused.modulationIndex, 0.20f);
        CHECK_LT (paused.modulationIndex, 1.0f);
        CHECK_LT (std::abs (paused.modulationIndex - settledMod), 0.02f);

        double tonePhase = 0.0;
        const int toneBlocks = (int) (kSampleRate * 2.0 / kBlockSize);
        for (int b = 0; b < toneBlocks; ++b)
        {
            fillSine (buffer, tonePhase, 997.0, dbToGain (-12.0f));
            agc.setSpectralFlatness (0.01f, 0.0f);
            processAgcBlock (agc, buffer);
        }

        const float afterTone = agc.getDiagnostics().modulationIndex;
        std::cout << "mod index 2 s after the pause, on a tone: " << afterTone << std::endl;
        CHECK (std::isfinite (afterTone));
        CHECK_GT (afterTone, 0.0f);
        CHECK_LT (afterTone, 0.25f);
    }

    void testAgcGainTrajectoryIsSampleRateInvariant()
    {
        // Every detector band filter is an exp(-2*pi*f/sr) one-pole, and
        // the voice-score thresholds were calibrated by ear at 48 kHz. The
        // filters' top-octave response moves with the host rate, so nothing
        // structural guarantees a 96 or 192 kHz session rides the same way.
        // This pins that it does, on a signal that is an exact function of
        // time (no per-sample noise hash, which would itself be rate-bound).
        //
        // The program is speech-like (syllabic envelope, harmonic vowel, a
        // dense sine cluster standing in for the consonant burst), then a
        // dense multi-sine "music" bed, then louder speech — enough to walk
        // through section entry, Voice Bias, a cut, and a re-engage.
        struct Tone { double freq; double phase; float amp; };
        std::vector<Tone> cluster;
        {
            std::uint32_t seed = 0x9e3779b9u;
            auto next = [&]
            {
                seed = seed * 1664525u + 1013904223u;
                return (double) (seed >> 8) / 16777216.0;
            };
            for (int i = 0; i < 48; ++i)
            {
                const double f = 150.0 * std::pow (16000.0 / 150.0, (i + 0.5) / 48.0);
                cluster.push_back ({ f, 2.0 * kPi * next(),
                                     0.35f / std::sqrt ((float) (f / 150.0)) });
            }
        }

        auto clusterSample = [&] (double t, double fMin, double fMax)
        {
            double acc = 0.0;
            for (const auto& tone : cluster)
                if (tone.freq >= fMin && tone.freq <= fMax)
                    acc += tone.amp * std::sin (2.0 * kPi * tone.freq * t + tone.phase);
            return (float) acc;
        };

        auto speechSample = [&] (double t)
        {
            const double sylPhase = std::fmod (4.2 * t, 1.0);
            if (sylPhase < 0.22)
            {
                const float env = std::exp ((float) (-sylPhase / 0.10));
                return 0.55f * env * clusterSample (t, 1500.0, 16000.0);
            }
            const float vowelPos = (float) ((sylPhase - 0.22) / 0.78);
            const float syllable = 0.15f + 0.85f * (float) std::sin (kPi * (double) vowelPos);
            const float carrier = (float) (
                0.45 * std::sin (2.0 * kPi *  700.0 * t)
              + 0.30 * std::sin (2.0 * kPi * 1350.0 * t)
              + 0.18 * std::sin (2.0 * kPi * 2700.0 * t)
              + 0.07 * std::sin (2.0 * kPi * 5200.0 * t));
            return syllable * (carrier + 0.06f * clusterSample (t, 150.0, 16000.0));
        };

        auto programSample = [&] (double t, float& flatness)
        {
            if (t < 6.0)       { flatness = 0.15f; return dbToGain (-26.0f) * speechSample (t); }
            if (t < 12.0)      { flatness = 0.35f; return dbToGain (-14.0f) * 0.5f * clusterSample (t, 150.0, 16000.0); }
            flatness = 0.15f;  return dbToGain (-20.0f) * speechSample (t);
        };

        constexpr double kProgramSeconds = 18.0;
        constexpr double kTickSeconds = 0.1;

        auto runAt = [&] (double sampleRate)
        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (sampleRate, 2);
            auto params = defaultAgcParams();
            params.targetLufs = -14.0f;
            params.depth = 0.8f;
            params.dialogBias = 5.0f;
            params.gateLufs = -80.0f;
            agc.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            std::vector<float> ticks;
            std::int64_t sampleIndex = 0;
            int nextTick = 1;
            const auto totalSamples = (std::int64_t) (sampleRate * kProgramSeconds);
            while (sampleIndex < totalSamples)
            {
                float flatness = 0.15f;
                for (int n = 0; n < kBlockSize; ++n)
                {
                    const double t = (double) (sampleIndex + n) / sampleRate;
                    const float x = programSample (t, flatness);
                    buffer.setSample (0, n, x);
                    buffer.setSample (1, n, x);
                }
                agc.setSpectralFlatness (flatness);
                const float grDb = processAgcBlock (agc, buffer);
                sampleIndex += kBlockSize;

                const double tEnd = (double) sampleIndex / sampleRate;
                while (tEnd >= nextTick * kTickSeconds)
                {
                    ticks.push_back (grDb);
                    ++nextTick;
                }
            }
            return ticks;
        };

        const auto reference = runAt (kSampleRate);
        CHECK_GT ((int) reference.size(), 100);

        // The program must actually exercise the ride at the reference
        // rate, or a flat trajectory would pass vacuously.
        float refMin = reference.front(), refMax = reference.front();
        for (const float g : reference) { refMin = std::min (refMin, g); refMax = std::max (refMax, g); }
        CHECK_GT (refMax - refMin, 6.0f);

        for (const double sampleRate : { 44100.0, 96000.0, 192000.0 })
        {
            const auto trajectory = runAt (sampleRate);
            const auto count = std::min (reference.size(), trajectory.size());
            CHECK_GT ((int) count, 100);

            float maxDiff = 0.0f;
            double meanDiff = 0.0;
            for (std::size_t i = 0; i < count; ++i)
            {
                const float d = std::abs (trajectory[i] - reference[i]);
                maxDiff = std::max (maxDiff, d);
                meanDiff += d;
            }
            meanDiff /= (double) count;

            std::cout << "gain trajectory at " << sampleRate << " vs 48k: max "
                      << maxDiff << " dB, mean " << meanDiff << " dB (ride span "
                      << (refMax - refMin) << " dB)" << std::endl;

            // Before the band bank was decimated to its 48 kHz design
            // rate this read 0.49 / 0.67 dB max at 96k / 192k; with it,
            // under 0.1 dB at every rate.
            CHECK_LT (maxDiff, 0.25f);
            CHECK_LT ((float) meanDiff, 0.08f);
        }
    }

    void testAgcBandBankRejectsUltrasonicAliases()
    {
        // On high-rate hosts the band bank is decimated to ~48 kHz. Without
        // band-limiting first, a 43 kHz component (wireless-mic pilot,
        // converter noise shaping) folds onto ~5 kHz and reads as HF
        // presence. The same speech with and without the ultrasonic tone
        // must classify the same.
        for (const double sampleRate : { 96000.0, 192000.0 })
        {
            auto runWith = [&] (float ultrasonicAmp)
            {
                mkc::dsp::AgcLoop agc;
                agc.prepare (sampleRate, 2);
                auto params = defaultAgcParams();
                params.gateLufs = -80.0f;
                agc.setParams (params);
                agc.setSpectralFlatness (0.15f);

                juce::AudioBuffer<float> buffer (2, kBlockSize);
                std::int64_t sampleIndex = 0;
                const auto total = (std::int64_t) (sampleRate * 8.0);
                double hfSum = 0.0;
                int hfCount = 0;
                while (sampleIndex < total)
                {
                    for (int n = 0; n < kBlockSize; ++n)
                    {
                        const double t = (double) (sampleIndex + n) / sampleRate;
                        const float syl = 0.15f + 0.85f * (float) std::abs (std::sin (kPi * 4.0 * t));
                        const float voice = syl * (float) (
                            0.45 * std::sin (2.0 * kPi *  700.0 * t)
                          + 0.30 * std::sin (2.0 * kPi * 1350.0 * t)
                          + 0.18 * std::sin (2.0 * kPi * 2700.0 * t)
                          + 0.04 * std::sin (2.0 * kPi * 5200.0 * t));
                        const float x = dbToGain (-20.0f) * voice
                                      + ultrasonicAmp * (float) std::sin (2.0 * kPi * 43000.0 * t);
                        buffer.setSample (0, n, x);
                        buffer.setSample (1, n, x);
                    }
                    processAgcBlock (agc, buffer);
                    sampleIndex += kBlockSize;
                    if ((double) sampleIndex / sampleRate > 4.0)
                    {
                        hfSum += agc.getDiagnostics().hfFraction;
                        ++hfCount;
                    }
                }
                return (float) (hfSum / std::max (hfCount, 1));
            };

            const float clean = runWith (0.0f);
            const float withPilot = runWith (dbToGain (-30.0f));
            std::cout << "hfFraction at " << sampleRate << ": clean " << clean
                      << ", with 43 kHz tone " << withPilot << std::endl;
            CHECK_LT (std::abs (withPilot - clean), 0.01f);
        }
    }

    void testAgcSpokenRideEasesOffRatherThanStepping()
    {
        // Leaving the fast ballistics is a ramp, not a latch flip. Gain stays
        // continuous either way, but stepping the cascade coefficients
        // changes the SLOPE of a ride already in flight, which reads as an
        // inflection. Music arriving under the last word is the live-content
        // path (the gate never closes), so the ride eases out over ~400 ms.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -14.0f;
        params.depth = 0.8f;
        params.dialogBias = 5.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0, musicClock = 0.0;
        std::uint32_t noiseState = 0x5a17c0deu;

        const int armBlocks = (int) (kSampleRate * 7.0 / kBlockSize);
        for (int b = 0; b < armBlocks; ++b)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }
        CHECK_GT (agc.getDiagnostics().spokenRideW, 0.9f);

        // Quiet dense music stays live and above Floor without tripping the
        // applause hold or show-level band-onset release. That makes this the
        // actual score-loss path, not a frozen proxy for it.
        const float startRide = agc.getDiagnostics().spokenRideW;
        float prev = startRide;
        float worstStep = 0.0f;
        bool reachedReleasePoint = false;
        const int musicBlocks = (int) (kSampleRate * 4.0 / kBlockSize);
        for (int b = 0; b < musicBlocks; ++b)
        {
            fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (-36.0f));
            agc.setSpectralFlatness (0.08f);
            processAgcBlock (agc, buffer);
            const float now = agc.getDiagnostics().spokenRideW;
            worstStep = std::max (worstStep, prev - now);
            prev = now;
            if (agc.getDiagnostics().voiceScore < 0.45f)
            {
                reachedReleasePoint = true;
                break;
            }
        }

        const auto released = agc.getDiagnostics();
        std::cout << "spoken ride easing out: end=" << prev
                  << " worst per-block drop=" << worstStep
                  << " score=" << released.voiceScore
                  << " speechFrac=" << released.speechFrac
                  << " applause=" << released.applauseHoldActive
                  << " collapsed=" << released.spectrallyCollapsed
                  << " gate=" << released.gateActive
                  << " section=" << released.dialogSectionActive << std::endl;

        // Ramped out, not snapped. A 400 ms one-pole at this block rate moves
        // well under 0.1 per block; the old latch dropped 1.0 in one block.
        CHECK (reachedReleasePoint);
        CHECK_LT (prev, startRide - 0.3f);
        CHECK_GT (prev, 0.05f);
        CHECK_LT (worstStep, 0.5f);

        // Returning speech restarts the 2.5 s qualification. Residual fast
        // weight from the old phrase must keep releasing during that hold,
        // not freeze until the new phrase has fully re-earned the ride.
        bool rearmStarted = false;
        float rearmStartRide = prev;
        const int rearmBlocks = (int) (kSampleRate * 0.5 / kBlockSize);
        for (int b = 0; b < rearmBlocks; ++b)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
            const auto blockState = agc.getDiagnostics();
            if (! rearmStarted && blockState.voiceScore > 0.6f)
            {
                rearmStarted = true;
                rearmStartRide = blockState.spokenRideW;
            }
        }
        const auto rearming = agc.getDiagnostics();
        CHECK (rearming.dialogSectionActive);
        CHECK_GT (rearming.voiceScore, 0.6f);
        CHECK (rearmStarted);
        CHECK_LT (rearming.spokenRideW, rearmStartRide - 0.1f);
    }

    void testAgcPartialSungWeightSnapsOffSpokenRide()
    {
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -14.0f;
        params.depth = 0.8f;
        params.dialogBias = 5.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        const int armBlocks = (int) (kSampleRate * 7.0 / kBlockSize);
        for (int b = 0; b < armBlocks; ++b)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }
        CHECK_GT (agc.getDiagnostics().spokenRideW, 0.9f);

        // Pair the exact boundary: 0.119 is still spoken, while 0.12 is the
        // inclusive sung corner. Mosaic 14:28 reached about 0.14.
        agc.setSungVoiceWeightForTest (0.119f);
        fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
        agc.setSpectralFlatness (0.15f);
        processAgcBlock (agc, buffer);
        CHECK_GT (agc.getDiagnostics().spokenRideW, 0.9f);

        agc.setSungVoiceWeightForTest (0.12f);
        fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
        agc.setSpectralFlatness (0.15f);
        processAgcBlock (agc, buffer);

        const auto sungBoundary = agc.getDiagnostics();
        CHECK (sungBoundary.dialogSectionActive);
        CHECK_LT (sungBoundary.spokenRideW, 0.01f);

        // The same sung cutoff owns word-hole hang. Partial sung content
        // must close Floor immediately instead of receiving the 300 ms
        // spoken hold after its fast ride has already been removed.
        bool sawFloorHold = false;
        const int silentBlocks = (int) (kSampleRate * 0.1 / kBlockSize);
        for (int b = 0; b < silentBlocks; ++b)
        {
            buffer.clear();
            processAgcBlock (agc, buffer);
            sawFloorHold = sawFloorHold || agc.getDiagnostics().floorHoldActive;
        }
        CHECK (! sawFloorHold);

        // Test injection is state, not configuration. reset() must restore
        // the natural classifier before another scenario reuses this object.
        agc.reset();
        agc.setParams (params);
        for (int b = 0; b < armBlocks; ++b)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }
        CHECK_GT (agc.getDiagnostics().spokenRideW, 0.9f);
    }

    void testAgcSpokenWordHolesDoNotGate()
    {
        // Floor at −50 is the right place. The 4 ms detector still sees
        // inter-word holes at −80, and closing on those is the choppy
        // ride. Spoken hang must keep the gate open through 150 ms
        // holes; a 1 s pause must still freeze. Hang is 300 ms.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -14.0f;
        params.attackMs = 1000.0f;
        params.releaseMs = 2366.0f;
        params.depth = 0.8f;
        params.dialogBias = 5.0f;
        params.gateLufs = -50.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        constexpr int latchBlocks = (int) (kSampleRate * 7.0 / kBlockSize);
        for (int block = 0; block < latchBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK (! agc.getDiagnostics().gateActive);

        constexpr int speechBurstSamples = (int) (kSampleRate * 0.30);
        constexpr int holeSamples = (int) (kSampleRate * 0.15);
        constexpr int cycleSamples = speechBurstSamples + holeSamples;
        constexpr int burstySamples = (int) (kSampleRate * 3.0);
        int gateBlocks = 0;
        int totalBlocks = 0;
        int sampleClock = 0;
        bool sawFloorHold = false;
        while (sampleClock < burstySamples)
        {
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const int pos = (sampleClock + n) % cycleSamples;
                if (pos < speechBurstSamples)
                {
                    const float x = dbToGain (-24.0f) * speechLikeSample (speechPhase);
                    speechPhase += 1.0;
                    buffer.setSample (0, n, x);
                    buffer.setSample (1, n, x);
                }
                else
                {
                    buffer.setSample (0, n, 0.0f);
                    buffer.setSample (1, n, 0.0f);
                }
            }
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
            ++totalBlocks;
            if (agc.getDiagnostics().gateActive)
                ++gateBlocks;
            if (agc.getDiagnostics().floorHoldActive)
                sawFloorHold = true;
            sampleClock += buffer.getNumSamples();
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_LT (gateBlocks, totalBlocks / 10);
        // The hang freezes the ride with the gate still open. The FLOOR
        // marker and the Gain Activity wash follow this, not gateActive —
        // otherwise the commonest floor hold on speech is invisible.
        CHECK (sawFloorHold);

        bool foundGate = false;
        constexpr int pauseBlocks = (int) (kSampleRate * 1.0 / kBlockSize);
        for (int block = 0; block < pauseBlocks; ++block)
        {
            buffer.clear();
            processAgcBlock (agc, buffer);
            if (agc.getDiagnostics().gateActive)
                foundGate = true;
        }
        CHECK (foundGate);
    }

    void testAgcQuietDialogGapsStillClimb()
    {
        // Mosaic communion 19:36: Chaney is at show level (leftover freeze
        // would lock), then Pat's off-mic prayer sits 10+ LU under the
        // floor. Those gaps must still climb.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.dialogBias = 5.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double speechPhase = 0.0;
        std::uint32_t noiseState = 0x19c0u;
        constexpr int loudBlocks = (int) (kSampleRate * 7.0 / kBlockSize);
        for (int block = 0; block < loudBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        const float grAfterLoud = agc.getDiagnostics().levelerGrDb;
        const float scoreAfterLoud = agc.getDiagnostics().voiceScore;

        constexpr int holeBlocks = (int) (kSampleRate * 2.0 / kBlockSize);
        for (int block = 0; block < holeBlocks; ++block)
        {
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const float x = dbToGain (-44.0f) * nextNoiseSample (noiseState);
                buffer.setSample (0, n, x);
                buffer.setSample (1, n, 0.95f * x);
            }
            agc.setSpectralFlatness (0.80f);
            processAgcBlock (agc, buffer);
        }

        const float grAfterGap1 = agc.getDiagnostics().levelerGrDb;
        const float scoreAfterGap1 = agc.getDiagnostics().voiceScore;
        CHECK_LT (grAfterGap1, grAfterLoud - 0.5f);
        CHECK_LT (scoreAfterGap1, scoreAfterLoud - 0.10f);

        constexpr int quietBlocks = (int) (kSampleRate * 4.0 / kBlockSize);
        for (int block = 0; block < quietBlocks; ++block)
        {
            fillSpeechLike (buffer, speechPhase, dbToGain (-40.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }

        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_LT (agc.getDiagnostics().levelerGrDb, grAfterLoud - 2.0f);

        const float grAfterQuietSpeech = agc.getDiagnostics().levelerGrDb;
        const float scoreAfterQuiet = agc.getDiagnostics().voiceScore;
        constexpr int gapBlocks = (int) (kSampleRate * 2.0 / kBlockSize);
        for (int block = 0; block < gapBlocks; ++block)
        {
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const float x = dbToGain (-44.0f) * nextNoiseSample (noiseState);
                buffer.setSample (0, n, x);
                buffer.setSample (1, n, 0.95f * x);
            }
            agc.setSpectralFlatness (0.80f);
            processAgcBlock (agc, buffer);
        }

        const float grAfterGap2 = agc.getDiagnostics().levelerGrDb;
        const float scoreAfterGap2 = agc.getDiagnostics().voiceScore;

        CHECK (agc.getDiagnostics().dialogSectionActive);
        // Quiet speech may already be at the boost ceiling, so the gap
        // has no headroom left to climb. It must not recede, and must
        // stay well above the loud-dialog sit.
        CHECK_LT (agc.getDiagnostics().levelerGrDb, grAfterLoud - 2.0f);
        CHECK_LE (agc.getDiagnostics().levelerGrDb, grAfterQuietSpeech + 0.05f);
        CHECK_LT (scoreAfterGap2, scoreAfterQuiet - 0.20f);

        std::cout << "climb: gr loud=" << grAfterLoud
                  << " gap1=" << grAfterGap1
                  << " quiet=" << grAfterQuietSpeech
                  << " gap2=" << grAfterGap2
                  << " | score loud=" << scoreAfterLoud
                  << " gap1=" << scoreAfterGap1
                  << " quiet=" << scoreAfterQuiet
                  << " gap2=" << scoreAfterGap2 << '\n';
    }

    void testAgcDialogBiasZeroLeavesNoTail()
    {
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.dialogBias = 0.0f;
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;
        constexpr int speechBlocks = (int) (kSampleRate * 5.0 / kBlockSize);
        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, phase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }

        const auto speechDiagnostics = agc.getDiagnostics();
        CHECK_GT (speechDiagnostics.voiceScore, 0.55f);
        CHECK (speechDiagnostics.dialogSectionActive);
        CHECK_LT (std::abs (agc.getLastBiasDb()), 1.0e-6f);
        CHECK_LT (std::abs (speechDiagnostics.dialogBiasDb), 1.0e-6f);

        constexpr int tailBlocks = (int) (kSampleRate * 2.0 / kBlockSize);
        for (int block = 0; block < tailBlocks; ++block)
        {
            fillSpeechLike (buffer, phase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }

        CHECK_LT (std::abs (agc.getLastBiasDb()), 1.0e-6f);
        CHECK_LT (std::abs (agc.getDiagnostics().dialogBiasDb), 1.0e-6f);
    }

    void testAgcDialogBiasIsDecisiveOnConfidentSpeech()
    {
        // Bias is a 0.10-wide smoothstep around section-engage (0.50–0.60),
        // not a linear scoreEnv multiply. Confident speech still has to
        // reach near the knob; a parked mid-score hang must not sit at
        // half DBIAS.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;
        // Outlast kSectionEngageHoldSec (2.5 s) plus the ~1.3 s bias attack.
        constexpr int speechBlocks = (int) (kSampleRate * 8.0 / kBlockSize);
        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, phase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }

        const auto d = agc.getDiagnostics();
        CHECK_GT (d.voiceScore, 0.90f);
        CHECK (d.dialogSectionActive);
        // Isolated speechLike reads sparse, so v0.5 already shrinks DBIAS
        // (more lift on intimate). The knee must not dim further on a
        // score that is already ~1: bias should sit near that reduced
        // knob, not at half-scale.
        const float sparseScale = 1.0f
            - agc.getSparseness() * mkc::dsp::AgcLoop::kIntimateBiasRelief;
        CHECK_GT (d.dialogBiasDb, 0.65f * params.dialogBias * sparseScale);
    }

    void testAgcGateAndCollapseFreezeGainRide()
    {
        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 2);

            auto params = defaultAgcParams();
            params.targetLufs = -18.0f;
            params.attackMs = 80.0f;
            params.releaseMs = 250.0f;
            params.depth = 1.0f;
            params.dialogBias = 0.0f;
            params.gateLufs = -58.0f;
            agc.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            double phase = 0.0;
            constexpr int warmBlocks = (int) (kSampleRate * 3.0 / kBlockSize);
            for (int block = 0; block < warmBlocks; ++block)
            {
                fillSine (buffer, phase, 997.0, dbToGain (-38.0f));
                processAgcBlock (agc, buffer);
            }

            bool foundGate = false;
            float heldGrDb = 0.0f;
            constexpr int seekGateBlocks = (int) (kSampleRate * 1.0 / kBlockSize);
            for (int block = 0; block < seekGateBlocks; ++block)
            {
                buffer.clear();
                const float grDb = processAgcBlock (agc, buffer);
                if (agc.getDiagnostics().gateActive)
                {
                    foundGate = true;
                    heldGrDb = grDb;
                    break;
                }
            }

            CHECK (foundGate);
            float maxDriftDb = 0.0f;
            constexpr int holdBlocks = (int) (kSampleRate * 1.0 / kBlockSize);
            for (int block = 0; block < holdBlocks; ++block)
            {
                buffer.clear();
                const float grDb = processAgcBlock (agc, buffer);
                maxDriftDb = std::max (maxDriftDb, std::abs (grDb - heldGrDb));
                CHECK (agc.getDiagnostics().gateActive);
            }

            CHECK_LT (maxDriftDb, 0.05f);
        }

        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 2);

            auto params = defaultAgcParams();
            params.targetLufs = -24.0f;
            params.attackMs = 80.0f;
            params.releaseMs = 250.0f;
            params.depth = 1.0f;
            params.dialogBias = 0.0f;
            params.gateLufs = -120.0f;
            agc.setParams (params);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            double phase = 0.0;
            bool foundCollapse = false;
            float heldGrDb = 0.0f;
            constexpr int seekCollapseBlocks = (int) (kSampleRate * 4.0 / kBlockSize);
            for (int block = 0; block < seekCollapseBlocks; ++block)
            {
                fillSine (buffer, phase, 40.0, dbToGain (-6.0f));
                agc.setSpectralFlatness (0.01f);
                const float grDb = processAgcBlock (agc, buffer);
                const auto diagnostics = agc.getDiagnostics();
                if (diagnostics.spectrallyCollapsed)
                {
                    foundCollapse = true;
                    heldGrDb = grDb;
                    break;
                }
            }

            CHECK (foundCollapse);
            CHECK (! agc.getDiagnostics().gateActive);

            float maxDriftDb = 0.0f;
            constexpr int holdBlocks = (int) (kSampleRate * 2.0 / kBlockSize);
            for (int block = 0; block < holdBlocks; ++block)
            {
                fillSine (buffer, phase, 40.0, dbToGain (-6.0f));
                agc.setSpectralFlatness (0.01f);
                const float grDb = processAgcBlock (agc, buffer);
                maxDriftDb = std::max (maxDriftDb, std::abs (grDb - heldGrDb));
                CHECK (agc.getDiagnostics().spectrallyCollapsed);
            }

            CHECK_LT (maxDriftDb, 0.05f);
            CHECK (! agc.getDiagnostics().gateActive);
        }
    }

    void testAgcSpectralCollapseExitsOnSpeechBandContent()
    {
        // Entering collapse is covered by testAgcGateAndCollapseFreezeGainRide;
        // the exit path is separate code (subFracSlow < 0.55, not gated) and
        // was untested — a latch that never releases would freeze the ride
        // for the rest of the stream.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.targetLufs = -24.0f;
        params.attackMs = 80.0f;
        params.releaseMs = 250.0f;
        params.depth = 1.0f;
        params.dialogBias = 0.0f;
        params.gateLufs = -120.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;

        bool entered = false;
        constexpr int seekCollapseBlocks = (int) (kSampleRate * 4.0 / kBlockSize);
        for (int block = 0; block < seekCollapseBlocks; ++block)
        {
            fillSine (buffer, phase, 40.0, dbToGain (-6.0f));
            agc.setSpectralFlatness (0.01f);
            processAgcBlock (agc, buffer);
            if (agc.getDiagnostics().spectrallyCollapsed)
            {
                entered = true;
                break;
            }
        }
        CHECK (entered);

        int exitBlocks = 0;
        bool exited = false;
        constexpr int maxExitBlocks = (int) (kSampleRate * 6.0 / kBlockSize);
        for (int block = 0; block < maxExitBlocks; ++block)
        {
            fillSpeechLike (buffer, phase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
            ++exitBlocks;
            if (! agc.getDiagnostics().spectrallyCollapsed)
            {
                exited = true;
                break;
            }
        }
        CHECK (exited);

        constexpr int holdBlocks = (int) (kSampleRate * 1.0 / kBlockSize);
        for (int block = 0; block < holdBlocks; ++block)
        {
            fillSpeechLike (buffer, phase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
            CHECK (! agc.getDiagnostics().spectrallyCollapsed);
        }

        std::cout << "collapse exit after " << exitBlocks << " blocks ("
                  << (exitBlocks * kBlockSize / kSampleRate) << " s)\n";
    }

    void testAgcSectionExpiresAfterLongGatedSilence()
    {
        // The 20 s expiry (updateGateState) fires when the gate REOPENS
        // after ≥ 20 s of counted gated quiet: the section context is stale
        // by then and must not bias the first post-silence content. The
        // freeze while gated and the expiry on reopen were both untested.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.gateLufs = -60.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;

        constexpr int speechBlocks = (int) (kSampleRate * 6.0 / kBlockSize);
        for (int block = 0; block < speechBlocks; ++block)
        {
            fillSpeechLike (buffer, phase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }
        CHECK (agc.getDiagnostics().dialogSectionActive);

        bool foundGate = false;
        constexpr int silenceBlocks = (int) (kSampleRate * 22.0 / kBlockSize);
        for (int block = 0; block < silenceBlocks; ++block)
        {
            buffer.clear();
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
            if (agc.getDiagnostics().gateActive)
                foundGate = true;
        }
        CHECK (foundGate);
        // The section freezes while gated — expiry only runs on reopen.
        CHECK (agc.getDiagnostics().dialogSectionActive);

        for (int block = 0; block < 8; ++block)
        {
            fillSpeechLike (buffer, phase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }
        CHECK (! agc.getDiagnostics().dialogSectionActive);

        // And a fresh 2.5 s confident-voice dwell re-engages it.
        constexpr int reengageBlocks = (int) (kSampleRate * 6.0 / kBlockSize);
        for (int block = 0; block < reengageBlocks; ++block)
        {
            fillSpeechLike (buffer, phase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }
        CHECK (agc.getDiagnostics().dialogSectionActive);
    }

    void testAgcMidStreamRePrepareResetsStateAndContinues()
    {
        // Hosts may call prepareToPlay mid-session (rate or buffer change).
        // prepare() must wipe live detector/gain state, leave the FloorActivity
        // counters untouched (deliberately not cleared — a mid-session prepare
        // must not look like a wrap), and the loop must re-engage at the new
        // rate. Every other agc.prepare() in this suite runs on a freshly
        // constructed object.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        auto params = defaultAgcParams();
        params.gateLufs = -80.0f;
        agc.setParams (params);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;
        constexpr int warmBlocks = (int) (kSampleRate * 6.0 / kBlockSize);
        for (int block = 0; block < warmBlocks; ++block)
        {
            fillSpeechLike (buffer, phase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            processAgcBlock (agc, buffer);
        }

        const auto warmDiag = agc.getDiagnostics();
        CHECK (warmDiag.dialogSectionActive);
        CHECK_GT (warmDiag.voiceScore, 0.60f);
        CHECK (std::isfinite (warmDiag.levelerGrDb));

        const auto before = agc.getFloorActivity();
        CHECK_GT (before.processedSamples, 0u);

        constexpr double newRate = 44100.0;
        agc.prepare (newRate, 2);

        const auto wiped = agc.getDiagnostics();
        CHECK (! wiped.dialogSectionActive);
        CHECK_LT (wiped.voiceScore, 1.0e-6f);
        CHECK (! wiped.spectrallyCollapsed);
        CHECK (! agc.isGated());
        CHECK_LT (std::abs (agc.getLastBiasDb()), 1.0e-6f);

        const auto afterPrepare = agc.getFloorActivity();
        CHECK (afterPrepare.processedSamples == before.processedSamples);
        CHECK (afterPrepare.gateHeldSamples == before.gateHeldSamples);
        CHECK (afterPrepare.hangHeldSamples == before.hangHeldSamples);

        agc.setParams (params);
        constexpr int reengageBlocks = (int) (newRate * 8.0 / kBlockSize);
        for (int block = 0; block < reengageBlocks; ++block)
        {
            fillSpeechLike (buffer, phase, dbToGain (-24.0f));
            agc.setSpectralFlatness (0.15f);
            const float grDb = processAgcBlock (agc, buffer);
            CHECK (std::isfinite (grDb));
        }

        const auto reDiag = agc.getDiagnostics();
        CHECK (reDiag.dialogSectionActive);
        CHECK_GT (reDiag.voiceScore, 0.60f);

        const auto after = agc.getFloorActivity();
        CHECK (after.processedSamples
               == before.processedSamples + (std::uint32_t) reengageBlocks * kBlockSize);
        CHECK_GT (after.processedSamples, afterPrepare.processedSamples);
    }

    void testVariCompAndSatGeneratedSafety()
    {
        juce::AudioBuffer<float> source (2, kBlockSize);
        juce::AudioBuffer<float> work (2, kBlockSize);
        double phase = 0.0;
        fillSine (source, phase, 997.0, 0.5f);

        mkc::dsp::VariComp comp;
        comp.prepare (kSampleRate, 2);

        work.makeCopyOf (source);
        float* compIo[2] = { work.getWritePointer (0), work.getWritePointer (1) };
        comp.process (compIo, work.getNumSamples());
        CHECK (buffersMatch (source, work, 1.0e-7f));

        mkc::dsp::VariComp::Params compParams;
        compParams.amount = 0.7f;
        compParams.dbiasNorm = 0.0f;
        compParams.targetLufs = -14.0f;
        comp.setParams (compParams);

        double hotPhase = 0.0;
        float maxCompOut = 0.0f;
        float maxCompGr = 0.0f;
        for (int block = 0; block < 64; ++block)
        {
            fillSine (work, hotPhase, 997.0, 1.25f);
            maxCompGr = std::max (maxCompGr, comp.process (compIo, work.getNumSamples()));
            maxCompOut = std::max (maxCompOut, maxAbsSample (work));
        }
        CHECK_GT (maxCompGr, 0.5f);
        CHECK (std::isfinite (maxCompOut));

        mkc::dsp::VariSaturator sat;
        sat.prepare (kSampleRate, 2);

        work.makeCopyOf (source);
        float* satIo[2] = { work.getWritePointer (0), work.getWritePointer (1) };
        sat.process (satIo, work.getNumSamples());
        CHECK (buffersMatch (source, work, 1.0e-7f));

        mkc::dsp::VariSaturator::Params satParams;
        satParams.amount = 0.5f;
        satParams.targetLufs = -14.0f;
        satParams.dbiasNorm = 0.0f;
        sat.setParams (satParams);
        sat.process (satIo, work.getNumSamples());

        CHECK (! buffersMatch (source, work, 1.0e-7f));
        CHECK (std::isfinite (sat.getSatLevel()));
        CHECK_GT (sat.getSatLevel(), 0.0f);
    }

    void testVariCompOffClearsStaleState()
    {
        auto makeParams = [] (float amount)
        {
            mkc::dsp::VariComp::Params params;
            params.amount = amount;
            params.dbiasNorm = 0.0f;
            params.targetLufs = -14.0f;
            return params;
        };

        mkc::dsp::VariComp warmed;
        mkc::dsp::VariComp fresh;
        warmed.prepare (kSampleRate, 2);
        fresh.prepare (kSampleRate, 2);

        warmed.setParams (makeParams (1.0f));

        juce::AudioBuffer<float> work (2, kBlockSize);
        double hotPhase = 0.0;
        float hotGrDb = 0.0f;
        for (int block = 0; block < 64; ++block)
        {
            fillSine (work, hotPhase, 997.0, 1.25f);
            float* io[2] = { work.getWritePointer (0), work.getWritePointer (1) };
            hotGrDb = std::max (hotGrDb, warmed.process (io, work.getNumSamples()));
        }
        CHECK_GT (hotGrDb, 0.5f);

        auto offParams = makeParams (0.0f);
        warmed.setParams (offParams);
        fillSine (work, hotPhase, 997.0, 0.25f);
        juce::AudioBuffer<float> bypassReference;
        bypassReference.makeCopyOf (work);
        {
            float* io[2] = { work.getWritePointer (0), work.getWritePointer (1) };
            const float offGrDb = warmed.process (io, work.getNumSamples());
            CHECK_LT (std::abs (offGrDb), 1.0e-6f);
        }
        CHECK (buffersMatch (work, bypassReference, 1.0e-7f));

        const auto activeParams = makeParams (0.5f);
        warmed.setParams (activeParams);
        fresh.setParams (activeParams);

        juce::AudioBuffer<float> warmedProbe (2, kBlockSize);
        juce::AudioBuffer<float> freshProbe (2, kBlockSize);
        double probePhase = 0.0;
        fillSine (warmedProbe, probePhase, 997.0, 0.5f);
        freshProbe.makeCopyOf (warmedProbe);

        float warmedGrDb = 0.0f;
        float freshGrDb = 0.0f;
        {
            float* io[2] = { warmedProbe.getWritePointer (0), warmedProbe.getWritePointer (1) };
            warmedGrDb = warmed.process (io, warmedProbe.getNumSamples());
        }
        {
            float* io[2] = { freshProbe.getWritePointer (0), freshProbe.getWritePointer (1) };
            freshGrDb = fresh.process (io, freshProbe.getNumSamples());
        }

        CHECK_LT (std::abs (warmedGrDb - freshGrDb), 1.0e-4f);
        CHECK (buffersMatch (warmedProbe, freshProbe, 1.0e-5f));
    }

    void testVariCompAndSatRejectUnsafeSamples()
    {
        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;
        fillSine (buffer, phase, 997.0, 0.25f);
        buffer.setSample (0, 0, std::numeric_limits<float>::quiet_NaN());
        buffer.setSample (1, 1, std::numeric_limits<float>::infinity());
        buffer.setSample (0, 2, 1.0e30f);
        buffer.setSample (1, 3, -1.0e30f);

        {
            mkc::dsp::VariComp comp;
            comp.prepare (kSampleRate, 2);
            mkc::dsp::VariComp::Params params;
            params.amount = 1.0f;
            params.dbiasNorm = 0.5f;
            params.targetLufs = -14.0f;
            comp.setParams (params);

            auto work = buffer;
            float* io[2] = { work.getWritePointer (0), work.getWritePointer (1) };
            const float gr = comp.process (io, work.getNumSamples());
            CHECK (std::isfinite (gr));
            CHECK (allSamplesFinite (work));
            CHECK_LE (maxAbsSample (work), 64.0f);
        }

        {
            mkc::dsp::VariSaturator sat;
            sat.prepare (kSampleRate, 2);
            mkc::dsp::VariSaturator::Params params;
            params.amount = 1.0f;
            params.dbiasNorm = 0.5f;
            params.targetLufs = -60.0f;
            sat.setParams (params);

            auto work = buffer;
            float* io[2] = { work.getWritePointer (0), work.getWritePointer (1) };
            sat.process (io, work.getNumSamples());
            CHECK (allSamplesFinite (work));
            CHECK_LE (maxAbsSample (work), 64.0f);
            CHECK (std::isfinite (sat.getSatLevel()));
        }
    }

    void testStereoStateDspIgnoresExtraPreparedChannels()
    {
        auto fillFourChannelHotFixture = [] (juce::AudioBuffer<float>& buffer, double& phase)
        {
            const double phaseInc = 2.0 * kPi * 997.0 / kSampleRate;
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const float x = 0.85f * (float) std::sin (phase);
                phase += phaseInc;
                buffer.setSample (0, n, x);
                buffer.setSample (1, n, -x);
                buffer.setSample (2, n, 0.20f + 0.00001f * (float) n);
                buffer.setSample (3, n, -0.25f + 0.00001f * (float) n);
            }
        };

        auto makeIo = [] (juce::AudioBuffer<float>& buffer)
        {
            return std::array<float*, 4> {
                buffer.getWritePointer (0),
                buffer.getWritePointer (1),
                buffer.getWritePointer (2),
                buffer.getWritePointer (3)
            };
        };

        juce::AudioBuffer<float> buffer (4, kBlockSize);
        juce::AudioBuffer<float> before (4, kBlockSize);

        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 4);
            auto params = defaultAgcParams();
            params.targetLufs = -40.0f;
            params.attackMs = 20.0f;
            params.releaseMs = 20.0f;
            params.depth = 1.0f;
            params.gateLufs = -80.0f;
            params.dialogBias = 0.0f;
            agc.setParams (params);

            double phase = 0.0;
            for (int block = 0; block < 32; ++block)
            {
                fillFourChannelHotFixture (buffer, phase);
                before.makeCopyOf (buffer);
                auto io = makeIo (buffer);
                agc.process (io.data(), buffer.getNumSamples());
            }

            CHECK (channelMatches (buffer, before, 2, 0.0f));
            CHECK (channelMatches (buffer, before, 3, 0.0f));
        }

        {
            mkc::dsp::VariComp comp;
            comp.prepare (kSampleRate, 4);
            mkc::dsp::VariComp::Params params;
            params.amount = 1.0f;
            params.targetLufs = -40.0f;
            params.dbiasNorm = 0.0f;
            comp.setParams (params);

            double phase = 0.0;
            for (int block = 0; block < 32; ++block)
            {
                fillFourChannelHotFixture (buffer, phase);
                before.makeCopyOf (buffer);
                auto io = makeIo (buffer);
                comp.process (io.data(), buffer.getNumSamples());
            }

            CHECK (channelMatches (buffer, before, 2, 0.0f));
            CHECK (channelMatches (buffer, before, 3, 0.0f));
        }

        {
            mkc::dsp::VariSaturator sat;
            sat.prepare (kSampleRate, 4);
            mkc::dsp::VariSaturator::Params params;
            params.amount = 1.0f;
            params.targetLufs = -14.0f;
            params.dbiasNorm = 0.0f;
            sat.setParams (params);

            double phase = 0.0;
            fillFourChannelHotFixture (buffer, phase);
            before.makeCopyOf (buffer);
            auto io = makeIo (buffer);
            sat.process (io.data(), buffer.getNumSamples());

            CHECK (channelMatches (buffer, before, 2, 0.0f));
            CHECK (channelMatches (buffer, before, 3, 0.0f));
        }
    }

    void testMalformedDspParamsStayFinite()
    {
        constexpr float nan = std::numeric_limits<float>::quiet_NaN();
        constexpr float inf = std::numeric_limits<float>::infinity();

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;
        fillSine (buffer, phase, 997.0, 0.5f);

        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 2);
            mkc::dsp::AgcLoop::Params params;
            params.targetLufs = -inf;
            params.attackMs = 0.0f;
            params.releaseMs = nan;
            params.maxBoostDb = inf;
            params.maxCutDb = -100.0f;
            params.gateLufs = nan;
            params.gateHoldMs = -10.0f;
            params.depth = inf;
            params.dialogBias = nan;
            agc.setParams (params);
            agc.setSpectralFlatness (nan);

            auto work = buffer;
            float* io[2] = { work.getWritePointer (0), work.getWritePointer (1) };
            const float gr = agc.process (io, work.getNumSamples());
            CHECK (std::isfinite (gr));
            CHECK (allSamplesFinite (work));
            CHECK (std::isfinite (agc.getDiagnostics().levelerGrDb));
        }

        {
            mkc::dsp::VariComp comp;
            comp.prepare (kSampleRate, 2);
            mkc::dsp::VariComp::Params params;
            params.amount = inf;
            params.dbiasNorm = nan;
            params.targetLufs = -inf;
            comp.setParams (params);

            auto work = buffer;
            float* io[2] = { work.getWritePointer (0), work.getWritePointer (1) };
            const float gr = comp.process (io, work.getNumSamples());
            CHECK (std::isfinite (gr));
            CHECK (allSamplesFinite (work));
        }

        {
            mkc::dsp::VariSaturator sat;
            sat.prepare (kSampleRate, 2);
            mkc::dsp::VariSaturator::Params params;
            params.amount = inf;
            params.dbiasNorm = nan;
            params.targetLufs = -inf;
            sat.setParams (params);

            auto work = buffer;
            float* io[2] = { work.getWritePointer (0), work.getWritePointer (1) };
            sat.process (io, work.getNumSamples());
            CHECK (allSamplesFinite (work));
            CHECK (std::isfinite (sat.getSatLevel()));
        }

        {
            mkc::dsp::TruePeakLimiter limiter;
            limiter.prepare (kSampleRate, 2, kBlockSize);
            mkc::dsp::TruePeakLimiter::Params params;
            params.ceilingDb = nan;
            params.releaseMs = 0.0f;
            params.lookaheadMs = inf;
            limiter.setParams (params);

            auto work = buffer;
            const float gr = limiter.process (work);
            CHECK (std::isfinite (gr));
            CHECK (allSamplesFinite (work));
        }
    }

    void testDspRawPointerProcessorsIgnoreInvalidIo()
    {
        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;
        fillSine (buffer, phase, 997.0, 0.25f);

        float* const* nullWriteIo = nullptr;
        float* badWriteIo[2] = { buffer.getWritePointer (0), nullptr };
        const float* const* nullReadIo = nullptr;
        const float* badReadIo[2] = { buffer.getReadPointer (0), nullptr };

        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 2);
            agc.setParams (defaultAgcParams());

            CHECK (std::isfinite (agc.process (nullWriteIo, kBlockSize)));
            CHECK (std::isfinite (agc.process (badWriteIo, kBlockSize)));
            CHECK (std::isfinite (agc.process (badWriteIo, -1)));
            CHECK (std::isfinite (agc.getDiagnostics().levelerGrDb));
        }

        {
            mkc::dsp::VariComp comp;
            comp.prepare (kSampleRate, 2);
            mkc::dsp::VariComp::Params params;
            params.amount = 1.0f;
            params.targetLufs = -14.0f;
            params.dbiasNorm = 0.5f;
            comp.setParams (params);

            CHECK (std::isfinite (comp.process (nullWriteIo, kBlockSize)));
            CHECK (std::isfinite (comp.process (badWriteIo, kBlockSize)));
            CHECK (std::isfinite (comp.process (badWriteIo, -1)));
        }

        {
            mkc::dsp::VariSaturator sat;
            sat.prepare (kSampleRate, 2);
            mkc::dsp::VariSaturator::Params params;
            params.amount = 1.0f;
            params.targetLufs = -14.0f;
            params.dbiasNorm = 0.5f;
            sat.setParams (params);

            sat.process (nullWriteIo, kBlockSize);
            sat.process (badWriteIo, kBlockSize);
            sat.process (badWriteIo, -1);
            CHECK (std::isfinite (sat.getSatLevel()));
        }

        {
            mkc::dsp::LoudnessMeter meter;
            meter.prepare (kSampleRate, 2);

            meter.process (nullReadIo, kBlockSize);
            meter.process (badReadIo, kBlockSize);
            meter.process (badReadIo, -1);
            CHECK (std::isfinite (meter.getMomentaryLufs()));
        }

        {
            mkc::dsp::SpectralFlatness flatness;
            flatness.prepare (kSampleRate);

            CHECK (std::isfinite (flatness.process (nullReadIo, kBlockSize)));
            CHECK (std::isfinite (flatness.process (badReadIo, kBlockSize)));
            CHECK (std::isfinite (flatness.process (badReadIo, -1)));
            CHECK (std::isfinite (flatness.getFlatness()));
        }
    }

    void testAgcRejectsUnsafeSamples()
    {
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);
        agc.setParams (defaultAgcParams());

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;
        fillSine (buffer, phase, 997.0, 0.25f);

        buffer.setSample (0, 0, std::numeric_limits<float>::quiet_NaN());
        buffer.setSample (1, 1, std::numeric_limits<float>::infinity());
        buffer.setSample (0, 2, 1.0e30f);
        buffer.setSample (1, 3, -1.0e30f);

        float* io[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
        const float gr = agc.process (io, buffer.getNumSamples());

        CHECK (std::isfinite (gr));
        CHECK (allSamplesFinite (buffer));
        CHECK_LE (maxAbsSample (buffer), 64.0f);

        const auto diagnostics = agc.getDiagnostics();
        CHECK (std::isfinite (diagnostics.levelerGrDb));
        CHECK (std::isfinite (diagnostics.voiceScore));
        CHECK (std::isfinite (diagnostics.baselineLufs));
    }

    void testSpectralFlatnessRejectsUnsafeSamples()
    {
        mkc::dsp::SpectralFlatness flatness;
        flatness.prepare (kSampleRate);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;

        for (int block = 0; block < 8; ++block)
        {
            fillSine (buffer, phase, 997.0, 0.25f);

            if (block == 0)
            {
                buffer.setSample (0, 0, std::numeric_limits<float>::quiet_NaN());
                buffer.setSample (1, 1, std::numeric_limits<float>::infinity());
                buffer.setSample (0, 2, 1.0e30f);
                buffer.setSample (1, 3, -1.0e30f);
            }

            const float* io[2] = { buffer.getReadPointer (0), buffer.getReadPointer (1) };
            const float f = flatness.process (io, buffer.getNumSamples());
            CHECK (std::isfinite (f));
            CHECK (f >= 0.0f && f <= 1.1f);
        }

        CHECK (std::isfinite (flatness.getFlatness()));
    }

    void testDspPrepareHandlesHostileHostInputs()
    {
        const double hostileRates[] {
            0.0,
            -48000.0,
            std::numeric_limits<double>::quiet_NaN(),
            std::numeric_limits<double>::infinity(),
            1000000000.0
        };

        for (double sampleRate : hostileRates)
        {
            juce::AudioBuffer<float> buffer (2, kBlockSize);
            double phase = 0.0;
            fillSine (buffer, phase, 997.0, 0.25f);
            float* io[2] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
            const float* constIn[2] = { buffer.getReadPointer (0), buffer.getReadPointer (1) };

            {
                mkc::dsp::KWeighting kw;
                kw.prepare (sampleRate, 2);
                float last = 0.0f;
                for (int n = 0; n < buffer.getNumSamples(); ++n)
                    last = kw.processSample (0, buffer.getSample (0, n));
                CHECK (std::isfinite (last));
            }

            {
                mkc::dsp::LoudnessMeter meter;
                meter.prepare (sampleRate, 2, std::numeric_limits<double>::infinity());
                meter.process (constIn, buffer.getNumSamples());
                CHECK (std::isfinite (meter.getMomentaryLufs()));
            }

            {
                mkc::dsp::SpectralFlatness flatness;
                flatness.prepare (sampleRate);
                const float f = flatness.process (io, buffer.getNumSamples());
                CHECK (std::isfinite (f));
                CHECK (f >= 0.0f);
            }

            {
                mkc::dsp::AgcLoop agc;
                agc.prepare (sampleRate, 2);
                agc.setParams (defaultAgcParams());
                agc.setSpectralFlatness (0.15f);
                const float gr = agc.process (io, buffer.getNumSamples());
                CHECK (std::isfinite (gr));
                CHECK (allSamplesFinite (buffer));
            }

            {
                mkc::dsp::VariComp comp;
                comp.prepare (sampleRate, 2);
                mkc::dsp::VariComp::Params params;
                params.amount = 0.5f;
                params.dbiasNorm = 0.0f;
                params.targetLufs = -14.0f;
                comp.setParams (params);
                const float gr = comp.process (io, buffer.getNumSamples());
                CHECK (std::isfinite (gr));
                CHECK (allSamplesFinite (buffer));
            }

            {
                mkc::dsp::VariSaturator sat;
                sat.prepare (sampleRate, 2);
                mkc::dsp::VariSaturator::Params params;
                params.amount = 0.3f;
                params.dbiasNorm = 0.0f;
                params.targetLufs = -14.0f;
                sat.setParams (params);
                sat.process (io, buffer.getNumSamples());
                CHECK (std::isfinite (sat.getSatLevel()));
                CHECK (allSamplesFinite (buffer));
            }

            {
                mkc::dsp::TruePeakLimiter limiter;
                limiter.prepare (sampleRate, 2, kBlockSize);
                mkc::dsp::TruePeakLimiter::Params params;
                params.ceilingDb = -1.0f;
                limiter.setParams (params);
                const float gr = limiter.process (buffer);
                CHECK (std::isfinite (gr));
                CHECK (allSamplesFinite (buffer));
            }
        }
    }

    void testDspHandlesVariableBlockSizes()
    {
        constexpr int maxHostileBlock = 4096;
        const int blockSizes[] { 0, 1, 2, 7, 64, 513, 2048, maxHostileBlock };

        mkc::dsp::SpectralFlatness flatness;
        mkc::dsp::AgcLoop agc;
        mkc::dsp::VariComp comp;
        mkc::dsp::VariSaturator sat;
        mkc::dsp::TruePeakLimiter limiter;

        flatness.prepare (kSampleRate);
        agc.prepare (kSampleRate, 2);
        agc.setParams (defaultAgcParams());

        comp.prepare (kSampleRate, 2);
        mkc::dsp::VariComp::Params compParams;
        compParams.amount = 0.5f;
        compParams.dbiasNorm = 0.0f;
        compParams.targetLufs = -14.0f;
        comp.setParams (compParams);

        sat.prepare (kSampleRate, 2);
        mkc::dsp::VariSaturator::Params satParams;
        satParams.amount = 0.3f;
        satParams.dbiasNorm = 0.0f;
        satParams.targetLufs = -14.0f;
        sat.setParams (satParams);

        limiter.prepare (kSampleRate, 2, maxHostileBlock);
        mkc::dsp::TruePeakLimiter::Params limiterParams;
        limiterParams.ceilingDb = -1.0f;
        limiter.setParams (limiterParams);

        double phase = 0.0;
        for (int blockSize : blockSizes)
        {
            juce::AudioBuffer<float> buffer (2, blockSize);
            if (blockSize > 0)
                fillSine (buffer, phase, 997.0, 0.5f);

            float* io[2] = {
                blockSize > 0 ? buffer.getWritePointer (0) : nullptr,
                blockSize > 0 ? buffer.getWritePointer (1) : nullptr
            };

            flatness.process (io, blockSize);
            agc.setSpectralFlatness (flatness.getFlatness(), flatness.getContrast());
            agc.setNeuralVoiceProbs (flatness.getNeuralProbs());
            const float agcGr = agc.process (io, blockSize);
            const float compGr = comp.process (io, blockSize);
            sat.process (io, blockSize);
            const float limiterGr = limiter.process (buffer);

            CHECK (std::isfinite (agcGr));
            CHECK (std::isfinite (compGr));
            CHECK (std::isfinite (sat.getSatLevel()));
            CHECK (std::isfinite (limiterGr));
            CHECK (allSamplesFinite (buffer));
        }
    }

    void testProcessorHandlesHostileBlocks()
    {
        LivestreamLevelerProcessor processor;
        processor.prepareToPlay (kSampleRate, 128);

        if (auto* bypass = processor.findParameter ("bypass"))
            bypass->setValueNotifyingHost (0.0f);

        const int blockSizes[] { 0, 1, 2, 7, 64, 129, 512, 2048 };
        double phase = 0.0;
        juce::MidiBuffer midi;

        for (int round = 0; round < 3; ++round)
        {
            for (int i = 0; i < (int) std::size (blockSizes); ++i)
            {
                const int blockSize = blockSizes[i];
                juce::AudioBuffer<float> buffer (2, blockSize);
                if (blockSize > 0)
                    fillSine (buffer, phase, 997.0, 0.25f);

                if (blockSize > 0)
                    buffer.setSample (0, 0, std::numeric_limits<float>::quiet_NaN());
                if (blockSize > 1)
                    buffer.setSample (1, 1, std::numeric_limits<float>::infinity());
                if (blockSize > 3)
                    buffer.setSample (0, 3, -std::numeric_limits<float>::infinity());
                if (blockSize > 5)
                    buffer.setSample (1, 5, 1.0e30f);
                if (blockSize > 7)
                    buffer.setSample (0, 7, -1.0e30f);

                if (auto* bypass = processor.findParameter ("bypass"))
                    bypass->setValueNotifyingHost (((round + i) & 1) ? 1.0f : 0.0f);

                if (((round + i) % 3) == 0)
                    processor.processBlockBypassed (buffer, midi);
                else
                    processor.processBlock (buffer, midi);

                CHECK (allSamplesFinite (buffer));
                CHECK_LE (maxAbsSample (buffer), 64.0f);
                CHECK (std::isfinite (processor.getOutputPeakDb()));
                CHECK (std::isfinite (processor.getLevelerGrDb()));
                CHECK (std::isfinite (processor.getDialogBiasDb()));
                CHECK (std::isfinite (processor.getVariGrDb()));
                CHECK (std::isfinite (processor.getLimiterGrDb()));
                CHECK (std::isfinite (processor.getVariSatLevel()));
            }
        }
    }

    void testProcessorAcceptsMonoLayout()
    {
        auto makeLayout = [] (const juce::AudioChannelSet& set)
        {
            juce::AudioProcessor::BusesLayout layout;
            layout.inputBuses.add (set);
            layout.outputBuses.add (set);
            return layout;
        };

        LivestreamLevelerProcessor processor;
        const auto mono = makeLayout (juce::AudioChannelSet::mono());
        const auto stereo = makeLayout (juce::AudioChannelSet::stereo());

        juce::AudioProcessor::BusesLayout mismatch;
        mismatch.inputBuses.add (juce::AudioChannelSet::mono());
        mismatch.outputBuses.add (juce::AudioChannelSet::stereo());

        CHECK (processor.isBusesLayoutSupported (mono));
        CHECK (processor.isBusesLayoutSupported (stereo));
        CHECK (! processor.isBusesLayoutSupported (mismatch));
        CHECK (processor.setBusesLayout (mono));
        CHECK (processor.getMainBusNumInputChannels() == 1);
        CHECK (processor.getMainBusNumOutputChannels() == 1);

        processor.setLicensedForTest (true);
        processor.setRateAndBufferSizeDetails (kSampleRate, 128);
        processor.prepareToPlay (kSampleRate, 128);

        juce::MidiBuffer midi;
        double phase = 0.0;
        juce::AudioBuffer<float> buffer (1, 128);
        for (int i = 0; i < 24; ++i)
        {
            fillSine (buffer, phase, 997.0, 0.25f);
            processor.processBlock (buffer, midi);
            CHECK (allSamplesFinite (buffer));
        }

        CHECK_LE (maxAbsSample (buffer), 64.0f);
        CHECK_GT (processor.getOutputPeakDb(), -80.0f);
        CHECK (std::isfinite (processor.getLevelerGrDb()));
        CHECK (std::isfinite (processor.getLimiterGrDb()));

        buffer.setSample (0, 0, std::numeric_limits<float>::quiet_NaN());
        if (buffer.getNumSamples() > 3)
            buffer.setSample (0, 3, std::numeric_limits<float>::infinity());
        processor.processBlock (buffer, midi);
        CHECK (allSamplesFinite (buffer));

        processor.processBlockBypassed (buffer, midi);
        CHECK (allSamplesFinite (buffer));
    }

    void testProcessorGeneratedShowTorture()
    {
        LivestreamLevelerProcessor processor;
        processor.setRateAndBufferSizeDetails (kSampleRate, 512);
        processor.prepareToPlay (kSampleRate, 512);

        CHECK (setProcessorParameter (processor, "inTrim", 2.0f));
        CHECK (setProcessorParameter (processor, "target", -11.0f));
        CHECK (setProcessorParameter (processor, "agcRange", 10.0f));
        CHECK (setProcessorParameter (processor, "pull", 7.0f));
        CHECK (setProcessorParameter (processor, "speed", 5.0f));
        CHECK (setProcessorParameter (processor, "voiceBias", 7.0f));
        CHECK (setTruePeakDb (processor, -1.0f));
        CHECK (setProcessorParameter (processor, "variComp", 5.0f));
        CHECK (setProcessorParameter (processor, "variSat", 3.0f));
        CHECK (setProcessorParameter (processor, "bypass", 0.0f));

        juce::MidiBuffer midi;
        double speechPhase = 0.0;
        double musicClock = 0.0;
        double applauseClock = 0.0;
        double lavClapClock = 0.0;
        std::uint32_t noiseState = 0x10203040u;
        std::uint32_t applauseNoise = 0x55667788u;
        std::uint32_t lavNoise = 0x90abcdefu;

        const int blockSizes[] { 512, 129, 2048, 64, 7, 1024, 511 };
        int blockIndex = 0;
        double elapsedSec = 0.0;
        float maxAbsAfterSettle = 0.0f;
        float maxOutputPeakDb = -100.0f;
        float maxLimiterGrDb = 0.0f;
        float maxLevelerCutDb = 0.0f;
        float minLevelerBoostDb = 0.0f;
        bool sawGateOnFloor = false;

        auto processGeneratedBlock = [&] (juce::AudioBuffer<float>& buffer)
        {
            processor.processBlock (buffer, midi);
            CHECK (allSamplesFinite (buffer));
            CHECK (std::isfinite (processor.getInputShortTermLufs()));
            CHECK (std::isfinite (processor.getShortTermLufs()));
            CHECK (std::isfinite (processor.getMomentaryLufs()));
            CHECK (std::isfinite (processor.getOutputPeakDb()));
            CHECK (std::isfinite (processor.getLevelerGrDb()));
            CHECK (std::isfinite (processor.getDialogBiasDb()));
            CHECK (std::isfinite (processor.getVariGrDb()));
            CHECK (std::isfinite (processor.getLimiterGrDb()));
            CHECK (std::isfinite (processor.getVariSatLevel()));
            CHECK (std::isfinite (processor.getVariDialogMix()));

            if (elapsedSec > 0.5)
                maxAbsAfterSettle = std::max (maxAbsAfterSettle, maxAbsSample (buffer));

            maxOutputPeakDb = std::max (maxOutputPeakDb, processor.getOutputPeakDb());
            maxLimiterGrDb = std::max (maxLimiterGrDb, processor.getLimiterGrDb());
            maxLevelerCutDb = std::max (maxLevelerCutDb, processor.getLevelerGrDb());
            minLevelerBoostDb = std::min (minLevelerBoostDb, processor.getLevelerGrDb());
            sawGateOnFloor = sawGateOnFloor || processor.isGateActive();
            elapsedSec += (double) buffer.getNumSamples() / kSampleRate;
        };

        auto runForSeconds = [&] (double seconds, auto&& fillBlock)
        {
            const double endSec = elapsedSec + seconds;
            while (elapsedSec < endSec)
            {
                const int blockSize = blockSizes[blockIndex++ % (int) std::size (blockSizes)];
                juce::AudioBuffer<float> buffer (2, blockSize);
                fillBlock (buffer);
                processGeneratedBlock (buffer);
            }
        };

        runForSeconds (8.0, [&] (juce::AudioBuffer<float>& buffer)
        {
            fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (-34.0f));
            addNaturalSpeechLike (buffer, speechPhase, dbToGain (-16.5f));
            addNatMicWash (buffer, noiseState, dbToGain (-34.0f));
        });

        CHECK_GT (processor.getDialogBiasDb(), 1.0f);

        runForSeconds (6.0, [&] (juce::AudioBuffer<float>& buffer)
        {
            fillLavClapTrain (buffer, lavClapClock, lavNoise, 9.0f);
            addApplauseLike (buffer, applauseClock, applauseNoise, dbToGain (-16.0f));
            addNatMicWash (buffer, noiseState, dbToGain (-27.0f));
        });

        float videoBiasDb = 0.0f;
        runForSeconds (8.0, [&] (juce::AudioBuffer<float>& buffer)
        {
            const double blockStart = musicClock;
            fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (-3.0f));
            addApplauseLike (buffer, applauseClock, applauseNoise, dbToGain (-20.0f));
            addNatMicWash (buffer, noiseState, dbToGain (-24.0f));

            constexpr int hitPeriodSamples = (int) (kSampleRate * 0.375);
            constexpr int hitLengthSamples = (int) (kSampleRate * 0.018);
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const int hitPos = ((int) blockStart + n) % hitPeriodSamples;
                const float hit = (hitPos < hitLengthSamples)
                    ? 1.3f * std::exp ((float) -hitPos / (float) (kSampleRate * 0.004))
                    : 0.0f;

                for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                {
                    const float biasedHit = (ch == 0 ? hit : -0.82f * hit);
                    const float driven = 2.4f * buffer.getSample (ch, n) + biasedHit;
                    buffer.setSample (ch, n, std::clamp (driven, -1.25f, 1.25f));
                }
            }
        });
        videoBiasDb = processor.getDialogBiasDb();

        runForSeconds (3.0, [&] (juce::AudioBuffer<float>& buffer)
        {
            for (int n = 0; n < buffer.getNumSamples(); ++n)
            {
                const float noise = dbToGain (-72.0f) * nextNoiseSample (noiseState);
                buffer.setSample (0, n, noise);
                buffer.setSample (1, n, 0.9f * noise);
            }
        });

        runForSeconds (8.0, [&] (juce::AudioBuffer<float>& buffer)
        {
            fillDenseChorusLike (buffer, musicClock, noiseState, dbToGain (-34.0f));
            addNaturalSpeechLike (buffer, speechPhase, dbToGain (-16.5f));
            addNatMicWash (buffer, noiseState, dbToGain (-34.0f));
        });

        const float finalBiasDb = processor.getDialogBiasDb();

        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
        {
            std::cout << "Processor generated show torture"
                      << " maxAbsAfterSettle=" << maxAbsAfterSettle
                      << " maxOutputPeakDb=" << maxOutputPeakDb
                      << " maxLimiterGrDb=" << maxLimiterGrDb
                      << " maxLevelerCutDb=" << maxLevelerCutDb
                      << " minLevelerBoostDb=" << minLevelerBoostDb
                      << " videoBiasDb=" << videoBiasDb
                      << " finalBiasDb=" << finalBiasDb
                      << " gateOnFloor=" << sawGateOnFloor
                      << '\n';
        }

        CHECK_LT (maxAbsAfterSettle, 1.05f);
        CHECK_LT (maxOutputPeakDb, 0.25f);
        CHECK_GT (maxLimiterGrDb, 2.0f);
        CHECK_GT (maxLevelerCutDb, 1.0f);
        CHECK_LT (minLevelerBoostDb, -2.0f);
        CHECK_LT (videoBiasDb, 2.0f);
        CHECK (sawGateOnFloor);
        CHECK_GT (finalBiasDb, 2.0f);
        CHECK_GT (finalBiasDb, videoBiasDb + 1.5f);
    }

    // Demo expires while the AGC holds a large correction, the program
    // changes during the expired-passthrough window, then the user
    // activates mid-session. The wet chain must come back from a fresh
    // reset (pre-rolled on the CURRENT program), not from the stale gain
    // it held at expiry — a stale double-digit boost against now-loud
    // material would slam the limiter on air; a stale cut would duck a
    // now-quiet feed even further.
    void runExpiredDemoActivationScenario (float demoLevelDb, float postAmp,
                                           bool expectBoostBeforeExpiry)
    {
        LivestreamLevelerProcessor processor;
        processor.setLicensedForTest (false);
        processor.startTrial();
        processor.setRateAndBufferSizeDetails (kSampleRate, 512);
        processor.prepareToPlay (kSampleRate, 512);

        CHECK (setProcessorParameter (processor, "bypass", 0.0f));
        // Speed 10 = the fastest ballistics the map offers (200/700 ms) so
        // the AGC converges on each program phase within test-friendly time.
        CHECK (setProcessorParameter (processor, "speed", 10.0f));
        // Dialog bias off so the speech fixture is levelled against the
        // full Target LUFS — the point here is gain magnitude, not bias.
        CHECK (setProcessorParameter (processor, "voiceBias", 0.0f));

        juce::MidiBuffer midi;
        double phase = 0.0, speechPhase = 0.0;

        // Demo-phase program: the speech fixture (earns real AGC boost —
        // a bare sine or the synthetic chorus is held back by the
        // harmonicity gate / noise-floor guard and builds little lift).
        // Post-expiry program: a sine with a known peak so the dry-
        // passthrough amplitude check has an exact reference.
        auto runSecondsMusic = [&] (double seconds, float levelDb)
        {
            const int total = (int) (seconds * kSampleRate);
            for (int done = 0; done < total;)
            {
                const int n = std::min (512, total - done);
                juce::AudioBuffer<float> buffer (2, n);
                fillNaturalSpeechLike (buffer, speechPhase, dbToGain (levelDb));
                processor.processBlock (buffer, midi);
                CHECK (allSamplesFinite (buffer));
                done += n;
            }
        };
        auto runSecondsSine = [&] (double seconds, float amp, auto&& perBlock)
        {
            const int total = (int) (seconds * kSampleRate);
            for (int done = 0; done < total;)
            {
                const int n = std::min (512, total - done);
                juce::AudioBuffer<float> buffer (2, n);
                fillSine (buffer, phase, 997.0, amp);
                processor.processBlock (buffer, midi);
                CHECK (allSamplesFinite (buffer));
                perBlock (buffer);
                done += n;
            }
        };

        // 1) Demo running: let the AGC converge on the demo-phase program
        //    and confirm it is actually holding a meaningful correction.
        runSecondsMusic (20.0, demoLevelDb);
        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") != nullptr)
            std::cout << "expiry-scenario demo settled gr=" << processor.getLevelerGrDb()
                      << " inLufs=" << processor.getInputShortTermLufs()
                      << " outLufs=" << processor.getShortTermLufs()
                      << '\n';
        if (expectBoostBeforeExpiry)
            CHECK (processor.getLevelerGrDb() <= -4.0f);
        else
            CHECK (processor.getLevelerGrDb() >=  4.0f);

        // 2) Demo expires; run past the 50 ms fade so the passthrough
        //    branch settles and the wet chain stops being processed.
        processor.forceDemoExpiredForTest();
        CHECK (processor.isDemoExpired());
        runSecondsMusic (1.0, demoLevelDb);

        // 3) Program changes while expired — the chain never hears this.
        runSecondsSine (2.0, postAmp, [] (juce::AudioBuffer<float>&) {});

        // 4) Activation mid-session (same commit path the async worker's
        //    completion uses).
        LivestreamLevelerProcessor::ActivationResult ok;
        ok.ok   = true;
        ok.slug = "TEST";
        processor.applyActivationResult (ok);
        CHECK (processor.isLicensed());

        // The stale gain direction must never reappear after activation:
        // the chain was reset, so any correction rebuilds from unity
        // toward the CURRENT program. (The opposite direction is the
        // correct response to the new material and is unconstrained.)
        auto checkNoStaleGain = [&]
        {
            if (expectBoostBeforeExpiry)
                CHECK (processor.getLevelerGrDb() >= -2.0f);   // stale boost gone
            else
                CHECK (processor.getLevelerGrDb() <=  2.0f);   // stale cut gone
        };

        // Pre-roll window: output must stay on the dry passthrough while
        // the freshly reset detectors converge.
        float maxAbsPreroll = 0.0f;
        runSecondsSine (0.4, postAmp, [&] (juce::AudioBuffer<float>& b)
        {
            maxAbsPreroll = std::max (maxAbsPreroll, maxAbsSample (b));
            checkNoStaleGain();
        });
        CHECK_LE (maxAbsPreroll, postAmp * 1.25f + 1.0e-3f);

        // Through the fade-in and well past it.
        float maxAbsPostFade = 0.0f;
        runSecondsSine (3.0, postAmp, [&] (juce::AudioBuffer<float>& b)
        {
            maxAbsPostFade = std::max (maxAbsPostFade, maxAbsSample (b));
            checkNoStaleGain();
        });

        if (expectBoostBeforeExpiry)
        {
            // Loud program after a stale-boost history: with the reset in
            // place the AGC only ever cuts here, so the output can't run
            // meaningfully hotter than the input. The stale +12 dB boost
            // would pin this at the limiter ceiling (~0.89) instead.
            CHECK_LE (maxAbsPostFade, postAmp * 2.0f);
        }
    }

    void testProcessorActivationAfterDemoExpiryResetsChain()
    {
        // Quiet demo (AGC builds a real boost) → loud program at activation.
        runExpiredDemoActivationScenario (-18.0f, 0.25f, true);
        // Hot demo (AGC builds a real cut) → quiet program at activation.
        runExpiredDemoActivationScenario (2.0f, 0.03f, false);
    }

    void testProcessorHandlesHostilePrepareBlockSizes()
    {
        const int prepareBlockSizes[] { -1024, -1, 0, 1, 7, 64 };
        juce::MidiBuffer midi;

        for (int prepareBlockSize : prepareBlockSizes)
        {
            LivestreamLevelerProcessor processor;
            processor.prepareToPlay (kSampleRate, prepareBlockSize);

            juce::AudioBuffer<float> buffer (2, 2048);
            double phase = 0.0;
            fillSine (buffer, phase, 997.0, 0.25f);

            processor.processBlock (buffer, midi);

            CHECK (allSamplesFinite (buffer));
            CHECK_LE (maxAbsSample (buffer), 64.0f);
            CHECK (std::isfinite (processor.getOutputPeakDb()));
            CHECK (std::isfinite (processor.getLevelerGrDb()));
            CHECK (std::isfinite (processor.getLimiterGrDb()));
        }
    }

    void testProcessorReleaseClearsRuntimeReadouts()
    {
        LivestreamLevelerProcessor processor;
        processor.prepareToPlay (kSampleRate, 128);

        juce::AudioBuffer<float> buffer (2, 512);
        double phase = 0.0;
        juce::MidiBuffer midi;

        for (int i = 0; i < 6; ++i)
        {
            fillSine (buffer, phase, 997.0, 0.75f);
            processor.processBlock (buffer, midi);
        }

        processor.releaseResources();

        CHECK (std::abs (processor.getOutputPeakDb() - -100.0f) < 0.001f);
        CHECK (std::abs (processor.getLevelerGrDb()) < 0.001f);
        CHECK (std::abs (processor.getDialogBiasDb()) < 0.001f);
        CHECK (std::abs (processor.getVariGrDb()) < 0.001f);
        CHECK (std::abs (processor.getLimiterGrDb()) < 0.001f);
        CHECK (std::abs (processor.getVariSatLevel()) < 0.001f);
        CHECK (! processor.isGateActive());

        processor.prepareToPlay (kSampleRate, 128);
        fillSine (buffer, phase, 997.0, 0.75f);
        processor.processBlock (buffer, midi);
        CHECK (allSamplesFinite (buffer));
        CHECK (std::isfinite (processor.getOutputPeakDb()));
        CHECK (std::isfinite (processor.getLevelerGrDb()));
    }

    // Limiters report latency per active mode: True Peak stays the default
    // and reports the oversampled brickwall's positive latency; Zero Latency
    // is 0 samples at every rate. The mode is read from the persisted
    // parameter only in prepareToPlay, so a change while running stays
    // pending until the host re-prepares.
    void testProcessorReportsLatencyPerLimiterMode()
    {
        // Default: True Peak reports positive latency at every rate and stays
        // stable on re-prepare.
        int latencyAt48k = 0;
        for (const double sr : { 44100.0, 48000.0, 96000.0, 192000.0 })
        {
            LivestreamLevelerProcessor processor;
            processor.setRateAndBufferSizeDetails (sr, 512);
            processor.prepareToPlay (sr, 512);

            const int lat = processor.getLatencySamples();
            CHECK_GT (lat, 0);
            CHECK_LT (lat, (int) (0.020 * sr));   // sane bound: well under 20 ms
            CHECK (processor.getActiveLimiterMode() == 1);

            if (sr == 48000.0) latencyAt48k = lat;
            if (sr == 96000.0) CHECK_GT (lat, latencyAt48k);

            // Re-preparing at the same spec must keep the report stable.
            processor.prepareToPlay (sr, 512);
            CHECK (processor.getLatencySamples() == lat);
        }

        // Zero Latency mode reports 0 at every rate and stays stable on re-prepare.
        for (const double sr : { 44100.0, 48000.0, 96000.0, 192000.0 })
        {
            LivestreamLevelerProcessor processor;
            CHECK (setProcessorParameter (processor, "limiterMode", 0.0f));
            processor.setRateAndBufferSizeDetails (sr, 512);
            processor.prepareToPlay (sr, 512);
            CHECK (processor.getActiveLimiterMode() == 0);
            CHECK (processor.getLatencySamples() == 0);

            processor.prepareToPlay (sr, 512);
            CHECK (processor.getLatencySamples() == 0);
        }
    }

    void testProcessorLimiterModeSwitchesCleanlyAfterPrepare()
    {
        auto measureImpulseLatency = [] (LivestreamLevelerProcessor& proc, bool checkZeroAlloc)
        {
            setProcessorParameter (proc, "bypass",   0.0f);
            setProcessorParameter (proc, "inTrim",   0.0f);
            setProcessorParameter (proc, "variComp", 0.0f);
            setProcessorParameter (proc, "variSat",  0.0f);
            setProcessorParameter (proc, "agcRange", 0.0f);
            setProcessorParameter (proc, "pull",     0.0f);

            const int reported = proc.getLatencySamples();
            const int totalSamples = reported + 512;
            juce::AudioBuffer<float> buf (2, 256);
            juce::MidiBuffer midi;
            int peakIdx = -1;
            float peakVal = 0.0f;

            std::size_t allocations = 0;
            {
                ScopedRealtimeAllocationTrap trap;
                for (int offset = 0; offset < totalSamples; offset += 256)
                {
                    buf.clear();
                    if (offset == 0)
                    {
                        buf.setSample (0, 0, 0.25f);
                        buf.setSample (1, 0, 0.25f);
                    }
                    proc.processBlock (buf, midi);
                    for (int n = 0; n < 256; ++n)
                    {
                        const float v = std::abs (buf.getSample (0, n));
                        if (v > peakVal)
                        {
                            peakVal = v;
                            peakIdx = offset + n;
                        }
                    }
                }
                allocations = gRealtimeAllocationCount.load (std::memory_order_relaxed);
            }
            if (checkZeroAlloc)
                CHECK (allocations == 0);
            CHECK_GT (peakVal, 0.05f);
            return peakIdx;
        };

        // (1) prepareToPlay -> setStateInformation(Zero Latency) order
        // (common in AU hosts, Pro Tools, WaveLab, JUCE AudioPluginHost):
        // restoring a Zero Latency session after prepare must switch active
        // mode, reported latency, and actual impulse alignment to 0 samples
        // without allocating on the audio thread.
        juce::MemoryBlock zlState;
        {
            LivestreamLevelerProcessor saved;
            saved.setLimiterMode (0, false);
            saved.getStateInformation (zlState);
        }
        {
            LivestreamLevelerProcessor proc;
            proc.setLicensedForTest (true);
            proc.setPlayConfigDetails (2, 2, 48000.0, 256);
            proc.prepareToPlay (48000.0, 256);
            const int tpLatency = proc.getLatencySamples();
            CHECK (proc.getActiveLimiterMode() == 1);
            CHECK_GT (tpLatency, 0);

            proc.setStateInformation (zlState.getData(), (int) zlState.getSize());
            CHECK (proc.getActiveLimiterMode() == 0);
            CHECK (proc.getLatencySamples() == 0);
            CHECK (measureImpulseLatency (proc, true) == 0);

            // Switching back to True Peak via setLimiterMode updates latency
            // and impulse position cleanly with zero audio-thread allocations.
            proc.setLimiterMode (1, false);
            CHECK (proc.getActiveLimiterMode() == 1);
            CHECK (proc.getLatencySamples() == tpLatency);
            CHECK (measureImpulseLatency (proc, true) == tpLatency);
        }
    }

    // Input/output trim are host-automatable and were applied as single
    // block-wide gains — a parameter jump produced a hard step at the
    // block boundary. Both are now ramped across the block; this feeds a
    // steady sine through a neutralized chain (AGC frozen, comp/sat off),
    // jumps each trim by +12 dB, and asserts no sample-to-sample step
    // anywhere near the un-ramped discontinuity size.
    void testProcessorRampsTrimJumps()
    {
        for (const char* trimId : { "inTrim", "outTrim" })
        {
            LivestreamLevelerProcessor processor;
            processor.setRateAndBufferSizeDetails (kSampleRate, 512);
            processor.prepareToPlay (kSampleRate, 512);

            CHECK (setProcessorParameter (processor, "bypass",   0.0f));
            CHECK (setProcessorParameter (processor, "agcRange", 0.0f));
            CHECK (setProcessorParameter (processor, "variComp", 0.0f));
            CHECK (setProcessorParameter (processor, "variSat",  0.0f));
            CHECK (setProcessorParameter (processor, trimId,     0.0f));

            juce::MidiBuffer midi;
            double phase = 0.0;
            constexpr float amp = 0.05f;

            // Settle: bypass crossfade lands fully wet, limiter startup
            // safety decides, meters converge.
            float prevLast = 0.0f;
            for (int i = 0; i < (int) (kSampleRate * 2.0 / 512.0); ++i)
            {
                juce::AudioBuffer<float> buffer (2, 512);
                fillSine (buffer, phase, 997.0, amp);
                processor.processBlock (buffer, midi);
                prevLast = buffer.getSample (0, 511);
            }

            // Jump the trim +12 dB and inspect the very next block,
            // including the boundary against the previous block's last
            // sample. An un-ramped step would be ~amp * (10^(12/20)-1)
            // ≈ 0.15; the sine's own slope plus the ramp stays under
            // ~0.01 per sample.
            CHECK (setProcessorParameter (processor, trimId, 12.0f));

            juce::AudioBuffer<float> buffer (2, 512);
            fillSine (buffer, phase, 997.0, amp);
            processor.processBlock (buffer, midi);

            float maxDelta = std::abs (buffer.getSample (0, 0) - prevLast);
            for (int n = 1; n < 512; ++n)
                maxDelta = std::max (maxDelta,
                    std::abs (buffer.getSample (0, n) - buffer.getSample (0, n - 1)));

            CHECK_LT (maxDelta, 0.05f);
        }
    }

    void testProcessorRejectsMalformedState()
    {
        LivestreamLevelerProcessor processor;
        CHECK (setProcessorParameter (processor, "target", -20.0f));
        CHECK (setProcessorParameter (processor, "agcRange", 4.0f));

        const float targetBefore = readProcessorParameter (processor, "target", 999.0f);
        const float rangeBefore = readProcessorParameter (processor, "agcRange", 999.0f);

        processor.setStateInformation (nullptr, 64);
        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - targetBefore) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "agcRange", 999.0f) - rangeBefore) < 0.001f);

        const char garbage[] = "not a juce plugin state blob";
        processor.setStateInformation (garbage, (int) sizeof (garbage));
        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - targetBefore) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "agcRange", 999.0f) - rangeBefore) < 0.001f);

        juce::MemoryBlock wrongTagBlock;
        juce::XmlElement wrongTag ("NotStreamLevelerState");
        LivestreamLevelerProcessor::copyXmlToBinary (wrongTag, wrongTagBlock);
        processor.setStateInformation (wrongTagBlock.getData(), (int) wrongTagBlock.getSize());
        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - targetBefore) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "agcRange", 999.0f) - rangeBefore) < 0.001f);

        juce::MemoryBlock emptyStateBlock;
        juce::XmlElement emptyState (processor.apvts.state.getType().toString());
        LivestreamLevelerProcessor::copyXmlToBinary (emptyState, emptyStateBlock);
        processor.setStateInformation (emptyStateBlock.getData(), (int) emptyStateBlock.getSize());
        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - targetBefore) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "agcRange", 999.0f) - rangeBefore) < 0.001f);
    }

    void testProcessorClampsRestoredParameterState()
    {
        LivestreamLevelerProcessor processor;

        juce::MemoryBlock stateBlock;
        processor.getStateInformation (stateBlock);
        auto xml = std::unique_ptr<juce::XmlElement> (
            LivestreamLevelerProcessor::getXmlFromBinary (stateBlock.getData(), (int) stateBlock.getSize()));
        CHECK (xml != nullptr);
        if (xml == nullptr)
            return;

        auto* targetXml = findParameterXml (*xml, "target");
        auto* rangeXml = findParameterXml (*xml, "agcRange");
        CHECK (targetXml != nullptr);
        CHECK (rangeXml != nullptr);
        if (targetXml == nullptr || rangeXml == nullptr)
            return;

        targetXml->setAttribute ("value", 1000.0);
        rangeXml->setAttribute ("value", -1000.0);

        juce::MemoryBlock hostileStateBlock;
        LivestreamLevelerProcessor::copyXmlToBinary (*xml, hostileStateBlock);
        processor.setStateInformation (hostileStateBlock.getData(), (int) hostileStateBlock.getSize());

        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - -8.0f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "agcRange", 999.0f) - 0.0f) < 0.001f);
    }

    void testProcessorRestoresStateContainingRetiredParameter()
    {
        // Sessions saved before Vocal Rider was retired still carry a
        // <PARAM id="vocalRider"> entry. Restoring one must not throw the
        // rest of the state away — the failure mode would be an operator
        // reopening last Sunday's project to default settings.
        LivestreamLevelerProcessor processor;

        juce::MemoryBlock stateBlock;
        processor.getStateInformation (stateBlock);
        auto xml = std::unique_ptr<juce::XmlElement> (
            LivestreamLevelerProcessor::getXmlFromBinary (stateBlock.getData(), (int) stateBlock.getSize()));
        CHECK (xml != nullptr);
        if (xml == nullptr)
            return;

        CHECK (findParameterXml (*xml, "vocalRider") == nullptr);

        auto* targetXml = findParameterXml (*xml, "target");
        CHECK (targetXml != nullptr);
        if (targetXml == nullptr)
            return;
        targetXml->setAttribute ("value", -16.0);

        auto* legacy = xml->createNewChildElement ("PARAM");
        legacy->setAttribute ("id", "vocalRider");
        legacy->setAttribute ("value", 1.0);

        juce::MemoryBlock legacyStateBlock;
        LivestreamLevelerProcessor::copyXmlToBinary (*xml, legacyStateBlock);
        processor.setStateInformation (legacyStateBlock.getData(), (int) legacyStateBlock.getSize());

        // The retired id stays unknown, and the neighbouring value survives.
        CHECK (processor.apvts.getParameter ("vocalRider") == nullptr);
        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - -16.0f) < 0.001f);
    }

    // Preset tests run against a throwaway directory instead of the real
    // ~/Library/Application Support/StreamLeveler folder.
    struct PresetDirGuard
    {
        PresetDirGuard()
            : dir (juce::File::getSpecialLocation (juce::File::tempDirectory)
                       .getChildFile ("slvl_presets_" + juce::String (juce::Random().nextInt64())))
        {
            dir.createDirectory();
            LivestreamLevelerProcessor::setUserPresetDirectoryForTest (dir);
        }

        ~PresetDirGuard()
        {
            LivestreamLevelerProcessor::setUserPresetDirectoryForTest (juce::File());
            dir.deleteRecursively();
        }

        juce::File dir;
    };

    void testProcessorMidStreamRateAndLayoutChangesAndCrossRateState()
    {
        auto makeLayout = [] (const juce::AudioChannelSet& set)
        {
            juce::AudioProcessor::BusesLayout layout;
            layout.inputBuses.add (set);
            layout.outputBuses.add (set);
            return layout;
        };

        LivestreamLevelerProcessor processor;
        processor.setLicensedForTest (true);
        processor.setRateAndBufferSizeDetails (48000.0, 512);
        processor.prepareToPlay (48000.0, 512);
        const int lat48k = processor.getLatencySamples();
        CHECK_GT (lat48k, 0);

        juce::MidiBuffer midi;
        double phase = 0.0;
        for (int b = 0; b < 20; ++b)
        {
            juce::AudioBuffer<float> buf (2, 512);
            fillSpeechLike (buf, phase, dbToGain (-20.0f));
            processor.processBlock (buf, midi);
            CHECK (allSamplesFinite (buf));
        }

        // Mid-stream rate change: 48 kHz -> 44.1 kHz -> 96 kHz.
        processor.setRateAndBufferSizeDetails (44100.0, 256);
        processor.prepareToPlay (44100.0, 256);
        CHECK_GT (processor.getLatencySamples(), 0);
        for (int b = 0; b < 20; ++b)
        {
            juce::AudioBuffer<float> buf (2, 256);
            fillSpeechLike (buf, phase, dbToGain (-20.0f));
            processor.processBlock (buf, midi);
            CHECK (allSamplesFinite (buf));
        }

        processor.setRateAndBufferSizeDetails (96000.0, 512);
        processor.prepareToPlay (96000.0, 512);
        CHECK_GT (processor.getLatencySamples(), lat48k);
        for (int b = 0; b < 20; ++b)
        {
            juce::AudioBuffer<float> buf (2, 512);
            fillSpeechLike (buf, phase, dbToGain (-20.0f));
            processor.processBlock (buf, midi);
            CHECK (allSamplesFinite (buf));
        }

        // Save state at 96 kHz with non-default host and internal parameters.
        CHECK (setProcessorParameter (processor, "target",    -18.5f));
        CHECK (setProcessorParameter (processor, "inTrim",     4.0f));
        CHECK (setProcessorParameter (processor, "voiceBias",  5.0f));
        CHECK (setProcessorParameter (processor, "speed",      8.0f));
        juce::MemoryBlock savedAt96k;
        processor.getStateInformation (savedAt96k);
        CHECK_GT ((int) savedAt96k.getSize(), 0);

        // Mid-stream stereo -> mono -> stereo switch.
        CHECK (processor.setBusesLayout (makeLayout (juce::AudioChannelSet::mono())));
        processor.setRateAndBufferSizeDetails (48000.0, 128);
        processor.prepareToPlay (48000.0, 128);
        for (int b = 0; b < 16; ++b)
        {
            juce::AudioBuffer<float> monoBuf (1, 128);
            fillSine (monoBuf, phase, 440.0, 0.25f);
            processor.processBlock (monoBuf, midi);
            CHECK (allSamplesFinite (monoBuf));
        }

        CHECK (processor.setBusesLayout (makeLayout (juce::AudioChannelSet::stereo())));
        processor.setRateAndBufferSizeDetails (44100.0, 256);
        processor.prepareToPlay (44100.0, 256);

        // Cross-rate restore onto a fresh 44.1 kHz processor.
        LivestreamLevelerProcessor restoredProc;
        restoredProc.setLicensedForTest (true);
        restoredProc.setRateAndBufferSizeDetails (44100.0, 256);
        restoredProc.prepareToPlay (44100.0, 256);
        restoredProc.setStateInformation (savedAt96k.getData(), (int) savedAt96k.getSize());

        CHECK (std::abs (readProcessorParameter (restoredProc, "target",    999.0f) - -18.5f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (restoredProc, "inTrim",    999.0f) -   4.0f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (restoredProc, "voiceBias", 999.0f) -   5.0f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (restoredProc, "speed",     999.0f) -   8.0f) < 0.001f);

        for (int b = 0; b < 16; ++b)
        {
            juce::AudioBuffer<float> buf (2, 256);
            fillSpeechLike (buf, phase, dbToGain (-20.0f));
            restoredProc.processBlock (buf, midi);
            CHECK (allSamplesFinite (buf));
        }
    }

    void testFactoryPresetsApplyExpectedValues()
    {
        CHECK (mkc::factoryPresetCount() == 2);
        CHECK (mkc::factoryPresetName (0) == "START HERE");
        CHECK (mkc::factoryPresetName (1) == "Broadcast Dialnorm -24");
        CHECK (mkc::factoryPresetName (-1).isEmpty());
        CHECK (mkc::factoryPresetName (99).isEmpty());

        LivestreamLevelerProcessor processor;
        CHECK (setProcessorParameter (processor, "inTrim",    9.0f));
        CHECK (setProcessorParameter (processor, "target",   -9.0f));
        CHECK (setProcessorParameter (processor, "floor",   -25.0f));
        CHECK (setProcessorParameter (processor, "voiceBias", 2.0f));

        mkc::applyFactoryPreset (processor, 1);
        CHECK (std::abs (readProcessorParameter (processor, "inTrim",    999.0f) -   0.0f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "target",    999.0f) - -17.0f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "floor",     999.0f) - -40.0f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "voiceBias", 999.0f) -   7.0f) < 0.001f);

        mkc::applyFactoryPreset (processor, 0);
        CHECK (std::abs (readProcessorParameter (processor, "target",    999.0f) - -14.0f) < 0.001f);

        // Out-of-range preset indices must no-op.
        mkc::applyFactoryPreset (processor, -1);
        mkc::applyFactoryPreset (processor, 99);
        CHECK (std::abs (readProcessorParameter (processor, "target",    999.0f) - -14.0f) < 0.001f);
    }

    void testOscBridgeInboundAndOutbound()
    {
        LivestreamLevelerProcessor processor;
        bool bypassState = false;
        float simLimGr = 0.0f;

        // Pass listenPort=0 so tests never contend with a running instance on
        // UDP 9000; drive inbound handlers and outbound timer ticks directly.
        mkc::OscBridge bridge (
            processor.apvts,
            [] { return -2.5f; },
            [] { return -14.2f; },
            [&] { return simLimGr; },
            [] { return true; },
            [] { return false; },
            [] { return false; },
            [&] (bool on) { bypassState = on; },
            0,
            19091);

        bridge.handleMessageForTest (juce::OSCMessage ("/ll/1/bypass", (juce::int32) 1));
        CHECK (bypassState);
        bridge.handleMessageForTest (juce::OSCMessage ("/ll/1/bypass", 0.0f));
        CHECK (! bypassState);

        bridge.handleMessageForTest (juce::OSCMessage ("/ll/1/knob/target", -18.5f));
        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - -18.5f) < 0.001f);

        bridge.handleMessageForTest (juce::OSCMessage ("/ll/1/knob/inTrim", 6.0f));
        CHECK (std::abs (readProcessorParameter (processor, "inTrim", 999.0f) - 6.0f) < 0.001f);

        bridge.handleMessageForTest (juce::OSCMessage ("/ll/1/knob/truePeak", -3.0f));
        if (auto* peakChoice = dynamic_cast<juce::AudioParameterChoice*> (
                processor.apvts.getParameter ("truePeak")))
            CHECK (std::abs (mkc::TruePeakCeilings::dbFromIndex (peakChoice->getIndex()) - -3.0f) < 0.001f);

        // Nested bundle with an int32 floor write and a non-finite argument (ignored).
        juce::OSCBundle bundle;
        bundle.addElement (juce::OSCMessage ("/ll/1/knob/floor", (juce::int32) -45));
        bundle.addElement (juce::OSCMessage ("/ll/1/knob/target", std::numeric_limits<float>::quiet_NaN()));
        bridge.handleBundleForTest (bundle);
        CHECK (std::abs (readProcessorParameter (processor, "floor",  999.0f) - -45.0f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - -18.5f) < 0.001f);

        // Exercise outbound tick path including alarm engage/release transitions.
        simLimGr = 2.0f;
        for (int i = 0; i < 25; ++i)
            bridge.tickForTest();
        simLimGr = 0.0f;
        for (int i = 0; i < 95; ++i)
            bridge.tickForTest();
    }

    void testUserPresetSaveLoadRoundtrip()
    {
        // A preset rides the getStateInformation/setStateInformation path,
        // so a save captures host params AND internal engine params (speed
        // etc.) and a load restores both.
        PresetDirGuard presets;
        LivestreamLevelerProcessor processor;

        CHECK (setProcessorParameter (processor, "target", -17.0f));
        CHECK (setProcessorParameter (processor, "inTrim", 3.5f));
        CHECK (setProcessorParameter (processor, "speed", 7.0f));

        CHECK (processor.saveUserPreset ("Sunday Broadcast"));
        CHECK (processor.getUserPresetNames().contains ("Sunday Broadcast"));

        CHECK (setProcessorParameter (processor, "target", -8.0f));
        CHECK (setProcessorParameter (processor, "inTrim", -6.0f));
        CHECK (setProcessorParameter (processor, "speed", 1.0f));

        CHECK (processor.loadUserPreset ("Sunday Broadcast"));
        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - -17.0f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "inTrim", 999.0f) - 3.5f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "speed", 999.0f) - 7.0f) < 0.001f);

        // Saving under the same name overwrites in place — still one entry.
        CHECK (setProcessorParameter (processor, "target", -12.0f));
        CHECK (processor.saveUserPreset ("Sunday Broadcast"));
        CHECK (processor.getUserPresetNames().size() == 1);
        CHECK (setProcessorParameter (processor, "target", -8.0f));
        CHECK (processor.loadUserPreset ("Sunday Broadcast"));
        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - -12.0f) < 0.001f);

        // Unknown names don't load and don't delete.
        CHECK (! processor.loadUserPreset ("Nope"));
        CHECK (! processor.deleteUserPreset ("Nope"));

        CHECK (processor.deleteUserPreset ("Sunday Broadcast"));
        CHECK (processor.getUserPresetNames().isEmpty());
        CHECK (! processor.deleteUserPreset ("Sunday Broadcast"));
    }

    void testUserPresetRejectsCorruptFiles()
    {
        PresetDirGuard presets;
        LivestreamLevelerProcessor processor;

        CHECK (setProcessorParameter (processor, "target", -18.0f));
        const float targetBefore = readProcessorParameter (processor, "target", 999.0f);

        const auto dir = LivestreamLevelerProcessor::getUserPresetDirectory();
        CHECK (dir.createDirectory().wasOk());

        CHECK (dir.getChildFile ("junk.slvp").replaceWithText ("not a juce plugin state blob"));
        CHECK (! processor.loadUserPreset ("junk"));

        CHECK (dir.getChildFile ("empty.slvp").create());
        CHECK (! processor.loadUserPreset ("empty"));

        juce::MemoryBlock huge;
        huge.setSize (70 * 1024);   // past the 64 KB state guard
        dir.getChildFile ("huge.slvp").replaceWithData (huge.getData(), huge.getSize());
        CHECK (! processor.loadUserPreset ("huge"));

        // Files on disk are listed even when their contents won't load.
        CHECK (processor.getUserPresetNames().size() == 3);
        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - targetBefore) < 0.001f);

        // Deeply nested XML, well under the size cap, must be rejected by
        // the nesting pre-scan before JUCE's recursive parser sees it.
        juce::XmlElement deep ("PARAM");
        auto* node = &deep;
        for (int i = 0; i < 600; ++i)
            node = node->createNewChildElement ("PARAM");
        juce::MemoryBlock deepBlock;
        LivestreamLevelerProcessor::copyXmlToBinary (deep, deepBlock);
        CHECK (deepBlock.getSize() < 64 * 1024);
        dir.getChildFile ("deep.slvp").replaceWithData (deepBlock.getData(), deepBlock.getSize());
        CHECK (! processor.loadUserPreset ("deep"));
        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - targetBefore) < 0.001f);
    }

    void testStateNestingScanSkipsQuotedTagEnds()
    {
        // Raw text, not XmlElement: JUCE's writer escapes '>' in attributes,
        // so a hostile blob has to be built by hand.
        const auto scan = [] (const juce::String& text)
        {
            const auto utf8 = text.toRawUTF8();
            return LivestreamLevelerProcessor::stateNestingTooDeep (utf8, (int) std::strlen (utf8));
        };

        const auto nest = [] (const juce::String& open, int levels)
        {
            juce::String s;
            for (int i = 0; i < levels; ++i)
                s << open;
            return s;
        };

        CHECK (! scan (nest ("<a>", 500)));
        CHECK (scan (nest ("<a>", 600)));
        // A quoted "/>" or ">" is not the tag end; each of these still nests.
        CHECK (scan (nest ("<a x=\"/>\">", 600)));
        CHECK (scan (nest ("<a x='/>'>", 600)));
        CHECK (scan (nest ("<a x=\">\" y=\"/\">", 600)));
        // Genuinely self-closing tags never nest, quoted '>' or not.
        CHECK (! scan (nest ("<a x=\">\"/>", 2000)));

        // A real saved state is nowhere near the limit.
        LivestreamLevelerProcessor processor;
        juce::MemoryBlock state;
        processor.getStateInformation (state);
        CHECK (! LivestreamLevelerProcessor::stateNestingTooDeep (state.getData(), (int) state.getSize()));

        // Comments, CDATA, DOCTYPE, processing instructions, whitespace after '<',
        // and unclosed quotes cannot spoof closing tags or swallow opening tags.
        CHECK (scan (nest ("<a><!--</-->", 5000)));
        CHECK (scan (nest ("<a><?p </?>", 5000)));
        CHECK (scan ("<a><![CDATA[</]]></a>"));
        CHECK (scan ("<!DOCTYPE x><a/>"));
        CHECK (scan (nest ("< <!-- > </-->a>", 600)));
        CHECK (scan ("<r><a '>" + nest ("<a>", 600)));

        // End-to-end control: a valid shallow state updates `target`, whereas
        // the exact same shallow state with a comment inserted is rejected by
        // stateNestingTooDeep() before JUCE's parser ever runs.
        const auto wrapBinaryXml = [] (const juce::String& payload)
        {
            juce::MemoryBlock block;
            const auto* utf8 = payload.toRawUTF8();
            const auto len = (juce::uint32) std::strlen (utf8);
            const unsigned char header[8] = {
                0x56, 0x43, 0x32, 0x21,
                (unsigned char) (len & 0xffu),
                (unsigned char) ((len >> 8) & 0xffu),
                (unsigned char) ((len >> 16) & 0xffu),
                (unsigned char) ((len >> 24) & 0xffu)
            };
            block.append (header, 8);
            block.append (utf8, len);
            return block;
        };

        setProcessorParameter (processor, "target", -20.0f);
        juce::MemoryBlock validState;
        processor.getStateInformation (validState);
        juce::String validXmlStr;
        if (auto parsed = LivestreamLevelerProcessor::getXmlFromBinary (validState.getData(), (int) validState.getSize()))
            validXmlStr = parsed->toString();
        CHECK (validXmlStr.isNotEmpty());

        // Control: unmodified shallow state DOES change target from -18 -> -20.
        setProcessorParameter (processor, "target", -18.0f);
        const auto plainShallow = wrapBinaryXml (validXmlStr);
        processor.setStateInformation (plainShallow.getData(), (int) plainShallow.getSize());
        CHECK (std::abs (readProcessorParameter (processor, "target", 0.0f) - (-20.0f)) < 0.01f);

        // Guarded: same shallow state with a comment inserted is rejected (-18 stays -18).
        setProcessorParameter (processor, "target", -18.0f);
        const auto commentedShallow = wrapBinaryXml (validXmlStr + "<!--comment-->");
        processor.setStateInformation (commentedShallow.getData(), (int) commentedShallow.getSize());
        CHECK (std::abs (readProcessorParameter (processor, "target", 0.0f) - (-18.0f)) < 0.01f);

        // Deep comment & PI payloads also rejected without stack overflow.
        const auto commentPayload = wrapBinaryXml (nest ("<a><!--</-->", 5000));
        CHECK (commentPayload.getSize() < 64 * 1024);
        processor.setStateInformation (commentPayload.getData(), (int) commentPayload.getSize());
        CHECK (std::abs (readProcessorParameter (processor, "target", 0.0f) - (-18.0f)) < 0.01f);

        const auto piPayload = wrapBinaryXml (nest ("<a><?p </?>", 5000));
        CHECK (piPayload.getSize() < 64 * 1024);
        processor.setStateInformation (piPayload.getData(), (int) piPayload.getSize());
        CHECK (std::abs (readProcessorParameter (processor, "target", 0.0f) - (-18.0f)) < 0.01f);

        // Regression guard: a binary XML payload whose 4-byte LE length is
        // 0x0000213c (8508 bytes -> bytes '<', '!', 0, 0) must NOT trip the
        // '<!' rejection because the 8-byte binary header is skipped.
        juce::String paddedXml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><STATE>";
        while ((int) std::strlen (paddedXml.toRawUTF8()) < 8508 - 8)
            paddedXml << ' ';
        paddedXml << "</STATE>";
        const auto len8508 = wrapBinaryXml (paddedXml);
        CHECK (len8508.getSize() == 8 + 8508);
        CHECK (! LivestreamLevelerProcessor::stateNestingTooDeep (len8508.getData(), (int) len8508.getSize()));
    }

    void testLoudnessMeterWrapIsO1AndDriftFree()
    {
        // (1) Accuracy across multiple ring wraps: steady tone -> silence -> tone.
        {
            constexpr double sr = 48000.0;
            constexpr int blockSize = 256;
            mkc::dsp::LoudnessMeter st;
            mkc::dsp::IntegratedLoudnessMeter integ;
            st.prepare (sr, 2, 3.0);
            integ.prepare (sr, 2);

            juce::AudioBuffer<float> buf (2, blockSize);
            double phase = 0.0;
            const double inc = 2.0 * kPi * 1000.0 / sr;
            const float amp = dbToGain (-14.0f);

            const auto runToneSeconds = [&] (double seconds)
            {
                const int blocks = (int) std::round (seconds * sr / blockSize);
                for (int b = 0; b < blocks; ++b)
                {
                    for (int n = 0; n < blockSize; ++n)
                    {
                        const float s = amp * (float) std::sin (phase);
                        buf.setSample (0, n, s);
                        buf.setSample (1, n, s);
                        phase += inc;
                    }
                    const float* ptrs[2] = { buf.getReadPointer (0), buf.getReadPointer (1) };
                    st.process (ptrs, blockSize);
                    integ.process (ptrs, blockSize);
                }
            };

            runToneSeconds (7.0);   // > 2 full 3-second wraps
            const float lufsAfterWraps = st.getMomentaryLufs();
            CHECK (std::isfinite (lufsAfterWraps));
            CHECK (lufsAfterWraps > -16.0f && lufsAfterWraps < -12.0f);
            CHECK (integ.getIntegratedLufs() > -16.0f && integ.getIntegratedLufs() < -12.0f);

            // Feed > 3 s of silence: after a wrap, passSum must clear any residual
            // subtraction drift so the meter returns cleanly to the noise floor.
            buf.clear();
            const float* zeroPtrs[2] = { buf.getReadPointer (0), buf.getReadPointer (1) };
            const int silenceBlocks = (int) std::round (3.5 * sr / blockSize);
            for (int b = 0; b < silenceBlocks; ++b)
                st.process (zeroPtrs, blockSize);
            CHECK_LT (st.getMomentaryLufs(), -90.0f);
        }

        // (2) Worst-case wrap timing at 192 kHz / 32-sample blocks across 3 wraps.
        // The old O(windowSamples) re-sum did 576k dependent double adds per meter
        // on each wrap; the O(1) passSum replacement has no wrap spike.
        {
            constexpr double sr = 192000.0;
            constexpr int blockSize = 32;
            constexpr int wrapBlock = (int) (sr * 3.0) / blockSize;   // 18000
            mkc::dsp::LoudnessMeter stOut;
            mkc::dsp::LoudnessMeter stIn;
            stOut.prepare (sr, 2, 3.0);
            stIn.prepare (sr, 2, 3.0);

            std::vector<float> ms ((size_t) blockSize, 0.05f);
            double minWrapUs = 1.0e9;

            for (int wrap = 0; wrap < 3; ++wrap)
            {
                for (int b = 0; b < wrapBlock; ++b)
                {
                    if (b == wrapBlock - 1)
                    {
                        const auto t0 = std::chrono::steady_clock::now();
                        stOut.processPreWeighted (ms.data(), blockSize);
                        stIn.processPreWeighted (ms.data(), blockSize);
                        const auto t1 = std::chrono::steady_clock::now();
                        const double us = std::chrono::duration<double, std::micro> (t1 - t0).count();
                        minWrapUs = std::min (minWrapUs, us);
                    }
                    else
                    {
                        stOut.processPreWeighted (ms.data(), blockSize);
                        stIn.processPreWeighted (ms.data(), blockSize);
                    }
                }
            }

            // Budget at 192 kHz / 32 samples is 166.7 us; O(1) wrap takes < 5 us.
            CHECK (std::isfinite (stOut.getMomentaryLufs()));
            CHECK (std::isfinite (stIn.getMomentaryLufs()));
            CHECK_LT (minWrapUs, 150.0);
        }
    }

    void testProcessorLimitsWhenHostSendsFewerChannelsThanPrepared()
    {
        LivestreamLevelerProcessor processor;
        processor.setPlayConfigDetails (2, 2, 48000.0, 256);
        processor.prepareToPlay (48000.0, 256);

        setProcessorParameter (processor, "inTrim", 12.0f);
        setTruePeakDb (processor, -1.0f);

        const float ceilingLin = dbToGain (-1.0f);
        juce::MidiBuffer midi;
        float maxPeak = 0.0f;
        double phase = 0.0;
        const double inc = 2.0 * kPi * 1000.0 / 48000.0;

        // Exercise both normal (256) and oversized (640) 1-channel buffers on a
        // stereo-prepared processor.
        const int blockSizes[] = { 256, 256, 256, 640, 256, 256 };
        for (int bs : blockSizes)
        {
            juce::AudioBuffer<float> mono (1, bs);
            for (int n = 0; n < bs; ++n)
            {
                mono.setSample (0, n, 0.9f * (float) std::sin (phase));
                phase += inc;
            }
            processor.processBlock (mono, midi);
            for (int n = 0; n < bs; ++n)
            {
                const float s = mono.getSample (0, n);
                CHECK (std::isfinite (s));
                maxPeak = std::max (maxPeak, std::abs (s));
            }
        }

        // Without dual-mono expansion, +12 dB trim on a 0.9 sine would hit ~3.58.
        CHECK_LE (maxPeak, ceilingLin * 1.05f);
        CHECK_GT (processor.getLimiterGrDb(), 1.0f);
    }

    void testProcessorImpulseLandsAtReportedLatency()
    {
        for (const double sr : { 48000.0, 96000.0 })
        {
            for (const int mode : { 0, 1 })
            {
                for (const bool bypassed : { true, false })
                {
                    LivestreamLevelerProcessor processor;
                    processor.setPlayConfigDetails (2, 2, sr, 256);
                    CHECK (setProcessorParameter (processor, "limiterMode", (float) mode));
                    processor.prepareToPlay (sr, 256);
                    setProcessorParameter (processor, "bypass", bypassed ? 1.0f : 0.0f);
                    setProcessorParameter (processor, "inTrim", 0.0f);
                    setProcessorParameter (processor, "variComp", 0.0f);
                    setProcessorParameter (processor, "variSat", 0.0f);
                    setProcessorParameter (processor, "agcRange", 0.0f);
                    setProcessorParameter (processor, "pull", 0.0f);

                    const int reported = processor.getLatencySamples();
                    if (mode == 0) CHECK (reported == 0);
                    else           CHECK_GT (reported, 0);

                    const int totalSamples = reported + 512;
                    juce::AudioBuffer<float> buf (2, 256);
                    juce::MidiBuffer midi;
                    int peakIdx = -1;
                    float peakVal = 0.0f;

                    for (int offset = 0; offset < totalSamples; offset += 256)
                    {
                        buf.clear();
                        if (offset == 0)
                        {
                            buf.setSample (0, 0, 0.25f);
                            buf.setSample (1, 0, 0.25f);
                        }
                        processor.processBlock (buf, midi);
                        for (int n = 0; n < 256; ++n)
                        {
                            const float v = std::abs (buf.getSample (0, n));
                            if (v > peakVal)
                            {
                                peakVal = v;
                                peakIdx = offset + n;
                            }
                        }
                    }

                    CHECK_GT (peakVal, 0.05f);
                    CHECK (peakIdx == reported);
                }
            }
        }
    }

    void testProcessorBypassedOutputIsInputAtZeroLatency()
    {
        for (const double sr : { 44100.0, 48000.0, 96000.0 })
        {
            LivestreamLevelerProcessor processor;
            processor.setRateAndBufferSizeDetails (sr, 256);
            CHECK (setProcessorParameter (processor, "limiterMode", 0.0f));
            processor.prepareToPlay (sr, 256);
            CHECK (setProcessorParameter (processor, "bypass", 1.0f));

            juce::MidiBuffer midi;
            std::uint32_t noise = 0x1234567u;
            juce::AudioBuffer<float> buffer (2, 256), reference (2, 256);

            for (int b = 0; b < 3; ++b)
            {
                for (int n = 0; n < 256; ++n)
                {
                    const float v = 0.5f * nextNoiseSample (noise);
                    buffer.setSample (0, n, v);
                    buffer.setSample (1, n, -v);
                }
                reference.makeCopyOf (buffer);
                processor.processBlock (buffer, midi);
                CHECK (buffersMatch (buffer, reference, 0.0f));
            }
        }
    }

    void testProcessorLimiterModeStateMigration()
    {
        // New instances default to True Peak and save stateVersion 3 with limiterMode.
        LivestreamLevelerProcessor fresh;
        CHECK (readProcessorParameter (fresh, "limiterMode", 999.0f) == 1.0f);

        juce::MemoryBlock v3Block;
        fresh.getStateInformation (v3Block);
        std::unique_ptr<juce::XmlElement> v3Xml (
            LivestreamLevelerProcessor::getXmlFromBinary (v3Block.getData(), (int) v3Block.getSize()));
        CHECK (v3Xml != nullptr);
        if (v3Xml == nullptr) return;
        CHECK ((int) v3Xml->getIntAttribute ("stateVersion") == 3);
        CHECK (findParameterXml (*v3Xml, "limiterMode") != nullptr);

        // A version-2 state without a limiterMode PARAM restores as True Peak,
        // even onto an instance that was switched to Zero Latency beforehand.
        juce::MemoryBlock legacyBlock;
        fresh.getStateInformation (legacyBlock);
        auto legacyXml = std::unique_ptr<juce::XmlElement> (
            LivestreamLevelerProcessor::getXmlFromBinary (legacyBlock.getData(), (int) legacyBlock.getSize()));
        CHECK (legacyXml != nullptr);
        if (legacyXml == nullptr) return;
        legacyXml->setAttribute ("stateVersion", 2);
        if (auto* modeXml = findParameterXml (*legacyXml, "limiterMode"))
            legacyXml->removeChildElement (modeXml, true);

        juce::MemoryBlock migrated;
        LivestreamLevelerProcessor::copyXmlToBinary (*legacyXml, migrated);
        LivestreamLevelerProcessor restored;
        CHECK (setProcessorParameter (restored, "limiterMode", 0.0f));
        restored.setStateInformation (migrated.getData(), (int) migrated.getSize());
        CHECK (readProcessorParameter (restored, "limiterMode", 999.0f) == 1.0f);
        restored.prepareToPlay (48000.0, 512);
        CHECK (restored.getActiveLimiterMode() == 1);
        CHECK_GT (restored.getLatencySamples(), 0);

        // Explicit Zero Latency round-trips through state.
        LivestreamLevelerProcessor saved;
        setProcessorParameter (saved, "limiterMode", 0.0f);
        juce::MemoryBlock zlBlock;
        saved.getStateInformation (zlBlock);
        LivestreamLevelerProcessor loaded;
        loaded.setStateInformation (zlBlock.getData(), (int) zlBlock.getSize());
        CHECK (readProcessorParameter (loaded, "limiterMode", 999.0f) == 0.0f);
        loaded.prepareToPlay (48000.0, 512);
        CHECK (loaded.getActiveLimiterMode() == 0);
        CHECK (loaded.getLatencySamples() == 0);

        // Fresh instances still default to True Peak after Zero Latency restore elsewhere.
        LivestreamLevelerProcessor another;
        CHECK (readProcessorParameter (another, "limiterMode", 999.0f) == 1.0f);

        // User presets preserve the session's active limiter mode (both v3
        // presets saved in the opposite mode and legacy pre-v3 presets).
        {
            PresetDirGuard presets;
            LivestreamLevelerProcessor proc;
            proc.setLicensedForTest (true);
            proc.setRateAndBufferSizeDetails (48000.0, 256);
            proc.prepareToPlay (48000.0, 256);
            CHECK (proc.getActiveLimiterMode() == 1);
            CHECK (setProcessorParameter (proc, "target", -18.0f));
            CHECK (proc.saveUserPreset ("TruePeakPreset"));

            // Also drop a pre-v3 user preset without limiterMode into the folder.
            const auto legacyPresetFile =
                LivestreamLevelerProcessor::getUserPresetDirectory().getChildFile ("LegacyPreset.slvp");
            CHECK (legacyPresetFile.replaceWithData (migrated.getData(), migrated.getSize()));

            proc.setLimiterMode (0, false);
            CHECK (proc.getActiveLimiterMode() == 0);
            CHECK (proc.getLatencySamples() == 0);
            CHECK (setProcessorParameter (proc, "target", -12.0f));

            CHECK (proc.loadUserPreset ("TruePeakPreset"));
            CHECK (std::abs (readProcessorParameter (proc, "target", 0.0f) - -18.0f) < 0.01f);
            CHECK (proc.getActiveLimiterMode() == 0);
            CHECK (proc.getLatencySamples() == 0);

            CHECK (proc.loadUserPreset ("LegacyPreset"));
            CHECK (proc.getActiveLimiterMode() == 0);
            CHECK (proc.getLatencySamples() == 0);
        }
    }

    void testUserPresetNamesAreSanitizedToThePresetFolder()
    {
        PresetDirGuard presets;
        LivestreamLevelerProcessor processor;

        CHECK (LivestreamLevelerProcessor::sanitizeUserPresetName ("   ").isEmpty());
        CHECK (LivestreamLevelerProcessor::sanitizeUserPresetName ("a/b\\c:d*e?f").containsChar ('/') == false);
        CHECK (LivestreamLevelerProcessor::sanitizeUserPresetName ("a/b\\c:d*e?f").containsChar (':') == false);

        CHECK (! processor.saveUserPreset (""));
        CHECK (! processor.saveUserPreset ("   "));
        CHECK (! processor.saveUserPreset ("///"));

        // Traversal characters flatten to underscores and the edge dots go
        // away: the file lands inside the preset folder as "evil.slvp" and
        // loads through the same sanitized name.
        CHECK (processor.saveUserPreset ("../evil"));
        CHECK (processor.getUserPresetNames().size() == 1);
        CHECK (presets.dir.getNumberOfChildFiles (juce::File::findFiles, "*") == 1);
        CHECK (presets.dir.getChildFile ("evil.slvp").existsAsFile());

        CHECK (setProcessorParameter (processor, "target", -10.0f));
        CHECK (processor.saveUserPreset ("../evil"));
        CHECK (setProcessorParameter (processor, "target", -20.0f));
        CHECK (processor.loadUserPreset ("../evil"));
        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - -10.0f) < 0.001f);
    }

    void testUserPresetUniqueDefaultName()
    {
        PresetDirGuard presets;
        LivestreamLevelerProcessor processor;

        CHECK (LivestreamLevelerProcessor::makeUniqueUserPresetName() == "New Preset");
        CHECK (processor.saveUserPreset ("New Preset"));
        CHECK (LivestreamLevelerProcessor::makeUniqueUserPresetName() == "New Preset 2");
        CHECK (processor.saveUserPreset ("New Preset 2"));
        CHECK (LivestreamLevelerProcessor::makeUniqueUserPresetName() == "New Preset 3");
    }

    void testProcessorParameterIdsAreCurrent()
    {
        LivestreamLevelerProcessor processor;

        const char* currentIds[] {
            "inTrim", "target", "speed", "floor", "agcRange",
            "pull", "voiceBias", "truePeak", "outTrim", "variComp",
            "variSat", "bypass", "variMode", "contentMode", "limiterMode"
        };

        for (const auto* id : currentIds)
            CHECK (processor.findParameter (id) != nullptr);

        const char* hostIds[] {
            "inTrim", "target", "floor", "voiceBias", "truePeak"
        };
        for (const auto* id : hostIds)
            CHECK (processor.apvts.getParameter (id) != nullptr);

        const char* internalIds[] {
            "speed", "agcRange", "pull", "outTrim", "variComp",
            "variSat", "bypass", "variMode", "contentMode", "limiterMode"
        };
        for (const auto* id : internalIds)
        {
            CHECK (processor.findParameter (id) != nullptr);
            CHECK (processor.apvts.getParameter (id) == nullptr);
        }

        const char* staleIds[] {
            "gate", "depth", "dialogBias", "ceiling", "glue",
            "pop", "tandemMode", "maxGain", "maxCut"
        };

        for (const auto* id : staleIds)
            CHECK (processor.findParameter (id) == nullptr);

        CHECK (std::abs (readProcessorParameter (processor, "inTrim", 999.0f) - 0.0f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "target", 999.0f) - -14.0f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "floor", 999.0f) - -40.0f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "voiceBias", 999.0f) - 7.0f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "truePeak", 999.0f) - 0.0f) < 0.001f);
        CHECK (std::abs (readProcessorParameter (processor, "limiterMode", 999.0f) - 1.0f) < 0.001f);
        CHECK (std::abs (mkc::TruePeakCeilings::dbFromIndex (0) - -1.0f) < 1.0e-6f);
    }

    void testTruePeakCeilingsAreHalfDbSteps()
    {
        CHECK (mkc::TruePeakCeilings::count == 11);
        CHECK (mkc::TruePeakCeilings::defaultIndex == 0);
        CHECK (std::abs (mkc::TruePeakCeilings::dbFromIndex (0) - -1.0f) < 1.0e-6f);
        CHECK (std::abs (mkc::TruePeakCeilings::dbFromIndex (10) - -6.0f) < 1.0e-6f);
        CHECK (mkc::TruePeakCeilings::indexFromDb (-1.0f) == 0);
        CHECK (mkc::TruePeakCeilings::indexFromDb (-3.5f) == 5);
        CHECK (mkc::TruePeakCeilings::indexFromDb (-6.0f) == 10);
        CHECK (mkc::TruePeakCeilings::indexFromDb (-0.5f) == 0);

        const auto names = mkc::TruePeakCeilings::labels();
        CHECK (names.size() == mkc::TruePeakCeilings::count);
        CHECK (names[0] == "-1.0 dB");
        CHECK (names[10] == "-6.0 dB");
        CHECK (mkc::TruePeakCeilings::formattedDb (-1.0f, false) == "-1.0 dBFS");
        CHECK (mkc::TruePeakCeilings::formattedDb (-1.0f, true)  == "-1.0 dBTP");

        // Text parser accepts legacy dBTP, current dB, Zero Latency dBFS,
        // unicode minus, and bare numeric strings without falling back to -1 dB.
        CHECK (mkc::TruePeakCeilings::indexFromText ("-6.0 dBTP") == 10);
        CHECK (mkc::TruePeakCeilings::indexFromText ("-6.0 dBFS") == 10);
        CHECK (mkc::TruePeakCeilings::indexFromText ("-6.0 dB")   == 10);
        CHECK (mkc::TruePeakCeilings::indexFromText (juce::String::fromUTF8 ("\xe2\x88\x92" "3.5 dBTP")) == 5);
        CHECK (mkc::TruePeakCeilings::indexFromText ("-2.5")      == 3);
        CHECK (mkc::TruePeakCeilings::indexFromText ("not a dB")  == 0);

        LivestreamLevelerProcessor processor;
        juce::AudioProcessorParameter* tpParam = processor.apvts.getParameter ("truePeak");
        CHECK (tpParam != nullptr);
        if (tpParam != nullptr)
        {
            CHECK (std::abs (tpParam->getValueForText ("-6.0 dBTP") - 1.0f) < 1.0e-5f);
            CHECK (std::abs (tpParam->getValueForText ("-6.0 dBFS") - 1.0f) < 1.0e-5f);
            CHECK (std::abs (tpParam->getValueForText ("-6.0 dB")   - 1.0f) < 1.0e-5f);
            CHECK (std::abs (tpParam->getValueForText ("-3.5 dBTP") - 0.5f) < 1.0e-5f);
        }
    }

    void testFloorParameterUsesOneDbIncrements()
    {
        LivestreamLevelerProcessor processor;
        auto* param = processor.findParameter ("floor");
        CHECK (param != nullptr);
        if (param == nullptr)
            return;

        const auto range = param->getNormalisableRange();
        CHECK (std::abs (range.interval - 1.0f) < 1.0e-6f);
        CHECK (std::abs (range.start + 60.0f) < 1.0e-6f);
        CHECK (std::abs (range.end + 20.0f) < 1.0e-6f);
        CHECK (std::abs (range.snapToLegalValue (-50.4f) + 50.0f) < 1.0e-6f);
        CHECK (std::abs (range.snapToLegalValue (-50.6f) + 51.0f) < 1.0e-6f);
        CHECK (std::abs (readProcessorParameter (processor, "floor", 999.0f) + 40.0f) < 0.001f);
    }

    void testHostExposesOnlyOperatorParameters()
    {
        LivestreamLevelerProcessor processor;

        const char* exposed[] {
            "inTrim", "target", "floor", "voiceBias", "truePeak"
        };

        CHECK (processor.getParameters().size() == 5);

        for (auto* param : processor.getParameters())
        {
            auto* ranged = dynamic_cast<juce::AudioProcessorParameterWithID*> (param);
            CHECK (ranged != nullptr);
            if (ranged == nullptr)
                continue;

            const auto id = ranged->getParameterID();
            bool shouldExpose = false;
            for (const auto* exposedId : exposed)
                if (id == exposedId)
                    shouldExpose = true;

            CHECK (shouldExpose);
            CHECK (param->isAutomatable());
        }

        const char* hidden[] {
            "speed", "agcRange", "pull", "outTrim", "variComp",
            "variSat", "bypass", "variMode", "contentMode", "limiterMode"
        };
        for (const auto* id : hidden)
        {
            CHECK (processor.findParameter (id) != nullptr);
            for (auto* param : processor.getParameters())
            {
                auto* ranged = dynamic_cast<juce::AudioProcessorParameterWithID*> (param);
                if (ranged != nullptr)
                    CHECK (ranged->getParameterID() != id);
            }
        }
    }

    struct AudioWindowMetrics
    {
        double avgBiasDb = 0.0;
        double maxBiasDb = 0.0;
        double avgGrDb = 0.0;
        double minGrDb = std::numeric_limits<double>::infinity();
        double avgModulationIndex = 0.0;
        double avgSpeechFrac = 0.0;
        double avgCenterDominance = 0.0;
        double avgVoiceScore = 0.0;
        double avgPresence = 0.0;
        double avgApplauseEvidence = 0.0;
        double avgSparseness = 0.0;
        double avgGapDepth = 0.0;
        double dialogSectionFraction = 0.0;
        double applauseHoldFraction = 0.0;
        double gateFraction = 0.0;
        double spectralCollapseFraction = 0.0;
        double maxApplauseHoldSec = 0.0;
        double maxDialogSectionSec = 0.0;
        int measuredBlocks = 0;
    };

    // Match processInternalChunk: a prediction only affects samples after its hop.
    float processReferenceBlock (mkc::dsp::SpectralFlatness& flatness, mkc::dsp::AgcLoop& agc,
                                 juce::AudioBuffer<float>& buffer, int count)
    {
        float gr = 0.0f;
        for (int offset = 0; offset < count;)
        {
            const int span = std::min (count - offset, flatness.samplesUntilNextHop());
            float* io[2] { buffer.getWritePointer (0, offset), buffer.getWritePointer (1, offset) };
            agc.setSpectralFlatness (flatness.getFlatness(), flatness.getContrast());
            agc.setNeuralVoiceProbs (flatness.getNeuralProbs());
            flatness.process (io, span, 2);
            gr = agc.process (io, span);
            offset += span;
        }
        return gr;
    }

    AudioWindowMetrics processAudioWindow (juce::AudioFormatReader& reader,
                                       double processStartSec,
                                       double measureStartSec,
                                       double measureEndSec,
                                       float inputTrimDb,
                                       mkc::dsp::AgcLoop::Params params)
    {
        mkc::dsp::AgcLoop agc;
        mkc::dsp::SpectralFlatness flatness;
        agc.prepare (reader.sampleRate, 2);
        agc.setParams (params);
        flatness.prepare (reader.sampleRate);

        const auto startSample = (juce::int64) std::llround (processStartSec * reader.sampleRate);
        const auto measureStartSample = (juce::int64) std::llround (measureStartSec * reader.sampleRate);
        const auto endSample = std::min ((juce::int64) reader.lengthInSamples,
                                         (juce::int64) std::llround (measureEndSec * reader.sampleRate));

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        AudioWindowMetrics metrics;
        double applauseHoldRunSec = 0.0;
        double dialogSectionRunSec = 0.0;

        for (juce::int64 pos = startSample; pos < endSample; pos += kBlockSize)
        {
            const int todo = (int) std::min<juce::int64> (kBlockSize, endSample - pos);
            buffer.clear();
            if (! reader.read (&buffer, 0, todo, pos, true, true))
            {
                CHECK (false && "Audio reference read failed");
                return {};
            }
            if (reader.numChannels == 1)
                buffer.copyFrom (1, 0, buffer, 0, 0, todo);
            if (inputTrimDb != 0.0f)
                buffer.applyGain (0, todo, dbToGain (inputTrimDb));

            const float gr = processReferenceBlock (flatness, agc, buffer, todo);

            if (pos + todo > measureStartSample)
            {
                const float bias = agc.getLastBiasDb();
                const auto diagnostics = agc.getDiagnostics();
                metrics.avgBiasDb += bias;
                metrics.maxBiasDb = std::max (metrics.maxBiasDb, (double) bias);
                metrics.avgGrDb += gr;
                metrics.minGrDb = std::min (metrics.minGrDb, (double) gr);
                metrics.avgModulationIndex += diagnostics.modulationIndex;
                metrics.avgSpeechFrac += diagnostics.speechFrac;
                metrics.avgCenterDominance += diagnostics.centerDominance;
                metrics.avgVoiceScore += diagnostics.voiceScore;
                metrics.avgPresence += diagnostics.presence;
                metrics.avgApplauseEvidence += diagnostics.applauseEvidence;
                metrics.avgSparseness += diagnostics.sparseness;
                metrics.avgGapDepth += diagnostics.gapDepth;
                metrics.dialogSectionFraction += diagnostics.dialogSectionActive ? 1.0 : 0.0;
                metrics.applauseHoldFraction += diagnostics.applauseHoldActive ? 1.0 : 0.0;
                metrics.gateFraction += diagnostics.gateActive ? 1.0 : 0.0;
                metrics.spectralCollapseFraction += diagnostics.spectrallyCollapsed ? 1.0 : 0.0;
                const double blockSec = (double) todo / reader.sampleRate;
                applauseHoldRunSec = diagnostics.applauseHoldActive ? applauseHoldRunSec + blockSec : 0.0;
                dialogSectionRunSec = diagnostics.dialogSectionActive ? dialogSectionRunSec + blockSec : 0.0;
                metrics.maxApplauseHoldSec = std::max (metrics.maxApplauseHoldSec, applauseHoldRunSec);
                metrics.maxDialogSectionSec = std::max (metrics.maxDialogSectionSec, dialogSectionRunSec);
                ++metrics.measuredBlocks;
            }
        }

        if (metrics.measuredBlocks > 0)
        {
            metrics.avgBiasDb /= metrics.measuredBlocks;
            metrics.avgGrDb /= metrics.measuredBlocks;
            metrics.avgModulationIndex /= metrics.measuredBlocks;
            metrics.avgSpeechFrac /= metrics.measuredBlocks;
            metrics.avgCenterDominance /= metrics.measuredBlocks;
            metrics.avgVoiceScore /= metrics.measuredBlocks;
            metrics.avgPresence /= metrics.measuredBlocks;
            metrics.avgApplauseEvidence /= metrics.measuredBlocks;
            metrics.avgSparseness /= metrics.measuredBlocks;
            metrics.avgGapDepth /= metrics.measuredBlocks;
            metrics.dialogSectionFraction /= metrics.measuredBlocks;
            metrics.applauseHoldFraction /= metrics.measuredBlocks;
            metrics.gateFraction /= metrics.measuredBlocks;
            metrics.spectralCollapseFraction /= metrics.measuredBlocks;
        }

        return metrics;
    }

    AudioWindowMetrics processAudioWindow (juce::AudioFormatReader& reader,
                                       double processStartSec,
                                       double measureStartSec,
                                       double measureEndSec,
                                       float inputTrimDb = 0.0f)
    {
        return processAudioWindow (reader, processStartSec, measureStartSec,
                                   measureEndSec, inputTrimDb, defaultAgcParams());
    }

    void addAudioWindowMetrics (AudioWindowMetrics& total, const AudioWindowMetrics& part)
    {
        if (part.measuredBlocks <= 0)
            return;

        const int oldBlocks = total.measuredBlocks;
        const int newBlocks = oldBlocks + part.measuredBlocks;
        const auto mergeAverage = [oldBlocks, newBlocks, partBlocks = part.measuredBlocks] (double a, double b)
        {
            return ((a * (double) oldBlocks) + (b * (double) partBlocks)) / (double) newBlocks;
        };

        total.avgBiasDb = mergeAverage (total.avgBiasDb, part.avgBiasDb);
        total.avgGrDb = mergeAverage (total.avgGrDb, part.avgGrDb);
        total.minGrDb = std::min (total.minGrDb, part.minGrDb);
        total.avgModulationIndex = mergeAverage (total.avgModulationIndex, part.avgModulationIndex);
        total.avgSpeechFrac = mergeAverage (total.avgSpeechFrac, part.avgSpeechFrac);
        total.avgCenterDominance = mergeAverage (total.avgCenterDominance, part.avgCenterDominance);
        total.avgVoiceScore = mergeAverage (total.avgVoiceScore, part.avgVoiceScore);
        total.avgPresence = mergeAverage (total.avgPresence, part.avgPresence);
        total.avgApplauseEvidence = mergeAverage (total.avgApplauseEvidence, part.avgApplauseEvidence);
        total.avgSparseness = mergeAverage (total.avgSparseness, part.avgSparseness);
        total.avgGapDepth = mergeAverage (total.avgGapDepth, part.avgGapDepth);
        total.dialogSectionFraction = mergeAverage (total.dialogSectionFraction, part.dialogSectionFraction);
        total.applauseHoldFraction = mergeAverage (total.applauseHoldFraction, part.applauseHoldFraction);
        total.gateFraction = mergeAverage (total.gateFraction, part.gateFraction);
        total.spectralCollapseFraction = mergeAverage (total.spectralCollapseFraction, part.spectralCollapseFraction);
        total.maxBiasDb = std::max (total.maxBiasDb, part.maxBiasDb);
        total.maxApplauseHoldSec = std::max (total.maxApplauseHoldSec, part.maxApplauseHoldSec);
        total.maxDialogSectionSec = std::max (total.maxDialogSectionSec, part.maxDialogSectionSec);
        total.measuredBlocks = newBlocks;
    }

    AudioWindowMetrics processAudioReferenceSweep (juce::AudioFormatReader& reader,
                                                   double windowSec,
                                                   int numWindows)
    {
        const double durationSec = (double) reader.lengthInSamples / reader.sampleRate;
        AudioWindowMetrics total;

        if (durationSec <= 0.0 || windowSec <= 0.0 || numWindows <= 0)
            return total;

        const double boundedWindowSec = std::min (windowSec, durationSec);
        const double latestStartSec = std::max (0.0, durationSec - boundedWindowSec);

        for (int i = 0; i < numWindows; ++i)
        {
            const double t = (numWindows == 1) ? 0.0 : (double) i / (double) (numWindows - 1);
            const double startSec = latestStartSec * t;
            const double endSec = std::min (durationSec, startSec + boundedWindowSec);
            const double measureStartSec = std::min (startSec + 15.0, endSec);
            addAudioWindowMetrics (total, processAudioWindow (reader, startSec, measureStartSec, endSec));
        }

        return total;
    }

    void printAudioWindowMetrics (const char* label, const AudioWindowMetrics& metrics)
    {
        if (std::getenv ("STREAM_LEVELER_PRINT_AUDIO_METRICS") == nullptr
            && std::getenv ("STREAM_LEVELER_PRINT_MOSAIC_METRICS") == nullptr)
            return;

        std::cout << label
                  << " blocks=" << metrics.measuredBlocks
                  << " biasAvg=" << metrics.avgBiasDb
                  << " biasMax=" << metrics.maxBiasDb
                  << " grAvg=" << metrics.avgGrDb
                  << " grMin=" << metrics.minGrDb
                  << " modAvg=" << metrics.avgModulationIndex
                  << " speechFracAvg=" << metrics.avgSpeechFrac
                  << " centerAvg=" << metrics.avgCenterDominance
                  << " voiceScoreAvg=" << metrics.avgVoiceScore
                  << " presenceAvg=" << metrics.avgPresence
                  << " applauseEvidenceAvg=" << metrics.avgApplauseEvidence
                  << " sparsenessAvg=" << metrics.avgSparseness
                  << " gapDepthAvg=" << metrics.avgGapDepth
                  << " dialogSectionFrac=" << metrics.dialogSectionFraction
                  << " applauseHoldFrac=" << metrics.applauseHoldFraction
                  << " gateFrac=" << metrics.gateFraction
                  << " collapseFrac=" << metrics.spectralCollapseFraction
                  << " maxApplauseHoldSec=" << metrics.maxApplauseHoldSec
                  << " maxDialogSectionSec=" << metrics.maxDialogSectionSec
                  << '\n';
    }

    void checkOptionalMosaicGoldenWindows (const char* envName, const char* labelPrefix)
    {
        const char* wavPath = std::getenv (envName);
        if (wavPath == nullptr || wavPath[0] == '\0')
        {
            std::cout << "SKIP optional audio fixture (" << envName << " unset)\n";
            return;
        }

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();

        std::unique_ptr<juce::AudioFormatReader> reader (
            formats.createReaderFor (juce::File (wavPath)));
        CHECK (reader != nullptr);
        if (reader == nullptr)
            return;

        CHECK (reader->numChannels >= 1);
        CHECK_GT (reader->sampleRate, 0.0);

        auto printMosaicMetric = [labelPrefix] (const char* name, const AudioWindowMetrics& metrics)
        {
            const std::string label = std::string (labelPrefix) + " " + name;
            printAudioWindowMetrics (label.c_str(), metrics);
        };

        const auto prayer = processAudioWindow (*reader, 4.0 * 60.0, 5.0 * 60.0 + 4.0, 7.0 * 60.0 + 15.0);
        printMosaicMetric ("prayer", prayer);
        CHECK (prayer.measuredBlocks > 0);
        CHECK_GT (prayer.avgBiasDb, 2.0);
        CHECK_LT (prayer.avgGrDb, -1.0);
        CHECK_GT (prayer.avgVoiceScore, 0.35);
        CHECK_GT (prayer.dialogSectionFraction, 0.75);
        CHECK_LT (prayer.gateFraction, 0.10);
        CHECK_LT (prayer.spectralCollapseFraction, 0.05);

        const auto verse = processAudioWindow (*reader, 8.0 * 60.0 + 45.0, 9.0 * 60.0 + 1.0, 9.0 * 60.0 + 34.0);
        printMosaicMetric ("verse", verse);
        CHECK (verse.measuredBlocks > 0);
        CHECK_LT (verse.avgVoiceScore, 0.35);
        CHECK_LT (verse.dialogSectionFraction, 0.25);
        CHECK_LT (verse.gateFraction, 0.05);
        CHECK_LT (verse.spectralCollapseFraction, 0.05);

        const auto chorus = processAudioWindow (*reader, 9.0 * 60.0 + 1.0, 9.0 * 60.0 + 34.0, 10.0 * 60.0 + 5.0);
        printMosaicMetric ("chorus 9:34", chorus);
        CHECK (chorus.measuredBlocks > 0);
        CHECK_LT (chorus.avgBiasDb, 2.0);
        CHECK_LT (chorus.avgVoiceScore, 0.35);
        CHECK_LT (chorus.dialogSectionFraction, 0.25);
        CHECK_LT (chorus.gateFraction, 0.05);
        CHECK_LT (chorus.spectralCollapseFraction, 0.05);

        const auto loweredVerse = processAudioWindow (*reader, 8.0 * 60.0 + 45.0,
                                                      9.0 * 60.0 + 1.0,
                                                      9.0 * 60.0 + 34.0,
                                                      -6.0f);
        printMosaicMetric ("verse -6 dB trim", loweredVerse);
        CHECK (loweredVerse.measuredBlocks > 0);
        CHECK_LT (loweredVerse.avgVoiceScore, 0.35);
        CHECK_LT (loweredVerse.dialogSectionFraction, 0.25);
        CHECK_LT (loweredVerse.gateFraction, 0.05);
        CHECK_LT (loweredVerse.spectralCollapseFraction, 0.05);

        const auto loweredChorus = processAudioWindow (*reader, 9.0 * 60.0 + 1.0,
                                                       9.0 * 60.0 + 34.0,
                                                       10.0 * 60.0 + 5.0,
                                                       -6.0f);
        printMosaicMetric ("chorus 9:34 -6 dB trim", loweredChorus);
        CHECK (loweredChorus.measuredBlocks > 0);
        CHECK_LT (loweredChorus.avgGrDb, -2.5);
        CHECK_LT (loweredChorus.avgGrDb, loweredVerse.avgGrDb - 0.40);
        CHECK_LT (loweredChorus.avgVoiceScore, 0.35);
        CHECK_LT (loweredChorus.dialogSectionFraction, 0.25);
        CHECK_LT (loweredChorus.gateFraction, 0.05);
        CHECK_LT (loweredChorus.spectralCollapseFraction, 0.05);

        const auto downChorus = processAudioWindow (*reader, 7.0 * 60.0 + 30.0,
                                                    13.0 * 60.0 + 24.0,
                                                    14.0 * 60.0 + 24.0);
        printMosaicMetric ("down chorus 13:24", downChorus);
        CHECK (downChorus.measuredBlocks > 0);
        CHECK_GT (downChorus.avgGrDb, -5.75);
        CHECK_GT (downChorus.avgGrDb, prayer.avgGrDb + 4.0);
        // In-section Voice Bias snaps on (~0.35 s) once the section is
        // already latched, so Pat 13:40 in this window pulls the average
        // a hair over the old 2.8–3.0 band. Chorus 9:34 / 17:08 stay at 0.
        CHECK_LT (downChorus.avgBiasDb, 3.25);
        CHECK_LT (downChorus.gateFraction, 0.05);
        CHECK_LT (downChorus.spectralCollapseFraction, 0.05);

        const auto pianoVocal = processAudioWindow (*reader, 12.0 * 60.0,
                                                    14.0 * 60.0 + 8.0,
                                                    15.0 * 60.0 + 28.0);
        printMosaicMetric ("piano+vocal 14:08", pianoVocal);
        CHECK (pianoVocal.measuredBlocks > 0);
        CHECK_GT (pianoVocal.avgGrDb, prayer.avgGrDb + 1.5);
        CHECK_LT (pianoVocal.gateFraction, 0.20);
        CHECK_LT (pianoVocal.spectralCollapseFraction, 0.05);

        auto listening = defaultAgcParams();
        listening.depth = 0.8f;
        listening.dialogBias = 5.0f;
        const auto sungVerse = processAudioWindow (*reader, 12.0 * 60.0,
                                                   14.0 * 60.0 + 28.0,
                                                   15.0 * 60.0 + 18.0,
                                                   1.0f,
                                                   listening);
        printMosaicMetric ("sung verse 14:28 listening", sungVerse);
        CHECK (sungVerse.measuredBlocks > 0);
        // NeuralVad PhysicsHybrid intentionally rejects the sung verse
        // rather than latching Voice Bias as spoken dialogue (old scalar
        // detector biased this > 2 dB).
        CHECK_LT (sungVerse.avgBiasDb, 1.5);
        CHECK_GT (sungVerse.avgGrDb, -2.5);
        CHECK_GT (sungVerse.minGrDb, -6.0);
        CHECK_LT (sungVerse.spectralCollapseFraction, 0.05);

        const auto bridgeChorus = processAudioWindow (*reader, 16.0 * 60.0 + 30.0,
                                                      17.0 * 60.0 + 8.0,
                                                      18.0 * 60.0 + 58.0);
        printMosaicMetric ("bridge-to-chorus 17:08", bridgeChorus);
        CHECK (bridgeChorus.measuredBlocks > 0);
        CHECK_LT (bridgeChorus.avgBiasDb, 2.0);
        CHECK_LT (bridgeChorus.avgVoiceScore, 0.35);
        CHECK_LT (bridgeChorus.dialogSectionFraction, 0.25);
        CHECK_LT (bridgeChorus.gateFraction, 0.05);
        CHECK_LT (bridgeChorus.spectralCollapseFraction, 0.05);

        // Chaney solo → Pat off-mic prayer. Ambiguous exit used to dump
        // the section at ~19:44 because quiet prayer collapses speechFrac
        // to 0, then re-latch and grab at 20:21. Warm from Chaney so
        // musicCtx is elevated the way it is live.
        const auto postSongPrayer = processAudioWindow (*reader, 18.0 * 60.0,
                                                        19.0 * 60.0 + 36.0,
                                                        20.0 * 60.0 + 20.0);
        printMosaicMetric ("post-song prayer 19:36", postSongPrayer);
        CHECK (postSongPrayer.measuredBlocks > 0);
        CHECK_GT (postSongPrayer.avgBiasDb, 2.0);
        CHECK_GT (postSongPrayer.dialogSectionFraction, 0.75);

        const auto communion = processAudioWindow (*reader, 18.0 * 60.0,
                                                   19.0 * 60.0 + 36.0,
                                                   20.0 * 60.0 + 20.0,
                                                   1.0f,
                                                   listening);
        printMosaicMetric ("communion 19:36 listening", communion);
        CHECK (communion.measuredBlocks > 0);
        CHECK_GT (communion.dialogSectionFraction, 0.75);
        // v3 leftover-freeze locked this ~6 dB quieter than v2. Phrases
        // sit above Floor −45; they must still climb toward the floor.
        CHECK_LT (communion.avgGrDb, -6.0);

        // Pat continues off-mic until the song at 22:15. Extra intimate
        // lift was compensating for a gate that ate words; with hang
        // those words already ride, so this window must not out-lift
        // the 19:36 climb-in.
        const auto patIntimate = processAudioWindow (*reader, 18.0 * 60.0,
                                                     20.0 * 60.0 + 20.0,
                                                     22.0 * 60.0 + 15.0,
                                                     1.0f,
                                                     listening);
        printMosaicMetric ("pat intimate 20:20 listening", patIntimate);
        CHECK (patIntimate.measuredBlocks > 0);
        CHECK_GT (patIntimate.dialogSectionFraction, 0.50);
        CHECK_GT (patIntimate.avgGrDb, communion.avgGrDb - 0.25f);

        const auto sermon = processAudioWindow (*reader, 26.0 * 60.0 + 35.0, 28.0 * 60.0, 30.0 * 60.0 + 50.0);
        printMosaicMetric ("sermon", sermon);
        CHECK (sermon.measuredBlocks > 0);
        CHECK_GT (sermon.avgBiasDb, 2.0);
        CHECK_GT (sermon.avgVoiceScore, 0.35);
        CHECK_GT (sermon.dialogSectionFraction, 0.75);
        CHECK_LT (sermon.gateFraction, 0.40);
        CHECK_LT (sermon.spectralCollapseFraction, 0.05);

        CHECK_GT (prayer.avgSpeechFrac, chorus.avgSpeechFrac + 0.10);
        CHECK_GT (sermon.avgSpeechFrac, chorus.avgSpeechFrac + 0.20);
        // Under-floor gap climb lets prayer baseline/presence keep
        // moving in holes, so sparseness can sit next to sermon.
        CHECK_GT (prayer.avgSparseness, sermon.avgSparseness - 0.15f);
        // Both sit around −9 to −10 dB GR. musicAnchorWeight decays out
        // during the longer sermon while staying partially active during
        // the shorter post-chorus prayer (~0.9 dB spread); prayer must not
        // lose its lift.
        CHECK_LT (prayer.avgGrDb, sermon.avgGrDb + 1.15f);
    }

    void testOptionalMosaicGoldenWindows()
    {
        checkOptionalMosaicGoldenWindows ("STREAM_LEVELER_MOSAIC_PRE_WAV", "Mosaic PRE");
        checkOptionalMosaicGoldenWindows ("STREAM_LEVELER_MOSAIC_BOARD_WAV", "Mosaic board");
    }

    void traceMosaicPatEntry()
    {
        const char* wavPath = std::getenv ("STREAM_LEVELER_MOSAIC_BOARD_WAV");
        if (wavPath == nullptr || wavPath[0] == '\0')
            return;
        if (std::getenv ("STREAM_LEVELER_TRACE_PAT") == nullptr)
            return;

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (
            formats.createReaderFor (juce::File (wavPath)));
        if (reader == nullptr)
            return;

        mkc::dsp::AgcLoop agc;
        mkc::dsp::SpectralFlatness flatness;
        agc.prepare (reader->sampleRate, 2);
        auto params = defaultAgcParams();
        params.depth = 0.8f;
        params.dialogBias = 5.0f;
        params.gateLufs = -45.0f;
        agc.setParams (params);
        flatness.prepare (reader->sampleRate);

        const double processStartSec = 12.0 * 60.0;
        const double traceStartSec = 13.0 * 60.0 + 30.0;
        const double traceEndSec = 14.0 * 60.0 + 15.0;
        const auto startSample = (juce::int64) std::llround (processStartSec * reader->sampleRate);
        const auto traceStartSample = (juce::int64) std::llround (traceStartSec * reader->sampleRate);
        const auto endSample = (juce::int64) std::llround (traceEndSec * reader->sampleRate);
        const int hop = (int) std::llround (0.5 * reader->sampleRate);

        juce::AudioBuffer<float> buffer (2, kBlockSize);
        juce::int64 hopStart = traceStartSample;
        double accGr = 0, accBias = 0, accScore = 0, accSf = 0, accMod = 0;
        int hopBlocks = 0, hopSection = 0, hopGate = 0;
        float minGr = 0, maxGr = 0;

        auto flushHop = [&] (juce::int64 pos)
        {
            if (hopBlocks <= 0)
                return;
            const double t = (double) hopStart / reader->sampleRate;
            const int mm = (int) (t / 60.0);
            const double ss = t - 60.0 * (double) mm;
            std::cout << "PatTrace "
                      << (mm < 10 ? "0" : "") << mm << ":"
                      << (ss < 10 ? "0" : "") << ss
                      << " gr=" << (accGr / (double) hopBlocks)
                      << " grMin=" << minGr
                      << " boost=" << (-accGr / (double) hopBlocks)
                      << " bias=" << (accBias / (double) hopBlocks)
                      << " score=" << (accScore / (double) hopBlocks)
                      << " sf=" << (accSf / (double) hopBlocks)
                      << " mod=" << (accMod / (double) hopBlocks)
                      << " section=" << ((double) hopSection / (double) hopBlocks)
                      << " gate=" << ((double) hopGate / (double) hopBlocks)
                      << '\n';
            accGr = accBias = accScore = accSf = accMod = 0;
            hopBlocks = hopSection = hopGate = 0;
            minGr = maxGr = 0;
            hopStart = pos;
        };

        for (juce::int64 pos = startSample; pos < endSample; pos += kBlockSize)
        {
            const int todo = (int) std::min<juce::int64> (kBlockSize, endSample - pos);
            buffer.clear();
            if (! reader->read (&buffer, 0, todo, pos, true, true))
            {
                CHECK (false && "Audio reference read failed");
                return;
            }
            if (reader->numChannels == 1)
                buffer.copyFrom (1, 0, buffer, 0, 0, todo);
            buffer.applyGain (0, todo, dbToGain (1.0f));
            const float gr = processReferenceBlock (flatness, agc, buffer, todo);
            if (pos + todo <= traceStartSample)
                continue;
            if (pos >= hopStart + hop)
                flushHop (pos);
            const auto d = agc.getDiagnostics();
            accGr += gr;
            accBias += agc.getLastBiasDb();
            accScore += d.voiceScore;
            accSf += d.speechFrac;
            accMod += d.modulationIndex;
            hopSection += d.dialogSectionActive ? 1 : 0;
            hopGate += d.gateActive ? 1 : 0;
            minGr = hopBlocks == 0 ? gr : std::min (minGr, gr);
            ++hopBlocks;
        }
        flushHop (endSample);
    }

    void testOptionalDrumStemDoesNotReadAsDialogOrApplause()
    {
        const char* wavPath = std::getenv ("STREAM_LEVELER_DRUM_STEM_WAV");
        if (wavPath == nullptr || wavPath[0] == '\0')
        {
            std::cout << "SKIP optional audio fixture (STREAM_LEVELER_DRUM_STEM_WAV unset)\n";
            return;
        }

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();

        std::unique_ptr<juce::AudioFormatReader> reader (
            formats.createReaderFor (juce::File (wavPath)));
        CHECK (reader != nullptr);
        if (reader == nullptr)
            return;

        CHECK (reader->numChannels >= 1);
        CHECK_GT (reader->sampleRate, 0.0);

        const double endSec = std::min (240.0, (double) reader->lengthInSamples / reader->sampleRate);
        const auto drums = processAudioWindow (*reader, 0.0, 15.0, endSec);
        printAudioWindowMetrics ("Drum stem", drums);

        CHECK (drums.measuredBlocks > 0);
        CHECK_LT (drums.avgBiasDb, 1.0);
        CHECK_LT (drums.maxBiasDb, 1.0);
        CHECK_LT (drums.avgVoiceScore, 0.50);
        CHECK_LT (drums.dialogSectionFraction, 0.05);
        CHECK_LT (drums.applauseHoldFraction, 0.05);
        CHECK_LT (drums.avgApplauseEvidence, 0.20);
    }

    void testOptionalGoogleStressAudioSections()
    {
        const char* audioPath = std::getenv ("STREAM_LEVELER_GOOGLE_STRESS_AUDIO");
        if (audioPath == nullptr || audioPath[0] == '\0')
        {
            std::cout << "SKIP optional audio fixture (STREAM_LEVELER_GOOGLE_STRESS_AUDIO unset)\n";
            return;
        }

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();

        std::unique_ptr<juce::AudioFormatReader> reader (
            formats.createReaderFor (juce::File (audioPath)));
        CHECK (reader != nullptr);
        if (reader == nullptr)
            return;

        CHECK (reader->numChannels >= 1);
        CHECK_GT (reader->sampleRate, 0.0);

        const double durationSec = (double) reader->lengthInSamples / reader->sampleRate;
        CHECK_GT (durationSec, 170.0);
        if (durationSec <= 170.0)
            return;

        auto section = [&] (const char* label, double startSec, double endSec)
        {
            const auto metrics = processAudioWindow (*reader, 0.0, startSec,
                                                     std::min (endSec, durationSec));
            printAudioWindowMetrics (label, metrics);
            CHECK (metrics.measuredBlocks > 0);
            CHECK_LT (metrics.spectralCollapseFraction, 0.20);
            return metrics;
        };

        const auto walkOn = section ("Google stress walk-on", 0.0, 24.0);
        CHECK_LT (walkOn.avgBiasDb, 2.0);
        CHECK_LT (walkOn.dialogSectionFraction, 0.35);

        const auto dialog = section ("Google stress dialog", 24.0, 72.0);
        CHECK_GT (dialog.avgBiasDb, 1.0);
        CHECK_GT (dialog.avgVoiceScore, 0.20);
        CHECK_LT (dialog.gateFraction, 0.25);

        const auto worship = section ("Google stress worship", 72.0, 108.0);
        CHECK_LT (worship.avgBiasDb, 4.0);
        CHECK_LT (worship.gateFraction, 0.25);

        const auto quietPresenter = section ("Google stress quiet presenter", 108.0, 132.0);
        CHECK_GT (quietPresenter.avgBiasDb, 1.0);
        CHECK_LT (quietPresenter.gateFraction, 0.50);

        const auto crescendo = section ("Google stress crescendo", 132.0, 168.0);
        CHECK_LT (crescendo.avgBiasDb, 3.0);
        CHECK_LT (crescendo.gateFraction, 0.10);

        const auto clapping = section ("Google stress clapping", 168.0, durationSec);
        CHECK_LT (clapping.avgBiasDb, 3.0);
        CHECK_LT (clapping.dialogSectionFraction, 0.50);
        CHECK_LT (clapping.maxApplauseHoldSec, 15.0);
    }

    void checkOptionalCorporateReference (const char* envName, const char* label)
    {
        const char* wavPath = std::getenv (envName);
        if (wavPath == nullptr || wavPath[0] == '\0')
        {
            std::cout << "SKIP optional audio fixture (" << envName << " unset)\n";
            return;
        }

        const juce::File file (wavPath);
        CHECK (file.existsAsFile());
        if (! file.existsAsFile())
            return;

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();

        std::unique_ptr<juce::AudioFormatReader> reader (
            formats.createReaderFor (file));
        CHECK (reader != nullptr);
        if (reader == nullptr)
            return;

        CHECK (reader->numChannels >= 1);
        CHECK_GT (reader->sampleRate, 0.0);

        const double durationSec = (double) reader->lengthInSamples / reader->sampleRate;
        CHECK (durationSec >= 60.0);
        if (durationSec < 60.0)
            return;

        const auto metrics = processAudioReferenceSweep (*reader, 180.0, 5);
        printAudioWindowMetrics (label, metrics);

        CHECK (metrics.measuredBlocks > 0);
        // dialogBias (7.0) + kAtTargetExtraBias (0.85) = 7.85 dB max cushion.
        CHECK_LE (metrics.maxBiasDb, 7.90);
        CHECK_LT (metrics.avgApplauseEvidence, 0.35);
        CHECK_LT (metrics.applauseHoldFraction, 0.40);
        CHECK_LT (metrics.maxApplauseHoldSec, 45.0);
        CHECK_LT (metrics.gateFraction, 0.90);
        CHECK_LT (metrics.spectralCollapseFraction, 0.50);
    }

    void testOptionalCorporateReferencesDoNotStickAgcStates()
    {
        checkOptionalCorporateReference ("STREAM_LEVELER_CORPORATE_RAW_WAV", "Corporate raw");
        checkOptionalCorporateReference ("STREAM_LEVELER_CORPORATE_NAT_MICS_WAV", "Corporate raw with nats");
        checkOptionalCorporateReference ("STREAM_LEVELER_VOLVO_RAW_WAV", "Volvo corporate raw");
    }

    void testAgcSlowLufsAccumulatorsHoldDoublePrecision()
    {
        // The 45 s baseline EMA and the 90 s music-anchor release EMA sit near
        // -23 LUFS and step by ~1e-7 per sample. In float that is ~1-2 ULP, so
        // the accumulator stalls short of the target over a long session; in
        // double it converges. These run the production step helpers with the
        // coefficients set by prepare() — no copied formula.
        mkc::dsp::AgcLoop agc;
        agc.prepare (kSampleRate, 2);

        // Baseline: reset() starts at -23, drive toward -30 for 4 time
        // constants. Analytic endpoint: -30 + 7*exp(-4) = -29.872. A float
        // accumulator is reported to stall near -27.9, so the < -29.5 bound
        // fails on regression.
        const int baselineSteps = (int) (kSampleRate * 180.0);
        for (int i = 0; i < baselineSteps; ++i)
            agc.advanceBaselineLufsForTest (-30.0f);

        const double baseline = agc.getBaselineLufsPreciseForTest();
        CHECK_GT (baseline, -30.0);
        CHECK_LT (baseline, -29.5);

        // Music anchor release: reset() starts at -120, drive toward -30 for
        // 8 time constants. Endpoint: -30 - 90*exp(-8) = -30.030. Float stalls
        // (increment < half an ULP) far earlier, near -38.
        const int anchorSteps = (int) (kSampleRate * 720.0);
        for (int i = 0; i < anchorSteps; ++i)
            agc.advanceMusicAnchorRelLufsForTest (-30.0f);

        const double anchor = agc.getMusicAnchorLufsForTest();
        CHECK_GT (anchor, -30.5);
        CHECK_LT (anchor, -30.0);
    }

    void testSpectralFlatnessAntiPhaseStillSeesTone()
    {
        // A mono-sum detector cancels anti-phase content (L = -R) and hands the
        // FFT silence; the silence hold then leaves flatness at its initial
        // 1.0, which reads as broadband and lets the harmonicity gate treat a
        // cancelled tone as dialog. Both in-phase and opposite-polarity tones
        // must measure low (tonal) flatness through the real FFT path.
        const double freq = 1000.0;
        auto measureFlatness = [freq] (float polarity)
        {
            mkc::dsp::SpectralFlatness flat;
            flat.prepare (kSampleRate);

            juce::AudioBuffer<float> buffer (2, kBlockSize);
            double phase = 0.0;
            const double inc = 2.0 * kPi * freq / kSampleRate;
            const int blocks = (int) (kSampleRate * 2.0 / kBlockSize);

            for (int b = 0; b < blocks; ++b)
            {
                for (int n = 0; n < kBlockSize; ++n)
                {
                    const float x = 0.5f * (float) std::sin (phase);
                    phase += inc;
                    buffer.setSample (0, n, x);
                    buffer.setSample (1, n, polarity * x);
                }

                const float* io[2] = { buffer.getReadPointer (0),
                                       buffer.getReadPointer (1) };
                flat.process (io, kBlockSize);
            }

            return flat.getFlatness();
        };

        const float inPhase  = measureFlatness (1.0f);
        const float antiPhase = measureFlatness (-1.0f);

        // Both must read tonal. Pre-fix, anti-phase holds at 1.0 and fails.
        CHECK_LT (inPhase, 0.10f);
        CHECK_LT (antiPhase, 0.10f);
    }

    void testNeuralVadPythonParityAndTrimInvariance()
    {
        using namespace mkc::dsp::test_fixture;

        std::vector<float> sig1L ((size_t) kSig1Samples, 0.0f);
        std::vector<float> sig1R ((size_t) kSig1Samples, 0.0f);
        fillSignal1 (sig1L.data(), sig1R.data());
        CHECK_LT (std::abs (sig1L[25000]  - kSig1CheckA), 1.0e-6f);
        CHECK_LT (std::abs (sig1R[350000] - kSig1CheckB), 1.0e-6f);

        std::vector<float> sig2L ((size_t) kSig2Samples, 0.0f);
        std::vector<float> sig2R ((size_t) kSig2Samples, 0.0f);
        fillSignal2 (sig2L.data(), sig2R.data());
        CHECK_LT (std::abs (sig2L[10000]  - kSig2CheckA), 1.0e-6f);
        CHECK_LT (std::abs (sig2R[150000] - kSig2CheckB), 1.0e-6f);

        auto runAndCheck = [] (const std::vector<float>& inL,
                               const std::vector<float>& inR,
                               int numSamples,
                               int expectedHops,
                               const float* expectedProbs,
                               float gainDb,
                               int chunkSize,
                               bool trapAlloc) -> std::vector<mkc::dsp::NeuralVad::Probs>
        {
            mkc::dsp::SpectralFlatness flat;
            flat.prepare ((double) kSampleRate);
            const float gain = (gainDb == 0.0f) ? 1.0f : dbToGain (gainDb);

            std::vector<float> bufL ((size_t) chunkSize, 0.0f);
            std::vector<float> bufR ((size_t) chunkSize, 0.0f);
            std::vector<mkc::dsp::NeuralVad::Probs> out;
            out.reserve ((size_t) expectedHops);

            std::optional<ScopedRealtimeAllocationTrap> trap;
            if (trapAlloc)
                trap.emplace();

            int hopAccum = 0;
            for (int pos = 0; pos < numSamples; pos += chunkSize)
            {
                const int todo = std::min (chunkSize, numSamples - pos);
                for (int i = 0; i < todo; ++i)
                {
                    bufL[(size_t) i] = inL[(size_t) (pos + i)] * gain;
                    bufR[(size_t) i] = inR[(size_t) (pos + i)] * gain;
                }
                const float* io[2] = { bufL.data(), bufR.data() };
                flat.process (io, todo, 2);
                const int prevHops = hopAccum / kHopSize;
                hopAccum += todo;
                const int newHops = hopAccum / kHopSize;
                if (newHops > prevHops)
                {
                    const auto probs = flat.getNeuralProbs();
                    CHECK (probs.valid);
                    out.push_back (probs);
                }
            }

            if (trap.has_value())
            {
                trap.reset();
                CHECK (gRealtimeAllocationCount.load (std::memory_order_relaxed) == 0);
            }

            CHECK ((int) out.size() == expectedHops);
            float maxDiff = 0.0f;
            int worstHop = -1;
            int worstCls = -1;
            for (int h = 0; h < (int) out.size(); ++h)
            {
                const float ds = std::abs (out[(size_t) h].speech   - expectedProbs[h * 3 + 0]);
                const float dg = std::abs (out[(size_t) h].singing  - expectedProbs[h * 3 + 1]);
                const float da = std::abs (out[(size_t) h].applause - expectedProbs[h * 3 + 2]);
                const float diffs[3] { ds, dg, da };
                for (int cls = 0; cls < 3; ++cls)
                {
                    if (diffs[cls] > maxDiff)
                    {
                        maxDiff = diffs[cls];
                        worstHop = h;
                        worstCls = cls;
                    }
                }
            }
            std::cout << "NeuralVad parity gainDb=" << gainDb
                      << " chunk=" << chunkSize
                      << " hops=" << expectedHops
                      << " max|dp|=" << maxDiff
                      << " (worst hop=" << worstHop << " cls=" << worstCls << ")\n";
            CHECK_LT (maxDiff, 1.0e-4f);
            return out;
        };

        const auto p1Zero  = runAndCheck (sig1L, sig1R, kSig1Samples, kSig1Hops, kSig1ExpectedProbs,    0.0f,  512, true);
        const auto p1M12   = runAndCheck (sig1L, sig1R, kSig1Samples, kSig1Hops, kSig1ExpectedProbsM12, -12.0f, 512, false);
        const auto p1P12   = runAndCheck (sig1L, sig1R, kSig1Samples, kSig1Hops, kSig1ExpectedProbsP12, +12.0f, 512, false);
        const auto p1Chunk = runAndCheck (sig1L, sig1R, kSig1Samples, kSig1Hops, kSig1ExpectedProbs,     0.0f, 257, false);
        (void) runAndCheck               (sig2L, sig2R, kSig2Samples, kSig2Hops, kSig2ExpectedProbs,     0.0f, 512, true);

        float maxTrimDiff = 0.0f;
        float maxChunkDiff = 0.0f;
        for (size_t h = 0; h < p1Zero.size(); ++h)
        {
            maxTrimDiff = std::max ({ maxTrimDiff,
                std::abs (p1Zero[h].speech   - p1M12[h].speech),
                std::abs (p1Zero[h].singing  - p1M12[h].singing),
                std::abs (p1Zero[h].applause - p1M12[h].applause),
                std::abs (p1Zero[h].speech   - p1P12[h].speech),
                std::abs (p1Zero[h].singing  - p1P12[h].singing),
                std::abs (p1Zero[h].applause - p1P12[h].applause) });
            maxChunkDiff = std::max ({ maxChunkDiff,
                std::abs (p1Zero[h].speech   - p1Chunk[h].speech),
                std::abs (p1Zero[h].singing  - p1Chunk[h].singing),
                std::abs (p1Zero[h].applause - p1Chunk[h].applause) });
        }
        std::cout << "NeuralVad parity verified: C++ trim invariance max|dp|="
                  << maxTrimDiff << ", odd-chunk max|dp|=" << maxChunkDiff << '\n';
        CHECK_LT (maxTrimDiff, 2.0e-5f);
        CHECK_LT (maxChunkDiff, 1.0e-6f);
    }

    void testNeuralVadSampleRateParity()
    {
        // Generate deterministic continuous-time multi-regime stereo audio
        // (0..3.5 s speech-like bursts, 3.5..7.0 s digital silence >3 s reprime,
        //  7.0..10.3 s crowd/applause bursts, 10.3..13.5 s vibrato tonal bed)
        // at 44.1, 48, 96, and 192 kHz and verify SpectralFlatness + NeuralVad
        // probability trajectories stay closely aligned across sample rates.
        struct Tone { double freq; double phase; float amp; };
        std::vector<Tone> cluster;
        {
            std::uint32_t seed = 0x51a7f00du;
            auto next = [&]
            {
                seed = seed * 1664525u + 1013904223u;
                return (double) (seed >> 8) / 16777216.0;
            };
            for (int i = 0; i < 48; ++i)
            {
                const double f = 150.0 * std::pow (16000.0 / 150.0, (i + 0.5) / 48.0);
                cluster.push_back ({ f, 2.0 * kPi * next(),
                                     0.35f / std::sqrt ((float) (f / 150.0)) });
            }
        }

        auto clusterSample = [&] (double t, double fMin, double fMax)
        {
            double acc = 0.0;
            for (const auto& tone : cluster)
                if (tone.freq >= fMin && tone.freq <= fMax)
                    acc += tone.amp * std::sin (2.0 * kPi * tone.freq * t + tone.phase);
            return (float) acc;
        };

        auto sampleStereo = [&] (double t, float& outL, float& outR)
        {
            if (t < 3.5)
            {
                const double sylPhase = std::fmod (4.2 * t, 1.0);
                float s = 0.0f;
                if (sylPhase < 0.22)
                {
                    const float env = std::exp ((float) (-sylPhase / 0.10));
                    s = 0.55f * env * clusterSample (t, 1500.0, 16000.0);
                }
                else
                {
                    const float vowelPos = (float) ((sylPhase - 0.22) / 0.78);
                    const float syllable = 0.15f + 0.85f * (float) std::sin (kPi * (double) vowelPos);
                    const float carrier = (float) (
                        0.45 * std::sin (2.0 * kPi *  700.0 * t)
                      + 0.30 * std::sin (2.0 * kPi * 1350.0 * t)
                      + 0.18 * std::sin (2.0 * kPi * 2700.0 * t)
                      + 0.07 * std::sin (2.0 * kPi * 5200.0 * t));
                    s = syllable * (carrier + 0.06f * clusterSample (t, 150.0, 16000.0));
                }
                const float g = dbToGain (-20.0f);
                outL = g * s;
                outR = g * s;
            }
            else if (t < 7.0)
            {
                outL = 0.0f;
                outR = 0.0f;
            }
            else if (t < 10.3)
            {
                auto hashAt = [] (std::int64_t idx, std::uint64_t salt)
                {
                    auto h = (std::uint32_t) ((std::uint64_t) std::max<std::int64_t> (0, idx) + salt);
                    h ^= h >> 16; h *= 0x85ebca6bu;
                    h ^= h >> 13; h *= 0xc2b2ae35u;
                    h ^= h >> 16;
                    return ((float) (h & 0x00ffffffu) / 8388607.5f) - 1.0f;
                };
                // Smooth linear-interpolated 48 kHz pseudo-noise keeps continuous
                // spectrum identically matched across 44.1 / 48 / 96 / 192 kHz.
                auto smoothNoise = [&] (double sec, std::uint64_t salt)
                {
                    const double x = std::max (0.0, sec) * 48000.0;
                    const auto i0 = (std::int64_t) std::floor (x);
                    const float frac = (float) (x - (double) i0);
                    return (1.0f - frac) * hashAt (i0, salt) + frac * hashAt (i0 + 1, salt);
                };
                auto midBandCrowdNoise = [&] (double sec, std::uint64_t salt)
                {
                    double f = 0.0, s = 0.0;
                    for (int k = 0; k < 14; ++k) f += smoothNoise (sec - (double) k / 48000.0, salt);
                    for (int k = 0; k < 64; ++k) s += smoothNoise (sec - (double) k / 48000.0, salt);
                    return (float) (f / 14.0 - s / 64.0);
                };
                double envL = 0.25, envR = 0.25;
                for (int k = 0; k < 5; ++k)
                {
                    const double pL = std::fmod (t + 0.007 * (double) k, 1.0 / (14.0 + 3.1 * (double) k));
                    const double pR = std::fmod (t + 0.013 * (double) k, 1.0 / (14.0 + 2.7 * (double) k));
                    if (pL < 0.015) envL += 0.45 * std::exp (-pL / 0.004);
                    if (pR < 0.015) envR += 0.45 * std::exp (-pR / 0.004);
                }
                const float g = dbToGain (-12.0f);
                outL = g * (float) envL * midBandCrowdNoise (t, 0x10000u);
                outR = g * (float) envR * midBandCrowdNoise (t, 0x90000000u);
            }
            else
            {
                const double phi = 2.0 * kPi * 261.63
                                 * (t - (0.012 / (2.0 * kPi * 5.2)) * std::cos (2.0 * kPi * 5.2 * t));
                const float harm = (float) (
                    0.55 * std::sin (phi)
                  + 0.28 * std::sin (2.0 * phi)
                  + 0.12 * std::sin (3.0 * phi));
                const float chord = (float) (
                    0.22 * std::sin (2.0 * kPi * 329.63 * t)
                  + 0.18 * std::sin (2.0 * kPi * 392.00 * t));
                outL = dbToGain (-18.0f) * (harm + chord);
                outR = dbToGain (-18.0f) * (0.85f * harm - chord);
            }
        };

        constexpr double kDuration = 13.5;
        struct HopOut { double tSec; float sp; float sg; float ap; float flat; float cont; };

        auto runHopsAt = [&] (double sampleRate)
        {
            mkc::dsp::SpectralFlatness flat;
            flat.prepare (sampleRate);
            const int hopSamples = (sampleRate >= 192000.0) ? 4096
                                 : (sampleRate >= 96000.0)  ? 2048
                                 : 1024;
            juce::AudioBuffer<float> buf (2, hopSamples);
            std::vector<HopOut> hops;
            std::int64_t sampleIdx = 0;
            const auto total = (std::int64_t) (sampleRate * kDuration);
            while (sampleIdx + hopSamples <= total)
            {
                for (int n = 0; n < hopSamples; ++n)
                {
                    const double t = (double) (sampleIdx + n) / sampleRate;
                    float l = 0.0f, r = 0.0f;
                    sampleStereo (t, l, r);
                    buf.setSample (0, n, l);
                    buf.setSample (1, n, r);
                }
                const float* io[2] = { buf.getReadPointer (0), buf.getReadPointer (1) };
                flat.process (io, hopSamples, 2);
                sampleIdx += hopSamples;
                const auto p = flat.getNeuralProbs();
                hops.push_back ({ (double) sampleIdx / sampleRate, p.speech, p.singing, p.applause,
                                  flat.getFlatness(), flat.getContrast() });
            }
            return hops;
        };

        const auto ref = runHopsAt (48000.0);
        for (const double sr : { 96000.0, 192000.0 })
        {
            const auto cur = runHopsAt (sr);
            const size_t nHops = std::min (ref.size(), cur.size());
            CHECK_GT ((int) nHops, 600);
            double sumDs = 0.0, sumDg = 0.0, sumDa = 0.0;
            float maxDs = 0.0f, maxDg = 0.0f, maxDa = 0.0f;
            for (size_t h = 0; h < nHops; ++h)
            {
                const float ds = std::abs (cur[h].sp - ref[h].sp);
                const float dg = std::abs (cur[h].sg - ref[h].sg);
                const float da = std::abs (cur[h].ap - ref[h].ap);
                maxDs = std::max (maxDs, ds); sumDs += ds;
                maxDg = std::max (maxDg, dg); sumDg += dg;
                maxDa = std::max (maxDa, da); sumDa += da;
            }
            const double meanDs = sumDs / (double) nHops;
            const double meanDg = sumDg / (double) nHops;
            const double meanDa = sumDa / (double) nHops;
            std::cout << "NeuralVad exact-hop rate parity @ " << sr << " Hz vs 48k:"
                      << " mean|dSp|=" << meanDs << " (max " << maxDs << ")"
                      << " mean|dSg|=" << meanDg << " (max " << maxDg << ")"
                      << " mean|dAp|=" << meanDa << " (max " << maxDa << ")\n";
            CHECK_LT (meanDs, 0.01);
            CHECK_LT (meanDg, 0.01);
            CHECK_LT (meanDa, 0.01);
            CHECK_LT (maxDs, 0.08f);
            CHECK_LT (maxDg, 0.05f);
            CHECK_LT (maxDa, 0.05f);
        }

        // 44.1 kHz has 23.22 ms hops (8.8% slower cadence than 48 kHz's 21.33 ms);
        // verify segment-level class fidelity across speech / silence / non-speech / claps.
        {
            const auto cur44 = runHopsAt (44100.0);
            auto meanIn = [] (const std::vector<HopOut>& v, double t0, double t1)
            {
                double sp = 0.0, sg = 0.0, ap = 0.0;
                int n = 0;
                for (const auto& h : v)
                {
                    if (h.tSec >= t0 && h.tSec <= t1)
                    {
                        sp += h.sp; sg += h.sg; ap += h.ap; ++n;
                    }
                }
                return std::array<double, 3> { sp / std::max (1, n), sg / std::max (1, n), ap / std::max (1, n) };
            };
            const auto rSp = meanIn (ref, 0.5, 3.4);
            const auto cSp = meanIn (cur44, 0.5, 3.4);
            const auto rSi = meanIn (ref, 4.5, 6.9);
            const auto cSi = meanIn (cur44, 4.5, 6.9);
            const auto rAp = meanIn (ref, 7.6, 10.2);
            const auto cAp = meanIn (cur44, 7.6, 10.2);
            const auto rSg = meanIn (ref, 10.8, 13.4);
            const auto cSg = meanIn (cur44, 10.8, 13.4);
            std::cout << "NeuralVad 44.1k vs 48k segment means:"
                      << " speech=(" << cSp[0] << " vs " << rSp[0] << ")"
                      << " sil=(" << cSi[0] << " vs " << rSi[0] << ")"
                      << " clap=(" << cAp[2] << " vs " << rAp[2] << ")"
                      << " tone=(" << cSg[0] << "," << cSg[1] << " vs " << rSg[0] << "," << rSg[1] << ")\n";
            CHECK_GT (cSp[0], 0.85);
            CHECK_LT (std::abs (cSp[0] - rSp[0]), 0.08);
            CHECK_LT (cSi[0], 0.05);
            CHECK_LT (std::abs (cSi[0] - rSi[0]), 0.03);
            CHECK_GT (cAp[2], 0.80);
            CHECK_LT (std::abs (cAp[2] - rAp[2]), 0.13);
            CHECK_LT (cSg[0], 0.10);
            CHECK_LT (std::abs (cSg[0] - rSg[0]), 0.05);
        }

        // End-to-end SpectralFlatness + NeuralVad + AgcLoop trajectory parity
        // across 44.1 / 48 / 96 / 192 kHz on continuous-time deterministic audio.
        {
            constexpr double kEndToEndSec = 13.5;
            constexpr double kTickSec     = 0.1;
            auto runAgcAt = [&] (double sampleRate)
            {
                mkc::dsp::SpectralFlatness flat;
                mkc::dsp::AgcLoop agc;
                flat.prepare (sampleRate);
                agc.prepare (sampleRate, 2);
                auto p = defaultAgcParams();
                p.targetLufs = -14.0f;
                p.depth      = 0.8f;
                p.dialogBias = 5.0f;
                p.gateLufs   = -55.0f;
                agc.setParams (p);

                juce::AudioBuffer<float> buf (2, kBlockSize);
                std::vector<float> grTicks;
                std::int64_t sampleIdx = 0;
                int nextTick = 1;
                const auto total = (std::int64_t) (sampleRate * kEndToEndSec);
                while (sampleIdx < total)
                {
                    for (int n = 0; n < kBlockSize; ++n)
                    {
                        const double t = (double) (sampleIdx + n) / sampleRate;
                        float l = 0.0f, r = 0.0f;
                        sampleStereo (t, l, r);
                        buf.setSample (0, n, l);
                        buf.setSample (1, n, r);
                    }
                    float* io[2] = { buf.getWritePointer (0), buf.getWritePointer (1) };
                    flat.process (io, kBlockSize, 2);
                    agc.setSpectralFlatness (flat.getFlatness(), flat.getContrast());
                    agc.setNeuralVoiceProbs (flat.getNeuralProbs());
                    const float gr = agc.process (io, kBlockSize);
                    sampleIdx += kBlockSize;
                    const double tEnd = (double) sampleIdx / sampleRate;
                    while (tEnd >= (double) nextTick * kTickSec)
                    {
                        grTicks.push_back (gr);
                        ++nextTick;
                    }
                }
                return grTicks;
            };

            const auto agcRef = runAgcAt (48000.0);
            float refMin = agcRef.front(), refMax = agcRef.front();
            for (float g : agcRef) { refMin = std::min (refMin, g); refMax = std::max (refMax, g); }
            CHECK_GT (refMax - refMin, 2.0f);

            for (const double sr : { 44100.0, 96000.0, 192000.0 })
            {
                const auto cur = runAgcAt (sr);
                const size_t n = std::min (agcRef.size(), cur.size());
                CHECK_GT ((int) n, 100);
                float maxDiff = 0.0f;
                double sumDiff = 0.0;
                for (size_t i = 0; i < n; ++i)
                {
                    const float d = std::abs (cur[i] - agcRef[i]);
                    maxDiff = std::max (maxDiff, d);
                    sumDiff += d;
                }
                const double meanDiff = sumDiff / (double) n;
                std::cout << "NeuralVad + AgcLoop trajectory @ " << sr << " Hz vs 48k:"
                          << " max=" << maxDiff << " dB, mean=" << meanDiff << " dB\n";
                CHECK_LT (maxDiff, 0.75f);
                CHECK_LT (meanDiff, 0.20);
            }
        }
    }

    void testNeuralVadSilencePauseFreeze()
    {
        // Verify 3 / 10 / 30 s digital silence after confident speech does NOT
        // inflate p_speech, preserves speech rearm <= 0.5 s on < 20 s pauses,
        // and allows sustained non-speech tonal audio to release residual bias
        // promptly after short pauses rather than staying pinned.
        auto runPauseCase = [&] (double pauseSec, bool resumeSpeech)
        {
            mkc::dsp::SpectralFlatness flat;
            mkc::dsp::AgcLoop agc;
            flat.prepare (kSampleRate);
            agc.prepare (kSampleRate, 2);
            auto p = defaultAgcParams();
            p.targetLufs = -14.0f;
            p.dialogBias = 5.0f;
            p.gateLufs   = -45.0f;
            agc.setParams (p);

            juce::AudioBuffer<float> buf (2, kBlockSize);
            std::int64_t sIdx = 0;
            double hornPhi = 0.0;
            static constexpr double kNotes[4] { 261.63, 293.66, 329.63, 246.94 };

            auto pushBlock = [&] (int mode)
            {
                for (int n = 0; n < kBlockSize; ++n)
                {
                    const double t = (double) (sIdx + n) / kSampleRate;
                    float l = 0.0f, r = 0.0f;
                    if (mode == 0)
                    {
                        l = r = dbToGain (-16.5f) * naturalSpeechSampleAtTime (t);
                    }
                    else if (mode == 2)
                    {
                        const int noteIdx = ((int) (t / 0.65)) & 3;
                        const double vib  = 1.0 + 0.012 * std::sin (2.0 * kPi * 5.2 * t);
                        const double f0   = kNotes[noteIdx] * vib;
                        hornPhi += 2.0 * kPi * f0 / kSampleRate;
                        if (hornPhi > 2.0 * kPi)
                            hornPhi -= 2.0 * kPi;
                        const float env = 0.25f + 0.75f * std::abs ((float) std::sin (kPi * 2.5 * t));
                        const float h = (float) (
                            0.55 * std::sin (hornPhi)
                          + 0.35 * std::sin (2.0 * hornPhi)
                          + 0.22 * std::sin (3.0 * hornPhi)
                          + 0.12 * std::sin (4.0 * hornPhi));
                        const float g = dbToGain (-18.0f) * env;
                        l = g * h;
                        r = g * 0.78f * h;
                    }
                    buf.setSample (0, n, l);
                    buf.setSample (1, n, r);
                }
                float* io[2] = { buf.getWritePointer (0), buf.getWritePointer (1) };
                flat.process (io, kBlockSize, 2);
                agc.setSpectralFlatness (flat.getFlatness(), flat.getContrast());
                agc.setNeuralVoiceProbs (flat.getNeuralProbs());
                agc.process (io, kBlockSize);
                sIdx += kBlockSize;
            };

            const int headBlocks = (int) (10.0 * kSampleRate / kBlockSize);
            for (int b = 0; b < headBlocks; ++b)
                pushBlock (0);
            CHECK (agc.getDiagnostics().dialogSectionActive);
            CHECK_GT (agc.getLastBiasDb(), 4.0f);

            float maxPauseSpeechProb = 0.0f;
            const int silBlocks = (int) (pauseSec * kSampleRate / kBlockSize);
            for (int b = 0; b < silBlocks; ++b)
            {
                pushBlock (1);
                if (b > (int) (0.25 * kSampleRate / kBlockSize))
                    maxPauseSpeechProb = std::max (maxPauseSpeechProb, flat.getNeuralProbs().speech);
            }
            CHECK_LT (maxPauseSpeechProb, 0.25f);

            const int halfSecBlocks = (int) (0.5 * kSampleRate / kBlockSize);
            const int resBlocks     = (int) (12.0 * kSampleRate / kBlockSize);
            float biasAt05s = 0.0f;
            float maxResSpeechProb = 0.0f;
            for (int b = 0; b < resBlocks; ++b)
            {
                pushBlock (resumeSpeech ? 0 : 2);
                if (b >= (int) (1.0 * kSampleRate / kBlockSize))
                    maxResSpeechProb = std::max (maxResSpeechProb, flat.getNeuralProbs().speech);
                if (b + 1 == halfSecBlocks)
                    biasAt05s = agc.getLastBiasDb();
            }

            if (resumeSpeech)
            {
                if (pauseSec < 18.0)
                    CHECK_GT (biasAt05s, 4.0f);
                CHECK (agc.getDiagnostics().dialogSectionActive);
                CHECK_GT (agc.getLastBiasDb(), 4.5f);
            }
            else
            {
                CHECK_LT (maxResSpeechProb, 0.30f);
                CHECK_LT (agc.getLastBiasDb(), 0.75f);
            }
        };

        for (const double silSec : { 3.0, 10.0, 30.0 })
        {
            runPauseCase (silSec, true);
            runPauseCase (silSec, false);
        }
    }

    void testNeuralVadArticulatedHornAntiStrobe()
    {
        // Articulated 2-6 Hz vibrato horn/sax bursts pass spectral speech-band
        // energy and amplitude modulation in legacy detectors; confirm the
        // full SpectralFlatness + NeuralVad + AgcLoop pipeline refuses to
        // strobe dialogSectionActive or elevate Voice Bias.
        mkc::dsp::SpectralFlatness flat;
        mkc::dsp::AgcLoop agc;
        flat.prepare (kSampleRate);
        agc.prepare (kSampleRate, 2);

        auto p = defaultAgcParams();
        p.targetLufs = -14.0f;
        p.dialogBias = 7.0f;
        p.gateLufs   = -55.0f;
        agc.setParams (p);

        juce::AudioBuffer<float> buf (2, kBlockSize);
        const int totalBlocks = (int) (18.0 * kSampleRate / kBlockSize);
        static constexpr double kMelody[6] { 220.0, 246.94, 293.66, 329.63, 392.0, 349.23 };

        float maxBiasDb = 0.0f;
        bool sawDialogSection = false;
        int gatedCount = 0;
        std::int64_t sIdx = 0;
        double hornPhi = 0.0;
        double envPhi  = 0.0;

        for (int b = 0; b < totalBlocks; ++b)
        {
            const float rate = ((b / 100) % 3 == 0) ? 2.5f : (((b / 100) % 3 == 1) ? 4.2f : 5.8f);
            for (int n = 0; n < kBlockSize; ++n)
            {
                const double t = (double) (sIdx + n) / kSampleRate;
                const int phrase = ((int) (t / 0.55)) % 6;
                const double vib = 1.0 + 0.015 * std::sin (2.0 * kPi * 5.4 * t);
                const double f0  = kMelody[phrase] * vib;
                hornPhi += 2.0 * kPi * f0 / kSampleRate;
                if (hornPhi > 2.0 * kPi)
                    hornPhi -= 2.0 * kPi;
                envPhi += kPi * (double) rate / kSampleRate;
                if (envPhi > kPi)
                    envPhi -= kPi;
                const float env = 0.15f + 0.85f * (float) std::sin (envPhi);
                const float h = (float) (
                    0.50 * std::sin (hornPhi)
                  + 0.32 * std::sin (2.0 * hornPhi)
                  + 0.22 * std::sin (3.0 * hornPhi)
                  + 0.14 * std::sin (4.0 * hornPhi)
                  + 0.08 * std::sin (5.0 * hornPhi));
                const float g = dbToGain (-18.0f) * env;
                buf.setSample (0, n, g * h);
                buf.setSample (1, n, g * 0.72f * h);
            }
            float* io[2] = { buf.getWritePointer (0), buf.getWritePointer (1) };
            flat.process (io, kBlockSize, 2);
            agc.setSpectralFlatness (flat.getFlatness(), flat.getContrast());
            agc.setNeuralVoiceProbs (flat.getNeuralProbs());
            agc.process (io, kBlockSize);
            sIdx += kBlockSize;

            const auto diag = agc.getDiagnostics();
            maxBiasDb = std::max (maxBiasDb, agc.getLastBiasDb());
            sawDialogSection = sawDialogSection || diag.dialogSectionActive;
            if (diag.gateActive)
                ++gatedCount;
        }

        CHECK_LT ((double) gatedCount / (double) totalBlocks, 0.25);
        CHECK (! sawDialogSection);
        CHECK_LT (maxBiasDb, 0.75f);
    }

    void testNeuralVadValidFalseFallbackMidStream()
    {
        // Toggling setNeuralVoiceProbs(..., false) mid-stream returns cleanly
        // to the legacy scalar law and ignores any supplied p_speech values.
        mkc::dsp::AgcLoop agcTest, agcScalar;
        agcTest.prepare (kSampleRate, 2);
        agcScalar.prepare (kSampleRate, 2);

        auto p = defaultAgcParams();
        p.targetLufs = -14.0f;
        p.dialogBias = 5.0f;
        p.gateLufs   = -55.0f;
        agcTest.setParams (p);
        agcScalar.setParams (p);

        juce::AudioBuffer<float> bufTest (2, kBlockSize), bufScalar (2, kBlockSize);
        double speechPhase = 0.0, sinePhase = 0.0;

        auto pushBoth = [&] (bool speech, bool sendNeural, float pSp)
        {
            if (speech)
            {
                double spCopy = speechPhase;
                fillSpeechLike (bufTest, speechPhase, dbToGain (-18.0f));
                fillSpeechLike (bufScalar, spCopy, dbToGain (-18.0f));
                agcTest.setSpectralFlatness (0.15f, 0.03f);
                agcScalar.setSpectralFlatness (0.15f, 0.03f);
            }
            else
            {
                double snCopy = sinePhase;
                fillSine (bufTest, sinePhase, 440.0, dbToGain (-18.0f));
                fillSine (bufScalar, snCopy, 440.0, dbToGain (-18.0f));
                agcTest.setSpectralFlatness (0.01f, 0.002f);
                agcScalar.setSpectralFlatness (0.01f, 0.002f);
            }
            agcTest.setNeuralVoiceProbs (pSp, 0.01f, 0.01f, sendNeural);
            processAgcBlock (agcTest, bufTest);
            processAgcBlock (agcScalar, bufScalar);
        };

        // Warm both instances on clear speech with neural probs active on agcTest.
        const int warmBlocks = (int) (6.0 * kSampleRate / kBlockSize);
        for (int b = 0; b < warmBlocks; ++b)
            pushBoth (true, true, 0.96f);
        CHECK (agcTest.getDiagnostics().dialogSectionActive);
        CHECK_GT (agcTest.getLastBiasDb(), 4.0f);

        // Toggle valid=false mid-stream even while passing p_speech = 0.99f:
        // sustained low-mod tone must trigger legacy scalar release and exit
        // dialogSectionActive identically to pure scalar agcScalar.
        const int exitBlocks = (int) (24.0 * kSampleRate / kBlockSize);
        for (int b = 0; b < exitBlocks; ++b)
            pushBoth (false, false, 0.99f);

        CHECK (! agcTest.getDiagnostics().dialogSectionActive);
        CHECK_LT (agcTest.getLastBiasDb(), 0.25f);
        CHECK_LT (std::abs (agcTest.getLastBiasDb() - agcScalar.getLastBiasDb()), 0.05f);

        // With valid=false preserved, sustained tonal signal with bogus p_speech=0.99
        // must never re-engage dialogSectionActive.
        for (int b = 0; b < warmBlocks; ++b)
            pushBoth (false, false, 0.99f);
        CHECK (! agcTest.getDiagnostics().dialogSectionActive);
        CHECK_LT (agcTest.getLastBiasDb(), 0.10f);
    }

    void testNeuralVadUltrasonicFallbackAt384kHz()
    {
        // At 352.8 / 384 kHz, SpectralFlatness caps FFT at 2^13 (halving hopSec
        // to ~10.7 ms); NeuralVad must disable inference (valid == false) while
        // AgcLoop seamlessly runs via scalar fallback.
        for (const double sr : { 352800.0, 384000.0 })
        {
            mkc::dsp::NeuralVad vad;
            vad.prepare (sr, 8192);
            CHECK (! vad.isRateSupported());
            std::vector<float> dummyPow (4097, 1.0f);
            const auto out = vad.processFrame (dummyPow.data(), (int) dummyPow.size(),
                                               1.0f, 0.15f, 0.03f, true, true);
            CHECK (! out.valid);
            CHECK (juce::exactlyEqual (out.speech, 0.0f));
            CHECK (juce::exactlyEqual (out.singing, 0.0f));
            CHECK (juce::exactlyEqual (out.applause, 0.0f));
        }

        // End-to-end 384 kHz SpectralFlatness + AgcLoop speech engage via scalar path.
        constexpr double kSr384 = 384000.0;
        mkc::dsp::SpectralFlatness flat;
        mkc::dsp::AgcLoop agc;
        flat.prepare (kSr384);
        agc.prepare (kSr384, 2);
        auto p = defaultAgcParams();
        p.targetLufs = -14.0f;
        p.dialogBias = 5.0f;
        p.gateLufs   = -55.0f;
        agc.setParams (p);

        const int block384 = 4096;
        juce::AudioBuffer<float> buf (2, block384);
        const int nBlocks = (int) (8.0 * kSr384 / block384);
        std::int64_t sIdx = 0;
        for (int b = 0; b < nBlocks; ++b)
        {
            for (int n = 0; n < block384; ++n)
            {
                const double t = (double) (sIdx + n) / kSr384;
                const float x = dbToGain (-18.0f) * naturalSpeechSampleAtTime (t);
                buf.setSample (0, n, x);
                buf.setSample (1, n, x);
            }
            float* io[2] = { buf.getWritePointer (0), buf.getWritePointer (1) };
            flat.process (io, block384, 2);
            const auto np = flat.getNeuralProbs();
            CHECK (! np.valid);
            agc.setSpectralFlatness (flat.getFlatness(), flat.getContrast());
            agc.setNeuralVoiceProbs (np);
            agc.process (io, block384);
            sIdx += block384;
        }
        CHECK (agc.getDiagnostics().dialogSectionActive);
        CHECK_GT (agc.getLastBiasDb(), 4.0f);
    }

    void testNeuralVadNanDefenseAndPrayerPauseProtection()
    {
        // Part A: NaN/Inf inputs passed to NeuralVad::processFrame() must never
        // propagate NaNs into probabilities or poison subsequent inference.
        {
            mkc::dsp::NeuralVad vadClean, vadNan;
            vadClean.prepare (kSampleRate, 2048);
            vadNan.prepare (kSampleRate, 2048);

            const float nanVal = std::numeric_limits<float>::quiet_NaN();
            const float infVal = std::numeric_limits<float>::infinity();
            std::vector<float> validBins ((size_t) (vadClean.getMaxMelBin() + 1), 1.0e-4f);
            std::vector<float> badBins = validBins;
            badBins[10] = nanVal;
            badBins[25] = infVal;
            badBins[40] = -infVal;

            for (int h = 0; h < 6; ++h)
            {
                const bool re = (h == 0);
                vadClean.processFrame (validBins.data(), (int) validBins.size(), 1.0f, 0.15f, 0.03f, true, re);
                vadNan.processFrame   (validBins.data(), (int) validBins.size(), 1.0f, 0.15f, 0.03f, true, re);
            }

            // Inject corrupted frames (power NaN/Inf and scalar feature NaN/Inf).
            for (int h = 0; h < 4; ++h)
            {
                const auto p = vadNan.processFrame (badBins.data(), (int) badBins.size(),
                                                    nanVal, infVal, -infVal, true, false);
                CHECK (p.valid);
                CHECK (std::isfinite (p.speech) && p.speech >= 0.0f && p.speech <= 1.0f);
                CHECK (std::isfinite (p.singing) && p.singing >= 0.0f && p.singing <= 1.0f);
                CHECK (std::isfinite (p.applause) && p.applause >= 0.0f && p.applause <= 1.0f);
            }

            // Subsequent clean frames past the 2 s receptive field converge identically.
            mkc::dsp::NeuralVad::Probs pClean {}, pRecovered {};
            for (int h = 0; h < 120; ++h)
            {
                pClean     = vadClean.processFrame (validBins.data(), (int) validBins.size(), 1.0f, 0.15f, 0.03f, true, false);
                pRecovered = vadNan.processFrame   (validBins.data(), (int) validBins.size(), 1.0f, 0.15f, 0.03f, true, false);
            }
            CHECK (std::isfinite (pRecovered.speech));
            CHECK_LT (std::abs (pRecovered.speech - pClean.speech), 1.0e-4f);
        }

        // Part B: Sub-2.2 s gated breath pause during live prayer followed by
        // pad-only breath hole (harmGate open, nnSinging low) must not trigger
        // fastNonSpeechRel or 0.75 s instrumentOnset drop.
        {
            mkc::dsp::AgcLoop agc;
            agc.prepare (kSampleRate, 2);
            auto p = defaultAgcParams();
            p.targetLufs = -14.0f;
            p.dialogBias = 5.0f;
            p.gateLufs   = -45.0f;
            agc.setParams (p);

            juce::AudioBuffer<float> buf (2, kBlockSize);
            double speechPhase = 0.0, padPhase = 0.0;

            const int talkBlocks = (int) (8.0 * kSampleRate / kBlockSize);
            for (int b = 0; b < talkBlocks; ++b)
            {
                fillSpeechLike (buf, speechPhase, dbToGain (-20.0f));
                agc.setSpectralFlatness (0.15f, 0.03f);
                agc.setNeuralVoiceProbs (0.95f, 0.04f, 0.01f, true);
                processAgcBlock (agc, buf);
            }
            CHECK (agc.getDiagnostics().dialogSectionActive);
            CHECK_GT (agc.getLastBiasDb(), 4.5f);

            // 1.5 s (< 2.2 s delay) quiet gated breath pause: nnSpeechSlowEnv stays latched.
            const int quietBlocks = (int) (1.5 * kSampleRate / kBlockSize);
            for (int b = 0; b < quietBlocks; ++b)
            {
                buf.clear();
                agc.setSpectralFlatness (0.15f, 0.03f);
                agc.setNeuralVoiceProbs (0.0f, 0.0f, 0.0f, true);
                processAgcBlock (agc, buf);
            }
            CHECK (agc.getDiagnostics().gateActive);
            CHECK (agc.getDiagnostics().dialogSectionActive);
            CHECK_GT (agc.getLastBiasDb(), 4.5f);

            // Brief 1.2 s above-floor (-28 LUFS > -33 kPostSpeechBandOnsetLufs) pad/room
            // breath gap where harmGate remains open (>= 0.45) and nnSingingEnv is low (< 0.35):
            // instrumentOnset (0.75 s exit) must NOT dump dialogSectionActive.
            const int padHoleBlocks = (int) (1.2 * kSampleRate / kBlockSize);
            for (int b = 0; b < padHoleBlocks; ++b)
            {
                fillSine (buf, padPhase, 660.0, dbToGain (-28.0f));
                agc.setSpectralFlatness (0.15f, 0.03f);
                agc.setNeuralVoiceProbs (0.10f, 0.05f, 0.01f, true);
                processAgcBlock (agc, buf);
            }
            CHECK (agc.getDiagnostics().dialogSectionActive);
            CHECK_GT (agc.getLastBiasDb(), 3.0f);
        }
    }

    void testRealtimeProcessBlockZeroAllocations()
    {
        // Sanity-check the trap itself first so a linker/visibility quirk can
        // never let this test pass vacuously.
        {
            ScopedRealtimeAllocationTrap trap;
            auto probe = std::make_unique<int> (42);
            (void) probe;
            CHECK_GT ((double) gRealtimeAllocationCount.load (std::memory_order_relaxed), 0.0);
        }

        for (const int mode : { 0, 1 })
        {
            LivestreamLevelerProcessor processor;
            processor.setLicensedForTest (true);
            processor.setRateAndBufferSizeDetails (kSampleRate, 256);
            CHECK (setProcessorParameter (processor, "limiterMode", (float) mode));
            processor.prepareToPlay (kSampleRate, 256);

            juce::MidiBuffer midi;
            juce::AudioBuffer<float> buf64  (2, 64);
            juce::AudioBuffer<float> buf256 (2, 256);
            juce::AudioBuffer<float> buf512 (2, 512);   // oversized vs prepare(256) → chunked path
            double phase = 0.0;

            fillSpeechLike (buf64,  phase, dbToGain (-18.0f));
            fillSpeechLike (buf256, phase, dbToGain (-16.0f));
            fillSine       (buf512, phase, 997.0, 0.7f);

            auto* pInTrim    = processor.findParameter ("inTrim");
            auto* pTarget    = processor.findParameter ("target");
            auto* pVoiceBias = processor.findParameter ("voiceBias");
            auto* pSpeed     = processor.findParameter ("speed");
            auto* pBypass    = processor.findParameter ("bypass");
            CHECK (pInTrim != nullptr && pTarget != nullptr && pVoiceBias != nullptr
                   && pSpeed != nullptr && pBypass != nullptr);

            {
                ScopedRealtimeAllocationTrap trap;

                for (int step = 0; step < 64; ++step)
                {
                    // Sweep parameters on the audio thread as an automation lane would.
                    if (pInTrim != nullptr)
                        pInTrim->setValue (0.25f + 0.5f * ((step & 1) ? 1.0f : 0.0f));
                    if (pTarget != nullptr)
                        pTarget->setValue (0.3f + 0.4f * ((step & 2) ? 1.0f : 0.0f));
                    if (pVoiceBias != nullptr)
                        pVoiceBias->setValue ((step & 4) ? 0.8f : 0.1f);
                    if (pSpeed != nullptr)
                        pSpeed->setValue (0.1f * (float) (step % 10));
                    if (pBypass != nullptr)
                        pBypass->setValue ((step % 8 == 7) ? 1.0f : 0.0f);

                    if (step == 32)
                        processor.resetIntegratedLoudness();

                    if (step == 40)
                    {
                        // Simulate mid-stream trial expiry → passthrough crossfade → re-activation.
                        processor.setLicensedForTest (false);
                        processor.forceDemoExpiredForTest();
                    }
                    if (step == 48)
                        processor.setLicensedForTest (true);

                    if ((step % 5) == 0)
                        processor.processBlockBypassed (buf64, midi);
                    else if ((step % 7) == 0)
                        processor.processBlock (buf512, midi);
                    else
                        processor.processBlock (buf256, midi);
                }

                CHECK (gRealtimeAllocationCount.load (std::memory_order_relaxed) == 0);
            }

            CHECK (allSamplesFinite (buf64));
            CHECK (allSamplesFinite (buf256));
            CHECK (allSamplesFinite (buf512));
        }
    }

    void testConcurrentHostCueRecallAndAudioProcessing()
    {
        // Live hosts (LiveProfessor, SuperRack Performer, Gig Performer) fire
        // cue/snapshot changes via setStateInformation + parameter changes +
        // getStateInformation while the real-time audio callback runs at 64
        // samples on a separate high-priority thread.
        LivestreamLevelerProcessor processor;
        processor.setLicensedForTest (true);
        processor.setRateAndBufferSizeDetails (kSampleRate, 64);
        processor.prepareToPlay (kSampleRate, 64);

        // Pre-build 4 distinct snapshot blobs representing live show cues.
        std::array<juce::MemoryBlock, 4> cueStates;
        const float cueTargets[4]  { -14.0f, -18.0f, -12.0f, -20.0f };
        const float cueTrims[4]    {   0.0f,   6.0f,  -4.0f,   9.0f };
        const float cueBiases[4]   {   7.0f,   3.0f,   0.0f,   9.0f };
        const float cueSpeeds[4]   {   5.0f,   8.0f,   2.0f,  10.0f };

        for (int i = 0; i < 4; ++i)
        {
            CHECK (setProcessorParameter (processor, "target",    cueTargets[i]));
            CHECK (setProcessorParameter (processor, "inTrim",    cueTrims[i]));
            CHECK (setProcessorParameter (processor, "voiceBias", cueBiases[i]));
            CHECK (setProcessorParameter (processor, "speed",     cueSpeeds[i]));
            processor.getStateInformation (cueStates[(size_t) i]);
            CHECK_GT ((double) cueStates[(size_t) i].getSize(), 0.0);
        }

        std::atomic<bool> stopAudio { false };
        std::atomic<bool> nonFiniteSampleSeen { false };
        std::atomic<bool> peakOverflowSeen { false };
        std::atomic<std::size_t> audioAllocations { 0 };
        std::atomic<int> blocksProcessed { 0 };

        std::thread audioThread ([&]
        {
            juce::MidiBuffer midi;
            juce::AudioBuffer<float> buffer (2, 64);
            double phase = 0.0;

            ScopedRealtimeAllocationTrap trap;

            while (! stopAudio.load (std::memory_order_relaxed)
                   || blocksProcessed.load (std::memory_order_relaxed) < 1000)
            {
                const int b = blocksProcessed.load (std::memory_order_relaxed);
                if ((b & 1) == 0)
                    fillSpeechLike (buffer, phase, dbToGain (-18.0f));
                else
                    fillSine (buffer, phase, 440.0, 0.5f);

                if ((b % 11) == 0)
                    processor.processBlockBypassed (buffer, midi);
                else
                    processor.processBlock (buffer, midi);

                if (! allSamplesFinite (buffer))
                    nonFiniteSampleSeen.store (true, std::memory_order_relaxed);
                if (maxAbsSample (buffer) > 16.0f)
                    peakOverflowSeen.store (true, std::memory_order_relaxed);

                blocksProcessed.fetch_add (1, std::memory_order_relaxed);
            }

            audioAllocations.store (
                gRealtimeAllocationCount.load (std::memory_order_relaxed),
                std::memory_order_relaxed);
        });

        // Host control thread: fire 250 rapid snapshot recalls, parameter
        // gestures, meter polls, and state saves while audio is running.
        for (int cue = 0; cue < 250; ++cue)
        {
            const auto& blob = cueStates[(size_t) (cue & 3)];
            processor.setStateInformation (blob.getData(), (int) blob.getSize());

            mkc::applyFactoryPreset (processor, cue & 1);

            if ((cue % 5) == 0)
            {
                juce::MemoryBlock saved;
                processor.getStateInformation (saved);
                CHECK_GT ((double) saved.getSize(), 0.0);
            }

            if ((cue % 15) == 0)
                processor.resetIntegratedLoudness();

            // Poll all UI/OSC meter atomics concurrently with audio writes.
            const float m  = processor.getMomentaryLufs();
            const float s  = processor.getShortTermLufs();
            const float in = processor.getInputShortTermLufs();
            const float il = processor.getIntegratedLufs();
            const float gr = processor.getLevelerGrDb();
            const float vb = processor.getDialogBiasDb();
            const float lm = processor.getLimiterGrDb();
            const float pk = processor.getOutputPeakDb();
            if (! (std::isfinite (m) && std::isfinite (s) && std::isfinite (in)
                   && std::isfinite (il) && std::isfinite (gr) && std::isfinite (vb)
                   && std::isfinite (lm) && std::isfinite (pk)))
            {
                nonFiniteSampleSeen.store (true, std::memory_order_relaxed);
            }
        }

        stopAudio.store (true, std::memory_order_relaxed);
        audioThread.join();

        CHECK (! nonFiniteSampleSeen.load (std::memory_order_relaxed));
        CHECK (! peakOverflowSeen.load (std::memory_order_relaxed));
        CHECK (audioAllocations.load (std::memory_order_relaxed) == 0);
        CHECK_GT ((double) blocksProcessed.load (std::memory_order_relaxed), 500.0);
    }

    void testDenormalSilenceTailDoesNotSpikeCpu()
    {
        // Classic live-show failure on x86_64 and ARM: hot audio charges up
        // the K-weighting biquads, AGC 8-band detector bank, and VariComp/Sat
        // IIR states; then the console mutes the feed (0.0f digital silence).
        // Without FTZ/DAZ (ScopedNoDenormals) and clean state decay, filter
        // states ring down into subnormals (~1e-38) and CPU usage spikes 5-20x.
        LivestreamLevelerProcessor processor;
        processor.setLicensedForTest (true);
        processor.setRateAndBufferSizeDetails (kSampleRate, 256);
        processor.prepareToPlay (kSampleRate, 256);

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buffer (2, 256);
        double phase = 0.0;

        // 1) Charge all detectors/filters with 5 seconds of hot speech + music.
        const int activeBlocks = (int) (kSampleRate * 5.0 / 256.0);
        const auto activeStart = std::chrono::steady_clock::now();
        for (int b = 0; b < activeBlocks; ++b)
        {
            fillSpeechLike (buffer, phase, dbToGain (-12.0f));
            processor.processBlock (buffer, midi);
        }
        const double activeSec = std::chrono::duration<double> (
            std::chrono::steady_clock::now() - activeStart).count();

        // 2) Feed 20 seconds of pure digital zero (0.0f) + tiny 1e-30 impulses
        // that cross straight through the subnormal range as filters decay.
        const int silentBlocks = (int) (kSampleRate * 20.0 / 256.0);
        const auto silentStart = std::chrono::steady_clock::now();
        for (int b = 0; b < silentBlocks; ++b)
        {
            buffer.clear();
            if ((b % 100) == 0)
            {
                buffer.setSample (0, 0, 1.0e-20f);
                buffer.setSample (1, 0, -1.0e-20f);
            }
            processor.processBlock (buffer, midi);
        }
        const double silentSec = std::chrono::duration<double> (
            std::chrono::steady_clock::now() - silentStart).count();

        CHECK (allSamplesFinite (buffer));
        const double activePerBlockUs = (activeSec * 1.0e6) / (double) activeBlocks;
        const double silentPerBlockUs = (silentSec * 1.0e6) / (double) silentBlocks;

        // Per-block time during silence decay must never explode relative to
        // active audio (allow 3x slack for CI runner jitter; a real denormal
        // stall is 8-30x slower and exceeds realtime budget).
        CHECK_LT (silentPerBlockUs, std::max (activePerBlockUs * 3.0, 250.0));
        // Must also stay well below the 5.33 ms real-time budget of a 256-sample block @ 48 kHz.
        CHECK_LT (silentPerBlockUs, 1500.0);
    }

    void testStandaloneDeviceLockStateMachine()
    {
        using Setup  = juce::AudioDeviceManager::AudioDeviceSetup;
        using Action = StandaloneDeviceLock::Action;
        using State  = StandaloneDeviceLock::State;

        auto makeMask = [] (std::initializer_list<int> channels)
        {
            juce::BigInteger mask;
            for (int c : channels)
                mask.setBit (c);
            return mask;
        };

        Setup dm7;
        dm7.inputDeviceName  = "Yamaha DM7 USB";
        dm7.outputDeviceName = "Yamaha DM7 USB";
        dm7.inputChannels    = makeMask ({ 14, 15 });   // console broadcast bus pair 15/16
        dm7.outputChannels   = makeMask ({ 14, 15 });
        dm7.sampleRate       = 48000.0;
        dm7.bufferSize       = 256;

        juce::StringArray withDm7    { "MacBook Pro Microphone", "Yamaha DM7 USB", "Dante Virtual Soundcard" };
        juce::StringArray withoutDm7 { "MacBook Pro Microphone", "Dante Virtual Soundcard" };
        juce::StringArray outsDm7    { "MacBook Pro Speakers",   "Yamaha DM7 USB", "Dante Virtual Soundcard" };
        juce::StringArray outsNoDm7  { "MacBook Pro Speakers",   "Dante Virtual Soundcard" };

        State state;
        state.pinned = dm7;
        Setup restoreTarget;

        // 1) Normal operation on pinned device + channels, even if device rate reconfigured to 96k → HOLD.
        Setup dm7At96k = dm7;
        dm7At96k.sampleRate = 96000.0;
        CHECK (StandaloneDeviceLock::evaluateChange (
                   state, dm7At96k, true, withDm7, outsDm7, false, restoreTarget) == Action::Hold);
        CHECK (! state.removed);
        CHECK (state.pinned.sampleRate == 96000.0);

        // 2) Same device still open, but channels collapsed to default 1/2 after USB hiccup → RESTORE pair 15/16.
        Setup dm7Collapsed = dm7At96k;
        dm7Collapsed.inputChannels  = makeMask ({ 0, 1 });
        dm7Collapsed.outputChannels = makeMask ({ 0, 1 });
        CHECK (StandaloneDeviceLock::evaluateChange (
                   state, dm7Collapsed, true, withDm7, outsDm7, false, restoreTarget) == Action::Restore);
        CHECK (! state.removed);
        CHECK (restoreTarget.inputChannels == makeMask ({ 14, 15 }));
        CHECK (restoreTarget.outputChannels == makeMask ({ 14, 15 }));
        CHECK (! restoreTarget.useDefaultInputChannels);
        CHECK (! restoreTarget.useDefaultOutputChannels);
        CHECK (state.restoreAttempts == 1);

        // 3) Pinned device vanishes and macOS falls back to MacBook Pro Mic/Speakers → REMOVED (hold silent!).
        Setup macFallback;
        macFallback.inputDeviceName  = "MacBook Pro Microphone";
        macFallback.outputDeviceName = "MacBook Pro Speakers";
        macFallback.inputChannels    = makeMask ({ 0 });
        macFallback.outputChannels   = makeMask ({ 0, 1 });
        macFallback.sampleRate       = 48000.0;
        macFallback.bufferSize       = 512;
        CHECK (StandaloneDeviceLock::evaluateChange (
                   state, macFallback, true, withoutDm7, outsNoDm7, false, restoreTarget) == Action::Removed);
        CHECK (state.removed);

        // 4) DM7 returns to the device list → RESTORE immediately, then HOLD once open.
        CHECK (StandaloneDeviceLock::evaluateChange (
                   state, macFallback, false, withDm7, outsDm7, false, restoreTarget) == Action::Restore);
        CHECK (restoreTarget.inputDeviceName == "Yamaha DM7 USB");
        CHECK (restoreTarget.inputChannels == makeMask ({ 14, 15 }));

        CHECK (StandaloneDeviceLock::evaluateChange (
                   state, dm7At96k, true, withDm7, outsDm7, false, restoreTarget) == Action::Hold);
        CHECK (! state.removed);
        CHECK (state.restoreAttempts == 0);

        // 5) Hog-mode / driver wedge: DM7 is in the list, but opening it fails repeatedly.
        //    After 5 self-initiated restore attempts with no list change, give up and go REMOVED.
        for (int attempt = 1; attempt <= 5; ++attempt)
        {
            CHECK (StandaloneDeviceLock::evaluateChange (
                       state, macFallback, true, withDm7, outsDm7, false, restoreTarget) == Action::Restore);
            CHECK (state.restoreAttempts == attempt);
        }
        CHECK (StandaloneDeviceLock::evaluateChange (
                   state, macFallback, true, withDm7, outsDm7, false, restoreTarget) == Action::Removed);
        CHECK (state.removed);

        // 6) Operator explicitly switches to Dante Virtual Soundcard in Audio Settings → ADOPT new pin.
        Setup dante;
        dante.inputDeviceName  = "Dante Virtual Soundcard";
        dante.outputDeviceName = "Dante Virtual Soundcard";
        dante.inputChannels    = makeMask ({ 2, 3 });
        dante.outputChannels   = makeMask ({ 2, 3 });
        dante.sampleRate       = 48000.0;
        dante.bufferSize       = 128;
        CHECK (StandaloneDeviceLock::evaluateChange (
                   state, dante, true, withDm7, outsDm7, true, restoreTarget) == Action::Adopt);
        CHECK (! state.removed);
        CHECK (state.pinned.inputDeviceName == "Dante Virtual Soundcard");
        CHECK (state.pinned.inputChannels == makeMask ({ 2, 3 }));

        // 7) Wildcard "System Default" pin (empty device names) follows OS default changes as HOLD.
        State defaultPinState;
        defaultPinState.pinned = Setup{};
        CHECK (StandaloneDeviceLock::evaluateChange (
                   defaultPinState, macFallback, true, withDm7, outsDm7, false, restoreTarget) == Action::Hold);
        CHECK (! defaultPinState.removed);

        // 8) Operator switches to an empty driver type (e.g. ASIO with 0 drivers installed):
        //    ADOPT clears removed, and subsequent notifications (e.g. MIDI hotplug) stay HOLD
        //    instead of running bogus restore loops and flashing a false REMOVED banner.
        State emptyDriverState = state;
        Setup emptySetup;
        juce::StringArray noDevices;
        CHECK (StandaloneDeviceLock::evaluateChange (
                   emptyDriverState, emptySetup, false, noDevices, noDevices, true, restoreTarget) == Action::Adopt);
        CHECK (! emptyDriverState.removed);
        for (int n = 0; n < 8; ++n)
        {
            CHECK (StandaloneDeviceLock::evaluateChange (
                       emptyDriverState, emptySetup, false, noDevices, noDevices, false, restoreTarget) == Action::Hold);
            CHECK (! emptyDriverState.removed);
            CHECK (emptyDriverState.restoreAttempts == 0);
        }

        // 9) Reset Device while in REMOVED state (no operatorIntentConsumed):
        //    - successful reopen on pinned device (even with a new Control Panel buffer size) -> HOLD, clears removed.
        //    - failed reopen -> stays REMOVED without adopting an automatic fallback afterward.
        State removedState;
        removedState.pinned = dante;
        removedState.removed = true;
        removedState.restoreAttempts = 5;
        Setup danteNewBuffer = dante;
        danteNewBuffer.bufferSize = 512;
        CHECK (StandaloneDeviceLock::evaluateChange (
                   removedState, danteNewBuffer, true, withDm7, outsDm7, false, restoreTarget) == Action::Hold);
        CHECK (! removedState.removed);
        CHECK (removedState.pinned.bufferSize == 512);

        // Failed reopen on closed device does not arm operator intent: a subsequent OS fallback is blocked.
        State failedResetState;
        failedResetState.pinned = dante;
        failedResetState.removed = true;
        failedResetState.restoreAttempts = 5;
        failedResetState.lastList = withDm7.joinIntoString ("\n") + "\x1f" + outsDm7.joinIntoString ("\n");
        failedResetState.selfInitiated = true;
        CHECK (StandaloneDeviceLock::evaluateChange (
                   failedResetState, macFallback, true, withDm7, outsDm7, false, restoreTarget) == Action::Removed);
        CHECK (failedResetState.removed);
        CHECK (failedResetState.pinned.inputDeviceName == "Dante Virtual Soundcard");
    }
}

int main()
{
    testTrialStateHelpers();
    testProcessorTrialStartsFreshAndForceExpiryWorks();
    testProcessorActiveStartupRespectsCeiling();
    testLegacyLicenseRoundTrip();
    testMachineIdHelpers();
    testDeactivationMachineIdResolveFailsClosed();
    testActivationResponseParsing();
    testKWeightingProducesFiniteOutput();
    testKWeightingRejectsInvalidSamples();
    testLoudnessMeterSanity();
    testLoudnessMeterResetClearsWindow();
    testTruePeakLimiterCeiling();
    testTruePeakLimiterTortureInputs();
    testTruePeakLimiterCeilingHoldsAtSmallBlocks();
    testTruePeakLimiterSlicesOversizeBlocks();
    testTruePeakLimiterReconfiguresLookahead();
    testTruePeakLimiterHoldsTruePeakCeiling();
    testTruePeakLimiterLookaheadChangeDoesNotReallocate();
    testZeroLatencyLimiterClampsSamplePeakAtZeroDelay();
    testZeroLatencyLimiterStereoLinksAndReleases();
    testZeroLatencyLimiterIsBlockSizeInvariant();
    testZeroLatencyLimiterDoesNotAllocateInProcess();
    testZeroLatencyLimiterSanitizesHostileInput();
    testZeroLatencyLimiterInterSampleOvershootCharacterization();
    testAgcGeneratedGainDirection();
    testAgcApplauseHoldsDialogScore();
    testAgcLavClapTrainDoesNotDragGainRide();
    testAgcKickSnareGrooveDoesNotActLikeApplause();
    testAgcSparseDrumImpulsesDoNotGetLifted();
    testAgcDenseMusicBelowTargetGetsUsefulLift();
    testAgcNearMusicErrorGetsLessPullThanFar();
    testAgcSpokenSitFollowsRecentMusicLevel();
    testAgcHotMusicBiasCompensationSettlesBackToKnob();
    testAgcMusicAnchorHandoffAndDecay();
    testAgcOrchestralMidBandEnsembleDoesNotEngageVoiceOffset();
    testAgcSungVerseGetsLessBoostThanSpeech();
    testAgcDialogToWalkOnWithNatsReleasesSection();
    testAgcDialogToQuietPianoIntroReleasesSection();
    testAgcQuietPauseAfterDialogKeepsSection();
    testAgcApplauseToWalkOnWithNatsReleasesSection();
    testAgcWalkOnToBoardDialogWithNatsEngagesSection();
    testAgcPresenterVideoRollPresenterRoundTrip();
    testAgcNoiseFloorDoesNotCrawlUp();
    testAgcSlowLufsAccumulatorsHoldDoublePrecision();
    testSpectralFlatnessAntiPhaseStillSeesTone();
    testNeuralVadPythonParityAndTrimInvariance();
    testNeuralVadSampleRateParity();
    testNeuralVadSilencePauseFreeze();
    testNeuralVadArticulatedHornAntiStrobe();
    testNeuralVadValidFalseFallbackMidStream();
    testNeuralVadUltrasonicFallbackAt384kHz();
    testNeuralVadNanDefenseAndPrayerPauseProtection();
    testAgcSectionGapFreezesGainRide();
    testAgcSectionGapFreezeStillAllowsCuts();
    testAgcMixedModeLeftoverBoostComesDownAfterClaps();
    testAgcIsolatedClapThenTalkStillCuts();
    testAgcSectionDoesNotSuckUpWhileScoreFalls();
    testAgcSpokenIntensityDropCatchesUp();
    testAgcSpokenRideNeverSlowerThanOperatorSpeed();
    testAgcSpokenRideSurvivesSilentPause();
    testAgcModulationIndexSurvivesSilentPause();
    testAgcGainTrajectoryIsSampleRateInvariant();
    testAgcBandBankRejectsUltrasonicAliases();
    testAgcSpokenRideEasesOffRatherThanStepping();
    testAgcPartialSungWeightSnapsOffSpokenRide();
    testAgcSpokenWordHolesDoNotGate();
    testAgcQuietDialogGapsStillClimb();
    testAgcDialogBiasZeroLeavesNoTail();
    testAgcDialogBiasIsDecisiveOnConfidentSpeech();
    testAgcGateAndCollapseFreezeGainRide();
    testAgcSpectralCollapseExitsOnSpeechBandContent();
    testAgcSectionExpiresAfterLongGatedSilence();
    testAgcMidStreamRePrepareResetsStateAndContinues();
    testVariCompAndSatGeneratedSafety();
    testVariCompOffClearsStaleState();
    testVariCompAndSatRejectUnsafeSamples();
    testStereoStateDspIgnoresExtraPreparedChannels();
    testMalformedDspParamsStayFinite();
    testDspRawPointerProcessorsIgnoreInvalidIo();
    testAgcRejectsUnsafeSamples();
    testSpectralFlatnessRejectsUnsafeSamples();
    testDspPrepareHandlesHostileHostInputs();
    testDspHandlesVariableBlockSizes();
    testProcessorHandlesHostileBlocks();
    testProcessorAcceptsMonoLayout();
    testProcessorGeneratedShowTorture();
    testProcessorActivationAfterDemoExpiryResetsChain();
    testProcessorHandlesHostilePrepareBlockSizes();
    testProcessorReleaseClearsRuntimeReadouts();
    testProcessorReportsLatencyPerLimiterMode();
    testProcessorLimiterModeSwitchesCleanlyAfterPrepare();
    testProcessorBypassedOutputIsInputAtZeroLatency();
    testProcessorLimiterModeStateMigration();
    testProcessorRampsTrimJumps();
    testProcessorRejectsMalformedState();
    testProcessorClampsRestoredParameterState();
    testProcessorRestoresStateContainingRetiredParameter();
    testProcessorMidStreamRateAndLayoutChangesAndCrossRateState();
    testFactoryPresetsApplyExpectedValues();
    testOscBridgeInboundAndOutbound();
    testUserPresetSaveLoadRoundtrip();
    testUserPresetRejectsCorruptFiles();
    testStateNestingScanSkipsQuotedTagEnds();
    testLoudnessMeterWrapIsO1AndDriftFree();
    testProcessorLimitsWhenHostSendsFewerChannelsThanPrepared();
    testProcessorImpulseLandsAtReportedLatency();
    testUserPresetNamesAreSanitizedToThePresetFolder();
    testUserPresetUniqueDefaultName();
    testProcessorParameterIdsAreCurrent();
    testTruePeakCeilingsAreHalfDbSteps();
    testFloorParameterUsesOneDbIncrements();
    testHostExposesOnlyOperatorParameters();
    testRealtimeProcessBlockZeroAllocations();
    testConcurrentHostCueRecallAndAudioProcessing();
    testDenormalSilenceTailDoesNotSpikeCpu();
    testStandaloneDeviceLockStateMachine();
    testOptionalMosaicGoldenWindows();
    traceMosaicPatEntry();
    testOptionalDrumStemDoesNotReadAsDialogOrApplause();
    testOptionalGoogleStressAudioSections();
    testOptionalCorporateReferencesDoNotStickAgcStates();

    if (gFailures != 0)
    {
        std::cerr << gFailures << " test failure(s)\n";
        return 1;
    }

    std::cout << "All StreamLeveler smoke tests passed.\n";
    return 0;
}
