#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>

#include "BetaOverlay.h"
#include "EqModePill.h"
#include "PluginProcessor.h"
#include "PresetBar.h"
#include "PresetManager.h"
#include "VariModePill.h"
#include "VocalRiderPill.h"

class LivestreamLevelerEditor final : public juce::AudioProcessorEditor,
                                   private juce::Timer
{
public:
    explicit LivestreamLevelerEditor (LivestreamLevelerProcessor&);
    ~LivestreamLevelerEditor() override;

    void paint   (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp   (const juce::MouseEvent&) override;

private:
    void timerCallback() override;

    LivestreamLevelerProcessor& proc;
    std::unique_ptr<juce::LookAndFeel> brandLnF;
    juce::Image logoImage;

    juce::Slider inTrimKnob, targetKnob, rangeKnob, glueKnob;
    juce::Slider dialogBiasKnob, speedKnob, depthKnob, gateKnob, ceilingKnob;
    juce::Slider variSatKnob;
    juce::Label  inTrimLbl,  targetLbl,  rangeLbl, glueLbl;
    juce::Label  dialogBiasLbl, speedLbl, depthLbl, gateLbl, ceilingLbl;
    juce::Label  variSatLbl;

    // Master EQ drawer — low shelf · parametric mid · high shelf. Each
    // band is a ±6 dB gain knob (tan, the active tonal control) plus a
    // 4-position frequency selector (sage, a setpoint/landmark). Lives in
    // a collapsible drawer below the main panel; see applyEqExpanded().
    juce::Slider eqLowGainKnob,  eqMidGainKnob,  eqHighGainKnob;
    juce::Slider eqLowFreqKnob,  eqMidFreqKnob,  eqHighFreqKnob;
    juce::Label  eqLowLbl,       eqMidLbl,       eqHighLbl;
    // Band mode pills, between each band's gain + freq knobs. Low/High =
    // shelf↔peak; Mid = wide↔narrow Q. Styled like the AUTO / VOX pills.
    EqModePill eqLowModeBtn, eqHighModeBtn, eqMidQBtn;
    juce::ToggleButton bypassButton { "Bypass" };

    // Hover tooltips for every knob and header pill. JUCE pulls tooltip
    // text from each control's SettableTooltipClient interface; the
    // TooltipWindow is the single popup that paints them. Owning it on
    // the editor keeps tooltips scoped to this plugin window so they
    // don't leak across DAWs that host multiple plugin editors at once.
    juce::TooltipWindow tooltipWindow { this, 600 };

    // Show-mode lock — pill in the header that disables knob/button
    // interaction while engaged so a tester or operator can't bump a
    // setting mid-show. Editor-local state, not an APVTS parameter:
    // it's a UI affordance (intercept mouse, dim controls) rather than
    // a DSP parameter, and we don't want host-automation lanes for the
    // lock itself. Resets on editor reopen — start each session
    // unlocked, re-engage when the show goes live.
    juce::ToggleButton showModeButton { "Lock" };
    bool               showModeLocked { false };

    // One-knob mode — UI affordance + APVTS-backed param. When ON
    // (default for new instances), the editor hides every knob except
    // Input Trim and enlarges the AGC GR sparkline into the freed
    // area. Toggling OFF reveals all knobs (and the preset bar) for
    // tweaking. Toggling ON again prompts the user that all params
    // will reset to factory defaults, since one-knob mode promises
    // "default settings under the hood."
    juce::ToggleButton detailButton { "One Knob" };
    bool               currentOneKnobMode { true };   // cached for change detection
    void               applyOneKnobMode (bool oneKnob);
    void               promptEnterOneKnobMode();
    void               resetParamsToDefaults();

    // Preset selector. Custom bar component (rounded rect + arrow,
    // visually matched to the previous combobox) — click opens a
    // PopupMenu of factory presets, then user presets, then
    // Save As / Rename / Delete commands. The PresetManager owns
    // disk I/O and the factory list; the bar is pure UI.
    PresetBar                       presetBar;
    std::unique_ptr<mkc::PresetManager> presetMgr;
    juce::String                    lastPresetShown;   // gates the timerCallback refresh
    void                            showPresetMenu();
    void                            refreshPresetBar();
    void                            promptSaveAs();
    void                            promptRename();
    void                            promptDelete();

    // Vari Comp mode override — Auto / Dialog / Music. Click cycles
    // through the three states. Custom pill component lives inside the
    // Vari Comp knob's center disc.
    std::unique_ptr<VariModePill> variModeButton;
    int                           currentVariMode { -1 };

    // Vocal Rider toggle — pill under the Speed knob, styled as a
    // sibling of the Vari Mode (AUTO) pill: cream outline, well-
    // brightened fill, sage "VOX" text. Engaged state shows a sage
    // wash + brighter text. While engaged the processor swaps Speed's
    // attack/release for a fast vocal-rider pair and forces Vari Comp
    // into Dialog. The user's Speed knob value and Vari Mode setting
    // are untouched and snap back on toggle-off. APVTS-attached so
    // state persists with the project.
    std::unique_ptr<VocalRiderPill> vocalRiderButton;

    void applyShowModeLock();

    using SAttach = juce::AudioProcessorValueTreeState::SliderAttachment;
    using BAttach = juce::AudioProcessorValueTreeState::ButtonAttachment;
    std::unique_ptr<SAttach> inTrimAtt, targetAtt, rangeAtt, glueAtt;
    std::unique_ptr<SAttach> dialogBiasAtt, speedAtt, depthAtt, gateAtt, ceilingAtt;
    std::unique_ptr<SAttach> variSatAtt;
    std::unique_ptr<SAttach> eqLowGainAtt, eqMidGainAtt, eqHighGainAtt;
    std::unique_ptr<SAttach> eqLowFreqAtt, eqMidFreqAtt, eqHighFreqAtt;
    std::unique_ptr<BAttach> eqLowModeAtt, eqHighModeAtt, eqMidQAtt;
    std::unique_ptr<BAttach> bypassAtt;
    std::unique_ptr<BAttach> vocalRiderAtt;

    // Master EQ drawer state. Editor-local view toggle (like the Lock
    // pill, not an APVTS param) so it doesn't litter host automation
    // lanes — the band gains/frequencies themselves are real params and
    // persist. eqExpanded drives the window height + control visibility.
    // Collapsed by default; the tab shows a sage dot when any band is
    // non-flat so the user knows the EQ is doing something while closed.
    bool eqExpanded { false };
    void applyEqExpanded (bool expanded);
    void refreshEqVisibility();
    void updateWindowHeight();
    bool anyEqBandActive() const;

    // Gain-ring colour follows each band's mode (shelf/wide = sage,
    // peak/narrow = coral). Synced from the mode params in timerCallback;
    // -1 sentinels force the first apply. Mirrors the mode pill's text colour.
    void updateEqGainColours();
    int  currentEqLowMode  { -1 };
    int  currentEqHighMode { -1 };
    int  currentEqMidQ     { -1 };

    float currentLufs       {-100.0f};   // short-term (3 s) post-chain — drives OUT half of LUFS bar + AGC reference
    float currentLufsM      {-100.0f};   // momentary  (400 ms) — drives the M hero readout
    float currentInputLufs  {-100.0f};   // short-term (3 s) post-trim/pre-AGC — drives IN half of LUFS bar
    float currentPeakDb     {-100.0f};
    float currentLvlGr      {0.0f};
    float currentBiasDb     {0.0f};
    float currentLimGr      {0.0f};
    float currentTargetLufs {-16.0f};
    float currentGateLufs   {-55.0f};
    float currentMaxGain    {12.0f};
    float currentMaxCut     {-24.0f};
    float currentDialogBiasLu{7.0f};  // raw DBIAS knob value (LU offset target)
    bool  currentGateActive {false};

    // Vari Comp inner-disc GR meter state. The outer arc is static
    // brandTan; the inner disc fills bottom-up to show live gain
    // reduction, with colour lerping coral (music) → sage (dialog) on
    // currentBusCompMix. A Kotelnikov-style peak-hold trail rides above
    // the live fill — instant attack, 1 s hold, 6 dB/s decay — so the
    // user can see how hard the comp just hit even after the GR has
    // started releasing. All values cached to threshold-guard property
    // writes; sentinel initials force first-tick writes so the ring
    // renders even at idle.
    float currentBusCompMix      {-1.0f};
    float currentBusCompGrNorm   {-1.0f};
    float grPeakHoldNorm         {0.0f};
    float grPeakHoldTimer        {0.0f};
    float currentGrPeakHoldNorm  {-1.0f};

    // Range knob inner-disc state. Bidirectional — anchors at 12 o'clock
    // and fills CW (sage, boost) or CCW (coral, cut) based on the AGC's
    // signed GR, normalized against the AGC's absolute max authority on
    // each side (+15 dB boost / −24 dB cut at full Range). White ticks
    // scale with the Range knob to mark the user's current cap. Faint
    // "ghost" arcs underneath the solid fill show what the AGC *would
    // have* pulled if Pull were 10 — boostNorm/pullFrac per direction.
    // The visible gap between ghost and solid is the throttle Pull is
    // currently applying. Pull's own inner disc stays empty so the two
    // knobs don't duplicate information.
    float currentRangeBoostNorm {-1.0f};
    float currentRangeCutNorm   {-1.0f};
    float currentRangeTickPos   {-1.0f};
    float currentRangeGhostBoost {-1.0f};
    float currentRangeGhostCut   {-1.0f};

    // Dialog Bias knob inner-disc state. Magnitude meter, sage. Fill is
    // currentBias / userDialogBiasSetting (so full = your knob is fully
    // engaged right now).
    float currentDbiasNorm {-1.0f};

    // True Peak knob inner-disc state. Magnitude meter, coral. Fill is
    // currentLimiterGr / 12 dB.
    float currentLimGrNorm {-1.0f};

    // Gate knob inner-disc state. Boolean — sage filled circle on the
    // knob lights when the AGC is gated.
    bool currentGateDotActive {false};

    // Vari Sat knob inner-disc state. Radial gradient that scales with
    // the knob value (0..1 normalised). Disc dark at 0, glows coral
    // (music) → sage (dialog) at 10 — colour follows the same dbias
    // lerp Vari Comp uses, so the saturation glow flips alongside the
    // comp's GR colour when the system shifts between music and dialog.
    float currentVariSatGlowNorm {-1.0f};
    float currentVariSatGlowMix  {-1.0f};

    // Input Trim inner-ring meter — mirrors the LUFS bar's TRGT and
    // DBIAS lines onto the knob. Fill position is IN LUFS minus TRGT,
    // so the live arc walks through the coral TRGT zone when music
    // lands at target and through the sage DBIAS zone when dialog
    // drops in. Source value is already a 3 s short-term LUFS, so no
    // extra smoothing here. Update gated by AGC gate so silence doesn't
    // drag the fill toward TRGT and lie about the program. Sentinel
    // forces a first-tick property write.
    float currentTrimGrEmaDb { -999.0f };   // cached IN-LUFS delta from TRGT (LU)
    // Off-scale state for the Input Trim ring. 0 = normal (fill is on
    // the visible scale), 1 = LOW (delta < kLowThreshLu, sage "LOW"
    // pulses), 2 = HOT (delta > kHotThreshLu, coral "HOT" pulses).
    // Held with hysteresis: enters at the threshold, exits only after
    // 1 LU of headroom back inside the visible range, so the indicator
    // doesn't flutter at the boundary. During fade-out the value
    // sticks at its last non-zero state until the fade reaches 0, so
    // the LnF keeps the right colour while the alpha ramps down.
    int   currentTrimOffScale  { 0 };
    // Fade envelope 0..1 — fades in over ~450 ms when the off-scale
    // state turns on and out over ~300 ms when it clears. Drives a
    // forced-repaint each tick while non-zero so both the pulse and
    // the fade animate smoothly.
    float currentTrimFadeNorm  { 0.0f };

    // Speed knob inner-disc state. Live AGC motion: a fast EMA of
    // |d(GR)/dt|, mapped 0..1 and rendered as a coral radial gradient
    // (same pattern as the Vari Sat saturation glow). Brightens when
    // the AGC is making rapid corrections, dim when the gain is steady.
    // Sentinel out-of-range so the first valid update paints.
    float prevLvlGr               { 0.0f };
    float speedMotionEma          { 0.0f };
    float currentSpeedMotionNorm  { -1.0f };
    bool  currentSpeedMotionCutSide { true };  // true = cut/coral; false = boost/sage
    bool  currentSpeedDimOuter    { false };   // tracks vocalRider state for the dim-arc property

    // Pull knob inner-disc state. Live AGC depth: a medium-fast EMA of
    // |GR|, mapped 0..1 and rendered as a coral radial gradient. Speed
    // shows *rate* of motion; Pull shows *depth* of correction — both
    // light up when the AGC is active but they emphasise different
    // aspects (transient vs steady-state work). Sentinel out-of-range
    // so the first valid update paints.
    float pullActivityEma          { 0.0f };
    float currentPullActivityNorm  { -1.0f };
    bool  currentPullActivityCutSide { true };  // true = cut/coral; false = boost/sage

    // Target LUFS knob inner-ring state. Tan fill maps the LUFS scale
    // to the inner ring; coral tick at user's target; teal tick at
    // DBIAS line (target − Dialog Bias). Cached to threshold-guard
    // property writes. Initial sentinel values are far out-of-range
    // so the first timer tick always writes the properties — even at
    // silence with knobs at defaults — so the ring renders on first
    // open instead of waiting for a value change.
    float currentTargetRingLufs   {-999.0f};
    float currentTargetRingTarget {-999.0f};
    float currentTargetRingDbias  {-999.0f};

    // Peak meter ballistics (display-only, run in timerCallback at 30 Hz).
    float peakHoldDb     {-24.0f};
    float peakHoldTimer  {0.0f};
    float rmsSmoothDb    {-24.0f};

    // AGC gain-history sparkline buffer. 30 Hz timer × 240 samples = 8 s
    // of recent leveler GR (signed: positive = cut, negative = boost).
    // Lives above Speed/Gate in the L-shape's empty area; gives a quick
    // read on what the AGC has been doing without staring at the LUFS
    // meter. Ring buffer indexed by grHistoryIdx (oldest sample sits
    // there).
    static constexpr int kGrHistorySize = 240;
    std::array<float, kGrHistorySize> grHistory {};
    int grHistoryIdx {0};

    enum class Drag { None, Target, Gate };
    Drag  activeDrag {Drag::None};
    float dragOffsetY {0.0f};

    // Beta expiration check is rate-limited inside the 30Hz timer. Counter
    // ticks once per timerCallback; we re-check the wall clock once per
    // minute so the overlay can appear if a session crosses the deadline
    // without a DAW restart.
    int  betaCheckCounter  { 0 };

    // Last "remaining demo seconds" value we rendered. -1 sentinel so
    // the first valid tick always paints, then we only repaint when
    // the displayed MM:SS changes (once per second).
    int  lastDemoSecShown  { -1 };

    BetaOverlay         overlay;
    BetaOverlay::Mode   lastOverlayMode { BetaOverlay::Mode::Hidden };
    juce::String        lastTesterName;

    // True when the user manually opened the activation overlay during
    // the demo window (via the clickable DEMO badge). Forces the
    // overlay into Activate mode even before demo expiry. Reset on
    // Cancel or on successful activation.
    bool userInvokedActivation { false };

    // Cream "Activate" pill that lives on the right side of the AGC /
    // Gain Activity banner. Visible only when unlicensed + in-demo.
    // Click → flip userInvokedActivation true → overlay appears in
    // Activate mode with a Cancel affordance. Hidden / disabled in
    // every other licensing state. Custom paint matches the banner
    // title's font + kerning (cream fill, coral text), so the body is
    // defined in PluginEditor.cpp's anonymous namespace and owned via
    // unique_ptr here.
    std::unique_ptr<juce::Button> activatePillBtn;

    BetaOverlay::Mode resolveOverlayMode() const;
    void syncOverlayState();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LivestreamLevelerEditor)
};
