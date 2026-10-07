#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_utils/juce_audio_utils.h>   // AudioDeviceSelectorComponent — deliberate-change detection

#include <atomic>
#include <memory>
#include <utility>

// ─────────────────────────────────────────────────────────────────────────────
// Standalone I/O lock.
//
// The stock JUCE standalone wrapper lets the OS reroute the app's audio I/O out
// from under the operator — a USB interface re-enumerating, a virtual driver
// (Dante Virtual Soundcard) starting because another app opened, or a
// channel-count / sample-rate reconfigure — and the stock restore path falls
// back to the system default device and default channels. On a live stream that
// silently moves the leveler onto the wrong interface, or onto the built-in
// speakers/mic. Seen in the field on a DM7 USB rig (M1 MBP, Sonoma 14.7.6); the
// DM7's USB audio is a standard USB-audio-class device, so this reproduces on
// any class-compliant interface.
//
// This is DEVICE-AGNOSTIC: it never forces the app onto a different driver or
// channel map. It holds the operator's explicit selection (device names AND
// active channel masks) and:
//
//   • On the pinned device                → hold.
//   • Same device, channels collapse      → re-acquire the pinned channels.
//   • Pinned device lost / OS falls back
//     to the default                      → go SILENT and report "device
//                                            removed" (the editor paints red);
//                                            never follow the fallback.
//   • Pinned device returns               → re-acquire it and resume.
//   • Operator changes the device in the
//     JUCE Audio Settings dialog          → that selection becomes the new pin.
//                                            This is the only manual way to
//                                            switch, so a change made while the
//                                            dialog is open is treated as intent.
//   • Pin side is "System Default" (empty
//     name)                               → follow OS default changes, never
//                                            fight them (wildcard match below).
//
// Every action is written to ~/Library/Logs/Livestream Leveler/io-lock.log so a
// field incident is captured for root-cause without a local repro.
//
// Attach to the StandalonePluginHolder's AudioDeviceManager. Plugin builds never
// construct this — there is no holder when hosted.
// ─────────────────────────────────────────────────────────────────────────────
class StandaloneDeviceLock final : private juce::ChangeListener
{
public:
    explicit StandaloneDeviceLock (juce::AudioDeviceManager& dm)
        : deviceManager (dm)
    {
        logger.reset (juce::FileLogger::createDefaultAppLogger (
            "Livestream Leveler", "io-lock.log",
            "Livestream Leveler standalone I/O lock"));

        // Capture the freshly-opened selection as the pin before we start
        // listening, so a first drift can't be mistaken for intent.
        if (! mkc::loadSavedStandaloneSetup (deviceManager, pinned))
            pinned = deviceManager.getAudioDeviceSetup();
        lastList = snapshotDeviceList();
        log ("PIN", pinned);
        deviceManager.addChangeListener (this);
    }

    ~StandaloneDeviceLock() override
    {
        deviceManager.removeChangeListener (this);
    }

    // Polled by the editor (message thread) to paint the red "device removed"
    // banner. True while the pinned device is unavailable and audio is held.
    bool isDeviceRemoved() const noexcept
    {
        return deviceRemoved.load (std::memory_order_relaxed);
    }

private:
    using Setup = juce::AudioDeviceManager::AudioDeviceSetup;

    // A device present in the list but not openable (hog/exclusive mode, a
    // driver mid-init) must not spin the message thread in restore-fail-restore.
    // Bound the re-acquire attempts per external event; exhausting them holds
    // silent ("removed") until the next real device change resets the budget.
    static constexpr int kMaxRestoreAttempts = 5;

    void changeListenerCallback (juce::ChangeBroadcaster*) override
    {
        // selfInitiated survives the async change notification our own
        // setAudioDeviceSetup / closeAudioDevice triggers — the stock scoped-bool
        // guard was reset before that async callback ran and never fired.
        const bool wasSelfInitiated = std::exchange (selfInitiated, false);

        auto* type = deviceManager.getCurrentDeviceTypeObject();
        const auto ins  = type != nullptr ? type->getDeviceNames (true)  : juce::StringArray();
        const auto outs = type != nullptr ? type->getDeviceNames (false) : juce::StringArray();

        const auto listNow     = makeListKey (ins, outs);
        const bool listChanged = (listNow != lastList);
        lastList = listNow;

        const auto setup   = deviceManager.getAudioDeviceSetup();
        const bool haveDev = deviceManager.getCurrentAudioDevice() != nullptr;

        // Deliberate change: the operator has the Audio Settings dialog open, so
        // whatever they selected (a specific device, or System Default) becomes
        // the new pin. This is the only manual way to switch devices.
        if (mkc::OperatorDeviceIntent::consume())
        {
            adoptPin (setup);
            clearRemoved();
            restoreAttempts = 0;
            log ("ADOPT", setup);
            return;
        }

        // Fully on the pinned selection. An empty pinned name follows the OS
        // default for that side and matches anything (System Default follows the
        // system menu). Track the device's current rate / buffer so a later
        // legitimate reconfigure isn't read as a drift.
        if (haveDev && sameDevice (setup) && sameChannels (setup))
        {
            pinned.sampleRate = setup.sampleRate;
            pinned.bufferSize = setup.bufferSize;
            clearRemoved();
            restoreAttempts = 0;
            log ("HOLD", setup);
            return;
        }

        // Involuntary drift. A fresh external event (a real device list change,
        // or a setup change we did not cause) resets the retry budget so a
        // genuine device return always gets a clean re-acquire.
        if (! wasSelfInitiated || listChanged)
            restoreAttempts = 0;

        if (isPinDeviceAvailable (ins, outs) && restoreAttempts < kMaxRestoreAttempts)
        {
            ++restoreAttempts;
            log ("RESTORE", setup);
            restorePin (setup);      // re-acquire pinned device + channels
        }
        else
        {
            log ("REMOVED", setup);
            goRemoved();             // hold silent; editor paints red
        }
    }

    //==============================================================================
    // Is the operator actively editing audio settings? The stock standalone
    // shows a non-modal DialogWindow containing an AudioDeviceSelectorComponent,
    // so a change made while one is on screen is operator intent, not drift.
    static bool componentContainsAudioSelector (juce::Component* c)
    {
        if (dynamic_cast<juce::AudioDeviceSelectorComponent*> (c) != nullptr)
            return true;

        if (c->getComponentID() == "livestream-leveler-audio-settings")
            return true;

        for (auto* child : c->getChildren())
            if (componentContainsAudioSelector (child))
                return true;

        return false;
    }

    static bool audioSettingsDialogIsOpen()
    {
        for (int i = juce::TopLevelWindow::getNumTopLevelWindows(); --i >= 0;)
            if (auto* w = juce::TopLevelWindow::getTopLevelWindow (i))
                if (w->isVisible() && componentContainsAudioSelector (w))
                    return true;

        return false;
    }

    juce::String snapshotDeviceList()
    {
        auto* type = deviceManager.getCurrentDeviceTypeObject();
        if (type == nullptr)
            return {};

        return makeListKey (type->getDeviceNames (true), type->getDeviceNames (false));
    }

    static juce::String makeListKey (const juce::StringArray& ins, const juce::StringArray& outs)
    {
        return ins.joinIntoString ("\n") + "\x1f" + outs.joinIntoString ("\n");
    }

    bool isPinDeviceAvailable (const juce::StringArray& ins, const juce::StringArray& outs) const
    {
        // An empty name means "system default" for that side — the operator asked
        // to follow the default, so it is always considered available.
        const bool inOk  = pinned.inputDeviceName .isEmpty() || ins .contains (pinned.inputDeviceName);
        const bool outOk = pinned.outputDeviceName.isEmpty() || outs.contains (pinned.outputDeviceName);
        return inOk && outOk;
    }

    bool sameDevice (const Setup& s) const
    {
        // Empty pinned name = "follow default" for that side → matches whatever
        // the current default is, so an OS default change reads as HOLD.
        const bool inOk  = pinned.inputDeviceName .isEmpty() || s.inputDeviceName  == pinned.inputDeviceName;
        const bool outOk = pinned.outputDeviceName.isEmpty() || s.outputDeviceName == pinned.outputDeviceName;
        return inOk && outOk;
    }

    bool sameChannels (const Setup& s) const
    {
        // Compare the active channel masks, not the useDefault flags — after a
        // device restart updateCurrentSetup() rewrites the masks from the
        // hardware, so the masks are the truth about what is patched. A
        // follow-default side ignores channels (it rides whatever the default is).
        const bool inOk  = pinned.inputDeviceName .isEmpty() || s.inputChannels  == pinned.inputChannels;
        const bool outOk = pinned.outputDeviceName.isEmpty() || s.outputChannels == pinned.outputChannels;
        return inOk && outOk;
    }

    void restorePin (const Setup& current)
    {
        // Re-apply the pinned device + channel masks, riding the device's current
        // sample rate / buffer so we re-acquire the right channels without
        // fighting a legitimate rate change. Forcing useDefault* false makes
        // setAudioDeviceSetup honour the explicit masks instead of collapsing
        // back to the device's default pair. Success is judged on the next
        // callback (are we on-pin?); a failure there falls through to "removed".
        Setup target = pinned;
        target.useDefaultInputChannels  = false;
        target.useDefaultOutputChannels = false;
        target.sampleRate = current.sampleRate;
        target.bufferSize = current.bufferSize;

        selfInitiated = true;
        const auto error = deviceManager.setAudioDeviceSetup (target, true);
        if (error.isNotEmpty() && logger != nullptr)
            logger->logMessage ("            setAudioDeviceSetup error: " + error);
    }

    void adoptPin (const Setup& s)
    {
        pinned = s;
    }

    void goRemoved()
    {
        selfInitiated = true;
        deviceManager.closeAudioDevice();
        deviceRemoved.store (true, std::memory_order_relaxed);
    }

    void clearRemoved()
    {
        deviceRemoved.store (false, std::memory_order_relaxed);
    }

    //==============================================================================
    void log (const char* action, const Setup& now) const
    {
        if (logger == nullptr)
            return;

        logger->logMessage (juce::Time::getCurrentTime().toString (true, true, true, true)
                            + "  " + juce::String (action).paddedRight (' ', 8)
                            + "  pin: " + describe (pinned)
                            + "  now: " + describe (now));
    }

    static juce::String describe (const Setup& s)
    {
        return "out='" + s.outputDeviceName + "'[" + channelsToString (s.outputChannels) + "]"
             + " in='"  + s.inputDeviceName  + "'[" + channelsToString (s.inputChannels)  + "]"
             + " @" + juce::String (s.sampleRate, 0);
    }

    static juce::String channelsToString (const juce::BigInteger& b)
    {
        juce::String s;
        for (int i = 0; i <= b.getHighestBit(); ++i)
            if (b[i])
                s += (s.isEmpty() ? "" : "/") + juce::String (i + 1);   // 1-indexed, as the operator sees them

        return s.isEmpty() ? "-" : s;
    }

    juce::AudioDeviceManager&         deviceManager;
    std::unique_ptr<juce::FileLogger> logger;
    Setup                             pinned;
    juce::String                      lastList;
    int                               restoreAttempts { 0 };
    bool                              selfInitiated   { false };
    std::atomic<bool>                 deviceRemoved   { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StandaloneDeviceLock)
};
