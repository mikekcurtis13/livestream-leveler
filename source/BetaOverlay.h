#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

// Full-window overlay for two states the plugin can land in:
//   - Activate: pre-license, asks the tester for their key.
//   - Expired: time-bombed beta, audio is in passthrough.
// In either state the chain underneath is bypassed; this component sits on
// top of the editor and intercepts mouse/keyboard so the user can't fiddle
// with the controls behind it.
class BetaOverlay final : public juce::Component
{
public:
    enum class Mode { Hidden, Activate, Expired };

    BetaOverlay();
    ~BetaOverlay() override = default;

    void setMode (Mode);
    Mode getMode() const noexcept { return mode; }

    // In Mode::Activate, controls whether a "Cancel" button is offered
    // alongside Activate. True when the user manually invoked the
    // overlay from the demo badge (so they can back out and keep
    // auditioning the plugin). False when the demo has expired and the
    // overlay is mandatory.
    void setDismissable (bool b);

    void setTesterName (const juce::String& name);             // welcome line on Activate's success state (unused at present)
    void setExpirationDateText (const juce::String& dateStr);  // body line on Expired

    // Override the default error text shown when onActivate returns
    // false. Carries the specific server-side reason (network down,
    // bad key, etc.) up from the processor's tryActivate path.
    void setLastErrorMessage (const juce::String& msg);

    // Returns true if the key was accepted (overlay will hide itself),
    // false to flash the error label and let the user retry.
    std::function<bool (const juce::String&)> onActivate;

    // Fires when the user clicks Cancel during a dismissable Activate.
    // Editor handles the rest (clear invoked state, hide overlay).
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
    juce::TextButton   submitBtn { "Activate" };
    juce::TextButton   cancelBtn { "Cancel" };
    juce::Label        errorLabel;
    bool               dismissable { false };

    void submit();
    void updateChildVisibility();
    juce::Rectangle<int> cardBounds() const;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BetaOverlay)
};
