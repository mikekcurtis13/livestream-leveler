#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

// Tri-state mode pill that lives in the centre of the Tandem Comp knob.
//
// The three render states map to the underlying AudioParameterChoice:
//   0 — AUTO   : "AUTO" text, A and U coral, T and O sage.
//   1 — DIALOG : a small microphone icon, sage.
//   2 — MUSIC  : a beamed-eighth-note glyph, coral.
//
// Solid (not alpha-blended) background so the pill reads cleanly against
// the knob's black inner disc. setAlwaysOnTop is used at the editor level
// to make sure the pill paints over the slider regardless of repaint order.
class TandemModePill : public juce::Button
{
public:
    TandemModePill (juce::Colour musicColour,
                    juce::Colour dialogColour,
                    juce::Colour textColour,
                    juce::Colour bgColour)
        : juce::Button ("TandemMode"),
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
        // Four letter slots evenly distributed across the button width.
        // A and U coral; T and O sage.
        auto f = juce::Font (juce::Font::getDefaultSansSerifFontName(),
                             juce::jmin (12.0f, bounds.getHeight() * 0.70f),
                             juce::Font::bold);
        f.setExtraKerningFactor (0.06f);
        g.setFont (f);

        const char* letters[] = { "A", "U", "T", "O" };
        const juce::Colour cols[] = { coral, coral, sage, sage };

        const float cellW = bounds.getWidth() / 4.0f;
        for (int i = 0; i < 4; ++i)
        {
            g.setColour (cols[i]);
            const juce::Rectangle<float> cell (
                bounds.getX() + (float) i * cellW, bounds.getY(),
                cellW, bounds.getHeight());
            g.drawText (letters[i], cell, juce::Justification::centred);
        }
    }

    void paintDialog (juce::Graphics& g, juce::Rectangle<float> bounds)
    {
        // Microphone icon: rounded-rect capsule body + thin stem + small
        // base, drawn in sage.
        g.setColour (sage);

        const float cx = bounds.getCentreX();
        const float cy = bounds.getCentreY();
        const float h  = bounds.getHeight() * 0.70f;
        const float w  = h * 0.45f;

        const juce::Rectangle<float> body (cx - w * 0.5f,
                                           cy - h * 0.50f,
                                           w, h * 0.62f);
        g.fillRoundedRectangle (body, w * 0.5f);

        g.fillRect (juce::Rectangle<float> (cx - 0.6f,
                                            cy + h * 0.16f,
                                            1.2f, h * 0.22f));

        g.fillRect (juce::Rectangle<float> (cx - w * 0.45f,
                                            cy + h * 0.38f,
                                            w * 0.9f, 1.4f));
    }

    void paintMusic (juce::Graphics& g, juce::Rectangle<float> bounds)
    {
        // Beamed eighth notes (U+266B) — universally available in system
        // fonts on macOS and Windows. Sized large to fill the pill.
        g.setColour (coral);
        auto f = juce::Font (juce::Font::getDefaultSansSerifFontName(),
                             bounds.getHeight() * 0.95f,
                             juce::Font::plain);
        g.setFont (f);
        g.drawText (juce::String::charToString (0x266B),
                    bounds, juce::Justification::centred);
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TandemModePill)
};
