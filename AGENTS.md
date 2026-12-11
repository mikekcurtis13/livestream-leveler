# AGENTS.md

## Cursor Cloud specific instructions

Livestream Leveler is a single JUCE 8 / C++20 audio plugin (VST3 + Standalone
on Linux; AU is macOS-only) plus small CLI tools, built with CMake. JUCE 8.0.18-security
is fetched via `FetchContent` on the first `cmake` configure (needs network;
cached under `build/_deps/` afterward). Standard build/test commands live in
`README.md`; the notes below are the non-obvious Linux/cloud caveats.

### Use gcc/g++, not the default `c++`
The default `c++`/`cc` alternatives resolve to clang, which fails to link
(`cannot find -lstdc++`) in this image. Configure with the GNU toolchain:

```bash
CC=gcc CXX=g++ cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF \
  -DSTREAM_LEVELER_ENABLE_BETA_EXPIRY=OFF \
  -DSTREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS=OFF
```

### Build/test with the beta gate OFF (otherwise unit tests fail)
CMake now defaults `STREAM_LEVELER_ENABLE_BETA_EXPIRY` (and therefore legacy
SLVL- keys) to OFF. If an existing `build/` cache still has the old ON default,
reconfigure with the flags above or DSP tests fail in expired-passthrough
(~11 assertions) past the date in `source/BetaConfig.h` (30 Jun 2026). CI
(`.github/workflows/build-windows.yml`) always passes OFF. Use
`-DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF` so the post-build step doesn't try to
copy bundles into system plugin folders.

Test: `ctest --test-dir build --output-on-failure` (the `StreamLevelerTests`
target must be built first).

### Running the app headlessly
- A real X server is available at `DISPLAY=:1`; the Standalone GUI
  (`build/StreamLeveler_artefacts/Release/Standalone/Livestream Leveler`) opens
  there. With the beta gate OFF it shows a "Start 14-day trial" screen; click
  it to reach the main meters/AGC UI.
- There is no ALSA audio device in the VM. The app still runs; expect harmless
  `ALSA lib seq_hw.c ... open /dev/snd/seq failed` MIDI warnings and an "Audio
  input is muted to avoid feedback loop" banner (no live audio I/O).
- For headless end-to-end DSP verification, prefer the offline renderer
  `StreamLevelerRender <in.wav> <out.wav> [--target -14 ...]`, which runs the
  full processor chain and prints leveler/limiter/comp activity stats.

### DSP detector note (input choice when testing leveling)
The voice detector's harmonicity gate suppresses sustained tonal content
(pure sines, feedback, hum), so a bare tone earns no Voice Bias and no dialog
floor, and the music-quiet depth reductions leave it with very little lift.
Speech-band crest factor is no longer part of the voice score — it only
scales bedness depth — so don't reach for a high-crest tone expecting the
dialog path to engage. To exercise the AGC boost path, feed speech-like
content (broadband, syllabic bursts and gaps); to exercise the leveler cut /
true-peak limiter, feed a loud burst.

The gate's flatness input comes from the processor's FFT. Unit tests drive it
directly with `AgcLoop::setSpectralFlatness` (~0.15 reads as speech, ~0.01 as
a tone); the offline renderer computes it from real audio, so no injection is
needed there.

### The voice score freezes far more often than it decays
`scoreEnv` has an instant attack and a 1.5 s release, but the entire detector
update sits behind `if (! gated && ! spectrallyCollapsed)`, and applause
detection freezes the score on top of that. So the release only runs on live,
above-floor, non-applause content that scores low as voice — music arriving,
essentially. Anything quiet freezes the score instead of releasing it.

This is load-bearing rather than incidental: it's what keeps the latched
dialogue ballistics armed through a pause between sentences. Left free to
decay, `scoreEnv` would cross the engage corner in roughly 0.6 s and every
sentence would re-earn its 2.5 s of arming. `testAgcSpokenRideSurvivesSilentPause`
asserts the gate is what protects this, so it fires if a change keeps the
detector live through pauses.

The same freeze makes "simulate a pause" surprisingly hard to write, and three
plausible fixtures all fail silently by pinning the score instead of lowering
it:

- `fillSpeechLike` at a low level still scores as **voice** — the score reads
  modulation, not level, so quiet speech is still speech.
- Flat white noise reads as **applause** (low speechFrac, HF-rich, spectrally
  flat), which freezes the score outright.
- Low-passed rumble (a realistic HVAC room tone) reads as **spectrally
  collapsed**, which skips the detector entirely.

A vacuous pass here looks exactly like a real one, so print the score and
confirm it actually moved before trusting a pause test. Note also that
`spokenRideEnv` is updated *after* the section-gap / applause early return, so
it holds a stale value while the gain integrator is stalled — harmless, since
nothing rides during a stall, but it will freeze a ramp mid-flight and make a
longer measurement window read a freeze as a ramp.
