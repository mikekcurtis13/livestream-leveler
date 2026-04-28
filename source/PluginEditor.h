#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "PluginProcessor.h"

class StreamLevellerEditor final : public juce::AudioProcessorEditor,
                                   private juce::Timer
{
public:
    explicit StreamLevellerEditor (StreamLevellerProcessor&);
    ~StreamLevellerEditor() override = default;

    void paint   (juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;

    StreamLevellerProcessor& proc;

    juce::Slider inTrimKnob, targetKnob, speedKnob, gateKnob,
                 squeezeKnob, clipKnob, ceilingKnob, outTrimKnob;
    juce::Label  inTrimLbl,  targetLbl,  speedLbl,  gateLbl,
                 squeezeLbl, clipLbl,  ceilingLbl, outTrimLbl;
    juce::ToggleButton bypassButton { "Bypass" };

    using SAttach = juce::AudioProcessorValueTreeState::SliderAttachment;
    using BAttach = juce::AudioProcessorValueTreeState::ButtonAttachment;
    std::unique_ptr<SAttach> inTrimAtt, targetAtt, speedAtt, gateAtt,
                             squeezeAtt, clipAtt, ceilingAtt, outTrimAtt;
    std::unique_ptr<BAttach> bypassAtt;

    float currentLufs  {-100.0f};
    float currentLvlGr {0.0f};
    float currentCrvGr {0.0f};
    float currentLimGr {0.0f};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StreamLevellerEditor)
};
