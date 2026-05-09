#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

// Vocal Rider toggle pill — visually a sibling of the Vari Mode (AUTO)
// pill rather than the Bypass / Show-Mode pills. Cream outline, subtle
// well-brightened fill, sage "RIDER" text. Active state is signalled
// by a sage-tinted overlay fill + brighter text alpha — preserves the
// "knob-attached affordance" family look while reading clearly engaged.
//
// Inherits ToggleButton so the existing APVTS ButtonAttachment ("vocalRider")
// continues to bind without wrapper code.
class VocalRiderPill : public juce::ToggleButton
{
public:
    VocalRiderPill (juce::Colour textColour,
                    juce::Colour outlineColour,
                    juce::Colour bgColour)
        : juce::ToggleButton ("Rider"),
          sage  (textColour),
          cream (outlineColour),
          well  (bgColour)
    {
    }

    void paintButton (juce::Graphics& g, bool isOver, bool isDown) override
    {
        const auto bounds  = getLocalBounds().toFloat().reduced (0.5f);
        const float radius = bounds.getHeight() * 0.5f;
        const bool  on     = getToggleState();

        // Background fill —
        //   off : well-brightened (matches the AUTO pill chrome)
        //   on  : solid sage so the engaged state reads at a glance
        // The hover/down brightness ramp applies in both states.
        const auto offBg = isDown ? well.brighter (0.55f)
                         : isOver ? well.brighter (0.35f)
                                  : well.brighter (0.20f);
        const auto onBg  = isDown ? sage.darker (0.10f)
                         : isOver ? sage.brighter (0.10f)
                                  : sage;
        g.setColour (on ? onBg : offBg);
        g.fillRoundedRectangle (bounds, radius);

        // Cream outline (always).
        g.setColour (cream.withAlpha (0.65f));
        g.drawRoundedRectangle (bounds, radius, 1.2f);

        // "RIDER" —
        //   off : sage on the dark well
        //   on  : cream on the sage fill
        const float fontSize = juce::jmin (12.75f, bounds.getHeight() * 0.65f);
        auto f = juce::Font (juce::FontOptions (juce::Font::getDefaultSansSerifFontName(),
                                                fontSize, juce::Font::bold));
        f.setExtraKerningFactor (0.06f);
        g.setFont (f);
        g.setColour (on ? cream : sage.withAlpha (0.85f));
        g.drawText ("RIDER", bounds.toNearestInt(), juce::Justification::centred);
    }

private:
    juce::Colour sage, cream, well;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VocalRiderPill)
};
