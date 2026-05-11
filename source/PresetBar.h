#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

// Header preset selector — visually a combobox (rounded rect + arrow),
// but the click handler is owned by the editor so we can show a custom
// PopupMenu with separators, command items, and dynamic factory / user
// preset lists. juce::ComboBox manages an item list keyed by IDs, which
// fights the menu shape we want.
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

        const float hover = isHovering ? 0.06f : 0.0f;
        g.setColour (bgColour.brighter (hover));
        g.fillRoundedRectangle (r, 3.0f);
        g.setColour (outlineColour);
        g.drawRoundedRectangle (r, 3.0f, 1.0f);

        const int arrowZone = 22;
        auto textArea = getLocalBounds().reduced (12, 0).withTrimmedRight (arrowZone);

        g.setColour (textColour);
        g.setFont (juce::Font (juce::FontOptions (14.0f)));
        g.drawText (displayText.isEmpty() ? juce::String ("—") : displayText,
                    textArea, juce::Justification::centred, true);

        // Down-arrow on the right — matches the cream/65% combobox arrow.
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
    juce::String displayText;
    bool isHovering { false };

    juce::Colour bgColour;
    juce::Colour outlineColour;
    juce::Colour textColour;
    juce::Colour arrowColour;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PresetBar)
};
