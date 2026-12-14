# AGENTS.md

Guide for AI coding agents and contributors working in this repository. Standard build, test, and audit commands live in [`README.md`](README.md); architecture details live in [`wiki/Home.md`](wiki/Home.md).

## Project overview

Livestream Leveler is a single JUCE 8 / C++20 audio plugin (AU, VST3, Standalone on macOS; VST3 and Standalone on Windows/Linux) plus test and verification CLIs, built with CMake. JUCE `8.0.18-security` is fetched via `FetchContent` on the first `cmake` configure (requires network once; cached under `build/_deps/` afterward), and `scripts/patch_juce_standalone.py` patches `juce_StandaloneFilterWindow.h` for the Mono-aware Standalone Audio Settings panel.

### Default open-source build flags
`STREAM_LEVELER_ENABLE_LICENSING`, `STREAM_LEVELER_ENABLE_BETA_EXPIRY`, and `STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS` all default to **OFF**. In default builds, the plugin opens directly to the main meters/AGC UI with no trial screen, no activation overlay, no machine-ID reads, and no compiled-in keyserver workers.

If an older `build/` cache still has `STREAM_LEVELER_ENABLE_BETA_EXPIRY=ON`, reconfigure with all three flags explicitly `OFF` or DSP tests will hit expired passthrough past the date in `source/BetaConfig.h`. Pass `-DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF` so builds do not copy bundles into system plugin folders.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release \
  -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF \
  -DSTREAM_LEVELER_ENABLE_LICENSING=OFF \
  -DSTREAM_LEVELER_ENABLE_BETA_EXPIRY=OFF \
  -DSTREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS=OFF
cmake --build build --target StreamLevelerTests --parallel
ctest --test-dir build --output-on-failure
```

### Linux / headless environment notes
- On Linux images where `c++`/`cc` resolve to clang without `libstdc++`, configure with `CC=gcc CXX=g++`.
- Without an audio device, the Standalone app still launches with an "Audio input is muted to avoid feedback loop" banner (no live audio I/O).
- For headless end-to-end DSP verification, use the offline renderer `StreamLevelerRender <in.wav> <out.wav> [--target -14 ...]`, which runs the full processor chain and prints leveler/limiter/comp activity stats.

## DSP detector & testing notes

Since v1.1.0, voice detection combines the pure-C++20 `NeuralVad` 1D-TCN classifier (`source/dsp/NeuralVad.h`, weights in `source/dsp/NeuralVadWeights.h`) with the scalar acoustic detector (`PhysicsHybrid` inside `source/dsp/AgcLoop.h`). At ultrasonic sample rates (352.8/384 kHz), `NeuralVad` falls back to the scalar detector.

### Input choice when testing leveling
The scalar harmonicity gate suppresses sustained tonal content (pure sines, feedback, hum), so a bare tone earns no Voice Bias and no dialog floor, and the music-quiet depth reductions leave it with very little lift. Speech-band crest factor is no longer part of the voice score — it only scales bedness depth — so don't reach for a high-crest tone expecting the dialog path to engage. To exercise the AGC boost path, feed speech-like content (broadband, syllabic bursts and gaps); to exercise the leveler cut / true-peak limiter, feed a loud burst.

The gate's flatness input comes from `SpectralFlatness` (FFT). Unit tests can drive it directly with `AgcLoop::setSpectralFlatness` (~0.15 reads as speech, ~0.01 as a tone); the offline renderer computes it from real audio, so no injection is needed there.

### The voice score freezes far more often than it decays
`scoreEnv` has an instant attack and a 1.5 s release, but the entire detector update sits behind `if (! gated && ! spectrallyCollapsed)`, and applause detection freezes the score on top of that. So the release only runs on live, above-floor, non-applause content that scores low as voice — music arriving, essentially. Anything quiet freezes the score instead of releasing it.

This is load-bearing rather than incidental: it's what keeps the latched dialogue ballistics armed through a pause between sentences. Left free to decay, `scoreEnv` would cross the engage corner in roughly 0.6 s and every sentence would re-earn its 2.5 s of arming. `testAgcSpokenRideSurvivesSilentPause` asserts the gate is what protects this, so it fires if a change keeps the detector live through pauses.

The same freeze makes "simulate a pause" surprisingly hard to write, and three plausible fixtures all fail silently by pinning the score instead of lowering it:

- `fillSpeechLike` at a low level still scores as **voice** — the score reads modulation, not level, so quiet speech is still speech.
- Flat white noise reads as **applause** (low speechFrac, HF-rich, spectrally flat), which freezes the score outright.
- Low-passed rumble (a realistic HVAC room tone) reads as **spectrally collapsed**, which skips the detector entirely.

A vacuous pass here looks exactly like a real one, so print the score and confirm it actually moved before trusting a pause test. Note also that `spokenRideEnv` is updated *after* the section-gap / applause early return, so it holds a stale value while the gain integrator is stalled — harmless, since nothing rides during a stall, but it will freeze a ramp mid-flight and make a longer measurement window read a freeze as a ramp.
