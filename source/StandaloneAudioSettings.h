#pragma once

#include <juce_audio_devices/juce_audio_devices.h>

#include <atomic>

namespace juce { class StandalonePluginHolder; }

namespace mkc
{
void launchStandaloneAudioSettings (juce::StandalonePluginHolder&);

// Snap the restored channel masks to the saved Mono/stereo mode at startup.
// Stale explicit masks (a legacy mono selection saved while the mode flag says
// stereo) would otherwise open the device mono and get pinned that way for the
// session. No-op when the mode and masks already agree.
void reconcileStandaloneChannelMode (juce::StandalonePluginHolder&);

// Rebuild the operator's SAVED device selection from the standalone's persisted
// "audioSetup" XML — the explicit intent, independent of whatever JUCE actually
// opened. When the saved interface is absent, JUCE initialises with
// selectDefaultDeviceOnFailure=true and quietly opens the system default; the
// lock must pin the saved device, not that fallback. Returns false on first
// launch (no persisted state), in which case the caller falls back to the live
// setup.
bool loadSavedStandaloneSetup (juce::StandalonePluginHolder&,
                               juce::AudioDeviceManager::AudioDeviceSetup& out);

// Explicit operator intent for the standalone I/O lock. The audio-settings
// panel raises this immediately before each operator-initiated device/channel
// change; the lock adopts the next reported setup only while the flag is set.
// This replaces "the settings dialog is on screen" as evidence of intent, which
// used to let an automatic OS fallback overwrite the pin whenever the dialog
// happened to be open.
class OperatorDeviceIntent
{
public:
    static void raise() noexcept { flag.store (true,  std::memory_order_release); }
    static void clear() noexcept { flag.store (false, std::memory_order_release); }
    static bool consume() noexcept { return flag.exchange (false, std::memory_order_acq_rel); }

private:
    static std::atomic<bool> flag;
};
}
