#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#if ! STREAM_LEVELER_PROCESSOR_TEST
 #include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#endif

#include "StandaloneAudioSettings.h"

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
//   • Operator changes device, channels,
//     rate, or buffer in Audio Settings   → that selection becomes the new pin.
//                                            The settings panel raises
//                                            OperatorDeviceIntent immediately
//                                            before the change. An OS fallback
//                                            while the dialog happens to be
//                                            open does not.
//   • Pin side is "System Default" (empty
//     name)                               → follow OS default changes, never
//                                            fight them (wildcard match below).
//
// Every action is written to ~/Library/Logs/Livestream Leveler/io-lock.log
// (macOS) or %APPDATA%\Livestream Leveler\io-lock.log (Windows) so a field
// incident is captured for root-cause without a local repro.
//
// Construct from the StandalonePluginHolder. Plugin builds never construct
// this — there is no holder when hosted.
// ─────────────────────────────────────────────────────────────────────────────
class StandaloneDeviceLock final : private juce::ChangeListener
{
public:
#if ! STREAM_LEVELER_PROCESSOR_TEST
    explicit StandaloneDeviceLock (juce::StandalonePluginHolder& holder)
        : deviceManager (holder.deviceManager)
    {
        logger.reset (juce::FileLogger::createDefaultAppLogger (
            "Livestream Leveler", "io-lock.log",
            "Livestream Leveler standalone I/O lock",
            kMaxLogFileBytes));

        // Pin the saved device, not whatever JUCE opened when that device was
        // missing. When the saved names match the device already open, keep
        // the live masks: reconcileStandaloneChannelMode has already corrected
        // them, and the properties XML is only rewritten on shutdown.
        const auto live = deviceManager.getAudioDeviceSetup();
        if (! mkc::loadSavedStandaloneSetup (holder, pinned))
            pinned = live;
        else if (sameDevice (live))
            pinned = live;
        else
            restoreOrRemove (live);

        lastList = snapshotDeviceList();
        log ("PIN", pinned);
        deviceManager.addChangeListener (this);
    }
#endif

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

    using Setup = juce::AudioDeviceManager::AudioDeviceSetup;

    enum class Action { Adopt, Hold, Restore, Removed };

    // Pure decision step for the lock state machine. Exposed so unit tests
    // can drive every transition (pin, channel collapse, hog-mode retry
    // exhaustion, device removal, device return, operator intent, wildcard
    // System Default) deterministically without hardware audio devices.
    struct State
    {
        Setup        pinned;
        juce::String lastList;
        int          restoreAttempts { 0 };
        bool         selfInitiated   { false };
        bool         removed         { false };
    };

    static Action evaluateChange (State& state,
                                  const Setup& liveSetup,
                                  bool haveLiveDevice,
                                  const juce::StringArray& availableInputs,
                                  const juce::StringArray& availableOutputs,
                                  bool operatorIntentConsumed,
                                  Setup& restoreTargetOut)
    {
        const bool wasSelfInitiated = std::exchange (state.selfInitiated, false);

        const auto listNow     = makeListKey (availableInputs, availableOutputs);
        const bool listChanged = (listNow != state.lastList);
        state.lastList = listNow;

        if (operatorIntentConsumed)
        {
            state.pinned          = liveSetup;
            state.removed         = false;
            state.restoreAttempts = 0;
            return Action::Adopt;
        }

        if (haveLiveDevice && sameDevice (state.pinned, liveSetup) && sameChannels (state.pinned, liveSetup))
        {
            state.pinned.sampleRate = liveSetup.sampleRate;
            state.pinned.bufferSize = liveSetup.bufferSize;
            state.removed           = false;
            state.restoreAttempts   = 0;
            return Action::Hold;
        }

        // No device is pinned (e.g. operator switched to an empty driver type
        // such as ASIO with no drivers installed, or no audio device was ever
        // opened). Stay idle instead of running bogus restore attempts on later
        // MIDI/device notifications and falsely tripping REMOVED.
        if (! haveLiveDevice
            && state.pinned.inputDeviceName.isEmpty()
            && state.pinned.outputDeviceName.isEmpty())
        {
            state.removed         = false;
            state.restoreAttempts = 0;
            return Action::Hold;
        }

        if (! wasSelfInitiated || listChanged)
            state.restoreAttempts = 0;

        if (isPinDeviceAvailable (state.pinned, availableInputs, availableOutputs)
            && state.restoreAttempts < kMaxRestoreAttempts)
        {
            ++state.restoreAttempts;
            restoreTargetOut = state.pinned;
            restoreTargetOut.useDefaultInputChannels  = false;
            restoreTargetOut.useDefaultOutputChannels = false;
            restoreTargetOut.sampleRate = liveSetup.sampleRate;
            restoreTargetOut.bufferSize = liveSetup.bufferSize;
            state.selfInitiated = true;
            return Action::Restore;
        }

        state.selfInitiated = true;
        state.removed       = true;
        return Action::Removed;
    }

private:
    // A device present in the list but not openable (hog/exclusive mode, a
    // driver mid-init) must not spin the message thread in restore-fail-restore.
    // Bound the re-acquire attempts per external event; exhausting them holds
    // silent ("removed") until the next real device change resets the budget.
    static constexpr int kMaxRestoreAttempts = 5;
    static constexpr juce::int64 kMaxLogFileBytes = 128 * 1024;

    void changeListenerCallback (juce::ChangeBroadcaster*) override
    {
        auto* type = deviceManager.getCurrentDeviceTypeObject();
        const auto ins  = type != nullptr ? type->getDeviceNames (true)  : juce::StringArray();
        const auto outs = type != nullptr ? type->getDeviceNames (false) : juce::StringArray();

        const auto setup   = deviceManager.getAudioDeviceSetup();
        const bool haveDev = deviceManager.getCurrentAudioDevice() != nullptr;

        State s { pinned, lastList, restoreAttempts, selfInitiated,
                  deviceRemoved.load (std::memory_order_relaxed) };
        Setup restoreTarget;
        const auto action = evaluateChange (s, setup, haveDev, ins, outs,
                                            mkc::OperatorDeviceIntent::consume(),
                                            restoreTarget);
        pinned          = s.pinned;
        lastList        = s.lastList;
        restoreAttempts = s.restoreAttempts;
        selfInitiated   = s.selfInitiated;

        switch (action)
        {
            case Action::Adopt:
                clearRemoved();
                log ("ADOPT", setup);
                return;

            case Action::Hold:
                clearRemoved();
                log ("HOLD", setup);
                return;

            case Action::Restore:
                log ("RESTORE", setup);
                applyRestoreTarget (restoreTarget);
                return;

            case Action::Removed:
                log ("REMOVED", setup);
                goRemoved();
                return;
        }
    }

    // Saved device is not the one currently open. Re-acquire it when it is
    // still in the device list; otherwise hold silent. Same decision the
    // change callback uses once we are listening.
    void restoreOrRemove (const Setup& live)
    {
        auto* type = deviceManager.getCurrentDeviceTypeObject();
        const auto ins  = type != nullptr ? type->getDeviceNames (true)  : juce::StringArray();
        const auto outs = type != nullptr ? type->getDeviceNames (false) : juce::StringArray();

        if (isPinDeviceAvailable (pinned, ins, outs))
        {
            log ("RESTORE", live);
            restorePin (live);
        }
        else
        {
            log ("REMOVED", live);
            goRemoved();
        }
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

    static bool isPinDeviceAvailable (const Setup& pin,
                                      const juce::StringArray& ins,
                                      const juce::StringArray& outs)
    {
        // An empty name means "system default" for that side — the operator asked
        // to follow the default, so it is always considered available.
        const bool inOk  = pin.inputDeviceName .isEmpty() || ins .contains (pin.inputDeviceName);
        const bool outOk = pin.outputDeviceName.isEmpty() || outs.contains (pin.outputDeviceName);
        return inOk && outOk;
    }

    static bool sameDevice (const Setup& pin, const Setup& s)
    {
        // Empty pinned name = "follow default" for that side → matches whatever
        // the current default is, so an OS default change reads as HOLD.
        const bool inOk  = pin.inputDeviceName .isEmpty() || s.inputDeviceName  == pin.inputDeviceName;
        const bool outOk = pin.outputDeviceName.isEmpty() || s.outputDeviceName == pin.outputDeviceName;
        return inOk && outOk;
    }

    bool sameDevice (const Setup& s) const { return sameDevice (pinned, s); }

    static bool sameChannels (const Setup& pin, const Setup& s)
    {
        // Compare the active channel masks, not the useDefault flags — after a
        // device restart updateCurrentSetup() rewrites the masks from the
        // hardware, so the masks are the truth about what is patched. A
        // follow-default side ignores channels (it rides whatever the default is).
        const bool inOk  = pin.inputDeviceName .isEmpty() || s.inputChannels  == pin.inputChannels;
        const bool outOk = pin.outputDeviceName.isEmpty() || s.outputChannels == pin.outputChannels;
        return inOk && outOk;
    }

    void restorePin (const Setup& current)
    {
        Setup target = pinned;
        target.useDefaultInputChannels  = false;
        target.useDefaultOutputChannels = false;
        target.sampleRate = current.sampleRate;
        target.bufferSize = current.bufferSize;
        applyRestoreTarget (target);
    }

    void applyRestoreTarget (const Setup& target)
    {
        selfInitiated = true;
        const auto error = deviceManager.setAudioDeviceSetup (target, true);
        if (error.isNotEmpty())
            writeLogLine ("            setAudioDeviceSetup error: " + error);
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
    void writeLogLine (const juce::String& line) const
    {
        if (logger == nullptr)
            return;

        logger->logMessage (line);
        const auto& logFile = logger->getLogFile();
        if (logFile.getSize() > kMaxLogFileBytes)
            juce::FileLogger::trimFileSize (logFile, kMaxLogFileBytes);
    }

    void log (const char* action, const Setup& now) const
    {
        writeLogLine (juce::Time::getCurrentTime().toString (true, true, true, true)
                      + "  " + juce::String (action).paddedRight (' ', 8)
                      + "  type='" + deviceManager.getCurrentAudioDeviceType() + "'"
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
