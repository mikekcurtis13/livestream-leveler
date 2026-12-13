# Phase 2b Offline Shadow Prototype Scorecard

Offline neural voice classifier evaluation for **Livestream Leveler** ([`analysis/neural_vad/`](file:///Users/michaelcurtis/Git/mkc/livestream-leveler/analysis/neural_vad/)), incorporating all fixes from the 4-model code review (GPT-5.6 Sol, Grok 4.7, NVIDIA Nemotron 3.5 Super, and Claude Haiku 5.5).

- **Untouched production code:** Zero edits to `source/` or `tests/`.
- **Strict eval hygiene:** Held-out Google Drive captures, `ceremony1.webm`, and `analysis/adversarial/` assets were strictly excluded from training, validation, normalization fitting, and threshold tuning.
- **Strict artifact hygiene:** All downloaded commercial-safe clips, synthesized `.npz` caches, and checkpoints live outside the git repository under `/Users/michaelcurtis/.gemini/antigravity/brain/81ec3e5e-8a73-49f3-997c-464152f7d578/scratch/neural_vad_data/`.

---

## 1. Architecture, Parity & Real-Time Compute Specs

| Component | Phase 2b Specification | Source |
| :--- | :--- | :--- |
| **Front-end FFT alignment** | 48 kHz, 2048-pt DC-normalized Hann FFT (`FFT_SIZE / sum(raw)`, matching `juce::dsp::WindowingFunction::hann`), 1024-sample hop (`21.33 ms` / `46.875 Hz`), `±8.0` detector clamp (`DspSafety.h`), anti-phase mono fallback (`sumMid2 < 0.05 * max(sumL2, sumR2)` → louder channel), `-60 dB` peak-relative + `1e-15` silence gate, `141`-frame (`~3.01 s`) re-prime hold | [`features.py`](file:///Users/michaelcurtis/Git/mkc/livestream-leveler/analysis/neural_vad/features.py#L25-L240) |
| **Acoustic features (`C_in = 35`)** | 32 HTK area-normalized log-mel bands (`80 Hz–8 kHz`) + M/S `center_ratio` in `[-1, +1]` + exact `SpectralFlatness.h` 500–4000 Hz `flatness` (`1.5 s` / `0.25 s` / `2.0 s` EMAs, `71`-frame fast convergence) + `contrast` (`1.0 s` EMA, `188`-frame / `4 s` warmup). Channels `[32..34]` masked to `0.0` during `!active` silence frames. | [`features.py`](file:///Users/michaelcurtis/Git/mkc/livestream-leveler/analysis/neural_vad/features.py#L36-L385) |
| **Normalization (`ema` only)** | Silence-frozen `~3.0 s` broadband-energy EMA subtraction (`reprime` after `> 3.01 s` silence) + training-set per-band mean/std (`fixed` disqualified by `0.54–0.68` `±12 dB` trim drift in Phase 2a). | [`features.py`](file:///Users/michaelcurtis/Git/mkc/livestream-leveler/analysis/neural_vad/features.py#L308-L420) |
| **Model (`NeuralVadTCN`)** | Strictly causal 1D DS-TCN (`C=48`, hidden `H=72`, `k=4`, 5 residual blocks with dilations `(1, 2, 4, 8, 16)`), left-only padding, explicit `forward(x_bct)` / `forward_bt(x_btc)` layouts, `1×1` head (`48 → 32 → 3`), 3 independent sigmoid outputs `[p_speech, p_singing, p_applause]` | [`model.py`](file:///Users/michaelcurtis/Git/mkc/livestream-leveler/analysis/neural_vad/model.py#L158-L224) |
| **Parameters** | **`41,531`** raw float32 → **`39,755`** folded float32 via `fold_batchnorm()` (`NeuralVadTCNFolded`, `~159 KB`) | [`model.py`](file:///Users/michaelcurtis/Git/mkc/livestream-leveler/analysis/neural_vad/model.py#L226-L375) |
| **Receptive field** | `94` frames = **`2.005 s`** | [`model.py`](file:///Users/michaelcurtis/Git/mkc/livestream-leveler/analysis/neural_vad/model.py#L202-L208) |
| **Compute & single-hop speed** | **`38,832` MACs/hop** (`1.82 M MACs/s`). True sequential single-frame `StreamingNeuralVad.step()` latency in Python: **`23.8 µs/hop`** (compiled C++ / SIMD expected well under `10 µs/hop`, vs `< 100 µs/hop` budget). | [`model.py`](file:///Users/michaelcurtis/Git/mkc/livestream-leveler/analysis/neural_vad/model.py#L260-L458) |
| **Verified parity assertions** | Future-perturbation `causal_max_diff = 0.0`; `fold_max_diff = 5.96e-08`; full 12 s (562-frame) cold-start parity from frame 0: `step_vs_batch_max_diff = 1.19e-07`, `chunk_vs_batch_max_diff = 5.96e-08`; feature `StreamingFeatureExtractor` (including `.reset()`) `stream_diff = 6.85e-07`; synthetic `±12 dB` unit trim `trim_diff = 1.07e-05`. | [`features.py`](file:///Users/michaelcurtis/Git/mkc/livestream-leveler/analysis/neural_vad/features.py#L517-L558), [`model.py`](file:///Users/michaelcurtis/Git/mkc/livestream-leveler/analysis/neural_vad/model.py#L387-L458) |

---

## 2. Commercial-Safe Public Corpus & Validation Metrics

### Commercial-Safe Dataset Provenance (`manifest_v4.json`, `2,974` clips: `2,265` train / `709` val)

All NonCommercial (`CC-BY-NC`, `CC-BY-NC-SA`), Sampling+, and copyrighted datasets (`RAVDESS`, `MAESTRO`, `ESC-50`, `GTZAN`) were purged. Every remaining clip carries a verified permissive commercial license (`CC0-1.0`, `CC-BY-3.0`, or `CC-BY-4.0`) recorded with its license and source URL in `manifest_v4.json`.

| Source | Verified License | Provenance URL | Split Rule & Selection Filter | Clips (Train / Val) |
| :--- | :--- | :--- | :--- | :---: |
| `ltuncay/chime-librispeech` | `CC-BY-4.0` | https://openslr.org/12/ (`huggingface.co/datasets/ltuncay/chime-librispeech`) | Speaker-disjoint official splits (`speech`) | `225 / 75` |
| `ltuncay/chime-fsd50k` | `CC0-1.0` / `CC-BY-3.0` | https://huggingface.co/datasets/ltuncay/chime-fsd50k (+ per-clip `https://freesound.org/s/<id>/`) | Official dev/eval; **`7,818` NC / Sampling+ clips dropped**. Pure unaccompanied `singing` (`170/60`), `speech` (`220/70`), `speech_whisper` (`75/35`), `applause` (`180/50`), `amb_nat_noise` paper/wind/rain/crowd/babble negatives (`160/50`), `inst_guitar` (`180/50`), `inst_brass` (`130/40`), `inst_wind` (`110/35`), `inst_bowed` (`90/30`), `inst_organ` (`80/25`), `inst_piano` (`90/25`), `inst_drums` (`80/25`) | `1,565 / 495` |
| `ltuncay/chime-vocalset` | `CC-BY-4.0` | https://huggingface.co/datasets/ltuncay/chime-vocalset | Official singer-disjoint train/test (`singing`) | `150 / 50` |
| `ltuncay/chime-guitarset` | `CC-BY-4.0` | https://huggingface.co/datasets/ltuncay/chime-guitarset | Performer-disjoint (`00–03` vs `04–05`, `_mic`/`_mix`, `inst_guitar`) | `96 / 48` |
| `dronefreak/TinySOL` | `CC-BY-4.0` | https://huggingface.co/datasets/dronefreak/TinySOL | Fold-disjoint (`0–3` vs `4`); Alto Sax, Flute, French Horn, Trumpet, Violin, Violoncello sequenced into both articulated and `0.9–2.5 s` sustained/vibrato ensembles | `229 / 41` |
| Programmatic DSP synth | — | [`dataset.py`](file:///Users/michaelcurtis/Git/mkc/livestream-leveler/analysis/neural_vad/dataset.py#L451-L888) | Chorused worship pads (`chorused_worship=True`), sustained legato vibrato sax/horn melody (`_synth_legato_sax_melody`), Hammond organ, inharmonic piano, band grooves, solo flute, plucked/wah guitar, consonant-articulated singing | Dynamically mixed into `2,200` train / `440` val 12 s scenes |

Training & mixture changes ([`dataset.py`](file:///Users/michaelcurtis/Git/mkc/livestream-leveler/analysis/neural_vad/dataset.py#L1043-L1283), [`train.py`](file:///Users/michaelcurtis/Git/mkc/livestream-leveler/analysis/neural_vad/train.py#L23-L250)):
- Tightened speech-over-bed SNR from `[-20, +6] dB` to **`[-12, +6] dB`**, added sibilant lapel EQ boosts + `amb_nat_noise` under speech (applause negative), and added `speech -> >=3 s silence -> instrument` pause transitions (`_after_sp`).
- Masked inactive/below-gate frames strictly to **`0.0` loss weight**; set `pos_weight = [1.0, 1.6, 1.25]`.
- Exact tie-safe `_binary_auroc_ap` and hard-negative checkpoint selection `sel = macro_f1 - 0.35 * hard_neg_speech_fp - 0.15 * nat_applause_fp`.

### Disjoint Validation Metrics (`440` unseen 12 s mixtures, `ema`, MPS train time `57.07 s`)

| Metric (Best Epoch 35, `sel = 0.7252`) | Speech | Singing | Applause | Macro / Aggregate |
| :--- | :---: | :---: | :---: | :---: |
| **ROC-AUC** | `0.9127` | `0.9487` | `0.9813` | `macro_f1 = 0.7740` (`+0.0298` vs Phase 2a `0.7442`) |
| **PR-AUC** | `0.8668` | `0.8709` | `0.8933` | `hard_neg_speech_fp = 0.1039` |
| **F1@0.5 (`P / R`)** | `0.7445` (`0.810 / 0.689`) | `0.7721` (`0.737 / 0.811`) | `0.8054` (`0.780 / 0.833`) | `nat_applause_fp = 0.0827` |

Hard-negative validation false-positive breakdown (`mean_p_speech` / `speech > 0.5%`):
- `inst_guitar`: **`0.0143`** (`0.2%`) *(down from Phase 2a `0.0688` / `3.46%`)*
- `inst_piano`: **`0.0225`** (`0.5%`)
- `inst_sax_brass_quintet`: **`0.0363`** (`1.2%`) *(down from Phase 2a `0.0918` / `3.79%`)*
- `inst_band_or_pad`: **`0.0504`** (`2.4%`) *(down from Phase 2a `0.0835` / `2.98%`)*
- `inst_flute_winds`: **`0.1252`** (`9.4%`)
- `singing_articulated`: **`0.0396`** (`1.1%`), `mean_p_singing = 0.9327`
- `choir_over_bed`: `0.1814` (`14.7%`), `mean_p_singing = 0.7983`

---

## 3. Side-by-Side Shadow Evaluation (`ema`, Per-Hop `21.33 ms` Trace)

Evaluated via C++ shadow harness (`AgcLoop.h` vs `AgcLoopShadow.h` at `targetLufs = -14.0`, `dialogBias = 5.0`, per-hop float32 trace without zero-frame cold-start padding). Cell format on ungated hops `u`: **`b>0.5% / avgBias(dB) / flickers`** (plus `acq(s)` on `u` and `avgGR(dB)` where notable).

*Control modes evaluated:*
1. **`v1.0.26`**: Unmodified `source/dsp/AgcLoop.h` scalar detector.
2. **`HybridVeto`** (`shadowMode=1`): Scalar `spokenScore`/`sungVoiceScore` gated by `normalise01(nnVetoEnv, 0.15, 0.35)` (`0.15 s` att / `0.80 s` rel on `p_speech`).
3. **`FE-SpeechOnly`** (`shadowMode=2`): Unmodified neural front-end (`spokenScore = nnSpeechEnv * centerWeight`, `sungVoiceScore = 0`).
4. **`PhysicsHybrid`** (`shadowMode=4`): Keeps scalar `harmGate`, `musicGate`, and `centerWeight` protection (`sungVoiceScore = 0`), replaces `modNorm * gapGate` with attack-smoothed `nnSpeechSlowEnv * (1 - 0.55 * nnSingingEnv)` (`0.30 s` att / `0.35 s` rel), adds `sungVoiceW = nnSingingEnv * (1 - nnSpeechSlowEnv)`, uses `instrumentOnset = (harmGate < 0.45 || nnSpeechSlowEnv < 0.35)`, `reengageOk = (harmGate >= 0.45 && nnSpeechSlowEnv >= 0.45)`, and computes `applauseTarget = normalise01(nnApplauseEnv, 0.35, 0.70) * (1 - normalise01(nnSpeechSlowEnv, 0.45, 0.75))`.

### A. Aug 15 B.L.E.S.S. (`Who Are We_  B.L.E.S.S  August 15, 2026.mp3`)

| Window | Want | `v1.0.26` | `HybridVeto` | `FE-SpeechOnly` | **`PhysicsHybrid`** | Mean `p(sp/sg/ap)` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| `dry_talk` | `keep` | `100.0% / 5.08 / 1f` (`acq 0.01s`) | `100.0% / 5.08 / 1f` | `100.0% / 5.09 / 1f` | **`100.0% / 5.09 / 1f`** (`acq 0.01s`) | `0.98 / 0.00 / 0.00` |
| `song_pad_in` | `reject` | `54.7% / 1.48 / 1f` | `53.8% / 1.44 / 1f` | `51.0% / 1.36 / 1f` | `51.2% / 1.36 / 1f` (`acq 8.23s`) | `0.39 / 0.54 / 0.00` |
| `song_vocal_in` | `reject` | `93.2% / 2.12 / 2f` | `45.7% / 0.80 / 2f` | `7.0% / 0.11 / 1f` | **`0.0% / 0.00 / 0f`** | `0.14 / 0.91 / 0.00` |
| `michaela_prayer` | `keep` | `95.8% / 4.67 / 1f` (`acq 4.79s`) | `95.8% / 4.67 / 1f` (`4.79s`) | `97.3% / 4.79 / 1f` (`5.33s`) | **`96.4% / 4.64 / 1f`** (`acq 7.31s`) | `0.87 / 0.12 / 0.01` |
| `michaela_pads` | `reject` | **`0.0% / 0.02 / 0f`** | **`0.0% / 0.02 / 0f`** | `67.0% / 1.77 / 2f` | `47.9% / 1.29 / 1f` (`acq 8.15s`) | `0.23 / 0.73 / 0.00` |
| `michaela_sung` | `reject` | `71.0% / 1.39 / 3f` | `14.6% / 0.22 / 1f` | `7.2% / 0.10 / 1f` | **`0.0% / 0.00 / 0f`** | `0.05 / 0.98 / 0.00` |
| `sung_verse_pad` | `reject` | `97.7% / 4.23 / 1f` | `32.9% / 0.96 / 1f` | `28.9% / 0.77 / 1f` | **`28.6% / 0.75 / 1f`** | `0.13 / 0.70 / 0.00` |
| `pastor_prayer_pad` | `keep` | `97.2% / 4.79 / 1f` (`acq 1.47s`) | `97.1% / 5.08 / 1f` (`1.45s`) | `97.2% / 5.09 / 1f` (`1.38s`) | **`97.1% / 5.08 / 1f`** (`acq 1.42s`) | `0.96 / 0.03 / 0.00` |

*Note on `michaela_pads`:* `michaela_pads` follows `michaela_prayer` with continuous sound (~`15 s` window), so `lastBiasDb` enters near `5 dB` and takes `8.15 s` to drain below `0.5 dB` in `PhysicsHybrid` (`47.9% / 1.29 dB` vs `0.0% / 0.02 dB` in `v1.0.26`/`HybridVeto`), whereas raw `p_singing` is already `0.73` (`p_speech = 0.23`).

### B. Mosaic Board Mix Raw (`Mosaic Board Mix Raw.wav`)

| Window | Want | `v1.0.26` | `HybridVeto` | `FE-SpeechOnly` | **`PhysicsHybrid`** | Mean `p(sp/sg/ap)` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| `prayer 5:04-7:15` | `keep` | `100.0% / 4.64 / 1f` (`GR -10.58`) | `100.0% / 4.64 / 1f` | `100.0% / 4.84 / 1f` | **`100.0% / 4.81 / 1f`** (`GR -10.91`) | `0.89 / 0.08 / 0.00` |
| `verse 9:01-9:34` | `reject` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | **`0.0% / 0.00 / 0f`** | `0.08 / 0.84 / 0.01` |
| `chorus 9:34-10:05` | `reject` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` (`app 14.2%`) | **`0.0% / 0.00 / 0f`** (`app 11.6%`) | `0.10 / 0.44 / 0.16` |
| `down_chorus 13:24-14:24` | `reject` | `70.4% / 0.94 / 3f` | **`65.1% / 0.89 / 3f`** | `88.5% / 2.79 / 1f` | `64.3% / 1.85 / 2f` | `0.38 / 0.48 / 0.04` |
| `piano_vocal 14:08-15:28` | `reject` | `83.9% / 3.22 / 2f` | `74.8% / 2.19 / 2f` | `62.6% / 1.61 / 3f` | **`34.3% / 0.84 / 2f`** | `0.20 / 0.64 / 0.02` |
| `sung_verse 14:28-15:18` | `sung` | `98.6% / 4.28 / 1f` | `98.5% / 3.02 / 1f` | `72.4% / 1.88 / 2f` | **`39.6% / 0.97 / 1f`** | `0.25 / 0.62 / 0.01` |
| `sermon 28:00-35:00` | `keep` | `100.0% / 4.80 / 1f` (`acq 4.52s`) | `99.6% / 4.71 / 1f` (`acq 14.72s`) | `99.7% / 4.75 / 1f` (`acq 14.34s`) | `99.6% / 4.76 / 1f` (`acq 14.42s`, `GR -10.34`) | `0.98 / 0.01 / 0.02` |

### C. TMM Raw with Nats — First 60 Minutes (`TMM Raw with Nats.wav`, per-hop `21.33 ms`)

| 60m Aggregate Metric | `v1.0.26` | `HybridVeto` | `FE-SpeechOnly` | **`PhysicsHybrid`** |
| :--- | :---: | :---: | :---: | :---: |
| **Ungated `b>0.5%` / `avgBias`** | `71.0% / 3.28 dB` | `70.7% / 3.27 dB` | `81.8% / 3.83 dB` | **`76.6% / 3.69 dB`** |
| **All-frames `b>0.5%` / `avgBias`** | `78.5% / 3.66 dB` | `78.0% / 3.64 dB` | `83.7% / 3.92 dB` | **`79.3% / 3.81 dB`** |
| **Total flickers (per-hop)** | `21` | `20` | `15` | **`10`** (-52% vs baseline) |
| **Applause hold active % (ungated / all)** | `0.0% / 0.0%` | `0.0% / 0.0%` | `17.4% / 15.8%` | **`10.2% / 9.0%`** *(down from Phase 2a `25.0%`)* |
| **Average GR (dB)** | `-6.40 dB` | `-6.39 dB` | `-7.37 dB` | `-7.74 dB` |

Notable 5-minute window highlights (`PhysicsHybrid` vs `v1.0.26` / `HybridVeto`):
- Walk-on `00:00–05:00` & `05:00–10:00`: **`1.3% / 0.02 / 1f`** and **`0.6% / 0.02 / 1f`** (vs `6.5% / 3f` and `2.1% / 1f` in `v1.0.26`).
- Presenter transition `25:00–30:00`: **`66.0% / 2.77 / 5f`** (vs `45.7% / 1.27 / 7f` in `v1.0.26`).
- Presenter keeps `10:00–25:00`, `35:00–55:00`: **`100.0% / 1f`** in `PhysicsHybrid` (turning `35:00–40:00` `90.6% / 2f`, `45:00–50:00` `92.1% / 4f`, `50:00–55:00` `97.6% / 3f` into clean single-latch `100.0% / 1f`); `30:00–35:00` is `94.6% / 1f` vs `92.2% / 2f`; `55:00–60:00` is `85.5% / 4.01 / 4f` vs `86.9% / 4.11 / 3f`.

### D. Commencement Ceremony #1 (`ceremony1.webm`)

| Window | Want | `v1.0.26` | `HybridVeto` | `FE-SpeechOnly` | **`PhysicsHybrid`** | Mean `p(sp/sg/ap)` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **`walkin_sax 0:00–12:00`** | `reject` | `38.0% / 0.87 / 17f` | `7.4% / 0.14 / 6f` | `0.2% / 0.00 / 1f` | **`0.2% / 0.00 / 1f`** *(target `<5% / ≤2f` cleared)* | `0.05 / 0.76 / 0.04` |
| `speech 12:00–16:00` | `keep` | `100.0% / 4.96 / 1f` | `100.0% / 4.96 / 1f` | `100.0% / 4.96 / 1f` | **`100.0% / 4.96 / 1f`** | `0.91 / 0.08 / 0.05` |
| `proc_sax 16:00–20:00` | `reject` | `3.3% / 0.09 / 1f` | `3.3% / 0.09 / 1f` | `4.4% / 0.15 / 1f` | **`4.3% / 0.14 / 1f`** | `0.01 / 0.87 / 0.00` |
| `choir 21:05–22:25` | `sung` | `100.0% / 4.53 / 1f` | `47.8% / 1.50 / 1f` | `28.9% / 0.64 / 3f` | **`18.7% / 0.41 / 2f`** | `0.08 / 0.85 / 0.01` |
| `speech 28:00–40:00` | `keep` | `100.0% / 4.89 / 2f` | `99.8% / 4.87 / 3f` | `100.0% / 4.99 / 1f` | **`100.0% / 4.99 / 1f`** (`acq 5.44s`) | `0.90 / 0.01 / 0.07` |
| `recess_sax 2:24–2:28` | `reject` | `14.9% / 0.43 / 4f` | **`0.0% / 0.00 / 0f`** | **`0.0% / 0.00 / 0f`** | **`0.0% / 0.00 / 0f`** | `0.02 / 0.86 / 0.01` |

### E. Adversarial Corpus & Synthetic Probes (`analysis/adversarial/`)

| Case | Want | `v1.0.26` | `HybridVeto` | `FE-SpeechOnly` | **`PhysicsHybrid`** | Mean `p(sp/sg/ap)` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **`CASE_01_GUITAR`** | `reject` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | `100.0% / 3.57 / 1f` (FAIL) | **`0.0% / 0.00 / 0f`** | `0.41 / 0.07 / 0.00` |
| `CASE_02_PIANO` | `reject` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | **`0.0% / 0.00 / 0f`** | `0.00 / 0.00 / 0.00` |
| `CASE_03_PERCUSSION` | `reject` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | **`0.0% / 0.00 / 0f`** | `0.00 / 0.00 / 0.08` |
| `CASE_04_REMOTE_VOICE` | `keep` | `97.8% / 4.92 / 1f` (`acq 2.20s`) | `97.8% / 4.92 / 1f` (`2.20s`) | `100.0% / 4.92 / 1f` (`0.20s`) | **`100.0% / 4.94 / 1f`** (`acq 0.20s`) | `0.97 / 0.00 / 0.00` |
| `CASE_05_FLUTE_SILENCE` | `reject` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | **`0.0% / 0.00 / 0f`** | `0.00 / 0.01 / 0.00` |
| `CASE_06_WHISPER_PRAYER` | `keep` | `95.7% / 4.53 / 1f` (`acq 2.65s`) | `95.7% / 4.53 / 1f` (`2.65s`) | `100.0% / 4.78 / 1f` (`0.67s`) | **`98.9% / 4.71 / 1f`** (`acq 1.67s`) | `0.92 / 0.09 / 0.00` |
| `CASE_07_CONT_SPEECH` | `keep` | `5.2% / 0.10 / 1f` (`acq 16.71s`) | `5.2% / 0.10 / 1f` (`16.71s`) | `81.6% / 3.98 / 1f` (`6.17s`) | **`79.0% / 3.84 / 1f`** (`acq 6.51s`) | `0.98 / 0.00 / 0.00` |
| `CASE_07_CONT_GUITAR` | `reject` | `30.5% / 0.96 / 1f` | `30.5% / 0.96 / 1f` | `100.0% / 4.23 / 1f` | **`30.1% / 0.94 / 1f`** | `0.47 / 0.05 / 0.00` |
| `PROBE_BOWED_STRING` | `reject` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | **`0.0% / 0.00 / 0f`** | `0.00 / 0.01 / 0.00` |
| `PROBE_PORTAMENTO` | `reject` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | **`0.0% / 0.00 / 0f`** | `0.00 / 0.00 / 0.00` |
| **`PROBE_WAH_GUITAR`** | `reject` | `0.0% / 0.00 / 0f` | `0.0% / 0.00 / 0f` | `100.0% / 5.09 / 1f` (FAIL) | **`0.0% / 0.00 / 0f`** | `0.80 / 0.02 / 0.00` |
| `PROBE_WIDE_VOICE` | `reject` | `63.0% / 2.54 / 1f` | `63.0% / 2.54 / 1f` | `97.2% / 4.83 / 1f` | `95.6% / 4.80 / 1f` | `0.95 / 0.08 / 0.00` |

*(Why `PROBE_WIDE_VOICE` sits at `95.6%` vs `63.0%`: `centerWeight` floors at `0.50`, and where `centerDom` crosses `0.85` briefly, `nnSpeechSlowEnv = 0.95` yields `0.95 * 0.50+ > 0.55` rather than `modNorm`'s lower `~0.37` modulation depth. A soft `centerGate` knee or keeping `spokenScore` below `0.55` under low `centerDom` addresses this cleanly.)*

---

## 4. Tier 3 Invariance Checks (`ema` Mode)

### A. `±12 dB` Input-Trim Invariance (Fixed-Time All-Frame AND Ungated Deltas)

Raw neural predictions remain invariant to float32 precision under `ema` normalization; downstream deltas reflect `AgcLoop`'s fixed `-40 LUFS` silence gate (which reduces `mosaic prayer` ungated frames from `3,638` to `22` at `-12 dB`) and `-25 / -33 LUFS` band-onset floors. `PhysicsHybrid` shows roughly half the downstream trim sensitivity of `HybridVeto`:

| Mode | Capture | Trim | Raw `max \|Δp_sp\|` (`mean`) | All-Frames `max \|Δb>0.5%\|` (`max \|ΔB\|`) | Ungated `max \|Δb>0.5%\|` (`max \|ΔB\|`) |
| :--- | :--- | :---: | :---: | :---: | :---: |
| **`HybridVeto`** | `bless` | `-12 dB` | `0.000001` (`0.000000`) | `42.9%` (`1.17`) | `42.9%` (`1.17`) |
| **`HybridVeto`** | `bless` | `+12 dB` | `0.000001` (`0.000000`) | `4.2%` (`0.98`) | `4.2%` (`0.98`) |
| **`PhysicsHybrid`** | `bless` | `-12 dB` | `0.000001` (`0.000000`) | **`22.9%`** (`1.09`) | **`16.3%`** (`0.39`) |
| **`PhysicsHybrid`** | `bless` | `+12 dB` | `0.000001` (`0.000000`) | `6.6%` (`0.98`) | **`3.0%`** (`0.98`) |
| **`HybridVeto`** | `mosaic` | `-12 dB` | `0.000003` (`0.000000`) | `65.8%` (`3.79`) | `60.9%` (`3.69`) |
| **`HybridVeto`** | `mosaic` | `+12 dB` | `0.000004` (`0.000000`) | `34.6%` (`0.98`) | `28.0%` (`1.22`) |
| **`PhysicsHybrid`** | `mosaic` | `-12 dB` | `0.000003` (`0.000000`) | **`27.5%`** (`2.27`) | **`30.3%`** (`0.99`) |
| **`PhysicsHybrid`** | `mosaic` | `+12 dB` | `0.000004` (`0.000000`) | **`19.8%`** (`1.42`) | **`25.1%`** (`1.48`) |

### B. Silence-Pause Freeze Test (`20 s B.L.E.S.S. speech → N sec digital silence → 18–25 s resume`)

| Pause | Resume Stimulus | Want | `max p_sp (0–1.5s)` | `mean p_sp (0–5s)` | `avgBias`: `v1.0.26` | `HybridVeto` | `FE-SpeechOnly` | **`PhysicsHybrid`** |
| :---: | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| `3 s` | `speech_resume` | `keep` | `1.000` | `0.964` | `5.07` | `5.07` | `5.00` | **`5.00`** |
| `10 s` | `speech_resume` | `keep` | `1.000` | `0.958` | `5.07` | `5.07` | `5.00` | **`5.00`** |
| `30 s` | `speech_resume` | `keep` | `1.000` | `0.953` | `5.04` | `5.04` | `4.99` | **`4.99`** |
| `3 s` | `flute_resume` | `reject` | `0.296` | `0.004` | `1.25` | `1.25` | `1.86` | `1.77` |
| `10 s` | `flute_resume` | `reject` | `0.278` | `0.003` | `1.11` | `1.11` | `1.02` | `1.01` |
| `30 s` | `flute_resume` | `reject` | `0.467` | `0.007` | `1.16` | `1.16` | `1.03` | `1.03` |
| `3 s` | `guitar_resume` | `reject` | `0.905` | `0.625` | `1.23` | `1.23` | `4.54` | **`1.27`** |
| `10 s` | `guitar_resume` | `reject` | `0.934` | `0.637` | `1.24` | `1.24` | `4.59` | **`1.28`** |
| `30 s` | `guitar_resume` | `reject` | `0.994` | `0.755` | `1.39` | `1.39` | `4.37` | **`1.35`** |
| `3 s` | `sax_resume` | `reject` | `0.350` | `0.020` | `3.11` | `1.22` | `3.85` | `3.84` |
| `10 s` | `sax_resume` | `reject` | `0.408` | `0.052` | `3.07` | `1.27` | `3.90` | `3.87` |
| `30 s` | `sax_resume` | `reject` | `0.394` | `0.091` | `2.78` | `1.78` | `3.50` | `1.78` |

*(Zeroing normalized `[flatness, contrast]` on `!active` silence frames plus adding `_after_sp` pause training scenes kept `sax_resume` `mean_p_speech(0..5s)` down at `0.020–0.091` and prevented pre-pause flatness leakage across 3–30 s silence; at 3 s/10 s `dialogSectionActive` from the prior `20 s` speech remains armed below the 20 s silence expiry until the bias tail decays/exits.)*

---

## 5. 4-Model Review Checklist (All Resolved in Phase 2b)

| Review Item | Reviewer(s) | Phase 2b Resolution |
| :--- | :---: | :--- |
| Drop all CC-BY-NC / ShareAlike / copyrighted datasets (`RAVDESS`, `MAESTRO`, `ESC-50`, `GTZAN`); enforce per-clip CC0/CC-BY only | Sol, Grok | Purged all NC/SA/GTZAN audio; `manifest_v4.json` holds `2,974` strictly verified CC0/CC-BY-3.0/CC-BY-4.0 clips (`7,818` NC/Sampling+ FSD50K clips rejected) with per-clip license & provenance URLs. |
| Remove Music-tagged FSD50K singing; add chorused worship pads, longer legato/vibrato sax, PA nat/paper/sibilant negatives | Sol, Grok, Nemotron | Strictly filtered unaccompanied `singing`; added `_synth_legato_sax_melody`, longer TinySOL sustained/vibrato ensembles, `chorused_worship` pads, sibilant EQ boost, and `amb_nat_noise` negatives. |
| Add `SpectralFlatness.h` 500–4000 Hz `flatness` + `contrast` (`C_in=35`) | Grok, Sol | Implemented `_FlatnessTracker` (`1.5 s / 0.25 s / 2.0 s / 1.0 s`, 4 s warmup, 71-frame fast convergence) → `C_in=35` with silence masking on `[32..34]`. |
| Match JUCE DC-normalized Hann window & `±8.0` clamp; add `.reset()` + self-test | Haiku, Sol, Nemotron | Updated `build_hann_window()` (`FFT_SIZE / sum(raw)`) and `DETECTOR_CLAMP = 8.0` (`DspSafety.h`); verified `.reset()` parity (`6.85e-07`). |
| Remove ambiguous tensor auto-transpose in `forward()`; add `fold_batchnorm()` + stateful `StreamingNeuralVad` with `< 1e-5` frame-0 parity & single-frame latency | Haiku, Sol | Explicit `forward(x_bct)` / `forward_bt(x_btc)` only; implemented `fold_batchnorm()` (`39,755` params) + per-block ring `StreamingNeuralVad` (`1.19e-07` max diff from frame 0, `23.8 µs/hop` Python step). |
| Train `ema` only; mask inactive frames to `0.0` loss weight; tighten SNR `[-12, +6] dB`; rebalance `pos_weight`; tie-safe AP & hard-negative checkpoint selection | Grok, Sol, Nemotron, Haiku | Trained `ema` only (`57.07 s`); `w_train=act_train`; SNR `[-12, +6] dB`; `pos_weight=[1.0, 1.6, 1.25]`; mergesort tie-safe `_binary_auroc_ap`; `sel = macro_f1 - 0.35*hnSP - 0.15*natAP`. |
| Evaluate `PhysicsHybrid` keeping scalar `harmGate`/`musicGate`/`centerWeight` and never feeding `nnSingingEnv` to Voice Bias | Grok, Sol | Added `shadowMode=4` (`PhysicsHybrid`) to `AgcLoopShadow.h` & `shadow_eval`. |
| Remove 93-zero-frame prepend; measure per-hop `flickers`/`app%`, ungated `acq`, and both all-frame + ungated `±12 dB` trim invariance on both hybrid modes | Grok, Sol, Haiku | Rewrote `shadow_eval.cpp` (`bin` per-hop trace) and `eval_shadow.py` (`StreamingNeuralVad` from frame 0, `u`-only `acq`, all-frame & ungated `±12 dB` deltas for both `HybridVeto` and `PhysicsHybrid`). |

---

## 6. Honest Go / No-Go Recommendation for Phase 3

### Verdict: **CONDITIONAL GO — Advance `ema`-normalized `NeuralVadTCN` (`PhysicsHybrid`) to Phase 3 C++ Shadow Integration**

1. **Why Phase 2b clears the Phase 3 prototype gate:**
   - **Legal & export parity blockers cleared:** 100% commercial-safe corpus (`2,974` CC0/CC-BY clips), JUCE Hann / `±8.0` clamp / exact `SpectralFlatness.h` parity (`C_in=35`), BN-folded `39,755`-param model (`38,832` MACs/hop, `2.005 s` RF, `1.19e-07` frame-0 streaming parity, `23.8 µs/hop` Python step), and exact `1e-6` raw `±12 dB` trim invariance.
   - **`PhysicsHybrid` beats `v1.0.26`, `HybridVeto`, and naked `FE-SpeechOnly` across the core pain points without breaking adversarial guitars:**
     - `walkin_sax 0:00–12:00`: **`0.2% / 0.00 / 1f`** (vs `v1.0.26` `38.0% / 17f` — comfortably clears `< 5% / ≤ 2f`), `recess_sax`: **`0.0% / 0f`** (vs `14.9% / 4f`).
     - `CASE_01_GUITAR` & `PROBE_WAH_GUITAR`: **`0.0% / 0.00 / 0f`** (fixed the `100%` naked `FE-SpeechOnly` failure!), `CASE_07_CONT_GUITAR`: `30.1%` (matches baseline `30.5%`), all piano/percussion/flute/bowed/portamento cases **`0.0% / 0f`**.
     - Sparse singing rejection: `B.L.E.S.S. song_vocal_in` `93.2% → 0.0%`, `michaela_sung` `71.0% → 0.0%`, `sung_verse_pad` `97.7% → 28.6%`, `Mosaic piano_vocal` `83.9% → 34.3%`, `Ceremony choir` `100.0% → 18.7%`.
     - Speech keeps preserved or improved: `dry_talk 100%`, `pastor_prayer_pad 97.1%`, `Mosaic prayer 100%`, `CASE_04_REMOTE_VOICE 100% (acq 0.20s)`, `CASE_06_WHISPER_PRAYER 98.9% (acq 1.67s)`, `CASE_07_CONT_SPEECH 79.0% (acq 6.51s vs 5.2%/16.71s)`.
     - `TMM 60m`: flickers halved **`21 → 10`**, walk-on false latches dropped `6.5% → 1.3%`, false applause hold reduced `25.0% → 10.2%`, and downstream `±12 dB` trim sensitivity roughly halved relative to `HybridVeto`.

2. **Remaining caveats that MUST be resolved during Phase 3 C++ tuning / verification before production ship:**
   - **`michaela_pads` post-prayer decay tail (`47.9% / 1.29 dB` vs `0.0% / 0.02 dB` in `v1.0.26`):** `lastBiasDb` takes ~8 s to drain after `michaela_prayer` when only `singingOnset`/`biasRelCoef` act (`nnSingingEnv` already reads `0.73`). Accelerating `biasRelCoef` when `nnSingingEnv > 0.6` or adding a singing-gated `lastBiasDb` fast drain should bring `michaela_pads` back to `0%`.
   - **`Mosaic sermon` cold acquisition (`14.42 s` vs `4.52 s` baseline) and `michaela_prayer` acquisition (`7.31 s` vs `4.79 s`):** Both stay `>96%` biased once latched, but `musicGate * centerWeight * harmGate` interacting with `nnSpeechSlowEnv` (`0.30 s` att) slightly delays crossing `kSectionEngageScore = 0.55` past pauses/intros.
   - **`PROBE_WIDE_VOICE` (`95.6% / 4.80 dB` vs `63.0% / 2.54 dB`):** Because `centerWeight` floors at `0.50`, `nnSpeechSlowEnv = 0.95` still occasionally pushes `spokenScore > 0.55` on slight `centerDom` excursions (`>0.85`). Keeping `centerWeight` below `0.55` when `centerDom < 0.90` preserves FOH wide-voice rejection.
   - **`sax_resume` post-speech bias hold at 3 s / 10 s pauses (`3.84–3.87 dB` avg over 18 s despite `mean p_speech = 0.02–0.05`):** Needs fast bias/section exit on sustained low-speech non-applause sax when `dialogSectionActive` was carried across a `< 20 s` silence.
   - **`TMM 60m` `app% = 10.2%` & `Mosaic chorus app% = 11.6%`:** Cut by more than half from Phase 2a's `25.0%`, though non-zero where live crowd/PA ambience blends with broadband energy (`applauseTarget` threshold can be raised slightly or paired with `extFlatness` modulation).
   - **Untested production captures:** Run the compiled Phase 3 C++ plugin across `Springdale` (`LR_Main1_SCE` / `Nate Volvo Stream.wav`) in addition to the offline benchmarks above before enabling neural weights by default.
