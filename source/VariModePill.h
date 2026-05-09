#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

// Tri-state mode pill that lives in the centre of the Vari Comp knob.
//
// The three render states map to the underlying AudioParameterChoice:
//   0 — AUTO   : "AUTO" text, A and U coral, T and O sage.
//   1 — DIALOG : a small microphone icon, sage.
//   2 — MUSIC  : a beamed-eighth-note glyph, coral.
//
// Solid (not alpha-blended) background so the pill reads cleanly against
// the knob's black inner disc. setAlwaysOnTop is used at the editor level
// to make sure the pill paints over the slider regardless of repaint order.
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
        // Four letter slots evenly distributed across the button width.
        // A and U coral; T and O sage. A small horizontal inset pulls the
        // outer letters off the pill's curved edges so AUTO doesn't feel
        // cramped against the rounded ends.
        auto f = juce::Font (juce::Font::getDefaultSansSerifFontName(),
                             juce::jmin (12.0f, bounds.getHeight() * 0.70f),
                             juce::Font::bold);
        f.setExtraKerningFactor (0.04f);
        g.setFont (f);

        const char* letters[] = { "A", "U", "T", "O" };
        const juce::Colour cols[] = { coral, coral, sage, sage };

        const float inset  = bounds.getWidth() * 0.08f;
        const float innerW = bounds.getWidth() - 2.0f * inset;
        const float cellW  = innerW / 4.0f;
        for (int i = 0; i < 4; ++i)
        {
            g.setColour (cols[i]);
            const juce::Rectangle<float> cell (
                bounds.getX() + inset + (float) i * cellW, bounds.getY(),
                cellW, bounds.getHeight());
            g.drawText (letters[i], cell, juce::Justification::centred);
        }
    }

    void paintDialog (juce::Graphics& g, juce::Rectangle<float> bounds)
    {
        // Speech bubble — landscape-oriented rounded rect with a small
        // tail at lower-left. Universally reads as "talking / dialog"
        // even at 14 px, where a microphone icon's stem+base detail
        // collapses into a smudge. Drawn in sage to match the dialog
        // endpoint colour story.
        g.setColour (sage);

        const float cx = bounds.getCentreX();
        const float cy = bounds.getCentreY();
        const float bh = bounds.getHeight() * 0.55f;
        const float bw = bh * 1.65f;

        // Body sits slightly above centre so the tail has room below.
        const float bodyT = cy - bh * 0.62f;
        const juce::Rectangle<float> body (cx - bw * 0.5f, bodyT, bw, bh);
        g.fillRoundedRectangle (body, bh * 0.34f);

        // Tail at lower-left of the bubble, pointing down-left. Short
        // triangle — long tails read as a comic-strip caption rather
        // than a clean glyph at this size.
        juce::Path tail;
        const float by = body.getBottom() - 0.5f;
        tail.startNewSubPath (cx - bw * 0.32f, by);
        tail.lineTo          (cx - bw * 0.42f, by + bh * 0.55f);
        tail.lineTo          (cx - bw * 0.10f, by);
        tail.closeSubPath();
        g.fillPath (tail);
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

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VariModePill)
};
