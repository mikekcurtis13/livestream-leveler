#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "PluginProcessor.h"

class StreamLevellerEditor final : public juce::AudioProcessorEditor,
                                   private juce::Timer
{
public:
    explicit StreamLevellerEditor (StreamLevellerProcessor&);
    ~StreamLevellerEditor() override;

    void paint   (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp   (const juce::MouseEvent&) override;

private:
    void timerCallback() override;

    StreamLevellerProcessor& proc;
    std::unique_ptr<juce::LookAndFeel> brandLnF;

    juce::Slider inTrimKnob, targetKnob, speedKnob, gateKnob,
                 maxBoostKnob, maxCutKnob, depthKnob, squeezeKnob, ceilingKnob, outTrimKnob;
    juce::Label  inTrimLbl,  targetLbl,  speedLbl,  gateLbl,
                 maxBoostLbl, maxCutLbl, depthLbl, squeezeLbl, ceilingLbl, outTrimLbl;
    juce::ToggleButton bypassButton { "Bypass" };

    using SAttach = juce::AudioProcessorValueTreeState::SliderAttachment;
    using BAttach = juce::AudioProcessorValueTreeState::ButtonAttachment;
    std::unique_ptr<SAttach> inTrimAtt, targetAtt, speedAtt, gateAtt,
                             maxBoostAtt, maxCutAtt, depthAtt, squeezeAtt, ceilingAtt, outTrimAtt;
    std::unique_ptr<BAttach> bypassAtt;

    float currentLufs       {-100.0f};
    float currentPeakDb     {-100.0f};
    float currentLvlGr      {0.0f};
    float currentCrvGr      {0.0f};
    float currentLimGr      {0.0f};
    float currentTargetLufs {-16.0f};
    float currentGateLufs   {-55.0f};
    float currentMaxGain    {12.0f};
    float currentMaxCut     {-24.0f};

    enum class Drag { None, Target, Gate };
    Drag  activeDrag {Drag::None};
    float dragOffsetY {0.0f};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StreamLevellerEditor)
};
