# Livestream Leveler

Keep your livestream audio clear and consistent no matter what's happening in the room.

- AU, VST3, and Standalone for macOS and Windows.

- Low CPU automatic gain control and vari-mu style compression, 3.5ms latency, True Peak Limiting.

- Open-source: the plugin and distributed binaries are licensed under [GNU AGPLv3](LICENSE) (as required when linking against JUCE 8 under AGPLv3); the standalone DSP code in [`source/dsp/`](source/dsp/LICENSE) is licensed under the **MIT License** (see [third-party notices](THIRD_PARTY_LICENSES.md)).

**Download latest:** [macOS Installer (.pkg)](https://github.com/mikekcurtis13/livestream-leveler/releases/latest/download/LivestreamLeveler-macOS.pkg) · [Windows Installer (.exe)](https://github.com/mikekcurtis13/livestream-leveler/releases/latest/download/LivestreamLeveler-Windows-Setup.exe) · [All Releases & Checksums](https://github.com/mikekcurtis13/livestream-leveler/releases/latest)

**Operator manual:** [`docs/manual.md`](docs/manual.md) · **Code wiki:** [`wiki/Home.md`](wiki/Home.md) · **Agent notes:** [`AGENTS.md`](AGENTS.md)

## Verify It With Your Own AI Agent

Start with the [reproducible checks](#test) and compare your results with the [macOS](https://github.com/mikekcurtis13/livestream-leveler/actions/workflows/build-macos.yml) and [Windows](https://github.com/mikekcurtis13/livestream-leveler/actions/workflows/build-windows.yml) logs for the same commit.

Clone this repository into your own AI coding tool (Claude Code, Codex, Gemini CLI, Cursor, OpenCode, or a local model) and have it audit the code and run the verification suite on your machine. You can find copyable audit prompts below.

### Upfront Disclosure (What an Audit Will Notice)

- **Dormant licensing code (`OFF` by default):** Legacy pre-open-source trial/activation headers remain in `source/` (and keygen CLIs in `source/tools/`) behind `STREAM_LEVELER_ENABLE_LICENSING=OFF` (default). In default builds, `PluginProcessor` unlocks immediately at startup, skips `getMachineId()` and trial disk writes, and compiles out the network activation workers (`#if STREAM_LEVELER_ENABLE_LICENSING`) — zero outbound HTTP requests and zero keyserver URLs in the binary.
- **Localhost-only OSC (`127.0.0.1`):** `source/OscBridge.cpp` binds UDP `9000` and sends meter/status feedback to UDP `9001` strictly on loopback (`127.0.0.1`) for Bitfocus Companion. No LAN or external sockets are opened. Note: any local process on the same machine can send OSC commands to `127.0.0.1:9000` without authentication.
- **Standalone Audio Settings patch:** At CMake configure time, [`scripts/patch_juce_standalone.py`](scripts/patch_juce_standalone.py) patches JUCE's fetched `juce_StandaloneFilterWindow.h` inside `build/_deps/` so **Options → Audio/MIDI Settings** opens `source/StandaloneAudioSettings.cpp` (a Mono-aware, input-first device panel). It does not touch DSP, networking, or AU/VST3 code.
- **Pure C++20 Neural VAD:** `source/dsp/NeuralVad.h` runs causal inference on 39,755 compile-time `static constexpr float` weights (`source/dsp/NeuralVadWeights.h`) trained on permissive CC0/CC-BY datasets + synthetic audio via `analysis/neural_vad/`. No external ML runtime, no downloads, and no heap allocations.
- **macOS Standalone permissions:** Standalone requests microphone access (starting with input muted to prevent feedback) and includes a legacy Bluetooth MIDI entitlement for hardened-runtime compatibility; AU/VST3 plugins have empty entitlements.

### Copy-Paste Audit Prompts

#### 1. Is it safe and private? (Network, Files, Permissions, Dormant Licensing)
> Audit this repository under its default CMake build (`STREAM_LEVELER_ENABLE_LICENSING=OFF`, `STREAM_LEVELER_ENABLE_BETA_EXPIRY=OFF`). Check `CMakeLists.txt`, `scripts/patch_juce_standalone.py`, `source/PluginProcessor.cpp`, `source/PluginEditor.cpp`, `source/OscBridge.cpp`, `source/StandaloneDeviceLock.h`, and `.github/workflows/`.
> Report with exact `file:line` citations:
> 1. Whether any outbound internet request, machine-ID read, or licensing/trial code is reachable in the default build (and if built, confirm `strings` on the Release binary contains no `railway.app` keyserver URL).
> 2. Every network socket opened, what interface/port it binds to, and what it accepts.
> 3. Every file path read or written on disk, and every OS entitlement/permission requested.
> 4. What `CMakeLists.txt` downloads or patches during configure.

#### 2. Will it run stable in my DAW? (Real-Time Audio Thread & Crash Safety)
> Audit `LivestreamLevelerProcessor::prepareToPlay`, `processBlock`, `processBlockBypassed`, `processInternal`, `tryApplyState`, and all headers in `source/dsp/`.
> Check for heap allocations, locks/mutexes, blocking I/O, data races, denormal spikes, NaN/Inf handling, oversized buffer handling, and hostile state/preset restore risks.
> Map each finding to existing test coverage in `tests/StreamLevelerTests.cpp` and `tests/StreamLevelerHostParity.cpp`, and flag any real risks or gaps for my OS and DAW.

#### 3. Build and Verify on My Machine
> Record the commit, CPU, OS, compiler and build configuration. Inspect `CMakeLists.txt` and `scripts/patch_juce_standalone.py`. Follow the README Test section in a fresh build directory with plugin copying disabled. Run the public suite, the hosted VST3 check and `StreamLevelerBench --live`. Keep system plugin folders untouched.
>
> Report failures, skips and anything you couldn't verify. For each buffer size, compare detector-hop and between-hop timings with the callback budget. Repeat any outliers at idle. Distinguish offline timing excursions from audio dropouts observed in a host. Give a recommendation for my DAW and interface, with the strongest evidence against it and steps to reproduce any concerns.

---

## How Does It Work?

### Signal Flow

```text
Input Trim → Loudness AGC → Vari-Mu Compressor → Harmonic Saturator → True-Peak Limiter
                                 ↑                        ↑
                     [Hybrid Speech / Music Detector + Neural Classifier]
```

1. **Input Trim** sets the static landing level (manual or via the 10-second **Learn** calibration) so typical full-band program hits near your target before the AGC works.
2. **Loudness AGC (`source/dsp/AgcLoop.h`)** rides long-term program loudness toward **Target LUFS** using an ITU-R BS.1770-4 K-weighted detector. A **Floor** noise gate (with hysteresis) freezes the gain integrator during silence or low room tone so HVAC/ambience isn't pulled up between cues.
3. **Adaptive Compressor (`source/dsp/VariComp.h`) & Saturator (`source/dsp/VariSaturator.h`)** add gentle broadcast glue and phone-speaker bass translation, automatically morphing their character between voice and music based on what the detector hears.
4. **True-Peak Limiter (`source/dsp/TruePeakLimiter.h`)** is a 4× linear-phase oversampled brickwall with 1 ms lookahead (~3.5 ms total reported latency) that catches inter-sample peaks cleanly at your chosen ceiling (`−1` to `−6 dBTP`). Bypass crossfades against a latency-matched dry delay while keeping the detectors warm.

### Detector Circuit & Neural Classifier

A standard broadband leveler treats a quiet speaker and a quiet acoustic song the same way — either dragging speech up until it's way louder than the band, or pumping on room tone and applause. Livestream Leveler solves this with a two-part **PhysicsHybrid** voice detector:

- **Acoustic front-end (`source/dsp/SpectralFlatness.h` + `AgcLoop.h`):** Extracts spectral flatness, band energies, harmonicity, and modulation cues from the pre-AGC signal. Sustained tones (hums, feedback, flutes) and broadband applause are rejected or frozen rather than mistaken for speech.
- **Pure-C++20 1D-TCN classifier (`source/dsp/NeuralVad.h`):** Runs a causal, depthwise-separable neural network (39,755 static float32 weights in `NeuralVadWeights.h`, zero allocations, no external ML runtime) on 35 streaming features per hop to separate **spoken voice** from **music and sung vocals** — even over ambient pads.
- **Voice Offset & Smooth Morphing:** When a spoken section latches, the AGC lowers its effective target by **Voice Offset** (default 7 LU) so a speaker sits at a natural perceived loudness relative to full-band music, and freezes the voice state across brief pauses between sentences. That same speech/music signal smoothly blends `VariComp` and `VariSaturator` between voice and music settings, with a fast 60 Hz low-frequency surge override so a sudden kick or bass entrance snaps immediately back to music behavior.

For full DSP internals and tuning corners, see [`wiki/Signal-Chain.md`](wiki/Signal-Chain.md) and [`wiki/AGC.md`](wiki/AGC.md).

---

## Where to Start Reading (For C++ / JUCE Developers)

- **Audio entry point:** [`source/PluginProcessor.cpp`](source/PluginProcessor.cpp) (`prepareToPlay`, `processBlock` → `processInternal` → `processInternalChunk`)
- **Header-only DSP chain (`namespace mkc::dsp`):** [`source/dsp/`](source/dsp/) — `KWeighting.h`, `SpectralFlatness.h`, `NeuralVad.h` + `NeuralVadWeights.h` (generated float table), `AgcLoop.h`, `VariComp.h`, `VariSaturator.h`, `TruePeakLimiter.h`, `LoudnessMeter.h`, `DspSafety.h`
- **UI & Presets:** [`source/PluginEditor.cpp`](source/PluginEditor.cpp), [`source/PresetBar.h`](source/PresetBar.h), [`source/FactoryPresets.h`](source/FactoryPresets.h)
- **Localhost OSC bridge:** [`source/OscBridge.h`](source/OscBridge.h) / [`source/OscBridge.cpp`](source/OscBridge.cpp)
- **Standalone I/O settings & device lock:** [`source/StandaloneAudioSettings.cpp`](source/StandaloneAudioSettings.cpp), [`source/StandaloneDeviceLock.h`](source/StandaloneDeviceLock.h)
- **Tests & real-host parity:** [`tests/StreamLevelerTests.cpp`](tests/StreamLevelerTests.cpp) (unit, RT zero-alloc trap, concurrency, Python/C++ `NeuralVad` parity), [`tests/StreamLevelerHostParity.cpp`](tests/StreamLevelerHostParity.cpp)

*Naming note:* CMake targets, the bundle ID (`com.michaelcurtis.streamleveler`), and the `Application Support/StreamLeveler/` preset folder retain the original `StreamLeveler` name so existing DAW sessions and upgrades stay compatible with **Livestream Leveler**.

---

## Build

Requires CMake 3.22+, a C++20 compiler, Python 3 (for `scripts/patch_juce_standalone.py`), and network access on first configure (JUCE `8.0.18-security` is fetched via `FetchContent`).

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF
cmake --build build --parallel
```

Licensing (`STREAM_LEVELER_ENABLE_LICENSING`), beta expiry (`STREAM_LEVELER_ENABLE_BETA_EXPIRY`), and legacy `SLVL-` keys all default `OFF` — the plugin builds and runs unlocked out of the box with no trial prompt, activation server, or internet requirement.

User-level local install on macOS (copies AU/VST3 into `~/Library/Audio/Plug-Ins/`):

```bash
cmake --build build --target StreamLeveler_InstallLocalMac
```

## Test

The public suite uses generated signals and a checked-in neural reference. No show recordings, Python ML environment or installed plugin are required. From a fresh clone on macOS or Linux, run

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF
cmake --build build --config Release --parallel --target StreamLeveler_VST3 StreamLevelerTests StreamLevelerHostParity StreamLevelerBench
ctest --test-dir build -C Release --verbose
build/StreamLevelerHostParity_artefacts/Release/StreamLevelerHostParity --vst3 "$PWD/build/StreamLeveler_artefacts/Release/VST3/Livestream Leveler.vst3"
build/StreamLevelerBench_artefacts/Release/StreamLevelerBench --live
```

On Windows, use the same CMake and CTest commands in PowerShell. Append `.exe` to the two program names. For a longer run, replace `--live` with `--soak`.

| Check | What to look for |
|---|---|
| CTest | Read the verbose log for individual assertions and optional recording skips. A configured recording that can't be opened fails the test. |
| Hosted VST3 | The built plugin opens its editor, produces finite, non-silent stereo audio and recalls Target LUFS after a change. Adding a registered AU with `--au "AudioUnit:Effects/aufx,Slvl,MiCu"` on macOS also compares latency and samples. |
| `--live` | 48 kHz at 32, 64, 128, 256 and 512 samples, four serial instances at 64, and 192 kHz at 32. Each group reports callback counts, percentiles, maximum time and callbacks exceeding the full buffer duration. |
| `--soak` | Two hours of continuous synthetic program processed offline at 48 kHz/512, in one instance without resets. Both modes fail on non-finite output, samples above full scale, a channel silent for one second, or missing timing groups. |

The benchmark measures wall time inside the processor, including OS preemption. At 192 kHz/32, only one callback in 128 completes a detector hop. Check the hop row even when the overall p99 looks good. For small groups, p99.99 can equal the maximum. Timing is diagnostic and does not determine the exit code. The host, drivers and other plugins share the same deadline.

Before a gig, replay a representative program in your actual session with the editor open and closed. Monitor the host's dropout counter and record the output. Exercise bypass, snapshot recall and transitions between speech, music and applause. Compare against the same session without the plugin.

Full macOS live-stability & hosted VST3/AU parity suite (`ctest` + `auval` + `pluginval` strictness 10 + hosted VST3/AU sample parity + Standalone launch — note: this script installs the built AU/VST3 bundles into `~/Library/Audio/Plug-Ins/` before validating):

```bash
./scripts/test-live-hosts-mac.sh
```

Optional regression tests use private recordings with specific scene timings. Set the six WAV paths listed in `CMakeLists.txt` or export those names as environment variables. The separate six-section test uses the `STREAM_LEVELER_GOOGLE_STRESS_AUDIO` environment variable. Enable `STREAM_LEVELER_PRINT_AUDIO_METRICS=1` to see window measurements. Arbitrary recordings will not match these assertions. For your own recordings, use `StreamLevelerRender` with a new output path.

## Layout

| Path | Purpose |
|------|---------|
| `source/` | Plugin processor, editor, presets, OSC bridge, standalone I/O, dormant licensing headers |
| `source/dsp/` | MIT-licensed header-only AGC, C++20 `NeuralVad` + weights, compressor, saturator, limiter, meters |
| `source/tools/` | Dormant legacy keygen/init-keys CLIs (only built when `STREAM_LEVELER_ENABLE_LICENSING=ON`) |
| `tests/` | Unit/RT-safety tests, offline render helper, DSP bench, hosted VST3/AU parity harness |
| `docs/` | Operator manual (Markdown + HTML) and historical design notes |
| `wiki/` | Developer architecture, signal chain, AGC, OSC, and build reference |
| `scripts/` | macOS packaging, local install, live-host test suite, JUCE standalone header patch |
| `resources/` | Icons, fonts, installer assets & entitlements |
| `analysis/` | Offline `neural_vad/` training/export pipeline & synthetic probes (not shipped) |
| `.github/workflows/` | macOS & Windows CI, `pluginval`/`auval` validation, and tagged GitHub Releases |

## Release

Tagged pushes (`v*`) trigger CI in `.github/workflows/` — Windows runs tests and `pluginval` on pull requests and `main`; macOS runs tests, `pluginval`, `auval`, and `StreamLevelerHostParity` on PRs touching source/tests/CMake. Signing, notarization, SHA-256 generation, and publishing installers directly to this repository's GitHub Releases are tag-only. The version in `CMakeLists.txt` must match the git tag.

## Utilities

| Target | Description |
|--------|-------------|
| `StreamLevelerRender` | Offline WAV renderer through the full processor chain |
| `StreamLevelerBench` | Manual DSP cost benchmark |
| `StreamLevelerHostParity` | Hosted VST3/AU parity, GUI lifecycle, and state verifier |
| `StreamLevelerKeygen` *(opt-in)* | Legacy symmetric beta key generator (`source/tools/`, requires `STREAM_LEVELER_ENABLE_LICENSING=ON`) |
| `StreamLevelerInitKeys` *(opt-in)* | Legacy RSA keypair generator (`source/tools/`, requires `STREAM_LEVELER_ENABLE_LICENSING=ON`) |
