#pragma once

namespace juce { class StandalonePluginHolder; }

namespace mkc
{
void launchStandaloneAudioSettings (juce::StandalonePluginHolder&);

// Snap the restored channel masks to the saved Mono/stereo mode at startup.
// Stale explicit masks (a legacy mono selection saved while the mode flag says
// stereo) would otherwise open the device mono and get pinned that way for the
// session. No-op when the mode and masks already agree.
void reconcileStandaloneChannelMode (juce::StandalonePluginHolder&);
}
