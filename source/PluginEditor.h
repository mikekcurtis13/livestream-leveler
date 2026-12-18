#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <cstdint>

#include "BetaOverlay.h"
#include "FactoryPresets.h"
#include "PluginProcessor.h"
#include "PresetBar.h"

class StandaloneDeviceLock;

class LivestreamLevelerEditor final : public juce::AudioProcessorEditor,
                                   public juce::SettableTooltipClient,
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
    bool keyPressed (const juce::KeyPress&) override;
    juce::String getTooltip() override;

private:
    void timerCallback() override;
    void showCeilingMenu();
    void showPresetMenu();
    // Selects name as current: clears the modified flag, resnapshots full
    // state, updates the bar. Shared by factory and user preset loads.
    void selectPreset (const juce::String& name);
    // Save As dialog → confirm-overwrite → saveUserPreset + selectPreset.
    void promptSaveUserPreset();
    void updatePresetModified();

    void ensureEditorChrome (float scale);
    void updateCeilingHitBounds (float truePeakDb, bool truePeakMode);

    LivestreamLevelerProcessor& proc;
    std::unique_ptr<juce::LookAndFeel> brandLnF;
    juce::Image logoImage;
    juce::Image editorChromeImage;
    float       editorChromeScale { 0.0f };

    // Live panels extracted as opaque, non-hit-testing child components so
    // meter/activity repaints don't coalesce across the knob panel or invoke
    // parent chrome redraws, while mouse/tooltip events still route directly
    // to LivestreamLevelerEditor in editor coordinates.
    struct MeterPanel final : juce::Component
    {
        explicit MeterPanel (LivestreamLevelerEditor& ownerIn);
        void paint (juce::Graphics&) override;

    private:
        void ensureChrome (float scale);
        LivestreamLevelerEditor& owner;
        juce::Image chromeImage;
        float       chromeScale { 0.0f };
    };

    struct GainActivityPanel final : juce::Component
    {
        explicit GainActivityPanel (LivestreamLevelerEditor& ownerIn);
        void paint (juce::Graphics&) override;

    private:
        void ensureChrome (float scale);
        void ensureCeilingPill (float scale, float truePeakDb, bool truePeakMode);
        LivestreamLevelerEditor& owner;
        juce::Image chromeImage;
        juce::Image laneHintsImage;
        float       chromeScale { 0.0f };
        juce::Image ceilingPillImage;
        float       ceilingPillScale { 0.0f };
        float       ceilingPillDb    { -999.0f };
        bool        ceilingPillMode  { false };
        juce::Rectangle<int> ceilingPillDrawBounds;
    };

    MeterPanel        meterPanel        { *this };
    GainActivityPanel gainActivityPanel { *this };

    // Standalone only: pins the operator's chosen audio I/O so a hot-plug
    // can't silently reroute the leveler onto the system default device.
    // Null in plugin builds — there is no standalone holder when hosted.
    std::unique_ptr<StandaloneDeviceLock> deviceLock;
    // Mirrors deviceLock->isDeviceRemoved(), polled in timerCallback. Always
    // false in plugin builds.
    bool audioDeviceRemoved { false };

    // The red "device removed" cover. It is a real top-most child component (not
    // drawn in paint()) because JUCE paints child components AFTER the parent,
    // so a paint()-drawn fill sits BELOW the knobs/buttons and they bleed
    // through it. As a child brought toFront it covers everything.
    struct DeviceRemovedOverlay : juce::Component
    {
        void paint (juce::Graphics&) override;
    };
    DeviceRemovedOverlay deviceRemovedOverlay;

    //     v0.9: the visible surface is three knobs — Input Trim, Target
    // LUFS, Voice Bias — plus Floor on the meter and a clickable
    // Ceiling menu on the Gain Activity banner. Tuning knobs are not
    // host parameters.
    juce::Slider inTrimKnob, targetKnob, dialogBiasKnob;
    juce::Label  inTrimLbl,  targetLbl,  dialogBiasLbl;

    juce::ToggleButton bypassButton { "Bypass" };

    // Hover tooltips for every knob and header pill. JUCE pulls tooltip
    // text from each control's SettableTooltipClient interface; the
    // TooltipWindow is the single popup that paints them. Owning it on
    // the editor keeps tooltips scoped to this plugin window so they
    // don't leak across DAWs that host multiple plugin editors at once.
    // Subclassed to auto-dismiss after ~8 s of stationary hover so a
    // parked cursor on an unattended rack machine doesn't leave a tooltip
    // open indefinitely.
    struct AutoHideTooltipWindow final : juce::TooltipWindow
    {
        AutoHideTooltipWindow (juce::Component* parent, int delayMs)
            : juce::TooltipWindow (parent, delayMs) {}
        juce::String getTipFor (juce::Component&) override;

    private:
        juce::Point<float> anchorScreenPos {};
        juce::String       lastRawTip;
        juce::uint32       hoverStartMs { 0 };
        bool               timedOut     { false };
    };
    AutoHideTooltipWindow tooltipWindow { this, 600 };

    // Show Mode — pill in the header that disables knob/button interaction
    // while engaged so an operator can't bump a setting mid-show.
    // Editor-local state, not an APVTS parameter: it's a UI affordance
    // (intercept mouse, dim controls) rather than a DSP parameter, and
    // we don't want host-automation lanes for the lock itself. Resets
    // on editor reopen — start each session unlocked, re-engage when
    // the show goes live.
    juce::ToggleButton showModeButton { "Show Mode" };
    bool               showModeLocked { false };
    PresetBar          presetBar;
    juce::String       currentPresetName { "START HERE" };
    // Cached parameter pointers + 15-value snapshot taken when a preset was
    // selected; the 10 Hz timer compares current values against it without
    // allocating a full ValueTree copy on every check.
    static constexpr size_t kNumTrackedParams = 15;
    std::array<const juce::RangedAudioParameter*, kNumTrackedParams> trackedParams {};
    std::array<float, kNumTrackedParams> presetSnapshot {};
    const juce::RangedAudioParameter* inTrimParam    { nullptr };
    const juce::RangedAudioParameter* targetParam    { nullptr };
    const juce::RangedAudioParameter* floorParam     { nullptr };
    const juce::RangedAudioParameter* agcRangeParam  { nullptr };
    const juce::RangedAudioParameter* voiceBiasParam { nullptr };
    juce::AudioParameterChoice*       truePeakParam  { nullptr };
    juce::AudioParameterChoice*       limiterModeParam { nullptr };
    std::array<float, kNumTrackedParams> captureParamSnapshot() const noexcept;
    bool               presetModified { false };
    int                presetDirtyCount { 0 };
    void applyShowModeLock();

    // Learn — one-shot trim calibration, the "stop making the user do
    // expert work" move. Pill under the Input Trim knob: click, play a
    // medium chorus (not a sparse verse, not the peak bridge) for 10 seconds, and
    // trim is set so typical level in the window lands on the effective
    // target the AGC will settle at for that content (target − mean
    // bias asymptote — so a spoken soundcheck calibrates against the
    // VBIAS line and music against TRGT). Loud moments in the window,
    // and a bigger bridge after it, sit a couple dB over — that's intended.
    // Editor-local state machine driven by the timer's 30 Hz data
    // tick; the only DSP involvement is the meters it already polls. Cancels if the
    // operator moves the trim knob mid-listen (their gesture wins) or
    // if there was no usable signal in the window.
    juce::ToggleButton learnButton { "Learn" };
    int    learnTicksLeft      { 0 };     // >0 while listening
    int    learnFlashTicks     { 0 };     // >0 while showing a result flash
    float  learnStartTrim      { 0.0f };
    double learnInputLufsSum   { 0.0 };   // dB-domain mean of IN short-term LUFS
    double learnEffTargetSum   { 0.0 };   // dB-domain mean of (target − bias asymptote)
    int    learnValidTicks     { 0 };
    void   startLearn();
    void   abortLearn (const juce::String& flashText);
    void   finishLearn();

    using SAttach = juce::AudioProcessorValueTreeState::SliderAttachment;
    std::unique_ptr<SAttach> inTrimAtt, targetAtt, dialogBiasAtt;
    std::unique_ptr<juce::ButtonParameterAttachment> bypassAtt;

    float currentLufs       {-100.0f};   // short-term (3 s) post-chain — drives OUT half of LUFS bar + AGC reference
    float currentInputLufs  {-100.0f};   // short-term (3 s) post-trim/pre-AGC — drives IN half of LUFS bar
    float currentPeakDb     {-100.0f};
    float currentLvlGr      {0.0f};
    float currentBiasDb     {0.0f};
    float currentCompGr     {0.0f};
    float currentLimGr      {0.0f};
    float currentTargetLufs {-16.0f};
    float currentFloorLufs  {-40.0f};
    float currentIntegratedLufs {-100.0f};   // gated integrated since reset — left hero readout
    int   currentIntegratedSecs {-1};        // elapsed since reset; -1 sentinel forces first paint
    float currentAgcBoostLimitDb {12.0f};
    float currentAgcCutLimitDb   {-24.0f};
    // Last Voice Offset pushed to the Input Trim ring. Written only
    // alongside the property write, so it stays a record of what the
    // ring last saw.
    float currentDialogBiasLu{7.0f};
    float currentTruePeakDb  {-1.0f};  // limiter ceiling; click CEILING for the menu
    bool  currentTruePeakMode { false };   // active limiter mode: false = Zero Latency (dBFS), true = True Peak (dBTP)
    float cachedCeilingHitDb {-999.0f};
    bool  cachedCeilingMode  { false };
    juce::Rectangle<int> ceilingHitBounds;
    // 0..1 smoothed gate-closed duty for the FLOOR marker and the LUFS-bar
    // tint. Smoothed over ~150 ms because those two are condition
    // indicators, not time series — the raw per-tick fraction shimmers.
    float currentFloorActivity {0.0f};

    // Dialog Bias knob inner-disc state. Magnitude meter, sage. Fill is
    // currentBias / userDialogBiasSetting (so full = your knob is fully
    // engaged right now).
    float currentDbiasNorm {-1.0f};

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

    // Peak meter ballistics (display-only, dt-based in timerCallback).
    float peakHoldDb     {-24.0f};
    float peakHoldTimer  {0.0f};
    float rmsSmoothDb    {-24.0f};

    // Gain-history ring buffers. 240 samples pushed on the 30 Hz data
    // tick = 8 s of recent gain decomposed by stage:
    //   grHistory        — AGC gain, signed (positive = cut, negative = boost)
    //   compHistory      — Vari Comp GR (cut only)
    //   limHistory       — limiter GR (cut only)
    //   floorGateHistory — 1 while the gate was closed that tick, else 0
    //   floorHangHistory — unused (hang is DSP-only; painting it barcode'd speech)
    // All five share grHistoryIdx (pushed together each tick; the
    // index points at the oldest sample). They drive the Gain Activity
    // panel's two lanes: the leveling unit on top (AGC signed, with
    // comp GR banded under its cut curve and a solid sage wash while
    // the gate is closed), limiter alone below.
    static constexpr int kGrHistorySize = 240;
    std::array<float, kGrHistorySize> grHistory        {};
    std::array<float, kGrHistorySize> compHistory      {};
    std::array<float, kGrHistorySize> limHistory       {};
    std::array<float, kGrHistorySize> floorGateHistory {};
    std::array<float, kGrHistorySize> floorHangHistory {};
    int grHistoryIdx {0};

    // ── 30 Hz display + data clock ───────────────────────────────────
    // Runs at 30 Hz matching the meter data / history-buffer push rate
    // (halving CoreGraphics backing-store commits vs. 60 Hz). lastTickMs
    // provides real wall-clock dt for display ballistics.
    double lastTickMs { 0.0 };

    // Display ballistics — short EMAs over the polled values, display-
    // only, same idea as rmsSmoothDb. The meter bars read these; the
    // raw current* members keep feeding the history pushes and the
    // lanes' in-flight point. Limiter is asymmetric: near-instant
    // attack so a brickwall hit lands at full height, slower release
    // so the decay reads instead of strobing.
    float dispLvlGr   { 0.0f };   // AGC GR (pos = cut), ballistic
    float dispBiasDb  { 0.0f };   // engaged dialog bias, ballistic
    float dispLimGr   { 0.0f };   // limiter GR, ballistic

    // SPEECH marker fade (~150 ms) — replaces the hard pop at the
    // 0.5 LU threshold. Marker position rides dispBiasDb so the line
    // glides back to TRGT while it fades.
    float speechFadeNorm { 0.0f };

    // Column readouts sampled every 4th tick (7.5 Hz @ 30 Hz) so the
    // numerals don't strobe at the paint rate; the bars stay at full rate.
    // Divider starts at 3 so the first tick populates the snapshots.
    int   readoutDivider { 3 };
    float readoutAgcDb   { 0.0f };     // display sign: + = boost
    float readoutBiasDb  { 0.0f };
    float readoutLimGr   { 0.0f };
    float readoutPeakDb  { -24.0f };

    // Idle-repaint gating snapshots: skip MeterPanel / GainActivityPanel
    // repaints when audio is silent and display ballistics + ring buffers
    // have settled.
    struct PaintedMeterState
    {
        bool  valid          { false };
        float lufs           { -100.0f };
        float inputLufs      { -100.0f };
        float peakDb         { -100.0f };
        float rmsSmoothDb    { -24.0f };
        float peakHoldDb     { -24.0f };
        float dispLvlGr      { 0.0f };
        float dispBiasDb     { 0.0f };
        float dispLimGr      { 0.0f };
        float speechFadeNorm { 0.0f };
        float floorActivity  { 0.0f };
        float readoutAgcDb   { 0.0f };
        float readoutBiasDb  { 0.0f };
        float readoutLimGr   { 0.0f };
        float readoutPeakDb  { -24.0f };
        float targetLufs     { -16.0f };
        float floorLufs      { -40.0f };
        float boostLimitDb   { 12.0f };
        float cutLimitDb     { -24.0f };
        float truePeakDb     { -1.0f };
        bool  truePeakMode   { false };
        float integratedLufs { -100.0f };
        int   integratedSecs { -1 };
        bool  floorSel       { false };
        bool  targetSel      { false };
    };
    PaintedMeterState lastPaintedMeters;
    bool              gainActivitySettledPainted   { false };
    float             lastPaintedActivityCeilingDb { -999.0f };
    bool              lastPaintedActivityMode      { false };

    // TRGT / FLOOR marker drag on the LUFS bar. Both labels sit in the
    // gutter right of the bar. Click either to select it, then arrow
    // keys nudge 1 LU. Show Mode disables both.
    enum class Drag { None, Target, Floor };
    Drag  activeDrag {Drag::None};
    float dragOffsetY {0.0f};
    bool  floorSelected { false };
    bool  targetSelected { false };

    void endMarkerGesture();
    void nudgeMarkerByDb (const char* paramId, int deltaDb, Drag drag);
    void nudgeFloorByDb (int deltaDb);
    void setFloorSelected (bool selected);
    void setTargetSelected (bool selected);

    // Beta expiration check is rate-limited inside the 30Hz timer. Counter
    // ticks once per timerCallback; we re-check the wall clock once per
    // minute so the overlay can appear if a session crosses the deadline
    // without a DAW restart.
    int  betaCheckCounter  { 0 };

    // Last "remaining trial days" value we rendered. -1 sentinel so
    // the first valid tick always paints, then we only repaint when
    // the displayed day count changes.
    int  lastTrialDaysShown { -1 };

    BetaOverlay         overlay;
    BetaOverlay::Mode   lastOverlayMode { BetaOverlay::Mode::Hidden };
    juce::String        lastTesterName;

    // True when the user manually opened the activation overlay during
    // the trial window (via the Activate pill). Forces Activate mode
    // even before trial expiry. Reset on Cancel or on successful
    // activation.
    bool userInvokedActivation { false };

    // True when Activate was reached from StartTrial via "I have a
    // license key". Cancel returns to StartTrial instead of hiding.
    bool activateFromStartTrial { false };

    // Cream "Activate" pill centred over the Dialog Bias column in the
    // AGC banner. Visible only when unlicensed + trial running. Click →
    // flip userInvokedActivation true → overlay appears in Activate mode
    // with a Cancel affordance. Hidden / disabled in every other
    // licensing state. Custom paint matches the banner title's font +
    // kerning (cream fill, coral text), so the body is defined in
    // PluginEditor.cpp's anonymous namespace and owned via unique_ptr
    // here.
    std::unique_ptr<juce::Button> activatePillBtn;

    BetaOverlay::Mode resolveOverlayMode() const;
    void syncOverlayState();

    // Licensed header tag hit-test + deactivate confirm. Tag is painted in
    // paint(); click opens a confirm, then startDeactivation.
    static juce::Rectangle<int> licensedTagBounds();
    bool isPaidLicenseActive() const;
    void confirmAndDeactivate();

    // Lazy cache for the MKCL- key-prefix fallback in isPaidLicenseActive
    // (when seatCount < 0). Avoids loadFileAsString on every mouseMove.
    [[maybe_unused]] mutable bool paidKeyPrefixResolved { false };
    [[maybe_unused]] mutable bool paidKeyPrefixCached   { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LivestreamLevelerEditor)
};
