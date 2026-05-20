---
title: Livestream Leveler — Manual
version: v1.0
description: Bumper-bowling for live stream feeds. Holds the loudness target without mangling tone.
---
# Livestream Leveler · v1.0.0

*Get consistent audio for your livestream listeners no matter what's happening in the room without squashing the life out of your mix - with one knob.*

While you mix FOH, Livestream Leveler helps you wrangle:
- Get Turnt Church Music --> quiet pastoral prayer
- Corporate Keynote pin-drop moment --> Enter Sandman Walk-On Stinger
- WAY TOO EXCITED ANNOUNCEMENT GIRL --> way too many charts guy

**Five stages, one signal chain.**
- Input Trim gets your levels in the ballpark and sets the plugin up to succeed.
- Automatic Gain Control guides your audio levels towards your loudness target while optimizing for *perceived level* (hence the Dialog Bias knob, explanation below).
- Vari Comp adapts parameters on the fly to retain punch while smoothing out your mix in vari-mu style.
- Vari Sat blends in subtle tube saturation to help low end pop on small speakers.
- True-peak limiter = black knight at the end - no clips shall pass. 

---
## Contents

- [Install & activate](#install--activate)
- [Quick start](#quick-start)
  - [One Knob mode](#one-knob-mode)
  - [Two anchors](#two-anchors)
- [The interface](#the-interface)
- [Automatic Gain Control](#automatic-gain-control)
  - [Input Trim](#input-trim)
  - [Target LUFS](#target-lufs)
  - [Range](#range)
  - [Pull](#pull)
  - [Speed](#speed)
  - [Floor](#floor)
  - [Dialog Bias](#dialog-bias)
- [Vari Vibe & Limiter](#vari-vibe--limiter)
  - [Vari Mode pill](#vari-mode-pill)
  - [Vari Comp](#vari-comp)
  - [Vari Sat](#vari-sat)
  - [True Peak](#true-peak)
- [Master EQ](#master-eq)
  - [Low](#low)
  - [Mid](#mid)
  - [High](#high)
- [Reading the meters](#reading-the-meters)
- [Header buttons](#header-buttons)
- [Presets](#presets)
- [Specifications](#specifications)
- [Licensing & activation](#licensing--activation)
- [Support](#support)
- [Acknowledgments](#acknowledgments)

---

> **Signal flow.**
>
> ```
> Input Trim → AGC → Vari Comp → Vari Sat → True Peak Limiter
> ```
>
> **Input Trim is a static landing gain.** Set the plugin up to succeed by getting inputs levels in the ballpark. Use the target (coral) section for music, video rolls, and walk on tracks. Use the dialog (sage) section for dialog.
> 
>**AGC drives long-term loudness, but also absorb erratic changes like a champ.** The detector circuit can distinguish between dialog and music content and pairs with the Dialog Bias control to offset dialog vs music levels so they are the same perceived level (which means dialog usually sits ~7LU *below* a full band on a chorus or a big video roll).
> 
> **Vari Comp does the dynamics side of the vari-mu story; Vari Sat does the harmonic side.** The same dialog-bias signal drives *both* Vari Comp and Vari Sat — the comp's detector parameters blend between music and dialog tunings, and the saturator's input spectrum tilts toward the upper mids on dialog so the harmonics it generates fall in the vocal-presence band.
> 
> **The True Peak limiter is the brickwall.** Loud snare hits, presenters clapping into their lavs, dropped mics. Nothing will make your livestream clip.

---

## Install & activate

1. Run the installer from the `.dmg` (macOS) or `.exe` (Windows). AU and VST3 land in the standard system locations; a Standalone app installs to `/Applications` (or `Program Files`).
2. Restart your DAW or rescan plugins. Livestream Leveler shows up under **Michael Curtis**.
3. On first launch, an activation overlay appears. Paste the license key from your purchase email (`MKCL-…`) and hit Enter. Activation sticks per machine across every plugin instance and project.
4. The plugin boots in **One Knob mode** — only Input Trim is shown, every other knob is parked at factory defaults under the hood, and the right side is a big Gain Activity spark trace so you can see what the AGC is doing. Toggle the **ONE KNOB** pill in the header any time to reveal the full control set.

> Don't have a key yet? Open the plugin without one and it runs the full chain for 30 minutes per session in **Demo mode**. After the timer expires, audio passes through unprocessed until you activate — live feeds never go silent. Click the pulsing **ACTIVATE** pill in the AGC banner any time to jump to the overlay.

---
### One Knob mode

The plugin boots with the **ONE KNOB** pill engaged in the header — every parameter except Input Trim is parked at the factory defaults and hidden, and the right side of the editor becomes a single large *Gain Activity* spark trace showing what the AGC has been doing over the last 8 seconds.

This is the recommended starting place. The defaults are tuned to sound great on most live program; for the majority of broadcasts the only adjustment that matters is the one anchor — landing Input Trim so the AGC has the right range to work in. Watch the Gain Activity panel: short coral excursions = the AGC catching loud moments, brief sage excursions = the AGC lifting quiet ones, a long flat line = the trim is right and the chain is happy.

Toggle the **ONE KNOB** pill off to reveal the full editor. Toggling it back on prompts before resetting every parameter to factory defaults, because the promise of One Knob mode is "the defaults are what's under the hood."

> **What's still adjustable in One Knob mode:** Input Trim (the one knob), Bypass, and the Show-mode Lock. The Target and Floor markers on the LUFS bar are locked down so the underlying defaults stay defaults.

![[one-knob-ui.jpg]]
### Quick Start

> ADD QUICKSTART VIDEO

Livestream Leveler is bumper bowling — it keeps things from going off the edges, but it's not a fix-everything. The engineer's job is to deliver a stream-ready feed; the plugin's job is to catch the edges. Two "anchors" (TRGT and DBIAS) get you there:

1. Run Livestream Leveler as a standalone app and use the Options menu to select your IO or host the VST/AU in a DAW of your choice (GigPerformer, SuperRack Performer, Live Professor, etc.)
2. Play a big chorus, video roll, or walk on stinger at *show level* in your venue and use Input trim knob to get your incoming levels to land in the shaded coral part of the input trim inner circle meter. You will see the tan inner circle meter move as levels change.
3. 
4. ---
5. Dialog or Music only

---

## The Interface (Full Editor)

![Livestream Leveler plugin interface — header bar with preset selector and One Knob / Lock / Bypass pills, meters panel on the left showing IN/OUT LUFS and AGC/DBIAS/LIM/PEAK columns, AGC knob row (Input Trim, Target LUFS, Range, Pull, Speed) with VOX pill, Dialog Bias and Floor beneath, and Vari Vibe & Limiter panel with Vari Comp, Vari Sat, and True Peak.](screenshots/main-ui.jpg)

---

## Automatic Gain Control

Everything that shapes how the AGC behaves: where to land it, how far it's allowed to swing, how fast it chases, when it should stop chasing, and how voice-aware it gets.

### Input Trim

*Range: −24 to +24 dB · default 0*

Static gain at the front of the chain. Lands the program in the AGC's working range before fine-tuning takes over.

**Inner-ring meter.** Mirrors the LUFS bar's TRGT and DBIAS lines at higher resolution — fill starts empty at the CCW endpoint and sweeps clockwise as IN-side LUFS rises. Coral wash at **1:30** is the TRGT zone (±1.5 LU); sage wash at **10:30** (at default DBIAS) is the dialog landing zone. Land the fill in coral while music plays; the dialog send should bring the fill to sage when the presenter speaks. Asymmetric scale — 90° per 7 LU on both sides, with TRGT anchored at 1:30 so the low side gets twice the arc of the high side. Sage **LOW** pulses below −14 LU off target, coral **HOT** above +7 LU.

### Target LUFS

*Range: −32 to −8 LUFS · default −14*

The loudness the AGC drives toward — the "where I want this to land" knob. The coral **TRGT** line on the LUFS meter shows where it sits. `−14 LUFS` is a common streaming target.

Drag the TRGT line directly on the meter for a faster setup.

### Range

*Range: 0 to 10 · default 10*

How far the AGC is allowed to move. Single magnitude knob that scales boost authority and cut authority together — boost tops out at +12 dB, cut at −24 dB. Cut is given more depth on purpose: amplifying a noise floor while chasing target is worse than ducking a loud one.

The inner ring is a bidirectional live-GR meter — sage clockwise = boost, coral counter-clockwise = cut. White ticks mark the user's current cap (Range × the AGC's full authority); fill rises to meet the tick when the AGC is using everything Range allows. Faint ghost arcs underneath the solid fill show what the AGC *would have* applied if Pull were 10 — the visible gap is the throttle Pull is currently holding back.

**10** (default) is full broadcast authority — what most program wants. **5** halves it (+6 / −12). **0** freezes the AGC entirely, useful for A/B-ing the rest of the chain.

### Pull

*Range: 0 to 10 · default 7*

How forcefully the AGC pulls toward the target. Range is *how far* it can move; Pull is *how hard*. **0** floats freely; **10** locks tight. Default 7 (70%) handles most material — pull it down on dynamic music, push it up on conference / podcast feeds.

**Activity glow.** The inner disc lights up with a soft radial gradient proportional to `|GR|` — bright when the AGC is applying a meaningful correction, dim when the gain is steady. The colour is sign-aware: coral while the AGC is cutting, sage while boosting, so you can read "which direction is the leveler leaning right now" from across the room.

### Speed

*Range: 0 to 10 · default 5*

Maps to the AGC's attack and release.

- **0** — program-brick: 5 s attack, 8 s release.
- **10** — responsive: 200 ms attack, 700 ms release.

Higher chases faster, lower is smoother. 5 is a good neutral.

**Motion glow.** The inner disc brightens as the AGC's gain is changing fast — a coral / sage radial gradient driven by `|d(GR)/dt|`. Same sign-aware colouring as Pull. Speed shows *rate* of correction; Pull shows *depth*. Together the two glows give you a live read on the AGC's activity at a glance.

**VOX pill.** Below the Speed knob's value text. Click `VOX` and the processor swaps Speed's mapping for a fixed fast pair (80 ms attack, 250 ms release — meaningfully quicker than Speed = 10) and forces Vari Comp into Dialog mode regardless of the AUTO / MUSIC / DIALOG selector. The Speed outer arc dims to show its value isn't currently driving anything; your knob position and Vari Mode setting are non-destructively overridden and snap back when you click off. Use it for vocal-up moments where the AGC needs to ride a phrase tightly without committing the whole session to fast speeds.

### Floor

*Range: −60 to −20 LUFS · default −55*

LUFS level below which the AGC stops chasing. Prevents the leveler from boosting silence and noise floors. The sage tint in the LUFS bar shows when the floor is active; drag the **FLOOR** marker to set it directly on the meter.

*This is a safety net for silence, not a noise gate in the dynamics sense.* On most live program the input never gets quiet enough to trip it, so the floor sits idle by design. It only fires during dead silence between sets, comms drops, or pre-show — when you don't want the AGC pulling +12 dB on a noise floor.

### Dialog Bias

*Range: 0 to 10 LU · default 7*

When the detector hears spoken dialog, this lowers the effective LUFS target by up to N LU. Keeps a presenter from perceptually punching over the music or crowd bed at the same measured loudness. The same signal drives Vari Comp's detector lerp and Vari Sat's spectrum tilt — when this engages, the whole vari section shifts toward dialog tuning together.

The dashed sage **DBIAS** line on the LUFS meter shows where dialog is being steered. The **DBIAS** column meter shows the live amount of bias actually being applied.

---

## Vari Vibe & Limiter

The tonal half of the chain. The Vari Mode pill — sitting between Vari Comp and Vari Sat — controls both knobs in lockstep so dialog and music get coherent treatment instead of one piece of the chain dragging behind.

### Vari Mode pill

> **AUTO · MUSIC · DIALOG.** Click to cycle. **AUTO** (bicolour A/U coral, T/O sage) lets the leveler's voice detector decide how much to bias toward dialog. **MUSIC** (coral) forces the music endpoint regardless of detection. **DIALOG** (sage) forces the dialog endpoint. The VOX pill engages DIALOG automatically while it's on. The pill colour-codes the GR meter on Vari Comp and the saturation glow on Vari Sat — both flip together as the system shifts.

### Vari Comp

*Range: 0 to 10 · default 5.0*

A single dual-detector compressor with a target-relative threshold. Inside, a peak detector and an RMS detector run in parallel on a sidechain HPF'd at 60 Hz (music) or 250 Hz (dialog); their envelopes blend based on the program's running crest factor (sparse → peak-led, dense → RMS-led). The result feeds a soft-knee gain computer with GR-tracking auto-makeup and a +1.5 dB baseline lift.

What the leveler's voice detector controls isn't a crossfade between two comps — it's a coordinated modulation of the single comp's detector parameters. As dialog confidence rises, the HPF corner climbs from 60 → 250 Hz, peak attack tightens from 6 → 1 ms, RMS release shortens from 400 → 180 ms, and the blend gets pulled RMS-ward. The transition is smooth — there's no audio-level crossfade artifact.

The threshold scales with Target LUFS, so the comp's engagement character stays consistent regardless of which loudness target you've picked. A low-frequency surge detector (kick / sub above −15 dBFS, LF / wideband peak ratio > 0.35) snaps the comp back to music character in 10 ms — so a presenter intro followed immediately by a hard-hitting walk-on track lands on music tuning regardless of bias state.

**Peak-hold trail.** The inner-ring GR meter leaves a Kotelnikov-style lighter trail above the live fill: instant attack on a higher GR, 0.5 s hold, 1.5 dB/s decay. The fill itself shows live GR; the trail shows where it just was.

The knob's outer arc stays tan; the inner ring's colour lerps coral → sage tracking how much dialog modulation is currently active.

**0** is effectively bypass. **5** (default) is moderate program-dependent leveling. **10** is aggressive broadcast squish.

### Vari Sat

*Range: 0 to 10 · default 3.0*

Asymmetric saturator after Vari Comp. Adds 2nd harmonic so the perceived bass survives translation to phones, laptops, and car dashboards that can't reproduce the fundamental — same psychoacoustic mechanism behind RBass, Maxx Bass, and Renaissance Bass. The downstream limiter catches anything that overshoots, so this stage doesn't need its own peak ceiling.

**Dialog spectrum tilt.** The same dialog-bias signal that retunes Vari Comp also tilts the saturator's input spectrum. As the system leans toward dialog, a low-shelf cut (up to −6 dB below ~1.5 kHz) is applied to the shaper's input — drive itself stays at full strength either way, but the harmonics get weighted toward the upper mids. Net: low-end thickening backs off on voice content, vocal presence comes up. On music passages the cut returns to zero and the saturator runs as before.

The inner-disc saturation glow is sign-aware: coral while the system is in music tuning, sage while in dialog. Brightness scales with the residue magnitude — bright on heavy program, near-dark on transparent settings.

**0** is fully bypassed. **3** (default) is a gentle 2nd-harmonic add that's transparent on voice. **10** is the maximum asymmetric shape.

*Vari Sat is by design a tonal enhancement, not a transparent stage.* The 2nd harmonic of a 60–80 Hz fundamental lands at 120–160 Hz, which can mask the natural low-mid character of dense instruments. If you hear the low mids feel weaker than expected, drop Vari Sat to 1–2 or 0 — the rest of the chain is unchanged.

Saturation drive scales inversely with Target LUFS, so the relative shaping stays consistent regardless of where you've set the loudness target.

### True Peak

*Range: −6 to −0.5 dB · default −1*

Brickwall ceiling. Output never exceeds this — measured in true-peak (per ITU-R BS.1770-4 Annex 2 inter-sample peak detection), not just sample peak. `−1.0 dBTP` is a safe default for most streaming destinations.

---

## Master EQ

A clean three-band EQ in a collapsible drawer below the main panel. Click the **MASTER EQ** tab to pop it open; click it again to close. Collapsed, the tab shows a sage dot whenever any band is non-flat — so you know the EQ is doing something without opening it.

In the chain it sits **after the AGC, before Vari Comp** — so it shapes tone going into the dynamics and the limiter, the way an EQ feeds a compressor on a console. It deliberately stays clear of the loudness detector, so EQ moves never fight the leveler.

This is a transparent EQ — RBJ biquads, no saturation or "analog" color. At 0 dB every band is a true bypass. Coefficients glide on a ~20 ms smoother, so you can ride a band live mid-show with zero zipper.

Each band has a **gain** knob (±6 dB — coral in peak/narrow mode, sage in shelf/wide), a continuous log-swept **frequency** knob (tan, matching the Vari knobs), and a **mode pill** between the two readouts.

### Low

*Gain ±6 dB · frequency 30 Hz – 1 kHz · default 80 Hz*

Low shelf by default. The **SHELF / PEAK** pill flips it to a peaking bell (Q 0.7) for tighter low-end work. Sub-warmth to mud control, depending on where you park the frequency.

### Mid

*Gain ±6 dB · frequency 100 Hz – 10 kHz · default 400 Hz*

Parametric bell, always. The **WIDE / NARROW** pill sets the Q — wide (0.7) for broad tone shaping, narrow (2.0) for tighter problem-solving. Boxiness through presence and intelligibility.

### High

*Gain ±6 dB · frequency 500 Hz – 16 kHz · default 8 kHz*

High shelf by default. The **SHELF / PEAK** pill flips it to a peaking bell (Q 0.7). Air and sheen — or a focused presence lift in peak mode.

---

## Reading the meters

### LUFS bar

*Cream fill, −60 to 0, split IN | OUT*

Short-term loudness (3 s integration), split into two halves on the same scale:

- **IN** (left half) — post-Input-Trim, pre-AGC. What you're feeding the chain. Adjust Input Trim to land this on TRGT.
- **OUT** (right half) — post-chain. What's leaving the plugin. With Input Trim set right and DBIAS doing its job, OUT sits near TRGT regardless of what IN is doing.

Three markers span both halves so the eye can trace each line across:

- **TRGT** (coral) — where you want the loudness to land. Drag to set.
- **FLOOR** (sage) — floor level; brightens when active. Drag to set.
- **DBIAS** (dashed sage) — where dialog is steered (target − Dialog Bias).

### Input Trim ring

*Cream fill on tan knob*

A higher-resolution mirror of the LUFS bar's TRGT and DBIAS lines, mapped onto the Input Trim knob's inner ring. Cream fill walks clockwise from the CCW endpoint as IN-side LUFS rises.

- **Coral wash at 1:30** — TRGT zone (±1.5 LU). Land the fill here while music plays at show level.
- **Sage wash at 10:30** (at default DBIAS) — DBIAS zone (±1.5 LU). The wash moves with the DBIAS knob; at DBIAS=7 it sits 90° CCW of TRGT.
- **LOW** (sage glow + pulse) — fires when IN is more than 14 LU below TRGT. The fill is empty and you need more level.
- **HOT** (coral glow + pulse) — fires when IN is more than 7 LU above TRGT. The fill is pegged and the chain is being asked to cut hard.

Asymmetric on purpose: the low side has twice the angular resolution of the high side, because that's where the work happens.

### AGC

*Sage up / coral down*

Live loudness gain. Boost zone (above target) and cut zone (below target) are outlined; fill grows toward the actual amount being applied.

### DBIAS

*0 to 10 LU*

Current dialog-bias amount. Stays at 0 on music, rises into dialog content.

### LIM

*0 to 12 dB*

True-peak limiter gain reduction. If this is constantly active, lower Target LUFS, pull Vari Comp down, or raise the True Peak ceiling — whichever fits the source.

### PEAK

*−24 to 0 dBFS*

Output sample peak with hold. Coral if it crosses 0 dBFS — should never happen since the limiter sits in front, but worth watching.

### M / S readouts

*−inf to 0 LUFS*

The two big numbers below the meters. **MOMENTARY** is 400 ms — fast, for catching how loud a moment feels. **SHORT TERM** is 3 s — operator reference, what the LUFS bar is showing.

### AGC sparkline

*8 s of history*

The horizontal chart in the AGC panel's empty area shows the last 8 s of leveler GR — coral columns descending below the centre line for cut moments, sage columns rising above for boost. End caps frame the full GR range. Quick visual answer to "what has the AGC been doing for the last few seconds."

---

## Header buttons

### BYPASS

Toggles processing. The chain keeps running internally so detectors stay warm and the bypass crossfade doesn't pop on toggle. Output is bit-perfect dry when bypassed.

### LOCK / Show Mode

Click to lock every interactive control on the panel — knobs, both pills, Bypass, the preset selector. Engaged state shows a teal-filled `LOCKED` pill; controls dim to ~55% alpha and stop responding to mouse. Marker drags on the LUFS meter (TRGT, FLOOR) are gated too.

Use it during a live show to prevent accidental bumps. Click again to release. State is editor-local and resets when you reopen the plugin — start each session unlocked, re-engage when the show goes live.

### Preset selector

Dropdown anchored just left of the mkc logo in the header. The factory bank ships with `Start Here`, `Andy's Dialog Bus`, `Broadcast -24 Dialnorm`, `Safe Corporate Records`, and `LOUD AND PROUD`. The menu also exposes **Save As…**, **Rename…**, and **Delete** for user presets, plus a *Reveal User Presets Folder* shortcut. User presets live at `~/Library/Audio/Presets/Michael Curtis/Livestream Leveler/` as plain `.preset` XML files — share them by attaching the file to an email.

In One Knob mode the bar is visible but greyed out and reads `Start Here` to confirm you're on factory defaults. Toggle One Knob off to switch presets.

---

## Presets

### Start Here

The factory default. The "land Input Trim and walk away" preset — tuned to sound great on most live program. Target −14 LUFS, full Range, Pull 7, Speed 5. This is what One Knob mode uses.

### Broadcast −24 Dialnorm

For traditional broadcast workflows. Target −24 LUFS to hit ATSC A/85 dialnorm. Conservative on Vari Sat so the recording stays clean for downstream processing.

### Safe Corporate Records

Archival capture for corporate shows nobody's riding live. Range and Pull pulled back so the AGC stays gentle. Good when the recording is the deliverable.

### LOUD AND PROUD

Modern streaming loudness with character. Higher Vari Comp and Vari Sat, faster Speed. Use it on music-forward content — concert streams, walk-ons, festival feeds.

### Andy's Dialog Bus

Built around a podcast / keynote / sermon dialog bus. Vari Mode DIALOG, Dialog Bias engaged, comp leaning RMS. Drop it on a vocal subgroup and ride the desk.

---

## Specifications

| | |
|---|---|
| Formats | AU, VST3 (macOS & Windows), Standalone |
| Channel configs | Stereo |
| Sample rates | 44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz |
| Bit depth | 64-bit internal, host-controlled output |
| Latency | True-peak limiter lookahead only — sub-2 ms at 48 kHz |
| Loudness measurement | ITU-R BS.1770-4 (K-weighted), momentary & short-term |
| True-peak detection | ITU-R BS.1770-4 Annex 2 inter-sample peak |
| System requirements | macOS 11+ (Apple Silicon & Intel), Windows 10+ (x64) |
| Activation | Per-machine license, offline activation supported |

---

## Licensing & activation

**Activation is per machine.** Enter your key once and every plugin instance and project picks it up automatically — stored at `~/Library/Application Support/StreamLeveler/license.key` on macOS, `%APPDATA%\StreamLeveler\license.key` on Windows.

**Demo mode.** Open the plugin without a key and it runs the full chain for 30 minutes per session — a coral `DEMO / MM:SS REMAINING` readout appears under the title. When the timer expires, audio passes through unprocessed until activated; live feeds never go silent. Click the pulsing **ACTIVATE** pill in the AGC banner any time to open the activation overlay early.

**Seat count.** Each license includes multiple machine seats (shown in the LICENSED tag in the header, e.g. *3 of 5*). Deactivate a machine from your account page at [producedbymkc.com](https://producedbymkc.com) to free up a seat.

---

## Support

Found something weird, have a workflow question, or want to request a feature? Email [michael@producedbymkc.com](mailto:michael@producedbymkc.com). For bug reports, include:

- Host (DAW + version + macOS / Windows version)
- What the chain looked like before / after
- A short audio example if you can capture one

Updates are pushed through the same installer — check [producedbymkc.com](https://producedbymkc.com) for the latest build.

---

## Acknowledgments

Portions of the Vari Comp and Vari Sat DSP are adapted from the excellent work of Chris Johnson (see [airwindows.com](https://www.airwindows.com/)), who has licensed and released his source code under the following MIT License:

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

*Livestream Leveler · v1.0*
*© 2026 Michael Curtis · [producedbymkc.com](https://producedbymkc.com)*
