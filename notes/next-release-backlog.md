# Next Release Backlog

Canonical backlog of genuinely open items (pruned 2026-12-13 after `feat/neural-vad-phase3` ship gate; completed v0.7.2–v1.0.26 items — Bluetooth MIDI entitlement, Windows standalone + Azure Artifact Signing, Vari Sat decision, AGC full-band music lift, v0.7.1 applause thresholds, and Vari Mode pill — removed).

---

## 1. AGC DSP & Ballistics Follow-ups (`source/dsp/AgcLoop.h`)

Logged after `v1.0.25` (`f07667d`) live-stability testing and cross-model code review (`gpt-6-luna` + `grok-4.7`), with line numbers synced to `feat/neural-vad-phase3`.

- [ ] **Prevent stale `musicAnchorLufs` re-arm after long dialog** (`AgcLoop.h:935-955`): `musicAnchorWeight` re-arms toward `1.0` on the 2.5 s attack while `musicAnchorLufs` never decays during dialog (only on the 90 s release inside the music-plant path), so a few seconds of walk-out music after a long sermon can re-trust a stale hot anchor.
- [ ] **Fix pause / silence / applause asymmetry in `musicAnchorWeight`** (`AgcLoop.h:795-797, 949-955`):
  - Dead air >= 5 s *before* dialog decays `musicAnchorWeight` without checking `dialogSectionActive`, eroding the handoff cushion before the first word.
  - Gated pauses of 1–4 s freeze both decay paths (making the 20 s decay sounding-time rather than wall-clock).
  - Long applause blocks Decay A for the entire ovation, pinning the cushion at full strength.
- [ ] **Audit scalar-fallback `sungVoiceScore` gating** (`AgcLoop.h:1632-1638, 1719-1734`, applies only when `! extNeuralValid`, e.g. 352.8/384 kHz or standalone `AgcLoop` without `NeuralVad`):
  - AND-ing `contrastGate` onto `sungVoiceScore` can reject low-contrast held vowels (and squares `contrastGate` on the crest path via `harmGate`).
  - `sungModGate` (`0.25–0.31`) leaves sung lines in `[0.15, 0.25)` dark on both `spokenScore` and `sungVoiceScore`.
  - Lowering the `centerWeight` floor puts wide/decorrelated stereo choirs at `biasConf = 0` while having no effect in mono (`centerWeight = 1.0`).

---

## 2. Tests & Fixtures (`tests/StreamLevelerTests.cpp`)

- [ ] **Resolve Mosaic Board Mix `prayer.avgGrDb` assertion** (`StreamLevelerTests.cpp:6700`): `prayer.avgGrDb` vs. `sermon.avgGrDb` misses `< sermon + 0.50 dB` because `musicAnchorWeight` decays out during the long sermon while staying partially active during the shorter post-chorus prayer. Decide whether to adjust DSP balance or update the `+0.50 dB` bound.
- [ ] **Resolve corporate `maxBiasDb <= 7.05` assertion** (`StreamLevelerTests.cpp:6935`): `TMM Raw with Nats.wav` (`7.67 dB`) and `Nate Volvo Stream.wav` (`7.68 dB`) exceed `7.05 dB` due to the `+0.85 dB` `kAtTargetExtraBias` cushion when `dialogBias = 7.0`. Confirm whether the bound should reflect the cushion or clamp at the knob.
- [ ] **Tighten `testAgcHotMusicBiasCompensationSettlesBackToKnob`** (`StreamLevelerTests.cpp:2303-2307`): assert a lower bound on `biasAt8s` and `dialogSectionActive` at 8 s, and add a short-swell test (`< 2.5 s`) so a regression back to 0.40 s attack is caught.
- [ ] **Add positive scalar-fallback sung-voice regression with measured contrast** (`StreamLevelerTests.cpp:2501, 2506`): `testAgcSungVerseGetsLessBoostThanSpeech` currently leaves `contrast` at default `1.0` and passes even if `sungVoiceScore == 0`.
- [ ] **Pin individual gates in `testAgcOrchestralMidBandEnsembleDoesNotEngageVoiceOffset`** (`StreamLevelerTests.cpp:2440-2444`): assert `modulationIndex` and `contrast` (and cover scalar fallback as well as neural path) so removing `contrastGate` or `sungModGate` fails the test.
- [ ] **Add `musicAnchorWeight` test coverage** for sustained gated quiet (`>= 5 s`) and applause hold.

---

## 3. UI (`source/PluginEditor.cpp`)

- [ ] **Rename Voice Offset meter label from `VOICE` to `OFFSET`** (`PluginEditor.cpp:1560`, and decide whether the LUFS target marker `"VOICE"` at `PluginEditor.cpp:1768` stays `"VOICE"` or also changes).

---

## 4. Neural Voice Classifier — Optional Future Retraining

Core Phase 2 + Phase 3 (`NeuralVad` `39,755`-param C++20 DS-TCN + `PhysicsHybrid` in `AgcLoop.h`, keeping `Floor −40` and all existing ballistics/gates intact) shipped on `297cd11` / `b5809a3`. Only revisit retraining if real-world listening surfaces regressions or new edge cases.

- [ ] **Optional Phase 3b-v2 weight refresh with owned stems (`Ghosts` + `Storm Tamer_Stems`):** ingestion pipeline is wired in `analysis/neural_vad/dataset.py` & `export_weights.py` (first v5 mix regressed `song_pad_in` `19%→51%`, `down_chorus` `21%→30%`, and `ctest` clap/silence tests). Fixes if/when retraining:
  1. Don't pair `SY Pads` / `KY Piano` with low-SNR (`−12 dB`) speech (keep owned worship beds higher-SNR or pure `[0,0,0]` / under singing).
  2. Keep `PR Shakers` / `PR Tambo` inside full-band mixes only (not solo `[0,0,0]` negatives that collide with crowd claps).
  3. Add small negative loss weight (`~0.25`) on digital-silence frames `> 0.35 s` into a post-speech pause so the 2 s causal RF decays cleanly without penalizing quiet speech onsets.
  4. Key feature caches in `dataset.py` by manifest/mixer fingerprint and check per-source availability before sampling partial owned corpora (from dual-ce-review).
- [ ] **Collect additional copyright-owned training stems** (diversity beats length: 2–3 min across 5–10+ songs/speakers; keep strictly separate from held-out eval captures; prefer isolated stems over baked mixes):
  1. **Contemporary singing stems (Priority 1):** dry + wet lead vocals (male/female, breathy/intimate verse singing, speech-like phrasing, belted chorus) + stacked harmonies / BGVs / choir stems.
  2. **Live spoken voice stems (Priority 2):** solo pastor/presenter/host mics (lav, headset, handheld; quiet prayer, projected sermon/keynote, off-mic/reverberant room speech) across multiple speakers.
  3. **Worship & live music instrumental stems / no-vox submixes (Priority 3):** ambient/shimmer synth pads & swells, acoustic/Nord/felt piano & Rhodes, fingerpicked/swell/lead/wah guitars, and full-band no-vocal submixes (including down-choruses and cymbal-heavy choruses; keep shakers/tambo inside full-band mixes only).
  4. **Expressive solo melodic instruments (Priority 4):** real phrased flute/woodwinds, sax/brass solo & ensembles, and bowed strings (violin/cello).
  5. **Live crowd / room / applause stems (Priority 5):** isolated audience/room mics split into pure applause (`[0,0,1]`) vs. non-applause crowd murmur, rustling, HVAC/PA noise (`[0,0,0]`).
  6. **Pre-combined voice + pad/band (Priority 6, fallback only):** only if isolated stems aren't available and the entire clip has one continuous, unambiguous label.

---

## 5. Ops / Post-Launch Infra

- [ ] **Post-launch feedback → Cloud Agent eval loop:** route support form, support email (`michael@producedbymkc.com`), and batched/keyword-filtered YouTube comments (crash, activate, license, Windows, latency, DAW names — no PII in public threads) into GitHub Issues (`needs-eval` label) for evaluate-only triage with a human gate before any fix/PR.

mkc
