# Livestream Leveler — code wiki

Developer map of this repo. The operator manual is [`docs/manual.md`](../docs/manual.md). This wiki describes how the plugin is built and how audio moves through it. Version in `CMakeLists.txt` is **1.1.2**.

Broadcast loudness leveling for a live stream bus: AU, VST3, and Standalone. JUCE 8.0.18-security, C++20. One processor, header-only DSP (including a pure C++20 `NeuralVad` voice classifier), and a small set of test/verification tools. Open-source (GNU AGPLv3) and unlocked out of the box.

## Pages

- [Architecture](Architecture.md) — process, parameters, editor, what is host-visible
- [Signal chain](Signal-Chain.md) — trim, AGC, Vari Comp, Vari Sat, limiter, meters
- [AGC and voice](AGC.md) — how the leveler decides speech vs music, and why the score freezes
- [Licensing and trial (dormant)](Licensing.md) — legacy opt-in build flags (OFF by default in open-source builds)
- [OSC](OSC.md) — Bitfocus Companion surface
- [Build, test, release](Build-and-Release.md) — CMake targets and CI

## Layout

| Path | Role |
|------|------|
| `source/` | Processor, editor, OSC, standalone settings, dormant licensing headers |
| `source/dsp/` | AGC, C++20 `NeuralVad` + weights, compressor, saturator, limiter, meters |
| `source/tools/` | Dormant legacy keygen/init-keys CLIs (only built when licensing is ON) |
| `tests/` | Unit tests, offline renderer, DSP bench, hosted VST3/AU parity harness |
| `docs/` | Operator manual (Markdown + HTML) and historical design notes |
| `scripts/` | macOS packaging, local install, live-host test suite, JUCE standalone patch |
| `resources/` | Icons, fonts, installer assets |
| `analysis/` | Offline `neural_vad/` training pipeline & synthetic probes (not shipped) |

## The job, in one picture

```mermaid
flowchart LR
    In[Stream bus] --> Trim[Input Trim]
    Trim --> AGC[AGC toward Target LUFS]
    AGC --> Comp[Vari Comp]
    Comp --> Sat[Vari Sat]
    Sat --> OutTrim[Output Trim]
    OutTrim --> Lim[Limiter: Zero Latency or True Peak]
    Lim --> Out[Stream out]
```

Three knobs the operator actually turns — Input Trim, Target LUFS, Voice Offset — sit on the host parameter list. Speed, range, compressor, and saturator are internal defaults. The AGC does the long ride. The compressor and saturator follow whether the program is voice or music. The limiter is the ceiling.
