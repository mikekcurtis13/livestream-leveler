# Next Release Backlog

Canonical backlog of genuinely open items (pruned 2026-12-13 after `feat/neural-vad-phase3` ship gate; completed v0.7.2–v1.0.26 items — Bluetooth MIDI entitlement, Windows standalone + Azure Artifact Signing, Vari Sat decision, AGC full-band music lift, v0.7.1 applause thresholds, and Vari Mode pill — removed).

---

## 1. AGC DSP & Ballistics Follow-ups (`source/dsp/AgcLoop.h`)

- [ ] **Audit scalar-fallback `sungVoiceScore` gating** (`AgcLoop.h:1632-1638, 1719-1734`, applies only when `! extNeuralValid`, e.g. 352.8/384 kHz or standalone `AgcLoop` without `NeuralVad`):
  - AND-ing `contrastGate` onto `sungVoiceScore` can reject low-contrast held vowels (and squares `contrastGate` on the crest path via `harmGate`).
  - `sungModGate` (`0.25–0.31`) leaves sung lines in `[0.15, 0.25)` dark on both `spokenScore` and `sungVoiceScore`.
  - Lowering the `centerWeight` floor puts wide/decorrelated stereo choirs at `biasConf = 0` while having no effect in mono (`centerWeight = 1.0`).

---

## 2. Open-Source / Donationware Transition

- [x] **Shelve paid licensing & trial gate for open-source donationware release:** gated behind `STREAM_LEVELER_ENABLE_LICENSING` (default `OFF`) so the plugin runs unlocked out of the box with no trial prompt, activation overlay, or machine-ID reads.
- [ ] **Add donation link / release video assets** when preparing the public open-source launch.

---

## 3. Neural Voice Classifier — Optional Future Retraining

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

## 4. Ops / Post-Launch Feedback & Triage

- [ ] **Add GitHub Issue Templates (`.github/ISSUE_TEMPLATE/`):** `bug_report.yml` (OS, format AU/VST3/Standalone, version, live host/DAW, repro + optional audio clip) and `feature_request.yml`, linked from README, manual, and YouTube release video description.
- [ ] **Set up scheduled YouTube + support email → GitHub Issues triage automation (`/automation`):** daily Antigravity automation using the `youtube` MCP (`youtube_data`) + `gmail` plugin + `gh` CLI to scrape new comments on the release video(s), filter out praise/hype, cluster duplicate reports, and file anonymized (`no PII`) GitHub Issues labeled `source:youtube` / `needs-triage` (evaluate/triage only — human gate before any fix/PR).

mkc
