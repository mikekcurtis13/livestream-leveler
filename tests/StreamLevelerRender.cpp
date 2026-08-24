#include "PluginProcessor.h"
#include "TruePeakCeilings.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>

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
        for (int i = 3; i + 1 < argc; ++i)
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
                  << " [--floor -50] [--max-boost 20]\n";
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

    LivestreamLevelerProcessor processor;
    processor.setRateAndBufferSizeDetails (reader->sampleRate, kBlockSize);
    processor.prepareToPlay (reader->sampleRate, kBlockSize);

    setProcessorParameter (processor, "inTrim", parseFloatArg (argc, argv, "--in-trim", 0.0f));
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
    setProcessorParameter (processor, "floor", parseFloatArg (argc, argv, "--floor", -50.0f));
    setProcessorParameter (processor, "bypass", 0.0f);
    if (hasArg (argc, argv, "--max-boost"))
        processor.setOfflineMaxBoostDb (parseFloatArg (argc, argv, "--max-boost", 20.0f));

    juce::AudioBuffer<float> buffer (2, kBlockSize);
    juce::MidiBuffer midi;
    RenderStats stats;

    for (juce::int64 pos = 0; pos < reader->lengthInSamples; pos += kBlockSize)
    {
        const int todo = (int) std::min<juce::int64> (kBlockSize, reader->lengthInSamples - pos);
        buffer.clear();
        reader->read (&buffer, 0, todo, pos, true, true);
        if (reader->numChannels == 1)
            buffer.copyFrom (1, 0, buffer, 0, 0, todo);

        juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, todo);
        processor.processBlock (block, midi);
        updateStats (stats, block, processor);

        if (! writer->writeFromAudioSampleBuffer (block, 0, todo))
        {
            std::cerr << "Failed while writing output audio.\n";
            return 1;
        }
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
