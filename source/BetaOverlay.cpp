#include "BetaOverlay.h"

namespace
{
    // Brand palette subset, locally duplicated so the overlay doesn't pull
    // in the editor's whole LookAndFeel. Keep in sync with PluginEditor.cpp.
    const auto kCol_brandCoral = juce::Colour::fromRGB (0xe5, 0x5a, 0x53);
    const auto kCol_brandSage  = juce::Colour::fromRGB (0x83, 0xad, 0xa3);
    const auto kCol_brandCream = juce::Colour::fromRGB (0xec, 0xe3, 0xd2);
    const auto kCol_nearBlack  = juce::Colour::fromRGB (0x08, 0x0e, 0x10);
    const auto kCol_well       = juce::Colour::fromRGB (0x05, 0x0b, 0x0d);
    const auto kCol_deepBlack  = juce::Colour::fromRGB (0x04, 0x07, 0x09);

    const auto kCol_dimText    = kCol_brandCream.withAlpha (0.42f);
    const auto kCol_midText    = kCol_brandCream.withAlpha (0.65f);

    // Bumped from 520x260 to fit a multi-line key input. MKCL- (paid)
    // keys are ~340 base64 chars and need to wrap across a few lines;
    // SLVL- (beta) keys still fit on one line.
    constexpr int kCardW = 560;
    constexpr int kCardH = 320;
}

BetaOverlay::BetaOverlay()
{
    setInterceptsMouseClicks (true, true);

    // Key input — multi-line so a pasted MKCL- key wraps cleanly. The
    // strip-whitespace pass inside LicenseGate::asymmetric::validate
    // lets the user paste a key with embedded newlines (which their
    // email client will likely have inserted).
    keyInput.setMultiLine (true, true);          // wrap soft
    keyInput.setReturnKeyStartsNewLine (false);  // Enter submits, not newline
    keyInput.setJustification (juce::Justification::topLeft);
    keyInput.setFont (juce::Font (juce::FontOptions (13.0f)));
    keyInput.setTextToShowWhenEmpty ("Paste your license key here",
                                     kCol_brandCream.withAlpha (0.25f));
    keyInput.setColour (juce::TextEditor::backgroundColourId, kCol_deepBlack);
    keyInput.setColour (juce::TextEditor::textColourId,       kCol_brandCream);
    keyInput.setColour (juce::TextEditor::outlineColourId,    kCol_brandCream.withAlpha (0.20f));
    keyInput.setColour (juce::TextEditor::focusedOutlineColourId, kCol_brandSage);
    keyInput.setColour (juce::TextEditor::highlightColourId,  kCol_brandSage.withAlpha (0.30f));
    // 500 chars is plenty for a ~360-char MKCL- key plus pasted
    // whitespace. SLVL- keys are well under the cap.
    keyInput.setInputRestrictions (500,
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-+/= \n\r\t");
    keyInput.onReturnKey = [this] { submit(); };
    keyInput.onTextChange = [this]
    {
        // Clear stale error as soon as the tester edits the key.
        if (errorLabel.isVisible())
        {
            errorLabel.setVisible (false);
            repaint();
        }
    };
    addChildComponent (keyInput);

    // Submit button — Enter key in the field also submits.
    submitBtn.setColour (juce::TextButton::buttonColourId,    kCol_brandSage.withAlpha (0.18f));
    submitBtn.setColour (juce::TextButton::buttonOnColourId,  kCol_brandSage.withAlpha (0.30f));
    submitBtn.setColour (juce::TextButton::textColourOffId,   kCol_brandCream);
    submitBtn.setColour (juce::TextButton::textColourOnId,    kCol_brandCream);
    submitBtn.onClick = [this] { submit(); };
    addChildComponent (submitBtn);

    // Cancel button — secondary, transparent, only shown when the
    // overlay was invoked by the user (not when forced by trial expiry).
    cancelBtn.setColour (juce::TextButton::buttonColourId,    juce::Colours::transparentBlack);
    cancelBtn.setColour (juce::TextButton::buttonOnColourId,  kCol_brandCream.withAlpha (0.08f));
    cancelBtn.setColour (juce::TextButton::textColourOffId,   kCol_midText);
    cancelBtn.setColour (juce::TextButton::textColourOnId,    kCol_brandCream);
    cancelBtn.onClick = [this] { if (onCancel) onCancel(); };
    addChildComponent (cancelBtn);

    // Error label — hidden until a bad submit lights it up.
    errorLabel.setJustificationType (juce::Justification::centred);
    errorLabel.setFont (juce::Font (juce::FontOptions (13.0f)));
    errorLabel.setColour (juce::Label::textColourId, kCol_brandCoral);
    errorLabel.setText ("That key isn't valid. Double-check, or email michael@producedbymkc.com.",
                        juce::dontSendNotification);
    addChildComponent (errorLabel);
}

void BetaOverlay::setMode (Mode m)
{
    if (m == mode) return;
    mode = m;
    setVisible (mode != Mode::Hidden);
    if (mode == Mode::Activate)
    {
        keyInput.setText ({}, juce::dontSendNotification);
        errorLabel.setVisible (false);
    }
    updateChildVisibility();
    resized();
    repaint();
    if (mode == Mode::Activate && isShowing())
        keyInput.grabKeyboardFocus();
}

void BetaOverlay::setDismissable (bool b)
{
    if (dismissable == b) return;
    dismissable = b;
    updateChildVisibility();
    resized();
    repaint();
}

void BetaOverlay::setExpirationDateText (const juce::String& dateStr)
{
    expirationText = dateStr;
    if (mode == Mode::Expired)
        repaint();
}

void BetaOverlay::setBusy (bool b)
{
    busy = b;
    keyInput .setEnabled (! b);
    submitBtn.setEnabled (! b);
    if (b)
    {
        errorLabel.setText ("Contacting activation server\u2026",
                            juce::dontSendNotification);
        errorLabel.setVisible (true);
    }
    repaint();
}

void BetaOverlay::showError (const juce::String& msg)
{
    setBusy (false);
    errorLabel.setText (msg, juce::dontSendNotification);
    errorLabel.setVisible (true);
    repaint();
}

void BetaOverlay::updateChildVisibility()
{
    const bool activating = mode == Mode::Activate;
    keyInput  .setVisible (activating);
    submitBtn .setVisible (activating);
    cancelBtn .setVisible (activating && dismissable);
    if (! activating)
        errorLabel.setVisible (false);
}

juce::Rectangle<int> BetaOverlay::cardBounds() const
{
    return juce::Rectangle<int> (
        (getWidth()  - kCardW) / 2,
        (getHeight() - kCardH) / 2,
        kCardW,
        kCardH);
}

void BetaOverlay::submit()
{
    if (busy || onActivate == nullptr)
        return;

    const auto entered = keyInput.getText().trim();
    if (entered.isEmpty())
        return;

    // Fire-and-forget: the editor's completion callback drives the busy
    // state, the error label, and (on success) hides the overlay.
    onActivate (entered);
}

void BetaOverlay::paint (juce::Graphics& g)
{
    if (mode == Mode::Hidden)
        return;

    // Heavy scrim — UI behind reads as faintly visible so the tester
    // understands the plugin is there, just gated.
    g.fillAll (kCol_nearBlack.withAlpha (0.92f));

    const auto card    = cardBounds().toFloat();
    const auto accent  = mode == Mode::Expired ? kCol_brandCoral : kCol_brandSage;

    // Beta builds ask for a tester key; paid builds ask for the purchase
    // license key. The Expired branch is beta-only — release builds
    // compile the expiry gate out, so isBetaExpired() is always false
    // and that mode is unreachable.
   #if STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS
    const auto activateHeadline = juce::String ("ACTIVATE STREAM LEVELER BETA");
   #else
    const auto activateHeadline = juce::String ("ACTIVATE LIVESTREAM LEVELER");
   #endif
    const auto headline = mode == Mode::Expired ? juce::String ("BETA EXPIRED")
                                                : activateHeadline;

    g.setColour (kCol_well);
    g.fillRoundedRectangle (card, 6.0f);
    g.setColour (accent);
    g.drawRoundedRectangle (card, 6.0f, 1.5f);

    // Accent stripe down the left edge — same grammar as the editor's
    // section panel headers.
    g.setColour (accent);
    g.fillRect (juce::Rectangle<float> (card.getX() + 18.0f,
                                        card.getY() + 24.0f,
                                        3.0f,
                                        card.getHeight() - 48.0f));

    g.setColour (accent);
    g.setFont (juce::Font (juce::FontOptions (22.0f, juce::Font::bold)));
    g.drawText (headline,
                card.withTrimmedTop (28.0f).withHeight (32.0f).toNearestInt(),
                juce::Justification::centred);

    if (mode == Mode::Expired)
    {
        g.setColour (kCol_brandCream);
        g.setFont (juce::Font (juce::FontOptions (15.0f)));
        g.drawText ("This beta build expired on " + expirationText + ".",
                    card.withTrimmedTop (78.0f).withHeight (22.0f).toNearestInt(),
                    juce::Justification::centred);

        g.setColour (kCol_midText);
        g.setFont (juce::Font (juce::FontOptions (14.0f)));
        g.drawText ("Email michael@producedbymkc.com for an updated build.",
                    card.withTrimmedTop (110.0f).withHeight (22.0f).toNearestInt(),
                    juce::Justification::centred);

        g.setColour (kCol_dimText);
        g.setFont (juce::Font (juce::FontOptions (12.5f)));
        g.drawText ("Audio is passing through unprocessed.",
                    card.withTrimmedTop (158.0f).withHeight (20.0f).toNearestInt(),
                    juce::Justification::centred);
    }
    else  // Activate
    {
        g.setColour (kCol_midText);
        g.setFont (juce::Font (juce::FontOptions (14.0f)));
       #if STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS
        g.drawText ("Enter the tester key from your beta invite.",
       #else
        g.drawText ("Enter the license key from your purchase email.",
       #endif
                    card.withTrimmedTop (74.0f).withHeight (22.0f).toNearestInt(),
                    juce::Justification::centred);

        // Only accurate once the overlay is mandatory (trial expired).
        // A user who opens it early via the pill (dismissable) is still
        // hearing the processed chain.
        if (! dismissable)
        {
            g.setColour (kCol_dimText);
            g.setFont (juce::Font (juce::FontOptions (12.0f)));
            g.drawText ("Audio is passing through unprocessed until activation.",
                        card.withBottom (card.getBottom() - 16.0f).withTop (card.getBottom() - 36.0f).toNearestInt(),
                        juce::Justification::centred);
        }
    }
}

void BetaOverlay::resized()
{
    // Position children unconditionally so they're laid out before the
    // first visibility flip — visibility, not bounds, gates whether they
    // appear.
    const auto card = cardBounds();

    constexpr int inputW = 480;
    constexpr int inputH = 92;   // ~6 lines at 13px font — accommodates a wrapped MKCL- key
    constexpr int btnW   = 120;
    constexpr int btnH   = 32;

    const int inputX = card.getCentreX() - inputW / 2;
    const int inputY = card.getY() + 110;
    keyInput.setBounds (inputX, inputY, inputW, inputH);

    const int btnY = inputY + inputH + 12;

    if (dismissable)
    {
        // Two buttons centred as a pair: [Cancel] [Activate], 12px gap.
        constexpr int gap = 12;
        const int pairW = btnW * 2 + gap;
        const int leftX = card.getCentreX() - pairW / 2;
        cancelBtn.setBounds (leftX,              btnY, btnW, btnH);
        submitBtn.setBounds (leftX + btnW + gap, btnY, btnW, btnH);
    }
    else
    {
        // Single Activate button centred (mandatory mode).
        const int btnX = card.getCentreX() - btnW / 2;
        submitBtn.setBounds (btnX, btnY, btnW, btnH);
    }

    errorLabel.setBounds (card.getX() + 16,
                          btnY + btnH + 4,
                          card.getWidth() - 32,
                          18);
}
