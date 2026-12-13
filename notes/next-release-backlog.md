# Next Release Backlog

Items collected during beta + planning. Roughly ordered easy → hard.

## 1. Standalone crashes on Bluetooth MIDI click (Jesse Stern, v0.7.2 beta)

Clicking the **Bluetooth MIDI** button inside the JUCE standalone's
Audio/MIDI settings dialog (opened via the AUDIO I/O button in the
header) immediately crashes the app.

**Root cause (confirmed):** macOS terminates any process that tries
to access Bluetooth without declaring the intent up front. The
standalone is missing both:
- `NSBluetoothAlwaysUsageDescription` in `Info.plist`
- `com.apple.security.device.bluetooth` entitlement in
  `resources/installer/entitlements/standalone.entitlements`

JUCE's audio settings dialog opens the BLE MIDI scanner the instant
the button is clicked, which trips the OS termination path before
JUCE can prompt the user.

**Status:** fixed for the current release by declaring the permission
and entitlement. The built standalone's `Info.plist` now includes
`NSBluetoothAlwaysUsageDescription`, and its signature entitlements
include `com.apple.security.device.bluetooth`.

**Notes on hiding the button:**

a. **Declare the permission and ship Bluetooth MIDI working** —
   add the usage description string + entitlement, rebuild. Lets
   users actually use BLE MIDI controllers. Two-line change.

b. **Hide the Bluetooth MIDI button** — Stream Leveler is an audio-
   only loudness plugin; it accepts no MIDI. Bluetooth MIDI in the
   standalone serves no purpose. In JUCE's generated standalone,
   though, the Audio/MIDI settings panel hardcodes MIDI input options
   on, and the Bluetooth button is created inside that section when
   the platform reports BLE MIDI support. There is no Bluetooth-only
   flag exposed through the generated standalone wrapper.

**Recommendation:** keep option (a) for the current release. Revisit
button hiding only if we build a custom standalone settings panel or
patch the JUCE wrapper later.

**Fix size:** complete for option (a); medium for a clean option (b).

## 2. Windows standalone `.exe` build investigation

Investigate what it would take to ship a Windows standalone `.exe`
alongside the Windows VST3. Current CMake formats already request
`VST3 Standalone` on non-Apple platforms, and docs mention Windows
standalone support, but the release flow only packages macOS bundles
and the prior Windows beta appears to have shipped VST3-only.

**Status:** CI now builds `StreamLeveler_Standalone`, uploads a
`windows-standalone` artifact, builds a combined Windows installer, and
attaches the installer plus standalone/VST3 zips to tagged GitHub
Releases. The standalone `.exe` has launched successfully on a Windows
machine. Next check is to verify the installer writes both the app and
VST3 bundle to the expected Windows locations, then test activation and
audio-device behavior from the installed app.

**Questions to answer later:**
- Do we need a Windows-specific icon/resource path beyond
  `ICON_BIG resources/app_icon.png`?
- Where should user-facing activation/license state live on Windows,
  and does the current JUCE `userApplicationDataDirectory` path match
  the manual?
- Confirm whether the installer should be the primary beta handoff, with
  the raw standalone/VST3 zips kept as fallback artifacts.
- Add Windows code-signing once the unsigned installer flow is proven.
- Should cross-compiling from macOS be avoided in favor of a native
  Windows or CI build machine?

**Fix size:** CI build/upload path and unsigned installer added; signing
remains future work.

## 3. Vari Sat — keep it subtle

**Decision:** do not add program-dependent saturation drive.

The current Vari Sat pitch is intentionally narrow: help low end pop
on small speakers by blending controlled 2nd harmonic, while staying
subtle enough for livestream leveling. It is not intended to become a
broad color box or dynamic saturation effect.

Current behavior to keep:
- Target-relative drive scaling keeps the knob consistent across LUFS
  targets.
- Dialog tilt/cap backs the low-end harmonic assist away from voice
  content.
- Amount remains a simple operator-facing intensity knob.

Only revisit this if beta listening shows low-end translation is still
too weak at conservative knob settings. Prefer small static voicing
tweaks over envelope-modulated drive.

**Fix size:** no action planned.

## 4. AGC full-band music lift below target

Observed in v0.8.6 during Reaper validation: a big chorus was
intentionally trimmed down until the input was roughly 6-7 dB below
Target LUFS, but the AGC only returned about +2.3 dB with Range at 10
and Pull at 7. The result was still about 3 dB under target.

This is likely the current music-preservation logic doing exactly what
it was designed to do, but in the wrong case:
- `musicQuietReduction` protects quiet music sections, beds, verses, and
  breakdowns from being pulled all the way to target.
- Dense full-band chorus material that is low only because Input Trim was
  pulled down should recover more strongly.

**Goal:** keep quiet-section preservation, but reduce or bypass that
extra depth reduction for dense/full-program music. A chorus under target
should not be treated the same as a pad bed or sparse verse.

**Status:** addressed in the working tree. The `bedness` throttle now
requires low-density/low-crest evidence instead of treating "no voice"
alone as a bed, and the music-quiet reducer has an earlier sparse-music
brake so a lowered verse stays behind a lowered chorus. Synthetic
dense-chorus/sparse-verse/bed tests added; optional Mosaic golden now
checks the 9:01 verse, 9:34 chorus, and 17:08 bridge-to-chorus anchors,
including a `-6 dB` verse-vs-chorus trim comparison.

**Implementation area:** `AgcLoop::updateGainRide()`, around the `bedness`,
crest/density, and score-env gates.

**Validation case:** Mosaic big chorus lowered with Input Trim so it hits
6-7 dB below Target. Expected behavior is not necessarily pinning to
target, but AGC should give back substantially more than +2.3 dB at
Range 10 / Pull 7.

**Fix size:** small-to-medium DSP tuning; needs listening pass against
Mosaic chorus, Mosaic tender/quiet worship, TMM walk-ons, and presenter
sections to avoid over-lifting genuinely quiet material.

## 5. Other items rolled forward from v0.7.1 backlog

These were not addressed in v0.7.2:

- **DBIAS applause threshold tuning** — first-pass values shipped in
  v0.7.1 (speechFrac < 0.45, hiFrac > 0.30). Tune against beta
  recordings if applause behavior is off.
- **Vari Mode pill click-through validation** — validated in source:
  the click-cycle already follows the stable parameter order (Auto →
  Dialog → Music → Auto). Comments, tooltip, and manual copy were
  corrected to match.

## 6. Post-launch feedback → Cloud Agent eval loop (plan)

Collect Leveler bugs/feedback from launch channels into **GitHub Issues**
on this repo, then feed them into a Cursor Cloud Agent for
**evaluate-only** triage (classify, repro notes, confidence). Human
gate before any fix/PR.

**Sources (launch):**
- YouTube comments on Leveler / related videos
- Support email (`michael@producedbymkc.com`)
- Support form (canonical path on sales page — Kajabi / Tally / etc.)

**Queue:** GitHub Issues (already on this repo). Labels as gates, e.g.
`support`, `needs-eval`, `wontfix`. Agent comments findings on the
issue; fix only when asked (`@cursor` or Automation on label).

**Privacy:** if the repo is public, do not paste customer emails /
license keys into issue bodies — summarize and keep PII out of the
public thread.

**Shape:**
```
YouTube + Gmail + form  →  collector (normalize/dedupe/filter)
                        →  GitHub Issue (label: needs-eval)
                        →  Cursor Automation / @cursor
                        →  Cloud Agent on livestream-leveler (eval-only)
```

**Do not** spawn a cloud run per YouTube comment. Batch + keyword-filter
first (crash, activate, license, Windows, latency, DAW names); ignore
praise / launch hype.

**Simplest launch version:**
1. Form + support email → open/update a GitHub Issue (manual or small
   collector)
2. Label `needs-eval` (or `@cursor` on the issue) → eval-only agent
3. YouTube: daily/cron scrape → same Issues queue (not auto-agent
   every comment)

**Payload to agent (normalize):** source + link, raw text, OS/DAW/version
if present, screenshot URLs; prompt bar = classify + repro + confidence,
**do not open a PR**.

**Status:** plan / backlog — not blocking public release. Wire after
purchase flow + cloud session env are solid.

**Fix size:** ops/infra, not DSP. Small if manual Issues + `@cursor`;
medium if collector Worker + YouTube/Gmail → Issues API.

## v1.0.26 Follow-ups (reconciled from Notion Backlog, Dec 11–12, 2026)

Logged after `v1.0.25` (`f07667d`) live-stability testing and cross-model code review (`gpt-6-luna` + `grok-4.7`), reconciled into this repo as the single canonical backlog on 2026-12-12.

### DSP & Ballistics (`source/dsp/AgcLoop.h`)

- [ ] **Prevent stale `musicAnchorLufs` re-arm after long dialog** (`AgcLoop.h:884-903`): `musicAnchorWeight` re-arms toward `1.0` on the 2.5 s attack while `musicAnchorLufs` never decays during dialog (only on the 90 s release inside the plant path), so a few seconds of walk-out music after a long sermon can re-trust a stale hot anchor.
- [ ] **Fix pause / silence / applause asymmetry in `musicAnchorWeight`** (`AgcLoop.h:744-746, 898-903`):
  - Dead air >= 5 s before dialog decays `musicAnchorWeight` without checking `dialogSectionActive`, eroding the handoff cushion before the first word.
  - Gated pauses of 1–4 s freeze both decay paths (making the 20 s decay sounding-time rather than wall-clock).
  - Long applause blocks Decay A for the entire ovation, pinning the cushion at full strength.
- [ ] **Audit `sungVoiceScore` gating for held vowels and wide stereo choirs** (`AgcLoop.h:1645-1651`):
  - AND-ing `contrastGate` onto `sungVoiceScore` can reject low-contrast held vowels (and squares `contrastGate` on the crest path via `harmGate`).
  - `sungModGate` (0.25–0.31) leaves sung lines in `[0.15, 0.25)` dark on both `spokenScore` and `sungVoiceScore`.
  - Lowering the `centerWeight` floor from `0.72` to `0.50` puts wide/decorrelated stereo choirs at `biasConf = 0` while having no effect in mono (`centerWeight = 1.0`).

### Tests & Fixtures (`tests/StreamLevelerTests.cpp`)

- [ ] **Resolve Mosaic Board Mix `prayer.avgGrDb` assertion** (`StreamLevelerTests.cpp:6610`): `prayer.avgGrDb = -9.41 dB` vs. `sermon.avgGrDb = -10.28 dB` (`expected < -9.78 dB`) because `musicAnchorWeight` now decays out during the long sermon while staying partially active during the shorter post-chorus prayer. Decide whether to adjust DSP balance or update the `+0.50 dB` bound.
- [ ] **Resolve corporate `maxBiasDb <= 7.05` assertion** (`StreamLevelerTests.cpp:6843`): `TMM Raw with Nats.wav` (`7.67 dB`) and `Nate Volvo Stream.wav` (`7.68 dB`) exceed `7.05 dB` due to the `+0.85 dB` `kAtTargetExtraBias` cushion when `dialogBias = 7.0`. Confirm whether the bound should reflect the cushion or clamp at knob.
- [ ] **Tighten `testAgcHotMusicBiasCompensationSettlesBackToKnob`** (`StreamLevelerTests.cpp:2221-2225`): assert a lower bound and `dialogSectionActive` at 8 s, and add a short-swell test (< 2.5 s) so a regression back to 0.40 s attack is caught.
- [ ] **Add positive sung-voice regression with measured contrast** (`StreamLevelerTests.cpp:2418`): `testAgcSungVerseGetsLessBoostThanSpeech` currently leaves `contrast` at default `1.0` and passes even if `sungVoiceScore == 0`.
- [ ] **Pin individual gates in `testAgcOrchestralMidBandEnsembleDoesNotEngageVoiceOffset`**: assert `modulationIndex` and `contrast` so removing either `contrastGate` or `sungModGate` fails the test.
- [ ] **Add `musicAnchorWeight` test coverage for sustained gated quiet (>= 5 s) and applause hold.**

### UI (`source/PluginEditor.cpp`)

- [ ] **Rename Voice Offset meter label from `VOICE` to `OFFSET`** (`PluginEditor.cpp:1560`, and check any matching label/tooltip references).

---

## Neural Voice Classifier Exploration (Phases 2–3)

Motivated by Dec 12 commencement sax/brass quintet bar chatter AND validated by the **Phase 1 baseline scorecard** (Dec 12, 2026) showing real **day-to-day normal-gig headroom** on quiet/sparse worship singing (`Aug 15 B.L.E.S.S.` `sung_verse_pad` 96.8% / 4.12 dB, `song_vocal_in` 90.5% / 2.01 dB, `michaela_sung` 68.8% / 1.40 dB; `Mosaic` `piano_vocal` 83.1% / 3.24 dB, `down_chorus` 66.7% / 0.88 dB) while dry speech, prayer-over-pads, full choruses, and TMM corporate speech are already strong.

**4-model consensus (`Carbon`, `Grok 4.7`, `GPT-6 Luna`, `GPT-5.6 Sol`):**
- Keep the entire `AgcLoop` state machine & ballistics intact (`dialogSectionActive`, Floor −50, prayer-gap freeze, music anchor, `centerWeight`, `spectrallyCollapsed`).
- Reuse the existing `SpectralFlatness` 2048-pt Hann FFT (~21.3 ms hop) → 32–40 log-mel bands (80 Hz–8 kHz) over ~1.3–2.5 s causal context.
- Causal Depthwise-Separable 1D-CNN / TCN (~15k–60k float32 params, static C++20 arrays, inline on the hop, zero heap allocs, no GRU, no worker thread, no ONNX Runtime).
- **3 multi-label sigmoids:** `[p_speech, p_singing, p_applause]` (never softmax — prayer-over-pads and presenter-over-walk-on must coexist with music).
- Keep **all** Google Drive captures (`TMM Raw with Nats.wav`, `Mosaic Board Mix Raw.wav`, `Who Are We B.L.E.S.S Aug 15`, `LR_Main1_SCE`, `Nate Volvo Stream.wav`), Ceremony #1, and `analysis/adversarial/` strictly held-out for evaluation.

### Phase 2 — Offline Shadow Prototype (Complete, Dec 12, 2026)
- [x] Built commercial-safe training pipeline in `analysis/neural_vad/` (`LibriSpeech`, verified CC0/CC-BY `FSD50K`, `VocalSet`, `GuitarSet`, `TinySOL` sustained/vibrato, chorused pads & PA nat-noise synths; purged all NC/SA/GTZAN).
- [x] Settled feature normalization A/B: `ema` (`max |Δp_sp| = 1e-6` across `±12 dB`) beat `fixed` (`0.68` drift).
- [x] Verified `PhysicsHybrid` shadow mode in `analysis/neural_vad/PHASE2_SCORECARD.md`: `walkin_sax 38.0% → 0.2% / 1f`, `recess_sax 0.0%`, `B.L.E.S.S.` `song_vocal_in 93.2% → 0.0%`, `michaela_sung 71.0% → 0.0%`, `Mosaic` `piano_vocal 83.9% → 34.3%`, `TMM` flickers `21 → 10`, `CASE_01_GUITAR` & all adversarial instruments `0.0%`.

### Phase 3 — C++20 Control Trial & Ship Gate (Core Engine Complete on `feat/neural-vad-phase3`)
- [x] Exported folded commercial-safe `model_ema.pt` weights (`39,755` float32 params, ~155 KB) to header-only static C++20 `source/dsp/NeuralVad.h` + `NeuralVadWeights.h` (`7.86 µs/hop`, `2,715x` realtime, zero heap allocs, Python-vs-C++ parity `2.89e-6`).
- [x] Wired `PhysicsHybrid` into `SpectralFlatness.h` / `AgcLoop.h` / `PluginProcessor.cpp`, closed all 5 Phase 2b polish items + all 5 Grok 4.7 / GPT-5.6 Sol C++ review findings (`352.8/384 kHz` scalar fallback, `NaN` boundary defense, live prayer pause guard, linear `centerWeight` knee, scalar+neural applause OR), verified `100%` `ctest` green, and verified across `B.L.E.S.S.`, `Mosaic`, `TMM`, `Springdale`, `Volvo`, `Ceremony #1`, and `analysis/adversarial/`.
- [ ] **Optional future Phase 3b-v2 weight refresh with owned stems (`Ghosts` + `Storm Tamer_Stems`):** deferred — shipping with the already-green `297cd11` weights unless real-world regressions or edge cases warrant retraining. Ingestion pipeline is wired in `dataset.py` / `export_weights.py` (first v5 mix regressed `song_pad_in` `19%→51%`, `down_chorus` `21%→30%`, and `ctest` clap/silence tests). Fixes if/when retraining:
  1. Don't pair `SY Pads` / `KY Piano` with low-SNR (`−12 dB`) speech (keep owned worship beds higher-SNR or pure `[0,0,0]` / under singing).
  2. Keep `PR Shakers` / `PR Tambo` inside full-band mixes only (not solo `[0,0,0]` negatives that collide with crowd claps).
  3. Add small negative loss weight (`~0.25`) on digital-silence frames `> 0.35 s` into a post-speech pause so the 2 s causal RF decays cleanly without penalizing quiet speech onsets.
- [ ] **Collect additional copyright-owned training stems for future neural VAD retraining** (diversity beats length: 2–3 min across 5–10+ songs/speakers; keep strictly separate from held-out eval captures; prefer isolated stems over baked mixes):
  1. **Contemporary singing stems (Priority 1):** dry + wet lead vocals (male/female, breathy/intimate verse singing, speech-like phrasing, belted chorus) + stacked harmonies / BGVs / choir stems.
  2. **Live spoken voice stems (Priority 2):** solo pastor/presenter/host mics (lav, headset, handheld; quiet prayer, projected sermon/keynote, off-mic/reverberant room speech) across multiple speakers.
  3. **Worship & live music instrumental stems / no-vox submixes (Priority 3):** ambient/shimmer synth pads & swells, acoustic/Nord/felt piano & Rhodes, fingerpicked/swell/lead/wah guitars, and full-band no-vocal submixes (including down-choruses and cymbal-heavy choruses; keep shakers/tambo inside full-band mixes only).
  4. **Expressive solo melodic instruments (Priority 4):** real phrased flute/woodwinds, sax/brass solo & ensembles, and bowed strings (violin/cello).
  5. **Live crowd / room / applause stems (Priority 5):** isolated audience/room mics split into pure applause (`[0,0,1]`) vs. non-applause crowd murmur, rustling, HVAC/PA noise (`[0,0,0]`).
  6. **Pre-combined voice + pad/band (Priority 6, fallback only):** only if isolated stems aren't available and the entire clip has one continuous, unambiguous label.
- [x] **Final Ship Gate before merging `feat/neural-vad-phase3` → `main`:** completed `/dual-ce-review` (Claude Opus + Codex GPT-6.2 Sol) and fixed all C++ DSP findings (compile-time ring-buffer sizing in `NeuralVad.h`, `sr >= 16 kHz` guard, hop-bounded `flatness`+`leveler` spans in `PluginProcessor.cpp`, gated envelope denormal flush & comment update in `AgcLoop.h`), updated Mosaic `14:28` `sungVerse.avgBiasDb < 1.5` golden assertion, and verified `ctest` + Apple `auval` + `pluginval` level 10 + hosted AU/VST3 parity (`0.0` sample delta) + Standalone launch smoke test.

## Suggested order

1. Bluetooth MIDI crash — small, ship-blocker for any standalone
   user who clicks that button.
2. Windows standalone `.exe` build investigation — packaging/release
   clarity, but no DSP risk.
3. AGC full-band music lift below target — useful DSP polish before
   expanding AGC behavior further.
4. DBIAS applause threshold tuning — opportunistic, only if beta
   recordings show a miss.
5. Optional custom standalone settings panel — only if the stock JUCE
   settings UI remains confusing after Bluetooth MIDI is stable.
6. Post-launch feedback → Cloud Agent eval loop — after launch; ops,
   not a ship blocker.

mkc
