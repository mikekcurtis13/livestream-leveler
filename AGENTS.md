# AGENTS.md

## Cursor Cloud specific instructions

Livestream Leveler is a single JUCE 8 / C++20 audio plugin (VST3 + Standalone
on Linux; AU is macOS-only) plus small CLI tools, built with CMake. JUCE 8.0.4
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
The default build enables a hard beta-expiry gate (`source/BetaConfig.h`, June
30 2026). Past that date the processor enters expired-passthrough mode (audio
passes through unprocessed), so the DSP unit tests fail with ~11 passthrough
assertions. Always build and test with the release flags above
(`-DSTREAM_LEVELER_ENABLE_BETA_EXPIRY=OFF -DSTREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS=OFF`),
which is exactly what CI (`.github/workflows/build-windows.yml`) uses. Use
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
The leveler intentionally ignores low-crest-factor signals (pure sines,
feedback, hum) — a pure tone will NOT be boosted. To exercise the AGC boost
path, feed speech-like content with a high crest factor (broadband, syllabic
bursts/gaps, ~12+ dB crest); to exercise the leveler cut / true-peak limiter,
feed a loud burst.
