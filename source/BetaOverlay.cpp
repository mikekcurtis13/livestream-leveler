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

    // Tall enough for the StartTrial two-button layout and for a
    // multi-line MKCL- key on Activate (~340 base64 chars wrapping).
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

    // Purchase link button — shown alongside Activate once the 14-day
    // trial has ended, so returning demo users know why the gate is up
    // and have a one-click path to buy a key.
    buyBtn.setColour (juce::TextButton::buttonColourId,    juce::Colours::transparentBlack);
    buyBtn.setColour (juce::TextButton::buttonOnColourId,  kCol_brandCream.withAlpha (0.08f));
    buyBtn.setColour (juce::TextButton::textColourOffId,   kCol_midText);
    buyBtn.setColour (juce::TextButton::textColourOnId,    kCol_brandCream);
    buyBtn.onClick = []
    {
        juce::URL ("https://livestreamleveler.com").launchInDefaultBrowser();
    };
    addChildComponent (buyBtn);

    // Start-trial primary — coral fill to match brand CTAs.
    startTrialBtn.setColour (juce::TextButton::buttonColourId,    kCol_brandCoral.withAlpha (0.90f));
    startTrialBtn.setColour (juce::TextButton::buttonOnColourId,  kCol_brandCoral);
    startTrialBtn.setColour (juce::TextButton::textColourOffId,   kCol_nearBlack);
    startTrialBtn.setColour (juce::TextButton::textColourOnId,    kCol_nearBlack);
    startTrialBtn.onClick = [this] { if (onStartTrial) onStartTrial(); };
    addChildComponent (startTrialBtn);

    // Secondary path onto Activate from the opt-in card.
    haveKeyBtn.setColour (juce::TextButton::buttonColourId,    juce::Colours::transparentBlack);
    haveKeyBtn.setColour (juce::TextButton::buttonOnColourId,  kCol_brandCream.withAlpha (0.08f));
    haveKeyBtn.setColour (juce::TextButton::textColourOffId,   kCol_midText);
    haveKeyBtn.setColour (juce::TextButton::textColourOnId,    kCol_brandCream);
    haveKeyBtn.onClick = [this] { if (onHaveLicenseKey) onHaveLicenseKey(); };
    addChildComponent (haveKeyBtn);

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

void BetaOverlay::setTrialExpired (bool b)
{
    if (trialExpired == b) return;
    trialExpired = b;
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
    keyInput     .setEnabled (! b);
    submitBtn    .setEnabled (! b);
    buyBtn       .setEnabled (! b);
    startTrialBtn.setEnabled (! b);
    haveKeyBtn   .setEnabled (! b);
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
    const bool starting   = mode == Mode::StartTrial;
    const bool activating = mode == Mode::Activate;
    keyInput     .setVisible (activating);
    submitBtn    .setVisible (activating);
    cancelBtn    .setVisible (activating && dismissable);
    buyBtn       .setVisible (activating && ! dismissable && trialExpired);
    startTrialBtn.setVisible (starting);
    haveKeyBtn   .setVisible (starting);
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

    const auto card = cardBounds().toFloat();
    const bool showTrialEnded = (mode == Mode::Activate && trialExpired && ! dismissable);
    const auto accent = (mode == Mode::Expired || showTrialEnded)
        ? kCol_brandCoral
        : kCol_brandSage;

    juce::String headline;
    if (mode == Mode::Expired)
        headline = "BETA EXPIRED";
    else if (mode == Mode::StartTrial)
        headline = "START YOUR 14-DAY TRIAL";
    else if (showTrialEnded)
        headline = "YOUR 14-DAY TRIAL HAS ENDED";
    else
    {
       #if STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS
        headline = "ACTIVATE STREAM LEVELER BETA";
       #else
        headline = "ACTIVATE LIVESTREAM LEVELER";
       #endif
    }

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
    else if (mode == Mode::StartTrial)
    {
        g.setColour (kCol_midText);
        g.setFont (juce::Font (juce::FontOptions (14.0f)));
        g.drawFittedText (
            "Full featured plugin for 14 days.\n"
            "The clock does not start until you click Start 14-day trial below.",
            card.withTrimmedTop (78.0f).withHeight (56.0f).reduced (36, 0).toNearestInt(),
            juce::Justification::centred, 3);

        g.setColour (kCol_dimText);
        g.setFont (juce::Font (juce::FontOptions (12.0f)));
        g.drawText ("Audio is passing through unprocessed until you start or activate.",
                    card.withBottom (card.getBottom() - 16.0f).withTop (card.getBottom() - 36.0f).toNearestInt(),
                    juce::Justification::centred);
    }
    else  // Activate
    {
        g.setColour (kCol_midText);
        g.setFont (juce::Font (juce::FontOptions (14.0f)));
        if (showTrialEnded)
        {
            g.drawFittedText (
                "Enter a license key below, or purchase one at livestreamleveler.com.",
                card.withTrimmedTop (72.0f).withHeight (28.0f).reduced (32.0f, 0.0f).toNearestInt(),
                juce::Justification::centred, 2);
        }
        else
        {
           #if STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS
            g.drawText ("Enter the tester key from your beta invite.",
           #else
            g.drawText ("Enter the license key from your purchase email.",
           #endif
                        card.withTrimmedTop (74.0f).withHeight (22.0f).toNearestInt(),
                        juce::Justification::centred);
        }

        // Only accurate once the overlay is mandatory (trial expired /
        // tampered). A user who opens it early via the pill (dismissable,
        // trial still running) is still hearing the processed chain.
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
    constexpr int buyW   = 136;
    constexpr int btnH   = 32;
    constexpr int startW = 200;
    constexpr int keyW   = 200;

    if (mode == Mode::StartTrial)
    {
        const int startY = card.getY() + 150;
        startTrialBtn.setBounds (card.getCentreX() - startW / 2, startY, startW, 36);
        haveKeyBtn.setBounds (card.getCentreX() - keyW / 2, startY + 48, keyW, btnH);
        errorLabel.setBounds (card.getX() + 16, startY + 88, card.getWidth() - 32, 18);
        return;
    }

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
    else if (trialExpired)
    {
        // Two buttons centred as a pair: [Buy a license] [Activate], 12px gap.
        constexpr int gap = 12;
        const int pairW = buyW + gap + btnW;
        const int leftX = card.getCentreX() - pairW / 2;
        buyBtn   .setBounds (leftX,              btnY, buyW, btnH);
        submitBtn.setBounds (leftX + buyW + gap, btnY, btnW, btnH);
    }
    else
    {
        // Single Activate button centred (mandatory tampered/beta mode).
        const int btnX = card.getCentreX() - btnW / 2;
        submitBtn.setBounds (btnX, btnY, btnW, btnH);
    }

    errorLabel.setBounds (card.getX() + 16,
                          btnY + btnH + 4,
                          card.getWidth() - 32,
                          18);
}
