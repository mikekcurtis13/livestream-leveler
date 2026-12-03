#include "OscBridge.h"
#include "TruePeakCeilings.h"

#include <cmath>
#include <cstring>
#include <limits>

namespace mkc {

namespace {
    constexpr int    kListenPort = 9000;
    constexpr int    kSendPort   = 9001;
    constexpr auto   kSendHost   = "127.0.0.1";
    constexpr int    kTimerHz    = 10;

    constexpr auto   kAddrAgcGr        = "/ll/1/agc/gr";
    constexpr auto   kAddrMeterLufs    = "/ll/1/meter/lufsS";
    constexpr auto   kAddrMeterLimGr   = "/ll/1/meter/limGr";
    constexpr auto   kAddrLicenseState = "/ll/1/license/state";
    constexpr auto   kAddrAlarmAgc     = "/ll/1/alarm/agc";
    constexpr auto   kAddrBypass       = "/ll/1/bypass";

    // Threshold above which we count a tick as "limiter hot." Below
    // 0.5 dB the limiter is doing trivial peak-catching that doesn't
    // warrant lighting the alarm — we want the LED on when the limiter
    // is actually working the program.
    constexpr float  kAlarmHotThreshDb = 0.5f;

    // OSC args from Companion come through as either int32 or float32
    // depending on how the user wired the button — accept both.
    std::optional<float> readFloatArg (const juce::OSCArgument& arg)
    {
        if (arg.isFloat32())
        {
            const float value = arg.getFloat32();
            if (std::isfinite (value))
                return value;
            return {};
        }

        if (arg.isInt32())
            return (float) arg.getInt32();

        return {};
    }

    // Send a knob feedback only if the value moved by at least this
    // much. Below visible Stream Deck text resolution (one decimal), so
    // dropping smaller deltas saves bandwidth without losing fidelity.
    constexpr float  kKnobEpsilon      = 0.001f;
}

const OscBridge::KnobMapping OscBridge::kKnobs[OscBridge::kNumKnobs] = {
    { "/ll/1/knob/inTrim",    "inTrim"    },
    { "/ll/1/knob/target",    "target"    },
    { "/ll/1/knob/voiceBias", "voiceBias" },
    { "/ll/1/knob/floor",     "floor"     },
    { "/ll/1/knob/truePeak",  "truePeak"  },
};

OscBridge::OscBridge (juce::AudioProcessorValueTreeState& apvtsRef,
                      FloatGetter  gAgc,
                      FloatGetter  gLufs,
                      FloatGetter  gLim,
                      BoolGetter   isLic,
                      BoolGetter   isStarted,
                      BoolGetter   isExp,
                      BypassSetter setBp,
                      int          listenPort,
                      int          sendPort)
    : apvts          (apvtsRef),
      getAgcGrDb     (std::move (gAgc)),
      getLufsSFn     (std::move (gLufs)),
      getLimGrFn     (std::move (gLim)),
      isLicensedFn   (std::move (isLic)),
      isTrialStartedFn (std::move (isStarted)),
      isDemoExpiredFn(std::move (isExp)),
      setBypassFn    (std::move (setBp))
{
    // NaN sentinel: any first read compares unequal so the initial
    // tick broadcasts every knob's current value to Companion.
    for (auto& v : lastKnobValues)
        v = std::numeric_limits<float>::quiet_NaN();

    // Best-effort connect. A second plugin instance will fail to bind
    // the listen port — that's expected for v0.8.0 (single-instance).
    // Outbound is independent: sender.connect just records the
    // destination; the OS picks an ephemeral source port per send.
    //
    // The listen socket binds to 127.0.0.1 explicitly (v0.9.1). The old
    // receiver.connect(port) bound INADDR_ANY, which let any machine on
    // the venue LAN drive /ll/1/bypass and every knob on a live stream.
    // The bind-success gate matters: OSCReceiver::connectToSocket returns
    // true even on an unbound socket, which would falsely mark
    // receiverConnected and break the second-instance bind-failure no-op.
    receiverConnected = (listenPort > 0)
                     && listenSocket.bindToPort (listenPort, "127.0.0.1")
                     && receiver.connectToSocket (listenSocket);
    if (receiverConnected)
        receiver.addListener (this);

    senderConnected = (sendPort > 0) && sender.connect (kSendHost, sendPort);

    startTimerHz (kTimerHz);
}

OscBridge::~OscBridge()
{
    stopTimer();
    if (receiverConnected)
    {
        receiver.removeListener (this);
        receiver.disconnect();
    }
    if (senderConnected)
        sender.disconnect();
}

void OscBridge::timerCallback()
{
    if (! senderConnected) return;

    static const juce::OSCAddressPattern kPatAgcGr        (kAddrAgcGr);
    static const juce::OSCAddressPattern kPatMeterLufs    (kAddrMeterLufs);
    static const juce::OSCAddressPattern kPatMeterLimGr   (kAddrMeterLimGr);
    static const juce::OSCAddressPattern kPatAlarmAgc     (kAddrAlarmAgc);
    static const juce::OSCAddressPattern kPatLicenseState (kAddrLicenseState);
    static const juce::OSCAddressPattern kPatKnobs[kNumKnobs] {
        juce::OSCAddressPattern (kKnobs[0].address),
        juce::OSCAddressPattern (kKnobs[1].address),
        juce::OSCAddressPattern (kKnobs[2].address),
        juce::OSCAddressPattern (kKnobs[3].address),
        juce::OSCAddressPattern (kKnobs[4].address),
    };

    // AGC gain reduction — continuous feedback. Sign convention matches
    // the editor's sparkline: positive dB = the AGC is cutting,
    // negative = boosting. JUCE OSC float = 32-bit IEEE 754.
    (void) sender.send (kPatAgcGr,
                        (float) getAgcGrDb());

    // Meter feeds — continuous (not change-detected) because these
    // values are always moving on real program. Short-term LUFS drives
    // the touch-strip global meter on Companion; limiter GR feeds the
    // AGC alarm + a "limiter activity" indicator.
    const float limGrDb = (float) getLimGrFn();   // one read feeds both the meter feed and the alarm below
    (void) sender.send (kPatMeterLufs,
                        (float) getLufsSFn());
    (void) sender.send (kPatMeterLimGr,
                        limGrDb);

    // AGC alarm — ring-buffer count of "limiter was hot" ticks over
    // the last 10 s, with hysteresis on the engage/release thresholds
    // so a single transient peak doesn't trip the LED and brief calms
    // don't flicker it off. On-change emit since the LED only paints
    // on transitions; the limGr feed above carries the moment-to-
    // moment fine grain.
    const bool hotNow = limGrDb > kAlarmHotThreshDb;
    if (alarmHistory[alarmIdx]) --alarmHotCount;
    alarmHistory[alarmIdx] = hotNow;
    if (hotNow)                  ++alarmHotCount;
    alarmIdx = (alarmIdx + 1) % kAlarmHistorySize;

    if (! alarmEngaged && alarmHotCount >= kAlarmEngageTicks)
        alarmEngaged = true;
    else if (alarmEngaged && alarmHotCount <= kAlarmReleaseTicks)
        alarmEngaged = false;

    if (alarmEngaged != lastAlarmSent)
    {
        (void) sender.send (kPatAlarmAgc,
                            (juce::int32) (alarmEngaged ? 1 : 0));
        lastAlarmSent = alarmEngaged;
    }

    // License state — change-detected so Companion's feedback widget
    // doesn't repaint 10×/sec for no reason.
    juce::String state = "pending";
    if      (isLicensedFn())                          state = "licensed";
    else if (isDemoExpiredFn())                       state = "expired";
    else if (isTrialStartedFn())                      state = "demo";
    // else remains "pending" — trial not started yet

    if (state != lastLicenseState)
    {
        (void) sender.send (kPatLicenseState, state);
        lastLicenseState = state;
    }

    // Knob feedbacks — on-change so static knobs don't flood the wire.
    // APVTS::getRawParameterValue returns an atomic-backed pointer to
    // the real parameter value (not the 0..1 normalised view), which is
    // what the Companion module wants to render.
    for (int i = 0; i < kNumKnobs; ++i)
    {
        if (auto* raw = apvts.getRawParameterValue (kKnobs[i].paramId))
        {
            const float v = raw->load (std::memory_order_relaxed);
            if (! std::isfinite (v))
                continue;

            float reported = v;
            if (std::strcmp (kKnobs[i].paramId, "truePeak") == 0)
                reported = mkc::TruePeakCeilings::dbFromIndex ((int) std::lround (v));

            const bool firstSend = std::isnan (lastKnobValues[i]);
            if (firstSend || std::abs (reported - lastKnobValues[i]) >= kKnobEpsilon)
            {
                (void) sender.send (kPatKnobs[i], reported);
                lastKnobValues[i] = reported;
            }
        }
    }
}

void OscBridge::oscMessageReceived (const juce::OSCMessage& message)
{
    // MessageLoopCallback guarantees this fires on the message thread
    // — safe to drive APVTS / call setValueNotifyingHost from here.
    if (message.isEmpty()) return;

    const auto address = message.getAddressPattern().toString();
    const auto value   = readFloatArg (message[0]);
    if (! value) return;     // unsupported arg type (string, blob, etc.)

    // Bypass is the only inbound address that lives outside the knob
    // table, since APVTS hosts it under id "bypass" but Companion talks
    // to /bypass at the surface root for readability.
    if (address == kAddrBypass)
    {
        setBypassFn (*value > 0.5f);
        return;
    }

    // Generic knob write — /ll/1/knob/<name> → APVTS by table lookup.
    // Same table the outbound timer uses for feedback, so Companion
    // subscribes and writes the same address. Companion sends real
    // values (e.g. -16.0 for Target LUFS); we convert through the
    // parameter's NormalisableRange so non-linear knobs (skew, log
    // scales) map correctly. setValueNotifyingHost takes 0..1 and
    // clamps internally — the explicit jlimit is belt + braces against
    // out-of-range encoder values from a misconfigured Companion button.
    for (int i = 0; i < kNumKnobs; ++i)
    {
        if (address == kKnobs[i].address)
        {
            if (auto* p = apvts.getParameter (kKnobs[i].paramId))
            {
                float write = *value;
                if (std::strcmp (kKnobs[i].paramId, "truePeak") == 0)
                    write = (float) mkc::TruePeakCeilings::indexFromDb (*value);

                const float norm = p->getNormalisableRange().convertTo0to1 (write);
                // Bracket the write in a change gesture so touch/latch automation
                // hosts (Logic AU touch, Cubase/Nuendo VST3 write, Live) register
                // the parameter as touched and let the Companion move win over an
                // existing lane instead of ignoring or instantly reverting it.
                p->beginChangeGesture();
                p->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, norm));
                p->endChangeGesture();
            }
            return;
        }
    }
}

void OscBridge::oscBundleReceived (const juce::OSCBundle& bundle)
{
    // TouchOSC (and several OSC libraries in timed/batched send modes) wrap
    // every send in a #bundle. JUCE hands plain listeners the bundle whole and
    // does NOT unpack it, so recurse into each element and route messages
    // through the same path a bare message would take. Depth-capped so a
    // crafted nested bundle cannot blow the message-thread stack (same class
    // of guard as setStateInformation's XML nesting pre-scan).
    unpackOscBundle (bundle, 0);
}

void OscBridge::unpackOscBundle (const juce::OSCBundle& bundle, int depth)
{
    constexpr int kMaxBundleDepth = 32;
    if (depth >= kMaxBundleDepth)
        return;

    for (const auto& element : bundle)
    {
        if (element.isMessage())
            oscMessageReceived (element.getMessage());
        else if (element.isBundle())
            unpackOscBundle (element.getBundle(), depth + 1);
    }
}

} // namespace mkc
