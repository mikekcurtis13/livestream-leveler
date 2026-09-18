---
title: Livestream Leveler — Manual
version: v1.0.11
description: Bumper-bowling for live stream feeds. Holds the loudness target without mangling tone.
---
# Livestream Leveler · v1.0.11

*Get consistent audio for your livestream listeners no matter what's happening in the room — without squashing the life out of your mix.*

While you mix FOH, Livestream Leveler helps you wrangle:
- Get Turnt Church Music --> quiet pastoral prayer
- Corporate Keynote pin-drop moment --> Enter Sandman Walk-On Stinger
- WAY TOO EXCITED ANNOUNCEMENT GIRL --> way too many charts guy

**Three knobs, one job.** Input Trim lands the source, Target LUFS says where the feed should sit, and Voice Bias keeps a person out front from perceptually shouting over the band. Everything else — the adaptive compressor, the saturation stage, the true-peak limiter — is tuned under the hood and just works.

---
## Contents

- [Install & activate](#install--activate)
- [Quick start](#quick-start)
- [The three knobs](#the-three-knobs)
  - [Input Trim](#input-trim)
  - [Target LUFS](#target-lufs)
  - [Voice Bias](#voice-bias)
- [Content mode](#content-mode)
- [Under the hood](#under-the-hood)
- [Reading the meters](#reading-the-meters)
- [Learn](#learn)
- [Bypass & Show Mode](#bypass--show-mode)
- [Demo & activation](#demo--activation)
- [Standalone notes](#standalone-notes)
- [OSC / Bitfocus Companion](#osc--bitfocus-companion)
- [Specifications](#specifications)
- [Troubleshooting & support](#troubleshooting--support)
- [Acknowledgments](#acknowledgments)

---

## Install & activate

1. Run the installer from the `.dmg` (macOS) or the Windows setup `.exe`. The macOS installer puts AU/VST3 in the standard system locations and the Standalone app in `/Applications`; the Windows installer puts the app in Program Files and the VST3 in the common VST3 folder.
2. Restart your DAW or rescan plugins. Livestream Leveler shows up under **Michael Curtis**.
3. Have your license key handy — it's the `MKCL-…` code in your purchase email. Click the **ACTIVATE** pill in the plugin, paste the key, and hit Enter. Activation contacts the activation server once, then sticks per machine across every plugin instance and project. You need a brief internet connection for activation and deactivation; audio processing never does.

> Don't have a key yet? Insert the plugin without one and you'll see a **Start 14-day trial** prompt. The clock starts only when you click it — full processing for 14 days after that. Until you start (or activate), audio passes through unprocessed so live feeds never go silent. See [Demo & activation](#demo--activation).

> **Standalone first launch:** the app starts with audio input muted to prevent accidental speaker feedback. Pick your input/output device from **Options → Audio/MIDI Settings**, then click **Unmute Input** when your routing is safe. See [Standalone notes](#standalone-notes).

---

## Quick start

The defaults are tuned to sound great on most live program. Setup is three moves:

1. **Insert it on the stream bus** (or open the standalone app in the stream path).
2. **Click Learn and play a medium chorus** — typical full-band energy, not a sparse verse and not the peak bridge. Learn listens for about 10 seconds and sets Input Trim so that chorus lands on target. Keep your hands off the trim knob while it listens. A bigger bridge can sit a couple of dB over −14; the AGC contains it and lifts what needs it.
3. **Set Target LUFS** for your destination — `−14 LUFS` is a common streaming target, and it's the default. Drag the coral **TRGT** line on the meter or turn the knob.

That's the whole setup. Leave **Content mode** on **Mixed** for a feed that has both voice and music. For a voice-only stream pick **Voice**; for music-only pick **Music** — Voice Bias is pinned off in those modes so you don't have to think about it.

Before the show goes live:

- Watch the **Gain Activity** panel while a bigger chorus or bridge plays. Short coral dips = the AGC catching the loud bits, brief sage lifts = it pulling up quiet ones. Coral working there is the trim doing its job.
- Turn on **LOCK** once the show is set. It keeps casual clicks from moving controls mid-stream while leaving the audio path running.

Livestream Leveler is bumper bowling — it keeps the feed off the edges, but it's not a fix-everything. The engineer's job is to deliver a stream-ready feed; the plugin's job is to catch the edges.

---

## The three knobs

### Input Trim

*Range: −24 to +24 dB · default 0*

Static gain at the front of the chain. Sets how hot the source hits the AGC — land the program in the leveler's working range and everything downstream has an easy night. The **Learn** pill under this knob will set it for you from real program (see [Learn](#learn)).

**Inner-ring meter.** The ring around the knob mirrors the LUFS bar at higher resolution — the cream fill sweeps clockwise as IN-side loudness rises. Aim the fill at the **coral wash** (the TRGT zone) on a medium chorus, and the **sage wash** (the voice zone) while a person is out front. A bigger chorus or bridge can run past coral; that's intended. A sage **LOW** pulse means the input is far under target and needs more level; a coral **HOT** pulse means the fill is pegged and the chain is being asked to cut hard.

**Anchoring by hand.** If you'd rather set it manually: while a **medium chorus** plays, adjust Input Trim until the **IN half of the LUFS bar** sits on the coral TRGT line. Let a bigger bridge run a couple of dB over — the AGC and limiter contain it.

### Target LUFS

*Range: −32 to −8 LUFS · default −14*

The loudness the AGC drives toward — the "where I want this to land" knob. The coral **TRGT** line on the LUFS meter shows where it sits, and you can drag that line directly on the meter for a faster set. `−14 LUFS` is a common streaming target; traditional broadcast delivery often wants `−24`.

The knob's inner ring maps the LUFS scale around the dial: a coral tick marks your target, a teal tick marks the effective voice target (target − Voice Bias), and the fill tracks the live program against both.

### Voice Bias

*Range: 0 to 10 LU · default 7 · active in Mixed mode only*

When the leveler's detector hears a person out front — talking or singing solo — this lowers the effective LUFS target by up to the knob value in LU. Same measured loudness reads perceptually louder on a lone voice than on a full mix — without this, a presenter or an anthem solo punches over the music or crowd bed. At the default 7, that voice is steered about 7 LU below the music target — enough to keep a solo from shouting over the bed without flattening a mix that already has real dynamic range.

In **Voice** or **Music** content mode the knob is greyed out and bias is pinned to 0 — switch back to **Mixed** to adjust it (your Mixed setting is remembered).

The dashed sage **VBIAS** line on the LUFS meter shows the live effective target while a person is detected; the **VBIAS** column meter shows how much bias is actually being applied right now (0 on music, rising into voice). The knob's inner disc fills as the bias engages — full means your knob's full value is in play.

---

## Content mode

A single pill under the Voice Bias knob — click to cycle Mixed → Voice → Music:

| Mode | Use when | Voice Bias | Pill look |
|------|----------|-------------|-----------|
| **Mixed** | Voice and music on the same feed (default) | Live — default 7 | Coral text on sage |
| **Voice** | Voice-only streams — podcasts, sermons, conference feeds | Pinned off | Sage fill |
| **Music** | Music or bed with no solo voice | Pinned off | Coral fill |

Default boot is **Mixed** with the usual knob defaults. The choice is saved with the session, so a voice-only stream reopens voice-only. Mixed also lets the adaptive compressor follow the detector; Voice / Music force the matching compressor character.

---

## Under the hood

The chain is fixed and tuned — nothing here needs (or takes) adjustment, but it helps to know what's working for you:

```
Input Trim → Loudness AGC → Adaptive Compressor → Saturation → True-Peak Limiter
```

- **The AGC** drives long-term loudness toward your target and absorbs erratic swings. Its detector distinguishes a person out front from music (that's what Voice Bias rides on), and a harmonicity gate keeps solo tonal instruments — a flute line, a sustained synth — from being mistaken for voice. It also stops chasing during dead silence, so it never pulls a noise floor up to target between sets.
- **The adaptive compressor** handles short-term dynamics, vari-mu style — its detector tuning shifts between a music character and a voice character based on what the leveler hears, so it keeps punch on the chorus and presence on the voice.
- **The saturation stage** blends in subtle harmonics so the low end still reads on phones, laptops, and car dashboards that can't reproduce the fundamental.
- **The true-peak limiter** is the brickwall at the end — 4× oversampled with about a millisecond of lookahead, catching inter-sample peaks per ITU-R BS.1770-4 Annex 2. Loud snare hits, presenters clapping into their lavs, dropped mics: no clip shall pass.

Because of the limiter's lookahead and oversampling, the plugin reports a few milliseconds of latency to the host, which your DAW compensates automatically.

---

## Reading the meters

### LUFS bar

*Cream fill, split IN | OUT*

Short-term loudness (3 s integration), split into two halves on the same scale:

- **IN** (left half) — post-Input-Trim, pre-AGC. What you're feeding the chain. Adjust Input Trim to land a medium chorus on TRGT; a bigger bridge a couple dB over is correct.
- **OUT** (right half) — post-chain. What's leaving the plugin. With Input Trim set right, OUT sits near TRGT regardless of what IN is doing.

Three markers span both halves:

- **TRGT** (coral) — where you want the loudness to land. Drag to set.
- **VBIAS** (dashed sage) — the live effective target while a person is detected (target − Voice Bias). It appears when the detector engages and fades out when the program returns to music.
- **FLOOR** (sage) — the level below which the AGC stops chasing, so silence and noise floors don't get boosted. Default −50 LUFS. Drag the FLOOR label to the right of the bar (same gutter as TRGT) to set it; it brightens when active, and Gain Activity washes sage behind the AGC lane for the same stretches.

### SHORT TERM / INTEGRATED readouts

The two big numbers below the meters. **SHORT TERM** (sage, 3 s) is the operator's live reference — the same value driving the OUT half of the bar. **INTEGRATED** (coral) is gated integrated loudness per BS.1770-4 — the number streaming platforms actually normalize on. **Click the INTEGRATED half to reset it** at stream start; the clock in its corner shows how much program the number represents. At the end of the night it's your proof of delivery.

### Column meters

- **AGC** — live leveler gain. Sage up = boosting, coral down = cutting.
- **VBIAS** — voice bias currently applied, 0–10 LU. Stays at 0 on music.
- **LIM** — true-peak limiter gain reduction. Occasional flickers are normal; if it's constantly active, the AGC target is asking more than the ceiling allows — lower Target LUFS.
- **PEAK** — output peak with hold. The dashed coral line is the true-peak brickwall. Click **CEILING** on the Gain Activity banner to pick −1.0 to −6.0 dBTP in 0.5 dB steps (default −1).

### Gain Activity panel

The right-hand panel shows the last 8 seconds of gain decomposed by stage: the leveling unit on top (AGC boost/cut, with the compressor's gain reduction banded under its cut curve), the limiter alone below. A light sage wash behind the AGC lane means Floor is holding — the ride is frozen, which is why quiet speech may not be coming up. It's the quick visual answer to "what has the chain been doing?" — and the banner above it carries the clickable ceiling menu and, in trial, the ACTIVATE pill.

---

## Learn

The pill under the Input Trim knob. Click it, play a **medium chorus** — not a sparse verse, not the peak bridge — and it listens for about **10 seconds**, then sets Input Trim so typical level in that window lands where the AGC will settle. A voice soundcheck calibrates against the VBIAS line; music calibrates against TRGT.

Loud moments inside the window, and a bigger bridge after it, should sit a couple of dB over target. That's the point: the AGC brings up what needs it and contains the super loud stuff. A few dB over −14 on a big chorus or bridge is correct.

- Keep your hands off the trim knob while it listens — moving it cancels the pass (your gesture wins).
- Click the pill again to cancel.
- If there was no usable signal in the window, Learn aborts without changing anything.

Learn is the fast path for the whole setup: insert, Learn on a medium chorus, confirm Target, done.

---

## Bypass & Show Mode

### BYPASS

Passes audio through untouched. The chain keeps running internally so the detectors stay warm, and the output is bit-perfect dry (latency-matched) — the crossfade on toggle won't pop.

### SHOW MODE

Click to lock every interactive control — knobs, pills, Bypass, the TRGT drag on the meter. Engaged state shows a filled `SHOW MODE` pill; controls dim and stop responding to the mouse.

Use it during a live show to prevent accidental bumps. Click again to release. Show Mode is editor-local and resets when you reopen the plugin — start each session unlocked, re-engage when the show goes live.

**Show Mode blocks mouse only.** OSC / Bitfocus Companion can still move knobs and Bypass while Show Mode is engaged — that's intentional so a Stream Deck stays usable with the UI locked.

---

## Demo & activation

**Trial mode.** First open shows a **Start your 14-day trial** overlay — the clock does not start until you click it. After you start, the plugin runs **fully featured for 14 days** with a `TRIAL · N DAYS LEFT` readout in the header. When the trial expires, audio passes through unprocessed until you activate; live feeds never go silent. Reinserting the plugin does not reset the clock (the stamp lives in `trial.state`). A corrupt stamp, or deleting `trial.state` while leaving `trial.started` behind, expires the trial rather than minting a new one. Wiping the whole StreamLeveler support folder is a new install. During the trial, the activation overlay only appears when you ask for it (click the **ACTIVATE** pill in the Gain Activity banner) or when the trial runs out.

**Activating.** Your license key is the `MKCL-…` code in your purchase email. Paste it into the activation overlay and hit Enter. The plugin contacts the activation server once, receives a per-machine activation token, and stores both locally — after that, every instance and every project on that machine picks the license up automatically, with no further network access. **Internet is required for activation and deactivation only, never for audio processing.** There is no offline activation path — if the machine can't reach the internet at all, activate it somewhere with a connection first or email support.

**Seats.** Your license covers a set number of machines; the seat status shows in the header tag after activation (e.g. *2 of 2*). To free a seat on a machine you still have, click the licensed header tag and confirm **Deactivate** — that releases the seat on the server and clears the license on that machine (brief internet required). If the machine is gone or you can't open the plugin, email [michael@producedbymkc.com](mailto:michael@producedbymkc.com).

License files live at `~/Library/Application Support/StreamLeveler/` on macOS and `%APPDATA%\StreamLeveler\` on Windows.

---

## Standalone notes

The standalone app is the lowest-variable live path — no DAW between the interface and the leveler.

- **First launch: input is muted** to prevent accidental speaker feedback. Open **Options → Audio/MIDI Settings**, select the show interface, confirm the intended input/output channels, then click **Unmute Input** when routing is safe. The dialog lists input first. It starts in stereo pairs; check **Mono** to pick one input channel and one output channel.
- **Your device selection is pinned.** The stock behavior of most audio apps is to silently fall back to the system default device when an interface re-enumerates or a virtual driver appears — which on a live stream means the leveler quietly ends up on the built-in mic. The standalone app refuses to do that: it holds the device you chose, and changing devices in the Audio/MIDI Settings dialog is the only thing that changes the pin.
- **If the pinned device disappears** (USB unplugged, interface power-cycled), the app goes silent and shows a red device-removed cover instead of following the OS fallback. Plug the device back in and it re-acquires it and resumes automatically.
- Device-lock events are logged to `~/Library/Logs/Livestream Leveler/io-lock.log` (macOS) so a field incident can be diagnosed after the fact.

---

## OSC / Bitfocus Companion

The plugin listens for OSC on **UDP port 9000** and sends feedback to **port 9001**, both on `127.0.0.1` — localhost only, so Companion (or any OSC sender) must run on the same machine. One plugin instance owns the port; a second instance's OSC surface stays inactive.

Inbound (control):

| Address | Value |
|---|---|
| `/ll/1/bypass` | 0 / 1 |
| `/ll/1/knob/inTrim` | dB, −24 to +24 |
| `/ll/1/knob/target` | LUFS, −32 to −8 |
| `/ll/1/knob/voiceBias` | LU, 0 to 10 |
| `/ll/1/knob/floor` | LUFS, −60 to −20 |
| `/ll/1/knob/truePeak` | dBTP: −1.0 to −6.0 in 0.5 steps |

Outbound (feedback, 10 Hz): `/ll/1/agc/gr` (AGC gain, dB, positive = cutting), `/ll/1/meter/lufsS` (short-term LUFS), `/ll/1/meter/limGr` (limiter GR, dB), `/ll/1/alarm/agc` (0/1 — engages when the limiter has been working hard over the last 10 s), and `/ll/1/license/state` (`pending` / `demo` / `licensed` / `expired`). Knob values echo back on change to the same `/ll/1/knob/…` addresses.

Values are plain floats (int accepted inbound) in real units, not normalized.

---

## Specifications

| | |
|---|---|
| Formats | macOS: AU, VST3, Standalone · Windows: VST3, Standalone |
| Channel configs | Mono or stereo in / matching out |
| Sample rates | 44.1 – 192 kHz (runs at the host rate) |
| Internal processing | 32-bit float |
| Loudness measurement | ITU-R BS.1770-4 (K-weighted): short-term, gated integrated |
| True-peak limiting | 4× oversampled, inter-sample peaks per BS.1770-4 Annex 2 |
| Host-mappable parameters | Input Trim, Target LUFS, Floor, Voice Bias, Ceiling (−1 to −6 dBTP) |
| Latency | A few milliseconds (limiter lookahead + oversampling), reported to the host and compensated automatically |
| System requirements | macOS 10.15+ (Apple Silicon & Intel, universal) · Windows 10+ (x64) |
| Activation | Per-machine license (`MKCL-` key); brief internet for activation and deactivation — never for audio |
| Demo | Opt-in 14-day trial; passes audio through until you start, and again after expiry |

---

## Troubleshooting & support

**The OUT meter won't reach my target.** The input is probably landing too low — run **Learn** on a medium chorus, or raise Input Trim until the IN half of the LUFS bar sits on TRGT during typical full-band program. Bigger choruses and bridges can sit a few dB over; that's intended.

**Voice sounds quiet compared to the music.** That's Voice Bias doing its job — a lone voice at the same measured loudness reads perceptually louder, so it's seated below the music target on purpose. If you genuinely want voice at the full target (voice-only stream), set Voice Bias to 0.

**Quiet speech isn't coming up.** Look at Gain Activity. A sage wash behind the AGC lane means Floor is holding the ride. Drag FLOOR down (default is −50 LUFS) until the wash clears on that speech — if the wash is there, the loop isn't allowed to boost.

**The LIM meter is always working.** Your target is asking for more level than the true-peak ceiling allows on this material. Lower Target LUFS.

**Standalone shows a red screen.** The pinned audio device disappeared. Reconnect it and the app resumes automatically, or pick a different device in Options → Audio/MIDI Settings.

**Standalone is silent on first launch.** Input starts muted by design — click **Unmute Input** after confirming your routing.

**Activation fails.** Check the key is the complete `MKCL-…` string from your purchase email and that the machine has an internet connection for activation (and for deactivation if you're releasing a seat). Still stuck? Email support.

Found something weird, have a workflow question, or want to request a feature? Email [michael@producedbymkc.com](mailto:michael@producedbymkc.com). For bug reports, include:

- Host (DAW + version + macOS / Windows version)
- What the chain looked like before / after
- A short audio example if you can capture one

Updates are pushed through the same installer — check [producedbymkc.com](https://producedbymkc.com) for the latest build.

---

## Acknowledgments

Portions of the compressor and saturation DSP are adapted from the excellent work of Chris Johnson (see [airwindows.com](https://www.airwindows.com/)), who has licensed and released his source code under the following MIT License:

```
MIT License

Copyright (c) 2018 Chris Johnson

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

If you mix audio for a living and you've benefited from Chris's code or videos, **[support him on Patreon](https://www.patreon.com/airwindows)**.

---

*Livestream Leveler · v1.0.11*
*© 2026 Michael Curtis · [producedbymkc.com](https://producedbymkc.com)*
