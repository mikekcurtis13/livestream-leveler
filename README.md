# Livestream Leveler

Broadcast loudness leveling for live stream feeds — AU, VST3, and Standalone for macOS and Windows.

**Product docs:** [`docs/manual.md`](docs/manual.md) · [`docs/index.html`](docs/index.html) (sales page)

**Code wiki:** [`wiki/Home.md`](wiki/Home.md)

## Build

Requires CMake 3.22+, a C++20 compiler, and network access on first configure (JUCE is fetched via `FetchContent`).

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

Beta expiry and legacy SLVL- keys default OFF (paid-config). Pass `ON` only for a time-gated beta. CI and package scripts also pass OFF explicitly.

Local install (macOS AU/VST3 into system folders):

```bash
cmake --build build --target StreamLeveler_InstallLocalMac
```

To skip copying into system plugin folders:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF
```

## Test

```bash
cmake --build build --target StreamLevelerTests
ctest --test-dir build --output-on-failure
```

Full macOS live-stability & hosted VST3/AU parity suite (`ctest` + `auval` + `pluginval` strictness 10 + hosted VST3/AU sample parity + Standalone launch + Big Five host check):

```bash
./scripts/test-live-hosts-mac.sh
```

Optional golden-audio regression tests accept WAV paths via CMake cache variables (see `CMakeLists.txt`).

## Layout

| Path | Purpose |
|------|---------|
| `source/` | Plugin processor, editor, OSC bridge, licensing |
| `source/dsp/` | AGC, compressor, saturator, limiter, meters |
| `tests/` | Smoke tests, offline render helper, DSP bench |
| `docs/` | Manual, sales page, Kajabi embed |
| `scripts/` | macOS packaging + local install |
| `resources/` | Icons, fonts, installer assets |
| `analysis/` | Offline measurement scripts (not shipped) |
| `notes/` | Release backlog; `notes/archive/` holds old session handoffs |

## Release

Tagged pushes (`v*`) trigger CI in `.github/workflows/` — Windows runs tests on pull requests and on `main`; signing and publishing the installer is tag-only. macOS builds, signs, and publishes installers on tags. Version in `CMakeLists.txt` must match the git tag.

## Utilities

| Target | Description |
|--------|-------------|
| `StreamLevelerKeygen` | Legacy symmetric beta key generator |
| `StreamLevelerInitKeys` | RSA keypair generator for activation server |
| `StreamLevelerRender` | Offline WAV renderer through the full chain |
| `StreamLevelerBench` | Manual DSP cost benchmark |
| `StreamLevelerHostParity` | Hosted VST3/AU parity, GUI lifecycle, and state verifier |
