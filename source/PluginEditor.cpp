#include "PluginEditor.h"

namespace
{
    void styleKnob (juce::Slider& s)
    {
        s.setSliderStyle  (juce::Slider::RotaryHorizontalVerticalDrag);
        s.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 64, 18);
    }

    void styleLabel (juce::Label& l, juce::Component& target, const juce::String& text)
    {
        l.setText (text, juce::dontSendNotification);
        l.setJustificationType (juce::Justification::centred);
        l.attachToComponent (&target, false);
    }
}

StreamLevellerEditor::StreamLevellerEditor (StreamLevellerProcessor& p)
    : AudioProcessorEditor (&p), proc (p)
{
    setResizable (false, false);
    setSize (640, 460);

    for (auto* s : { &inTrimKnob, &targetKnob, &speedKnob, &gateKnob,
                     &squeezeKnob, &clipKnob, &ceilingKnob, &outTrimKnob })
    {
        styleKnob (*s);
        addAndMakeVisible (*s);
    }
    addAndMakeVisible (bypassButton);

    styleLabel (inTrimLbl,  inTrimKnob,  "Input Trim");
    styleLabel (targetLbl,  targetKnob,  "Target LUFS");
    styleLabel (speedLbl,   speedKnob,   "Speed");
    styleLabel (gateLbl,    gateKnob,    "Gate");
    styleLabel (squeezeLbl, squeezeKnob, "Squeeze");
    styleLabel (clipLbl,    clipKnob,    "Clip");
    styleLabel (ceilingLbl, ceilingKnob, "True Peak");
    styleLabel (outTrimLbl, outTrimKnob, "Output Trim");
    for (auto* l : { &inTrimLbl, &targetLbl, &speedLbl, &gateLbl,
                     &squeezeLbl, &clipLbl, &ceilingLbl, &outTrimLbl })
        addAndMakeVisible (*l);

    inTrimAtt   = std::make_unique<SAttach>(p.apvts, "inTrim",  inTrimKnob);
    targetAtt   = std::make_unique<SAttach>(p.apvts, "target",  targetKnob);
    speedAtt    = std::make_unique<SAttach>(p.apvts, "speed",   speedKnob);
    gateAtt     = std::make_unique<SAttach>(p.apvts, "gate",    gateKnob);
    squeezeAtt  = std::make_unique<SAttach>(p.apvts, "squeeze", squeezeKnob);
    clipAtt     = std::make_unique<SAttach>(p.apvts, "clip",    clipKnob);
    ceilingAtt  = std::make_unique<SAttach>(p.apvts, "ceiling", ceilingKnob);
    outTrimAtt  = std::make_unique<SAttach>(p.apvts, "outTrim", outTrimKnob);
    bypassAtt   = std::make_unique<BAttach>(p.apvts, "bypass",  bypassButton);

    startTimerHz (30);
}

void StreamLevellerEditor::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour::fromRGB (28, 28, 32));

    g.setColour (juce::Colours::white);
    g.setFont (juce::FontOptions (18.0f).withStyle ("Bold"));
    g.drawText ("Stream Leveller", getLocalBounds().removeFromTop (40),
                juce::Justification::centred);

    auto meterArea = juce::Rectangle<float>(20.0f, 60.0f, 90.0f, 320.0f);
    g.setColour (juce::Colours::black);
    g.fillRect (meterArea);
    g.setColour (juce::Colours::darkgrey);
    g.drawRect (meterArea, 1.0f);

    const float lufsClamped = juce::jlimit (-50.0f, 0.0f, currentLufs);
    const float fillH = juce::jmap (lufsClamped, -50.0f, 0.0f, 0.0f, meterArea.getHeight());
    auto bar = meterArea.withTop (meterArea.getBottom() - fillH);
    g.setColour (juce::Colours::limegreen);
    g.fillRect (bar);

    g.setColour (juce::Colours::white);
    g.setFont (12.0f);
    g.drawText (juce::String (currentLufs, 1) + " LUFS",
                meterArea.toNearestInt(), juce::Justification::centredTop);

    const int yReadout = (int) meterArea.getBottom() + 6;
    g.drawText ("LVL: " + juce::String (currentLvlGr, 1) + " dB",
                (int) meterArea.getX(), yReadout,      100, 16, juce::Justification::left);
    g.drawText ("CRV: " + juce::String (currentCrvGr, 1) + " dB",
                (int) meterArea.getX(), yReadout + 16, 100, 16, juce::Justification::left);
    g.drawText ("LIM: " + juce::String (currentLimGr, 1) + " dB",
                (int) meterArea.getX(), yReadout + 32, 100, 16, juce::Justification::left);
}

void StreamLevellerEditor::resized()
{
    constexpr int knobW   = 110;
    constexpr int knobH   = 130;
    constexpr int spacing = 10;
    constexpr int leftX   = 130;
    constexpr int row1Y   = 80;
    const     int row2Y   = row1Y + knobH + 30;

    int x = leftX;
    inTrimKnob .setBounds (x, row1Y, knobW, knobH); x += knobW + spacing;
    targetKnob .setBounds (x, row1Y, knobW, knobH); x += knobW + spacing;
    speedKnob  .setBounds (x, row1Y, knobW, knobH); x += knobW + spacing;
    gateKnob   .setBounds (x, row1Y, knobW, knobH);

    x = leftX;
    squeezeKnob.setBounds (x, row2Y, knobW, knobH); x += knobW + spacing;
    clipKnob   .setBounds (x, row2Y, knobW, knobH); x += knobW + spacing;
    ceilingKnob.setBounds (x, row2Y, knobW, knobH); x += knobW + spacing;
    outTrimKnob.setBounds (x, row2Y, knobW, knobH);

    bypassButton.setBounds (getWidth() - 110, getHeight() - 32, 100, 24);
}

void StreamLevellerEditor::timerCallback()
{
    const float l   = proc.getMomentaryLufs();
    const float lvl = proc.getLevellerGrDb();
    const float crv = proc.getCurveGrDb();
    const float lim = proc.getLimiterGrDb();

    if (std::abs (l   - currentLufs)  > 0.05f
     || std::abs (lvl - currentLvlGr) > 0.05f
     || std::abs (crv - currentCrvGr) > 0.05f
     || std::abs (lim - currentLimGr) > 0.05f)
    {
        currentLufs  = l;
        currentLvlGr = lvl;
        currentCrvGr = crv;
        currentLimGr = lim;
        repaint();
    }
}
