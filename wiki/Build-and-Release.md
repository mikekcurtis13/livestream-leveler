# Build, test, release

[Home](Home.md) · [Licensing and trial](Licensing.md)

CMake 3.22+, C++20, and Python 3 (for `scripts/patch_juce_standalone.py`). First configure fetches JUCE `8.0.18-security` with `FetchContent` (network once, then cached in `build/_deps/`).

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF
cmake --build build --parallel
```

Open-source unlocked defaults: `STREAM_LEVELER_ENABLE_LICENSING`, `STREAM_LEVELER_ENABLE_BETA_EXPIRY`, and `STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS` all default `OFF`.

```bash
-DSTREAM_LEVELER_ENABLE_LICENSING=OFF
-DSTREAM_LEVELER_ENABLE_BETA_EXPIRY=OFF
-DSTREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS=OFF
-DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF
```

`COPY_AFTER_BUILD` defaults off so a bare configure never writes into system plugin folders. Pass `-DSTREAM_LEVELER_COPY_AFTER_BUILD=ON` locally if desired, or on macOS run `cmake --build build --target StreamLeveler_InstallLocalMac` to copy AU and VST3 after a build. Formats are VST3, AU, and Standalone on Apple; VST3 and Standalone elsewhere. Deployment target 10.15, universal `arm64;x86_64`.

On Linux images where `c++` is clang and libstdc++ will not link, configure with `CC=gcc CXX=g++`.

## Targets

| Target | CTest? | Role |
|--------|--------|------|
| `StreamLeveler` | — | The plugin (AU, VST3, Standalone) |
| `StreamLevelerTests` | yes | Processor + DSP + RT-alloc + concurrency + legacy license checks. No third-party framework. |
| `StreamLevelerHostParity` | no | Loads real VST3 (and AU on macOS), opens GUI, verifies sample parity & cross-format state |
| `StreamLevelerRender` | no | `StreamLevelerRender in.wav out.wav`. Full chain, prints activity stats. |
| `StreamLevelerBench` | no | Manual DSP cost (isolated stages + full `LivestreamLevelerProcessor::processBlock`). |
| `StreamLevelerKeygen` | no | Legacy opt-in CLI (`source/tools/`, only built when `STREAM_LEVELER_ENABLE_LICENSING=ON`). |
| `StreamLevelerInitKeys` | no | Legacy opt-in RSA keygen CLI (`source/tools/`, only built when `STREAM_LEVELER_ENABLE_LICENSING=ON`). |

```bash
cmake --build build --target StreamLevelerTests
ctest --test-dir build --output-on-failure
```

Optional golden-audio tests take WAV paths as CMake cache variables (`STREAM_LEVELER_MOSAIC_PRE_WAV` and the other `STREAM_LEVELER_*_WAV` entries in `CMakeLists.txt`). Unset, those cases skip. The renderer is the right tool for a long fixture. Speech-like audio exercises AGC boost. A loud burst exercises the leveler cut and the limiter. A bare tone will not look like dialog — see [AGC and voice](AGC.md).

`StreamLevelerTests` compiles `PluginProcessor.cpp` with `STREAM_LEVELER_PROCESSOR_TEST`. That build starts licensed, skips trial disk writes, and has no editor.

## CI

`.github/workflows/build-windows.yml` runs tests on pull requests and on `main`. Signing and the installer are tag-only.

`.github/workflows/build-macos.yml` runs on `v*` tags, PRs touching source/tests/CMake, and `workflow_dispatch`. A tag must match `project(StreamLeveler VERSION …)` in `CMakeLists.txt` (`v1.1.2` or `v1.1.2-rc1`). Signed, notarized macOS installers and signed Windows installers/ZIPs publish directly to this repository's GitHub Releases with SHA-256 checksums.

Local macOS post-build also ad-hoc signs each bundle after swapping `Icon.icns`, and stamps a Bluetooth usage string on the Standalone `Info.plist`. That seal is what lets microphone permission persist across relaunch.
