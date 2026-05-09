#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

// Tri-state mode pill for Vari Comp + Vari Sat (the same mode now drives
// both as of v0.7.5). Click cycles AUTO → MUSIC → DIALOG → AUTO. Text-
// only as of v0.7.5 — the icon era ended once we had room to spell out
// the modes alongside the colour treatment.
//
// Param indices: 0 = Auto, 1 = Dialog, 2 = Music. Indices kept stable
// for compatibility with v0.7.x presets and automation.
//
// Render states:
//   0 — AUTO   : "AUTO" with A and U in coral, T and O in sage. The
//                bicolour spelling signals "this mode can land on
//                either music or dialog depending on bias."
//   1 — DIALOG : "DIALOG" in sage.
//   2 — MUSIC  : "MUSIC" in coral.
class VariModePill : public juce::Button
{
public:
    VariModePill (juce::Colour musicColour,
                    juce::Colour dialogColour,
                    juce::Colour textColour,
                    juce::Colour bgColour)
        : juce::Button ("VariMode"),
          coral (musicColour),
          sage  (dialogColour),
          cream (textColour),
          well  (bgColour)
    {
    }

    void setMode (int newMode)
    {
        if (newMode != mode)
        {
            mode = newMode;
            repaint();
        }
    }

    int getMode() const noexcept { return mode; }

    void paintButton (juce::Graphics& g, bool isOver, bool isDown) override
    {
        const auto bounds = getLocalBounds().toFloat().reduced (0.5f);
        const float radius = bounds.getHeight() * 0.5f;

        // Solid background, not alpha-blended. Brightens slightly on
        // hover/down so click affordance is obvious.
        const auto bgFill = isDown ? well.brighter (0.55f)
                          : isOver ? well.brighter (0.35f)
                                   : well.brighter (0.20f);
        g.setColour (bgFill);
        g.fillRoundedRectangle (bounds, radius);

        g.setColour (cream.withAlpha (0.65f));
        g.drawRoundedRectangle (bounds, radius, 1.2f);

        switch (mode)
        {
            case 1:  paintDialog (g, bounds); break;
            case 2:  paintMusic  (g, bounds); break;
            default: paintAuto   (g, bounds); break;
        }
    }

private:
    int mode {0};
    juce::Colour coral, sage, cream, well;

    void paintAuto (juce::Graphics& g, juce::Rectangle<float> bounds)
    {
        // Render "AUTO" as a single GlyphArrangement so the inter-
        // letter spacing matches DIALOG / MUSIC exactly (same font,
        // same kerning factor). Then iterate the glyphs and draw each
        // with its own colour — A / U coral, T / O sage — to keep the
        // bicolour "either music or dialog" affordance from the
        // earlier icon-era design.
        auto f = juce::Font (juce::FontOptions (juce::Font::getDefaultSansSerifFontName(),
                                                juce::jmin (12.75f, bounds.getHeight() * 0.65f),
                                                juce::Font::bold));
        f.setExtraKerningFactor (0.06f);

        juce::GlyphArrangement ga;
        ga.addLineOfText (f, "AUTO", 0.0f, 0.0f);
        const auto bbox = ga.getBoundingBox (0, -1, true);
        const float xShift = bounds.getCentreX() - bbox.getCentreX();
        const float yShift = bounds.getCentreY() - bbox.getCentreY();
        const auto xform = juce::AffineTransform::translation (xShift, yShift);

        const juce::Colour cols[] = { coral, coral, sage, sage };
        const int n = juce::jmin (ga.getNumGlyphs(), 4);
        for (int i = 0; i < n; ++i)
        {
            g.setColour (cols[i]);
            ga.getGlyph (i).draw (g, xform);
        }
    }

    void paintDialog (juce::Graphics& g, juce::Rectangle<float> bounds)
    {
        // "DIALOG" in sage, centred. Slightly narrower kerning than
        // AUTO since the word reads as a single block, not four
        // landmarks.
        g.setColour (sage);
        auto f = juce::Font (juce::FontOptions (juce::Font::getDefaultSansSerifFontName(),
                                                juce::jmin (12.75f, bounds.getHeight() * 0.65f),
                                                juce::Font::bold));
        f.setExtraKerningFactor (0.06f);
        g.setFont (f);
        g.drawText ("DIALOG", bounds.toNearestInt(), juce::Justification::centred);
    }

    void paintMusic (juce::Graphics& g, juce::Rectangle<float> bounds)
    {
        // "MUSIC" in coral, centred. Same font treatment as DIALOG so
        // the two cycling states read as siblings.
        g.setColour (coral);
        auto f = juce::Font (juce::FontOptions (juce::Font::getDefaultSansSerifFontName(),
                                                juce::jmin (12.75f, bounds.getHeight() * 0.65f),
                                                juce::Font::bold));
        f.setExtraKerningFactor (0.06f);
        g.setFont (f);
        g.drawText ("MUSIC", bounds.toNearestInt(), juce::Justification::centred);
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VariModePill)
};
