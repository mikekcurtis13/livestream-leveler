#include "PluginProcessor.h"
#include "TruePeakCeilings.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace
{
    constexpr int kBlockSize = 512;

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

    float parseFloatArg (int argc, char* argv[], const char* name, float fallback)
    {
        for (int i = 3; i + 1 < argc; ++i)
            if (std::string (argv[i]) == name)
                return std::stof (argv[i + 1]);

        return fallback;
    }

    bool hasArg (int argc, char* argv[], const char* name)
    {
        for (int i = 3; i < argc; ++i)
            if (std::string (argv[i]) == name)
                return true;

        return false;
    }

    struct RenderStats
    {
        float maxAbs = 0.0f;
        float maxOutputPeakDb = -100.0f;
        float maxLimiterGrDb = 0.0f;
        float maxLevelerCutDb = 0.0f;
        float maxLevelerBoostDb = 0.0f;
        float maxDialogBiasDb = 0.0f;
        float maxVariGrDb = 0.0f;
        int blocks = 0;
        int gateBlocks = 0;
    };

    void updateStats (RenderStats& stats,
                      const juce::AudioBuffer<float>& buffer,
                      const LivestreamLevelerProcessor& processor)
    {
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        {
            const auto* samples = buffer.getReadPointer (ch);
            for (int n = 0; n < buffer.getNumSamples(); ++n)
                stats.maxAbs = std::max (stats.maxAbs, std::abs (samples[n]));
        }

        stats.maxOutputPeakDb = std::max (stats.maxOutputPeakDb, processor.getOutputPeakDb());
        stats.maxLimiterGrDb = std::max (stats.maxLimiterGrDb, processor.getLimiterGrDb());
        stats.maxLevelerCutDb = std::max (stats.maxLevelerCutDb, processor.getLevelerGrDb());
        stats.maxLevelerBoostDb = std::max (stats.maxLevelerBoostDb, -processor.getLevelerGrDb());
        stats.maxDialogBiasDb = std::max (stats.maxDialogBiasDb, processor.getDialogBiasDb());
        stats.maxVariGrDb = std::max (stats.maxVariGrDb, processor.getVariGrDb());
        ++stats.blocks;
        if (processor.isGateActive())
            ++stats.gateBlocks;
    }

    void printUsage()
    {
        std::cerr << "Usage: StreamLevelerRender <input-audio> <output-wav>"
                  << " [--target -14] [--in-trim 0] [--range 10] [--pull 8]"
                  << " [--speed 5] [--voice-bias 5] [--true-peak -1]"
                  << " [--vari-comp 5] [--vari-sat 3]"
                  << " [--floor -40] [--max-boost 20]"
                  << " [--zero-latency] [--auto-learn] [--progress]\n";
    }

    // Takes argc/argv rather than a parsed struct so each pass reads the
    // same flags the same way. inTrim is passed separately: auto-learn
    // measures at the starting trim, then renders at the learned one.
    void configureProcessor (LivestreamLevelerProcessor& processor,
                             double sampleRate,
                             float inTrim,
                             int argc,
                             char* argv[])
    {
        if (hasArg (argc, argv, "--zero-latency"))
            processor.setLimiterMode (0, false);

        processor.setRateAndBufferSizeDetails (sampleRate, kBlockSize);
        processor.prepareToPlay (sampleRate, kBlockSize);

        setProcessorParameter (processor, "inTrim", inTrim);
        setProcessorParameter (processor, "target", parseFloatArg (argc, argv, "--target", -14.0f));
        setProcessorParameter (processor, "agcRange", parseFloatArg (argc, argv, "--range", 10.0f));
        setProcessorParameter (processor, "pull", parseFloatArg (argc, argv, "--pull", 8.0f));
        setProcessorParameter (processor, "speed", parseFloatArg (argc, argv, "--speed", 5.0f));
        setProcessorParameter (processor, "voiceBias",
                               parseFloatArg (argc, argv, "--voice-bias",
                                              parseFloatArg (argc, argv, "--dialog-bias", 5.0f)));
        setProcessorParameter (processor, "truePeak",
                               (float) mkc::TruePeakCeilings::indexFromDb (
                                   parseFloatArg (argc, argv, "--true-peak", -1.0f)));
        setProcessorParameter (processor, "variComp", parseFloatArg (argc, argv, "--vari-comp", 5.0f));
        setProcessorParameter (processor, "variSat", parseFloatArg (argc, argv, "--vari-sat", 3.0f));
        setProcessorParameter (processor, "floor", parseFloatArg (argc, argv, "--floor", -40.0f));
        setProcessorParameter (processor, "bypass", 0.0f);
        if (hasArg (argc, argv, "--max-boost"))
            processor.setOfflineMaxBoostDb (parseFloatArg (argc, argv, "--max-boost", 20.0f));
    }

    // Runs the whole file through the processor. `onBlock` sees each
    // processed block and the processor state after it; return false to
    // abort. Progress prints as "progress <label> <0..1>" lines on stdout
    // so a wrapping service can parse them.
    template <typename OnBlock>
    bool runPass (juce::AudioFormatReader& reader,
                  LivestreamLevelerProcessor& processor,
                  const char* progressLabel,
                  OnBlock&& onBlock)
    {
        juce::AudioBuffer<float> buffer (2, kBlockSize);
        juce::MidiBuffer midi;
        int lastPct = -1;

        for (juce::int64 pos = 0; pos < reader.lengthInSamples; pos += kBlockSize)
        {
            const int todo = (int) std::min<juce::int64> (kBlockSize, reader.lengthInSamples - pos);
            buffer.clear();
            reader.read (&buffer, 0, todo, pos, true, true);
            if (reader.numChannels == 1)
                buffer.copyFrom (1, 0, buffer, 0, 0, todo);

            juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, todo);
            processor.processBlock (block, midi);
            if (! onBlock (block))
                return false;

            if (progressLabel != nullptr)
            {
                const int pct = (int) (100 * (pos + todo) / reader.lengthInSamples);
                if (pct != lastPct)
                {
                    std::cout << "progress " << progressLabel << ' '
                              << (double) pct / 100.0 << std::endl;
                    lastPct = pct;
                }
            }
        }

        return true;
    }

    // Offline stand-in for the editor's Learn button. Learn averages the
    // pre-AGC input short-term LUFS and (target − bias asymptote) over the
    // window the operator plays it, in the dB domain, and moves trim by
    // the difference. Here there is no operator pointing it at the
    // sermon, so the window is "everywhere the detector is confident it's
    // hearing dialogue": blocks whose bias asymptote is at least 60 % of
    // the file's 95th-percentile asymptote. A file with no real dialogue
    // (p95 under 0.5 dB, or under 2 s of dialogue blocks) calibrates
    // against every above-floor block instead — Learn on music.
    struct LearnSample
    {
        float inputLufs;
        float biasAsymptoteDb;
    };

    struct LearnResult
    {
        bool valid = false;
        bool dialogue = false;
        float trimDb = 0.0f;
        double windowSeconds = 0.0;
    };

    LearnResult computeLearn (const std::vector<LearnSample>& samples,
                              float startTrim,
                              float targetLufs,
                              double secondsPerBlock)
    {
        LearnResult result;
        constexpr double kMinWindowSeconds = 2.0;   // same floor as the editor's Learn
        const auto minBlocks = (size_t) std::ceil (kMinWindowSeconds / secondsPerBlock);
        if (samples.size() < minBlocks)
            return result;

        std::vector<float> asymptotes;
        asymptotes.reserve (samples.size());
        for (const auto& s : samples)
            asymptotes.push_back (s.biasAsymptoteDb);
        const auto p95Index = (size_t) (0.95 * (double) (asymptotes.size() - 1));
        std::nth_element (asymptotes.begin(), asymptotes.begin() + (std::ptrdiff_t) p95Index, asymptotes.end());
        const float p95 = asymptotes[p95Index];

        auto average = [&] (float minAsymptote, double& inSum, double& wantSum) -> size_t
        {
            size_t n = 0;
            inSum = wantSum = 0.0;
            for (const auto& s : samples)
            {
                if (s.biasAsymptoteDb < minAsymptote)
                    continue;
                inSum   += (double) s.inputLufs;
                wantSum += (double) (targetLufs - s.biasAsymptoteDb);
                ++n;
            }
            return n;
        };

        double inSum = 0.0, wantSum = 0.0;
        size_t n = 0;
        if (p95 >= 0.5f)
        {
            n = average (0.6f * p95, inSum, wantSum);
            result.dialogue = n >= minBlocks;
        }
        if (! result.dialogue)
            n = average (-1.0e9f, inSum, wantSum);

        const double measuredIn = inSum / (double) n;
        const double wantedIn   = wantSum / (double) n;
        result.trimDb = juce::jlimit (-24.0f, 24.0f, startTrim + (float) (wantedIn - measuredIn));
        result.windowSeconds = (double) n * secondsPerBlock;
        result.valid = true;
        return result;
    }
}

int main (int argc, char* argv[])
{
    if (argc < 3)
    {
        printUsage();
        return 2;
    }

    const juce::File inputFile (juce::String::fromUTF8 (argv[1]));
    const juce::File outputFile (juce::String::fromUTF8 (argv[2]));

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();

    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (inputFile));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
    {
        std::cerr << "Could not open input audio: " << inputFile.getFullPathName() << '\n';
        return 1;
    }

    outputFile.deleteFile();
    std::unique_ptr<juce::FileOutputStream> stream (outputFile.createOutputStream());
    if (stream == nullptr)
    {
        std::cerr << "Could not create output audio: " << outputFile.getFullPathName() << '\n';
        return 1;
    }

    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer (
        wavFormat.createWriterFor (stream.get(),
                                   reader->sampleRate,
                                   2,
                                   24,
                                   {},
                                   0));
    if (writer == nullptr)
    {
        std::cerr << "Could not create WAV writer: " << outputFile.getFullPathName() << '\n';
        return 1;
    }
    stream.release();

    const bool showProgress = hasArg (argc, argv, "--progress");
    float inTrim = parseFloatArg (argc, argv, "--in-trim", 0.0f);

    if (hasArg (argc, argv, "--auto-learn"))
    {
        const float targetLufs = parseFloatArg (argc, argv, "--target", -14.0f);
        std::vector<LearnSample> samples;
        samples.reserve ((size_t) (reader->lengthInSamples / kBlockSize + 1));

        LivestreamLevelerProcessor learner;
        configureProcessor (learner, reader->sampleRate, inTrim, argc, argv);
        runPass (*reader, learner, showProgress ? "learn" : nullptr,
                 [&] (const juce::AudioBuffer<float>&)
                 {
                     const float li = learner.getInputShortTermLufs();
                     if (li > -70.0f)   // the integrated meter's absolute gate, as Learn uses
                         samples.push_back ({ li, learner.getDialogBiasAsymptoteDb() });
                     return true;
                 });
        learner.releaseResources();

        const auto learn = computeLearn (samples, inTrim, targetLufs,
                                         (double) kBlockSize / reader->sampleRate);
        if (learn.valid)
        {
            std::cout << "autoLearn trimDb=" << learn.trimDb
                      << " window=" << (learn.dialogue ? "dialogue" : "program")
                      << " windowSeconds=" << learn.windowSeconds << '\n';
            inTrim = learn.trimDb;
        }
        else
        {
            std::cout << "autoLearn skipped: under 2 s of signal above -70 LUFS\n";
        }
    }

    LivestreamLevelerProcessor processor;
    configureProcessor (processor, reader->sampleRate, inTrim, argc, argv);
    RenderStats stats;

    const bool wrote = runPass (*reader, processor, showProgress ? "render" : nullptr,
                                [&] (const juce::AudioBuffer<float>& block)
                                {
                                    updateStats (stats, block, processor);
                                    return writer->writeFromAudioSampleBuffer (block, 0, block.getNumSamples());
                                });
    if (! wrote)
    {
        std::cerr << "Failed while writing output audio.\n";
        return 1;
    }

    writer.reset();
    processor.releaseResources();

    std::cout << "Rendered " << inputFile.getFileName() << " -> "
              << outputFile.getFullPathName() << '\n'
              << "maxAbs=" << stats.maxAbs
              << " maxOutputPeakDb=" << stats.maxOutputPeakDb
              << " maxLimiterGrDb=" << stats.maxLimiterGrDb
              << " maxLevelerCutDb=" << stats.maxLevelerCutDb
              << " maxLevelerBoostDb=" << stats.maxLevelerBoostDb
              << " maxDialogBiasDb=" << stats.maxDialogBiasDb
              << " maxVariGrDb=" << stats.maxVariGrDb
              << " gateFraction=" << (stats.blocks > 0
                    ? (double) stats.gateBlocks / (double) stats.blocks
                    : 0.0)
              << '\n';

    return 0;
}
