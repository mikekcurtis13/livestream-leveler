#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

// Full-window overlay for the gated states the plugin can land in:
//   - StartTrial: unlicensed, trial never started — ask to begin the
//     14-day clock, or jump to Activate with a purchase key.
//   - Activate: paste a license key (tester key in beta builds,
//     purchase key in paid builds).
//   - Expired: time-bombed beta, audio is in passthrough (beta builds only).
// This component sits on top of the editor and intercepts mouse/keyboard
// so the user can't fiddle with the controls behind it. The chain under-
// neath is bypassed except during a dismissable (user-invoked) Activate,
// where the trial is still running.
class BetaOverlay final : public juce::Component
{
public:
    enum class Mode { Hidden, StartTrial, Activate, Expired };

    BetaOverlay();
    ~BetaOverlay() override = default;

    void setMode (Mode);
    Mode getMode() const noexcept { return mode; }

    // In Mode::Activate, controls whether a "Cancel" button is offered
    // alongside Activate. True when the user manually invoked the
    // overlay from the trial badge (so they can back out and keep
    // auditioning the plugin). False when the trial has expired and the
    // overlay is mandatory. Also used when Activate was reached from
    // StartTrial via "I have a license key" — Cancel returns to StartTrial.
    void setDismissable (bool b);

    // In Mode::Activate (when mandatory / not dismissable), switches the
    // copy and accent to explain that the 14-day trial has ended and offers
    // a "Buy a license" link alongside Activate.
    void setTrialExpired (bool b);

    void setExpirationDateText (const juce::String& dateStr);  // body line on Expired

    // Busy state for the async activation round-trip: disables the
    // input + submit button and shows a progress line so the operator
    // knows the request is in flight (and can't double-submit).
    void setBusy (bool b);

    // Flash an error from the activation completion (bad key, network
    // down, server-side rejection). Clears the busy state implicitly.
    void showError (const juce::String& msg);

    // Fire-and-forget: the editor kicks off async activation and later
    // calls setBusy(false) + showError()/hides the overlay from the
    // completion callback. Never blocks the message thread.
    std::function<void (const juce::String&)> onActivate;

    // Fires when the user clicks "Start 14-day trial" in StartTrial mode.
    std::function<void()> onStartTrial;

    // Fires when the user clicks "I have a license key" in StartTrial mode.
    // Editor flips to Activate (dismissable back to StartTrial).
    std::function<void()> onHaveLicenseKey;

    // Fires when the user clicks Cancel during a dismissable Activate.
    // Editor handles the rest (clear invoked state, hide overlay, or
    // return to StartTrial).
    std::function<void()> onCancel;

    void paint (juce::Graphics&) override;
    void resized() override;

    // Block clicks from reaching components behind us while the overlay
    // is up. JUCE Component::hitTest defaults to true everywhere.
    bool hitTest (int, int) override { return mode != Mode::Hidden; }

private:
    Mode mode { Mode::Hidden };
    juce::String expirationText;

    juce::TextEditor   keyInput;
    juce::TextButton   submitBtn    { "Activate" };
    juce::TextButton   cancelBtn    { "Cancel" };
    juce::TextButton   buyBtn       { "Buy a license" };
    juce::TextButton   startTrialBtn { "Start 14-day trial" };
    juce::TextButton   haveKeyBtn   { "I have a license key" };
    juce::Label        errorLabel;
    bool               dismissable  { false };
    bool               trialExpired { false };
    bool               busy         { false };

    void submit();
    void updateChildVisibility();
    juce::Rectangle<int> cardBounds() const;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BetaOverlay)
};
