# Offline Research & Neural VAD Training (`analysis/`)

> **Not part of the plugin build.** Nothing in `analysis/` is compiled by `CMakeLists.txt`, linked into any AU/VST3/Standalone binary, or required at runtime.

This directory contains the offline Python training pipeline for the C++20 voice-activity classifier (`source/dsp/NeuralVad.h` / `source/dsp/NeuralVadWeights.h`) plus synthetic adversarial audio generators.

## Contents

### `analysis/neural_vad/` — Active Training & Weight Export Pipeline
Generates the static `constexpr` weights shipped in [`source/dsp/NeuralVadWeights.h`](../source/dsp/NeuralVadWeights.h) and the Python-vs-C++ parity fixture in [`tests/NeuralVadParityFixture.h`](../tests/NeuralVadParityFixture.h).

| File | Role |
|------|------|
| `features.py` | Streaming 35-feature front-end (matched to `source/dsp/SpectralFlatness.h` & `NeuralVad.h`) |
| `model.py` | Causal depthwise-separable 1D-TCN (`NeuralVadTCN`, 39,755 parameters) |
| `dataset.py` | Public CC0/CC-BY corpus downloader and synthetic mixture generator (pass `include_owned=False` to `download_public_corpus()` for public-only training; `include_owned=True` is an opt-in local-stems hook for maintainer experiments) |
| `train.py` | PyTorch training loop with class-balanced focal/BCE losses |
| `export_weights.py` | Exports folded float32 weights to `source/dsp/NeuralVadWeights.h` and generates `tests/NeuralVadParityFixture.h` |

The shipped weights in `source/dsp/NeuralVadWeights.h` (`manifest_v4`) were trained on permissive commercial-safe public corpora (`CC0-1.0`, `CC-BY-3.0`, `CC-BY-4.0` — LibriSpeech, FSD50K with all NC/Sampling+ clips excluded, VocalSet, GuitarSet, TinySOL) plus programmatic DSP synthesis. See [`THIRD_PARTY_LICENSES.md`](../THIRD_PARTY_LICENSES.md) for dataset attribution.

### `analysis/adversarial/` — Synthetic Probe Generators
Deterministic macOS `say` TTS + physical-model synthetic audio generators (`generate_corpus.py`, `generate_probe_assets.py`) used to stress-test speech vs. tonal/percussive music separation without relying on private recordings.
