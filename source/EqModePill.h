#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

// Two-state mode pill for the Master EQ, styled as a sibling of the AUTO
// (Vari Mode) and VOX (Vocal Rider) pills: cream outline over a well-
// brightened fill. The chrome stays constant; the mode is signalled purely
// by the label and its colour — offLabel in sage (SHELF / WIDE), onLabel in
// coral (PEAK / NARROW) — so it never reads as a lit/unlit toggle.
//
// Inherits ToggleButton so an APVTS ButtonAttachment binds with no wrapper.
// Default ctor + configure() keeps it usable as a plain member, since the
// brand colours live in the editor's translation unit.
class EqModePill : public juce::ToggleButton
{
public:
    EqModePill() = default;

    void configure (juce::String offText, juce::String onText,
                    juce::Colour offTextColour, juce::Colour onTextColour,
                    juce::Colour outlineColour, juce::Colour bgColour)
    {
        offLabel = std::move (offText);
        onLabel  = std::move (onText);
        sage  = offTextColour;
        coral = onTextColour;
        cream = outlineColour;
        well  = bgColour;
        repaint();
    }

    void paintButton (juce::Graphics& g, bool isOver, bool isDown) override
    {
        const auto bounds  = getLocalBounds().toFloat().reduced (0.5f);
        const float radius = bounds.getHeight() * 0.5f;
        const bool  on     = getToggleState();

        // Constant chrome — same well-brightened fill in both states, with
        // the usual hover/down ramp. No state fill; the label colour carries
        // the mode.
        const auto bg = isDown ? well.brighter (0.55f)
                      : isOver ? well.brighter (0.35f)
                               : well.brighter (0.20f);
        g.setColour (bg);
        g.fillRoundedRectangle (bounds, radius);

        g.setColour (cream.withAlpha (0.65f));
        g.drawRoundedRectangle (bounds, radius, 1.2f);

        // Font matched to the VOX / AUTO pills.
        const float fontSize = juce::jmin (12.75f, bounds.getHeight() * 0.65f);
        auto f = juce::Font (juce::FontOptions (juce::Font::getDefaultSansSerifFontName(),
                                                fontSize, juce::Font::bold));
        f.setExtraKerningFactor (0.06f);
        g.setFont (f);
        g.setColour ((on ? coral : sage).withAlpha (on ? 1.0f : 0.85f));
        g.drawText (on ? onLabel : offLabel, bounds.toNearestInt(), juce::Justification::centred);
    }

private:
    juce::String offLabel { "OFF" }, onLabel { "ON" };
    juce::Colour sage  { juce::Colours::green };
    juce::Colour coral { juce::Colours::orange };
    juce::Colour cream { juce::Colours::white };
    juce::Colour well  { juce::Colours::black };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EqModePill)
};
