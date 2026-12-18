# Livestream Leveler

Keep your livestream audio levels clear and consistent no matter what's happening in the room.

![Livestream Leveler plugin interface](docs/screenshots/main-ui.png)

It combines a custom tuned automatic gain control, vari-mu style broadcast compressor, and a selectable zero-latency sample-peak limiter or 4× oversampled true-peak limiter to keep any stream feed, mix minus, or record bus in check.

**Free and open source.** No account, activation key or trial. [Donations](https://www.producedbymkc.com/livestream-leveler-donate) and feedback are welcome.

| Platform | Download | Formats |
|---|---|---|
| macOS | [Installer (.pkg)](https://github.com/mikekcurtis13/livestream-leveler/releases/latest/download/LivestreamLeveler-macOS.pkg) | AU, VST3, Standalone |
| Windows | [Installer (.exe)](https://github.com/mikekcurtis13/livestream-leveler/releases/latest/download/LivestreamLeveler-Windows-Setup.exe) | VST3, Standalone |

[Launch Video](https://youtu.be/CTMulWBl894) · [Releases and checksums](https://github.com/mikekcurtis13/livestream-leveler/releases) · [Changelog](CHANGELOG.md) · [Discussions](https://github.com/mikekcurtis13/livestream-leveler/discussions) · [Operator manual](docs/manual.md) · [Code wiki](wiki/Home.md) · [Agent notes](AGENTS.md)

**Release alerts:** Click **Watch → Custom → Releases** at the top of this repository to get notified when updates ship — the plugin itself makes no network connections.

**Before a gig**, start at 48 kHz and rehearse in your actual host with your usual interface and buffer size. Avoid 192 kHz with a 32-sample buffer for live use. [See the timing results and limitations below](#what-we-tested).

## Using It in vMix and OBS

### vMix (Windows)
vMix natively hosts 64-bit VST3 plugins on inputs and buses.

1. Open **Audio Settings** (the cog icon) on your **Master** or stream bus, go to the **Plugins** tab, and add **Livestream Leveler**.
2. On the **General** tab of that same bus, **uncheck `Automatic Gain Control`**. vMix runs VST3 plugins *before* its built-in Effects and Gain stage; leaving vMix's AGC enabled will re-ride peaks toward −3 dBFS after Livestream Leveler has already leveled and limited the output.
3. Leave vMix's built-in **Compressor** and **Noise Gate** off on that bus so they don't fight Livestream Leveler's AGC and Floor hold.

### OBS Studio (macOS and Windows)
OBS Studio's built-in plugin filter only supports **VST 2.x** — it does not load VST3 or AU plugins natively. To use Livestream Leveler with OBS, choose one of these paths:

- **Standalone app (simplest):** Run the included **Livestream Leveler** standalone app in your audio path and route its output into OBS using a virtual audio device (such as BlackHole on macOS or VB-Cable / interface loopback on Windows).
- **Upstream host:** Insert Livestream Leveler (VST3/AU) in your DAW or live plugin host and send that leveled feed to OBS.
- **Third-party VST3 bridge:** Load Livestream Leveler inside OBS using a third-party VST3 host/wrapper plugin.

## Verify It With Your Own AI Agent

Clone the public repository, open the folder in your coding agent and paste the prompt below. You can also [run the checks yourself](#test).

```sh
git clone --branch v1.1.4 https://github.com/mikekcurtis13/livestream-leveler.git
cd livestream-leveler
git rev-parse HEAD
```

The command above checks out the **v1.1.4 release tag**. A detached HEAD is expected. Compare the printed commit with the [release page](https://github.com/mikekcurtis13/livestream-leveler/releases/tag/v1.1.4). To audit current development instead, omit `--branch v1.1.4`. This release includes [the expanded audit suite](https://github.com/mikekcurtis13/livestream-leveler/pull/44). Run `git diff v1.1.3..v1.1.4 -- source` to verify the only source change is a test-only accessor. The DSP and neural weights are unchanged.

### Copy this audit prompt

> Independently review Livestream Leveler for use on my live audio rig. Record the commit, OS, CPU, compiler and build flags. Identify which findings apply to the released plugin and which apply only to tests or optional code.
>
> 1. Before building, inspect CMakeLists.txt, the JUCE patch script and the release workflows. Trace network connections, file access, permissions, machine identification and licensing from the default plugin build.
> 2. Follow the audio path from prepareToPlay and processBlock through bypass, state changes and the DSP. Look for allocations, blocking calls, races, non-finite samples, timing spikes and unexpected gain changes. Check what the tests actually assert.
> 3. Follow the README Test section in a fresh build directory. Keep installed plugins untouched. Run verbose CTest, the hosted VST3 check and the live buffer benchmark. Compare detector-hop times with the buffer budget, including the worst cases. Repeat outliers with the machine idle.
> 4. Report findings in order of severity with file and line references, reproduction steps and relevant test coverage. Separate observed failures from hypotheses. List skipped checks and anything you could not verify. Explain what still needs a live rehearsal in my DAW. If you cannot run a command, say so.

### Check a downloaded installer

Download the versioned installer and its platform’s `.sha256` file from the [same release](https://github.com/mikekcurtis13/livestream-leveler/releases/tag/v1.1.4). Run the command for your platform in the download folder and compare the full hash it prints with the line for that filename. If they differ, stop before installing.

- macOS Terminal — `shasum -a 256 LivestreamLeveler-1.1.4.pkg`
- Windows PowerShell — `Get-FileHash -Algorithm SHA256 LivestreamLeveler-1.1.4-windows-setup.exe`

For a separate check of the build source, use GitHub CLI with `gh attestation verify <installer-path> --repo mikekcurtis13/livestream-leveler --source-ref refs/tags/v1.1.4`. Replace `<installer-path>` with the downloaded filename.

### What we tested

For the v1.1.4 builds and installer checks, see the [tagged workflows](https://github.com/mikekcurtis13/livestream-leveler/actions?query=branch%3Av1.1.4). The results below come from the pre-release verification suite. The [macOS audit run](https://github.com/mikekcurtis13/livestream-leveler/actions/runs/49410687482) and [Windows audit run](https://github.com/mikekcurtis13/livestream-leveler/actions/runs/49410687666) include the new **Exercise live buffer sizes and report callback timing** step.

| Offline check | Result |
|---|---|
| 48 kHz, 32–512 samples, one instance | Windows recorded no callbacks over budget. macOS recorded two at 512 samples. |
| 48 kHz, 64 samples, four instances on one thread | Both runners stayed within the buffer budget. |
| 192 kHz, 32 samples | All 512 detector callbacks exceeded the 167 µs budget on Windows. macOS recorded five over-budget callbacks overall. |
| Two hours of synthetic audio, 48 kHz/512 | [Local Apple M5 run](https://github.com/mikekcurtis13/livestream-leveler/pull/44) completed 675,000 callbacks without an overrun. Two outliers occurred in separate shorter runs at that setting. |

**A passing build can still have timing outliers.** These offline measurements include OS scheduling delays. They cannot establish the dropout rate of a particular interface or DAW.

**Detection limit.** In a recorded worship mix, a short spoken introduction over instruments was classified as singing before the song began. Voice Offset stayed at zero. A separate prayer over keys and a sermon both engaged Voice Offset. Check transitions like these with your own mixes.

### Where to inspect the default build

- [CMake configuration](CMakeLists.txt) and [JUCE patch](scripts/patch_juce_standalone.py). First configure fetches JUCE at a pinned commit and patches the fetched standalone settings header under `build/_deps/`.
- [Processor](source/PluginProcessor.cpp). The default plugin bypasses trial and machine-ID reads and excludes activation workers. The test, render and benchmark executables compile licensing code with test hooks. Check the actual plugin target when auditing the distributed build.
- [OSC bridge](source/OscBridge.cpp). Bitfocus Companion control listens on `127.0.0.1:9000` over UDP and sends feedback to `127.0.0.1:9001`. Other local processes can send commands without authentication. Close live sessions before running hosted tests.
- [Neural detector](source/dsp/NeuralVad.h). Inference uses compiled weights and runs locally. Python training tools and external model downloads are unnecessary for inference.
- [macOS permissions](CMakeLists.txt). The Standalone app requests microphone access. Check the entitlements and signing steps in the [macOS workflow](.github/workflows/build-macos.yml).

---

## How Does It Work?

### Signal Flow

```text
Input Trim → Loudness AGC → Vari-Mu Compressor → Harmonic Saturator → Ceiling Limiter (Zero Latency or True Peak)
                                 ↑                        ↑
                     [Hybrid Speech / Music Detector + Neural Classifier]
```

1. **Input Trim** sets the static landing level (manual or via the 10-second **Learn** calibration) so typical full-band program hits near your target before the AGC works.
2. **Loudness AGC (`source/dsp/AgcLoop.h`)** rides long-term program loudness toward **Target LUFS** using an ITU-R BS.1770-4 K-weighted detector. A **Floor** noise gate (with hysteresis) freezes the gain integrator during silence or low room tone so HVAC/ambience isn't pulled up between cues.
3. **Adaptive Compressor (`source/dsp/VariComp.h`) & Saturator (`source/dsp/VariSaturator.h`)** add gentle broadcast glue and phone-speaker bass translation, automatically morphing their character between voice and music based on what the detector hears.
4. **Zero Latency Limiter (`source/dsp/ZeroLatencyLimiter.h`, optional mode, 0 samples reported)** is a strictly causal, stereo-linked, instant-attack sample-peak clamp with a 60 ms exponential release. The ceiling reads in dBFS. It guarantees sample peaks at or under the ceiling; inter-sample peaks are not guaranteed, and a 4× overdriven torture test measured a worst reconstructed peak of +4.35 dBTP (5.35 dB over the −1 dBFS ceiling). Bypass outputs the same-sample dry input while keeping the detectors warm.
5. **True Peak Limiter (`source/dsp/TruePeakLimiter.h`, default, ~3.5 ms at 48 kHz)** is a 4× linear-phase oversampled brickwall with 1 ms lookahead that catches inter-sample peaks cleanly at your chosen ceiling (`−1` to `−6 dBTP`). Bypass crossfades against a latency-matched dry delay while keeping the detectors warm.

Pick the limiter mode and ceiling in the **CEILING** menu. The mode is a per-session setting (saved with DAW sessions, untouched by factory or user presets) and notifies the host of the latency change when switched or restored. New instances and pre-v3 sessions default to True Peak; pick Zero Latency in the menu when you need a 0-sample path (e.g., non-PDC live/parallel routing or lower CPU).

### Detector Circuit & Neural Classifier

The **PhysicsHybrid** detector combines acoustic measurements with a neural classifier to decide when to apply Voice Offset.

- **Acoustic front-end (`source/dsp/SpectralFlatness.h` + `AgcLoop.h`):** Extracts spectral flatness, band energies, harmonicity, and modulation cues from the pre-AGC signal. These cues help suppress false speech detections on sustained tones and hold the gain during applause.
- **Pure-C++20 1D-TCN classifier (`source/dsp/NeuralVad.h`):** Runs a causal, depthwise-separable neural network (39,755 static float32 weights in `NeuralVadWeights.h`, zero allocations, no external ML runtime) on 35 streaming features per hop to estimate the probabilities of speech, singing and applause.
- **Voice Offset & Smooth Morphing:** When a spoken section latches, the AGC lowers its effective target by **Voice Offset** (default 7 LU) so a speaker sits at a natural perceived loudness relative to full-band music, and freezes the voice state across brief pauses between sentences. That same speech/music signal smoothly blends `VariComp` and `VariSaturator` between voice and music settings, with a fast 60 Hz low-frequency surge override so a sudden kick or bass entrance snaps immediately back to music behavior.

For full DSP internals and tuning corners, see [`wiki/Signal-Chain.md`](wiki/Signal-Chain.md) and [`wiki/AGC.md`](wiki/AGC.md).

---

## Where to Start Reading (For C++ / JUCE Developers)

- **Audio entry point:** [`source/PluginProcessor.cpp`](source/PluginProcessor.cpp) (`prepareToPlay`, `processBlock` → `processInternal` → `processInternalChunk`)
- **Header-only DSP chain (`namespace mkc::dsp`):** [`source/dsp/`](source/dsp/) — `KWeighting.h`, `SpectralFlatness.h`, `NeuralVad.h` + `NeuralVadWeights.h` (generated float table), `AgcLoop.h`, `VariComp.h`, `VariSaturator.h`, `ZeroLatencyLimiter.h`, `TruePeakLimiter.h`, `LoudnessMeter.h`, `DspSafety.h`
- **UI & Presets:** [`source/PluginEditor.cpp`](source/PluginEditor.cpp), [`source/PresetBar.h`](source/PresetBar.h), [`source/FactoryPresets.h`](source/FactoryPresets.h)
- **Localhost OSC bridge:** [`source/OscBridge.h`](source/OscBridge.h) / [`source/OscBridge.cpp`](source/OscBridge.cpp)
- **Standalone I/O settings & device lock:** [`source/StandaloneAudioSettings.cpp`](source/StandaloneAudioSettings.cpp), [`source/StandaloneDeviceLock.h`](source/StandaloneDeviceLock.h)
- **Tests & real-host parity:** [`tests/StreamLevelerTests.cpp`](tests/StreamLevelerTests.cpp) (unit, RT zero-alloc trap, concurrency, Python/C++ `NeuralVad` parity), [`tests/StreamLevelerHostParity.cpp`](tests/StreamLevelerHostParity.cpp)

*Naming note:* CMake targets, the bundle ID (`com.michaelcurtis.streamleveler`), and the `Application Support/StreamLeveler/` preset folder retain the original `StreamLeveler` name so existing DAW sessions and upgrades stay compatible with **Livestream Leveler**.

---

## Build

Install Git, CMake 3.22 or newer, Python 3 and a C++20 toolchain. Use Xcode Command Line Tools on macOS or Visual Studio with **Desktop development with C++** on Windows. Linux source builds also need JUCE’s audio and GUI development libraries. First configure requires internet access to fetch JUCE `8.0.18-security`. Allow several minutes for the first build.

For an audit, skip to [Test](#test). To build all formats locally, run

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF
cmake --build build --config Release --parallel 4
```

Licensing (`STREAM_LEVELER_ENABLE_LICENSING`), beta expiry (`STREAM_LEVELER_ENABLE_BETA_EXPIRY`), and legacy `SLVL-` keys all default `OFF` — the plugin builds and runs unlocked out of the box with no trial prompt, activation server, or internet requirement.

**Optional macOS install.** This copies the AU and VST3 into `~/Library/Audio/Plug-Ins/` and can replace installed versions. Skip this for an audit.

```bash
cmake --build build --target StreamLeveler_InstallLocalMac
```

## Test

The public suite uses generated signals and a checked-in neural reference. You can run it without installing the plugin, downloading show recordings or setting up Python ML tools. The hosted check needs a graphical desktop. Check the [build prerequisites](#build), then run the commands for your platform from the root of the fresh clone.

### macOS or Linux

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF -DSTREAM_LEVELER_ENABLE_LICENSING=OFF -DSTREAM_LEVELER_ENABLE_BETA_EXPIRY=OFF -DSTREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS=OFF
cmake --build build --config Release --parallel 4 --target StreamLeveler_VST3 StreamLevelerTests StreamLevelerHostParity StreamLevelerBench
ctest --test-dir build -C Release --verbose
build/StreamLevelerHostParity_artefacts/Release/StreamLevelerHostParity --vst3 "$PWD/build/StreamLeveler_artefacts/Release/VST3/Livestream Leveler.vst3"
build/StreamLevelerBench_artefacts/Release/StreamLevelerBench --live
```

### Windows x64 (PowerShell with the Visual Studio generator)

```powershell
cmake -S . -B build -A x64 -DCMAKE_BUILD_TYPE=Release -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF -DSTREAM_LEVELER_ENABLE_LICENSING=OFF -DSTREAM_LEVELER_ENABLE_BETA_EXPIRY=OFF -DSTREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS=OFF
cmake --build build --config Release --parallel 4 --target StreamLeveler_VST3 StreamLevelerTests StreamLevelerHostParity StreamLevelerBench
ctest --test-dir build -C Release --verbose
.\build\StreamLevelerHostParity_artefacts\Release\StreamLevelerHostParity.exe --vst3 "$PWD\build\StreamLeveler_artefacts\Release\VST3\Livestream Leveler.vst3"
.\build\StreamLevelerBench_artefacts\Release\StreamLevelerBench.exe --live
```

### Reading the results

Stop and investigate any failed command. For the two-hour offline check, rerun the last command with `--soak` in place of `--live`.

| Check | What to look for |
|---|---|
| CTest | Read the verbose log for individual assertions and optional recording skips. A configured recording that can't be opened fails the test. |
| Hosted VST3 | The built plugin opens its editor, produces finite, non-silent stereo audio and recalls Target LUFS after a change. Adding a registered AU with `--au "AudioUnit:Effects/aufx,Slvl,MiCu"` on macOS also compares latency and samples. |
| `--live` | 48 kHz at 32, 64, 128, 256 and 512 samples, four instances on one thread at 64, and 192 kHz at 32. Each group reports callback counts, percentiles, maximum time and callbacks exceeding the full buffer duration. |
| `--soak` | Two hours of continuous synthetic program processed offline at 48 kHz/512, in one instance without resets. Both modes fail on non-finite output, samples above full scale, a channel silent for one second, or missing timing groups. |

The benchmark measures wall time inside the processor, including OS preemption. At 192 kHz/32, only one callback in 128 completes a detector hop. Check the hop row even when the overall p99 looks good. For small groups, p99.99 can equal the maximum. Timing is diagnostic and does not determine the exit code. The host, drivers and other plugins share the same deadline.

Stage costs on an Apple M3 Pro (macOS 26.7, Release build, 48 kHz / 512 samples) from `StreamLevelerBench` with no arguments:

| Stage | Throughput | Avg per 512-sample block |
|---|---|---|
| Zero-latency limiter | 7,698x realtime | 1.4 µs |
| True-peak limiter | 82.7x realtime | 129.0 µs |
| Full processor, Zero Latency | 103x realtime | 103.2 µs |
| Full processor, True Peak (default) | 46.9x realtime | 227.5 µs |

`--live` runs the processor in its default True Peak mode; pass `--soak` for the two-hour offline run.

Before a gig, replay a representative program in your actual session with the editor open and closed. Monitor the host's dropout counter and record the output. Exercise bypass, snapshot recall and transitions between speech, music and applause. Compare against the same session without the plugin.

Full macOS live-stability & hosted VST3/AU parity suite (`ctest` + `auval` + `pluginval` strictness 10 + hosted VST3/AU sample parity + Standalone launch — note: this script installs the built AU/VST3 bundles into `~/Library/Audio/Plug-Ins/` before validating):

```bash
./scripts/test-live-hosts-mac.sh
```

Optional regression tests use private recordings with specific scene timings. Set the six WAV paths listed in `CMakeLists.txt` or export those names as environment variables. The separate six-section test uses the `STREAM_LEVELER_GOOGLE_STRESS_AUDIO` environment variable. Enable `STREAM_LEVELER_PRINT_AUDIO_METRICS=1` to see window measurements. Arbitrary recordings will not match these assertions. For your own recordings, use `StreamLevelerRender` with a new output path.

## Reporting a problem

[Open an issue](https://github.com/mikekcurtis13/livestream-leveler/issues/new/choose) using the bug report or DSP/detection edge-case form, and include the release or commit, OS, CPU, host, plugin format, sample rate, buffer size and steps to reproduce. Include relevant log lines and what you heard. Remove private file paths and only share audio you have permission to publish.

For DAW/OBS routing questions, presets, or general discussion, post in [GitHub Discussions](https://github.com/mikekcurtis13/livestream-leveler/discussions). For code contributions, see [CONTRIBUTING.md](CONTRIBUTING.md).

## License

The plugin and distributed binaries are licensed under [GNU AGPLv3](LICENSE). The standalone DSP code in `source/dsp/` uses the [MIT License](source/dsp/LICENSE). See the [third-party notices](THIRD_PARTY_LICENSES.md).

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
