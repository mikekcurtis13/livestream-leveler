#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

// Header preset selector. Looks like a combobox; the editor owns the menu.
class PresetBar final : public juce::Component,
                        public juce::SettableTooltipClient
{
public:
    PresetBar() { setMouseCursor (juce::MouseCursor::PointingHandCursor); }

    std::function<void()> onClick;

    void setPresetText (const juce::String& t)
    {
        if (t == displayText) return;
        displayText = t;
        repaint();
    }

    // Lit while the current state differs from the loaded preset — the
    // header's "this setup has drifted" tell.
    void setModified (bool shouldBeModified)
    {
        if (modified == shouldBeModified) return;
        modified = shouldBeModified;
        repaint();
    }

    void setColours (juce::Colour bg, juce::Colour outline, juce::Colour text, juce::Colour arrow)
    {
        bgColour      = bg;
        outlineColour = outline;
        textColour    = text;
        arrowColour   = arrow;
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (bgColour.brighter (isHovering ? 0.06f : 0.0f));
        g.fillRoundedRectangle (r, 3.0f);
        g.setColour (outlineColour);
        g.drawRoundedRectangle (r, 3.0f, 1.0f);

        constexpr int arrowZone = 22;
        auto textArea = getLocalBounds().reduced (12, 0).withTrimmedRight (arrowZone);
        g.setColour (textColour);
        g.setFont (juce::Font (juce::FontOptions (13.0f)));
        auto text = displayText.isEmpty() ? juce::String ("START HERE") : displayText;
        if (modified)
            text << " *";
        g.drawText (text, textArea, juce::Justification::centred, true);

        const float ax = (float) (getWidth() - 14);
        const float ay = (float) getHeight() * 0.5f;
        juce::Path p;
        p.startNewSubPath (ax - 4.0f, ay - 2.0f);
        p.lineTo          (ax + 4.0f, ay - 2.0f);
        p.lineTo          (ax,        ay + 3.0f);
        p.closeSubPath();
        g.setColour (arrowColour);
        g.fillPath (p);
    }

    void mouseDown (const juce::MouseEvent&) override
    {
        if (onClick) onClick();
    }
    void mouseEnter (const juce::MouseEvent&) override { isHovering = true;  repaint(); }
    void mouseExit  (const juce::MouseEvent&) override { isHovering = false; repaint(); }

private:
    juce::String displayText { "START HERE" };
    bool modified { false };
    bool isHovering { false };
    juce::Colour bgColour, outlineColour, textColour, arrowColour;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PresetBar)
};
