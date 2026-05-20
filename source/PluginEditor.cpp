#include "PluginEditor.h"

#include <BinaryData.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>

#include "BetaConfig.h"

namespace
{
    // ── Brand palette (matches handoff design tokens) ──────────────────────
    const auto kCol_brandTeal   = juce::Colour::fromRGB (0x01, 0x41, 0x4c);  // #01414c
    const auto kCol_brandCoral  = juce::Colour::fromRGB (0xe5, 0x5a, 0x53);  // #e55a53
    const auto kCol_brandSage   = juce::Colour::fromRGB (0x83, 0xad, 0xa3);  // #83ada3
    const auto kCol_brandTan    = juce::Colour::fromRGB (0xa1, 0x8d, 0x6c);  // #a18d6c
    const auto kCol_brandCream  = juce::Colour::fromRGB (0xec, 0xe3, 0xd2);  // #ece3d2
    const auto kCol_peakMid     = juce::Colour::fromRGB (0x0f, 0x68, 0x78);  // #0f6878
    const auto kCol_gateBright  = juce::Colour::fromRGB (0xb0, 0xd8, 0xd0);  // brightened sage
    const auto kCol_nearBlack   = juce::Colour::fromRGB (0x08, 0x0e, 0x10);  // window bg
    const auto kCol_well        = juce::Colour::fromRGB (0x05, 0x0b, 0x0d);  // panel bg
    const auto kCol_deepBlack   = juce::Colour::fromRGB (0x04, 0x07, 0x09);  // knob center / readout bg

    const auto kCol_border      = kCol_brandCream.withAlpha (0.15f);
    const auto kCol_dimText     = kCol_brandCream.withAlpha (0.42f);
    const auto kCol_midText     = kCol_brandCream.withAlpha (0.65f);
    const auto kCol_knobLabel   = kCol_brandCream.withAlpha (0.92f);

    // ── LUFS scale ─────────────────────────────────────────────────────────
    constexpr float kLufsTop    = 0.0f;
    constexpr float kLufsBottom = -60.0f;

    // ── Layout constants ──────────────────────────────────────────────────
    constexpr int kWinW = 1060;   // widened from 980 to fit the EQ band trios
    constexpr int kWinH = 580;

    // Master EQ drawer. The main editor stays pinned to kWinH; the drawer
    // lives in window space *below* it. A slim always-present tab (the
    // collapse/expand handle) sits at [kWinH .. kWinH+kEqTabH]; the band
    // controls occupy the body below it, shown only when expanded. So the
    // window has three heights: One-Knob (no drawer), collapsed (tab only),
    // and expanded (tab + body).
    constexpr int kEqTabH        = 28;    // matches the section banners (kHeaderBarH)
    constexpr int kEqBodyH       = 172;   // fits full-size knobs (kSliderH) + band label
    constexpr int kEqTabY        = kWinH;                       // 580
    constexpr int kEqBodyY       = kWinH + kEqTabH;             // 608
    constexpr int kWinHCollapsed = kWinH + kEqTabH;             // 608 — tab only
    constexpr int kWinHExpanded  = kWinH + kEqTabH + kEqBodyH;  // 780 — tab + body

    constexpr int kHeaderH      = 64;
    constexpr int kPadX         = 22;

    // Header right-stack pills (Bypass, Audio I/O, Lock). Bypass and
    // Audio I/O share kHeaderBtnW (tightened from 128 → 90 in v0.7.5
    // to free real estate for the preset combobox). Lock gets its own
    // width — "LOCKED" is short enough to use a narrower pill, which
    // keeps the show-mode affordance visually distinct from the wider
    // Bypass / Audio-I/O pair.
    constexpr int kHeaderBtnW    = 90;
    constexpr int kHeaderBtnH    = 34;
    constexpr int kHeaderBtnGap  = 10;
    constexpr int kShowModeBtnW  = 70;

    // Preset bar — sits in the header, anchored to the right side just
    // left of the logo + right-stack. Width tuned to fit the longest
    // factory name ("Broadcast -24 Dialnorm") plus the dropdown arrow.
    // Smaller than v0.7.5's 270 px to leave room for the One Knob pill
    // in the right stack without clashing with the mkc logo.
    constexpr int kPresetW = 200;
    constexpr int kPresetH = 28;

    constexpr int kMeterPanelX  = 14;
    constexpr int kMeterPanelY  = 74;
    constexpr int kMeterPanelW  = 290;
    constexpr int kMeterPanelB  = 14;     // bottom margin

    constexpr int kKnobAreaX    = 314;
    constexpr int kKnobAreaY    = 74;
    constexpr int kKnobAreaR    = 14;     // right margin
    constexpr int kKnobAreaB    = 14;     // bottom margin
    constexpr int kRowGap       = 12;
    constexpr int kHeaderBarH   = 28;

    constexpr int kBarH         = 300;
    constexpr int kBarTopOffset = 76;     // panel top → banner (28) + col label (15) + readout (16) + gaps
    constexpr int kBarTopY      = kMeterPanelY + kBarTopOffset;
    constexpr int kBarBottomY   = kBarTopY + kBarH;

    constexpr int kThinBarW     = 14;
    constexpr int kLufsTickW    = 34;     // widened (was 26) to give the FLOOR marker label room
    constexpr int kLufsBarW     = 64;     // split bar: IN half | OUT half, ~31.5 each

    // Meter panel inner = 290 - 12 = 278.
    //   GATE label / tick strip    20 .. 46    (26 wide)
    //   LUFS bar (IN | OUT split)  46 .. 110   (64 wide)
    //   TRGT label space          110 .. 142   (32 wide)
    //   AGC col                   142 .. 174   (32 wide)
    //   DBIAS col                 180 .. 212
    //   LIM col                   218 .. 250
    //   PEAK col                  256 .. 288   (panel right edge = 298)
    constexpr int kPanelPadL    = 6;
    constexpr int kInnerLeft    = kMeterPanelX + kPanelPadL;     // 20
    constexpr int kColGroupX    = kInnerLeft;                    // 20

    constexpr int kColGap       = 6;
    constexpr int kLufsColW     = kLufsTickW + kLufsBarW;        // 90
    constexpr int kThinColW     = 32;
    constexpr int kTrgtSpaceW   = 32;

    constexpr int kLufsColX     = kColGroupX;                                     // 20
    constexpr int kLufsTickX    = kLufsColX;                                      // 20
    constexpr int kLufsBarX     = kLufsTickX + kLufsTickW;                        // 46

    constexpr int kAgcColX      = kLufsBarX + kLufsBarW + kTrgtSpaceW;            // 142
    constexpr int kDBiasColX    = kAgcColX + kThinColW + kColGap;                 // 180
    constexpr int kLimColX      = kDBiasColX + kThinColW + kColGap;               // 218
    constexpr int kPeakColX     = kLimColX + kThinColW + kColGap;                 // 256

    // Bars are centered within each thin column.
    constexpr int kAgcBarX      = kAgcColX   + (kThinColW - kThinBarW) / 2;       // 151
    constexpr int kDBiasBarX    = kDBiasColX + (kThinColW - kThinBarW) / 2;       // 189
    constexpr int kLimBarX      = kLimColX   + (kThinColW - kThinBarW) / 2;       // 227
    constexpr int kPeakBarX     = kPeakColX  + (kThinColW - kThinBarW) / 2;       // 265

    constexpr int kColTopY      = kMeterPanelY + kHeaderBarH + 8;  // below the "METERS" banner
    constexpr int kReadoutY     = kColTopY;
    constexpr int kReadoutH     = 16;
    constexpr int kLabelLineH   = 15;

    // Marker hit area — centered on marker Y, 26 wide × 18 tall.
    constexpr int kGateMarkerCx   = kLufsBarX - 8;
    constexpr int kTargetMarkerCx = kLufsBarX + kLufsBarW + 8;

    // Peak meter scale: -24 .. 0 dBFS
    constexpr float kPeakTop    = 0.0f;
    constexpr float kPeakBottom = -24.0f;

    // ── Helpers ────────────────────────────────────────────────────────────
    inline float lufsToY (float lufs)
    {
        const float clamped = juce::jlimit (kLufsBottom, kLufsTop, lufs);
        return juce::jmap (clamped, kLufsBottom, kLufsTop,
                           (float) kBarBottomY, (float) kBarTopY);
    }

    inline float yToLufs (float y)
    {
        const float clamped = juce::jlimit ((float) kBarTopY, (float) kBarBottomY, y);
        return juce::jmap (clamped, (float) kBarBottomY, (float) kBarTopY,
                           kLufsBottom, kLufsTop);
    }

    inline float peakToY (float pkDb)
    {
        const float clamped = juce::jlimit (kPeakBottom, kPeakTop, pkDb);
        return juce::jmap (clamped, kPeakBottom, kPeakTop,
                           (float) kBarBottomY, (float) kBarTopY);
    }

    inline juce::Rectangle<float> markerHitArea (float cx, float markerY)
    {
        return { cx - 13.0f, markerY - 9.0f, 26.0f, 18.0f };
    }

    // ── Embedded font typefaces ────────────────────────────────────────────
    // Loaded once from BinaryData on first editor construction and shared by
    // every subsequent editor instance.
    //
    // Why the heap-leaked references: on macOS, destroying a CoreText-backed
    // juce::Typeface during __cxa_finalize_ranges (after JUCE and CoreText have
    // already torn down) throws inside ~CoreTextTypeface and trips
    // std::terminate. By holding each Ptr in heap memory that nothing ever
    // frees, the destructor never runs at process exit. The OS reclaims the
    // memory either way.
    juce::Typeface::Ptr& g_sansReg  = *new juce::Typeface::Ptr();
    juce::Typeface::Ptr& g_sansMed  = *new juce::Typeface::Ptr();
    juce::Typeface::Ptr& g_sansBold = *new juce::Typeface::Ptr();
    juce::Typeface::Ptr& g_monoReg  = *new juce::Typeface::Ptr();
    juce::Typeface::Ptr& g_monoMed  = *new juce::Typeface::Ptr();
    juce::Typeface::Ptr& g_serif    = *new juce::Typeface::Ptr();

    void ensureFontsLoaded()
    {
        if (g_sansReg != nullptr) return;
        g_sansReg  = juce::Typeface::createSystemTypefaceFor (BinaryData::DMSansRegular_ttf,    BinaryData::DMSansRegular_ttfSize);
        g_sansMed  = juce::Typeface::createSystemTypefaceFor (BinaryData::DMSansMedium_ttf,     BinaryData::DMSansMedium_ttfSize);
        g_sansBold = juce::Typeface::createSystemTypefaceFor (BinaryData::DMSansBold_ttf,       BinaryData::DMSansBold_ttfSize);
        g_monoReg  = juce::Typeface::createSystemTypefaceFor (BinaryData::DMMonoRegular_ttf,    BinaryData::DMMonoRegular_ttfSize);
        g_monoMed  = juce::Typeface::createSystemTypefaceFor (BinaryData::DMMonoMedium_ttf,     BinaryData::DMMonoMedium_ttfSize);
        g_serif    = juce::Typeface::createSystemTypefaceFor (BinaryData::CormorantGaramond_ttf, BinaryData::CormorantGaramond_ttfSize);
    }

    inline juce::Font serifFont (float size, bool /*bold*/ = true)
    {
        // Cormorant Garamond is a variable font; the GitHub static is shipped at
        // SemiBold weight which is what the design specifies for the title.
        return juce::Font (juce::FontOptions (g_serif).withHeight (size));
    }

    inline juce::Font sansFont (float size, bool bold = false, bool /*tight*/ = false)
    {
        return juce::Font (juce::FontOptions (bold ? g_sansBold : g_sansReg).withHeight (size));
    }

    inline juce::Font sansFontMedium (float size)
    {
        return juce::Font (juce::FontOptions (g_sansMed).withHeight (size));
    }

    inline juce::Font monoFont (float size)
    {
        return juce::Font (juce::FontOptions (g_monoReg).withHeight (size));
    }

    // ── Activate pill ────────────────────────────────────────────────────
    // Cream-filled rounded pill with the same uppercase / bold / kerning
    // treatment as the section banners ("AUTOMATIC GAIN CONTROL", "GAIN
    // ACTIVITY"), but rendered in brand coral. Sits on the right edge of
    // whichever banner is showing while the plugin is in demo mode.
    class ActivatePill final : public juce::Button,
                                private juce::Timer
    {
    public:
        ActivatePill() : juce::Button ("ActivatePill") {}

        void paintButton (juce::Graphics& g,
                          bool isMouseOver,
                          bool isButtonDown) override
        {
            const auto b = getLocalBounds().toFloat();
            const float r = b.getHeight() * 0.5f;

            // Beta feedback: a few testers missed the pill in resting
            // cream-on-coral. While visible (demo mode only) we flip
            // fill/text every second so it pulses between the two
            // brand pairs and reads as a call-to-action instead of a
            // static label.
            const auto fillBase = flashInverted ? kCol_brandCoral : kCol_brandCream;
            const auto textCol  = flashInverted ? kCol_brandCream : kCol_brandCoral;

            auto fill = fillBase;
            if (isButtonDown) fill = fill.darker (0.06f);
            else if (isMouseOver) fill = fill.brighter (0.04f);
            g.setColour (fill);
            g.fillRoundedRectangle (b, r);

            auto f = sansFont (13.0f, true);
            f.setExtraKerningFactor (0.16f);
            g.setFont (f);
            g.setColour (textCol);
            g.drawText ("ACTIVATE", getLocalBounds(), juce::Justification::centred);
        }

        void visibilityChanged() override
        {
            if (isVisible())
            {
                flashInverted = false;
                startTimer (1000);
            }
            else
            {
                stopTimer();
            }
        }

    private:
        void timerCallback() override
        {
            flashInverted = ! flashInverted;
            repaint();
        }

        bool flashInverted { false };
    };

    // ── Look-and-feel ─────────────────────────────────────────────────────
    struct LivestreamLevelerLookAndFeel : juce::LookAndFeel_V4
    {
        LivestreamLevelerLookAndFeel()
        {
            ensureFontsLoaded();
            setDefaultSansSerifTypeface (g_sansReg);

            setColour (juce::Slider::textBoxTextColourId,        kCol_midText);
            setColour (juce::Slider::textBoxBackgroundColourId,  kCol_deepBlack);
            setColour (juce::Slider::textBoxOutlineColourId,     juce::Colours::transparentBlack);
            setColour (juce::Label::textColourId,                kCol_knobLabel);
            setColour (juce::ToggleButton::textColourId,         kCol_brandCream);
        }

        // 270° arc knob with dot indicator and deep-black center.
        void drawRotarySlider (juce::Graphics& g,
                               int x, int y, int width, int height,
                               float sliderPos,
                               float /*startAngle*/, float /*endAngle*/,
                               juce::Slider& slider) override
        {
            const float side    = (float) juce::jmin (width, height);
            const float cx      = (float) x + width  * 0.5f;
            const float cy      = (float) y + height * 0.5f;
            const float radius  = side * 0.5f - 6.0f;

            // Arc spans 270° centered on bottom (12 o'clock at top of sweep).
            // Match the design: SVG-space start = -225°, end = +45°.
            const float startAngle = juce::degreesToRadians (-225.0f);
            const float endAngle   = juce::degreesToRadians (   45.0f);
            const float valueAngle = startAngle + sliderPos * (endAngle - startAngle);

            // Track
            {
                juce::Path p;
                p.addCentredArc (cx, cy, radius, radius,
                                 0.0f, startAngle + juce::MathConstants<float>::halfPi,
                                 endAngle + juce::MathConstants<float>::halfPi, true);
                g.setColour (juce::Colour::fromFloatRGBA (1.0f, 1.0f, 1.0f, 0.07f));
                g.strokePath (p, juce::PathStrokeType (5.0f, juce::PathStrokeType::curved,
                                                              juce::PathStrokeType::rounded));
            }

            // Filled arc. dimOuterArc lets a knob (Speed under Vocal
            // Rider override, today) signal that its value isn't
            // currently driving anything — drop the fill alpha so the
            // arc reads as inactive without losing the position cue.
            const bool dimOuter = slider.getProperties().contains ("dimOuterArc")
                              && (int) slider.getProperties()["dimOuterArc"] != 0;
            const float dimAlpha = dimOuter ? 0.30f : 1.0f;
            const auto fillCol = slider.findColour (juce::Slider::rotarySliderFillColourId, true)
                                       .withMultipliedAlpha (dimAlpha);
            {
                juce::Path p;
                p.addCentredArc (cx, cy, radius, radius,
                                 0.0f, startAngle + juce::MathConstants<float>::halfPi,
                                 valueAngle + juce::MathConstants<float>::halfPi, true);
                g.setColour (fillCol);
                g.strokePath (p, juce::PathStrokeType (5.0f, juce::PathStrokeType::curved,
                                                              juce::PathStrokeType::rounded));
            }

            // Center disc
            const float innerR = radius * 0.52f;
            g.setColour (kCol_deepBlack);
            g.fillEllipse (cx - innerR, cy - innerR, innerR * 2.0f, innerR * 2.0f);

            // Subtle inner ring
            g.setColour (juce::Colour::fromFloatRGBA (1.0f, 1.0f, 1.0f, 0.04f));
            g.drawEllipse (cx - (innerR - 1.0f), cy - (innerR - 1.0f),
                           (innerR - 1.0f) * 2.0f, (innerR - 1.0f) * 2.0f, 1.0f);

            // Optional GR meter ring around the center disc.
            //
            // Mode 1 — bottom-up magnitude fill ("grAmount" property).
            // Used by Vari Comp and Pull. Single direction, color from
            // "grColour". A full sweep represents the meter's ceiling.
            //
            // Mode 2 — bidirectional signed fill ("grAmountBoost" +
            // "grAmountCut" properties). Used by Range. Anchors at
            // 12 o'clock (centre of the visible arc); CW = sage (boost),
            // CCW = coral (cut). Tan ticks at the absolute extents mark
            // the maximum AGC authority at full Range.
            const auto& props = slider.getProperties();
            const float ringR = innerR + 4.0f;
            const float ringStartA = startAngle + juce::MathConstants<float>::halfPi;
            const float ringEndA   = endAngle   + juce::MathConstants<float>::halfPi;

            const bool bidirectional = props.contains ("grAmountBoost")
                                    || props.contains ("grAmountCut");

            if (props.contains ("grAmount") && ! bidirectional)
            {
                const float grNorm = juce::jlimit (0.0f, 1.0f,
                                                   (float) (double) props["grAmount"]);

                const float ringValueA = ringStartA + grNorm * (ringEndA - ringStartA);

                // Track (faint white) — drawn always so the empty ring
                // shape reads even at zero GR.
                {
                    juce::Path track;
                    track.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                         ringStartA, ringEndA, true);
                    g.setColour (juce::Colour::fromFloatRGBA (1.0f, 1.0f, 1.0f, 0.05f));
                    g.strokePath (track, juce::PathStrokeType (4.0f,
                                                                juce::PathStrokeType::curved,
                                                                juce::PathStrokeType::rounded));
                }

                if (grNorm > 0.005f)
                {
                    const auto grCol = juce::Colour::fromString (
                        props["grColour"].toString());

                    juce::Path fill;
                    fill.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                         ringStartA, ringValueA, true);
                    g.setColour (grCol);
                    g.strokePath (fill, juce::PathStrokeType (4.0f,
                                                               juce::PathStrokeType::curved,
                                                               juce::PathStrokeType::rounded));
                }

                // Peak-hold trail — lighter version of grColour from
                // the live value up to the held peak (Kotelnikov-style
                // high-water mark). Drawn after the solid fill so the
                // trail sits "above" the current GR position.
                if (props.contains ("grPeakHold"))
                {
                    const float peakNorm = juce::jlimit (0.0f, 1.0f,
                        (float) (double) props["grPeakHold"]);
                    if (peakNorm > grNorm + 0.005f)
                    {
                        const auto grCol = juce::Colour::fromString (
                            props["grColour"].toString());
                        const float peakValueA = ringStartA
                                               + peakNorm * (ringEndA - ringStartA);

                        juce::Path peak;
                        peak.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                             ringValueA, peakValueA, true);
                        g.setColour (grCol.withMultipliedAlpha (0.35f));
                        g.strokePath (peak, juce::PathStrokeType (4.0f,
                                                                   juce::PathStrokeType::curved,
                                                                   juce::PathStrokeType::rounded));
                    }
                }
            }
            else if (bidirectional)
            {
                const float grBoost = juce::jlimit (0.0f, 1.0f,
                    props.contains ("grAmountBoost")
                        ? (float) (double) props["grAmountBoost"] : 0.0f);
                const float grCut = juce::jlimit (0.0f, 1.0f,
                    props.contains ("grAmountCut")
                        ? (float) (double) props["grAmountCut"] : 0.0f);

                // Centre of the visible arc — 12 o'clock — is the midpoint
                // between ringStartA (7:30) and ringEndA (4:30).
                const float ringCentreA = 0.5f * (ringStartA + ringEndA);
                const float halfSweep   = 0.5f * (ringEndA - ringStartA);

                // Track behind both halves so the empty arc shape reads.
                {
                    juce::Path track;
                    track.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                         ringStartA, ringEndA, true);
                    g.setColour (juce::Colour::fromFloatRGBA (1.0f, 1.0f, 1.0f, 0.05f));
                    g.strokePath (track, juce::PathStrokeType (4.0f,
                                                                juce::PathStrokeType::curved,
                                                                juce::PathStrokeType::rounded));
                }

                // Optional ghost arcs — drawn under the solid fill in a
                // dim version of the same colour. Used by Pull to show
                // what the AGC *wants* to do (natural GR, before Pull
                // throttling) vs what's *actually* applied (the solid
                // arc on top). The visible gap between ghost and solid
                // = the amount Pull is currently holding back. Range
                // doesn't set these properties, so it draws as before.
                const float ghostBoost = juce::jlimit (0.0f, 1.0f,
                    props.contains ("ghostBoost")
                        ? (float) (double) props["ghostBoost"] : 0.0f);
                const float ghostCut = juce::jlimit (0.0f, 1.0f,
                    props.contains ("ghostCut")
                        ? (float) (double) props["ghostCut"] : 0.0f);

                if (ghostBoost > 0.005f)
                {
                    const float endA = ringCentreA + ghostBoost * halfSweep;
                    juce::Path fill;
                    fill.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                         ringCentreA, endA, true);
                    g.setColour (juce::Colour::fromString (
                        props.contains ("grColourBoost")
                            ? props["grColourBoost"].toString()
                            : juce::String ("ff83ada3")).withAlpha (0.28f));
                    g.strokePath (fill, juce::PathStrokeType (4.0f,
                                                               juce::PathStrokeType::curved,
                                                               juce::PathStrokeType::rounded));
                }
                if (ghostCut > 0.005f)
                {
                    const float endA = ringCentreA - ghostCut * halfSweep;
                    juce::Path fill;
                    fill.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                         endA, ringCentreA, true);
                    g.setColour (juce::Colour::fromString (
                        props.contains ("grColourCut")
                            ? props["grColourCut"].toString()
                            : juce::String ("ffe55a53")).withAlpha (0.28f));
                    g.strokePath (fill, juce::PathStrokeType (4.0f,
                                                               juce::PathStrokeType::curved,
                                                               juce::PathStrokeType::rounded));
                }

                // Boost (CW from centre) — sage.
                if (grBoost > 0.005f)
                {
                    const float endA = ringCentreA + grBoost * halfSweep;
                    juce::Path fill;
                    fill.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                         ringCentreA, endA, true);
                    g.setColour (juce::Colour::fromString (
                        props.contains ("grColourBoost")
                            ? props["grColourBoost"].toString()
                            : juce::String ("ff83ada3")));   // brand sage
                    g.strokePath (fill, juce::PathStrokeType (4.0f,
                                                               juce::PathStrokeType::curved,
                                                               juce::PathStrokeType::rounded));
                }

                // Cut (CCW from centre) — coral.
                if (grCut > 0.005f)
                {
                    const float endA = ringCentreA - grCut * halfSweep;
                    juce::Path fill;
                    fill.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                         endA, ringCentreA, true);
                    g.setColour (juce::Colour::fromString (
                        props.contains ("grColourCut")
                            ? props["grColourCut"].toString()
                            : juce::String ("ffe55a53")));   // brand coral
                    g.strokePath (fill, juce::PathStrokeType (4.0f,
                                                               juce::PathStrokeType::curved,
                                                               juce::PathStrokeType::rounded));
                }

                // Tick marks scale with the knob's authority. Position is
                // sent in via "tickPosBoost" / "tickPosCut" properties as
                // a 0..1 fraction of the half-sweep (defaults to 1.0 if
                // unset, i.e. full extent). White with moderate alpha.
                {
                    const float tickPosBoost = props.contains ("tickPosBoost")
                        ? juce::jlimit (0.0f, 1.0f, (float) (double) props["tickPosBoost"])
                        : 1.0f;
                    const float tickPosCut   = props.contains ("tickPosCut")
                        ? juce::jlimit (0.0f, 1.0f, (float) (double) props["tickPosCut"])
                        : 1.0f;
                    const float boostTickA = ringCentreA + tickPosBoost * halfSweep;
                    const float cutTickA   = ringCentreA - tickPosCut   * halfSweep;

                    g.setColour (juce::Colours::white.withAlpha (0.55f));
                    // Match the LUFS / Trim inner-ring tick geometry so
                    // the marker weight reads consistently across knobs.
                    constexpr float tickLen    = 7.0f;
                    constexpr float tickStroke = 2.0f;
                    auto drawTick = [&] (float angle)
                    {
                        const float ax = cx + (ringR - 1.0f) * std::cos (angle - juce::MathConstants<float>::halfPi);
                        const float ay = cy + (ringR - 1.0f) * std::sin (angle - juce::MathConstants<float>::halfPi);
                        const float bx = cx + (ringR + tickLen) * std::cos (angle - juce::MathConstants<float>::halfPi);
                        const float by = cy + (ringR + tickLen) * std::sin (angle - juce::MathConstants<float>::halfPi);
                        g.drawLine (ax, ay, bx, by, tickStroke);
                    };
                    if (tickPosBoost > 0.005f) drawTick (boostTickA);
                    if (tickPosCut   > 0.005f) drawTick (cutTickA);
                }
            }

            // Optional Input-Trim suggestion meter — bidirectional AGC-GR
            // EMA on the inner ring, anchored at 12 o'clock. Convention
            // matches the Range knob: boost (-GR) walks CW, cut (+GR)
            // walks CCW. Coral center tick marks 0 dB (the AGC is doing
            // Mirrors the LUFS bar's TRGT and DBIAS reference lines onto
            // the inner ring so the user can dial Input Trim to land the
            // IN-side short-term LUFS in either zone:
            //
            //   - Coral wash ±1.5 LU around 1:30 o'clock = TRGT zone
            //     (music landing spot). Solid coral tick at +45°.
            //   - Sage wash ±1.5 LU around (TRGT − DBIAS LU) = DBIAS
            //     zone (dialog landing spot). At default DBIAS = 7 the
            //     sage centre sits at 10:30 — symmetric around noon
            //     with the coral. Solid sage tick at the centre.
            //   - Cream fill anchored at the CCW endpoint, swept CW
            //     to the current IN-LUFS delta from TRGT. Reads as a
            //     traditional level meter wrapped on the arc: walks
            //     through the sage DBIAS zone as the signal rises,
            //     lands on the coral TRGT zone at IN = TRGT, continues
            //     past TRGT when IN exceeds it.
            //
            // Asymmetric scale: 90° per 7 LU (≈12.86°/LU). With TRGT
            // anchored at +45° on a 270° rotary sweep, the low side
            // gets the CCW half (≈14 LU before LOW fires) and the high
            // side gets the CW half (≈7 LU before HOT fires). More
            // resolution where the work happens — dialog lives below
            // TRGT, music usually within a few LU of TRGT, and you're
            // rarely 7 LU hot of target.
            if (props.contains ("trimInLufsDelta"))
            {
                constexpr float kAnglePerLu      = juce::MathConstants<float>::halfPi / 7.0f;   // 90°/7 LU
                constexpr float kTrgtAngleOffset = juce::MathConstants<float>::halfPi * 0.5f;   // +45° CW = 1:30
                constexpr float kZoneLu          = 1.5f;     // ±1.5 LU coral / sage washes
                constexpr float kLowThreshLu     = -14.0f;   // fill pegs at CCW endpoint here
                constexpr float kHotThreshLu     = +7.0f;    // fill pegs at CW endpoint here

                const float deltaLu = (float) (double) props["trimInLufsDelta"];
                const float dbiasLu = props.contains ("trimDbiasLu")
                    ? (float) (double) props["trimDbiasLu"] : 0.0f;

                const float ringCentreA = 0.5f * (ringStartA + ringEndA);
                const float trgtA       = ringCentreA + kTrgtAngleOffset;

                auto luToA = [&] (float lu)
                {
                    return juce::jlimit (ringStartA, ringEndA,
                                         trgtA + lu * kAnglePerLu);
                };

                // Track behind the meter so the empty arc reads.
                {
                    juce::Path track;
                    track.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                         ringStartA, ringEndA, true);
                    g.setColour (juce::Colour::fromFloatRGBA (1.0f, 1.0f, 1.0f, 0.05f));
                    g.strokePath (track, juce::PathStrokeType (4.0f,
                                                                juce::PathStrokeType::curved,
                                                                juce::PathStrokeType::rounded));
                }

                // Cream fill — single sweep from the full-CCW endpoint
                // (−kScaleLu) up to the current IN-LUFS delta. Reads as
                // a traditional level meter wrapped on the arc: empty
                // when input is far below TRGT, walks through the sage
                // DBIAS zone as the signal rises, lands at noon when
                // IN = TRGT, continues past noon when IN exceeds TRGT.
                // Drawn before the target washes so the coral/sage
                // zones sit on top of the fill — same layering as the
                // ticks — and remain visible as the fill passes through.
                if (deltaLu > kLowThreshLu + 0.05f)
                {
                    const float endA = luToA (deltaLu);
                    juce::Path fill;
                    fill.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                        ringStartA, endA, true);
                    g.setColour (kCol_brandCream.withAlpha (0.85f));
                    g.strokePath (fill, juce::PathStrokeType (4.0f,
                                                               juce::PathStrokeType::curved,
                                                               juce::PathStrokeType::rounded));
                }

                // Sage DBIAS wash — ±1.5 LU around (noon − DBIAS). Drawn
                // before the coral wash so when the two collide at small
                // DBIAS values, coral wins the Z order (TRGT is the
                // primary anchor; DBIAS sits underneath). Negative LU
                // values place the zone CCW of noon. Hidden only when
                // DBIAS is essentially zero — matches the LUFS bar's
                // own DBIAS-line threshold.
                const bool showDbiasZone = dbiasLu > 0.1f;
                if (showDbiasZone)
                {
                    juce::Path dbiasZone;
                    dbiasZone.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                             luToA (-(dbiasLu + kZoneLu)),
                                             luToA (-(dbiasLu - kZoneLu)),
                                             true);
                    g.setColour (kCol_brandSage.withAlpha (0.55f));
                    g.strokePath (dbiasZone, juce::PathStrokeType (6.0f,
                                                                   juce::PathStrokeType::curved,
                                                                   juce::PathStrokeType::rounded));
                }

                // Coral TRGT wash — ±1.5 LU around noon. Always on top.
                {
                    juce::Path trgtZone;
                    trgtZone.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                            luToA (-kZoneLu), luToA (+kZoneLu),
                                            true);
                    g.setColour (kCol_brandCoral.withAlpha (0.55f));
                    g.strokePath (trgtZone, juce::PathStrokeType (6.0f,
                                                                  juce::PathStrokeType::curved,
                                                                  juce::PathStrokeType::rounded));
                }

                // Same tick geometry the other inner-ring meters use so
                // marker weights read consistently across knobs.
                constexpr float trimTickLen    = 7.0f;
                constexpr float trimTickStroke = 2.0f;
                auto drawTick = [&] (float angle, juce::Colour col)
                {
                    const float ax = cx + (ringR - 1.0f) * std::cos (angle - juce::MathConstants<float>::halfPi);
                    const float ay = cy + (ringR - 1.0f) * std::sin (angle - juce::MathConstants<float>::halfPi);
                    const float bx = cx + (ringR + trimTickLen) * std::cos (angle - juce::MathConstants<float>::halfPi);
                    const float by = cy + (ringR + trimTickLen) * std::sin (angle - juce::MathConstants<float>::halfPi);
                    g.setColour (col);
                    g.drawLine (ax, ay, bx, by, trimTickStroke);
                };

                drawTick (trgtA, kCol_brandCoral.withAlpha (0.95f));
                if (showDbiasZone)
                    drawTick (luToA (-dbiasLu), kCol_brandSage.withAlpha (0.95f));

                // Off-scale callouts — when IN LUFS sits beyond the
                // visible window the cream fill disappears entirely
                // and the operator gets no feedback. Show a soft sage
                // "LOW" glow (delta < kLowThreshLu) or coral "HOT"
                // glow (delta > kHotThreshLu) in the centre disc,
                // pulsing at 1.5 Hz so the user knows there's something
                // to act on. Driven by two props set from the editor's
                // timer:
                //   trimOffScale     0 = normal, 1 = LOW, 2 = HOT
                //   trimOffScaleFade 0..1 — fade-in/out envelope so
                //                          the indicator doesn't pop
                const int   offScale = props.contains ("trimOffScale")
                    ? (int) props["trimOffScale"] : 0;
                const float fade     = props.contains ("trimOffScaleFade")
                    ? (float) (double) props["trimOffScaleFade"] : 0.0f;
                if (offScale != 0 && fade > 0.01f)
                {
                    const auto baseCol = (offScale == 1) ? kCol_brandSage
                                                         : kCol_brandCoral;
                    const auto label   = (offScale == 1) ? "LOW" : "HOT";

                    // 0.5 Hz sine pulse — 2 s period, slow breathe.
                    const double ms    = (double) juce::Time::getMillisecondCounter();
                    const float  pulse = 0.5f + 0.5f * (float) std::sin (
                        ms * 0.5e-3 * juce::MathConstants<double>::twoPi);
                    // Dimmer than the original 0.30..0.85 / 0.55..0.95
                    // ranges — drops the peak by ~25 % so the glow sits
                    // back into the centre disc instead of dominating.
                    // Multiplied by the fade envelope so the indicator
                    // ramps in/out rather than popping.
                    const float glowA = (0.22f + 0.40f * pulse) * fade;
                    const float textA = (0.48f + 0.32f * pulse) * fade;

                    const float glowR = innerR * 0.95f;
                    juce::ColourGradient grad (
                        baseCol.withAlpha (glowA),
                        cx, cy,
                        baseCol.withAlpha (0.0f),
                        cx + glowR, cy,
                        true);
                    g.setGradientFill (grad);
                    g.fillEllipse (cx - glowR, cy - glowR, glowR * 2.0f, glowR * 2.0f);

                    g.setColour (kCol_brandCream.withAlpha (textA));
                    auto lf = sansFont (13.5f, true);
                    lf.setExtraKerningFactor (0.12f);
                    g.setFont (lf);
                    g.drawText (label,
                                juce::Rectangle<float> (cx - innerR, cy - 9.0f,
                                                        innerR * 2.0f, 18.0f),
                                juce::Justification::centred);
                }
            }

            // Optional gate-active indicator — soft sage gradient in the
            // centre disc that turns on when the AGC is gated. Mirrors
            // the LUFS bar's gate-active tint with the same gradient
            // softness as the Vari Sat saturation glow. Read as int to
            // avoid juce::var's `operator bool()` quirk (which can
            // return whether the var is defined rather than the stored
            // bool value depending on JUCE version).
            if (props.contains ("gateActive") && (int) props["gateActive"] != 0)
            {
                // Match the other centre-disc glow disks (Vari Sat,
                // Speed, Pull) so all four read as the same family of
                // visual feedback. Gate is a binary state (on / off)
                // rather than a continuous intensity, so the centre
                // alpha is parked at ~0.65 — toward the upper half of
                // the other glows' 0.05..0.85 range so the gate-active
                // signal reads as positive activity, not background.
                const float glowR = innerR * 0.95f;
                juce::ColourGradient grad (
                    kCol_gateBright.withAlpha (0.65f),
                    cx, cy,
                    kCol_gateBright.withAlpha (0.0f),
                    cx + glowR, cy,
                    true);
                g.setGradientFill (grad);
                g.fillEllipse (cx - glowR, cy - glowR, glowR * 2.0f, glowR * 2.0f);
            }

            // Optional LUFS-bar inner ring — a smaller version of the main
            // LUFS meter mapped onto the inner ring. Tan fill from the
            // bottom of the visible arc up to the current LUFS value;
            // coral tick marks the user's target; teal tick marks the
            // DBIAS line (target − Dialog Bias). Used by Target LUFS so
            // the user can see live LUFS, target, and DBIAS at a glance
            // on the knob itself.
            if (props.contains ("lufsValue"))
            {
                constexpr float kLufsBottomVal = -60.0f;
                constexpr float kLufsTopVal    =   0.0f;
                auto lufsToA = [&] (float lu)
                {
                    const float t = juce::jlimit (0.0f, 1.0f,
                        (lu - kLufsBottomVal) / (kLufsTopVal - kLufsBottomVal));
                    return ringStartA + t * (ringEndA - ringStartA);
                };

                // Track behind the fill — same faint white as other
                // inner-ring meters, so the empty arc reads.
                {
                    juce::Path track;
                    track.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                         ringStartA, ringEndA, true);
                    g.setColour (juce::Colour::fromFloatRGBA (1.0f, 1.0f, 1.0f, 0.05f));
                    g.strokePath (track, juce::PathStrokeType (4.0f,
                                                                juce::PathStrokeType::curved,
                                                                juce::PathStrokeType::rounded));
                }

                const float lufsValue = (float) (double) props["lufsValue"];
                if (lufsValue > kLufsBottomVal + 0.5f)
                {
                    const float currentA = lufsToA (lufsValue);
                    juce::Path fill;
                    fill.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                         ringStartA, currentA, true);
                    g.setColour (kCol_brandTan.withAlpha (0.85f));
                    g.strokePath (fill, juce::PathStrokeType (4.0f,
                                                               juce::PathStrokeType::curved,
                                                               juce::PathStrokeType::rounded));
                }

                // Tick helper for the LUFS markers — same geometry as
                // the bidirectional knob ticks, slightly longer and
                // thicker for visibility against the tan fill.
                constexpr float lufsTickLen    = 7.0f;
                constexpr float lufsTickStroke = 2.0f;
                auto drawLufsTick = [&] (float angle, juce::Colour c)
                {
                    const float ax = cx + (ringR - 1.0f) * std::cos (angle - juce::MathConstants<float>::halfPi);
                    const float ay = cy + (ringR - 1.0f) * std::sin (angle - juce::MathConstants<float>::halfPi);
                    const float bx = cx + (ringR + lufsTickLen) * std::cos (angle - juce::MathConstants<float>::halfPi);
                    const float by = cy + (ringR + lufsTickLen) * std::sin (angle - juce::MathConstants<float>::halfPi);
                    g.setColour (c);
                    g.drawLine (ax, ay, bx, by, lufsTickStroke);
                };

                if (props.contains ("lufsTarget"))
                    drawLufsTick (lufsToA ((float) (double) props["lufsTarget"]),
                                  kCol_brandCoral.withAlpha (0.9f));

                if (props.contains ("lufsDbias"))
                    drawLufsTick (lufsToA ((float) (double) props["lufsDbias"]),
                                  kCol_brandSage);   // match DBIAS column meter exactly
            }

            // Optional centre-disc glow — radial gradient driven by a
            // 0..1 intensity. Signals "this knob is doing work right
            // now". Used by Vari Sat (saturation amount, coral) and by
            // Speed / Pull, both of which are sign-aware: coral while
            // the AGC is cutting, sage while boosting, so the user can
            // see at a glance which direction the AGC is leaning.
            auto drawCentreGlow = [&] (float glow, juce::Colour col)
            {
                if (glow <= 0.005f) return;
                const float glowR = innerR * 0.95f;
                juce::ColourGradient grad (
                    col.withAlpha (juce::jmin (0.85f, glow * 0.85f + 0.05f)),
                    cx, cy,
                    col.withAlpha (0.0f),
                    cx + glowR, cy,
                    true);
                g.setGradientFill (grad);
                g.fillEllipse (cx - glowR, cy - glowR, glowR * 2.0f, glowR * 2.0f);
            };

            if (props.contains ("saturationGlow"))
            {
                const auto col = props.contains ("saturationGlowColour")
                    ? juce::Colour::fromString (props["saturationGlowColour"].toString())
                    : kCol_brandCoral;
                drawCentreGlow (juce::jlimit (0.0f, 1.0f,
                    (float) (double) props["saturationGlow"]), col);
            }

            if (props.contains ("speedMotion"))
            {
                const auto col = props.contains ("speedMotionColour")
                    ? juce::Colour::fromString (props["speedMotionColour"].toString())
                    : kCol_brandCoral;
                drawCentreGlow (juce::jlimit (0.0f, 1.0f,
                    (float) (double) props["speedMotion"]), col);
            }

            if (props.contains ("pullActivity"))
            {
                const auto col = props.contains ("pullActivityColour")
                    ? juce::Colour::fromString (props["pullActivityColour"].toString())
                    : kCol_brandCoral;
                drawCentreGlow (juce::jlimit (0.0f, 1.0f,
                    (float) (double) props["pullActivity"]), col);
            }

            // Dot indicator
            const float dotR = 2.5f;
            const float dr   = radius - 3.0f;
            const float dx   = cx + dr * std::cos (valueAngle);
            const float dy   = cy + dr * std::sin (valueAngle);
            g.setColour (fillCol);
            g.fillEllipse (dx - dotR, dy - dotR, dotR * 2.0f, dotR * 2.0f);
        }

        // Pill button — outlined when off, filled when on. Each button picks
        // its own brand colour (defaults to coral for back-compat with the
        // Bypass pill) and supplies its own label via getButtonText(). The
        // Bypass pill uniquely swaps "BYPASS" → "BYPASSED" when active to
        // signal that audio is *currently* bypassed; other pills just show
        // their button text uppercased.
        void drawToggleButton (juce::Graphics& g, juce::ToggleButton& b,
                               bool shouldDrawButtonAsHighlighted,
                               bool shouldDrawButtonAsDown) override
        {
            const auto bounds = b.getLocalBounds().toFloat().reduced (0.75f);
            const float radius = bounds.getHeight() * 0.5f;
            const bool  on     = b.getToggleState();

            // buttonOnColourId is the per-button brand-colour override. If the
            // caller didn't specify it, fall back to coral (the original
            // Bypass-pill colour). Stroke is always opaque so the outline
            // reads cleanly even when the fill alpha is low (off state).
            const bool hasCustom = b.isColourSpecified (juce::TextButton::buttonOnColourId);
            const auto stroke    = hasCustom
                ? b.findColour (juce::TextButton::buttonOnColourId).withAlpha (1.0f)
                : kCol_brandCoral;
            const auto fill = on ? stroke : stroke.withAlpha (0.08f);
            const auto text = on ? kCol_brandCream : stroke;

            auto fillCol = fill;
            if      (shouldDrawButtonAsDown)        fillCol = fill.darker (0.15f);
            else if (shouldDrawButtonAsHighlighted) fillCol = fill.brighter (0.10f);

            g.setColour (fillCol);
            g.fillRoundedRectangle (bounds, radius);

            g.setColour (stroke);
            g.drawRoundedRectangle (bounds, radius, 1.5f);

            g.setColour (text);
            auto f = sansFont (12.75f, true);
            f.setExtraKerningFactor (0.10f);
            g.setFont (f);

            const auto raw = b.getButtonText();
            const auto label = (raw == "Bypass" && on) ? juce::String ("BYPASSED")
                             : (raw == "Lock"   && on) ? juce::String ("LOCKED")
                             : raw.toUpperCase();
            g.drawText (label, bounds.toNearestInt(), juce::Justification::centred);
        }

        // Force the slider's text-box font to mono so the value reads as instrument.
        juce::Font getLabelFont (juce::Label& l) override
        {
            if (auto* parent = l.getParentComponent())
                if (dynamic_cast<juce::Slider*> (parent) != nullptr)
                    return monoFont (16.0f);
            return juce::LookAndFeel_V4::getLabelFont (l);
        }
    };

    // Apply per-knob arc color and standard slider styling.
    void styleKnob (juce::Slider& s, juce::Colour arcColour)
    {
        s.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        s.setRotaryParameters (juce::degreesToRadians (-135.0f),
                               juce::degreesToRadians ( 135.0f), true);
        s.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 100, 26);
        s.setColour (juce::Slider::rotarySliderFillColourId, arcColour);
        s.setColour (juce::Slider::textBoxBackgroundColourId, kCol_deepBlack);
        s.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        s.setColour (juce::Slider::textBoxTextColourId, kCol_midText);
    }

    // Knob labels sit *below* the slider's text-box value. We position them
    // manually in resized() — attachToComponent() always places labels above,
    // which would invert the design.
    void styleLabel (juce::Label& l, const juce::String& text)
    {
        auto f = sansFontMedium (16.5f);
        f.setExtraKerningFactor (0.06f);
        l.setText (text.toUpperCase(), juce::dontSendNotification);
        l.setJustificationType (juce::Justification::centred);
        l.setColour (juce::Label::textColourId, kCol_knobLabel);
        l.setFont (f);
    }
}

// ─────────────────────────────────────────────────────────────────────────────

LivestreamLevelerEditor::LivestreamLevelerEditor (LivestreamLevelerProcessor& p)
    : AudioProcessorEditor (&p), proc (p),
      brandLnF (std::make_unique<LivestreamLevelerLookAndFeel>())
{
    setLookAndFeel (brandLnF.get());

    setResizable (false, false);

    // Load the logo BEFORE setSize() so the first resized() pass sees a
    // valid image and can position header elements (the Vari-Mu pill, in
    // particular) relative to the logo's actual width. Otherwise resized()
    // computes logoW=0 and places things on top of where the logo will
    // eventually paint.
    logoImage = juce::ImageFileFormat::loadFrom (BinaryData::mkc_logo_png,
                                                 BinaryData::mkc_logo_pngSize);

    setSize (kWinW, kWinH);

    // ── Configure knobs with handoff color assignments ────────────────────
    // Color story:
    //   Sage  = setpoints / landmarks (set once per program, don't touch)
    //   Coral = effort / behavior     (how hard the processor works)
    //   Tan   = the perceptual layer  (Dialog Bias — alone, because it's the
    //                                  only knob that knows voice vs music)
    // Row 1 — Leveler (everything that shapes how the AGC behaves)
    styleKnob (inTrimKnob,    kCol_brandTan);
    styleKnob (targetKnob,    kCol_brandTan);
    styleKnob (rangeKnob,     kCol_brandTan);
    styleKnob (speedKnob,     kCol_brandTan);
    styleKnob (gateKnob,      kCol_brandSage);

    // Row 2 — Tweaks (perception + post-AGC processing)
    styleKnob (dialogBiasKnob, kCol_brandSage);
    styleKnob (depthKnob,     kCol_brandTan);
    styleKnob (glueKnob,      kCol_brandTan);
    styleKnob (variSatKnob,       kCol_brandTan);
    styleKnob (ceilingKnob,   kCol_brandTan);

    for (auto* s : { &inTrimKnob, &targetKnob, &rangeKnob, &speedKnob, &gateKnob,
                     &dialogBiasKnob, &depthKnob, &glueKnob, &variSatKnob, &ceilingKnob })
        addAndMakeVisible (*s);

    // Hover tooltips. Plain-English one-liners pulled from the user
    // guide — enough to orient a first-time user without making them
    // open the docs page.
    inTrimKnob    .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Input Trim — static gain at the front of the chain. "
                               "Lands the program in the AGC's working range. Watch the "
                               "inner ring's sage 0 to +3 dB sweet-spot arc.")));
    targetKnob    .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Target LUFS — the loudness the AGC drives toward. "
                               "−14 LUFS is a common streaming target. Drag the TRGT "
                               "line on the meter for a faster set.")));
    rangeKnob     .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Range — how far the AGC is allowed to move. 10 is full "
                               "broadcast authority (+12 / −24 dB); 0 freezes the AGC. "
                               "Inner ring shows live boost (sage) and cut (coral).")));
    depthKnob     .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Pull — how forcefully the AGC chases the target. Range "
                               "is how far it can move; Pull is how hard. 0 floats "
                               "freely; 10 locks tight. Default 7 fits most material.")));
    speedKnob     .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Speed — AGC attack and release. 0 is program-brick "
                               "(5 s / 8 s); 10 is responsive (200 ms / 700 ms). "
                               "Higher chases faster, lower is smoother.")));
    gateKnob      .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Floor — LUFS level below which the AGC stops "
                               "chasing. Prevents boosting noise floors. Safety net "
                               "for silence, not a noise gate.")));
    dialogBiasKnob.setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Dialog Bias — when the detector hears spoken dialog, "
                               "lowers the effective LUFS target by up to N LU so a "
                               "presenter doesn't punch over the music or crowd bed.")));
    glueKnob      .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Vari Comp — dual-detector compressor with a target-"
                               "relative threshold. Inner ring shows GR (full = −6 dB). "
                               "Auto makeup is always on. Character shifts with the "
                               "Vari Mode pill.")));
    variSatKnob   .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Vari Sat — asymmetric saturator after Vari Comp. Adds "
                               "2nd harmonic so perceived bass survives translation to "
                               "phones, laptops, and car dashboards.")));
    ceilingKnob   .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "True Peak — brickwall ceiling. Output never exceeds "
                               "this, measured in true-peak (ITU-R BS.1770-4). "
                               "−1.0 dBTP is safe for most streaming destinations.")));

    bypassButton  .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Bypass — passes audio through untouched.")));
    showModeButton.setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Show-mode Lock — locks every interactive control so a "
                               "tester or operator can't bump a setting mid-show.")));
    detailButton  .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "One Knob — hides every knob except Input Trim and "
                               "parks the rest at factory defaults. Toggle off to "
                               "reveal the full editor.")));

    addAndMakeVisible (bypassButton);

    // Vari Mode pill — click-to-cycle AUTO → MUSIC → DIALOG → AUTO,
    // centred between Vari Comp and Vari Sat since the same mode drives
    // both knobs as of v0.7.5. Text-only (icons retired); colour
    // coding does the heavy lifting — coral MUSIC, sage DIALOG, and
    // AUTO renders A/U coral and T/O sage so the bicolour spelling
    // signals "either music or dialog automatically." Param ID stays
    // "tandemMode" with indices 0=Auto / 1=Dialog / 2=Music for state
    // compat with saved presets/automation from v0.7.x.
    variModeButton = std::make_unique<VariModePill> (
        kCol_brandCoral, kCol_brandSage, kCol_brandCream, kCol_well);
    variModeButton->onClick = [this]
    {
        if (auto* tp = proc.apvts.getParameter ("tandemMode"))
        {
            const int curIdx = (int) (tp->getValue() * 2.0f + 0.5f);
            const int nxtIdx = (curIdx + 1) % 3;
            tp->beginChangeGesture();
            tp->setValueNotifyingHost (tp->convertTo0to1 ((float) nxtIdx));
            tp->endChangeGesture();
        }
    };
    variModeButton->setTooltip (juce::String (juce::CharPointer_UTF8 (
                                "Vari Mode — click to cycle AUTO / MUSIC / DIALOG. "
                                "AUTO lets the voice detector decide; MUSIC and "
                                "DIALOG force the endpoint. Drives both Vari Comp "
                                "and Vari Sat in lockstep.")));
    // Pill sits below the "Vari Comp" label, outside the glueKnob's
    // bounds — so it lives as a direct child of the editor, not the
    // slider. Bounds (editor-local) are set in resized() below.
    addAndMakeVisible (*variModeButton);

    // Vocal Rider — pill under the Speed knob, styled as a sibling of
    // the Vari Mode (AUTO) pill: cream outline, well-brightened fill,
    // sage "VOX" text. While engaged the processor uses fast
    // attack/release and forces Dialog comp mode regardless of the
    // user's tandemMode.
    vocalRiderButton = std::make_unique<VocalRiderPill> (
        kCol_brandSage, kCol_brandCream, kCol_well);
    vocalRiderButton->setTooltip (juce::String (juce::CharPointer_UTF8 (
                                  "Vox — swaps Speed for a fast attack/release "
                                  "pair (80 ms / 250 ms) and forces Vari Comp into "
                                  "Dialog. Use it for vocal-up moments; snaps back "
                                  "to your knob settings when off.")));
    addAndMakeVisible (*vocalRiderButton);

    // setSize() above triggered resized() before variModeButton existed,
    // so its `if (variModeButton)` block was skipped and the pill ended
    // up with default (0,0,0,0) bounds — invisible. Re-run resized() now
    // that the pill is in place so it gets its bounds set.
    resized();

    // Show-mode lock — toggle pill that intercepts mouse on every
    // interactive control while engaged. Teal so it reads as a different
    // category from the coral Bypass pill. Same drawToggleButton path as
    // Bypass (LookAndFeel handles the LOCK → LOCKED label swap).
    showModeButton.setColour (juce::TextButton::buttonOnColourId, kCol_brandTeal);
    showModeButton.onClick = [this]
    {
        showModeLocked = showModeButton.getToggleState();
        applyShowModeLock();
    };
    addAndMakeVisible (showModeButton);

    // One-knob toggle — pill in the header. ENGAGED (default) =
    // one-knob mode; UNLIT = all knobs + preset bar visible. Sage to
    // read as a third category alongside coral Bypass and teal Lock.
    detailButton.setColour (juce::TextButton::buttonOnColourId, kCol_brandSage);
    detailButton.onClick = [this]
    {
        // JUCE has already flipped the toggle state on click. Read
        // the post-click state: TRUE means the user just engaged
        // one-knob mode (and we need to confirm the param reset);
        // FALSE means they just left it (no confirm needed — knobs
        // appear at their current values, which were defaults).
        const bool wantsOneKnob = detailButton.getToggleState();
        if (wantsOneKnob)
        {
            // Snap visual back to "off" until the user confirms;
            // promptEnterOneKnobMode restores it on confirm.
            detailButton.setToggleState (false, juce::dontSendNotification);
            promptEnterOneKnobMode();
        }
        else
        {
            proc.apvts.getParameter ("oneKnobMode")->setValueNotifyingHost (0.0f);
        }
    };
    addAndMakeVisible (detailButton);

    // Preset bar — visually matches the prior combobox, but click opens
    // a custom PopupMenu so we can group factory / user presets with
    // separators and append Save As / Rename / Delete commands.
    presetMgr = std::make_unique<mkc::PresetManager> (proc.apvts);
    presetBar.setColours (kCol_brandTeal.withAlpha (0.20f),
                          kCol_border,
                          kCol_brandCream,
                          kCol_brandCream.withAlpha (0.65f));
    presetBar.onClick = [this] { showPresetMenu(); };
    addAndMakeVisible (presetBar);
    refreshPresetBar();

    // ── Master EQ drawer controls ─────────────────────────────────────────
    // Gain rings track the band's mode — sage for shelf / wide, coral for
    // peak / narrow — driven by updateEqGainColours(). Frequency rings are
    // tan, matching the Vari Comp / Vari Sat / True Peak knobs. Frequencies
    // are continuous and log-swept; the text-box reads in Hz / kHz.
    styleKnob (eqLowGainKnob,  kCol_brandSage);
    styleKnob (eqMidGainKnob,  kCol_brandSage);
    styleKnob (eqHighGainKnob, kCol_brandSage);
    styleKnob (eqLowFreqKnob,  kCol_brandTan);
    styleKnob (eqMidFreqKnob,  kCol_brandTan);
    styleKnob (eqHighFreqKnob, kCol_brandTan);

    auto styleFreqKnob = [] (juce::Slider& s)
    {
        // Read-only text-box: the value comes from the host param's display
        // string (Hz / kHz), so we mirror that formatting here.
        s.setTextBoxStyle (juce::Slider::TextBoxBelow, true, 100, 26);
        s.textFromValueFunction = [] (double hz)
        {
            return hz < 1000.0 ? juce::String (juce::roundToInt (hz)) + " Hz"
                               : juce::String (hz / 1000.0, hz < 10000.0 ? 2 : 1) + " kHz";
        };
    };
    styleFreqKnob (eqLowFreqKnob);
    styleFreqKnob (eqMidFreqKnob);
    styleFreqKnob (eqHighFreqKnob);

    eqLowGainKnob .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "EQ Low — ±6 dB. Low shelf, or a peaking bell when "
                               "LOW PEAK is lit. Sweepable 30 Hz – 1 kHz.")));
    eqMidGainKnob .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "EQ Mid — ±6 dB parametric bell. Sweepable 100 Hz – "
                               "10 kHz; NARROW tightens the Q.")));
    eqHighGainKnob.setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "EQ High — ±6 dB. High shelf, or a peaking bell when "
                               "HIGH PEAK is lit. Sweepable 500 Hz – 16 kHz.")));
    eqLowFreqKnob .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Low band frequency — 30 Hz to 1 kHz, log sweep.")));
    eqMidFreqKnob .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Mid bell centre frequency — 100 Hz to 10 kHz, log sweep.")));
    eqHighFreqKnob.setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "High band frequency — 500 Hz to 16 kHz, log sweep.")));

    for (auto* s : { &eqLowGainKnob, &eqMidGainKnob, &eqHighGainKnob,
                     &eqLowFreqKnob, &eqMidFreqKnob, &eqHighFreqKnob })
        addAndMakeVisible (*s);

    // Band mode pills — between each band's gain and frequency knobs, styled
    // as siblings of the AUTO / VOX pills. They show the live mode: Low/High
    // read SHELF (default) ↔ PEAK; Mid reads WIDE (default) ↔ NARROW.
    auto styleModePill = [this] (EqModePill& b, const juce::String& offText,
                                 const juce::String& onText, const juce::String& tip)
    {
        b.configure (offText, onText, kCol_brandSage, kCol_brandCoral, kCol_brandCream, kCol_well);
        b.setClickingTogglesState (true);
        b.setTooltip (tip);
        addAndMakeVisible (b);
    };
    styleModePill (eqLowModeBtn, "SHELF", "PEAK",
                   juce::String (juce::CharPointer_UTF8 (
                       "Low band shape — SHELF or PEAK (a bell). Click to switch.")));
    styleModePill (eqHighModeBtn, "SHELF", "PEAK",
                   juce::String (juce::CharPointer_UTF8 (
                       "High band shape — SHELF or PEAK (a bell). Click to switch.")));
    styleModePill (eqMidQBtn, "WIDE", "NARROW",
                   juce::String (juce::CharPointer_UTF8 (
                       "Mid bell width — WIDE or NARROW Q. Click to switch.")));

    // Labels — positioned manually in resized() so they sit below value text.
    styleLabel (inTrimLbl,    "Input Trim");
    styleLabel (targetLbl,    "Target LUFS");
    styleLabel (rangeLbl,     "Range");
    styleLabel (speedLbl,     "Speed");
    styleLabel (gateLbl,      "Floor");

    styleLabel (dialogBiasLbl, "Dialog Bias");
    styleLabel (depthLbl,     "Pull");
    styleLabel (glueLbl,      "Vari Comp");
    styleLabel (variSatLbl,       "Vari Sat");
    styleLabel (ceilingLbl,   "True Peak");

    for (auto* l : { &inTrimLbl, &targetLbl, &rangeLbl, &speedLbl, &gateLbl,
                     &dialogBiasLbl, &depthLbl, &glueLbl, &variSatLbl, &ceilingLbl })
        addAndMakeVisible (*l);

    styleLabel (eqLowLbl,  "Low");
    styleLabel (eqMidLbl,  "Mid");
    styleLabel (eqHighLbl, "High");
    for (auto* l : { &eqLowLbl, &eqMidLbl, &eqHighLbl })
        addAndMakeVisible (*l);

    // APVTS attachments — preserve existing parameter IDs for state compat.
    inTrimAtt    = std::make_unique<SAttach>(p.apvts, "inTrim",    inTrimKnob);
    targetAtt    = std::make_unique<SAttach>(p.apvts, "target",    targetKnob);
    rangeAtt     = std::make_unique<SAttach>(p.apvts, "agcRange",  rangeKnob);
    glueAtt      = std::make_unique<SAttach>(p.apvts, "glue",      glueKnob);

    dialogBiasAtt = std::make_unique<SAttach>(p.apvts, "voiceBias", dialogBiasKnob);  // legacy id, kept for state compat
    speedAtt     = std::make_unique<SAttach>(p.apvts, "speed",     speedKnob);
    depthAtt     = std::make_unique<SAttach>(p.apvts, "depth",     depthKnob);
    gateAtt      = std::make_unique<SAttach>(p.apvts, "gate",      gateKnob);
    ceilingAtt   = std::make_unique<SAttach>(p.apvts, "ceiling",   ceilingKnob);
    variSatAtt   = std::make_unique<SAttach>(p.apvts, "pop",       variSatKnob);

    eqLowGainAtt  = std::make_unique<SAttach>(p.apvts, "eqLowGain",  eqLowGainKnob);
    eqMidGainAtt  = std::make_unique<SAttach>(p.apvts, "eqMidGain",  eqMidGainKnob);
    eqHighGainAtt = std::make_unique<SAttach>(p.apvts, "eqHighGain", eqHighGainKnob);
    eqLowFreqAtt  = std::make_unique<SAttach>(p.apvts, "eqLowFreq",  eqLowFreqKnob);
    eqMidFreqAtt  = std::make_unique<SAttach>(p.apvts, "eqMidFreq",  eqMidFreqKnob);
    eqHighFreqAtt = std::make_unique<SAttach>(p.apvts, "eqHighFreq", eqHighFreqKnob);
    eqLowModeAtt  = std::make_unique<BAttach>(p.apvts, "eqLowMode",  eqLowModeBtn);
    eqHighModeAtt = std::make_unique<BAttach>(p.apvts, "eqHighMode", eqHighModeBtn);
    eqMidQAtt     = std::make_unique<BAttach>(p.apvts, "eqMidQ",     eqMidQBtn);

    bypassAtt    = std::make_unique<BAttach>(p.apvts, "bypass",    bypassButton);
    vocalRiderAtt = std::make_unique<BAttach>(p.apvts, "vocalRider", *vocalRiderButton);

    overlay.setExpirationDateText (mkc::beta::expirationDisplayDate());
    overlay.onActivate = [this] (const juce::String& key) -> bool
    {
        const auto result = proc.tryActivate (key);
        if (! result.ok)
        {
            overlay.setLastErrorMessage (result.errorMessage);
            return false;
        }

        userInvokedActivation = false;
        syncOverlayState();
        repaint();
        return true;
    };
    overlay.onCancel = [this]
    {
        userInvokedActivation = false;
        syncOverlayState();
        repaint();
    };

    // Cream "Activate" pill on the right side of the AGC / Gain Activity
    // banner. Far more discoverable than burying the affordance in the
    // header tag. Visible only while unlicensed + in-demo; once licensed
    // (or the demo expires, at which point the overlay takes over), the
    // pill is hidden by syncOverlayState.
    activatePillBtn = std::make_unique<ActivatePill>();
    activatePillBtn->setMouseCursor (juce::MouseCursor::PointingHandCursor);
    activatePillBtn->setTooltip (juce::String (juce::CharPointer_UTF8 (
                                 "Activate your license")));
    activatePillBtn->onClick = [this]
    {
        userInvokedActivation = true;
        syncOverlayState();
    };
    addChildComponent (*activatePillBtn);
    addAndMakeVisible (overlay);
    overlay.setBounds (0, 0, kWinW, kWinH);
    overlay.toFront (false);

    // setSize() at the top of the ctor fires resized() before any of
    // the late-constructed children (overlay, activatePillBtn, etc)
    // existed — re-run it now so they get real bounds.
    resized();
    syncOverlayState();

    // Apply one-knob mode at construction so a fresh instance boots
    // with knobs hidden / Detail toggle dim. The timerCallback keeps
    // it in sync if the param changes later.
    applyOneKnobMode (proc.apvts.getRawParameterValue ("oneKnobMode")->load() > 0.5f);

    // Match each EQ gain ring to its band's restored mode before first paint.
    updateEqGainColours();

    startTimerHz (30);
}

LivestreamLevelerEditor::~LivestreamLevelerEditor()
{
    setLookAndFeel (nullptr);
}

// ─────────────────────────────────────────────────────────────────────────────

void LivestreamLevelerEditor::paint (juce::Graphics& g)
{
    g.fillAll (kCol_nearBlack);

    // ── Header ────────────────────────────────────────────────────────────
    {
        // Title — vertically centered within the header
        const auto titleFont = sansFontMedium (38.5f);
        g.setColour (kCol_brandCream);
        g.setFont (titleFont);
        g.drawText ("Livestream Leveler",
                    juce::Rectangle<int> (kPadX, 0, 480, kHeaderH),
                    juce::Justification::centredLeft);

        // Build/version string — right of the title, dim. Picks up
        // JucePlugin_VersionString which JUCE derives from the project()
        // VERSION in CMakeLists.txt. Lets a tester read off "v0.1.1" from
        // a screenshot without having to dig in the DAW's plugin manager.
        {
            const int titleW = titleFont.getStringWidth ("Livestream Leveler");
            auto vf = sansFont (12.5f, true);
            vf.setExtraKerningFactor (0.06f);
            g.setColour (kCol_dimText);
            g.setFont (vf);
            g.drawText ("v" + juce::String (JucePlugin_VersionString),
                        juce::Rectangle<int> (kPadX + titleW + 14, 0, 120, kHeaderH),
                        juce::Justification::centredLeft);
        }

        // Licensed line / demo countdown — sits below the title.
        //   Licensed: dim "LICENSED / NAME" so every screenshot the
        //   user takes shows who the build is registered to.
        //   Unlicensed + in-demo: coral "DEMO / MM:SS REMAINING" so
        //   they know the clock is ticking but the chain is still
        //   processing.
        //   Unlicensed + demo-expired: handled by the overlay.
        {
            auto f = sansFont (10.5f, true);
            f.setExtraKerningFactor (0.18f);
            g.setFont (f);

            const juce::Rectangle<int> tagArea (kPadX, kHeaderH - 18, 360, 14);

            if (proc.isLicensed())
            {
                const auto name = proc.getTesterName();
                if (name.isNotEmpty())
                {
                    // Build the tag string. Paid (MKCL-) licenses carry
                    // seat info so the user can see "1 OF 2 MACHINES" or
                    // a coral over-limit warning. Beta (SLVL-) licenses
                    // have seatCount = -1 and just show "LICENSED / NAME".
                    const int cnt = proc.getSeatCount();
                    const int lim = proc.getSeatLimit();
                    juce::String tag = "LICENSED / " + name;
                    juce::Colour col = kCol_dimText;
                    // U+00B7 middle dot via explicit UTF-8 bytes (0xC2 0xB7).
                    // Bare "·" in the source literal was mojibake-ing as
                    // "Â·" once it got to JUCE's String — depends on the
                    // host's locale at compile time. fromUTF8 sidesteps it.
                    const juce::String midDot = juce::String::fromUTF8 ("\xc2\xb7");
                    if (cnt > 0)
                    {
                        if (lim > 0)
                        {
                            tag += "   " + midDot + "   " + juce::String (cnt) + " OF "
                                 + juce::String (lim) + " MACHINES";
                            if (cnt > lim)
                                col = kCol_brandCoral.withAlpha (0.85f);
                        }
                        else if (lim == 0)
                        {
                            tag += "   " + midDot + "   " + juce::String (cnt) + " MACHINES";
                        }
                    }
                    g.setColour (col);
                    g.drawText (tag, tagArea, juce::Justification::centredLeft);
                }
            }
            else if (! proc.isDemoExpired())
            {
                const auto remaining = proc.getDemoRemainingMs();
                const int mm = (int) (remaining / 60000);
                const int ss = (int) ((remaining % 60000) / 1000);
                const auto str = juce::String::formatted ("DEMO / %02d:%02d REMAINING", mm, ss);
                g.setColour (kCol_brandCoral.withAlpha (0.85f));
                g.drawText (str, tagArea, juce::Justification::centredLeft);
            }
        }

        // Header bottom border
        g.setColour (kCol_border);
        g.fillRect (juce::Rectangle<int> (0, kHeaderH, kWinW, 1));

        // Logo (right of header, 36px tall, just left of bypass button)
        if (logoImage.isValid())
        {
            const float logoH = 39.33f;
            const float logoW = logoH * (float) logoImage.getWidth() / (float) logoImage.getHeight();
            // Sits left of the header right-stack: Detail + Lock + Bypass.
            constexpr int kDetailBtnW = 80;
            const int rightStackW = kHeaderBtnW + kShowModeBtnW + kDetailBtnW + kHeaderBtnGap * 2;
            const float logoX = (float) (kWinW - kPadX - rightStackW - 12) - logoW;
            const float logoY = (kHeaderH - logoH) * 0.5f;
            g.setOpacity (0.88f);
            g.drawImage (logoImage,
                         juce::Rectangle<float> (logoX, logoY, logoW, logoH),
                         juce::RectanglePlacement::xLeft | juce::RectanglePlacement::yMid
                         | juce::RectanglePlacement::onlyReduceInSize);
            g.setOpacity (1.0f);
        }
    }

    // ── Meter panel: rounded well with a teal banner header ──────────────
    const auto panelBounds = juce::Rectangle<float> ((float) kMeterPanelX, (float) kMeterPanelY,
                                                     (float) kMeterPanelW,
                                                     (float) (kWinH - kMeterPanelY - kMeterPanelB));
    g.setColour (kCol_well);
    g.fillRoundedRectangle (panelBounds, 4.0f);

    // Teal banner across the top of the panel, clipped to the rounded shape
    {
        juce::Graphics::ScopedSaveState s (g);
        juce::Path clip;
        clip.addRoundedRectangle (panelBounds, 4.0f);
        g.reduceClipRegion (clip);
        g.setColour (kCol_brandTeal);
        g.fillRect (panelBounds.withHeight ((float) kHeaderBarH));
    }

    g.setColour (kCol_border);
    g.drawRoundedRectangle (panelBounds, 4.0f, 1.0f);

    // "METERS" banner content — same treatment as the LEVELER / TWEAKS bars,
    // with a tan accent rect on the left so each section's accent reads as
    // a different sub-brand.
    {
        g.setColour (kCol_brandTan);
        g.fillRect (juce::Rectangle<float> (panelBounds.getX() + 16.0f,
                                            panelBounds.getY() + 7.0f,
                                            3.0f,
                                            (float) (kHeaderBarH - 14)));

        auto f = sansFont (19.36f, true);
        f.setExtraKerningFactor (0.16f);
        g.setColour (kCol_brandCream);
        g.setFont (f);
        g.drawText ("METERS",
                    juce::Rectangle<int> ((int) panelBounds.getX() + 28, (int) panelBounds.getY(),
                                          (int) panelBounds.getWidth() - 28, kHeaderBarH),
                    juce::Justification::centredLeft);
    }

    // ── Meter columns ─────────────────────────────────────────────────────
    // colX/colW define the *column* footprint; bar geometry is centered within.
    auto drawColLabel = [&] (int colX, int colW, const juce::String& label, juce::Colour col)
    {
        auto f = sansFont (11.5f, true);
        f.setExtraKerningFactor (0.06f);
        g.setColour (col);
        g.setFont (f);
        g.drawText (label,
                    juce::Rectangle<int> (colX, kReadoutY, colW, kLabelLineH),
                    juce::Justification::centred);
    };

    auto drawColReadout = [&] (int colX, int colW, const juce::String& value, juce::Colour col)
    {
        g.setColour (col);
        g.setFont (monoFont (12.5f));
        g.drawText (value,
                    juce::Rectangle<int> (colX, kReadoutY + kLabelLineH + 3, colW, kReadoutH),
                    juce::Justification::centred);
    };

    // ── LUFS bar + dB scale strip + GT/TG markers ─────────────────────────
    {
        // "LUFS" header centered over the full bar. Numeric readout itself
        // lives in the hero callout below the meters; this is just the
        // column heading.
        {
            auto f = sansFont (16.8f, true);
            f.setExtraKerningFactor (0.10f);
            g.setColour (kCol_brandCream);
            g.setFont (f);
            g.drawText ("LUFS",
                        juce::Rectangle<int> (kLufsBarX, kReadoutY,
                                              kLufsBarW, kLabelLineH + 4),
                        juce::Justification::centred);
        }

        // Tick numbers in tick strip on bar's left
        g.setColour (kCol_dimText);
        g.setFont (monoFont (11.0f));
        for (float lvl : { 0.0f, -10.0f, -20.0f, -30.0f, -40.0f, -50.0f })
        {
            const float ty = lufsToY (lvl);
            g.drawText (juce::String ((int) lvl),
                        juce::Rectangle<int> (kLufsTickX, (int) ty - 8, kLufsTickW - 3, 16),
                        juce::Justification::centredRight);
        }

        // Bar background — single rounded rect across both halves so the
        // outline reads as one meter. The IN/OUT split happens inside via
        // the two cream fills and the center divider.
        const juce::Rectangle<float> lufsBar ((float) kLufsBarX, (float) kBarTopY,
                                              (float) kLufsBarW, (float) kBarH);
        const float centerX = lufsBar.getX() + lufsBar.getWidth() * 0.5f;
        const juce::Rectangle<float> inHalf  (lufsBar.getX(), lufsBar.getY(),
                                              centerX - lufsBar.getX(), lufsBar.getHeight());
        const juce::Rectangle<float> outHalf (centerX, lufsBar.getY(),
                                              lufsBar.getRight() - centerX, lufsBar.getHeight());

        g.setColour (kCol_well);
        g.fillRoundedRectangle (lufsBar, 3.0f);

        // Gate-active sage tint spans both halves — the gate is an AGC
        // condition that informs the whole picture, not one side.
        if (currentGateActive)
        {
            const float gy = lufsToY (currentGateLufs);
            juce::Graphics::ScopedSaveState s (g);
            juce::Path clip;
            clip.addRoundedRectangle (lufsBar, 3.0f);
            g.reduceClipRegion (clip);
            g.setColour (kCol_brandSage.withAlpha (0.13f));
            g.fillRect (lufsBar.withTop (gy));
        }

        // Cream gradient fills — IN side from currentInputLufs (post-trim,
        // pre-AGC), OUT side from currentLufs (post-chain). Same gradient
        // recipe and clip mask so both halves read as the same meter.
        auto fillHalf = [&] (const juce::Rectangle<float>& half, float lufs)
        {
            if (lufs <= -90.0f) return;
            const float fillTop = lufsToY (lufs);
            juce::Graphics::ScopedSaveState s (g);
            juce::Path clip;
            clip.addRoundedRectangle (lufsBar, 3.0f);
            g.reduceClipRegion (clip);

            juce::ColourGradient grad (kCol_brandCream.withAlpha (0.5f), half.getX(), fillTop,
                                       kCol_brandCream,                  half.getX(), lufsBar.getBottom(),
                                       false);
            g.setGradientFill (grad);
            g.fillRect (half.withTop (fillTop));
        };
        fillHalf (inHalf,  currentInputLufs);
        fillHalf (outHalf, currentLufs);

        // Tick lines across both halves
        g.setColour (juce::Colour::fromFloatRGBA (1.0f, 1.0f, 1.0f, 0.06f));
        for (float lvl : { 0.0f, -10.0f, -20.0f, -30.0f, -40.0f, -50.0f })
        {
            const float ty = lufsToY (lvl);
            g.drawHorizontalLine ((int) ty, lufsBar.getX(), lufsBar.getRight());
        }

        // Bar border
        g.setColour (kCol_border);
        g.drawRoundedRectangle (lufsBar, 3.0f, 1.0f);

        // IN | OUT hairline divider — drawn after fills, before markers,
        // so it shows at silence (where there's no fill cliff to imply the
        // split) but doesn't break the visual continuity of TRGT/DBIAS
        // lines when those paint over it. Slight cream tint so it reads
        // against both the dark well and the cream fill.
        g.setColour (kCol_brandCream.withAlpha (0.22f));
        g.fillRect (juce::Rectangle<float> (centerX - 0.5f, lufsBar.getY(),
                                            1.0f, lufsBar.getHeight()));

        // IN / OUT sub-labels — sit in the row beneath the "LUFS" header,
        // matching the y-band where other columns show their numeric
        // readouts. Dim cream so they don't fight the main LUFS header
        // for visual priority.
        {
            auto sf = sansFont (11.5f, true);
            sf.setExtraKerningFactor (0.08f);
            g.setFont (sf);
            g.setColour (kCol_midText);
            const int subY = kReadoutY + kLabelLineH + 3;
            g.drawText ("IN",
                        juce::Rectangle<int> ((int) inHalf.getX(), subY,
                                              (int) inHalf.getWidth(), kReadoutH),
                        juce::Justification::centred);
            g.drawText ("OUT",
                        juce::Rectangle<int> ((int) outHalf.getX(), subY,
                                              (int) outHalf.getWidth(), kReadoutH),
                        juce::Justification::centred);
        }

        // FLOOR marker (sage) — line + "FLOOR" label to the LEFT
        {
            const float gy = lufsToY (currentGateLufs);
            const auto col = currentGateActive ? kCol_gateBright : kCol_brandSage;
            const float th = currentGateActive ? 2.0f : 1.5f;
            g.setColour (col);
            g.fillRect (juce::Rectangle<float> (lufsBar.getX() - 2.0f, gy - th * 0.5f,
                                                kLufsBarW + 4.0f, th));

            // Label sits in the tick-strip column. Tick numbers are on integer
            // 10-dB rows; floor is typically at -55, so the two don't collide.
            // "FLOOR" (5 chars) is wider than the old "GATE" — use the full
            // panel-left-to-bar width and drawFittedText to shrink it just
            // enough that it never clips, same approach as the DBIAS label.
            auto lf = sansFont (12.0f, true);
            g.setFont (lf);
            const int labelX = kMeterPanelX + 2;
            const int labelW = kLufsBarX - 2 - labelX;
            g.drawFittedText ("FLOOR",
                              juce::Rectangle<int> (labelX, (int) gy - 8, labelW, 16),
                              juce::Justification::centredRight, 1);
        }

        // TRGT marker (coral) — line + "TRGT" label to the RIGHT
        {
            const float ty = lufsToY (currentTargetLufs);
            g.setColour (kCol_brandCoral.withAlpha (0.9f));
            g.fillRect (juce::Rectangle<float> (lufsBar.getX() - 2.0f, ty - 0.75f,
                                                kLufsBarW + 4.0f, 1.5f));

            auto lf = sansFont (12.6f, true);
            g.setColour (kCol_brandCoral);
            g.setFont (lf);
            g.drawText ("TRGT",
                        juce::Rectangle<int> (kLufsBarX + kLufsBarW + 4, (int) ty - 8, kTrgtSpaceW - 4, 16),
                        juce::Justification::centredLeft);
        }

        // DBIAS marker (teal) — sits at TRGT − DBIAS knob LU. Moves with the
        // knob: at knob 5 it's 5 LU under TRGT, at knob 3 it's 3 LU under,
        // and so on. This is the operator-set "where dialog should land"
        // goal post. The DBIAS column meter shows the live amount of bias
        // actually being applied (between 0 and the knob value). Drawn in
        // teal (matching the DBIAS bar) so it stands off the cream LUFS
        // fill — tan blended into the bar.
        if (currentDialogBiasLu > 0.1f)
        {
            const float vy = lufsToY (currentTargetLufs - currentDialogBiasLu);
            const float dashes[] = { 3.0f, 2.5f };
            g.setColour (kCol_brandSage.withAlpha (0.9f));
            g.drawDashedLine (juce::Line<float> (lufsBar.getX() - 2.0f, vy,
                                                  lufsBar.getRight() + 2.0f, vy),
                              dashes, 2, 1.5f);

            auto lf = sansFont (12.6f, true);
            g.setColour (kCol_brandSage);
            g.setFont (lf);
            // "DBIAS" is 5 chars where "TRGT" is 4 — drawFittedText shrinks
            // it just enough to fit the same 28px label box without changing
            // the shorthand.
            g.drawFittedText ("DBIAS",
                              juce::Rectangle<int> (kLufsBarX + kLufsBarW + 4, (int) vy - 8, kTrgtSpaceW - 4, 16),
                              juce::Justification::centredLeft, 1);
        }
    }

    // ── AGC floating bar ──────────────────────────────────────────────────
    // Scaled to the LUFS bar (1 dB AGC = 1 dB LUFS in pixels). Max boost and
    // max cut draw as outlined "headroom" zones above and below the target
    // line, and the live AGC gain fills upward (boost / teal) or downward
    // (cut / coral) within them. Everything stays within the LUFS bar's
    // vertical span so the AGC tab always reads in the same space as the
    // material it's correcting.
    {
        const float agcDb = -currentLvlGr;   // +ve = boost, -ve = cut

        // Animated label color: dim → fully colored as |agcDb| approaches ~1.5
        const float fade = juce::jlimit (0.0f, 1.0f, std::abs (agcDb) / 1.5f);
        const auto baseRgb = agcDb >= 0.0f ? kCol_brandSage : kCol_brandCoral;
        const auto dimCol = kCol_brandCream.withAlpha (0.75f);
        const auto labelCol = dimCol.interpolatedWith (baseRgb.withAlpha (0.75f + fade * 0.25f), fade * 0.7f + 0.3f);

        const auto agcStr = (agcDb >= 0.0f ? juce::String ("+") : juce::String())
                          + juce::String (agcDb, 1);
        drawColLabel   (kAgcColX, kThinColW, "AGC",   labelCol);
        drawColReadout (kAgcColX, kThinColW, agcStr,  labelCol);

        const juce::Rectangle<float> rect ((float) kAgcBarX, (float) kBarTopY,
                                           (float) kThinBarW, (float) kBarH);

        // Background well across the AGC tab (shows where there's no zone)
        g.setColour (kCol_well);
        g.fillRect (rect);

        const float centerY  = lufsToY (currentTargetLufs);
        const float pixPerDb = (float) kBarH / (kLufsTop - kLufsBottom);   // 4.67 px/dB

        constexpr float kAgcTopBound    = (float) kBarTopY;
        constexpr float kAgcBottomBound = (float) kBarBottomY;

        const float boostTop  = juce::jmax (kAgcTopBound,
                                            centerY - currentMaxGain * pixPerDb);
        const float cutBottom = juce::jmin (kAgcBottomBound,
                                            centerY - currentMaxCut * pixPerDb);   // currentMaxCut < 0

        const juce::Rectangle<float> boostZone (rect.getX(), boostTop,
                                                rect.getWidth(), centerY - boostTop);
        const juce::Rectangle<float> cutZone   (rect.getX(), centerY,
                                                rect.getWidth(), cutBottom - centerY);

        // 1 — empty headroom rectangles (slightly lifted off the well)
        const auto agcZoneBg = juce::Colour::fromRGB (0x05, 0x10, 0x14);
        g.setColour (agcZoneBg);
        if (currentMaxGain  >  0.05f) g.fillRect (boostZone);
        if (currentMaxCut   < -0.05f) g.fillRect (cutZone);

        // 2 — live gain motion within those zones
        if (agcDb > 0.05f && currentMaxGain > 0.05f)
        {
            const float h = std::min (agcDb * pixPerDb, boostZone.getHeight());
            g.setColour (kCol_brandSage);
            g.fillRect (juce::Rectangle<float> (rect.getX(), centerY - h, rect.getWidth(), h));
        }
        else if (agcDb < -0.05f && currentMaxCut < -0.05f)
        {
            const float h = std::min (-agcDb * pixPerDb, cutZone.getHeight());
            g.setColour (kCol_brandCoral);
            g.fillRect (juce::Rectangle<float> (rect.getX(), centerY, rect.getWidth(), h));
        }

        // 3 — cream outline around each zone so they read against the panel
        g.setColour (kCol_brandCream.withAlpha (0.4f));
        if (currentMaxGain  >  0.05f) g.drawRect (boostZone, 1.0f);
        if (currentMaxCut   < -0.05f) g.drawRect (cutZone,   1.0f);

        // 4 — target line crossing the zone boundary
        g.setColour (kCol_brandCream);
        g.fillRect (juce::Rectangle<float> (rect.getX() - 1.0f, centerY - 0.75f,
                                            rect.getWidth() + 2.0f, 1.5f));

        // 5 — outer border of the AGC tab
        g.setColour (kCol_border);
        g.drawRect (rect, 1.0f);
    }

    // ── DBIAS bar (teal, fills from top) ──────────────────────────────────
    {
        constexpr float maxBiasDb = 10.0f;
        const float frac = juce::jlimit (0.0f, 1.0f, currentBiasDb / maxBiasDb);
        const auto dbiasStr = juce::String (currentBiasDb, 1);
        const auto dbiasLabelCol = kCol_brandSage;
        drawColLabel   (kDBiasColX, kThinColW, "DBIAS",  dbiasLabelCol);
        drawColReadout (kDBiasColX, kThinColW, dbiasStr, dbiasLabelCol);

        const juce::Rectangle<float> rect ((float) kDBiasBarX, (float) kBarTopY,
                                           (float) kThinBarW, (float) kBarH);
        g.setColour (kCol_well);
        g.fillRoundedRectangle (rect, 2.0f);

        const float fillH = frac * (float) kBarH;
        if (fillH > 0.5f)
        {
            juce::Graphics::ScopedSaveState s (g);
            juce::Path clip;
            clip.addRoundedRectangle (rect, 2.0f);
            g.reduceClipRegion (clip);
            g.setColour (kCol_brandSage);
            g.fillRect (rect.withHeight (fillH));
        }

        g.setColour (kCol_border);
        g.drawRoundedRectangle (rect, 2.0f, 1.0f);
    }

    // ── LIM bar (coral, fills from top) ───────────────────────────────────
    {
        constexpr float maxGrDb = 12.0f;
        const float frac = juce::jlimit (0.0f, 1.0f, currentLimGr / maxGrDb);
        const auto limStr = juce::String (currentLimGr, 1);
        const auto limLabelCol = kCol_brandCoral.brighter (0.25f);
        drawColLabel   (kLimColX, kThinColW, "LIM",   limLabelCol);
        drawColReadout (kLimColX, kThinColW, limStr,  limLabelCol);

        const juce::Rectangle<float> rect ((float) kLimBarX, (float) kBarTopY,
                                           (float) kThinBarW, (float) kBarH);
        g.setColour (kCol_well);
        g.fillRoundedRectangle (rect, 2.0f);

        const float fillH = frac * (float) kBarH;
        if (fillH > 0.5f)
        {
            juce::Graphics::ScopedSaveState s (g);
            juce::Path clip;
            clip.addRoundedRectangle (rect, 2.0f);
            g.reduceClipRegion (clip);
            g.setColour (kCol_brandCoral);
            g.fillRect (rect.withHeight (fillH));
        }

        g.setColour (kCol_border);
        g.drawRoundedRectangle (rect, 2.0f, 1.0f);
    }

    // ── PEAK ballistics meter (RMS deep tan + inst peak tan + cream hold) ─
    {
        const bool clipping = peakHoldDb > 0.0f;
        const auto holdStr = juce::String (peakHoldDb, 1);

        const auto peakLabelCol = kCol_brandTan.brighter (0.35f);
        drawColLabel   (kPeakColX, kThinColW, "PEAK",  peakLabelCol);
        drawColReadout (kPeakColX, kThinColW, holdStr,
                        clipping ? kCol_brandCoral.brighter (0.25f) : peakLabelCol);

        const juce::Rectangle<float> rect ((float) kPeakBarX, (float) kBarTopY,
                                           (float) kThinBarW, (float) kBarH);
        g.setColour (kCol_well);
        g.fillRoundedRectangle (rect, 2.0f);

        // RMS fill (deep tan)
        {
            const float ry = peakToY (rmsSmoothDb);
            const float fillH = (float) kBarBottomY - ry;
            if (fillH > 0.5f)
            {
                juce::Graphics::ScopedSaveState s (g);
                juce::Path clip;
                clip.addRoundedRectangle (rect, 2.0f);
                g.reduceClipRegion (clip);
                g.setColour (kCol_brandTan.darker (0.45f));
                g.fillRect (juce::Rectangle<float> (rect.getX(), ry, rect.getWidth(), fillH));
            }
        }

        // Instant peak fill (brand tan) — drawn over RMS
        {
            const float py = peakToY (currentPeakDb);
            const float fillH = (float) kBarBottomY - py;
            if (fillH > 0.5f)
            {
                juce::Graphics::ScopedSaveState s (g);
                juce::Path clip;
                clip.addRoundedRectangle (rect, 2.0f);
                g.reduceClipRegion (clip);
                g.setColour (kCol_brandTan);
                g.fillRect (juce::Rectangle<float> (rect.getX(), py, rect.getWidth(), fillH));
            }
        }

        // Peak hold line — cream reads cleanly on tan; coral when held above 0
        {
            const float hy = peakToY (peakHoldDb);
            g.setColour (clipping ? kCol_brandCoral : kCol_brandCream);
            g.fillRect (juce::Rectangle<float> (rect.getX(), hy - 1.0f, rect.getWidth(), 2.0f));
        }

        g.setColour (kCol_border);
        g.drawRoundedRectangle (rect, 2.0f, 1.0f);
    }

    // ── LUFS hero callout — below the meter bars ──────────────────────────
    // Two big readouts side by side: momentary (M, 400 ms) and short-term
    // (S, 3 s). Coral accent for M (faster, "live"), sage accent for S
    // (slower, "operator reference"). These are the numbers the engineer
    // wants to glance at from across the room.
    {
        const int boxX = kInnerLeft + 4;
        const int boxY = kBarBottomY + 22;
        const int boxW = kMeterPanelW - 2 * (kPanelPadL + 4);
        const int boxH = juce::jmin (104, kWinH - kMeterPanelB - boxY - 4);
        const juce::Rectangle<float> box ((float) boxX, (float) boxY, (float) boxW, (float) boxH);

        g.setColour (kCol_deepBlack);
        g.fillRoundedRectangle (box, 5.0f);
        g.setColour (kCol_brandCream.withAlpha (0.22f));
        g.drawRoundedRectangle (box, 5.0f, 1.5f);

        // Vertical divider down the middle
        g.setColour (kCol_brandCream.withAlpha (0.10f));
        g.fillRect (juce::Rectangle<float> (box.getCentreX() - 0.5f,
                                            box.getY() + 12.0f,
                                            1.0f,
                                            box.getHeight() - 24.0f));

        auto drawHalf = [&] (juce::Rectangle<float> half,
                              const juce::String& caption,
                              juce::Colour accent,
                              float valueDb)
        {
            // Accent rect on the left edge of this half
            g.setColour (accent);
            g.fillRect (juce::Rectangle<float> (half.getX() + 10.0f,
                                                half.getY() + 12.0f,
                                                3.0f,
                                                half.getHeight() - 24.0f));

            // Caption
            auto headF = sansFont (13.0f, true);
            headF.setExtraKerningFactor (0.18f);
            g.setColour (kCol_brandCream.withAlpha (0.95f));
            g.setFont (headF);
            g.drawText (caption,
                        juce::Rectangle<int> ((int) half.getX() + 20, (int) half.getY() + 10,
                                              (int) half.getWidth() - 24, 16),
                        juce::Justification::centredLeft);

            // Big number
            const auto str = valueDb > -90.0f
                              ? juce::String (valueDb, 1)
                              : juce::String ("-inf");
            g.setColour (kCol_brandCream);
            g.setFont (monoFont (32.0f));
            g.drawText (str,
                        juce::Rectangle<int> ((int) half.getX() + 4, (int) half.getY() + 28,
                                              (int) half.getWidth() - 8, (int) half.getHeight() - 34),
                        juce::Justification::centred);
        };

        const auto leftHalf  = juce::Rectangle<float> (box.getX(), box.getY(),
                                                        box.getWidth() * 0.5f, box.getHeight());
        const auto rightHalf = juce::Rectangle<float> (box.getCentreX(), box.getY(),
                                                        box.getWidth() * 0.5f, box.getHeight());

        drawHalf (leftHalf,  "MOMENTARY",  kCol_brandCoral, currentLufsM);
        drawHalf (rightHalf, "SHORT TERM", kCol_brandSage,  currentLufs);
    }

    // ── Knob area: section panels + header bars ───────────────────────────
    //
    // L-shaped Automatic Gain Control panel + Everything Else panel.
    //
    // The AGC group has 7 knobs that exceed a single row's 5-cell width.
    // Layout:
    //   Row 1 (5 cells, full-width AGC banner):
    //     Input Trim · Target LUFS · Range · Pull · Dialog Bias
    //   Row 2 (left 2 cells continue AGC, right 3 cells are Vari &
    //          Limiter with its own banner):
    //     Speed · Gate || Vari Comp · Vari Sat · True Peak
    //
    // The L-shape is drawn as one continuous panel (full row 1 + the
    // left two cells of row 2 plus the row gap between them, so the
    // panels read as a single unbroken volume). The Everything Else
    // panel is a smaller rectangle covering the right three cells of
    // row 2 with its own banner above.
    const int knobAreaW = kWinW - kKnobAreaX - kKnobAreaR;
    const int knobAreaH = kWinH - kKnobAreaY - kKnobAreaB;
    const int rowH      = (knobAreaH - kRowGap) / 2;
    const int cellW     = knobAreaW / 5;
    const int agcSplitX = kKnobAreaX + 2 * cellW;   // boundary between AGC and Everything Else on row 2

    // Helper: draw a banner header bar with teal background, accent
    // stripe, and title text.
    auto drawBanner = [&] (juce::Rectangle<float> header, const juce::String& title, juce::Colour accent)
    {
        juce::Path headerPath;
        headerPath.addRoundedRectangle (header.getX(), header.getY(),
                                        header.getWidth(), header.getHeight(),
                                        3.0f, 3.0f, true, true, false, false);
        g.setColour (kCol_brandTeal);
        g.fillPath (headerPath);

        g.setColour (accent);
        g.fillRect (juce::Rectangle<float> (header.getX() + 16.0f, header.getY() + 7.0f,
                                            3.0f, header.getHeight() - 14.0f));

        auto f = sansFont (19.36f, true);
        f.setExtraKerningFactor (0.16f);
        g.setColour (kCol_brandCream);
        g.setFont (f);
        g.drawText (title.toUpperCase(),
                    juce::Rectangle<int> ((int) header.getX() + 28, (int) header.getY(),
                                          (int) header.getWidth() - 28, (int) header.getHeight()),
                    juce::Justification::centredLeft);
    };

    // ── One-knob mode: simplified single panel + oversized sparkline ────
    if (currentOneKnobMode)
    {
        // One big panel filling the knob area, minus the column where
        // Input Trim lives — that keeps the trim knob visually anchored
        // and the sparkline gets the rest. Banner reads as a single
        // "Gain Activity" panel to signal that the chain is in
        // hands-off mode and this is the only diagnostic on the right.
        const float left   = (float) (kKnobAreaX + cellW);   // start after Input Trim column
        const float right  = (float) (kKnobAreaX + knobAreaW);
        const float top    = (float) kKnobAreaY;
        const float bot    = (float) (kKnobAreaY + 2 * rowH + kRowGap);
        const float bodyT  = top + (float) kHeaderBarH;

        const juce::Rectangle<float> body (left, bodyT, right - left, bot - bodyT);
        g.setColour (kCol_well);
        g.fillRect (body);
        g.setColour (kCol_brandCream.withAlpha (0.28f));
        g.drawRect (body, 1.5f);

        drawBanner (juce::Rectangle<float> (left, top, right - left, (float) kHeaderBarH),
                    "Gain Activity", kCol_brandCoral);

        // Oversized sparkline filling most of the panel. Centred
        // vertically; coral cuts grow downward from the midline, sage
        // boosts grow upward — same grammar as the small sparkline, just
        // 3x the height so it reads as the primary indicator.
        {
            constexpr float kSparkInsetX = 24.0f;
            constexpr float kMaxBoostDb  = 15.0f;
            constexpr float kMaxCutDb    = 24.0f;

            const float pad    = 24.0f;
            const float sLeft  = body.getX() + kSparkInsetX;
            const float sWidth = body.getWidth() - 2.0f * kSparkInsetX;
            const float sTop   = body.getY() + pad;
            const float sH     = body.getHeight() - 2.0f * pad;
            const float sMid   = sTop + sH * 0.5f;
            const float sHalf  = sH * 0.5f;

            g.setColour (kCol_brandCream.withAlpha (0.10f));
            g.fillRect (juce::Rectangle<float> (sLeft, sMid - 0.5f, sWidth, 1.0f));

            g.setColour (kCol_brandCream.withAlpha (0.22f));
            g.fillRect (juce::Rectangle<float> (sLeft, sTop, 1.0f, sH));
            g.fillRect (juce::Rectangle<float> (sLeft + sWidth - 1.0f, sTop, 1.0f, sH));

            // Smooth fill — one stride-1 polyline traced over every
            // sample in grHistory, separately above the midline for
            // boost (sage) and below for cut (coral). Looks fluid even
            // at this width, where the discrete-column renderer that
            // the small sparkline uses would read as chunky.
            const float dx = sWidth / (float) (kGrHistorySize - 1);

            auto rawAt = [&] (int i) -> float
            {
                const int idx = (grHistoryIdx + i) % kGrHistorySize;
                return grHistory[(size_t) idx];
            };

            // Smooth across each sample's two neighbours with a
            // binomial [1, 2, 1] / 4 kernel. The audio thread updates
            // grHistory at 30 Hz, and adjacent samples sometimes jump
            // enough to look like a staircase when stretched across
            // this wide panel; smoothing roughly halves the visible
            // step amplitude while preserving the curve's overall
            // shape and any sustained peak/trough.
            auto sampleAt = [&] (int i) -> float
            {
                const int prev = std::max (0, i - 1);
                const int next = std::min (kGrHistorySize - 1, i + 1);
                return (rawAt (prev) + 2.0f * rawAt (i) + rawAt (next)) * 0.25f;
            };

            // Cut area (positive GR, below midline, coral).
            juce::Path cutFill;
            cutFill.startNewSubPath (sLeft, sMid);
            for (int i = 0; i < kGrHistorySize; ++i)
            {
                const float gr   = sampleAt (i);
                const float clamped = std::max (gr, 0.0f);
                const float h    = std::min (clamped / kMaxCutDb, 1.0f) * sHalf;
                cutFill.lineTo (sLeft + (float) i * dx, sMid + h);
            }
            cutFill.lineTo (sLeft + sWidth, sMid);
            cutFill.closeSubPath();
            g.setColour (kCol_brandCoral.withAlpha (0.32f));
            g.fillPath (cutFill);

            // Boost area (negative GR, above midline, sage).
            juce::Path boostFill;
            boostFill.startNewSubPath (sLeft, sMid);
            for (int i = 0; i < kGrHistorySize; ++i)
            {
                const float gr   = sampleAt (i);
                const float clamped = std::min (gr, 0.0f);
                const float h    = std::min (-clamped / kMaxBoostDb, 1.0f) * sHalf;
                boostFill.lineTo (sLeft + (float) i * dx, sMid - h);
            }
            boostFill.lineTo (sLeft + sWidth, sMid);
            boostFill.closeSubPath();
            g.setColour (kCol_brandSage.withAlpha (0.32f));
            g.fillPath (boostFill);

            // Saturated outline along each curve's outer edge — the
            // visual "rim" the small sparkline gets from its per-column
            // tip rectangles.
            // Rim outline. Each side ((cut, boost)) gets its own path
            // with explicit subpath bookkeeping so zero-crossings don't
            // accidentally draw a straight line through the midline.
            juce::Path cutEdge, boostEdge;
            bool cutActive = false, boostActive = false;
            for (int i = 0; i < kGrHistorySize; ++i)
            {
                const float gr  = sampleAt (i);
                const float x   = sLeft + (float) i * dx;
                if (gr > 0.0f)
                {
                    const float h = std::min (gr / kMaxCutDb, 1.0f) * sHalf;
                    if (! cutActive) { cutEdge.startNewSubPath (x, sMid + h); cutActive = true; }
                    else             cutEdge.lineTo (x, sMid + h);
                    boostActive = false;
                }
                else if (gr < 0.0f)
                {
                    const float h = std::min (-gr / kMaxBoostDb, 1.0f) * sHalf;
                    if (! boostActive) { boostEdge.startNewSubPath (x, sMid - h); boostActive = true; }
                    else               boostEdge.lineTo (x, sMid - h);
                    cutActive = false;
                }
                else
                {
                    cutActive   = false;
                    boostActive = false;
                }
            }
            g.setColour (kCol_brandCoral);
            g.strokePath (cutEdge, juce::PathStrokeType (1.0f));
            g.setColour (kCol_brandSage);
            g.strokePath (boostEdge, juce::PathStrokeType (1.0f));

            // Subtle scale hints tucked at the right edge.
            g.setColour (kCol_brandCream.withAlpha (0.40f));
            g.setFont (sansFontMedium (10.0f));
            const auto labelArea = juce::Rectangle<int> ((int) (sLeft + sWidth - 36),
                                                          (int) sTop, 32, (int) sH);
            g.drawText ("BOOST",  labelArea.withHeight (12),  juce::Justification::topRight);
            g.drawText ("CUT",    labelArea.withTrimmedTop (labelArea.getHeight() - 12),
                        juce::Justification::bottomRight);
        }
    }
    else

    // ── Automatic Gain Control panel (L-shape) ──────────────────────────
    {
        const float row1BodyTop = (float) (kKnobAreaY + kHeaderBarH);
        const float row1BodyBot = (float) (kKnobAreaY + rowH);
        const float row2BodyTop = (float) (kKnobAreaY + rowH + kRowGap + kHeaderBarH);
        const float row2BodyBot = (float) (kKnobAreaY + 2 * rowH + kRowGap);

        const float left   = (float) kKnobAreaX;
        const float right  = (float) (kKnobAreaX + knobAreaW);
        const float splitX = (float) agcSplitX;

        // L-shape body path. The right portion of row 1 (Range / Pull /
        // Dialog Bias) extends DOWN through the row gap so the AGC well
        // butts directly against the Vari & Limiter banner — no dark
        // sliver between them on the right. The knob layout itself is
        // unchanged; only the panel's bottom edge moves on the right
        // side. Going clockwise from top-left:
        //   top-left → top-right → down past row1BodyBot to where the
        //   Vari banner starts → left to splitX → down through the row
        //   gap to bottom of row 2 left section → left to bottom-left →
        //   up to start.
        const float row1BotR = row1BodyBot + (float) kRowGap;   // right portion's bottom (= Vari banner top)
        juce::Path lBody;
        lBody.startNewSubPath (left,   row1BodyTop);
        lBody.lineTo          (right,  row1BodyTop);
        lBody.lineTo          (right,  row1BotR);
        lBody.lineTo          (splitX, row1BotR);
        lBody.lineTo          (splitX, row2BodyBot);
        lBody.lineTo          (left,   row2BodyBot);
        lBody.closeSubPath();

        g.setColour (kCol_well);
        g.fillPath (lBody);
        // Outline at 1.5 px and a touch more alpha than kCol_border so the
        // L-extension under Speed / Gate reads clearly as part of the AGC
        // panel rather than free-floating against the editor backdrop.
        // The horizontal segment between (right, row1BotR) and
        // (splitX, row1BotR) is intentionally omitted — the Vari &
        // Limiter banner butts up against that edge, and a tan line
        // through the seam reads as a divider rather than the panels
        // touching cleanly. Stroke the perimeter as two open subpaths.
        juce::Path lOutline;
        lOutline.startNewSubPath (left,   row1BodyTop);
        lOutline.lineTo          (right,  row1BodyTop);
        lOutline.lineTo          (right,  row1BotR);
        lOutline.startNewSubPath (splitX, row1BotR);
        lOutline.lineTo          (splitX, row2BodyBot);
        lOutline.lineTo          (left,   row2BodyBot);
        lOutline.lineTo          (left,   row1BodyTop);
        g.setColour (kCol_brandCream.withAlpha (0.28f));
        g.strokePath (lOutline, juce::PathStrokeType (1.5f));

        // Full-width AGC banner above row 1.
        drawBanner (juce::Rectangle<float> (left, (float) kKnobAreaY,
                                             (float) knobAreaW, (float) kHeaderBarH),
                    "Automatic Gain Control", kCol_brandCoral);

        // Bridge fill across the row gap on the left two cells so the
        // L visually merges. The lBody path already covers the gap
        // region between rows on the left, so this is just for
        // continuity of the well colour without a horizontal line.
        (void) row2BodyTop;

        // ── AGC gain-history sparkline ───────────────────────────────
        // Lives in the L-shape's empty area above Speed and Gate. Each
        // ring-buffer sample becomes one vertical 1 px column; positive
        // GR (cut) draws downward from the centre line in coral, negative
        // GR (boost) draws upward in sage. The chart is the visualisation
        // of "what has the AGC been doing for the last 8 seconds" — same
        // story as the AGC bar on the LUFS meter, but unrolled in time.
        {
            constexpr float kSparkInsetX = 12.0f;
            constexpr float kSparkH      = 60.0f;
            constexpr float kMaxBoostDb  = 15.0f;   // ar*1.5 at ar=10
            constexpr float kMaxCutDb    = 24.0f;   // ar*2.4 at ar=10

            // Centre line aligned with the top of the Vari & Limiter
            // banner — gives the sparkline a clean horizontal anchor to
            // the panel structure on the right.
            const float sMid   = (float) (kKnobAreaY + rowH + kRowGap);
            const float sHalf  = kSparkH * 0.5f;
            const float sTop   = sMid - sHalf;
            const float sLeft  = (float) kKnobAreaX + kSparkInsetX;
            const float sWidth = 2.0f * (float) cellW - 2.0f * kSparkInsetX;

            // Faint zero-line.
            g.setColour (kCol_brandCream.withAlpha (0.10f));
            g.fillRect (juce::Rectangle<float> (sLeft, sMid - 0.5f, sWidth, 1.0f));

            // End caps — thin cream verticals at the left and right
            // edges, spanning the full GR range of the chart. Frames
            // the sparkline so the empty zero-line section reads as
            // "the meter, currently flat" rather than blank space.
            g.setColour (kCol_brandCream.withAlpha (0.22f));
            g.fillRect (juce::Rectangle<float> (sLeft,             sTop, 1.0f, kSparkH));
            g.fillRect (juce::Rectangle<float> (sLeft + sWidth - 1.0f, sTop, 1.0f, kSparkH));

            // 2-sample buckets so each visible column is ~2 px wide.
            // Samples in a bucket are reduced to the larger-magnitude
            // value so peaks aren't lost to averaging. grHistoryIdx
            // points at the slot the *next* sample will overwrite
            // (the oldest currently in the buffer), so reading
            // [idx, idx+1, ..., idx+N-1] mod N walks chronologically
            // left → right. Each column draws as a translucent body
            // in the direction's brand colour with a saturated tip at
            // the GR value — adjacent tips line up to trace a
            // continuous outline along the chart's outer edge.
            constexpr int kStride  = 2;
            constexpr int kNumCols = kGrHistorySize / kStride;
            const float colW       = sWidth / (float) kNumCols;
            const float w          = std::max (2.0f, colW);
            const auto  sageBody   = kCol_brandSage .withAlpha (0.32f);
            const auto  coralBody  = kCol_brandCoral.withAlpha (0.32f);
            const auto& sageEdge   = kCol_brandSage;
            const auto& coralEdge  = kCol_brandCoral;
            for (int i = 0; i < kGrHistorySize; i += kStride)
            {
                const int   srcIdx0 = (grHistoryIdx + i)     % kGrHistorySize;
                const int   srcIdx1 = (grHistoryIdx + i + 1) % kGrHistorySize;
                const float a = grHistory[(size_t) srcIdx0];
                const float b = grHistory[(size_t) srcIdx1];
                const float gr = (std::abs (a) >= std::abs (b)) ? a : b;
                if (std::abs (gr) < 0.05f) continue;

                const float x = sLeft + (float) (i / kStride) * colW;
                if (gr > 0.0f)   // cut → coral, downward
                {
                    const float h = std::min (gr / kMaxCutDb, 1.0f) * sHalf;
                    g.setColour (coralBody);
                    g.fillRect (juce::Rectangle<float> (x, sMid, w, h));
                    g.setColour (coralEdge);
                    g.fillRect (juce::Rectangle<float> (x, sMid + h - 1.0f, w, 1.0f));
                }
                else             // boost → sage, upward
                {
                    const float h = std::min (-gr / kMaxBoostDb, 1.0f) * sHalf;
                    g.setColour (sageBody);
                    g.fillRect (juce::Rectangle<float> (x, sMid - h, w, h));
                    g.setColour (sageEdge);
                    g.fillRect (juce::Rectangle<float> (x, sMid - h, w, 1.0f));
                }
            }
        }
    }

    // ── Vari & Limiter panel (bottom-right) ─────────────────────────────
    if (! currentOneKnobMode)
    {
        const float left  = (float) agcSplitX;
        const float top   = (float) (kKnobAreaY + rowH + kRowGap);
        const float w     = (float) (kKnobAreaX + knobAreaW - agcSplitX);
        const float bodyT = top + (float) kHeaderBarH;
        const float bodyH = (float) (rowH - kHeaderBarH);

        const juce::Rectangle<float> body (left, bodyT, w, bodyH);
        g.setColour (kCol_well);
        g.fillRect (body);
        // Match the AGC panel's outline weight + alpha for visual parity.
        g.setColour (kCol_brandCream.withAlpha (0.28f));
        g.drawRect (body, 1.5f);

        // Banner stays 28 px tall (matches the AGC banner). The AGC
        // L-panel's right portion extends down to row1BodyBot + kRowGap
        // (see lBody above), so the Vari banner top butts cleanly
        // against the AGC well — no upward extension needed here.
        drawBanner (juce::Rectangle<float> (left, top, w, (float) kHeaderBarH),
                    "Vari Vibe & Limiter", kCol_brandSage);

        // Internal divider between the Vari Vibe pair (Vari Comp /
        // Vari Sat — cols 2-3) and the limiter (True Peak — col 4).
        // The shared banner labels both sub-sections, but the line
        // signals the grouping under it: "vari vibe" on the left of
        // the line, "limiter" on the right.
        const float dividerX = (float) (kKnobAreaX + 4 * cellW);
        g.setColour (kCol_brandCream.withAlpha (0.10f));
        g.fillRect (juce::Rectangle<float> (dividerX - 0.5f,
                                            bodyT + 10.0f,
                                            1.0f,
                                            bodyH - 20.0f));
    }

    // ── Master EQ drawer ──────────────────────────────────────────────────
    // Hidden entirely in One-Knob mode (the drawer's whole point is manual
    // tone shaping). The tab is a banner-style handle; the body appears
    // below it when expanded.
    if (! currentOneKnobMode)
    {
        const juce::Rectangle<float> tab (0.0f, (float) kEqTabY,
                                          (float) kWinW, (float) kEqTabH);

        juce::Path tabPath;
        tabPath.addRoundedRectangle (tab.getX(), tab.getY(),
                                     tab.getWidth(), tab.getHeight(),
                                     3.0f, 3.0f, true, true, false, false);
        g.setColour (kCol_brandTeal);
        g.fillPath (tabPath);

        g.setColour (kCol_brandSage);
        g.fillRect (juce::Rectangle<float> (tab.getX() + 16.0f, tab.getY() + 7.0f,
                                            3.0f, tab.getHeight() - 14.0f));

        auto tf = sansFont (19.36f, true);   // matches the section banners
        tf.setExtraKerningFactor (0.16f);
        g.setColour (kCol_brandCream);
        g.setFont (tf);
        g.drawText ("MASTER EQ",
                    juce::Rectangle<int> ((int) tab.getX() + 28, (int) tab.getY(),
                                          200, (int) tab.getHeight()),
                    juce::Justification::centredLeft);

        // Sage "active" dot just right of the title when any band is non-flat,
        // so a collapsed drawer still signals that the EQ is doing something.
        if (anyEqBandActive())
        {
            const int titleW = tf.getStringWidth ("MASTER EQ");
            g.setColour (kCol_brandSage);
            g.fillEllipse (tab.getX() + 28.0f + (float) titleW + 9.0f,
                           tab.getCentreY() - 3.0f, 6.0f, 6.0f);
        }

        // Chevron — points down when collapsed (opens downward), up when open.
        {
            const float cx = tab.getRight() - 26.0f;
            const float cy = tab.getCentreY();
            juce::Path chev;
            if (eqExpanded)
            {
                chev.startNewSubPath (cx - 5.0f, cy + 3.0f);
                chev.lineTo          (cx,         cy - 3.0f);
                chev.lineTo          (cx + 5.0f, cy + 3.0f);
            }
            else
            {
                chev.startNewSubPath (cx - 5.0f, cy - 3.0f);
                chev.lineTo          (cx,         cy + 3.0f);
                chev.lineTo          (cx + 5.0f, cy - 3.0f);
            }
            g.setColour (kCol_brandCream.withAlpha (0.80f));
            g.strokePath (chev, juce::PathStrokeType (1.6f));
        }

        if (eqExpanded)
        {
            const juce::Rectangle<float> body (0.0f, (float) kEqBodyY,
                                               (float) kWinW, (float) kEqBodyH);
            g.setColour (kCol_well);
            g.fillRect (body);
            g.setColour (kCol_brandCream.withAlpha (0.28f));
            g.drawRect (body, 1.5f);

            const int eqCellW = (kWinW - 2 * kPadX) / 3;
            g.setColour (kCol_brandCream.withAlpha (0.10f));
            for (int i = 1; i < 3; ++i)
            {
                const float dx = (float) (kPadX + i * eqCellW);
                g.fillRect (juce::Rectangle<float> (dx - 0.5f, body.getY() + 12.0f,
                                                    1.0f, body.getHeight() - 24.0f));
            }
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────

BetaOverlay::Mode LivestreamLevelerEditor::resolveOverlayMode() const
{
    if (proc.isBetaExpired()) return BetaOverlay::Mode::Expired;

    // Unlicensed users get the full chain for the first 30 minutes —
    // no overlay during that window so they can audition the plugin
    // on real program. The overlay appears either when the demo
    // expires (mandatory) or when the user clicks the DEMO badge to
    // activate early (dismissable — see setDismissable in syncOverlayState).
    if (! proc.isLicensed() && (proc.isDemoExpired() || userInvokedActivation))
        return BetaOverlay::Mode::Activate;

    return BetaOverlay::Mode::Hidden;
}

void LivestreamLevelerEditor::syncOverlayState()
{
    const auto mode = resolveOverlayMode();

    // Dismissable when the overlay is up only because the user invoked
    // it during the demo window. Once the demo expires, the overlay is
    // mandatory — Cancel is hidden so the user can't dismiss back into
    // a passthrough-only plugin.
    overlay.setDismissable (mode == BetaOverlay::Mode::Activate
                            && ! proc.isDemoExpired());

    if (mode != lastOverlayMode)
    {
        overlay.setMode (mode);
        lastOverlayMode = mode;
    }

    // Activate pill is visible iff we're unlicensed, demo isn't expired,
    // and the overlay isn't already up. Hidden in every other state.
    const bool pillActive = ! proc.isLicensed()
                         && ! proc.isDemoExpired()
                         && mode == BetaOverlay::Mode::Hidden;
    if (activatePillBtn != nullptr)
    {
        activatePillBtn->setVisible (pillActive);
        activatePillBtn->setEnabled (pillActive);
    }

    // Tester name is captured by paint() into the header. Mirror it here
    // so a successful activation triggers a single repaint instead of
    // every timer tick reading the string.
    const auto name = proc.getTesterName();
    if (name != lastTesterName)
    {
        lastTesterName = name;
        repaint (juce::Rectangle<int> (0, 0, kWinW, kHeaderH));
    }
}

// ─────────────────────────────────────────────────────────────────────────────

void LivestreamLevelerEditor::resized()
{
    const int knobAreaW = kWinW - kKnobAreaX - kKnobAreaR;
    const int knobAreaH = kWinH - kKnobAreaY - kKnobAreaB;
    const int rowH      = (knobAreaH - kRowGap) / 2;

    constexpr int kKnobsPerRow = 5;
    const int cellW   = knobAreaW / kKnobsPerRow;

    // Each knob "cell" is laid out as:
    //   [arc + value text-box]  (slider bounds)
    //   small gap
    //   [label]
    constexpr int kSliderW = 130;
    constexpr int kSliderH = 132;   // arc area + 26 px text-box
    constexpr int kLabelH  = 22;
    constexpr int kLabelGap = 4;

    auto layoutRow = [&] (juce::Slider* knobs[kKnobsPerRow], juce::Label* labels[kKnobsPerRow], int rowY)
    {
        const int bodyTop  = rowY + kHeaderBarH;
        const int bodyH    = rowH - kHeaderBarH;
        const int blockH   = kSliderH + kLabelGap + kLabelH;
        const int blockY   = bodyTop + (bodyH - blockH) / 2;

        for (int i = 0; i < kKnobsPerRow; ++i)
        {
            const int cellX = kKnobAreaX + i * cellW;
            const int sx    = cellX + (cellW - kSliderW) / 2;
            knobs[i]->setBounds  (sx, blockY, kSliderW, kSliderH);
            labels[i]->setBounds (cellX, blockY + kSliderH + kLabelGap - 3, cellW, kLabelH);
        }
    };

    // L-shape AGC layout:
    //   Row 1: Input Trim · Target LUFS · Range · Pull · Speed
    //   Row 2: Dialog Bias · Gate || Vari Comp · Vari Sat · True Peak
    // Dialog Bias and Gate continue the AGC group on row 2's left side;
    // the remaining three knobs sit under the "Vari & Limiter" banner.
    juce::Slider* row1Knobs[5]  = { &inTrimKnob,    &targetKnob,    &rangeKnob, &depthKnob, &speedKnob      };
    juce::Label*  row1Labels[5] = { &inTrimLbl,     &targetLbl,     &rangeLbl,  &depthLbl,  &speedLbl       };
    juce::Slider* row2Knobs[5]  = { &dialogBiasKnob,&gateKnob,      &glueKnob,  &variSatKnob,   &ceilingKnob    };
    juce::Label*  row2Labels[5] = { &dialogBiasLbl, &gateLbl,       &glueLbl,   &variSatLbl,    &ceilingLbl     };

    layoutRow (row1Knobs, row1Labels, kKnobAreaY);
    layoutRow (row2Knobs, row2Labels, kKnobAreaY + rowH + kRowGap);

    // Vari Mode pill — single-label click-to-cycle, sized to fit the
    // longest label ("DIALOG") with comfortable padding. Centred on
    // the boundary between Vari Comp (col 2) and Vari Sat (col 3)
    // since the same mode drives both knobs.
    if (variModeButton)
    {
        constexpr int kBtnW   = 63;     // sized to fit "DIALOG" with a small margin
        constexpr int kBtnH   = 22;
        constexpr int kBtnGap = -2;
        constexpr int kVariCompCol = 2;     // Vari Comp's column on row 2

        const int row2Y       = kKnobAreaY + rowH + kRowGap;
        const int row2BodyTop = row2Y + kHeaderBarH;
        const int row2BodyH   = rowH - kHeaderBarH;
        const int blockH      = kSliderH + kLabelGap + kLabelH;
        const int row2BlockY  = row2BodyTop + (row2BodyH - blockH) / 2;
        const int labelBottom = row2BlockY + blockH;

        // Centre on the col 2 / col 3 boundary = kKnobAreaX + 3·cellW.
        const int boundaryX = kKnobAreaX + (kVariCompCol + 1) * cellW;

        variModeButton->setBounds (boundaryX - kBtnW / 2,
                                   labelBottom + kBtnGap,
                                   kBtnW, kBtnH);
    }

    // Vocal Rider pill — mirrors the Vari Mode pill's placement, but on
    // row 1 col 4 (Speed). Same compact size so the two pills read as
    // siblings (knob-attached overrides) regardless of which row they
    // sit on.
    if (vocalRiderButton)
    {
        // Match the AUTO pill exactly so the two read as siblings.
        constexpr int kBtnW       = 65;
        constexpr int kBtnH       = 22;
        constexpr int kBtnGap     = 1;      // 2 px lower than the AUTO pill's −1
        constexpr int kSpeedCol   = 4;

        const int row1Y       = kKnobAreaY;
        const int row1BodyTop = row1Y + kHeaderBarH;
        const int row1BodyH   = rowH - kHeaderBarH;
        const int blockH      = kSliderH + kLabelGap + kLabelH;
        const int row1BlockY  = row1BodyTop + (row1BodyH - blockH) / 2;
        const int labelBottom = row1BlockY + blockH;

        const int cellX  = kKnobAreaX + kSpeedCol * cellW;
        const int cellCx = cellX + cellW / 2;

        vocalRiderButton->setBounds (cellCx - kBtnW / 2,
                                     labelBottom + kBtnGap,
                                     kBtnW, kBtnH);
    }

    // Header right-stack pills, laid out right-to-left:
    //   Bypass  — far right
    //   Lock    — left of Bypass
    //   Detail  — leftmost of the stack
    constexpr int kDetailBtnW = 80;
    const int btnY      = (kHeaderH - kHeaderBtnH) / 2;
    const int bypassX   = kWinW - kPadX - kHeaderBtnW;
    const int lockX     = bypassX - kHeaderBtnGap - kShowModeBtnW;
    const int detailX   = lockX   - kHeaderBtnGap - kDetailBtnW;

    bypassButton  .setBounds (bypassX,  btnY, kHeaderBtnW,   kHeaderBtnH);
    showModeButton.setBounds (lockX,    btnY, kShowModeBtnW, kHeaderBtnH);
    detailButton  .setBounds (detailX,  btnY, kDetailBtnW,   kHeaderBtnH);

    // Preset bar — anchored to the right side just left of the mkc
    // logo (whose own X is computed inside paint() from rightStackW).
    // Centered placement collided with the logo once we added the One
    // Knob pill to the right stack; this guarantees a fixed gap
    // regardless of right-stack width.
    constexpr int kLogoApproxW = 80;
    constexpr int kPresetLogoGap = 10;
    const int rightStackTotalW = kHeaderBtnW + kShowModeBtnW + kDetailBtnW + kHeaderBtnGap * 2;
    const int logoLeftX  = kWinW - kPadX - rightStackTotalW - 12 - kLogoApproxW;
    const int presetEndX = logoLeftX - kPresetLogoGap;
    presetBar.setBounds (presetEndX - kPresetW,
                         (kHeaderH - kPresetH) / 2,
                         kPresetW, kPresetH);

    // "Activate" pill, right side of the AGC / Gain Activity banner.
    // Banner top = kKnobAreaY, banner height = kHeaderBarH. Anchor the
    // pill to the right edge of the knob area so it sits at the far
    // end of the banner regardless of which mode draws the banner
    // (full-width AGC vs. trimmed Gain Activity in One Knob mode) —
    // both banners share the same right edge.
    constexpr int kPillW = 118;
    constexpr int kPillH = 24;
    const int pillX = kWinW - kKnobAreaR - 12 - kPillW;
    const int pillY = kKnobAreaY + (kHeaderBarH - kPillH) / 2;
    if (activatePillBtn != nullptr)
        activatePillBtn->setBounds (pillX, pillY, kPillW, kPillH);

    // ── Master EQ drawer: three bands across the body region ──────────────
    // Knobs match the main panel's size (kSliderW × kSliderH). Each band is a
    // gain knob + a mode pill + a frequency knob, sharing one band label.
    {
        constexpr int kEqKnobW = 130;   // == kSliderW
        constexpr int kEqKnobH = 132;   // == kSliderH (arc + 26 px text-box)
        constexpr int kEqLblH  = 22;
        constexpr int kPillW   = 62;    // fits "NARROW"
        constexpr int kPillH   = 22;
        constexpr int kSideGap = 6;     // knob ↔ pill

        const int eqCellW = (kWinW - 2 * kPadX) / 3;
        const int lblY    = kEqBodyY + 8;
        const int knobY   = kEqBodyY + 30;
        // Pill sits low, centred on the knobs' text-box row (the bottom 26 px
        // of each knob) so it reads as sitting between the dB and Hz readouts.
        constexpr int kTextBoxH = 26;
        const int pillY   = knobY + (kEqKnobH - kTextBoxH) + (kTextBoxH - kPillH) / 2;
        const int rowW    = 2 * kEqKnobW + 2 * kSideGap + kPillW;

        juce::Slider* gains[3] = { &eqLowGainKnob, &eqMidGainKnob, &eqHighGainKnob };
        juce::Slider* freqs[3] = { &eqLowFreqKnob, &eqMidFreqKnob, &eqHighFreqKnob };
        juce::Label*  lbls [3] = { &eqLowLbl,      &eqMidLbl,      &eqHighLbl      };
        EqModePill*   pills[3] = { &eqLowModeBtn,  &eqMidQBtn,     &eqHighModeBtn  };

        for (int i = 0; i < 3; ++i)
        {
            const int cellX = kPadX + i * eqCellW;
            lbls[i]->setBounds (cellX, lblY, eqCellW, kEqLblH);

            const int gainX = cellX + (eqCellW - rowW) / 2;
            const int pillX = gainX + kEqKnobW + kSideGap;
            const int freqX = pillX + kPillW + kSideGap;
            gains[i]->setBounds (gainX, knobY, kEqKnobW, kEqKnobH);
            pills[i]->setBounds (pillX, pillY, kPillW, kPillH);
            freqs[i]->setBounds (freqX, knobY, kEqKnobW, kEqKnobH);
        }
    }

    // Overlay (licensing gate) covers the whole current window, drawer
    // included, so the EQ is gated behind activation just like the rest.
    overlay.setBounds (0, 0, getWidth(), getHeight());
}

// ─────────────────────────────────────────────────────────────────────────────

void LivestreamLevelerEditor::applyShowModeLock()
{
    const bool  clickable = ! showModeLocked;
    const float dimAlpha  = showModeLocked ? 0.55f : 1.0f;

    auto guard = [clickable, dimAlpha] (juce::Component& c)
    {
        c.setInterceptsMouseClicks (clickable, clickable);
        c.setAlpha (dimAlpha);
    };

    for (auto* s : { &inTrimKnob, &targetKnob, &rangeKnob, &speedKnob, &gateKnob,
                     &dialogBiasKnob, &depthKnob, &glueKnob, &variSatKnob, &ceilingKnob,
                     &eqLowGainKnob, &eqMidGainKnob, &eqHighGainKnob,
                     &eqLowFreqKnob, &eqMidFreqKnob, &eqHighFreqKnob })
        guard (*s);

    for (auto* b : { &eqLowModeBtn, &eqHighModeBtn, &eqMidQBtn })
        guard (*b);

    guard (bypassButton);
    guard (presetBar);
    guard (detailButton);   // can't switch modes mid-show
    if (vocalRiderButton)
        guard (*vocalRiderButton);
    if (variModeButton)
        guard (*variModeButton);

    // showModeButton itself stays full-brightness and clickable so the
    // lock can be released. Marker drags (Target/Gate on the LUFS bar)
    // are gated separately in mouseDown().
}

// ─── One-knob mode ───────────────────────────────────────────────────────────

void LivestreamLevelerEditor::applyOneKnobMode (bool oneKnob)
{
    currentOneKnobMode = oneKnob;

    // One Knob toggle visual = same boolean as the mode itself: lit
    // means one-knob mode is active.
    detailButton.setToggleState (oneKnob, juce::dontSendNotification);

    // Knobs / labels / mode pills — everything except Input Trim is
    // hidden when one-knob mode is on.
    const bool showAll = ! oneKnob;
    targetKnob   .setVisible (showAll);
    rangeKnob    .setVisible (showAll);
    speedKnob    .setVisible (showAll);
    gateKnob     .setVisible (showAll);
    dialogBiasKnob.setVisible (showAll);
    depthKnob    .setVisible (showAll);
    glueKnob     .setVisible (showAll);
    variSatKnob  .setVisible (showAll);
    ceilingKnob  .setVisible (showAll);

    targetLbl    .setVisible (showAll);
    rangeLbl     .setVisible (showAll);
    speedLbl     .setVisible (showAll);
    gateLbl      .setVisible (showAll);
    dialogBiasLbl.setVisible (showAll);
    depthLbl     .setVisible (showAll);
    glueLbl      .setVisible (showAll);
    variSatLbl   .setVisible (showAll);
    ceilingLbl   .setVisible (showAll);

    if (variModeButton)   variModeButton  ->setVisible (showAll);
    if (vocalRiderButton) vocalRiderButton->setVisible (showAll);

    // Preset bar stays visible in both modes, but is greyed out and
    // non-clickable in One Knob mode — the mode's promise is "factory
    // defaults under the hood," so letting a tester swap presets there
    // would change those defaults out from under them. Showing the bar
    // dimmed signals "you're at the default preset" without offering a
    // change.
    presetBar.setVisible (true);
    presetBar.setAlpha (oneKnob ? 0.45f : 1.0f);
    presetBar.setInterceptsMouseClicks (! oneKnob, ! oneKnob);

    // Input Trim and its label stay visible in both modes.
    inTrimKnob.setVisible (true);
    inTrimLbl .setVisible (true);

    // One-knob mode promises "factory defaults under the hood", so the EQ
    // drawer is force-collapsed and its tab hidden — same intent as hiding
    // the other knobs. refreshEqVisibility() (and the window-height update
    // it triggers) reads currentOneKnobMode, just set above.
    if (oneKnob)
        eqExpanded = false;
    refreshEqVisibility();

    repaint();
}

// ─── Master EQ drawer ──────────────────────────────────────────────────────

void LivestreamLevelerEditor::applyEqExpanded (bool expanded)
{
    eqExpanded = expanded;
    refreshEqVisibility();
    repaint();
}

void LivestreamLevelerEditor::refreshEqVisibility()
{
    // Band controls show only when the drawer is open and we're not in
    // One-Knob mode. The tab itself is painted (not a component); its
    // visibility is gated on currentOneKnobMode inside paint()/mouseDown().
    const bool showBody = eqExpanded && ! currentOneKnobMode;
    for (auto* s : { &eqLowGainKnob, &eqMidGainKnob, &eqHighGainKnob,
                     &eqLowFreqKnob, &eqMidFreqKnob, &eqHighFreqKnob })
        s->setVisible (showBody);
    for (auto* l : { &eqLowLbl, &eqMidLbl, &eqHighLbl })
        l->setVisible (showBody);
    for (auto* b : { &eqLowModeBtn, &eqHighModeBtn, &eqMidQBtn })
        b->setVisible (showBody);

    updateWindowHeight();
}

void LivestreamLevelerEditor::updateWindowHeight()
{
    const int h = currentOneKnobMode ? kWinH
                : eqExpanded          ? kWinHExpanded
                                      : kWinHCollapsed;
    if (getHeight() != h)
        setSize (kWinW, h);
}

bool LivestreamLevelerEditor::anyEqBandActive() const
{
    auto on = [this] (const char* id)
    {
        return std::abs (proc.apvts.getRawParameterValue (id)->load()) > 0.05f;
    };
    return on ("eqLowGain") || on ("eqMidGain") || on ("eqHighGain");
}

void LivestreamLevelerEditor::updateEqGainColours()
{
    auto mode = [this] (const char* id)
    {
        return proc.apvts.getRawParameterValue (id)->load() > 0.5f ? 1 : 0;
    };

    auto apply = [] (juce::Slider& knob, int m, int& cached)
    {
        if (m == cached) return;
        cached = m;
        knob.setColour (juce::Slider::rotarySliderFillColourId,
                        m ? kCol_brandCoral : kCol_brandSage);
        knob.repaint();
    };

    apply (eqLowGainKnob,  mode ("eqLowMode"),  currentEqLowMode);
    apply (eqHighGainKnob, mode ("eqHighMode"), currentEqHighMode);
    apply (eqMidGainKnob,  mode ("eqMidQ"),     currentEqMidQ);
}

void LivestreamLevelerEditor::resetParamsToDefaults()
{
    // Walk every APVTS param, restore to default. Skip:
    //   - bypass: operational state, not a tonal choice
    //   - oneKnobMode: the toggle itself, set separately
    //   - inTrim: the one knob the user keeps control of
    for (auto* p : proc.apvts.processor.getParameters())
    {
        auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (p);
        if (ranged == nullptr) continue;
        const auto& id = ranged->paramID;
        if (id == "bypass" || id == "oneKnobMode" || id == "inTrim")
            continue;
        ranged->beginChangeGesture();
        ranged->setValueNotifyingHost (ranged->getDefaultValue());
        ranged->endChangeGesture();
    }

    // Drop the stored preset name so the header bar reads "Start Here"
    // (the factory-defaults fallback in refreshPresetBar). Without this,
    // a user who loaded "LOUD AND PROUD" then re-engaged One Knob mode
    // would see the old name in the bar even though the params are now
    // defaults.
    proc.apvts.state.setProperty ("currentPreset", juce::String(), nullptr);
    refreshPresetBar();
}

void LivestreamLevelerEditor::promptEnterOneKnobMode()
{
    juce::AlertWindow::showAsync (
        juce::MessageBoxOptions()
            .withIconType (juce::MessageBoxIconType::QuestionIcon)
            .withTitle ("Return to One-Knob Mode?")
            .withMessage ("All knobs except Input Trim will reset to factory defaults. "
                          "Your current settings will be lost.")
            .withButton ("Reset and continue")
            .withButton ("Cancel"),
        [this] (int r)
        {
            if (r != 1)
            {
                // User cancelled — knobs stay visible, button stays unlit.
                detailButton.setToggleState (false, juce::dontSendNotification);
                return;
            }
            resetParamsToDefaults();
            proc.apvts.getParameter ("oneKnobMode")->setValueNotifyingHost (1.0f);
        });
}

// ─── Preset menu ─────────────────────────────────────────────────────────────

void LivestreamLevelerEditor::refreshPresetBar()
{
    if (presetMgr == nullptr) return;
    const auto cur = presetMgr->getCurrentName();
    // Empty currentPreset means a fresh instance, or a host session
    // saved before the preset system existed. createLayout defaults
    // match "Start Here" exactly, so that's the honest fallback.
    presetBar.setPresetText (cur.isEmpty() ? juce::String ("Start Here") : cur);
}

namespace
{
    // PopupMenu ID ranges. juce::PopupMenu uses positive ints; 0 means
    // "menu was dismissed without a selection." We carve out three
    // disjoint ranges so the result handler can dispatch by range.
    constexpr int kFactoryIdBase = 1;       // 1..999
    constexpr int kUserIdBase    = 1000;    // 1000..9999
    constexpr int kCmdSaveAs     = 10001;
    constexpr int kCmdRename     = 10002;
    constexpr int kCmdDelete     = 10003;
    constexpr int kCmdRevealUser = 10004;
}

void LivestreamLevelerEditor::showPresetMenu()
{
    if (presetMgr == nullptr) return;

    // Always rescan before showing — the user might have dropped a
    // .preset file into the folder from Finder, or saved one from a
    // second plugin instance in the same session.
    presetMgr->rescanUser();

    juce::PopupMenu m;
    const auto curName = presetMgr->getCurrentName();
    const auto& fac    = presetMgr->getFactory();
    const auto& usr    = presetMgr->getUser();

    for (int i = 0; i < fac.size(); ++i)
    {
        const bool ticked = fac[i].name.equalsIgnoreCase (curName);
        m.addItem (kFactoryIdBase + i, fac[i].name, /*enabled*/ true, ticked);
    }

    if (! usr.isEmpty())
    {
        m.addSeparator();
        m.addSectionHeader ("User Presets");
        for (int i = 0; i < usr.size(); ++i)
        {
            const bool ticked = usr[i].name.equalsIgnoreCase (curName);
            m.addItem (kUserIdBase + i, usr[i].name, true, ticked);
        }
    }

    m.addSeparator();
    // Three ASCII dots, not the Unicode ellipsis — JUCE's default String
    // construction from a const char* is locale-dependent and renders the
    // 0x2026 byte sequence as mojibake in the popup on some hosts.
    m.addItem (kCmdSaveAs, "Save As...");
    m.addItem (kCmdRename, "Rename...", presetMgr->isCurrentUser());
    m.addItem (kCmdDelete, "Delete",      presetMgr->isCurrentUser());
    m.addSeparator();
    m.addItem (kCmdRevealUser, "Reveal User Presets Folder");

    m.showMenuAsync (juce::PopupMenu::Options()
                         .withTargetComponent (&presetBar)
                         .withMinimumWidth (presetBar.getWidth()),
                     [this] (int result)
                     {
                         if (result == 0 || presetMgr == nullptr) return;

                         if (result >= kFactoryIdBase && result < kUserIdBase)
                         {
                             presetMgr->loadFactory (result - kFactoryIdBase);
                             refreshPresetBar();
                             return;
                         }
                         if (result >= kUserIdBase && result < 10000)
                         {
                             presetMgr->loadUser (result - kUserIdBase);
                             refreshPresetBar();
                             return;
                         }
                         switch (result)
                         {
                             case kCmdSaveAs:     promptSaveAs(); break;
                             case kCmdRename:     promptRename(); break;
                             case kCmdDelete:     promptDelete(); break;
                             case kCmdRevealUser: mkc::PresetManager::getUserDir().revealToUser(); break;
                             default: break;
                         }
                     });
}

void LivestreamLevelerEditor::promptSaveAs()
{
    auto* aw = new juce::AlertWindow ("Save Preset",
                                      "Name the preset:",
                                      juce::MessageBoxIconType::NoIcon);
    aw->addTextEditor ("name", presetMgr->getCurrentName(), {});
    aw->addButton ("Save",   1, juce::KeyPress (juce::KeyPress::returnKey));
    aw->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    aw->enterModalState (true,
                         juce::ModalCallbackFunction::create (
                             [this, aw] (int r)
                             {
                                 std::unique_ptr<juce::AlertWindow> owner (aw);
                                 if (r != 1 || presetMgr == nullptr) return;
                                 const auto name = aw->getTextEditorContents ("name");
                                 juce::String err;
                                 if (! presetMgr->saveAs (name, err))
                                 {
                                     juce::AlertWindow::showAsync (
                                         juce::MessageBoxOptions()
                                             .withIconType (juce::MessageBoxIconType::WarningIcon)
                                             .withTitle ("Couldn't save preset")
                                             .withMessage (err)
                                             .withButton ("OK"),
                                         nullptr);
                                     return;
                                 }
                                 refreshPresetBar();
                             }),
                         true);
}

void LivestreamLevelerEditor::promptRename()
{
    if (presetMgr == nullptr || ! presetMgr->isCurrentUser()) return;

    auto* aw = new juce::AlertWindow ("Rename Preset",
                                      "New name:",
                                      juce::MessageBoxIconType::NoIcon);
    aw->addTextEditor ("name", presetMgr->getCurrentName(), {});
    aw->addButton ("Rename", 1, juce::KeyPress (juce::KeyPress::returnKey));
    aw->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    aw->enterModalState (true,
                         juce::ModalCallbackFunction::create (
                             [this, aw] (int r)
                             {
                                 std::unique_ptr<juce::AlertWindow> owner (aw);
                                 if (r != 1 || presetMgr == nullptr) return;
                                 const auto name = aw->getTextEditorContents ("name");
                                 juce::String err;
                                 if (! presetMgr->renameCurrentUser (name, err))
                                 {
                                     juce::AlertWindow::showAsync (
                                         juce::MessageBoxOptions()
                                             .withIconType (juce::MessageBoxIconType::WarningIcon)
                                             .withTitle ("Couldn't rename preset")
                                             .withMessage (err)
                                             .withButton ("OK"),
                                         nullptr);
                                     return;
                                 }
                                 refreshPresetBar();
                             }),
                         true);
}

void LivestreamLevelerEditor::promptDelete()
{
    if (presetMgr == nullptr || ! presetMgr->isCurrentUser()) return;

    const auto name = presetMgr->getCurrentName();
    juce::AlertWindow::showAsync (
        juce::MessageBoxOptions()
            .withIconType (juce::MessageBoxIconType::QuestionIcon)
            .withTitle ("Delete preset?")
            .withMessage ("Permanently delete \"" + name + "\"?")
            .withButton ("Delete")
            .withButton ("Cancel"),
        [this] (int r)
        {
            if (r != 1 || presetMgr == nullptr) return;
            juce::String err;
            if (! presetMgr->deleteCurrentUser (err))
            {
                juce::AlertWindow::showAsync (
                    juce::MessageBoxOptions()
                        .withIconType (juce::MessageBoxIconType::WarningIcon)
                        .withTitle ("Couldn't delete preset")
                        .withMessage (err)
                        .withButton ("OK"),
                    nullptr);
                return;
            }
            refreshPresetBar();
        });
}

// ─────────────────────────────────────────────────────────────────────────────

void LivestreamLevelerEditor::mouseMove (const juce::MouseEvent& e)
{
    // In one-knob (or locked) mode the markers aren't draggable, so
    // don't hint that they are.
    if (currentOneKnobMode || showModeLocked)
    {
        setMouseCursor (juce::MouseCursor::NormalCursor);
        return;
    }

    const auto p = e.position;

    // EQ drawer tab — pointing-hand hint over the collapse/expand handle.
    if (p.y >= (float) kEqTabY && p.y < (float) (kEqTabY + kEqTabH))
    {
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        return;
    }

    const auto tArea = markerHitArea ((float) kTargetMarkerCx, lufsToY (currentTargetLufs));
    const auto gArea = markerHitArea ((float) kGateMarkerCx,   lufsToY (currentGateLufs));

    if (tArea.contains (p) || gArea.contains (p))
        setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
    else
        setMouseCursor (juce::MouseCursor::NormalCursor);
}

void LivestreamLevelerEditor::mouseDown (const juce::MouseEvent& e)
{
    if (showModeLocked) return;

    // One-knob mode locks every adjustable param except Input Trim
    // (knob) and the demo / activation flow. The Target and Gate
    // markers on the LUFS bar are also "params" — gate them too so
    // the only thing a one-knob user can change is the Input Trim
    // knob itself.
    if (currentOneKnobMode) return;

    // Master EQ drawer tab — toggles expand/collapse. The tab spans the
    // full width below the main panel; only active when not locked / not
    // one-knob (both handled by the early returns above).
    if (e.position.y >= (float) kEqTabY
     && e.position.y <  (float) (kEqTabY + kEqTabH))
    {
        applyEqExpanded (! eqExpanded);
        return;
    }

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

void LivestreamLevelerEditor::mouseDrag (const juce::MouseEvent& e)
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

void LivestreamLevelerEditor::mouseUp (const juce::MouseEvent&)
{
    if (activeDrag == Drag::Target)
        proc.apvts.getParameter ("target")->endChangeGesture();
    else if (activeDrag == Drag::Gate)
        proc.apvts.getParameter ("gate")->endChangeGesture();

    activeDrag = Drag::None;
}

// ─────────────────────────────────────────────────────────────────────────────

void LivestreamLevelerEditor::timerCallback()
{
    // Re-check beta expiration about once a minute (timer is 30 Hz). If
    // the state flipped, syncOverlayState() will swap the overlay mode.
    if (++betaCheckCounter >= 30 * 60)
    {
        betaCheckCounter = 0;
        proc.refreshBetaExpiration();
    }
    syncOverlayState();

    // One-knob mode follows the APVTS param. Detect changes (e.g. the
    // host restored a session in the other mode, or the user toggled
    // via automation) and re-apply visibility.
    const bool oneKnobNow = proc.apvts.getRawParameterValue ("oneKnobMode")->load() > 0.5f;
    if (oneKnobNow != currentOneKnobMode)
        applyOneKnobMode (oneKnobNow);

    // EQ gain-ring colour follows each band's shelf/peak (and wide/narrow)
    // mode; cheap change-detected sync so host/preset changes are reflected.
    updateEqGainColours();

    // Repaint the demo countdown badge once a second while unlicensed.
    // Cheap repaint — just the 14 px strip below the title.
    if (! proc.isLicensed() && ! proc.isDemoExpired())
    {
        const auto remaining = proc.getDemoRemainingMs();
        const int newSec = (int) (remaining / 1000);
        if (newSec != lastDemoSecShown)
        {
            lastDemoSecShown = newSec;
            repaint (juce::Rectangle<int> (0, kHeaderH - 22, getWidth(), 22));
        }
    }

    // If the host restored a session (setStateInformation), the
    // currentPreset property may have changed under us — refresh the
    // bar so it reads whatever the project saved. Cheap string compare
    // gated by a cached value, so this is a no-op on every other tick.
    if (presetMgr != nullptr)
    {
        const auto cur = presetMgr->getCurrentName();
        const auto shown = cur.isEmpty() ? juce::String ("Start Here") : cur;
        if (shown != lastPresetShown)
        {
            lastPresetShown = shown;
            presetBar.setPresetText (shown);
        }
    }

    const float l   = proc.getShortTermLufs();      // smooth — drives OUT half + AGC center
    const float li  = proc.getInputShortTermLufs(); // post-trim/pre-AGC — drives IN half
    const float lm  = proc.getMomentaryLufs();      // bouncy — drives the M hero readout
    const float pk  = proc.getOutputPeakDb();
    const float lvl = proc.getLevelerGrDb();
    const float vb  = proc.getDialogBiasDb();
    const float lim = proc.getLimiterGrDb();
    const float tg  = proc.apvts.getRawParameterValue ("target")   ->load();
    const float gt  = proc.apvts.getRawParameterValue ("gate")     ->load();
    // Boost / cut zones on the LUFS meter mirror the AGC's actual reach.
    // The processor derives these from agcRange (×1.5 boost, ×2.4 cut as
    // of v0.4.2); re-derive them here with the same scaling so the visible
    // zones expand and contract as the Range knob moves. Cut stays signed
    // negative — the paint code uses (centerY − mc·pixPerDb) and
    // expects mc < 0 to walk downward.
    const float ar  = proc.apvts.getRawParameterValue ("agcRange") ->load();
    const float mb  =  ar * 1.5f;
    const float mc  = -ar * 2.4f;
    const float dbk = proc.apvts.getRawParameterValue ("voiceBias")->load();  // legacy id
    const bool  ga  = proc.isGateActive();

    // Peak-hold ballistics: instant attack, 1.5s hold, 12 dB/s decay.
    if (pk >= peakHoldDb)
    {
        peakHoldDb = pk;
        peakHoldTimer = 0.0f;
    }
    else
    {
        peakHoldTimer += 1.0f / 30.0f;
        if (peakHoldTimer > 1.5f)
            peakHoldDb = juce::jmax (-24.0f, peakHoldDb - 12.0f / 30.0f);
    }

    // RMS smoother — display ballistics only. Not a true RMS, just a slow
    // follow of (peak - 3) so the peak meter shows a stable underbar.
    rmsSmoothDb += (pk - 3.0f - rmsSmoothDb) * 0.08f;

    // AGC gain history — push the latest leveler GR into the ring buffer.
    // grHistoryIdx points at the oldest sample (next slot to overwrite),
    // so reading [idx, idx+1, ..., idx+N-1] mod N walks chronologically
    // from oldest to newest. Drives the sparkline in paint().
    grHistory[grHistoryIdx] = lvl;
    grHistoryIdx = (grHistoryIdx + 1) % kGrHistorySize;

    // Input Trim meter — mirrors the LUFS bar's TRGT and DBIAS lines onto
    // the knob's inner ring. Fill position is IN LUFS minus TRGT
    // (post-trim, pre-AGC), so dialling Input Trim swings the fill
    // directly through the coral TRGT zone (music landing) and the sage
    // DBIAS zone (dialog landing). No extra smoothing — the input meter
    // already feeds us a 3 s short-term value.
    {
        // First-tick seed: write properties off the left edge of the
        // visible scale so the TRGT and DBIAS zones render from editor
        // open, even before audio arrives. Without this the LnF skips
        // the whole ring (no property → no render) and a freshly-
        // booted plugin shows a bare knob.
        if (currentTrimGrEmaDb < -900.0f)
        {
            currentTrimGrEmaDb = -100.0f;
            inTrimKnob.getProperties().set ("trimInLufsDelta", -100.0f);
            inTrimKnob.getProperties().set ("trimDbiasLu",     dbk);
            inTrimKnob.repaint();
        }

        // Fill and off-scale detection ignore the AGC gate — gate
        // cycles during dialog pauses don't represent a change in the
        // operator's program, and using gate-active to freeze/clear
        // the LOW indicator caused it to flicker between every word.
        // li > -90 is the only floor: true silence (no signal at all)
        // still clears so a closed DAW doesn't pulse LOW forever.
        int rawOffScale = 0;
        if (li > -90.0f)
        {
            const float deltaLu = li - tg;
            if (std::abs (deltaLu - currentTrimGrEmaDb) > 0.05f)
            {
                currentTrimGrEmaDb = deltaLu;
                inTrimKnob.getProperties().set ("trimInLufsDelta", deltaLu);
                inTrimKnob.repaint();
            }

            // Asymmetric ring thresholds — keep in sync with the LnF.
            // Hysteresis: enter at the threshold, exit only after 1 LU
            // back inside the visible range so a signal that hovers
            // near the boundary doesn't flutter LOW on and off.
            constexpr float kLowThreshLu  = -14.0f;
            constexpr float kHotThreshLu  = +7.0f;
            constexpr float kHysteresisLu = 1.0f;
            if      (deltaLu < kLowThreshLu)                                          rawOffScale = 1;
            else if (deltaLu > kHotThreshLu)                                          rawOffScale = 2;
            else if (currentTrimOffScale == 1 && deltaLu < kLowThreshLu + kHysteresisLu) rawOffScale = 1;
            else if (currentTrimOffScale == 2 && deltaLu > kHotThreshLu - kHysteresisLu) rawOffScale = 2;
        }

        // Fade envelope — 1 when the indicator should be visible,
        // ramped at ~450 ms in / ~300 ms out so the user sees a soft
        // bloom rather than a hard pop. Fade-out is slightly faster
        // because relief from LOW/HOT shouldn't linger.
        constexpr float kFadeIn  = 1.0f / 14.0f;   // ~470 ms @ 30 Hz
        constexpr float kFadeOut = 1.0f / 9.0f;    // ~300 ms @ 30 Hz
        const float fadeTarget = (rawOffScale != 0) ? 1.0f : 0.0f;
        float       newFade    = currentTrimFadeNorm;
        if      (fadeTarget > currentTrimFadeNorm) newFade = std::min (currentTrimFadeNorm + kFadeIn,  1.0f);
        else if (fadeTarget < currentTrimFadeNorm) newFade = std::max (currentTrimFadeNorm - kFadeOut, 0.0f);

        // Hold the last non-zero state during fade-out so the LnF keeps
        // the correct colour (sage/coral) while the alpha ramps down.
        // Only clear to 0 once the fade has fully completed.
        int displayOffScale = currentTrimOffScale;
        if      (rawOffScale != 0)   displayOffScale = rawOffScale;
        else if (newFade <= 0.005f)  displayOffScale = 0;

        const bool stateChanged = (displayOffScale != currentTrimOffScale);
        const bool fadeChanged  = std::abs (newFade - currentTrimFadeNorm) > 0.001f;

        if (stateChanged)
        {
            currentTrimOffScale = displayOffScale;
            inTrimKnob.getProperties().set ("trimOffScale", displayOffScale);
        }
        if (fadeChanged)
        {
            currentTrimFadeNorm = newFade;
            inTrimKnob.getProperties().set ("trimOffScaleFade", newFade);
        }
        // Repaint each tick while the indicator is visible so both the
        // 1.5 Hz pulse and the fade envelope animate smoothly.
        if (stateChanged || fadeChanged || currentTrimFadeNorm > 0.005f)
        {
            inTrimKnob.repaint();
        }

        // DBIAS is knob state, not audio — push whenever the user
        // moves the DBIAS knob so the sage zone tracks even during
        // silence.
        if (std::abs (dbk - currentDialogBiasLu) > 0.01f)
        {
            inTrimKnob.getProperties().set ("trimDbiasLu", dbk);
            inTrimKnob.repaint();
        }
    }

    // Speed knob motion glow — fast EMA of |d(GR)/dt|. AGC moving
    // briskly → bright coral inner disc; AGC steady → dim. Gives the
    // user a live read on whether the leveler is actually working
    // hard right now (independent of where the Speed knob is set).
    // ~300 ms time constant smooths frame-to-frame jitter without
    // hiding the rapid corrections we want to highlight. Scale tuned
    // so a 6 dB/s correction (≈ 0.2 dB / tick at 30 Hz) reads as
    // ~near-full glow.
    {
        constexpr float kMotionEmaAlpha = 1.0f / 9.0f;   // ~300 ms @ 30 Hz
        constexpr float kMotionScale    = 5.0f;          // |dGR| → 0..1 norm

        const float instantRate = std::abs (lvl - prevLvlGr);
        prevLvlGr = lvl;
        speedMotionEma += kMotionEmaAlpha * (instantRate - speedMotionEma);

        const float motionNorm = juce::jlimit (0.0f, 1.0f,
                                               speedMotionEma * kMotionScale);
        // Sign-aware colour: lvl follows "+ = cut, − = boost" so the
        // glow turns coral while the AGC is cutting and sage while
        // it's boosting. Tracks live signed GR rather than the EMA so
        // the colour flips immediately when the AGC reverses direction.
        const bool speedCutSide = (lvl >= 0.0f);
        const auto speedCol = speedCutSide ? kCol_brandCoral : kCol_brandSage;

        const bool magChanged  = std::abs (motionNorm - currentSpeedMotionNorm) > 0.01f;
        const bool sideChanged = speedCutSide != currentSpeedMotionCutSide;
        if (magChanged || sideChanged)
        {
            currentSpeedMotionNorm    = motionNorm;
            currentSpeedMotionCutSide = speedCutSide;
            speedKnob.getProperties().set ("speedMotion", motionNorm);
            speedKnob.getProperties().set ("speedMotionColour", speedCol.toString());
            speedKnob.repaint();
        }

        // Vocal Rider override → dim the Speed knob's outer arc so the
        // user can see at a glance the knob isn't currently driving
        // anything. Inner-disc motion glow stays bright (still shows
        // real AGC motion regardless of what's setting attack/release).
        const bool riderOn = proc.apvts.getRawParameterValue ("vocalRider")->load() > 0.5f;
        if (riderOn != currentSpeedDimOuter)
        {
            currentSpeedDimOuter = riderOn;
            speedKnob.getProperties().set ("dimOuterArc", riderOn);
            speedKnob.repaint();
        }
    }

    // Pull knob activity glow — medium-fast EMA of |GR|. Brightens
    // while the AGC is applying a meaningful correction (steady boost
    // or cut) and fades when the gain settles near 0. Slightly slower
    // than Speed's motion EMA (~500 ms vs 300 ms) because Pull is the
    // "depth" axis — we want the glow to track sustained work, not
    // every transient. Scale tuned so 6 dB of GR reads as full glow.
    {
        constexpr float kPullEmaAlpha = 1.0f / 15.0f;   // ~500 ms @ 30 Hz
        constexpr float kPullScaleDb  = 6.0f;

        const float instantGrMag = std::abs (lvl);
        pullActivityEma += kPullEmaAlpha * (instantGrMag - pullActivityEma);

        const float pullNorm = juce::jlimit (0.0f, 1.0f,
                                             pullActivityEma / kPullScaleDb);
        // Sign-aware colour: lvl follows the AGC's "+ = cut, − = boost"
        // convention, so positive GR → coral (cutting), negative → sage
        // (boosting). Tracks the live signed GR rather than the EMA so
        // the colour flips immediately when the AGC reverses direction.
        const bool cutSide = (lvl >= 0.0f);
        const auto pullCol = cutSide ? kCol_brandCoral : kCol_brandSage;

        const bool magChanged  = std::abs (pullNorm - currentPullActivityNorm) > 0.01f;
        const bool sideChanged = cutSide != currentPullActivityCutSide;
        if (magChanged || sideChanged)
        {
            currentPullActivityNorm    = pullNorm;
            currentPullActivityCutSide = cutSide;
            depthKnob.getProperties().set ("pullActivity", pullNorm);
            depthKnob.getProperties().set ("pullActivityColour", pullCol.toString());
            depthKnob.repaint();
        }
    }

    // Vari Mode pill — re-sync from the param value so preset loads
    // and host automation update the pill's render state.
    if (variModeButton)
    {
        const int tm = (int) proc.apvts.getRawParameterValue ("tandemMode")->load();
        if (tm != currentVariMode)
        {
            currentVariMode = tm;
            variModeButton->setMode (juce::jlimit (0, 2, tm));
        }
    }

    // Vari Comp knob: outer arc stays brandTan; the inner center disc
    // doubles as a GR meter, filling bottom-up. Colour lerps coral → sage
    // tracking the comp's dialog modulation (0 = music endpoint coral,
    // 1 = dialog endpoint sage), read from the processor's
    // variDialogMix atomic. Properties drive the LookAndFeel — see
    // drawRotarySlider().
    {
        const float bcMix = proc.getVariDialogMix();
        const float gr    = proc.getVariGrDb();
        // Normalize to 6 dB visual ceiling — beyond that the meter pegs.
        // Matches the tone of the LIM bar (12 dB scale): the Glue rarely
        // applies more than ~3 dB GR even on dense program, so 6 dB gives
        // visible dynamics without making 1 dB look like nothing.
        constexpr float kGrCeilingDb = 6.0f;
        const float grNorm = juce::jlimit (0.0f, 1.0f, gr / kGrCeilingDb);

        // Peak-hold ballistics in normalised meter space: instant
        // attack on a higher GR, 0.5 s hold, then 0.25 norm/s decay
        // (= 1.5 dB/s on the 6-dB-scaled meter).
        if (grNorm >= grPeakHoldNorm)
        {
            grPeakHoldNorm  = grNorm;
            grPeakHoldTimer = 0.0f;
        }
        else
        {
            grPeakHoldTimer += 1.0f / 30.0f;
            if (grPeakHoldTimer > 0.5f)
                grPeakHoldNorm = juce::jmax (0.0f, grPeakHoldNorm - 0.25f / 30.0f);
        }

        // Threshold-guard the property writes so we only repaint the knob
        // when something visibly changed.
        const bool peakChanged = std::abs (grPeakHoldNorm - currentGrPeakHoldNorm) > 0.01f;
        if (std::abs (bcMix  - currentBusCompMix) > 0.01f
         || std::abs (grNorm - currentBusCompGrNorm) > 0.01f
         || peakChanged)
        {
            currentBusCompMix     = bcMix;
            currentBusCompGrNorm  = grNorm;
            currentGrPeakHoldNorm = grPeakHoldNorm;
            const auto col = kCol_brandCoral.interpolatedWith (kCol_brandSage, bcMix);
            glueKnob.getProperties().set ("grAmount",   grNorm);
            glueKnob.getProperties().set ("grColour",   col.toString());
            glueKnob.getProperties().set ("grPeakHold", grPeakHoldNorm);
            glueKnob.repaint();
        }
    }

    // Range knob inner-disc — bidirectional AGC-GR meter. Solid fill
    // (sage boost / coral cut) is the live AGC GR, normalised against
    // the AGC's absolute max authority on each side (+15 dB boost /
    // −24 dB cut at full Range — values match the processor's
    // lp.maxBoostDb = ar*1.5 and lp.maxCutDb = ar*2.4 mapping). White
    // ticks at rangeFrac mark the user's current Range cap. Faint
    // ghost arcs underneath the solid fill show what the AGC *would
    // have* pulled if Pull were 10 (boostNorm/pullFrac, cutNorm/pullFrac);
    // the gap between ghost and solid is the throttle Pull is currently
    // applying. Pull's own inner disc stays empty — both knobs share
    // the same live GR signal, so the throttle story reads on Range
    // alone instead of duplicating across two knobs.
    {
        const float lvlGr       = proc.getLevelerGrDb();   // +cut, -boost
        const float pullSetting = proc.apvts.getRawParameterValue ("depth")->load();
        constexpr float kMaxBoostDb = 15.0f;   // ar*1.5 at ar=10
        constexpr float kMaxCutDb   = 24.0f;   // ar*2.4 at ar=10

        const float boostNorm = juce::jlimit (0.0f, 1.0f,
                                              std::max (-lvlGr, 0.0f) / kMaxBoostDb);
        const float cutNorm   = juce::jlimit (0.0f, 1.0f,
                                              std::max ( lvlGr, 0.0f) / kMaxCutDb);

        const float rangeFrac = juce::jlimit (0.0f, 1.0f, ar / 10.0f);

        // 0.05 floor on pullFrac avoids division-by-zero glitches when
        // the user pulls the knob to 0; with Pull at 0 the AGC isn't
        // actually applying GR anyway so the ghost is irrelevant.
        const float pullFrac   = juce::jlimit (0.05f, 1.0f, pullSetting / 10.0f);
        const float ghostBoost = juce::jlimit (0.0f, 1.0f, boostNorm / pullFrac);
        const float ghostCut   = juce::jlimit (0.0f, 1.0f, cutNorm   / pullFrac);

        if (std::abs (boostNorm  - currentRangeBoostNorm)  > 0.01f
         || std::abs (cutNorm    - currentRangeCutNorm)    > 0.01f
         || std::abs (rangeFrac  - currentRangeTickPos)    > 0.01f
         || std::abs (ghostBoost - currentRangeGhostBoost) > 0.01f
         || std::abs (ghostCut   - currentRangeGhostCut)   > 0.01f)
        {
            currentRangeBoostNorm  = boostNorm;
            currentRangeCutNorm    = cutNorm;
            currentRangeTickPos    = rangeFrac;
            currentRangeGhostBoost = ghostBoost;
            currentRangeGhostCut   = ghostCut;
            rangeKnob.getProperties().set ("grAmountBoost", boostNorm);
            rangeKnob.getProperties().set ("grAmountCut",   cutNorm);
            rangeKnob.getProperties().set ("tickPosBoost",  rangeFrac);
            rangeKnob.getProperties().set ("tickPosCut",    rangeFrac);
            rangeKnob.getProperties().set ("ghostBoost",    ghostBoost);
            rangeKnob.getProperties().set ("ghostCut",      ghostCut);
            rangeKnob.repaint();
        }

        // Pull knob — inner disc deliberately empty. Throttle story
        // lives on Range's ghost arcs (above), not duplicated here.
    }

    // Dialog Bias inner-disc — magnitude meter showing the live bias
    // amount being applied, in absolute LU on the knob's 0..10 scale.
    // Sage colour (matches the knob's theme). Inner ring's max length
    // tracks the outer arc: at full engagement (live bias hits the
    // knob's setting) the inner ring meets the outer arc's endpoint.
    // The visible gap between inner and outer = headroom the bias has
    // before it pegs at the knob's authority. Same visual story as
    // Range's outer-vs-inner relationship — apples to apples.
    {
        const float biasMag  = std::max (vb, 0.0f);
        const float biasNorm = juce::jlimit (0.0f, 1.0f, biasMag / 10.0f);

        if (std::abs (biasNorm - currentDbiasNorm) > 0.01f)
        {
            currentDbiasNorm = biasNorm;
            dialogBiasKnob.getProperties().set ("grAmount", biasNorm);
            dialogBiasKnob.getProperties().set ("grColour", kCol_brandSage.toString());
            dialogBiasKnob.repaint();
        }
    }

    // True Peak inner-disc — limiter GR meter. Coral (limiter only ever
    // cuts). 12 dB visual ceiling matches the LIM column meter's scale.
    {
        constexpr float kLimGrCeilingDb = 12.0f;
        const float limNorm = juce::jlimit (0.0f, 1.0f, lim / kLimGrCeilingDb);

        if (std::abs (limNorm - currentLimGrNorm) > 0.01f)
        {
            currentLimGrNorm = limNorm;
            ceilingKnob.getProperties().set ("grAmount", limNorm);
            ceilingKnob.getProperties().set ("grColour", kCol_brandCoral.toString());
            ceilingKnob.repaint();
        }
    }

    // Gate inner-disc — small filled sage circle that lights when the
    // AGC is gated, mirroring the LUFS bar's gate-active sage tint.
    // Stored as int so the LookAndFeel's read-as-int comparison works
    // regardless of juce::var's operator bool() behaviour.
    if (ga != currentGateDotActive)
    {
        currentGateDotActive = ga;
        gateKnob.getProperties().set ("gateActive", ga ? 1 : 0);
        gateKnob.repaint();
    }

    // Target LUFS inner ring — small version of the main LUFS bar
    // mapped to the knob's inner disc. Tan fill from bottom of the
    // arc up to current LUFS, coral tick at the user's target setting,
    // teal tick at the DBIAS line (target − Dialog Bias). Gives an
    // at-a-glance read of where the program currently sits relative to
    // both anchors without scanning the meters column.
    {
        const float lufsTargetLine = tg;
        const float dbiasLine      = tg - dbk;
        // Use the short-term LUFS reading (already smoothed) — same
        // signal that drives the main LUFS bar fill.
        const float lufsValue      = l;

        if (std::abs (lufsValue       - currentTargetRingLufs)   > 0.05f
         || std::abs (lufsTargetLine  - currentTargetRingTarget) > 0.01f
         || std::abs (dbiasLine       - currentTargetRingDbias)  > 0.01f)
        {
            currentTargetRingLufs   = lufsValue;
            currentTargetRingTarget = lufsTargetLine;
            currentTargetRingDbias  = dbiasLine;
            targetKnob.getProperties().set ("lufsValue",  lufsValue);
            targetKnob.getProperties().set ("lufsTarget", lufsTargetLine);
            targetKnob.getProperties().set ("lufsDbias",  dbiasLine);
            targetKnob.repaint();
        }
    }

    // Vari Sat inner-disc — radial coral gradient that responds to the
    // LIVE saturation level. The saturator exposes an envelope follower
    // of its harmonic-residue magnitude (fast attack / slow release on
    // |residue|, post-scale so values track actual program level). At
    // rest or with knob at 0 the disc is dark; on hot peaks driven into
    // a hot-knob saturator it glows coral.
    //
    // Mapping linear residue to glow: empirically the residue rarely
    // exceeds ~0.15 in linear amplitude even at heavy settings on hot
    // program. Use 0.20 as the visual ceiling so the meter pegs only on
    // genuinely heavy saturation.
    {
        const float variSatLevel = proc.getVariSatLevel();
        constexpr float kVariSatGlowCeiling = 0.20f;
        const float variSatNorm = juce::jlimit (0.0f, 1.0f, variSatLevel / kVariSatGlowCeiling);
        const float bcMix       = proc.getVariDialogMix();   // 0 = music, 1 = dialog

        const bool normChanged = std::abs (variSatNorm - currentVariSatGlowNorm) > 0.01f;
        const bool mixChanged  = std::abs (bcMix       - currentVariSatGlowMix)  > 0.01f;
        if (normChanged || mixChanged)
        {
            currentVariSatGlowNorm = variSatNorm;
            currentVariSatGlowMix  = bcMix;
            const auto col = kCol_brandCoral.interpolatedWith (kCol_brandSage, bcMix);
            variSatKnob.getProperties().set ("saturationGlow",       variSatNorm);
            variSatKnob.getProperties().set ("saturationGlowColour", col.toString());
            variSatKnob.repaint();
        }
    }

    if (std::abs (l   - currentLufs)       > 0.05f
     || std::abs (li  - currentInputLufs)  > 0.05f
     || std::abs (lm  - currentLufsM)      > 0.05f
     || std::abs (pk  - currentPeakDb)     > 0.05f
     || std::abs (lvl - currentLvlGr)      > 0.05f
     || std::abs (vb  - currentBiasDb)     > 0.05f
     || std::abs (lim - currentLimGr)      > 0.05f
     || std::abs (tg  - currentTargetLufs) > 0.01f
     || std::abs (gt  - currentGateLufs)   > 0.01f
     || std::abs (mb  - currentMaxGain)     > 0.01f
     || std::abs (mc  - currentMaxCut)      > 0.01f
     || std::abs (dbk - currentDialogBiasLu) > 0.01f
     || ga != currentGateActive
     // Always repaint while peak hold is decaying so the line moves smoothly.
     || peakHoldTimer > 0.0f)
    {
        currentLufs       = l;
        currentInputLufs  = li;
        currentLufsM      = lm;
        currentPeakDb     = pk;
        currentLvlGr      = lvl;
        currentBiasDb     = vb;
        currentLimGr      = lim;
        currentTargetLufs = tg;
        currentGateLufs   = gt;
        currentMaxGain    = mb;
        currentMaxCut     = mc;
        currentDialogBiasLu = dbk;
        currentGateActive = ga;
        repaint();
    }
}
