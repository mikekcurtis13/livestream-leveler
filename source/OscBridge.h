#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_osc/juce_osc.h>

#include <functional>
#include <utility>

namespace mkc {

// OSC control surface for Bitfocus Companion.
//
// Outbound (UDP 9001, 127.0.0.1):
//   /ll/1/agc/gr          float (signed dB; + = cut, − = boost)   @ 10 Hz
//   /ll/1/meter/lufsS     float (short-term LUFS)                 @ 10 Hz
//   /ll/1/meter/limGr     float (limiter GR dB, ≥ 0)              @ 10 Hz
//   /ll/1/license/state   string ("licensed" | "demo" | "pending" | "expired") on-change
//   /ll/1/alarm/agc       int (0|1) — on-change. Fires when the
//                         limiter has been engaged for ≥2 s cumulative
//                         in the last 10 s. Hysteresis built in so a
//                         single transient peak doesn't trip it.
//   /ll/1/knob/<name>     float (real param value, not 0..1)       on-change
//     names: inTrim, target, voiceBias, floor, truePeak
//            (truePeak is a ceiling in dB: −1.0 … −6.0 in 0.5 steps;
//             shown as dBFS in Zero Latency and dBTP in True Peak)
//
// Inbound (UDP 9000, 127.0.0.1 only — remote Companion machines need
// an explicit opt-in that does not exist yet):
//   /ll/1/bypass          int (0|1) or float (0.0..1.0)
//   /ll/1/knob/<name>     float — real value in the param's range
//                         (clamped to range internally). Same address
//                         scheme as the outbound feedback, so Companion
//                         can subscribe + write the same address.
//
// Single-instance for now — a second plugin instance will fail to bind
// UDP 9000 and silently no-op for inbound (outbound still works because
// UDP send doesn't require a port reservation on the sender side).
// Multi-instance addressing + a settings UI are future work; the
// address scheme (/ll/1/…) stays stable for Companion modules.
//
// Lifetime: owned by LivestreamLevelerProcessor (long-lived), so the
// OSC surface survives editor open/close cycles.
class OscBridge final : private juce::Timer,
                        private juce::OSCReceiver::Listener<juce::OSCReceiver::MessageLoopCallback>
{
public:
    using FloatGetter   = std::function<float()>;
    using BoolGetter    = std::function<bool()>;
    using BypassSetter  = std::function<void (bool)>;   // called on the message thread

    static constexpr int kDefaultListenPort = 9000;
    static constexpr int kDefaultSendPort   = 9001;

    OscBridge (juce::AudioProcessorValueTreeState& apvts,
               FloatGetter  getAgcGrDb,
               FloatGetter  getLufsS,
               FloatGetter  getLimiterGrDb,
               BoolGetter   isLicensed,
               BoolGetter   isTrialStarted,
               BoolGetter   isDemoExpired,
               BypassSetter setBypass,
               int          listenPort = kDefaultListenPort,
               int          sendPort   = kDefaultSendPort);
    ~OscBridge() override;

   #if STREAM_LEVELER_PROCESSOR_TEST
    void handleMessageForTest (const juce::OSCMessage& message) { oscMessageReceived (message); }
    void handleBundleForTest  (const juce::OSCBundle&  bundle)  { oscBundleReceived  (bundle);  }
    void tickForTest()                                          { timerCallback();              }
   #endif

private:
    void timerCallback() override;
    void oscMessageReceived (const juce::OSCMessage& message) override;
    void oscBundleReceived  (const juce::OSCBundle&  bundle)  override;
    void unpackOscBundle    (const juce::OSCBundle&  bundle, int depth);

    // Loopback-bound listen socket. Declared BEFORE the receiver: the
    // receiver's reader thread uses the socket non-owned until
    // disconnect(), so the socket must outlive it.
    juce::DatagramSocket listenSocket;
    juce::OSCReceiver receiver;
    juce::OSCSender   sender;
    bool senderConnected   { false };
    bool receiverConnected { false };

    juce::AudioProcessorValueTreeState& apvts;

    FloatGetter  getAgcGrDb;
    FloatGetter  getLufsSFn;
    FloatGetter  getLimGrFn;
    BoolGetter   isLicensedFn;
    BoolGetter   isTrialStartedFn;
    BoolGetter   isDemoExpiredFn;
    BypassSetter setBypassFn;

    juce::String lastLicenseState;   // sentinel for change-detection

    // AGC alarm — a 10-second ring of "limiter was hot this tick"
    // booleans, polled at the timer rate. Alarm engages when the
    // count of hot ticks in the last 10 s ≥ kAlarmEngageTicks and
    // disengages when it drops below kAlarmReleaseTicks. The
    // engage/release gap gives the LED useful hysteresis: a single
    // brick-wall transient peak won't trip it, but sustained limiter
    // activity will, and brief calms don't flicker it back off.
    static constexpr int kAlarmHistorySize  = 100;   // 10 s @ 10 Hz
    static constexpr int kAlarmEngageTicks  = 20;    // 2 s cumulative
    static constexpr int kAlarmReleaseTicks = 10;    // 1 s cool-down
    bool alarmHistory[kAlarmHistorySize] {};
    int  alarmIdx       { 0 };
    int  alarmHotCount  { 0 };
    bool alarmEngaged   { false };
    bool lastAlarmSent  { false };     // sentinel: first tick always emits

    // Knob feedback table — operator-facing controls only. Hidden
    // APVTS params (Speed, Range, Pull, Vari, …) are not on this surface.
    struct KnobMapping { const char* address; const char* paramId; };
    static constexpr int kNumKnobs = 5;
    static const KnobMapping kKnobs[kNumKnobs];
    float lastKnobValues[kNumKnobs];   // initialised to NaN so first tick always fires

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (OscBridge)
};

} // namespace mkc
