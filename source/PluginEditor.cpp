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

    constexpr float kLufsTop    = 0.0f;      // top of meter scale (0 dBFS)
    constexpr float kLufsBottom = -60.0f;    // bottom of meter scale

    // Meter geometry (within getLocalBounds()).
    constexpr int kMeterTopY        = 72;
    constexpr int kMeterBottomY     = 380;
    constexpr int kLufsBarX         = 38;
    constexpr int kLufsBarW         = 50;
    constexpr int kGateMarkerCx     = 24;        // left of LUFS bar (extra padding)
    constexpr int kTargetMarkerCx   = 104;       // right of LUFS bar (extra padding)
    constexpr int kAgcTabX          = 120;
    constexpr int kAgcTabW          = 12;
    constexpr int kCurveBarX        = 150;
    constexpr int kCurveBarW        = 14;
    constexpr int kLimBarX          = 180;
    constexpr int kLimBarW          = 14;
    constexpr int kColLabelW        = 28;

    // mkc brand palette
    const auto kCol_brandTeal   = juce::Colour::fromRGB (0x01, 0x41, 0x4c);  // #01414c
    const auto kCol_brandCoral  = juce::Colour::fromRGB (0xe5, 0x5a, 0x53);  // #e55a53
    const auto kCol_brandSage   = juce::Colour::fromRGB (0x83, 0xad, 0xa3);  // #83ada3
    const auto kCol_brandTan    = juce::Colour::fromRGB (0xa1, 0x8d, 0x6c);  // #a18d6c
    const auto kCol_brandCream  = juce::Colour::fromRGB (0xec, 0xe3, 0xd2);  // #ece3d2

    const auto kCol_panel       = kCol_brandTeal;
    const auto kCol_meterBg     = juce::Colour::fromRGB (0x01, 0x28, 0x30);  // darker teal
    const auto kCol_meterEdge   = kCol_brandCream.withAlpha (0.25f);
    const auto kCol_lufsFill    = kCol_brandCream;
    const auto kCol_target      = kCol_brandCoral;
    const auto kCol_gate        = kCol_brandSage;
    const auto kCol_curve       = kCol_brandTan;
    const auto kCol_limiter     = juce::Colour::fromRGB (0xe8, 0x40, 0x38);  // hotter coral
    const auto kCol_textDim     = kCol_brandCream.withAlpha (0.55f);
    const auto kCol_textBright  = kCol_brandCream;
    const auto kCol_tickLabel   = kCol_brandSage;                            // readable on both fill and bg

    struct BrandLookAndFeel : juce::LookAndFeel_V4
    {
        BrandLookAndFeel()
        {
            setColour (juce::Slider::thumbColourId,                kCol_brandCream);
            setColour (juce::Slider::rotarySliderFillColourId,     kCol_brandTan);
            setColour (juce::Slider::rotarySliderOutlineColourId,  kCol_brandCream.withAlpha (0.18f));
            setColour (juce::Slider::textBoxTextColourId,          kCol_brandCream);
            setColour (juce::Slider::textBoxBackgroundColourId,    kCol_meterBg);
            setColour (juce::Slider::textBoxOutlineColourId,       kCol_brandCream.withAlpha (0.20f));
            setColour (juce::Label::textColourId,                  kCol_brandCream);
            setColour (juce::ToggleButton::textColourId,           kCol_brandCream);
            setColour (juce::ToggleButton::tickColourId,           kCol_brandCoral);
            setColour (juce::ToggleButton::tickDisabledColourId,   kCol_brandCream.withAlpha (0.35f));
        }

        // Coral pill: filled when bypassed, outlined when active.
        // The active label says "BYPASSED" so the dry passthrough state is
        // unmistakable at a glance.
        void drawToggleButton (juce::Graphics& g, juce::ToggleButton& b,
                               bool shouldDrawButtonAsHighlighted,
                               bool shouldDrawButtonAsDown) override
        {
            const auto bounds = b.getLocalBounds().toFloat().reduced (1.0f);
            const float radius = bounds.getHeight() * 0.5f;
            const bool  on     = b.getToggleState();

            const auto fill   = on ? kCol_brandCoral
                                   : kCol_brandCoral.withAlpha (0.18f);
            const auto stroke = kCol_brandCoral;
            const auto text   = on ? kCol_brandCream : kCol_brandCoral;

            if (shouldDrawButtonAsDown)        g.setColour (fill.darker (0.15f));
            else if (shouldDrawButtonAsHighlighted) g.setColour (fill.brighter (0.10f));
            else                               g.setColour (fill);
            g.fillRoundedRectangle (bounds, radius);

            g.setColour (stroke);
            g.drawRoundedRectangle (bounds, radius, 1.6f);

            g.setColour (text);
            g.setFont (juce::FontOptions (13.0f).withStyle ("Bold"));
            g.drawText (on ? "BYPASSED" : "BYPASS", bounds.toNearestInt(),
                        juce::Justification::centred);
        }
    };

    float lufsToY (float lufs)
    {
        const float clamped = juce::jlimit (kLufsBottom, kLufsTop, lufs);
        return juce::jmap (clamped, kLufsBottom, kLufsTop,
                           (float) kMeterBottomY, (float) kMeterTopY);
    }

    float yToLufs (float y)
    {
        const float clamped = juce::jlimit ((float) kMeterTopY, (float) kMeterBottomY, y);
        return juce::jmap (clamped, (float) kMeterBottomY, (float) kMeterTopY,
                           kLufsBottom, kLufsTop);
    }

    juce::Rectangle<float> markerHitArea (float cx, float markerY)
    {
        return { cx - 13.0f, markerY - 9.0f, 26.0f, 18.0f };
    }
}

StreamLevelerEditor::StreamLevelerEditor (StreamLevelerProcessor& p)
    : AudioProcessorEditor (&p), proc (p),
      brandLnF (std::make_unique<BrandLookAndFeel>())
{
    setLookAndFeel (brandLnF.get());

    setResizable (false, false);
    setSize (820, 480);

    for (auto* s : { &inTrimKnob, &targetKnob, &speedKnob, &gateKnob,
                     &maxBoostKnob, &maxCutKnob, &depthKnob, &voiceBiasKnob, &ceilingKnob, &outTrimKnob })
    {
        styleKnob (*s);
        addAndMakeVisible (*s);
    }
    addAndMakeVisible (bypassButton);

    styleLabel (inTrimLbl,   inTrimKnob,   "Input Trim");
    styleLabel (targetLbl,   targetKnob,   "Target LUFS");
    styleLabel (speedLbl,    speedKnob,    "Speed");
    styleLabel (gateLbl,     gateKnob,     "Gate");
    styleLabel (maxBoostLbl, maxBoostKnob, "Max Boost");
    styleLabel (maxCutLbl,   maxCutKnob,   "Max Cut");
    styleLabel (depthLbl,    depthKnob,    "Pressure");
    styleLabel (voiceBiasLbl, voiceBiasKnob, "Voice Bias");
    styleLabel (ceilingLbl,   ceilingKnob,   "True Peak");
    styleLabel (outTrimLbl,   outTrimKnob,   "Output Trim");
    for (auto* l : { &inTrimLbl, &targetLbl, &speedLbl, &gateLbl,
                     &maxBoostLbl, &maxCutLbl, &depthLbl, &voiceBiasLbl, &ceilingLbl, &outTrimLbl })
        addAndMakeVisible (*l);

    inTrimAtt   = std::make_unique<SAttach>(p.apvts, "inTrim",  inTrimKnob);
    targetAtt   = std::make_unique<SAttach>(p.apvts, "target",  targetKnob);
    speedAtt    = std::make_unique<SAttach>(p.apvts, "speed",   speedKnob);
    gateAtt     = std::make_unique<SAttach>(p.apvts, "gate",    gateKnob);
    maxBoostAtt = std::make_unique<SAttach>(p.apvts, "maxGain", maxBoostKnob);
    maxCutAtt   = std::make_unique<SAttach>(p.apvts, "maxCut",  maxCutKnob);
    depthAtt    = std::make_unique<SAttach>(p.apvts, "depth",   depthKnob);
    voiceBiasAtt = std::make_unique<SAttach>(p.apvts, "voiceBias", voiceBiasKnob);
    ceilingAtt  = std::make_unique<SAttach>(p.apvts, "ceiling", ceilingKnob);
    outTrimAtt  = std::make_unique<SAttach>(p.apvts, "outTrim", outTrimKnob);
    bypassAtt   = std::make_unique<BAttach>(p.apvts, "bypass",  bypassButton);

    startTimerHz (30);
}

StreamLevelerEditor::~StreamLevelerEditor()
{
    setLookAndFeel (nullptr);
}

void StreamLevelerEditor::paint (juce::Graphics& g)
{
    g.fillAll (kCol_panel);

    // ---------- Title ----------
    g.setColour (kCol_textBright);
    g.setFont (juce::FontOptions (24.0f).withStyle ("Bold"));
    g.drawText ("Stream Leveler", getLocalBounds().removeFromTop (40),
                juce::Justification::centred);

    // ---------- Top readouts (PEAK + LUFS) ----------
    const auto peakStr = currentPeakDb > -90.0f
                            ? juce::String (currentPeakDb, 1)
                            : juce::String ("-inf");
    const auto lufsStr = currentLufs > -90.0f
                            ? juce::String (currentLufs, 1)
                            : juce::String ("-inf");

    auto drawReadout = [&] (juce::Rectangle<int> r, const juce::String& label, const juce::String& value)
    {
        g.setColour (kCol_meterBg);
        g.fillRoundedRectangle (r.toFloat(), 4.0f);

        auto labelArea = r.removeFromTop (12);
        g.setColour (kCol_textDim);
        g.setFont (juce::FontOptions (9.5f).withStyle ("Bold"));
        g.drawText (label, labelArea, juce::Justification::centred);

        g.setColour (kCol_textBright);
        g.setFont (juce::FontOptions (18.0f).withStyle ("Bold"));
        g.drawText (value, r, juce::Justification::centred);
    };

    // Side-by-side: LUFS centered over the main LUFS bar, TRUE PEAK centered
    // over the VBIAS/LIM pair (the AGC tab gets the live numeric below).
    // Label sits inside the box at the top so each readout fits in the strip
    // between the title and the meter top.
    drawReadout (juce::Rectangle<int>(27,  20, 72, 32), "LUFS",      lufsStr);
    drawReadout (juce::Rectangle<int>(136, 20, 72, 32), "TRUE PEAK", peakStr);

    // ---------- LUFS bar ----------
    const juce::Rectangle<float> lufsBar ((float) kLufsBarX, (float) kMeterTopY,
                                          (float) kLufsBarW,
                                          (float) (kMeterBottomY - kMeterTopY));

    g.setColour (kCol_meterBg);
    g.fillRect (lufsBar);

    if (currentLufs > -90.0f)
    {
        const float y = lufsToY (currentLufs);
        g.setColour (kCol_lufsFill);
        g.fillRect (lufsBar.withTop (y));
    }

    // Tick labels inside bar
    g.setFont (10.0f);
    g.setColour (kCol_tickLabel);
    for (float lvl : { 0.0f, -10.0f, -20.0f, -30.0f, -40.0f, -50.0f })
    {
        const float y = lufsToY (lvl);
        g.drawText (juce::String ((int) lvl),
                    (int) lufsBar.getX() + 4, (int) y - 7, 24, 14,
                    juce::Justification::left);
    }

    // ---------- Gate marker (sage circle, LEFT of LUFS bar) ----------
    {
        const float y  = lufsToY (currentGateLufs);
        const float cx = (float) kGateMarkerCx;

        // When the gate is active, wash the LUFS-bar region below the
        // threshold with a translucent sage tint. The audio is "submerged"
        // under the line and the AGC integrator is frozen.
        if (currentGateActive)
        {
            g.setColour (kCol_gate.withAlpha (0.35f));
            g.fillRect (lufsBar.withTop (y));
        }

        const float dashes[] = { 4.0f, 3.0f };
        g.setColour (kCol_gate);
        g.drawDashedLine (juce::Line<float>(lufsBar.getX(), y,
                                            lufsBar.getRight(), y),
                          dashes, 2, 2.0f);

        g.fillEllipse (cx - 5.0f, y - 5.0f, 10.0f, 10.0f);

        g.setColour (kCol_textBright);
        g.setFont (juce::FontOptions (9.0f).withStyle ("Bold"));
        g.drawText ("GATE", (int) cx - 16, (int) y - 18, 32, 12,
                    juce::Justification::centred);
    }

    // ---------- Target marker (coral circle, RIGHT of LUFS bar) ----------
    {
        const float y  = lufsToY (currentTargetLufs);
        const float cx = (float) kTargetMarkerCx;

        const float dashes[] = { 4.0f, 3.0f };
        g.setColour (kCol_target);
        g.drawDashedLine (juce::Line<float>(lufsBar.getX(), y,
                                            lufsBar.getRight(), y),
                          dashes, 2, 2.0f);

        g.fillEllipse (cx - 5.0f, y - 5.0f, 10.0f, 10.0f);

        g.setColour (kCol_textBright);
        g.setFont (juce::FontOptions (9.0f).withStyle ("Bold"));
        g.drawText ("TRGT", (int) cx - 16, (int) y - 18, 32, 12,
                    juce::Justification::centred);
    }

    g.setColour (kCol_meterEdge);
    g.drawRect (lufsBar, 1.0f);

    // ---------- AGC zone (empty boost/cut bars + filled gain change) ----------
    {
        const float targetY = lufsToY (currentTargetLufs);
        const float pixelsPerDb = (float) (kMeterBottomY - kMeterTopY)
                                / (kLufsTop - kLufsBottom);

        const float gainDb = -currentLvlGr;   // +ve = AGC boosting, -ve = cutting

        // AGC tab is clamped to the meter rectangle so it can't pop into the
        // readout strip above or the column-labels below at extreme settings.
        constexpr float kAgcTopBound    = (float) kMeterTopY;
        constexpr float kAgcBottomBound = (float) kMeterBottomY;

        const float boostTop  = juce::jmax (kAgcTopBound,
                                            targetY - currentMaxGain * pixelsPerDb);
        const float cutBottom = juce::jmin (kAgcBottomBound,
                                            targetY - currentMaxCut * pixelsPerDb);  // currentMaxCut is negative

        const juce::Rectangle<float> boostZone ((float) kAgcTabX, boostTop,
                                                (float) kAgcTabW, targetY - boostTop);
        const juce::Rectangle<float> cutZone   ((float) kAgcTabX, targetY,
                                                (float) kAgcTabW, cutBottom - targetY);

        // 1. Empty zones (near-black) for max boost / max cut range
        const auto agcZoneBg = juce::Colour::fromRGB (0x05, 0x10, 0x14);
        g.setColour (agcZoneBg);
        if (currentMaxGain  >  0.05f) g.fillRect (boostZone);
        if (currentMaxCut   < -0.05f) g.fillRect (cutZone);

        // 2. Filled gain motion — boost in sage, cut in coral
        if (gainDb > 0.05f && currentMaxGain > 0.05f)
        {
            const float h = std::min (gainDb * pixelsPerDb, boostZone.getHeight());
            g.setColour (kCol_brandSage);
            g.fillRect (juce::Rectangle<float>((float) kAgcTabX, targetY - h,
                                               (float) kAgcTabW, h));
        }
        else if (gainDb < -0.05f && currentMaxCut < -0.05f)
        {
            const float h = std::min (-gainDb * pixelsPerDb, cutZone.getHeight());
            g.setColour (kCol_brandCoral);
            g.fillRect (juce::Rectangle<float>((float) kAgcTabX, targetY,
                                               (float) kAgcTabW, h));
        }

        // 3. Bright cream outline so the bars read against the panel
        g.setColour (kCol_brandCream.withAlpha (0.55f));
        if (currentMaxGain  >  0.05f) g.drawRect (boostZone, 1.0f);
        if (currentMaxCut   < -0.05f) g.drawRect (cutZone,   1.0f);

        // 4. Target line accent across the boost/cut boundary
        g.setColour (kCol_brandCream);
        g.drawHorizontalLine ((int) targetY,
                              (float) kAgcTabX - 2.0f,
                              (float) (kAgcTabX + kAgcTabW + 2));
    }

    // ---------- Voice Bias offset (orange, fills from top) ----------
    {
        juce::Rectangle<float> rect ((float) kCurveBarX, (float) kMeterTopY,
                                     (float) kCurveBarW,
                                     (float) (kMeterBottomY - kMeterTopY));
        g.setColour (kCol_meterBg);
        g.fillRect (rect);

        constexpr float maxBiasDb = 12.0f;  // matches AGC's max perceptual offset
        const float fillH = juce::jlimit (0.0f, 1.0f, currentBiasDb / maxBiasDb)
                          * rect.getHeight();
        g.setColour (kCol_curve);
        g.fillRect (rect.withHeight (fillH));

        g.setColour (kCol_meterEdge);
        g.drawRect (rect, 1.0f);
    }

    // ---------- Limiter GR (red, fills from top) ----------
    {
        juce::Rectangle<float> rect ((float) kLimBarX, (float) kMeterTopY,
                                     (float) kLimBarW,
                                     (float) (kMeterBottomY - kMeterTopY));
        g.setColour (kCol_meterBg);
        g.fillRect (rect);

        constexpr float maxGrDb = 12.0f;
        const float fillH = juce::jlimit (0.0f, 1.0f, currentLimGr / maxGrDb)
                          * rect.getHeight();
        g.setColour (kCol_limiter);
        g.fillRect (rect.withHeight (fillH));

        g.setColour (kCol_meterEdge);
        g.drawRect (rect, 1.0f);
    }

    // ---------- Bottom labels & numeric GR readouts ----------
    const int labelY = kMeterBottomY + 4;

    auto drawColumn = [&] (int colX, int colW, const juce::String& name, float value, bool bipolar)
    {
        const int cx = colX + colW / 2;
        const int textX = cx - kColLabelW / 2;

        g.setFont (juce::FontOptions (11.0f).withStyle ("Bold"));
        g.setColour (kCol_textBright);
        g.drawText (name, textX, labelY, kColLabelW, 13, juce::Justification::centred);

        const juce::String s = bipolar
            ? (std::abs (value) < 0.05f
                  ? juce::String ("0.0")
                  : juce::String (value >= 0.0f ? "+" : "") + juce::String (value, 1))
            : juce::String (value, 1);

        g.setFont (11.5f);
        g.setColour (kCol_textBright);
        g.drawText (s, textX, labelY + 13, kColLabelW, 14, juce::Justification::centred);
    };

    drawColumn (kAgcTabX,   kAgcTabW,   "AGC",   -currentLvlGr, true);
    drawColumn (kCurveBarX, kCurveBarW, "VBIAS",  currentBiasDb, false);
    drawColumn (kLimBarX,   kLimBarW,   "LIM",    currentLimGr,  false);
}

void StreamLevelerEditor::resized()
{
    constexpr int knobW   = 110;
    constexpr int knobH   = 130;
    constexpr int spacing = 10;
    constexpr int leftX   = 216;
    constexpr int row1Y   = 90;
    const     int row2Y   = row1Y + knobH + 30;

    int x = leftX;
    inTrimKnob  .setBounds (x, row1Y, knobW, knobH); x += knobW + spacing;
    targetKnob  .setBounds (x, row1Y, knobW, knobH); x += knobW + spacing;
    maxBoostKnob.setBounds (x, row1Y, knobW, knobH); x += knobW + spacing;
    maxCutKnob  .setBounds (x, row1Y, knobW, knobH); x += knobW + spacing;
    voiceBiasKnob.setBounds (x, row1Y, knobW, knobH);

    x = leftX;
    gateKnob    .setBounds (x, row2Y, knobW, knobH); x += knobW + spacing;
    speedKnob   .setBounds (x, row2Y, knobW, knobH); x += knobW + spacing;
    depthKnob   .setBounds (x, row2Y, knobW, knobH); x += knobW + spacing;
    ceilingKnob .setBounds (x, row2Y, knobW, knobH); x += knobW + spacing;
    outTrimKnob .setBounds (x, row2Y, knobW, knobH);

    bypassButton.setBounds (getWidth() - 144, getHeight() - 50, 128, 34);
}

void StreamLevelerEditor::mouseMove (const juce::MouseEvent& e)
{
    const auto p = e.position;
    const auto tArea = markerHitArea ((float) kTargetMarkerCx, lufsToY (currentTargetLufs));
    const auto gArea = markerHitArea ((float) kGateMarkerCx,   lufsToY (currentGateLufs));

    if (tArea.contains (p) || gArea.contains (p))
        setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
    else
        setMouseCursor (juce::MouseCursor::NormalCursor);
}

void StreamLevelerEditor::mouseDown (const juce::MouseEvent& e)
{
    const auto p = e.position;
    const float ty = lufsToY (currentTargetLufs);
    const float gy = lufsToY (currentGateLufs);
    const auto tArea = markerHitArea ((float) kTargetMarkerCx, ty);
    const auto gArea = markerHitArea ((float) kGateMarkerCx,   gy);

    const bool inT = tArea.contains (p);
    const bool inG = gArea.contains (p);

    auto pickWhich = [&]() -> Drag
    {
        if (inT && inG)
            return std::abs (p.y - ty) < std::abs (p.y - gy) ? Drag::Target : Drag::Gate;
        if (inT) return Drag::Target;
        if (inG) return Drag::Gate;
        return Drag::None;
    };

    activeDrag = pickWhich();
    if (activeDrag == Drag::Target)
    {
        dragOffsetY = p.y - ty;
        proc.apvts.getParameter ("target")->beginChangeGesture();
    }
    else if (activeDrag == Drag::Gate)
    {
        dragOffsetY = p.y - gy;
        proc.apvts.getParameter ("gate")->beginChangeGesture();
    }
}

void StreamLevelerEditor::mouseDrag (const juce::MouseEvent& e)
{
    if (activeDrag == Drag::None) return;

    const float adjustedY = e.position.y - dragOffsetY;
    const float lufs = yToLufs (adjustedY);

    const char* paramId = (activeDrag == Drag::Target) ? "target" : "gate";
    auto* param = proc.apvts.getParameter (paramId);
    const auto& range = static_cast<juce::AudioParameterFloat*> (param)->getNormalisableRange();
    const float clamped = juce::jlimit (range.start, range.end, lufs);
    param->setValueNotifyingHost (range.convertTo0to1 (clamped));
}

void StreamLevelerEditor::mouseUp (const juce::MouseEvent&)
{
    if (activeDrag == Drag::Target)
        proc.apvts.getParameter ("target")->endChangeGesture();
    else if (activeDrag == Drag::Gate)
        proc.apvts.getParameter ("gate")->endChangeGesture();

    activeDrag = Drag::None;
}

void StreamLevelerEditor::timerCallback()
{
    const float l   = proc.getMomentaryLufs();
    const float pk  = proc.getOutputPeakDb();
    const float lvl = proc.getLevelerGrDb();
    const float vb  = proc.getVoiceBiasDb();
    const float lim = proc.getLimiterGrDb();
    const float tg  = proc.apvts.getRawParameterValue ("target") ->load();
    const float gt  = proc.apvts.getRawParameterValue ("gate")   ->load();
    const float mb  = proc.apvts.getRawParameterValue ("maxGain")->load();
    const float mc  = proc.apvts.getRawParameterValue ("maxCut") ->load();
    const bool  ga  = proc.isGateActive();

    if (std::abs (l   - currentLufs)       > 0.05f
     || std::abs (pk  - currentPeakDb)     > 0.05f
     || std::abs (lvl - currentLvlGr)      > 0.05f
     || std::abs (vb  - currentBiasDb)     > 0.05f
     || std::abs (lim - currentLimGr)      > 0.05f
     || std::abs (tg  - currentTargetLufs) > 0.01f
     || std::abs (gt  - currentGateLufs)   > 0.01f
     || std::abs (mb  - currentMaxGain)    > 0.01f
     || std::abs (mc  - currentMaxCut)     > 0.01f
     || ga != currentGateActive)
    {
        currentLufs       = l;
        currentPeakDb     = pk;
        currentLvlGr      = lvl;
        currentBiasDb     = vb;
        currentLimGr      = lim;
        currentTargetLufs = tg;
        currentGateLufs   = gt;
        currentMaxGain    = mb;
        currentMaxCut     = mc;
        currentGateActive = ga;
        repaint();
    }
}
