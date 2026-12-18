#include "PluginEditor.h"

#include <BinaryData.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>

#include "BetaConfig.h"
#include "StandaloneAudioSettings.h"
#include "StandaloneDeviceLock.h"
#include "TrialConfig.h"
#include "TruePeakCeilings.h"

#include <cmath>

namespace
{
    // ── Brand palette (matches handoff design tokens) ──────────────────────
    const auto kCol_brandTeal   = juce::Colour::fromRGB (0x01, 0x41, 0x4c);  // #01414c
    const auto kCol_brandCoral  = juce::Colour::fromRGB (0xe5, 0x5a, 0x53);  // #e55a53
    const auto kCol_brandSage   = juce::Colour::fromRGB (0x83, 0xad, 0xa3);  // #83ada3
    const auto kCol_brandTan    = juce::Colour::fromRGB (0xa1, 0x8d, 0x6c);  // #a18d6c
    const auto kCol_brandCream  = juce::Colour::fromRGB (0xec, 0xe3, 0xd2);  // #ece3d2
    const auto kCol_floorActive = juce::Colour::fromRGB (0xb0, 0xd8, 0xd0);  // brightened sage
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
    // Fixed window size for the life of the editor — we never call setSize()
    // after construction. Some hosts (notably Waves SuperRack Performer) are
    // unstable when a hosted plugin resizes its editor at runtime, so the
    // editor stays one size in every mode.
    constexpr int kWinW = 860;    // v0.9.0 shipped at 1060; narrowed ~20% once the
                                  // right side dropped to three knobs + two lanes —
                                  // the meter panel keeps its width, the knob and
                                  // Gain Activity panels absorb the whole cut.
    constexpr int kWinH = 580;

    constexpr int kHeaderH      = 64;
    constexpr int kPadX         = 22;

    // Header right-stack pills (Bypass, Show Mode). Bypass stays at
    // kHeaderBtnW; Show Mode is wider so "SHOW MODE" fits the same
    // 12.75 pt / 0.10 kerning as the other header pills.
    constexpr int kHeaderBtnW    = 90;
    constexpr int kHeaderBtnH    = 34;
    constexpr int kHeaderBtnGap  = 10;
    constexpr int kShowModeBtnW  = 118;

    constexpr int kMeterPanelX  = 14;
    constexpr int kMeterPanelY  = 74;
    constexpr int kMeterPanelW  = 290;
    constexpr int kMeterPanelB  = 14;     // bottom margin

    constexpr int kKnobAreaX    = 314;
    constexpr int kKnobAreaY    = 74;
    constexpr int kKnobAreaR    = 14;     // right margin
    constexpr int kKnobAreaB    = 14;     // bottom margin
    constexpr int kHeaderBarH   = 28;

    // v1.0 right side: three-knob panel (Input Trim · Target LUFS ·
    // Voice Offset) over one Gain Activity panel that decomposes the
    // chain's gain over time — leveling-unit lane on top, limiter lane
    // below. Knob block = 132 px slider + 4 gap + 22 label = 158, plus
    // a 22 px pill row for LEARN under Input Trim.
    constexpr int kKnobPanelBodyH  = 196;
    constexpr int kPanelGap        = 12;
    constexpr int kActivityBannerY = kKnobAreaY + kHeaderBarH + kKnobPanelBodyH + kPanelGap;   // 310
    constexpr int kActivityBodyY   = kActivityBannerY + kHeaderBarH;                           // 338

    constexpr int kBarH         = 300;
    constexpr int kBarTopOffset = 76;     // panel top → banner (28) + col label (15) + readout (16) + gaps
    constexpr int kBarTopY      = kMeterPanelY + kBarTopOffset;
    constexpr int kBarBottomY   = kBarTopY + kBarH;

    constexpr int kThinBarW     = 14;
    constexpr int kLufsTickW    = 26;     // tick numerals only; FLOOR sits on the right with TRGT
    constexpr int kLufsBarW     = 64;     // split bar: IN half | OUT half, ~31.5 each

    // Meter panel inner = 290 - 12 = 278.
    //   tick strip                20 .. 46    (26 wide)
    //   LUFS bar (IN | OUT split)  46 .. 110   (64 wide)
    //   TRGT/FLOOR/VBIAS gutter  110 .. 142   (32 wide)
    //   AGC col                   142 .. 174   (32 wide)
    //   DBIAS col                 180 .. 212
    //   LIM col                   218 .. 250
    //   PEAK col                  256 .. 288   (panel right edge = 298)
    constexpr int kPanelPadL    = 6;
    constexpr int kInnerLeft    = kMeterPanelX + kPanelPadL;     // 20
    constexpr int kColGroupX    = kInnerLeft;                    // 20

    constexpr int kColGap       = 6;
    constexpr int kThinColW     = 32;
    constexpr int kTrgtSpaceW   = 32;

    constexpr int kLufsColX     = kColGroupX;                                     // 20
    constexpr int kLufsTickX    = kLufsColX;                                      // 20
    constexpr int kLufsBarX     = kLufsTickX + kLufsTickW;                        // 46
    // Sit-line labels live in the gutter right of the LUFS bar. TRGT
    // (4 letters) fits in kTrgtSpaceW; VBIAS (5) borrows the AGC
    // column's empty left padding so it doesn't ellipsize to "VBI…".
    constexpr int kSitLineLabelX = kLufsBarX + kLufsBarW + 4;
    constexpr int kTrgtLabelW    = kTrgtSpaceW - 4;
    constexpr int kVbiasLabelW   = kTrgtSpaceW + (kThinColW - kThinBarW) / 2 - 5;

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

    // Marker hit areas — centered on marker Y, 18 tall.
    // TRGT, VBIAS, and FLOOR all sit in the gutter right of the bar.
    // FLOOR uses the VBIAS width because both words are five letters.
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

    float readCachedParamValue (const juce::RangedAudioParameter* param,
                                float fallback,
                                float minValue,
                                float maxValue) noexcept
    {
        if (param != nullptr)
        {
            const float value = param->convertFrom0to1 (param->getValue());
            if (std::isfinite (value))
                return juce::jlimit (minValue, maxValue, value);
        }

        return fallback;
    }

    inline juce::Rectangle<float> markerHitArea (float cx, float markerY)
    {
        return { cx - 13.0f, markerY - 9.0f, 26.0f, 18.0f };
    }

    inline juce::Rectangle<float> floorMarkerHitArea (float markerY)
    {
        return { (float) kSitLineLabelX, markerY - 9.0f, (float) kVbiasLabelW, 18.0f };
    }

    // TRGT and FLOOR share the gutter, so their 18 px hit areas overlap
    // once the two markers are within ~4 LU of each other (4.67 px/LU) —
    // reachable at Floor −22 / Target −24. Testing them in a fixed order
    // would let whichever came first swallow the other's handle. Resolve
    // an ambiguous point by which marker line it's actually nearer.
    enum class GutterHandle { None, Target, Floor };

    inline GutterHandle gutterHandleAt (juce::Point<float> pos, float targetY, float floorY)
    {
        const bool onTarget = markerHitArea ((float) kTargetMarkerCx, targetY).contains (pos);
        const bool onFloor  = floorMarkerHitArea (floorY).contains (pos);

        if (onTarget && onFloor)
            return std::abs (pos.y - floorY) < std::abs (pos.y - targetY)
                       ? GutterHandle::Floor : GutterHandle::Target;
        if (onTarget) return GutterHandle::Target;
        if (onFloor)  return GutterHandle::Floor;
        return GutterHandle::None;
    }

    // Hero callout geometry — shared between paint() and the mouse
    // handlers so the INTEGRATED half's click-to-reset hit area can
    // never drift from where the box is drawn.
    inline juce::Rectangle<float> heroBoxBounds()
    {
        const int boxX = kInnerLeft + 4;
        const int boxY = kBarBottomY + 22;
        const int boxW = kMeterPanelW - 2 * (kPanelPadL + 4);
        const int boxH = juce::jmin (104, kWinH - kMeterPanelB - boxY - 4);
        return { (float) boxX, (float) boxY, (float) boxW, (float) boxH };
    }

    inline juce::Rectangle<float> integratedHalfBounds()
    {
        const auto box = heroBoxBounds();
        return box.withLeft (box.getCentreX());   // INTEGRATED lives in the right half
    }

    // ── Gain Activity curve helpers ────────────────────────────────────────
    // Lightweight polyline through every sample (~2.0 px spacing across
    // the 240-sample history window). Visually indistinguishable from a
    // 240-segment cubic spline at <2 px sample spacing while avoiding
    // ~1,200 cubic Bézier tessellations per frame in CoreGraphics.
    void addSmoothCurve (juce::Path& path,
                         const juce::Point<float>* pts, int n,
                         bool startSubPath, float minY, float maxY)
    {
        if (n <= 0)
            return;

        const auto clampPt = [minY, maxY] (juce::Point<float> p) noexcept
        {
            return juce::Point<float> { p.x, juce::jlimit (minY, maxY, p.y) };
        };

        const auto p0 = clampPt (pts[0]);
        if (startSubPath) path.startNewSubPath (p0);
        else              path.lineTo          (p0);

        for (int i = 1; i < n; ++i)
            path.lineTo (clampPt (pts[i]));
    }

    // Area between the curve and a horizontal baseline — the lane fills
    // (cut, boost, limiter). Skips building a degenerate path when every
    // point sits on the baseline so idle lanes issue zero fillPath calls.
    void addCurveArea (juce::Path& path,
                       const juce::Point<float>* pts, int n,
                       float baselineY, float minY, float maxY)
    {
        path.clear();
        if (n <= 0)
            return;

        float maxDev = 0.0f;
        for (int i = 0; i < n; ++i)
            maxDev = std::max (maxDev, std::abs (juce::jlimit (minY, maxY, pts[i].y) - baselineY));
        if (maxDev < 0.25f)
            return;

        path.preallocateSpace (3 * (n + 3));
        path.startNewSubPath (pts[0].x, baselineY);
        addSmoothCurve (path, pts, n, false, minY, maxY);
        path.lineTo (pts[n - 1].x, baselineY);
        path.closeSubPath();
    }

    // Stroke the smooth curve only across runs where pred(vals[i])
    // holds — same subpath bookkeeping as the old polyline edges, so
    // zero stretches don't draw a line lying on the baseline.
    template <typename Pred>
    void strokeCurveRuns (juce::Graphics& g, juce::Colour colour,
                          const juce::Point<float>* pts, const float* vals, int n,
                          Pred pred, float minY, float maxY, float thickness)
    {
        juce::Path path;
        int runStart = -1;

        for (int i = 0; i <= n; ++i)
        {
            const bool on = i < n && pred (vals[i]);
            if (on && runStart < 0)
            {
                runStart = i;
            }
            else if (! on && runStart >= 0)
            {
                if (i - runStart >= 2)
                    addSmoothCurve (path, pts + runStart, i - runStart, true, minY, maxY);
                runStart = -1;
            }
        }

        if (! path.isEmpty())
        {
            g.setColour (colour);
            g.strokePath (path, juce::PathStrokeType (thickness, juce::PathStrokeType::curved,
                                                      juce::PathStrokeType::rounded));
        }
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

    struct CeilingPillLayout
    {
        juce::Font             font { juce::FontOptions (11.5f) };
        juce::String           label;
        float                  textW { 0.0f };
        juce::Rectangle<float> box;
        juce::Rectangle<int>   hitBounds;

        static constexpr float kPadL     = 8.0f;
        static constexpr float kArrowGap = 6.0f;
        static constexpr float kArrowW   = 7.0f;
        static constexpr float kPadR     = 7.0f;
        static constexpr float kBoxH     = 18.0f;
    };

    CeilingPillLayout computeCeilingPillLayout (float truePeakDb, bool truePeakMode)
    {
        CeilingPillLayout out;
        out.font = sansFont (11.5f, true);
        out.font.setExtraKerningFactor (0.14f);
        out.label = "CEILING " + mkc::TruePeakCeilings::formattedDb (truePeakDb, truePeakMode);
        out.textW = juce::GlyphArrangement::getStringWidth (out.font, out.label);

        const float left = (float) kKnobAreaX;
        const float w    = (float) (kWinW - kKnobAreaX - kKnobAreaR);
        const float boxW = out.textW + CeilingPillLayout::kPadL + CeilingPillLayout::kArrowGap
                         + CeilingPillLayout::kArrowW + CeilingPillLayout::kPadR;
        const float boxX = left + w - 10.0f - boxW;
        const float boxY = (float) kActivityBannerY + ((float) kHeaderBarH - CeilingPillLayout::kBoxH) * 0.5f;
        out.box          = juce::Rectangle<float> (boxX, boxY, boxW, CeilingPillLayout::kBoxH);
        out.hitBounds    = out.box.toNearestInt()
                              .withY (kActivityBannerY)
                              .withHeight (kHeaderBarH);
        return out;
    }

    // Shared section banner header bar (teal top-rounded rect, left accent
    // stripe, uppercase bold title). Pre-rendered into cached panel chrome.
    void drawSectionBanner (juce::Graphics& g,
                            juce::Rectangle<float> header,
                            const juce::String& title,
                            juce::Colour accent)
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
    }

    // ── Activate pill ────────────────────────────────────────────────────
    // Cream-filled rounded pill with the same uppercase / bold / kerning
    // treatment as the section banners ("AUTOMATIC GAIN CONTROL", "GAIN
    // ACTIVITY"), but rendered in brand coral. Centred over the Dialog
    // Bias column in the AGC banner while the plugin is in trial mode.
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
            // cream-on-coral. While visible (trial mode only) we flip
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
            const float cx      = (float) x + (float) width  * 0.5f;
            const float cy      = (float) y + (float) height * 0.5f;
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

            // Filled arc
            const auto fillCol = slider.findColour (juce::Slider::rotarySliderFillColourId, true);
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

            // Optional GR meter ring around the center disc — bottom-up
            // magnitude fill ("grAmount" property). Used by Dialog Bias.
            // Single direction, color from "grColour". A full sweep
            // represents the meter's ceiling.
            const auto& props = slider.getProperties();
            const float ringR = innerR + 4.0f;
            const float ringStartA = startAngle + juce::MathConstants<float>::halfPi;
            const float ringEndA   = endAngle   + juce::MathConstants<float>::halfPi;

            if (props.contains ("grAmount"))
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
            }

            // Optional Input-Trim landing meter.
            // Mirrors the LUFS bar's TRGT and DBIAS reference lines onto
            // the inner ring so the user can dial Input Trim to land the
            // IN-side short-term LUFS in either zone:
            //
            //   - Coral wash ±1.5 LU around 1:30 o'clock = TRGT zone
            //     (music landing spot). Solid coral tick at +45°.
            //   - Sage wash ±1.5 LU around (TRGT − DBIAS LU) = DBIAS
            //     zone (dialog landing spot). At default DBIAS = 5 the
            //     sage centre sits ~64° CCW of TRGT. Solid sage tick
            //     at the centre.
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
                // own SPEECH-line threshold.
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

                // TRGT wash — ±1.5 LU around noon. Coral (music landing spot).
                // Always on top of the DBIAS wash.
                const auto trgtCol = kCol_brandCoral;
                {
                    juce::Path trgtZone;
                    trgtZone.addCentredArc (cx, cy, ringR, ringR, 0.0f,
                                            luToA (-kZoneLu), luToA (+kZoneLu),
                                            true);
                    g.setColour (trgtCol.withAlpha (0.55f));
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

                drawTick (trgtA, trgtCol.withAlpha (0.95f));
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
                // the trim-ring ticks, slightly longer and thicker for
                // visibility against the tan fill.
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
            const juce::Colour stroke = hasCustom
                ? b.findColour (juce::TextButton::buttonOnColourId).withAlpha (1.0f)
                : kCol_brandCoral;
            const juce::Colour fill = on ? stroke : stroke.withAlpha (0.08f);
            const juce::Colour text = on ? kCol_brandCream : stroke;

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

        // Cache tooltip TextLayout across getTooltipBounds() and repeated
        // drawTooltip() calls so balanced line-length shaping never runs
        // redundantly on live repaints underneath a visible tooltip.
        const juce::TextLayout& getCachedTooltipLayout (const juce::String& text,
                                                        juce::Colour colour) const
        {
            if (text != cachedTooltipText || colour != cachedTooltipColour)
            {
                constexpr float kTooltipFontSize = 13.0f;
                constexpr float kMaxTooltipWidth = 400.0f;

                juce::AttributedString s;
                s.setJustification (juce::Justification::centred);
                s.append (text,
                          juce::FontOptions (kTooltipFontSize, juce::Font::bold)
                              .withMetricsKind (getDefaultMetricsKind()),
                          colour);

                cachedTooltipLayout = juce::TextLayout();
                cachedTooltipLayout.createLayoutWithBalancedLineLengths (s, kMaxTooltipWidth);
                cachedTooltipText   = text;
                cachedTooltipColour = colour;
            }
            return cachedTooltipLayout;
        }

        juce::Rectangle<int> getTooltipBounds (const juce::String& tipText,
                                               juce::Point<int> screenPos,
                                               juce::Rectangle<int> parentArea) override
        {
            const auto& tl = getCachedTooltipLayout (
                tipText, findColour (juce::TooltipWindow::textColourId));

            const int w = (int) (tl.getWidth()  + 14.0f);
            const int h = (int) (tl.getHeight() + 6.0f);

            return juce::Rectangle<int> (
                       screenPos.x > parentArea.getCentreX() ? screenPos.x - (w + 12) : screenPos.x + 24,
                       screenPos.y > parentArea.getCentreY() ? screenPos.y - (h + 6)  : screenPos.y + 6,
                       w, h)
                .constrainedWithin (parentArea);
        }

        void drawTooltip (juce::Graphics& g, const juce::String& text, int width, int height) override
        {
            const juce::Rectangle<int> bounds (width, height);
            constexpr float cornerSize = 5.0f;

            g.setColour (findColour (juce::TooltipWindow::backgroundColourId));
            g.fillRoundedRectangle (bounds.toFloat(), cornerSize);

            g.setColour (findColour (juce::TooltipWindow::outlineColourId));
            g.drawRoundedRectangle (bounds.toFloat().reduced (0.5f, 0.5f), cornerSize, 1.0f);

            getCachedTooltipLayout (text, findColour (juce::TooltipWindow::textColourId))
                .draw (g, { (float) width, (float) height });
        }

    private:
        mutable juce::String     cachedTooltipText;
        mutable juce::Colour     cachedTooltipColour;
        mutable juce::TextLayout cachedTooltipLayout;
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
    tooltipWindow.setBufferedToImage (true);

    setResizable (false, false);

    // Load the logo BEFORE setSize() so the first resized() pass sees a
    // valid image and can position header elements relative to the
    // logo's actual width.
    logoImage = juce::ImageFileFormat::loadFrom (BinaryData::mkc_logo_png,
                                                 BinaryData::mkc_logo_pngSize);

    setSize (kWinW, kWinH);
    setWantsKeyboardFocus (true);

    // ── Configure knobs ───────────────────────────────────────────────────
    // Color story:
    //   Tan  = setpoints (Input Trim, Target LUFS)
    //   Sage = the perceptual layer (Dialog Bias — alone, because it's the
    //          only knob that knows voice vs music)
    styleKnob (inTrimKnob,     kCol_brandTan);
    styleKnob (targetKnob,     kCol_brandTan);
    styleKnob (dialogBiasKnob, kCol_brandSage);

    for (auto* s : { &inTrimKnob, &targetKnob, &dialogBiasKnob })
        addAndMakeVisible (*s);

    // Hover tooltips. Plain-English one-liners — enough to orient a
    // first-time user without making them open the docs page.
    inTrimKnob    .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Input Trim — static gain at the front of the chain that "
                               "sets how hot the source hits the leveler. Land a medium "
                               "chorus on the coral zone and let a bigger bridge sit a "
                               "little over. Voice content should hit the teal zone.")));
    targetKnob    .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Target LUFS — the loudness the automatic gain control "
                               "drives toward. −14 LUFS is a common streaming target. "
                               "You can also drag the TRGT dotted line on the loudness "
                               "meter to set this.")));
    dialogBiasKnob.setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Voice Offset — a voice at the same LUFS sounds louder "
                               "than the band, so this is how many LU the voice "
                               "reading sits under the target. The meter goes down "
                               "on purpose. The VOICE line is that lower reading.")));

    bypassButton  .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Bypass — passes audio through untouched.")));
    showModeButton.setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Show Mode — locks every interactive control so an operator "
                               "can't bump a setting mid-show.")));
    learnButton   .setTooltip (juce::String (juce::CharPointer_UTF8 (
                               "Learn — listens for 10 seconds and sets Input Trim from "
                               "typical level in that window. Run it on a medium chorus "
                               "— not a sparse verse, not the peak bridge. A bigger "
                               "chorus or bridge a couple of dB over target is what you "
                               "want. Keep hands off "
                               "the trim knob. Click again to cancel.")));
    // Floor has no knob. Hover copy lives in getTooltip() so it only
    // appears on the existing FLOOR meter label — nothing extra to
    // discover on the AGC panel.

    addAndMakeVisible (bypassButton);

    // Learn pill — under the Input Trim knob. Sage, same pill language
    // as the header toggles; lit while listening. Clicking mid-listen
    // cancels. All state lives in the editor and ticks at 30 Hz in
    // timerCallback — see startLearn/finishLearn below.
    learnButton.setColour (juce::TextButton::buttonOnColourId, kCol_brandSage);
    learnButton.onClick = [this]
    {
        if (learnButton.getToggleState()) startLearn();
        else                              abortLearn ("Learn");
    };
    addAndMakeVisible (learnButton);

    // Show Mode — toggle pill that intercepts mouse on every interactive
    // control while engaged. Teal so it reads as a different category
    // from the coral Bypass pill. LookAndFeel uppercases the label;
    // the filled pill is the engaged state.
    showModeButton.setColour (juce::TextButton::buttonOnColourId, kCol_brandTeal);
    showModeButton.onClick = [this]
    {
        showModeLocked = showModeButton.getToggleState();
        applyShowModeLock();
    };
    addAndMakeVisible (showModeButton);

    presetBar.setColours (kCol_brandTeal.brighter (0.15f),
                          kCol_brandCream.withAlpha (0.28f),
                          kCol_brandCream,
                          kCol_brandCream.withAlpha (0.65f));
    presetBar.setPresetText ("START HERE");
    presetBar.setTooltip ("Presets — START HERE is the default. Pick another to load "
                          "a saved setup, or Save As New Preset... to keep your own.");
    presetBar.onClick = [this] { showPresetMenu(); };
    addAndMakeVisible (presetBar);
    {
        static constexpr const char* kTrackedParamIds[kNumTrackedParams] {
            "inTrim", "target", "speed", "floor", "agcRange",
            "pull", "voiceBias", "truePeak", "outTrim", "variComp",
            "variSat", "bypass", "variMode", "contentMode", "limiterMode"
        };
        for (size_t i = 0; i < kNumTrackedParams; ++i)
            trackedParams[i] = proc.findParameter (kTrackedParamIds[i]);
        inTrimParam    = trackedParams[0];
        targetParam    = trackedParams[1];
        floorParam     = trackedParams[3];
        agcRangeParam  = trackedParams[4];
        voiceBiasParam = trackedParams[6];
        truePeakParam  = dynamic_cast<juce::AudioParameterChoice*> (
            proc.apvts.getParameter ("truePeak"));
        limiterModeParam = dynamic_cast<juce::AudioParameterChoice*> (
            proc.findParameter ("limiterMode"));
    }
    // Baseline for the modified flag: whatever state the editor opened with.
    presetSnapshot = captureParamSnapshot();

    if (truePeakParam != nullptr)
        currentTruePeakDb = mkc::TruePeakCeilings::dbFromIndex (truePeakParam->getIndex());
    else
        currentTruePeakDb = mkc::TruePeakCeilings::dbFromIndex (mkc::TruePeakCeilings::defaultIndex);
    currentTruePeakMode = proc.getActiveLimiterMode() == 1;
    updateCeilingHitBounds (currentTruePeakDb, currentTruePeakMode);

    addAndMakeVisible (meterPanel);
    addAndMakeVisible (gainActivityPanel);

    // Labels — positioned manually in resized() so they sit below value text.
    styleLabel (inTrimLbl,     "Input Trim");
    styleLabel (targetLbl,     "Target LUFS");
    styleLabel (dialogBiasLbl, "Voice Offset");

    for (auto* l : { &inTrimLbl, &targetLbl, &dialogBiasLbl })
        addAndMakeVisible (*l);

    // APVTS attachments — current parameter IDs match the on-screen labels.
    inTrimAtt     = std::make_unique<SAttach>(p.apvts, "inTrim",     inTrimKnob);
    targetAtt     = std::make_unique<SAttach>(p.apvts, "target",     targetKnob);
    dialogBiasAtt = std::make_unique<SAttach>(p.apvts, "voiceBias", dialogBiasKnob);

    if (auto* bypass = dynamic_cast<juce::RangedAudioParameter*> (p.findParameter ("bypass")))
        bypassAtt = std::make_unique<juce::ButtonParameterAttachment> (*bypass, bypassButton);

    overlay.setExpirationDateText (mkc::beta::expirationDisplayDate());
    overlay.onActivate = [this] (const juce::String& key)
    {
        overlay.setBusy (true);
        // This completion is UI ONLY. The processor commits the license itself
        // (applyActivationResult), on the message thread and guarded by its own
        // lifetime, before this runs — so closing the editor mid-activation no
        // longer drops a successful, disk-persisted activation. The SafePointer
        // guards the editor-side UI updates against a closed editor.
        juce::Component::SafePointer<LivestreamLevelerEditor> safe (this);
        proc.startActivation (key,
            [safe] (const LivestreamLevelerProcessor::ActivationResult& result)
            {
                if (safe == nullptr)
                    return;
                if (! result.ok)
                {
                    safe->overlay.showError (result.errorMessage);
                    return;
                }
                safe->overlay.setBusy (false);
                safe->userInvokedActivation = false;
                safe->activateFromStartTrial = false;
                safe->syncOverlayState();
                safe->repaint();
            });
    };
    overlay.onStartTrial = [this]
    {
        proc.startTrial();
        userInvokedActivation = false;
        activateFromStartTrial = false;
        syncOverlayState();
        repaint();
    };
    overlay.onHaveLicenseKey = [this]
    {
        activateFromStartTrial = true;
        userInvokedActivation = false;
        syncOverlayState();
        repaint();
    };
    overlay.onCancel = [this]
    {
        if (activateFromStartTrial)
        {
            // Back to the opt-in card — trial still not started.
            activateFromStartTrial = false;
        }
        else
        {
            userInvokedActivation = false;
        }
        syncOverlayState();
        repaint();
    };

    // Cream "Activate" pill centred over the Dialog Bias column in the
    // AGC banner. Far more discoverable than burying the affordance in
    // the header tag. Visible only while unlicensed + in-trial; once
    // licensed (or the trial expires, at which point the overlay takes
    // over), the pill is hidden by syncOverlayState.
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

    // Device-removed cover: added invisible, shown + brought to front by the
    // timer when the standalone lock reports the pinned device gone.
    addChildComponent (deviceRemovedOverlay);
    deviceRemovedOverlay.setBounds (0, 0, kWinW, kWinH);

    // setSize() at the top of the ctor fires resized() before any of
    // the late-constructed children (overlay, activatePillBtn, etc)
    // existed — re-run it now so they get real bounds.
    resized();
    syncOverlayState();

    // 30 Hz display + data clock matching the meter history push rate.
    startTimerHz (30);

    // Standalone only: pin the operator's chosen I/O. A USB interface
    // re-enumerating, or Dante Virtual Soundcard starting because QLab or
    // Smaart opened, makes CoreAudio drop the device from the list; stock
    // JUCE then falls back to the system default and the leveler silently
    // moves onto the wrong interface. The lock holds the chosen device,
    // going briefly silent and re-acquiring it rather than following the
    // default. getInstance() is null when hosted, so this is a no-op in
    // the VST3/AU builds. Reconcile the restored channel masks with the
    // saved Mono/stereo mode first, so the lock pins the corrected setup —
    // a stale mono mask would otherwise be pinned for the whole session.
    if (proc.wrapperType == juce::AudioProcessor::wrapperType_Standalone)
        if (auto* holder = juce::StandalonePluginHolder::getInstance())
        {
            mkc::reconcileStandaloneChannelMode (*holder);
            deviceLock = std::make_unique<StandaloneDeviceLock> (*holder);
        }
}

LivestreamLevelerEditor::~LivestreamLevelerEditor()
{
    // If the editor is torn down mid-drag (project/tab switch, host UI rebuild,
    // window closed while the button is held), no mouseUp is synthesized — close
    // any open marker gesture so the host isn't left with an unbalanced
    // begin/endChangeGesture (a stuck touch/latch lane, and a jassert in debug).
    endMarkerGesture();

    setLookAndFeel (nullptr);
}

// ─────────────────────────────────────────────────────────────────────────────

juce::String LivestreamLevelerEditor::AutoHideTooltipWindow::getTipFor (juce::Component& c)
{
    const auto raw = juce::TooltipWindow::getTipFor (c);
    if (raw.isEmpty())
    {
        lastRawTip.clear();
        timedOut = false;
        return {};
    }

    const auto mousePos = juce::Desktop::getInstance().getMainMouseSource().getScreenPosition();
    const auto now      = juce::Time::getApproximateMillisecondCounter();

    if (raw != lastRawTip || mousePos.getDistanceFrom (anchorScreenPos) > 8.0f)
    {
        lastRawTip      = raw;
        anchorScreenPos = mousePos;
        hoverStartMs    = now;
        timedOut        = false;
    }
    else if (! timedOut && (now - hoverStartMs) > 8600u) // 600 ms delay + 8 s read window
    {
        timedOut = true;
    }

    return timedOut ? juce::String() : raw;
}

void LivestreamLevelerEditor::updateCeilingHitBounds (float truePeakDb, bool truePeakMode)
{
    if (std::abs (truePeakDb - cachedCeilingHitDb) <= 1.0e-4f
        && truePeakMode == cachedCeilingMode
        && ! ceilingHitBounds.isEmpty())
        return;

    cachedCeilingHitDb = truePeakDb;
    cachedCeilingMode  = truePeakMode;
    ceilingHitBounds   = computeCeilingPillLayout (truePeakDb, truePeakMode).hitBounds;
}

void LivestreamLevelerEditor::ensureEditorChrome (float scale)
{
    if (editorChromeImage.isValid() && std::abs (scale - editorChromeScale) <= 0.01f)
        return;

    editorChromeScale = scale;
    const int pxW = std::max (1, juce::roundToInt ((float) kWinW * scale));
    const int pxH = std::max (1, juce::roundToInt ((float) kWinH * scale));

    editorChromeImage = juce::Image (juce::Image::RGB, pxW, pxH, false);
    juce::Graphics g (editorChromeImage);
    g.addTransform (juce::AffineTransform::scale ((float) pxW / (float) kWinW,
                                                  (float) pxH / (float) kWinH));

    g.fillAll (kCol_nearBlack);

    // ── Header static chrome ──────────────────────────────────────────────
    const auto titleFont = sansFontMedium (38.5f);
    g.setColour (kCol_brandCream);
    g.setFont (titleFont);
    g.drawText ("Livestream Leveler",
                juce::Rectangle<int> (kPadX, 0, 480, kHeaderH),
                juce::Justification::centredLeft);

    {
        const int titleW = juce::GlyphArrangement::getStringWidthInt (titleFont, "Livestream Leveler");
        auto vf = sansFont (12.5f, true);
        vf.setExtraKerningFactor (0.06f);
        g.setColour (kCol_dimText);
        g.setFont (vf);
        g.drawText ("v" + juce::String (JucePlugin_VersionString),
                    juce::Rectangle<int> (kPadX + titleW + 14, 0, 120, kHeaderH),
                    juce::Justification::centredLeft);
    }

    g.setColour (kCol_border);
    g.fillRect (juce::Rectangle<int> (0, kHeaderH, kWinW, 1));

    if (logoImage.isValid())
    {
        const float logoH = 39.33f;
        const float logoW = logoH * (float) logoImage.getWidth() / (float) logoImage.getHeight();
        const int rightStackW = kHeaderBtnW + kShowModeBtnW + kHeaderBtnGap;
        const float logoX = (float) (kWinW - kPadX - rightStackW - 12) - logoW;
        const float logoY = (kHeaderH - logoH) * 0.5f;
        g.setOpacity (0.88f);
        g.drawImage (logoImage,
                     juce::Rectangle<float> (logoX, logoY, logoW, logoH),
                     juce::RectanglePlacement::xLeft | juce::RectanglePlacement::yMid
                     | juce::RectanglePlacement::onlyReduceInSize);
        g.setOpacity (1.0f);
    }

    // ── Automatic Gain Control panel static chrome ────────────────────────
    const int knobAreaW = kWinW - kKnobAreaX - kKnobAreaR;
    const float left  = (float) kKnobAreaX;
    const float w     = (float) knobAreaW;
    const float bodyT = (float) (kKnobAreaY + kHeaderBarH);

    const juce::Rectangle<float> body (left, bodyT, w, (float) kKnobPanelBodyH);
    g.setColour (kCol_well);
    g.fillRect (body);
    g.setColour (kCol_brandCream.withAlpha (0.28f));
    g.drawRect (body, 1.5f);

    drawSectionBanner (g,
                       juce::Rectangle<float> (left, (float) kKnobAreaY, w, (float) kHeaderBarH),
                       "Automatic Gain Control", kCol_brandCoral);
}

void LivestreamLevelerEditor::paint (juce::Graphics& g)
{
    const float scale = juce::jlimit (1.0f, 4.0f,
                                      g.getInternalContext().getPhysicalPixelScaleFactor());
    ensureEditorChrome (scale);

    // MeterPanel and GainActivityPanel are setOpaque(true) children, so JUCE's
    // clipObscuredRegions excludes both from g before paint() runs — this blit
    // only touches exposed header, margin, or knob-panel pixels.
    g.drawImage (editorChromeImage,
                 juce::Rectangle<float> (0.0f, 0.0f, (float) kWinW, (float) kWinH),
                 juce::RectanglePlacement::stretchToFit);

    // Dynamic licensed / trial countdown tag below the header title.
    const auto tagArea = licensedTagBounds();
    if (g.clipRegionIntersects (tagArea))
    {
        auto f = sansFont (10.5f, true);
        f.setExtraKerningFactor (0.18f);
        g.setFont (f);

        if (proc.isLicensed())
        {
            const auto name = proc.getTesterName();
            if (name.isNotEmpty())
            {
                const int cnt = proc.getSeatCount();
                const int lim = proc.getSeatLimit();
                juce::String tag = "LICENSED / " + name;
                juce::Colour col = kCol_dimText;
                const juce::String midDot = juce::String::fromUTF8 ("\xc2\xb7");
                if (proc.isDeactivationBusy())
                {
                    tag += "   " + midDot + "   DEACTIVATING";
                }
                else if (cnt > 0)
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
        else if (proc.isTrialStarted() && ! proc.isDemoExpired())
        {
            const auto remaining = proc.getDemoRemainingMs();
            const int days = mkc::trial::remainingWholeDays (remaining);
            const juce::String midDot = juce::String::fromUTF8 ("\xc2\xb7");
            juce::String str;
            if (days <= 1)
                str = "TRIAL  " + midDot + "  LAST DAY";
            else
                str = "TRIAL  " + midDot + "  " + juce::String (days) + " DAYS LEFT";
            g.setColour (kCol_brandCoral.withAlpha (0.85f));
            g.drawText (str, tagArea, juce::Justification::centredLeft);
        }
    }
}

// ─── MeterPanel (opaque child component with cached static chrome) ──────────

LivestreamLevelerEditor::MeterPanel::MeterPanel (LivestreamLevelerEditor& ownerIn)
    : owner (ownerIn)
{
    setOpaque (true);
    setInterceptsMouseClicks (false, false);
}

void LivestreamLevelerEditor::MeterPanel::ensureChrome (float scale)
{
    const int panelW = kMeterPanelW;
    const int panelH = kWinH - kMeterPanelY - kMeterPanelB;
    if (chromeImage.isValid() && std::abs (scale - chromeScale) <= 0.01f)
        return;

    chromeScale   = scale;
    const int pxW = std::max (1, juce::roundToInt ((float) panelW * scale));
    const int pxH = std::max (1, juce::roundToInt ((float) panelH * scale));

    chromeImage = juce::Image (juce::Image::RGB, pxW, pxH, false);
    juce::Graphics g (chromeImage);
    g.addTransform (juce::AffineTransform::translation (-(float) kMeterPanelX, -(float) kMeterPanelY)
                        .scaled ((float) pxW / (float) panelW,
                                 (float) pxH / (float) panelH));

    g.fillAll (kCol_nearBlack);

    const auto panelBounds = juce::Rectangle<float> ((float) kMeterPanelX, (float) kMeterPanelY,
                                                     (float) panelW, (float) panelH);
    g.setColour (kCol_well);
    g.fillRoundedRectangle (panelBounds, 4.0f);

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

    auto drawColLabel = [&] (int colX, int colW, const juce::String& label, juce::Colour col)
    {
        auto f = sansFont (11.5f, true);
        f.setExtraKerningFactor (0.06f);
        g.setColour (col);
        g.setFont (f);
        g.drawFittedText (label,
                          juce::Rectangle<int> (colX, kReadoutY, colW, kLabelLineH),
                          juce::Justification::centred, 1, 0.85f);
    };

    // LUFS heading, scale tick labels, dark bar well, and IN/OUT sub-labels.
    {
        auto f = sansFont (16.8f, true);
        f.setExtraKerningFactor (0.10f);
        g.setColour (kCol_brandCream);
        g.setFont (f);
        g.drawText ("LUFS",
                    juce::Rectangle<int> (kLufsBarX, kReadoutY,
                                          kLufsBarW, kLabelLineH + 4),
                    juce::Justification::centred);

        g.setColour (kCol_dimText);
        g.setFont (monoFont (11.0f));
        for (float lvl : { 0.0f, -10.0f, -20.0f, -30.0f, -40.0f, -50.0f })
        {
            const float ty = lufsToY (lvl);
            g.drawText (juce::String ((int) lvl),
                        juce::Rectangle<int> (kLufsTickX, (int) ty - 8, kLufsTickW - 3, 16),
                        juce::Justification::centredRight);
        }

        const juce::Rectangle<float> lufsBar ((float) kLufsBarX, (float) kBarTopY,
                                              (float) kLufsBarW, (float) kBarH);
        const float centerX = lufsBar.getX() + lufsBar.getWidth() * 0.5f;
        const juce::Rectangle<float> inHalf  (lufsBar.getX(), lufsBar.getY(),
                                              centerX - lufsBar.getX(), lufsBar.getHeight());
        const juce::Rectangle<float> outHalf (centerX, lufsBar.getY(),
                                              lufsBar.getRight() - centerX, lufsBar.getHeight());

        g.setColour (kCol_well);
        g.fillRoundedRectangle (lufsBar, 3.0f);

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

    // Thin column static labels + dark bar wells (AGC label itself animates colour, so stays dynamic).
    g.setColour (kCol_well);
    g.fillRect (juce::Rectangle<float> ((float) kAgcBarX, (float) kBarTopY,
                                        (float) kThinBarW, (float) kBarH));

    // Borrow 6 px from each adjacent gap (AGC / LIM are 3-char labels) so
    // "OFFSET" stays centered over the bar without ellipsizing at kThinColW=32.
    drawColLabel (kDBiasColX - 6, kThinColW + 12, "OFFSET", kCol_brandSage);
    g.setColour (kCol_well);
    g.fillRoundedRectangle (juce::Rectangle<float> ((float) kDBiasBarX, (float) kBarTopY,
                                                    (float) kThinBarW, (float) kBarH), 2.0f);

    drawColLabel (kLimColX, kThinColW, "LIM", kCol_brandCoral.brighter (0.25f));
    g.setColour (kCol_well);
    g.fillRoundedRectangle (juce::Rectangle<float> ((float) kLimBarX, (float) kBarTopY,
                                                    (float) kThinBarW, (float) kBarH), 2.0f);

    drawColLabel (kPeakColX, kThinColW, "PEAK", kCol_brandTan.brighter (0.35f));
    g.setColour (kCol_well);
    g.fillRoundedRectangle (juce::Rectangle<float> ((float) kPeakBarX, (float) kBarTopY,
                                                    (float) kThinBarW, (float) kBarH), 2.0f);

    // Hero callout static box, border, divider, accents, and captions.
    {
        const auto box = heroBoxBounds();
        g.setColour (kCol_deepBlack);
        g.fillRoundedRectangle (box, 5.0f);
        g.setColour (kCol_brandCream.withAlpha (0.22f));
        g.drawRoundedRectangle (box, 5.0f, 1.5f);

        g.setColour (kCol_brandCream.withAlpha (0.10f));
        g.fillRect (juce::Rectangle<float> (box.getCentreX() - 0.5f,
                                            box.getY() + 12.0f,
                                            1.0f,
                                            box.getHeight() - 24.0f));

        auto drawHeroChrome = [&] (juce::Rectangle<float> half,
                                   const juce::String& caption,
                                   juce::Colour accent)
        {
            g.setColour (accent);
            g.fillRect (juce::Rectangle<float> (half.getX() + 10.0f,
                                                half.getY() + 12.0f,
                                                3.0f,
                                                half.getHeight() - 24.0f));

            auto headF = sansFont (13.0f, true);
            headF.setExtraKerningFactor (0.18f);
            g.setColour (kCol_brandCream.withAlpha (0.95f));
            g.setFont (headF);
            g.drawFittedText (caption,
                              juce::Rectangle<int> ((int) half.getX() + 20, (int) half.getY() + 10,
                                                    (int) half.getWidth() - 24, 16),
                              juce::Justification::centredLeft, 1);
        };

        const auto leftHalf  = juce::Rectangle<float> (box.getX(), box.getY(),
                                                       box.getWidth() * 0.5f, box.getHeight());
        const auto rightHalf = juce::Rectangle<float> (box.getCentreX(), box.getY(),
                                                       box.getWidth() * 0.5f, box.getHeight());
        drawHeroChrome (leftHalf,  "SHORT TERM", kCol_brandSage);
        drawHeroChrome (rightHalf, "INTEGRATED", kCol_brandCoral);
    }
}

void LivestreamLevelerEditor::MeterPanel::paint (juce::Graphics& g)
{
    const float scale = juce::jlimit (1.0f, 4.0f,
                                      g.getInternalContext().getPhysicalPixelScaleFactor());
    ensureChrome (scale);

    g.drawImage (chromeImage, getLocalBounds().toFloat(),
                 juce::RectanglePlacement::stretchToFit);

    // Shift into editor coordinates so every shared layout constant and
    // helper (lufsToY, peakToY, heroBoxBounds) lines up identically with hit-testing.
    g.setOrigin (-kMeterPanelX, -kMeterPanelY);

    const juce::Rectangle<int> columnsClip (kMeterPanelX, kReadoutY - 2,
                                            kMeterPanelW, kBarBottomY - kReadoutY + 24);
    if (g.clipRegionIntersects (columnsClip))
    {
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

        // ── LUFS bar dynamic fills + markers ──────────────────────────────
        {
            const juce::Rectangle<float> lufsBar ((float) kLufsBarX, (float) kBarTopY,
                                                  (float) kLufsBarW, (float) kBarH);
            const float centerX = lufsBar.getX() + lufsBar.getWidth() * 0.5f;
            const juce::Rectangle<float> inHalf  (lufsBar.getX(), lufsBar.getY(),
                                                  centerX - lufsBar.getX(), lufsBar.getHeight());
            const juce::Rectangle<float> outHalf (centerX, lufsBar.getY(),
                                                  lufsBar.getRight() - centerX, lufsBar.getHeight());

            // Clip once for all interior bar washes + gradient fills.
            {
                const float gy = lufsToY (owner.currentFloorLufs);
                juce::Graphics::ScopedSaveState s (g);
                juce::Path clip;
                clip.addRoundedRectangle (lufsBar, 3.0f);
                g.reduceClipRegion (clip);

                g.setColour (kCol_brandSage.withAlpha (0.10f + 0.13f * owner.currentFloorActivity));
                g.fillRect (lufsBar.withTop (gy));

                auto fillHalf = [&] (const juce::Rectangle<float>& half, float lufs)
                {
                    if (lufs <= -90.0f) return;
                    const float fillTop = lufsToY (lufs);
                    juce::ColourGradient grad (kCol_brandCream.withAlpha (0.5f), half.getX(), fillTop,
                                               kCol_brandCream,                  half.getX(), lufsBar.getBottom(),
                                               false);
                    g.setGradientFill (grad);
                    g.fillRect (half.withTop (fillTop));
                };
                fillHalf (inHalf,  owner.currentInputLufs);
                fillHalf (outHalf, owner.currentLufs);
            }

            g.setColour (juce::Colour::fromFloatRGBA (1.0f, 1.0f, 1.0f, 0.06f));
            for (float lvl : { 0.0f, -10.0f, -20.0f, -30.0f, -40.0f, -50.0f })
            {
                const float ty = lufsToY (lvl);
                g.drawHorizontalLine ((int) ty, lufsBar.getX(), lufsBar.getRight());
            }

            g.setColour (kCol_border);
            g.drawRoundedRectangle (lufsBar, 3.0f, 1.0f);

            g.setColour (kCol_brandCream.withAlpha (0.22f));
            g.fillRect (juce::Rectangle<float> (centerX - 0.5f, lufsBar.getY(),
                                                1.0f, lufsBar.getHeight()));

            // FLOOR marker (sage)
            {
                const float gy = lufsToY (owner.currentFloorLufs);
                const auto col = kCol_brandSage.interpolatedWith (kCol_floorActive,
                                                                  0.55f + 0.45f * owner.currentFloorActivity);
                const float th = 2.5f + 0.5f * owner.currentFloorActivity;
                g.setColour (col);
                g.fillRect (juce::Rectangle<float> (lufsBar.getX() - 4.0f, gy - th * 0.5f,
                                                    kLufsBarW + 8.0f, th));

                const auto labelBounds = juce::Rectangle<int> (
                    kSitLineLabelX, (int) gy - 8, kVbiasLabelW, 16);
                if (owner.floorSelected)
                {
                    g.setColour (kCol_brandSage.withAlpha (0.40f));
                    g.drawRoundedRectangle (labelBounds.toFloat().expanded (3.0f, 2.0f),
                                            2.0f, 1.2f);
                    g.setColour (kCol_brandCream);
                }
                auto lf = sansFont (12.0f, true);
                g.setFont (lf);
                g.drawFittedText ("FLOOR", labelBounds,
                                  juce::Justification::centredLeft, 1);
            }

            // TRGT marker (coral)
            {
                const float ty = lufsToY (owner.currentTargetLufs);
                constexpr float th = 2.5f;
                g.setColour (kCol_brandCoral.withAlpha (0.9f));
                g.fillRect (juce::Rectangle<float> (lufsBar.getX() - 4.0f, ty - th * 0.5f,
                                                    kLufsBarW + 8.0f, th));

                const auto labelBounds = juce::Rectangle<int> (
                    kSitLineLabelX, (int) ty - 8, kTrgtLabelW, 16);
                if (owner.targetSelected)
                {
                    g.setColour (kCol_brandCoral.withAlpha (0.40f));
                    g.drawRoundedRectangle (labelBounds.toFloat().expanded (3.0f, 2.0f),
                                            2.0f, 1.2f);
                    g.setColour (kCol_brandCream);
                }
                else
                {
                    g.setColour (kCol_brandCoral);
                }
                auto lf = sansFont (12.6f, true);
                g.setFont (lf);
                g.drawText ("TRGT", labelBounds, juce::Justification::centredLeft);
            }

            // VOICE (effective target) marker
            if (owner.speechFadeNorm > 0.01f)
            {
                const float vy = lufsToY (owner.currentTargetLufs - owner.dispBiasDb);
                const float dashes[] = { 3.0f, 2.5f };
                g.setColour (kCol_brandSage.withAlpha (0.9f * owner.speechFadeNorm));
                g.drawDashedLine (juce::Line<float> (lufsBar.getX() - 2.0f, vy,
                                                     lufsBar.getRight() + 2.0f, vy),
                                  dashes, 2, 1.5f);

                auto lf = sansFont (12.0f, true);
                g.setColour (kCol_brandSage.withAlpha (owner.speechFadeNorm));
                g.setFont (lf);
                g.drawFittedText ("VOICE",
                                  juce::Rectangle<int> (kSitLineLabelX, (int) vy - 8, kVbiasLabelW, 16),
                                  juce::Justification::centredLeft, 1);
            }
        }

        // ── AGC floating bar ──────────────────────────────────────────────
        {
            const float agcDb   = -owner.dispLvlGr;   // +ve = boost, -ve = cut
            const float fade    = juce::jlimit (0.0f, 1.0f, std::abs (agcDb) / 1.5f);
            const auto  baseRgb = agcDb >= 0.0f ? kCol_brandSage : kCol_brandCoral;
            const auto  dimCol  = kCol_brandCream.withAlpha (0.75f);
            const auto  labelCol = dimCol.interpolatedWith (baseRgb.withAlpha (0.75f + fade * 0.25f),
                                                            fade * 0.7f + 0.3f);

            const int  agcTenths = (int) std::lround (owner.readoutAgcDb * 10.0f);
            const auto agcStr    = juce::String (agcTenths < 0 ? "-" : "+")
                                 + juce::String ((float) std::abs (agcTenths) / 10.0f, 1);
            drawColLabel   (kAgcColX, kThinColW, "AGC",  labelCol);
            drawColReadout (kAgcColX, kThinColW, agcStr, labelCol);

            const juce::Rectangle<float> rect ((float) kAgcBarX, (float) kBarTopY,
                                               (float) kThinBarW, (float) kBarH);

            const float centerY  = lufsToY (owner.currentTargetLufs);
            const float pixPerDb = (float) kBarH / (kLufsTop - kLufsBottom);

            constexpr float kAgcTopBound    = (float) kBarTopY;
            constexpr float kAgcBottomBound = (float) kBarBottomY;

            const float boostTop  = juce::jmax (kAgcTopBound,
                                                centerY - owner.currentAgcBoostLimitDb * pixPerDb);
            const float cutBottom = juce::jmin (kAgcBottomBound,
                                                centerY - owner.currentAgcCutLimitDb * pixPerDb);

            const juce::Rectangle<float> boostZone (rect.getX(), boostTop,
                                                    rect.getWidth(), centerY - boostTop);
            const juce::Rectangle<float> cutZone   (rect.getX(), centerY,
                                                    rect.getWidth(), cutBottom - centerY);

            const auto agcZoneBg = juce::Colour::fromRGB (0x05, 0x10, 0x14);
            g.setColour (agcZoneBg);
            if (owner.currentAgcBoostLimitDb >  0.05f) g.fillRect (boostZone);
            if (owner.currentAgcCutLimitDb   < -0.05f) g.fillRect (cutZone);

            if (agcDb > 0.05f && owner.currentAgcBoostLimitDb > 0.05f)
            {
                const float h = std::min (agcDb * pixPerDb, boostZone.getHeight());
                g.setColour (kCol_brandSage);
                g.fillRect (juce::Rectangle<float> (rect.getX(), centerY - h, rect.getWidth(), h));
            }
            else if (agcDb < -0.05f && owner.currentAgcCutLimitDb < -0.05f)
            {
                const float h = std::min (-agcDb * pixPerDb, cutZone.getHeight());
                g.setColour (kCol_brandCoral);
                g.fillRect (juce::Rectangle<float> (rect.getX(), centerY, rect.getWidth(), h));
            }

            g.setColour (kCol_brandCream.withAlpha (0.4f));
            if (owner.currentAgcBoostLimitDb >  0.05f) g.drawRect (boostZone, 1.0f);
            if (owner.currentAgcCutLimitDb   < -0.05f) g.drawRect (cutZone,   1.0f);

            g.setColour (kCol_brandCream);
            g.fillRect (juce::Rectangle<float> (rect.getX() - 1.0f, centerY - 0.75f,
                                                rect.getWidth() + 2.0f, 1.5f));

            g.setColour (kCol_border);
            g.drawRect (rect, 1.0f);
        }

        // ── VOICE (DBIAS) bar ─────────────────────────────────────────────
        {
            constexpr float maxBiasDb = 10.0f;
            const float frac = juce::jlimit (0.0f, 1.0f, owner.dispBiasDb / maxBiasDb);
            drawColReadout (kDBiasColX, kThinColW, juce::String (owner.readoutBiasDb, 1), kCol_brandSage);

            const juce::Rectangle<float> rect ((float) kDBiasBarX, (float) kBarTopY,
                                               (float) kThinBarW, (float) kBarH);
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

        // ── LIM bar ───────────────────────────────────────────────────────
        {
            constexpr float maxGrDb = 12.0f;
            const float frac = juce::jlimit (0.0f, 1.0f, owner.dispLimGr / maxGrDb);
            drawColReadout (kLimColX, kThinColW, juce::String (owner.readoutLimGr, 1),
                            kCol_brandCoral.brighter (0.25f));

            const juce::Rectangle<float> rect ((float) kLimBarX, (float) kBarTopY,
                                               (float) kThinBarW, (float) kBarH);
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

        // ── PEAK ballistics meter ─────────────────────────────────────────
        {
            const bool clipping = owner.readoutPeakDb > 0.0f;
            const auto peakLabelCol = kCol_brandTan.brighter (0.35f);
            drawColReadout (kPeakColX, kThinColW, juce::String (owner.readoutPeakDb, 1),
                            clipping ? kCol_brandCoral.brighter (0.25f) : peakLabelCol);

            const juce::Rectangle<float> rect ((float) kPeakBarX, (float) kBarTopY,
                                               (float) kThinBarW, (float) kBarH);

            const float ry    = peakToY (owner.rmsSmoothDb);
            const float rmsH  = (float) kBarBottomY - ry;
            const float py    = peakToY (owner.currentPeakDb);
            const float peakH = (float) kBarBottomY - py;

            if (rmsH > 0.5f || peakH > 0.5f)
            {
                juce::Graphics::ScopedSaveState s (g);
                juce::Path clip;
                clip.addRoundedRectangle (rect, 2.0f);
                g.reduceClipRegion (clip);

                if (rmsH > 0.5f)
                {
                    g.setColour (kCol_brandTan.darker (0.45f));
                    g.fillRect (juce::Rectangle<float> (rect.getX(), ry, rect.getWidth(), rmsH));
                }
                if (peakH > 0.5f)
                {
                    g.setColour (kCol_brandTan);
                    g.fillRect (juce::Rectangle<float> (rect.getX(), py, rect.getWidth(), peakH));
                }
            }

            {
                const float cy = peakToY (owner.currentTruePeakDb);
                const float dashes[] = { 3.0f, 2.5f };
                g.setColour (kCol_brandCoral.withAlpha (0.9f));
                g.drawDashedLine (juce::Line<float> (rect.getX() - 2.0f, cy,
                                                     rect.getRight() + 2.0f, cy),
                                  dashes, 2, 1.5f);
            }

            {
                const float hy = peakToY (owner.peakHoldDb);
                g.setColour (clipping ? kCol_brandCoral : kCol_brandCream);
                g.fillRect (juce::Rectangle<float> (rect.getX(), hy - 1.0f, rect.getWidth(), 2.0f));
            }

            g.setColour (kCol_border);
            g.drawRoundedRectangle (rect, 2.0f, 1.0f);
        }
    }

    // ── LUFS hero callout dynamic values ──────────────────────────────────
    const auto box = heroBoxBounds();
    if (g.clipRegionIntersects (box.toNearestInt()))
    {
        const auto leftHalf  = juce::Rectangle<float> (box.getX(), box.getY(),
                                                       box.getWidth() * 0.5f, box.getHeight());
        const auto rightHalf = juce::Rectangle<float> (box.getCentreX(), box.getY(),
                                                       box.getWidth() * 0.5f, box.getHeight());

        auto drawHeroValue = [&] (juce::Rectangle<float> half, float valueDb)
        {
            const auto numRect = juce::Rectangle<int> ((int) half.getX() + 4, (int) half.getY() + 28,
                                                       (int) half.getWidth() - 8, (int) half.getHeight() - 44);
            if (! g.clipRegionIntersects (numRect))
                return;
            const auto str = valueDb > -90.0f
                              ? juce::String (valueDb, 1)
                              : juce::String ("-inf");
            g.setColour (kCol_brandCream);
            g.setFont (monoFont (32.0f));
            g.drawText (str, numRect, juce::Justification::centred);
        };

        drawHeroValue (leftHalf,  owner.currentLufs);
        drawHeroValue (rightHalf, owner.currentIntegratedLufs);

        if (owner.currentIntegratedSecs >= 0)
        {
            const auto clockRect = juce::Rectangle<int> ((int) rightHalf.getX() + 12,
                                                         (int) rightHalf.getBottom() - 18,
                                                         (int) rightHalf.getWidth() - 24, 12);
            if (g.clipRegionIntersects (clockRect))
            {
                const int s = owner.currentIntegratedSecs;
                const auto elapsed = (s >= 3600)
                    ? juce::String::formatted ("%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60)
                    : juce::String::formatted ("%d:%02d", s / 60, s % 60);
                g.setColour (kCol_dimText);
                g.setFont (monoFont (10.5f));
                g.drawText (elapsed, clockRect, juce::Justification::centredRight);
            }
        }
    }
}

// ─── GainActivityPanel (opaque child component, zero per-frame text calls) ──

LivestreamLevelerEditor::GainActivityPanel::GainActivityPanel (LivestreamLevelerEditor& ownerIn)
    : owner (ownerIn)
{
    setOpaque (true);
    setInterceptsMouseClicks (false, false);
}

void LivestreamLevelerEditor::GainActivityPanel::ensureChrome (float scale)
{
    const int panelW = kWinW - kKnobAreaX - kKnobAreaR;
    const int panelH = kWinH - kActivityBannerY - kKnobAreaB;
    if (chromeImage.isValid() && laneHintsImage.isValid() && std::abs (scale - chromeScale) <= 0.01f)
        return;

    chromeScale   = scale;
    const int pxW = std::max (1, juce::roundToInt ((float) panelW * scale));
    const int pxH = std::max (1, juce::roundToInt ((float) panelH * scale));

    chromeImage = juce::Image (juce::Image::RGB, pxW, pxH, false);
    {
        juce::Graphics g (chromeImage);
        g.addTransform (juce::AffineTransform::translation (-(float) kKnobAreaX, -(float) kActivityBannerY)
                            .scaled ((float) pxW / (float) panelW,
                                     (float) pxH / (float) panelH));

        g.fillAll (kCol_nearBlack);

        const float left  = (float) kKnobAreaX;
        const float w     = (float) panelW;
        const float bodyT = (float) kActivityBodyY;
        const float bodyB = (float) (kWinH - kKnobAreaB);

        const juce::Rectangle<float> body (left, bodyT, w, bodyB - bodyT);
        g.setColour (kCol_well);
        g.fillRect (body);
        g.setColour (kCol_brandCream.withAlpha (0.28f));
        g.drawRect (body, 1.5f);

        drawSectionBanner (g,
                           juce::Rectangle<float> (left, (float) kActivityBannerY, w, (float) kHeaderBarH),
                           "Gain Activity", kCol_brandSage);

        constexpr float kSparkInsetX = 24.0f;
        const float sLeft  = left + kSparkInsetX;
        const float sWidth = w - 2.0f * kSparkInsetX;

        auto drawLaneCaption = [&] (const juce::String& text, float y)
        {
            auto f = sansFont (11.5f, true);
            f.setExtraKerningFactor (0.08f);
            g.setFont (f);
            g.setColour (kCol_midText);
            g.drawText (text, juce::Rectangle<int> ((int) sLeft, (int) y, 300, 12),
                        juce::Justification::centredLeft);
        };

        // Lane 1 static frame
        drawLaneCaption ("AGC + COMP", bodyT + 6.0f);
        const float sTop = bodyT + 22.0f;
        const float sH   = 116.0f;
        const float sMid = sTop + sH * 0.5f;
        g.setColour (kCol_brandCream.withAlpha (0.10f));
        g.fillRect (juce::Rectangle<float> (sLeft, sMid - 0.5f, sWidth, 1.0f));
        g.setColour (kCol_brandCream.withAlpha (0.22f));
        g.fillRect (juce::Rectangle<float> (sLeft, sTop, 1.0f, sH));
        g.fillRect (juce::Rectangle<float> (sLeft + sWidth - 1.0f, sTop, 1.0f, sH));

        // Lane 2 static frame
        drawLaneCaption ("LIMITER", bodyT + 146.0f);
        const float lTop = bodyT + 162.0f;
        const float lH   = 50.0f;
        g.setColour (kCol_brandCream.withAlpha (0.10f));
        g.fillRect (juce::Rectangle<float> (sLeft, lTop - 0.5f, sWidth, 1.0f));
        g.setColour (kCol_brandCream.withAlpha (0.22f));
        g.fillRect (juce::Rectangle<float> (sLeft,                 lTop, 1.0f, lH));
        g.fillRect (juce::Rectangle<float> (sLeft + sWidth - 1.0f, lTop, 1.0f, lH));
    }

    // Right-edge scale hints ("BOOST", "CUT", "0", "-12"), cached as a tiny
    // transparent overlay blitted ON TOP of the live curves so Z-order is preserved.
    {
        constexpr float kSparkInsetX = 24.0f;
        const float left   = (float) kKnobAreaX;
        const float w      = (float) panelW;
        const float bodyT  = (float) kActivityBodyY;
        const float sLeft  = left + kSparkInsetX;
        const float sWidth = w - 2.0f * kSparkInsetX;

        const int hintOriginX = (int) (sLeft + sWidth - 38.0f);
        const int hintOriginY = (int) bodyT + 20;
        constexpr int hintW   = 38;
        constexpr int hintH   = 196;

        const int hPxW = std::max (1, juce::roundToInt ((float) hintW * scale));
        const int hPxH = std::max (1, juce::roundToInt ((float) hintH * scale));
        laneHintsImage = juce::Image (juce::Image::ARGB, hPxW, hPxH, true);

        juce::Graphics g (laneHintsImage);
        g.addTransform (juce::AffineTransform::translation (-(float) hintOriginX, -(float) hintOriginY)
                            .scaled ((float) hPxW / (float) hintW,
                                     (float) hPxH / (float) hintH));

        g.setColour (kCol_brandCream.withAlpha (0.40f));
        g.setFont (sansFontMedium (10.0f));

        const auto labelArea = juce::Rectangle<int> ((int) (sLeft + sWidth - 36.0f),
                                                     (int) (bodyT + 22.0f), 32, 116);
        g.drawText ("BOOST", labelArea.withHeight (12), juce::Justification::topRight);
        g.drawText ("CUT",   labelArea.withTrimmedTop (labelArea.getHeight() - 12),
                    juce::Justification::bottomRight);

        const auto hintArea = juce::Rectangle<int> ((int) (sLeft + sWidth - 36.0f),
                                                    (int) (bodyT + 162.0f), 32, 50);
        g.drawText ("0",   hintArea.withHeight (12), juce::Justification::topRight);
        g.drawText ("-12", hintArea.withTrimmedTop (hintArea.getHeight() - 12),
                    juce::Justification::bottomRight);
    }
}

void LivestreamLevelerEditor::GainActivityPanel::ensureCeilingPill (float scale, float truePeakDb, bool truePeakMode)
{
    if (ceilingPillImage.isValid()
        && std::abs (scale - ceilingPillScale) <= 0.01f
        && std::abs (truePeakDb - ceilingPillDb) <= 1.0e-4f
        && truePeakMode == ceilingPillMode)
        return;

    ceilingPillScale = scale;
    ceilingPillDb    = truePeakDb;
    ceilingPillMode  = truePeakMode;

    const auto pill = computeCeilingPillLayout (truePeakDb, truePeakMode);
    const auto& box = pill.box;

    ceilingPillDrawBounds = box.getSmallestIntegerContainer().expanded (2);
    const int pPxW = std::max (1, juce::roundToInt ((float) ceilingPillDrawBounds.getWidth()  * scale));
    const int pPxH = std::max (1, juce::roundToInt ((float) ceilingPillDrawBounds.getHeight() * scale));

    ceilingPillImage = juce::Image (juce::Image::ARGB, pPxW, pPxH, true);
    juce::Graphics g (ceilingPillImage);
    g.addTransform (juce::AffineTransform::translation (-(float) ceilingPillDrawBounds.getX(),
                                                        -(float) ceilingPillDrawBounds.getY())
                        .scaled ((float) pPxW / (float) ceilingPillDrawBounds.getWidth(),
                                 (float) pPxH / (float) ceilingPillDrawBounds.getHeight()));

    g.setFont (pill.font);
    g.setColour (kCol_brandCream.withAlpha (0.10f));
    g.fillRoundedRectangle (box, 3.0f);
    g.setColour (kCol_brandCream.withAlpha (0.55f));
    g.drawRoundedRectangle (box.reduced (0.5f), 3.0f, 1.0f);

    g.setColour (kCol_brandCream.withAlpha (0.92f));
    g.drawText (pill.label,
                juce::Rectangle<int> ((int) std::round (box.getX() + CeilingPillLayout::kPadL),
                                      (int) std::round (box.getY()),
                                      (int) std::ceil (pill.textW) + 2,
                                      (int) CeilingPillLayout::kBoxH),
                juce::Justification::centredLeft, false);

    const float ax = box.getRight() - CeilingPillLayout::kPadR - CeilingPillLayout::kArrowW * 0.5f;
    const float ay = box.getCentreY() + 0.5f;
    juce::Path arrow;
    arrow.addTriangle (ax - 3.5f, ay - 2.0f,
                       ax + 3.5f, ay - 2.0f,
                       ax,        ay + 2.5f);
    g.fillPath (arrow);
}

void LivestreamLevelerEditor::GainActivityPanel::paint (juce::Graphics& g)
{
    const float scale = juce::jlimit (1.0f, 4.0f,
                                      g.getInternalContext().getPhysicalPixelScaleFactor());
    ensureChrome (scale);
    ensureCeilingPill (scale, owner.currentTruePeakDb, owner.currentTruePeakMode);

    g.drawImage (chromeImage, getLocalBounds().toFloat(),
                 juce::RectanglePlacement::stretchToFit);

    g.setOrigin (-kKnobAreaX, -kActivityBannerY);

    if (ceilingPillImage.isValid())
        g.drawImage (ceilingPillImage, ceilingPillDrawBounds.toFloat(),
                     juce::RectanglePlacement::stretchToFit);

    const float left   = (float) kKnobAreaX;
    const float w      = (float) (kWinW - kKnobAreaX - kKnobAreaR);
    const float bodyT  = (float) kActivityBodyY;
    constexpr float kSparkInsetX = 24.0f;
    const float sLeft  = left + kSparkInsetX;
    const float sWidth = w - 2.0f * kSparkInsetX;

    // ── Lane 1: AGC + COMP (the leveling unit) ────────────────────────────
    {
        constexpr float kMaxBoostDb = 20.0f;
        constexpr float kMaxCutDb   = 24.0f;

        const float sTop  = bodyT + 22.0f;
        const float sH    = 116.0f;
        const float sMid  = sTop + sH * 0.5f;
        const float sHalf = sH * 0.5f;

        constexpr int kPts = kGrHistorySize + 1;
        const float dx = sWidth / (float) (kGrHistorySize - 1);

        auto rawAt = [&] (int i) -> float
        {
            const int idx = (owner.grHistoryIdx + i) % kGrHistorySize;
            return owner.grHistory[(size_t) idx];
        };
        auto compRawAt = [&] (int i) -> float
        {
            const int idx = (owner.grHistoryIdx + i) % kGrHistorySize;
            return owner.compHistory[(size_t) idx];
        };

        std::array<float, kPts> agcS, compS;
        float maxComp = 0.0f;
        for (int i = 0; i < kGrHistorySize; ++i)
        {
            const int prev = std::max (0, i - 1);
            const int next = std::min (kGrHistorySize - 1, i + 1);
            agcS[(size_t) i]  = (rawAt (prev) + 2.0f * rawAt (i) + rawAt (next)) * 0.25f;
            compS[(size_t) i] = (compRawAt (prev) + 2.0f * compRawAt (i)
                                                  + compRawAt (next)) * 0.25f;
            maxComp = std::max (maxComp, compS[(size_t) i]);
        }
        agcS[kGrHistorySize]  = owner.currentLvlGr;
        compS[kGrHistorySize] = std::max (owner.currentCompGr, 0.0f);
        maxComp = std::max (maxComp, compS[kGrHistorySize]);

        std::array<juce::Point<float>, kPts> cutPts, boostPts, totPts;
        for (int i = 0; i < kPts; ++i)
        {
            const float x      = sLeft + (float) i * dx;
            const float cutH   = std::min (std::max (agcS[(size_t) i], 0.0f) / kMaxCutDb,
                                           1.0f) * sHalf;
            const float boostH = std::min (std::max (-agcS[(size_t) i], 0.0f) / kMaxBoostDb,
                                           1.0f) * sHalf;
            const float totH   = std::min (cutH + (compS[(size_t) i] / kMaxCutDb) * sHalf,
                                           sHalf);
            cutPts  [(size_t) i] = { x, sMid + cutH };
            boostPts[(size_t) i] = { x, sMid - boostH };
            totPts  [(size_t) i] = { x, sMid + totH };
        }

        juce::Graphics::ScopedSaveState laneState (g);
        g.reduceClipRegion (juce::Rectangle<int> ((int) sLeft, (int) sTop - 1,
                                                  (int) sWidth, (int) sH + 2));

        // Floor-hold wash
        {
            auto washOn = [&] (int i) -> bool
            {
                if (i < kGrHistorySize)
                {
                    const int idx = (owner.grHistoryIdx + i) % kGrHistorySize;
                    return owner.floorGateHistory[(size_t) idx] >= 0.5f;
                }
                return owner.currentFloorActivity >= 0.5f;
            };

            g.setColour (kCol_floorActive.withAlpha (0.16f));
            int run0 = -1;
            auto flushRun = [&] (int run1)
            {
                if (run0 < 0)
                    return;
                const float x0 = sLeft + (float) run0 * dx;
                const float x1 = sLeft + (float) run1 * dx;
                g.fillRect (juce::Rectangle<float> (
                    x0, sTop, std::max (x1 - x0, 1.0f), sH));
                run0 = -1;
            };
            for (int i = 0; i < kPts; ++i)
            {
                if (washOn (i))
                {
                    if (run0 < 0)
                        run0 = i;
                }
                else
                {
                    flushRun (i);
                }
            }
            flushRun (kPts);
        }

        {
            juce::Path cutFill;
            addCurveArea (cutFill, cutPts.data(), kPts, sMid, sMid, sMid + sHalf);
            if (! cutFill.isEmpty())
            {
                g.setColour (kCol_brandCoral.withAlpha (0.32f));
                g.fillPath (cutFill);
            }
        }

        {
            juce::Path boostFill;
            addCurveArea (boostFill, boostPts.data(), kPts, sMid, sMid - sHalf, sMid);
            if (! boostFill.isEmpty())
            {
                g.setColour (kCol_brandSage.withAlpha (0.32f));
                g.fillPath (boostFill);
            }
        }

        strokeCurveRuns (g, kCol_brandCoral, cutPts.data(), agcS.data(), kPts,
                         [] (float v) { return v > 0.0f; },
                         sMid, sMid + sHalf, 1.0f);
        strokeCurveRuns (g, kCol_brandSage, boostPts.data(), agcS.data(), kPts,
                         [] (float v) { return v < 0.0f; },
                         sMid - sHalf, sMid, 1.0f);

        if (maxComp > 0.02f)
        {
            juce::Path compBand;
            compBand.preallocateSpace (3 * (2 * kPts + 2));
            addSmoothCurve (compBand, cutPts.data(), kPts, true, sMid, sMid + sHalf);

            std::array<juce::Point<float>, kPts> totRev;
            for (int i = 0; i < kPts; ++i)
                totRev[(size_t) i] = totPts[(size_t) (kPts - 1 - i)];
            addSmoothCurve (compBand, totRev.data(), kPts, false, sMid, sMid + sHalf);

            compBand.closeSubPath();
            g.setColour (kCol_brandTan.withAlpha (0.45f));
            g.fillPath (compBand);

            strokeCurveRuns (g, kCol_brandTan, totPts.data(), compS.data(), kPts,
                             [] (float v) { return v > 0.05f; },
                             sMid, sMid + sHalf, 1.0f);
        }
    }

    // ── Lane 2: LIMITER (GR, downward) ────────────────────────────────────
    {
        constexpr float kLaneCeilingDb = 12.0f;
        const float lTop = bodyT + 162.0f;
        const float lH   = 50.0f;

        constexpr int kPts = kGrHistorySize + 1;
        const float dx = sWidth / (float) (kGrHistorySize - 1);

        std::array<float, kPts> limS;
        float maxLim = 0.0f;
        for (int i = 0; i < kGrHistorySize; ++i)
        {
            const float v = owner.limHistory[(size_t) ((owner.grHistoryIdx + i) % kGrHistorySize)];
            limS[(size_t) i] = v;
            maxLim = std::max (maxLim, v);
        }
        limS[kGrHistorySize] = std::max (owner.currentLimGr, 0.0f);
        maxLim = std::max (maxLim, limS[kGrHistorySize]);

        if (maxLim > 0.02f)
        {
            std::array<juce::Point<float>, kPts> limPts;
            for (int i = 0; i < kPts; ++i)
            {
                const float h = std::min (limS[(size_t) i] / kLaneCeilingDb, 1.0f) * lH;
                limPts[(size_t) i] = { sLeft + (float) i * dx, lTop + h };
            }

            juce::Graphics::ScopedSaveState laneState (g);
            g.reduceClipRegion (juce::Rectangle<int> ((int) sLeft, (int) lTop - 1,
                                                      (int) sWidth, (int) lH + 2));

            juce::Path limFill;
            addCurveArea (limFill, limPts.data(), kPts, lTop, lTop, lTop + lH);
            if (! limFill.isEmpty())
            {
                g.setColour (kCol_brandCoral.withAlpha (0.40f));
                g.fillPath (limFill);
            }
            strokeCurveRuns (g, kCol_brandCoral, limPts.data(), limS.data(), kPts,
                             [] (float v) { return v > 0.05f; },
                             lTop, lTop + lH, 1.2f);
        }
    }

    if (laneHintsImage.isValid())
    {
        const int hintOriginX = (int) (sLeft + sWidth - 38.0f);
        const int hintOriginY = (int) bodyT + 20;
        g.drawImage (laneHintsImage,
                     juce::Rectangle<float> ((float) hintOriginX, (float) hintOriginY, 38.0f, 196.0f),
                     juce::RectanglePlacement::stretchToFit);
    }
}

// Standalone I/O lock cover — painted by the child overlay component so it sits
// ABOVE the knobs/buttons (which JUCE paints after the parent). Solid opaque red
// so nothing bleeds through; flat fill + centred text (no gradient/glow).
void LivestreamLevelerEditor::DeviceRemovedOverlay::paint (juce::Graphics& g)
{
    auto b = getLocalBounds();
    g.setColour (juce::Colour::fromRGB (0x86, 0x14, 0x16));
    g.fillRect (b);

    const auto centre = b.getCentre();

    g.setColour (juce::Colours::white);
    g.setFont (sansFontMedium (25.0f));
    g.drawText ("The audio device has been removed.",
                juce::Rectangle<int> (b.getWidth(), 34).withCentre (centre.translated (0, -15)),
                juce::Justification::centred, false);

    g.setColour (juce::Colours::white.withAlpha (0.65f));
    g.setFont (sansFontMedium (14.0f));
    g.drawText ("Audio resumes automatically when it returns.",
                juce::Rectangle<int> (b.getWidth(), 22).withCentre (centre.translated (0, 18)),
                juce::Justification::centred, false);
}

// ─────────────────────────────────────────────────────────────────────────────

BetaOverlay::Mode LivestreamLevelerEditor::resolveOverlayMode() const
{
    if (proc.isBetaExpired())   return BetaOverlay::Mode::Expired;
    if (proc.isLicensed())      return BetaOverlay::Mode::Hidden;
    if (proc.isTrialTampered()) return BetaOverlay::Mode::Activate;

    // Never started: opt-in card, unless they chose "I have a license key".
    if (! proc.isTrialStarted())
    {
        if (activateFromStartTrial)
            return BetaOverlay::Mode::Activate;
        return BetaOverlay::Mode::StartTrial;
    }

    // Trial running or expired: Activate when expired (mandatory) or when
    // the user opened it early via the pill / badge (dismissable).
    if (proc.isDemoExpired() || userInvokedActivation)
        return BetaOverlay::Mode::Activate;

    return BetaOverlay::Mode::Hidden;
}

void LivestreamLevelerEditor::syncOverlayState()
{
    const auto mode = resolveOverlayMode();

    // Dismissable Activate: early invoke during a running trial, or the
    // "I have a key" path off StartTrial (Cancel returns to StartTrial).
    // Mandatory Activate: trial expired or tampered — no Cancel.
    const bool activateDismissable = ! proc.isTrialTampered()
        && (activateFromStartTrial
            || (proc.isTrialStarted() && ! proc.isDemoExpired() && userInvokedActivation));
    const bool trialEnded = proc.isTrialStarted()
                         && proc.isDemoExpired()
                         && ! proc.isTrialTampered();
    overlay.setDismissable (mode == BetaOverlay::Mode::Activate && activateDismissable);
    overlay.setTrialExpired (mode == BetaOverlay::Mode::Activate && trialEnded);

    if (mode != lastOverlayMode)
    {
        overlay.setMode (mode);
        lastOverlayMode = mode;
        if (mode == BetaOverlay::Mode::Activate && proc.isTrialTampered())
            overlay.showError ("Trial file could not be verified. Enter a license key or email michael@producedbymkc.com.");
    }

    // Activate pill only while the trial is running and the overlay is down.
    const bool pillActive = proc.isTrialStarted()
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

    constexpr int kKnobsPerRow = 3;
    const int cellW = knobAreaW / kKnobsPerRow;

    // Each knob "cell" is laid out as:
    //   [arc + value text-box]  (slider bounds)
    //   small gap
    //   [label]
    constexpr int kSliderW = 130;
    constexpr int kSliderH = 132;   // arc area + 26 px text-box
    constexpr int kLabelH  = 22;
    constexpr int kLabelGap = 4;

    {
        // Block sits high in the body (8 px air) so the LEARN pill row
        // fits beneath the labels inside kKnobPanelBodyH.
        const int bodyTop = kKnobAreaY + kHeaderBarH;
        const int blockY  = bodyTop + 8;

        juce::Slider* knobs[kKnobsPerRow]  = { &inTrimKnob, &targetKnob, &dialogBiasKnob };
        juce::Label*  labels[kKnobsPerRow] = { &inTrimLbl,  &targetLbl,  &dialogBiasLbl  };

        for (int i = 0; i < kKnobsPerRow; ++i)
        {
            const int cellX = kKnobAreaX + i * cellW;
            const int sx    = cellX + (cellW - kSliderW) / 2;
            knobs[i]->setBounds  (sx, blockY, kSliderW, kSliderH);
            labels[i]->setBounds (cellX, blockY + kSliderH + kLabelGap - 3, cellW, kLabelH);
        }

        // LEARN pill — centred under the Input Trim label.
        constexpr int kLearnW = 96;
        constexpr int kLearnH = 22;
        const int trimCellCx = kKnobAreaX + cellW / 2;
        const int labelBot   = blockY + kSliderH + kLabelGap - 3 + kLabelH;
        learnButton.setBounds (trimCellCx - kLearnW / 2, labelBot + 4, kLearnW, kLearnH);
    }

    // Header right-stack pills, laid out right-to-left:
    //   Bypass — far right
    //   Show Mode — left of Bypass
    const int btnY    = (kHeaderH - kHeaderBtnH) / 2;
    const int bypassX = kWinW - kPadX - kHeaderBtnW;
    const int lockX   = bypassX - kHeaderBtnGap - kShowModeBtnW;

    bypassButton  .setBounds (bypassX, btnY, kHeaderBtnW,   kHeaderBtnH);
    showModeButton.setBounds (lockX,   btnY, kShowModeBtnW, kHeaderBtnH);

    // Preset picker — the open stretch of the header between the
    // version string and the logo.
    {
        constexpr int kPresetH = 28;
        constexpr int kPresetLogoGap = 14;
        const float logoH = 39.33f;
        const float logoW = logoImage.isValid()
            ? logoH * (float) logoImage.getWidth() / (float) logoImage.getHeight()
            : 80.0f;
        const int rightStackW = kHeaderBtnW + kShowModeBtnW + kHeaderBtnGap;
        const int logoLeft = kWinW - kPadX - rightStackW - 12 - (int) logoW;
        const auto titleFont = sansFontMedium (38.5f);
        const int titleW = juce::GlyphArrangement::getStringWidthInt (titleFont, "Livestream Leveler");
        auto vf = sansFont (12.5f, true);
        const int versionW = juce::GlyphArrangement::getStringWidthInt (vf, "v" + juce::String (JucePlugin_VersionString));
        const int gapL = kPadX + titleW + 14 + versionW + 16;
        const int gapR = logoLeft - kPresetLogoGap;
        const int presetW = juce::jlimit (168, 240, gapR - gapL);
        const int presetX = gapL + juce::jmax (0, (gapR - gapL - presetW) / 2);
        presetBar.setBounds (presetX, (kHeaderH - kPresetH) / 2, presetW, kPresetH);
    }

    // "Activate" pill, centred over the Dialog Bias knob column in the
    // AGC banner. Banner top = kKnobAreaY, banner height = kHeaderBarH.
    constexpr int kPillW = 118;
    constexpr int kPillH = 24;
    const int biasCellCx = kKnobAreaX + 2 * cellW + cellW / 2;
    const int pillX = biasCellCx - kPillW / 2;
    const int pillY = kKnobAreaY + (kHeaderBarH - kPillH) / 2;
    if (activatePillBtn != nullptr)
        activatePillBtn->setBounds (pillX, pillY, kPillW, kPillH);

    meterPanel.setBounds (kMeterPanelX, kMeterPanelY,
                          kMeterPanelW, kWinH - kMeterPanelY - kMeterPanelB);
    gainActivityPanel.setBounds (kKnobAreaX, kActivityBannerY,
                                 knobAreaW, kWinH - kActivityBannerY - kKnobAreaB);

    // Overlay (licensing gate) covers the whole window.
    overlay.setBounds (0, 0, getWidth(), getHeight());
    deviceRemovedOverlay.setBounds (0, 0, getWidth(), getHeight());
}

// ─────────────────────────────────────────────────────────────────────────────

void LivestreamLevelerEditor::applyShowModeLock()
{
    const bool locked = showModeLocked;

    auto guard = [locked] (juce::Component& c, bool enabled)
    {
        const bool clickable = enabled && ! locked;
        c.setInterceptsMouseClicks (clickable, clickable);
        c.setAlpha (clickable ? 1.0f : 0.55f);
    };

    guard (inTrimKnob,     true);
    guard (targetKnob,     true);
    guard (dialogBiasKnob, true);
    guard (dialogBiasLbl,  true);

    guard (bypassButton,      true);
    guard (learnButton,       true);   // a learn already running keeps ticking; lock only blocks start/cancel
    guard (presetBar,          true);
    if (activatePillBtn != nullptr)
        guard (*activatePillBtn, true);

    // showModeButton itself stays full-brightness and clickable so the
    // lock can be released. The Target marker drag and the INTEGRATED
    // reset on the LUFS hero are gated separately in mouseDown().
    if (locked)
    {
        setFloorSelected (false);
        setTargetSelected (false);
    }
}

// ─── Learn (trim calibration) ────────────────────────────────────────────────

namespace
{
    constexpr int kLearnDurationTicks = 300;   // 10 s @ 30 Hz
    constexpr int kLearnMinValidTicks = 60;    // need ≥2 s of real signal
    constexpr int kLearnFlashTicks    = 75;    // result flash ~2.5 s
}

void LivestreamLevelerEditor::startLearn()
{
    learnTicksLeft      = kLearnDurationTicks;
    learnFlashTicks     = 0;
    learnInputLufsSum   = 0.0;
    learnEffTargetSum   = 0.0;
    learnValidTicks     = 0;
    learnStartTrim      = readCachedParamValue (inTrimParam, 0.0f, -24.0f, 24.0f);
    learnButton.setToggleState (true, juce::dontSendNotification);
    learnButton.setButtonText ("Learn 10s");
}

void LivestreamLevelerEditor::abortLearn (const juce::String& flashText)
{
    learnTicksLeft = 0;
    learnButton.setToggleState (false, juce::dontSendNotification);
    learnButton.setButtonText (flashText);
    learnFlashTicks = (flashText == "Learn") ? 0 : kLearnFlashTicks;
}

void LivestreamLevelerEditor::finishLearn()
{
    learnButton.setToggleState (false, juce::dontSendNotification);

    if (learnValidTicks < kLearnMinValidTicks)
    {
        // Under 2 s of usable program in the window — refuse to set
        // trim from what was mostly silence.
        learnButton.setButtonText ("No Signal");
        learnFlashTicks = kLearnFlashTicks;
        return;
    }

    // Input is averaged in the dB domain so typical level in the window
    // lands on target and louder moments sit a bit hot. An energy-domain
    // mean would pull trim down until the loudest passages hit target —
    // the opposite of "medium chorus on TRGT, big bridge a couple dB over."
    // The effective target is a dB-domain mean of (target − bias
    // asymptote), so a spoken window calibrates against where the AGC
    // will settle (the VBIAS line) and a music window against TRGT.
    const float measuredIn = (float) (learnInputLufsSum / (double) learnValidTicks);
    const float wantedIn   = (float) (learnEffTargetSum / (double) learnValidTicks);
    const float newTrim    = juce::jlimit (-24.0f, 24.0f,
                                           learnStartTrim + (wantedIn - measuredIn));

    if (auto* param = proc.apvts.getParameter ("inTrim"))
    {
        const auto& range = param->getNormalisableRange();
        param->beginChangeGesture();
        param->setValueNotifyingHost (range.convertTo0to1 (newTrim));
        param->endChangeGesture();
    }

    const float applied = newTrim - learnStartTrim;
    learnButton.setButtonText ((applied >= 0.0f ? "Set +" : "Set ")
                               + juce::String (applied, 1) + " dB");
    learnFlashTicks = kLearnFlashTicks;
}

// ─────────────────────────────────────────────────────────────────────────────

juce::Rectangle<int> LivestreamLevelerEditor::licensedTagBounds()
{
    return { kPadX, kHeaderH - 18, 360, 14 };
}

bool LivestreamLevelerEditor::isPaidLicenseActive() const
{
   #ifndef STREAM_LEVELER_ENABLE_LICENSING
    #define STREAM_LEVELER_ENABLE_LICENSING 0
   #endif
   #if ! STREAM_LEVELER_ENABLE_LICENSING
    return false;
   #else
    if (! proc.isLicensed())
        return false;
    // Seat counts are populated for MKCL- activations (and restored from
    // activation.seats). If that file is missing, fall back to the key
    // prefix so a paid license can still release its seat. SLVL- beta
    // keys stay non-clickable — no machine binding to release.
    if (proc.getSeatCount() >= 0)
        return true;
    if (! paidKeyPrefixResolved)
    {
        const auto key = LivestreamLevelerProcessor::getLicenseFile().loadFileAsString().trim();
        paidKeyPrefixCached   = key.toUpperCase().startsWith ("MKCL-");
        paidKeyPrefixResolved = true;
    }
    return paidKeyPrefixCached;
   #endif
}

void LivestreamLevelerEditor::confirmAndDeactivate()
{
    if (proc.isDeactivationBusy() || ! isPaidLicenseActive())
        return;

    juce::Component::SafePointer<LivestreamLevelerEditor> safe (this);
    juce::AlertWindow::showAsync (
        juce::MessageBoxOptions()
            .withIconType (juce::MessageBoxIconType::QuestionIcon)
            .withTitle ("Deactivate this machine?")
            .withMessage ("Releases one seat so you can activate on another machine. "
                          "Processing stops on this machine if you don't have an active trial.")
            .withButton ("Deactivate")
            .withButton ("Cancel")
            .withAssociatedComponent (this),
        [safe] (int result)
        {
            if (safe == nullptr || result != 1)
                return;
            if (safe->proc.isDeactivationBusy() || ! safe->isPaidLicenseActive())
                return;

            safe->repaint (licensedTagBounds().expanded (0, 4));
            safe->proc.startDeactivation (
                [safe] (const LivestreamLevelerProcessor::DeactivationResult& r)
                {
                    if (safe == nullptr)
                        return;
                    if (! r.ok)
                    {
                        juce::AlertWindow::showAsync (
                            juce::MessageBoxOptions()
                                .withIconType (juce::MessageBoxIconType::WarningIcon)
                                .withTitle ("Couldn't deactivate")
                                .withMessage (r.errorMessage.isNotEmpty()
                                                  ? r.errorMessage
                                                  : "Try again or email michael@producedbymkc.com.")
                                .withButton ("OK")
                                .withAssociatedComponent (safe.getComponent()),
                            nullptr);
                        safe->repaint (licensedTagBounds().expanded (0, 4));
                        return;
                    }
                    safe->userInvokedActivation = false;
                    safe->activateFromStartTrial = false;
                    safe->syncOverlayState();
                    safe->repaint();
                });
        });
}

juce::String LivestreamLevelerEditor::getTooltip()
{
    // Painted markers aren't child components, so JUCE asks the editor.
    // Only the FLOOR label answers — empty everywhere else so the
    // window chrome doesn't grow a tooltip.
    const auto pos = getMouseXYRelative().toFloat();
    if (gutterHandleAt (pos, lufsToY (currentTargetLufs), lufsToY (currentFloorLufs))
        == GutterHandle::Floor)
        return juce::String (juce::CharPointer_UTF8 (
            "Floor — the shaded band is where the leveler stops chasing, "
            "so room noise and dead air don't get boosted up to the "
            "target. Drag the line to move it. It brightens while it's "
            "holding."));
    return {};
}

void LivestreamLevelerEditor::mouseMove (const juce::MouseEvent& e)
{
    // Paid license tag stays clickable even when show-mode is locked —
    // deactivate is confirm-gated and rare. Marker/INTEGRATED stay locked.
    if (isPaidLicenseActive()
        && ! proc.isDeactivationBusy()
        && licensedTagBounds().toFloat().contains (e.position))
    {
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        return;
    }

    // While locked the markers aren't draggable, so don't hint that they are.
    if (showModeLocked)
    {
        setMouseCursor (juce::MouseCursor::NormalCursor);
        return;
    }

    if (gutterHandleAt (e.position, lufsToY (currentTargetLufs), lufsToY (currentFloorLufs))
        != GutterHandle::None)
        setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
    else if (integratedHalfBounds().contains (e.position)
             || ceilingHitBounds.toFloat().contains (e.position))
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    else
        setMouseCursor (juce::MouseCursor::NormalCursor);
}

void LivestreamLevelerEditor::mouseDown (const juce::MouseEvent& e)
{
    // Deactivate is available while locked (confirm dialog is the gate).
    if (isPaidLicenseActive()
        && ! proc.isDeactivationBusy()
        && licensedTagBounds().contains (e.getPosition()))
    {
        confirmAndDeactivate();
        return;
    }

    if (showModeLocked) return;

    // JUCE delivers a separate mouseDown per MouseInputSource: a second
    // finger (touchscreen) or pen landing mid-drag would begin a second
    // change gesture, and the single mouseUp then leaves one gesture
    // permanently open — hosts treat that as automation-write stuck on.
    // One drag at a time.
    if (activeDrag != Drag::None) return;

    // Click the INTEGRATED hero half to restart its measurement —
    // gated by the show-mode lock above: losing the stream's
    // integrated number mid-show is exactly the kind of bump the
    // lock exists to prevent.
    if (integratedHalfBounds().contains (e.position))
    {
        setFloorSelected (false);
        setTargetSelected (false);
        proc.resetIntegratedLoudness();
        return;
    }

    if (ceilingHitBounds.contains (e.getPosition()))
    {
        setFloorSelected (false);
        setTargetSelected (false);
        showCeilingMenu();
        return;
    }

    const float ty = lufsToY (currentTargetLufs);
    const float fy = lufsToY (currentFloorLufs);

    switch (gutterHandleAt (e.position, ty, fy))
    {
        case GutterHandle::Target:
            setTargetSelected (true);
            grabKeyboardFocus();
            if (auto* param = proc.apvts.getParameter ("target"))
            {
                activeDrag  = Drag::Target;
                dragOffsetY = e.position.y - ty;
                param->beginChangeGesture();
            }
            break;

        case GutterHandle::Floor:
            setFloorSelected (true);
            grabKeyboardFocus();
            if (auto* param = proc.apvts.getParameter ("floor"))
            {
                activeDrag  = Drag::Floor;
                dragOffsetY = e.position.y - fy;
                param->beginChangeGesture();
            }
            break;

        case GutterHandle::None:
            setFloorSelected (false);
            setTargetSelected (false);
            break;
    }
}

void LivestreamLevelerEditor::mouseDrag (const juce::MouseEvent& e)
{
    const char* id = nullptr;
    if (activeDrag == Drag::Target)      id = "target";
    else if (activeDrag == Drag::Floor)  id = "floor";
    else return;

    const float adjustedY = e.position.y - dragOffsetY;
    const float lufs = yToLufs (adjustedY);

    auto* param = proc.apvts.getParameter (id);
    if (param == nullptr)
        return;

    const auto& range = param->getNormalisableRange();
    float clamped = juce::jlimit (range.start, range.end, lufs);
    if (activeDrag == Drag::Floor)
        clamped = range.snapToLegalValue (clamped);
    param->setValueNotifyingHost (range.convertTo0to1 (clamped));
}

void LivestreamLevelerEditor::mouseUp (const juce::MouseEvent&)
{
    endMarkerGesture();
}

void LivestreamLevelerEditor::endMarkerGesture()
{
    const char* id = nullptr;
    if (activeDrag == Drag::Target)      id = "target";
    else if (activeDrag == Drag::Floor)  id = "floor";

    if (id != nullptr)
        if (auto* param = proc.apvts.getParameter (id))
            param->endChangeGesture();

    activeDrag = Drag::None;
}

void LivestreamLevelerEditor::setFloorSelected (bool selected)
{
    if (selected)
        targetSelected = false;
    if (floorSelected == selected && ! selected)
        return;
    floorSelected = selected;
    lastPaintedMeters.valid = false;
    meterPanel.repaint();
}

void LivestreamLevelerEditor::setTargetSelected (bool selected)
{
    if (selected)
        floorSelected = false;
    if (targetSelected == selected && ! selected)
        return;
    targetSelected = selected;
    lastPaintedMeters.valid = false;
    meterPanel.repaint();
}

void LivestreamLevelerEditor::nudgeMarkerByDb (const char* paramId, int deltaDb, Drag drag)
{
    auto* param = proc.apvts.getParameter (paramId);
    if (param == nullptr)
        return;

    const auto& range = param->getNormalisableRange();
    const float current = param->convertFrom0to1 (param->getValue());
    const float next = range.snapToLegalValue (
        juce::jlimit (range.start, range.end, current + (float) deltaDb));
    if (std::abs (next - current) < 0.01f)
        return;

    const bool gesturing = (activeDrag == drag);
    if (! gesturing)
        param->beginChangeGesture();
    param->setValueNotifyingHost (range.convertTo0to1 (next));
    if (! gesturing)
        param->endChangeGesture();
}

void LivestreamLevelerEditor::nudgeFloorByDb (int deltaDb)
{
    nudgeMarkerByDb ("floor", deltaDb, Drag::Floor);
}

bool LivestreamLevelerEditor::keyPressed (const juce::KeyPress& key)
{
    if (showModeLocked || (! floorSelected && ! targetSelected))
        return false;

    if (key.isKeyCode (juce::KeyPress::escapeKey))
    {
        setFloorSelected (false);
        setTargetSelected (false);
        return true;
    }

    const int delta = key.isKeyCode (juce::KeyPress::upKey)   ?  1
                    : key.isKeyCode (juce::KeyPress::downKey) ? -1
                    : 0;
    if (delta == 0)
        return false;

    if (targetSelected)
        nudgeMarkerByDb ("target", delta, Drag::Target);
    else
        nudgeFloorByDb (delta);
    return true;
}

void LivestreamLevelerEditor::showPresetMenu()
{
    if (showModeLocked)
        return;

    constexpr int kFactoryBase = 1;
    constexpr int kUserBase    = 1000;
    constexpr int kSaveAs      = 2000;
    constexpr int kDeleteBase  = 3000;

    const auto userNames = proc.getUserPresetNames();
    const bool unmodified = ! presetModified;

    juce::PopupMenu menu;
    for (int i = 0; i < mkc::factoryPresetCount(); ++i)
        menu.addItem (kFactoryBase + i, mkc::factoryPresetName (i), true,
                      unmodified && currentPresetName == mkc::factoryPresetName (i));

    menu.addSeparator();
    if (userNames.isEmpty())
        menu.addItem (0, "No saved presets yet", false, false);
    else
        for (int i = 0; i < userNames.size(); ++i)
            menu.addItem (kUserBase + i, userNames[i], true,
                          unmodified && currentPresetName == userNames[i]);

    menu.addSeparator();
    menu.addItem (kSaveAs, "Save As New Preset...");

    juce::PopupMenu deleteMenu;
    for (int i = 0; i < userNames.size(); ++i)
        deleteMenu.addItem (kDeleteBase + i, userNames[i]);
    menu.addSubMenu ("Delete Preset", deleteMenu, ! userNames.isEmpty());

    juce::Component::SafePointer<LivestreamLevelerEditor> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options()
                            .withTargetComponent (&presetBar)
                            .withMinimumWidth (presetBar.getWidth()),
                        [safe, userNames] (int result)
                        {
                            if (safe == nullptr || result <= 0)
                                return;

                            if (result == kSaveAs)
                            {
                                safe->promptSaveUserPreset();
                                return;
                            }

                            if (result >= kDeleteBase)
                            {
                                const auto name = userNames[result - kDeleteBase];
                                juce::AlertWindow::showAsync (
                                    juce::MessageBoxOptions()
                                        .withIconType (juce::MessageBoxIconType::QuestionIcon)
                                        .withTitle ("Delete Preset?")
                                        .withMessage ("Delete \"" + name + "\"? This can't be undone.")
                                        .withButton ("Delete")
                                        .withButton ("Cancel")
                                        .withAssociatedComponent (safe.getComponent()),
                                    [safe, name] (int button)
                                    {
                                        if (button != 1 || safe == nullptr)
                                            return;
                                        if (safe->proc.deleteUserPreset (name)
                                            && safe->currentPresetName == name)
                                        {
                                            safe->currentPresetName.clear();
                                            safe->presetBar.setPresetText ({});
                                        }
                                    });
                                return;
                            }

                            if (result >= kUserBase)
                            {
                                const int index = result - kUserBase;
                                if (index >= userNames.size())
                                    return;
                                const auto name = userNames[index];
                                if (safe->proc.loadUserPreset (name))
                                {
                                    safe->selectPreset (name);
                                }
                                else
                                {
                                    juce::AlertWindow::showAsync (
                                        juce::MessageBoxOptions()
                                            .withIconType (juce::MessageBoxIconType::WarningIcon)
                                            .withTitle ("Couldn't Load Preset")
                                            .withMessage ("The preset \"" + name + "\" couldn't be loaded.")
                                            .withButton ("OK")
                                            .withAssociatedComponent (safe.getComponent()),
                                        nullptr);
                                }
                                return;
                            }

                            const int index = result - kFactoryBase;
                            if (index < 0 || index >= mkc::factoryPresetCount())
                                return;
                            mkc::applyFactoryPreset (safe->proc, index);
                            safe->selectPreset (mkc::factoryPresetName (index));
                        });
}

void LivestreamLevelerEditor::selectPreset (const juce::String& name)
{
    currentPresetName = name;
    presetSnapshot = captureParamSnapshot();
    presetModified = false;
    presetBar.setPresetText (name);
    presetBar.setModified (false);
}

void LivestreamLevelerEditor::promptSaveUserPreset()
{
    if (showModeLocked)
        return;

    auto* window = new juce::AlertWindow ("Save Preset", "Name this setup:",
                                           juce::MessageBoxIconType::NoIcon, this);
    // Prefill with an unused default ("New Preset", bumped while taken) — not
    // the current preset's name, so the field can't be saved over by accident.
    window->addTextEditor ("presetName", LivestreamLevelerProcessor::makeUniqueUserPresetName());
    if (auto* editor = window->getTextEditor ("presetName"))
        editor->selectAll();   // first keystroke replaces the suggested name
    window->addButton ("Save", 1, juce::KeyPress (juce::KeyPress::returnKey));
    window->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::Component::SafePointer<LivestreamLevelerEditor> safe (this);
    juce::Component::SafePointer<juce::AlertWindow> safeWindow (window);
    window->enterModalState (true, juce::ModalCallbackFunction::create (
        [safe, safeWindow] (int result)
        {
            if (safe == nullptr || safeWindow == nullptr || result != 1)
                return;

            const auto name = LivestreamLevelerProcessor::sanitizeUserPresetName (
                safeWindow->getTextEditorContents ("presetName"));
            if (name.isEmpty())
                return;

            auto saveNow = [safe] (const juce::String& presetName)
            {
                if (safe->proc.saveUserPreset (presetName))
                {
                    safe->selectPreset (presetName);
                }
                else
                {
                    juce::AlertWindow::showAsync (
                        juce::MessageBoxOptions()
                            .withIconType (juce::MessageBoxIconType::WarningIcon)
                            .withTitle ("Couldn't Save Preset")
                            .withMessage ("Couldn't write \"" + presetName
                                          + "\". Check disk space and permissions.")
                            .withButton ("OK")
                            .withAssociatedComponent (safe.getComponent()),
                        nullptr);
                }
            };

            if (safe->proc.getUserPresetNames().contains (name))
            {
                juce::AlertWindow::showAsync (
                    juce::MessageBoxOptions()
                        .withIconType (juce::MessageBoxIconType::QuestionIcon)
                        .withTitle ("Replace Preset?")
                        .withMessage ("A preset named \"" + name
                                      + "\" already exists. Replace it?")
                        .withButton ("Replace")
                        .withButton ("Cancel")
                        .withAssociatedComponent (safe.getComponent()),
                    [safe, name, saveNow] (int button)
                    {
                        if (button == 1 && safe != nullptr)
                            saveNow (name);
                    });
                return;
            }

            saveNow (name);
        }), true);
}

std::array<float, LivestreamLevelerEditor::kNumTrackedParams>
LivestreamLevelerEditor::captureParamSnapshot() const noexcept
{
    std::array<float, kNumTrackedParams> snap {};
    for (size_t i = 0; i < kNumTrackedParams; ++i)
        if (const auto* p = trackedParams[i])
            snap[i] = p->convertFrom0to1 (p->getValue());
    return snap;
}

void LivestreamLevelerEditor::updatePresetModified()
{
    const auto current = captureParamSnapshot();
    bool dirty = false;
    for (size_t i = 0; i < kNumTrackedParams; ++i)
    {
        if (std::abs (current[i] - presetSnapshot[i]) > 1.0e-4f)
        {
            dirty = true;
            break;
        }
    }
    if (dirty == presetModified)
        return;
    presetModified = dirty;
    presetBar.setModified (dirty);
}

void LivestreamLevelerEditor::showCeilingMenu()
{
    auto* peakChoice = truePeakParam;
    auto* modeChoice = limiterModeParam;
    if (peakChoice == nullptr)
        return;

    static constexpr int kMenuModeZeroLatency = 100;
    static constexpr int kMenuModeTruePeak    = 101;
    static constexpr int kMenuReloadNote      = 102;

    const int  activeMode     = proc.getActiveLimiterMode();
    const bool activeTruePeak = activeMode == 1;
    const int  loadedMode     = modeChoice != nullptr ? modeChoice->getIndex() : 1;
    const bool pending        = modeChoice != nullptr && loadedMode != activeMode;

    juce::PopupMenu menu;
    const int current = peakChoice->getIndex();
    for (int i = 0; i < mkc::TruePeakCeilings::count; ++i)
        menu.addItem (i + 1,
                      mkc::TruePeakCeilings::formattedDb (
                          mkc::TruePeakCeilings::dbFromIndex (i), activeTruePeak),
                      true, i == current);
    menu.addSeparator();
    menu.addItem (kMenuModeZeroLatency, "Limiter: Zero Latency (0 samples)", true, loadedMode == 0);
    menu.addItem (kMenuModeTruePeak,    "Limiter: True Peak (3.5 ms at 48 kHz)", true, loadedMode == 1);
    if (pending)
        menu.addItem (kMenuReloadNote, "Reload plugin or restart audio to apply", false, false);

    juce::Component::SafePointer<LivestreamLevelerEditor> safe (this);
    menu.showMenuAsync (
        juce::PopupMenu::Options().withTargetScreenArea (
            localAreaToGlobal (ceilingHitBounds)),
        [safe, peakChoice, modeChoice] (int result)
        {
            if (safe == nullptr || result <= 0)
                return;
            juce::AudioParameterChoice* target = nullptr;
            float value = 0.0f;
            if (result >= 1 && result <= mkc::TruePeakCeilings::count)
            {
                target = peakChoice;
                value  = (float) (result - 1);
            }
            else if (result == kMenuModeZeroLatency || result == kMenuModeTruePeak)
            {
                target = modeChoice;
                value  = result == kMenuModeTruePeak ? 1.0f : 0.0f;
            }
            if (target == nullptr)   // includes modeChoice == nullptr and the disabled note
                return;
            target->beginChangeGesture();
            target->setValueNotifyingHost (
                target->getNormalisableRange().convertTo0to1 (value));
            target->endChangeGesture();
        });
}

// ─────────────────────────────────────────────────────────────────────────────

void LivestreamLevelerEditor::timerCallback()
{
    if (! isShowing() && learnTicksLeft <= 0)
        return;

    // 30 Hz clock matching the ring-buffer push rate and Learn / knob-ring
    // calibrations directly.
    constexpr bool dataTick = true;

    // Standalone I/O lock — reflect a removed pinned device as the red overlay.
    // deviceLock is only constructed in the standalone build; null when hosted.
    if (deviceLock != nullptr)
    {
        const bool removed = deviceLock->isDeviceRemoved();
        if (removed != audioDeviceRemoved)
        {
            audioDeviceRemoved = removed;
            deviceRemovedOverlay.setVisible (removed);
            if (removed)
                deviceRemovedOverlay.toFront (false);
        }
    }

    // Real elapsed time for the display ballistics — robust against
    // timer jitter and hosts that throttle background editors.
    const double nowMs = juce::Time::getMillisecondCounterHiRes();
    const float  dt    = (lastTickMs > 0.0)
        ? juce::jlimit (0.001f, 0.1f, (float) ((nowMs - lastTickMs) * 0.001))
        : (1.0f / 30.0f);
    lastTickMs = nowMs;

    // Re-check beta expiration about once a minute (30 Hz).
    if (dataTick && ++betaCheckCounter >= 30 * 60)
    {
        betaCheckCounter = 0;
        proc.refreshBetaExpiration();
    }
    if (dataTick)
        syncOverlayState();

    // Modified-since-preset-load flag — full-state value compare at 10 Hz.
    if (++presetDirtyCount >= 3)
    {
        presetDirtyCount = 0;
        updatePresetModified();
    }

    // Repaint the trial badge when the displayed day count changes.
    // Cheap repaint — just the 14 px strip below the title.
    if (! proc.isLicensed() && proc.isTrialStarted() && ! proc.isDemoExpired())
    {
        const int newDays = mkc::trial::remainingWholeDays (proc.getDemoRemainingMs());
        if (newDays != lastTrialDaysShown)
        {
            lastTrialDaysShown = newDays;
            repaint (juce::Rectangle<int> (0, kHeaderH - 22, getWidth(), 22));
        }
    }

    const float l   = proc.getShortTermLufs();      // smooth — drives OUT half + AGC center
    const float li  = proc.getInputShortTermLufs(); // post-trim/pre-AGC — drives IN half
    const float pk  = proc.getOutputPeakDb();
    const float lvl = proc.getLevelerGrDb();
    const float vb  = proc.getDialogBiasDb();
    const float vba = proc.getDialogBiasAsymptoteDb();   // ungated/unsmoothed — Learn's aim, not the meter's
    const float cmp = proc.getVariGrDb();
    const float lim = proc.getLimiterGrDb();
    const float tg  = readCachedParamValue (targetParam, -14.0f, -32.0f,  -8.0f);
    const float gt  = readCachedParamValue (floorParam,  -40.0f, -60.0f, -20.0f);
    // Boost / cut zones on the LUFS meter mirror the AGC's actual reach.
    // The processor derives these from agcRange (×2.0 boost, ×2.4 cut);
    // re-derive them here with the same scaling so the visible zones
    // reflect whatever the (now under-the-hood) Range param holds —
    // 10 by default, possibly less in a legacy session. Cut stays signed
    // negative — the paint code uses (centerY − mc·pixPerDb) and
    // expects mc < 0 to walk downward.
    const float ar  = readCachedParamValue (agcRangeParam, 10.0f, 0.0f, 10.0f);
    const float mb  =  ar * 2.0f;
    const float mc  = -ar * 2.4f;
    // Voice Offset matches processBlock.
    const float dbk = readCachedParamValue (voiceBiasParam, 7.0f, 0.0f, 10.0f);
    float tp = mkc::TruePeakCeilings::dbFromIndex (mkc::TruePeakCeilings::defaultIndex);
    if (truePeakParam != nullptr)
        tp = mkc::TruePeakCeilings::dbFromIndex (truePeakParam->getIndex());
    const bool tpMode = proc.getActiveLimiterMode() == 1;
    // Gate closed = wash on. Sample the flag, not a per-tick duty: a
    // silent stretch still has the gate closed, but the host may not
    // deliver a block between 30 Hz UI ticks, and a 0/1 duty then
    // paints a barcode through dead air.
    const float gateDuty = proc.isGateActive() ? 1.0f : 0.0f;
    const float il  = proc.getIntegratedLufs();
    const int   ils = proc.getIntegratedSeconds();

    // ── Learn tick ────────────────────────────────────────────────────────
    // Accumulate the listen window, keep the pill's countdown honest,
    // and bail if the operator moves the trim knob themselves — their
    // gesture wins over the measurement.
    if (dataTick && learnTicksLeft > 0)
    {
        const float trimNow = readCachedParamValue (inTrimParam, 0.0f, -24.0f, 24.0f);
        if (std::abs (trimNow - learnStartTrim) > 0.05f)
        {
            abortLearn ("Learn");
        }
        else
        {
            if (li > -70.0f)   // mirror the integrated meter's absolute gate
            {
                learnInputLufsSum += (double) li;
                // Aim at the bias ASYMPTOTE, not the live bias: the live
                // value trails speech onset by the 2.5 s section latch plus
                // the ~1.3 s attack, so a spoken window averaged against it
                // calibrates most of the way to TRGT. The asymptote follows
                // voice confidence instantly; the 10 s mean supplies the
                // temporal robustness the section latch provides live.
                learnEffTargetSum   += (double) (tg - vba);
                ++learnValidTicks;
            }

            const int secsLeft = (learnTicksLeft + 29) / 30;
            const auto txt = "Learn " + juce::String (secsLeft) + "s";
            if (learnButton.getButtonText() != txt)
                learnButton.setButtonText (txt);

            if (--learnTicksLeft == 0)
                finishLearn();
        }
    }
    else if (dataTick && learnFlashTicks > 0)
    {
        if (--learnFlashTicks == 0)
            learnButton.setButtonText ("Learn");
    }

    // Peak-hold ballistics: instant attack, 1.5 s hold, 12 dB/s decay.
    // dt-based so the maths hold at the 60 Hz display clock.
    if (pk >= peakHoldDb)
    {
        peakHoldDb = pk;
        peakHoldTimer = 0.0f;
    }
    else
    {
        peakHoldTimer += dt;
        if (peakHoldTimer > 1.5f)
            peakHoldDb = juce::jmax (-24.0f, peakHoldDb - 12.0f * dt);
    }

    // RMS smoother — display ballistics only. Not a true RMS, just a slow
    // follow of (peak - 3) so the peak meter shows a stable underbar.
    // 0.4 s time constant ≡ the old per-tick 0.08 alpha at 30 Hz.
    rmsSmoothDb += (pk - 3.0f - rmsSmoothDb) * (1.0f - std::exp (-dt / 0.4f));

    // Gain histories — push the latest AGC / comp / limiter values into
    // the shared ring buffers on the 30 Hz data tick. grHistoryIdx
    // points at the oldest sample (next slot to overwrite), so reading
    // [idx, idx+1, ..., idx+N-1] mod N walks chronologically from
    // oldest to newest. Drives the Gain Activity lanes in paint().
    if (dataTick)
    {
        grHistory[(size_t) grHistoryIdx]        = lvl;
        compHistory[(size_t) grHistoryIdx]      = std::max (cmp, 0.0f);
        limHistory[(size_t) grHistoryIdx]       = std::max (lim, 0.0f);
        floorGateHistory[(size_t) grHistoryIdx] = gateDuty;
        floorHangHistory[(size_t) grHistoryIdx] = 0.0f;
        grHistoryIdx = (grHistoryIdx + 1) % kGrHistorySize;
    }

    // Input Trim meter — mirrors the LUFS bar's TRGT and DBIAS lines onto
    // the knob's inner ring. Fill position is IN LUFS minus TRGT
    // (post-trim, pre-AGC), so dialling Input Trim swings the fill
    // directly through the coral TRGT zone (music landing) and the sage
    // DBIAS zone (dialog landing). No extra smoothing — the input meter
    // already feeds us a 3 s short-term value. Property writes and
    // their slider repaints run on the data tick — the ring is a
    // slow-moving soundcheck aid, not part of the 60 Hz loop.
    if (dataTick)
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

        // DBIAS is knob state, not audio — push whenever the knob
        // moves so the sage zone tracks even during silence.
        // The cache is updated here rather than with the other polled
        // values at the end of the tick: those run at 60 Hz while this
        // write is gated to the 30 Hz data tick, so caching there let a
        // change landing on a non-data tick be swallowed before
        // the ring ever saw it.
        if (std::abs (dbk - currentDialogBiasLu) > 0.01f)
        {
            currentDialogBiasLu = dbk;
            inTrimKnob.getProperties().set ("trimDbiasLu", dbk);
            inTrimKnob.repaint();
        }
    }

    // Dialog Bias inner-disc — magnitude meter showing the live bias
    // amount being applied, in absolute LU on the knob's 0..10 scale.
    // Sage colour (matches the knob's theme). Inner ring's max length
    // tracks the outer arc: at full engagement (live bias hits the
    // knob's setting) the inner ring meets the outer arc's endpoint.
    // The visible gap between inner and outer = headroom the bias has
    // before it pegs at the knob's authority. Data tick, like the
    // trim ring.
    if (dataTick)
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

    // Target LUFS inner ring — small version of the main LUFS bar
    // mapped to the knob's inner disc. Tan fill from bottom of the
    // arc up to current LUFS, coral tick at the user's target setting,
    // teal tick at the DBIAS line (target − Dialog Bias). Gives an
    // at-a-glance read of where the program currently sits relative to
    // both anchors without scanning the meters column. Data tick,
    // like the other knob rings.
    if (dataTick)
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

    // ── Display ballistics + readout throttle (every tick, 60 Hz) ────────
    // The bars read short EMAs over the polled values so motion is
    // continuous between data ticks; the raw values keep feeding the
    // ring buffers and the lanes' in-flight point. Limiter is
    // asymmetric — near-instant attack so a brickwall hit lands at
    // full height, slower release so the decay reads instead of
    // strobing.
    dispLvlGr  += (lvl - dispLvlGr)  * (1.0f - std::exp (-dt / 0.10f));
    dispBiasDb += (vb  - dispBiasDb) * (1.0f - std::exp (-dt / 0.10f));
    dispLimGr  += (lim - dispLimGr)
                * (1.0f - std::exp (-dt / (lim > dispLimGr ? 0.015f : 0.18f)));

    // SPEECH marker fade — ~150 ms ramp instead of the old hard pop at
    // the 0.5 LU threshold.
    {
        const float target = (vb > 0.5f) ? 1.0f : 0.0f;
        speechFadeNorm += (target - speechFadeNorm) * (1.0f - std::exp (-dt / 0.15f));
    }

    // Column numerals sample every 4th tick (7.5 Hz @ 30 Hz) so the digits
    // don't strobe at the paint rate. The bars stay at full rate.
    readoutDivider = (readoutDivider + 1) & 3;
    if (readoutDivider == 0)
    {
        readoutAgcDb  = -dispLvlGr;
        readoutBiasDb = dispBiasDb;
        readoutLimGr  = dispLimGr;
        readoutPeakDb = peakHoldDb;
    }

    currentLufs            = l;
    currentInputLufs       = li;
    currentPeakDb          = pk;
    currentLvlGr           = lvl;
    currentBiasDb          = vb;
    currentCompGr          = cmp;
    currentLimGr           = lim;
    currentTargetLufs      = tg;
    currentFloorLufs       = gt;
    currentAgcBoostLimitDb = mb;
    currentAgcCutLimitDb   = mc;
    currentTruePeakDb      = tp;
    currentTruePeakMode    = tpMode;
    currentIntegratedLufs  = il;
    currentIntegratedSecs  = ils;
    updateCeilingHitBounds (tp, tpMode);

    // ~150 ms one-pole at the 30 Hz clock.
    {
        const float activityTarget = juce::jlimit (0.0f, 1.0f, gateDuty);
        currentFloorActivity += 0.2f * (activityTarget - currentFloorActivity);
    }

    // ── Idle-gated repaints for MeterPanel and GainActivityPanel ──────────
    {
        auto lufsDiffer = [] (float a, float b) noexcept
        {
            if (a <= -90.0f && b <= -90.0f) return false;
            return std::abs (a - b) > 0.02f;
        };
        auto peakBarDiffer = [] (float a, float b) noexcept
        {
            const float ca = juce::jmax (kPeakBottom, a);
            const float cb = juce::jmax (kPeakBottom, b);
            return std::abs (ca - cb) > 0.02f;
        };

        const auto& prev = lastPaintedMeters;
        const bool barsOrReadoutsChanged = ! prev.valid
            || lufsDiffer (currentLufs,           prev.lufs)
            || lufsDiffer (currentInputLufs,      prev.inputLufs)
            || lufsDiffer (currentIntegratedLufs, prev.integratedLufs)
            || peakBarDiffer (currentPeakDb,      prev.peakDb)
            || peakBarDiffer (rmsSmoothDb,        prev.rmsSmoothDb)
            || peakBarDiffer (peakHoldDb,         prev.peakHoldDb)
            || std::abs (dispLvlGr            - prev.dispLvlGr)      > 0.015f
            || std::abs (dispBiasDb           - prev.dispBiasDb)     > 0.015f
            || std::abs (dispLimGr            - prev.dispLimGr)      > 0.015f
            || std::abs (speechFadeNorm       - prev.speechFadeNorm) > 0.003f
            || std::abs (currentFloorActivity - prev.floorActivity)  > 0.003f
            || std::abs (readoutAgcDb         - prev.readoutAgcDb)   > 0.02f
            || std::abs (readoutBiasDb        - prev.readoutBiasDb)  > 0.02f
            || std::abs (readoutLimGr         - prev.readoutLimGr)   > 0.02f
            || std::abs (readoutPeakDb        - prev.readoutPeakDb)  > 0.02f
            || std::abs (currentTargetLufs    - prev.targetLufs)     > 0.01f
            || std::abs (currentFloorLufs     - prev.floorLufs)      > 0.01f
            || std::abs (currentAgcBoostLimitDb - prev.boostLimitDb) > 0.01f
            || std::abs (currentAgcCutLimitDb   - prev.cutLimitDb)   > 0.01f
            || std::abs (currentTruePeakDb      - prev.truePeakDb)   > 0.01f
            || currentTruePeakMode != prev.truePeakMode
            || floorSelected  != prev.floorSel
            || targetSelected != prev.targetSel;

        const bool clockChanged = ! prev.valid || currentIntegratedSecs != prev.integratedSecs;

        if (barsOrReadoutsChanged)
        {
            lastPaintedMeters.valid          = true;
            lastPaintedMeters.lufs           = currentLufs;
            lastPaintedMeters.inputLufs      = currentInputLufs;
            lastPaintedMeters.peakDb         = currentPeakDb;
            lastPaintedMeters.rmsSmoothDb    = rmsSmoothDb;
            lastPaintedMeters.peakHoldDb     = peakHoldDb;
            lastPaintedMeters.dispLvlGr      = dispLvlGr;
            lastPaintedMeters.dispBiasDb     = dispBiasDb;
            lastPaintedMeters.dispLimGr      = dispLimGr;
            lastPaintedMeters.speechFadeNorm = speechFadeNorm;
            lastPaintedMeters.floorActivity  = currentFloorActivity;
            lastPaintedMeters.readoutAgcDb   = readoutAgcDb;
            lastPaintedMeters.readoutBiasDb  = readoutBiasDb;
            lastPaintedMeters.readoutLimGr   = readoutLimGr;
            lastPaintedMeters.readoutPeakDb  = readoutPeakDb;
            lastPaintedMeters.targetLufs     = currentTargetLufs;
            lastPaintedMeters.floorLufs      = currentFloorLufs;
            lastPaintedMeters.boostLimitDb   = currentAgcBoostLimitDb;
            lastPaintedMeters.cutLimitDb     = currentAgcCutLimitDb;
            lastPaintedMeters.truePeakDb     = currentTruePeakDb;
            lastPaintedMeters.truePeakMode   = currentTruePeakMode;
            lastPaintedMeters.integratedLufs = currentIntegratedLufs;
            lastPaintedMeters.integratedSecs = currentIntegratedSecs;
            lastPaintedMeters.floorSel       = floorSelected;
            lastPaintedMeters.targetSel      = targetSelected;

            meterPanel.repaint();
        }
        else if (clockChanged)
        {
            // Only the 1 Hz elapsed clock ticked — update ONLY integratedSecs
            // so slow sub-threshold drift on integratedLufs or other meters
            // continues accumulating against its last actually-painted value.
            lastPaintedMeters.integratedSecs = currentIntegratedSecs;

            const auto rightHalf = integratedHalfBounds();
            const juce::Rectangle<int> clockEditorRect ((int) rightHalf.getX() + 10,
                                                        (int) rightHalf.getBottom() - 20,
                                                        (int) rightHalf.getWidth() - 20, 16);
            meterPanel.repaint (clockEditorRect.translated (-kMeterPanelX, -kMeterPanelY));
        }
    }

    {
        const float liveComp = std::max (currentCompGr, 0.0f);
        const float liveLim  = std::max (currentLimGr,  0.0f);
        const bool  liveWash = currentFloorActivity >= 0.5f;

        bool historyFlat = true;
        for (int i = 0; i < kGrHistorySize; ++i)
        {
            if (std::abs (grHistory[(size_t) i]   - currentLvlGr) > 0.002f
             || std::abs (compHistory[(size_t) i] - liveComp)     > 0.002f
             || std::abs (limHistory[(size_t) i]  - liveLim)      > 0.002f
             || (floorGateHistory[(size_t) i] >= 0.5f) != liveWash)
            {
                historyFlat = false;
                break;
            }
        }

        const bool ceilingChanged = std::abs (currentTruePeakDb - lastPaintedActivityCeilingDb) > 1.0e-4f;
        const bool ceilingModeChanged = currentTruePeakMode != lastPaintedActivityMode;
        if (! historyFlat || ceilingChanged || ceilingModeChanged || ! gainActivitySettledPainted)
        {
            gainActivityPanel.repaint();
            lastPaintedActivityCeilingDb = currentTruePeakDb;
            lastPaintedActivityMode      = currentTruePeakMode;
            gainActivitySettledPainted   = historyFlat;
        }
    }
}
