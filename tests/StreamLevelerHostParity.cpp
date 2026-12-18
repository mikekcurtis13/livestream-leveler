#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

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

    #define CHECK(expr) check ((expr), #expr, __FILE__, __LINE__)

    constexpr double kSampleRate = 48000.0;
    constexpr int    kBlockSize  = 256;
    constexpr double kPi         = 3.14159265358979323846;

    // Same voiced/unvoiced speech-like generator used in StreamLevelerTests so
    // both formats exercise the full AGC detector, voice score, and compressor.
    float speechLikeSample (double phase)
    {
        const double t = phase / kSampleRate;
        const double sylPhase = std::fmod (4.2 * t, 1.0);

        std::uint32_t h = (std::uint32_t) (std::uint64_t) phase;
        h ^= h >> 16;
        h *= 0x85ebca6bu;
        h ^= h >> 13;
        h *= 0xc2b2ae35u;
        h ^= h >> 16;
        const float noise = ((float) (h & 0x00ffffffu) / 8388607.5f) - 1.0f;

        if (sylPhase < 0.22)
        {
            const float env = std::exp ((float) (-sylPhase / 0.10));
            return 0.55f * env * noise;
        }

        const float vowelPos = (float) ((sylPhase - 0.22) / 0.78);
        const float syllable = 0.15f + 0.85f * (float) std::sin (kPi * (double) vowelPos);
        const float carrier = (float) (
            0.55 * std::sin (2.0 * kPi * 165.0 * t)
          + 0.35 * std::sin (2.0 * kPi * 330.0 * t + 0.4)
          + 0.25 * std::sin (2.0 * kPi * 660.0 * t + 1.1)
          + 0.18 * std::sin (2.0 * kPi * 1320.0 * t + 2.0)
          + 0.10 * std::sin (2.0 * kPi * 2400.0 * t + 0.7));
        return syllable * (carrier + 0.04f * noise);
    }

    void fillDeterministicSignal (juce::AudioBuffer<float>& buffer, double& phase, float gain)
    {
        for (int n = 0; n < buffer.getNumSamples(); ++n)
        {
            const float x = gain * speechLikeSample (phase);
            phase += 1.0;
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                buffer.setSample (ch, n, x);
        }
    }

    std::unique_ptr<juce::AudioPluginInstance> loadPluginFromPath (
        juce::AudioPluginFormatManager& formatManager,
        const juce::String& fileOrIdentifier)
    {
        juce::OwnedArray<juce::PluginDescription> descriptions;

        for (int i = 0; i < formatManager.getNumFormats(); ++i)
        {
            auto* format = formatManager.getFormat (i);
            if (format != nullptr && format->fileMightContainThisPluginType (fileOrIdentifier))
                format->findAllTypesForFile (descriptions, fileOrIdentifier);
        }

        if (descriptions.isEmpty())
        {
            std::cerr << "No plugin descriptions found for: " << fileOrIdentifier << '\n';
            return nullptr;
        }

        juce::String errorMessage;
        auto instance = formatManager.createPluginInstance (
            *descriptions[0], kSampleRate, kBlockSize, errorMessage);
        if (instance == nullptr)
            std::cerr << "Failed to load plugin (" << fileOrIdentifier << "): " << errorMessage << '\n';

        return instance;
    }

    struct FormatRunResult
    {
        int latencySamples = 0;
        double tailSeconds = 0.0;
        int numParams = 0;
        std::vector<float> leftSamples;
        std::vector<float> rightSamples;
        juce::MemoryBlock stateBlob;
    };

    FormatRunResult exerciseHostedInstance (juce::AudioPluginInstance& instance,
                                            const char* formatLabel)
    {
        FormatRunResult out;

        // 1) Verify stereo bus layout negotiation.
        juce::AudioProcessor::BusesLayout stereo;
        stereo.inputBuses.add (juce::AudioChannelSet::stereo());
        stereo.outputBuses.add (juce::AudioChannelSet::stereo());
        CHECK (instance.checkBusesLayoutSupported (stereo));
        CHECK (instance.setBusesLayout (stereo));

        instance.setRateAndBufferSizeDetails (kSampleRate, kBlockSize);
        instance.prepareToPlay (kSampleRate, kBlockSize);

        out.latencySamples = instance.getLatencySamples();
        out.tailSeconds    = instance.getTailLengthSeconds();
        out.numParams      = instance.getParameters().size();

        std::cout << "[" << formatLabel << "] loaded: name='" << instance.getName()
                  << "' latency=" << out.latencySamples
                  << " params=" << out.numParams << '\n';

        // Default instance is Zero Latency mode; True Peak mode is an internal
        // pre-prepare setting covered by the processor tests.
        CHECK (out.latencySamples == 0);
        CHECK (out.numParams >= 5);

        // 2) Open and close the real GUI editor while prepared (exercises font loading,
        //    timers, OscBridge coexistence, and LookAndFeel teardown).
        CHECK (instance.hasEditor());
        if (instance.hasEditor())
        {
            std::unique_ptr<juce::AudioProcessorEditor> editor (instance.createEditorAndMakeActive());
            CHECK (editor != nullptr);
            if (editor != nullptr)
            {
                CHECK (editor->getWidth() > 0 && editor->getHeight() > 0);
                instance.editorBeingDeleted (editor.get());
            }
        }

        // 3) Run 60 blocks (~320 ms) of deterministic speech-like audio and capture output.
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buffer (2, kBlockSize);
        double phase = 0.0;
        constexpr int kNumBlocks = 60;
        out.leftSamples.reserve  ((std::size_t) (kNumBlocks * kBlockSize));
        out.rightSamples.reserve ((std::size_t) (kNumBlocks * kBlockSize));

        for (int b = 0; b < kNumBlocks; ++b)
        {
            fillDeterministicSignal (buffer, phase, 0.25f);
            instance.processBlock (buffer, midi);

            for (int n = 0; n < kBlockSize; ++n)
            {
                const float l = buffer.getSample (0, n);
                const float r = buffer.getSample (1, n);
                CHECK (std::isfinite (l) && std::isfinite (r));
                out.leftSamples.push_back (l);
                out.rightSamples.push_back (r);
            }
        }

        // Two silent formats would otherwise pass the sample parity check.
        for (const auto* samples : { &out.leftSamples, &out.rightSamples })
            CHECK (std::any_of (samples->begin(), samples->end(),
                                [] (float x) { return std::abs (x) > 0.001f; }));

        instance.getStateInformation (out.stateBlob);
        CHECK (out.stateBlob.getSize() > 0);

        instance.releaseResources();

        // Check that each host wrapper actually restores a changed parameter.
        bool checkedTarget = false;
        for (auto* param : instance.getParameters())
        {
            if (! param->getName (64).equalsIgnoreCase ("Target LUFS"))
                continue;
            const float original = param->getValue();
            param->setValueNotifyingHost (original > 0.5f ? 0.0f : 1.0f);
            CHECK (std::abs (param->getValue() - original) > 0.4f);
            instance.setStateInformation (out.stateBlob.getData(), (int) out.stateBlob.getSize());
            CHECK (std::abs (param->getValue() - original) < 1.0e-5f);
            checkedTarget = true;
            break;
        }
        CHECK (checkedTarget);
        return out;
    }
}

int main (int argc, char* argv[])
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    juce::String vst3Path;
    juce::String auId;

    for (int i = 1; i < argc; ++i)
    {
        const juce::String arg (argv[i]);
        if (arg == "--vst3" && i + 1 < argc)
            vst3Path = juce::String (argv[++i]);
        else if (arg == "--au" && i + 1 < argc)
            auId = juce::String (argv[++i]);
    }

    if (vst3Path.isEmpty())
    {
        std::cerr << "Usage: StreamLevelerHostParity --vst3 <path-to.vst3> [--au <au-identifier-or-component>]\n";
        return 2;
    }

    juce::AudioPluginFormatManager formatManager;
    juce::addDefaultFormatsToManager (formatManager);

    auto vst3Instance = loadPluginFromPath (formatManager, vst3Path);
    CHECK (vst3Instance != nullptr);
    if (vst3Instance == nullptr)
        return 1;

    const auto vst3Result = exerciseHostedInstance (*vst3Instance, "VST3");

    if (auId.isNotEmpty())
    {
       #if JUCE_MAC
        auto auInstance = loadPluginFromPath (formatManager, auId);
        CHECK (auInstance != nullptr);
        if (auInstance != nullptr)
        {
            const auto auResult = exerciseHostedInstance (*auInstance, "AU");

            // Parity assertions between VST3 and AU in a live host:
            // 1) Latency must match to the exact sample so parallel or format-swapped
            //    racks in LiveProfessor / SuperRack align phase-accurately.
            CHECK (vst3Result.latencySamples == auResult.latencySamples);
            CHECK (std::abs (vst3Result.tailSeconds - auResult.tailSeconds) < 1.0e-6);

            // 2) Audio output across the 60-block run must match within floating-point
            //    tolerance (< 1e-5 linear).
            CHECK (vst3Result.leftSamples.size() == auResult.leftSamples.size());
            float maxDiff = 0.0f;
            const std::size_t n = std::min (vst3Result.leftSamples.size(), auResult.leftSamples.size());
            for (std::size_t i = 0; i < n; ++i)
            {
                maxDiff = std::max (maxDiff, std::abs (vst3Result.leftSamples[i]  - auResult.leftSamples[i]));
                maxDiff = std::max (maxDiff, std::abs (vst3Result.rightSamples[i] - auResult.rightSamples[i]));
            }
            std::cout << "[Parity] VST3 vs AU max sample delta = " << maxDiff << '\n';
            CHECK (maxDiff < 1.0e-5f);

            // 3) Foreign wrapper blobs are a robustness probe only. Each wrapper
            //    may reject the other format's container without restoring it.
            auInstance->setStateInformation (vst3Result.stateBlob.getData(),
                                             (int) vst3Result.stateBlob.getSize());
            vst3Instance->setStateInformation (auResult.stateBlob.getData(),
                                               (int) auResult.stateBlob.getSize());
        }
       #endif
    }

    if (gFailures != 0)
    {
        std::cerr << gFailures << " host parity check(s) failed.\n";
        return 1;
    }

    std::cout << "All StreamLeveler host parity checks passed.\n";
    return 0;
}
