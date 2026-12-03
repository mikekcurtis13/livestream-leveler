# Livestream Leveler — code wiki

Developer map of this repo. The operator manual is [`docs/manual.md`](../docs/manual.md). This wiki describes how the plugin is built and how audio moves through it. Version in `CMakeLists.txt` is **1.0.23**.

Broadcast loudness leveling for a live stream bus: AU, VST3, and Standalone. JUCE 8.0.4, C++20. One processor, header-only DSP, a small set of CLI tools.

## Pages

- [Architecture](Architecture.md) — process, parameters, editor, what is host-visible
- [Signal chain](Signal-Chain.md) — trim, AGC, Vari Comp, Vari Sat, limiter, meters
- [AGC and voice](AGC.md) — how the leveler decides speech vs music, and why the score freezes
- [Licensing and trial](Licensing.md) — MKCL- activation, the 14-day trial, beta builds
- [OSC](OSC.md) — Bitfocus Companion surface
- [Build, test, release](Build-and-Release.md) — CMake targets and CI

## Layout

| Path | Role |
|------|------|
| `source/` | Processor, editor, OSC, licensing |
| `source/dsp/` | AGC, compressor, saturator, limiter, meters |
| `tests/` | Unit tests, offline renderer, DSP bench |
| `docs/` | Manual and sales page |
| `scripts/` | macOS packaging and local install |
| `resources/` | Icons, fonts, installer assets |
| `analysis/` | Offline measurement scripts, not shipped |
| `notes/` | Release backlog |

## The job, in one picture

```mermaid
flowchart LR
    In[Stream bus] --> Trim[Input Trim]
    Trim --> AGC[AGC toward Target LUFS]
    AGC --> Comp[Vari Comp]
    Comp --> Sat[Vari Sat]
    Sat --> OutTrim[Output Trim]
    OutTrim --> Lim[True-peak limiter]
    Lim --> Out[Stream out]
```

Three knobs the operator actually turns — Input Trim, Target LUFS, Voice Offset — sit on the host parameter list. Speed, range, compressor, and saturator are internal defaults. The AGC does the long ride. The compressor and saturator follow whether the program is voice or music. The limiter is the ceiling.
