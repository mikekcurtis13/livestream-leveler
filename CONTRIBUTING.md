# Contributing to Livestream Leveler

Thanks for helping make Livestream Leveler more reliable for live streams and broadcasts!

This is a solo-maintained project built for real-world live audio rigs, so stability, real-time safety, and a clean interface always take priority over feature count.

## Ways to Help

- **Report bugs or host quirks** using the [Bug Report](https://github.com/mikekcurtis13/livestream-leveler/issues/new?template=bug_report.yml) form. Include your release version, OS/CPU, DAW/host, format (`AU`/`VST3`/`Standalone`), sample rate, and buffer size.
- **Share voice/music detection edge cases** using the [DSP / Voice Detection Edge Case](https://github.com/mikekcurtis13/livestream-leveler/issues/new?template=dsp_detection.yml) form.
- **Ask setup or routing questions** (OBS, Reaper, Logic, Dante, Bitfocus Companion, etc.) in [GitHub Discussions](https://github.com/mikekcurtis13/livestream-leveler/discussions) rather than Issues.
- **Submit pull requests** for bug fixes, docs, tests, or agreed-upon features.

## Before Opening a Pull Request

1. **Open an issue first for large changes** — especially anything touching DSP ballistics, the `NeuralVad` detector, parameter IDs/ranges, or preset serialization. Parameter and state changes must preserve backward compatibility with existing DAW sessions.
2. **Respect real-time audio thread rules** — no heap allocations, locks, file I/O, or blocking calls inside `processBlock` or `source/dsp/`. All DSP code must stay deterministic and safe against NaN/Inf/denormals.
3. **Keep the default build zero-network and unlocked** — do not introduce telemetry, automatic update checks, or runtime network calls into the default plugin build.
4. **Read [`AGENTS.md`](AGENTS.md) and [`wiki/Home.md`](wiki/Home.md)** if you are modifying `source/dsp/` or tests; they explain important detector behaviors (like score freezing during pauses) that are easy to break accidentally.

## Building & Testing Locally

Run the default open-source test suite before opening a PR (see [`README.md`](README.md#test) for Windows PowerShell commands and full details):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF \
  -DSTREAM_LEVELER_ENABLE_LICENSING=OFF \
  -DSTREAM_LEVELER_ENABLE_BETA_EXPIRY=OFF \
  -DSTREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS=OFF

cmake --build build --config Release --parallel 4 \
  --target StreamLeveler_VST3 StreamLevelerTests StreamLevelerHostParity StreamLevelerBench

ctest --test-dir build -C Release --verbose
```

If you touch DSP or processor code, also run the hosted check and live buffer benchmark:

```bash
build/StreamLevelerHostParity_artefacts/Release/StreamLevelerHostParity \
  --vst3 "$PWD/build/StreamLeveler_artefacts/Release/VST3/Livestream Leveler.vst3"

build/StreamLevelerBench_artefacts/Release/StreamLevelerBench --live
```

Pull requests automatically run CI on macOS and Windows (`ctest`, `pluginval`, `auval`, and hosted parity).

## Licensing

By submitting a pull request, you agree that your contributions will be licensed under the repository's licensing terms:

- The plugin, UI, host wrappers, and distributed binaries are licensed under [**GNU AGPLv3**](LICENSE).
- The standalone DSP headers under `source/dsp/` are licensed under the [**MIT License**](source/dsp/LICENSE).
