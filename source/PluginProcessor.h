#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "dsp/AdClipper.h"
#include "dsp/AgcLoop.h"
#include "dsp/CurveLoop.h"
#include "dsp/LoudnessMeter.h"
#include "dsp/TruePeakLimiter.h"

class StreamLevellerProcessor final : public juce::AudioProcessor
{
public:
    StreamLevellerProcessor();
    ~StreamLevellerProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override            { return JucePlugin_Name; }
    bool acceptsMidi()  const override                     { return false; }
    bool producesMidi() const override                     { return false; }
    bool isMidiEffect() const override                     { return false; }
    double getTailLengthSeconds() const override           { return 0.0; }

    int getNumPrograms() override                          { return 1; }
    int getCurrentProgram() override                       { return 0; }
    void setCurrentProgram (int) override                  {}
    const juce::String getProgramName (int) override       { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    juce::AudioProcessorValueTreeState apvts;

    float getMomentaryLufs() const noexcept { return meter.getMomentaryLufs(); }
    float getLevellerGrDb()  const noexcept { return levellerGrDb.load (std::memory_order_relaxed); }
    float getCurveGrDb()     const noexcept { return curveGrDb.load    (std::memory_order_relaxed); }
    float getLimiterGrDb()   const noexcept { return limiterGrDb.load  (std::memory_order_relaxed); }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

    mkc::dsp::AgcLoop         leveller;
    mkc::dsp::AdClipper       clipper;
    mkc::dsp::CurveLoop       curve;
    mkc::dsp::TruePeakLimiter limiter;
    mkc::dsp::LoudnessMeter   meter;

    std::atomic<float> levellerGrDb {0.0f};
    std::atomic<float> curveGrDb    {0.0f};
    std::atomic<float> limiterGrDb  {0.0f};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StreamLevellerProcessor)
};
