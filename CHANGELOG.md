# Changelog

All notable changes to Livestream Leveler are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html). Pre-built signed installers and SHA-256 checksums for each tag are published on [GitHub Releases](https://github.com/mikekcurtis13/livestream-leveler/releases).

## [Unreleased]

## [1.2.0] - 2026-12-21

### Added
- **Windows ASIO & multi-driver standalone support (`#48`):** Enabled `JUCE_ASIO=1` on Windows (using JUCE's bundled Steinberg ASIO SDK headers under GPLv3, compatible with AGPLv3) and added an **Audio device type** selector (`Windows Audio`, `Windows Audio (Exclusive Mode)`, `Windows Audio (Low Latency Mode)`, `DirectSound`, and `ASIO`), shared single-device layout, and **Control Panel** / **Reset Device** buttons to the standalone Audio/MIDI Settings dialog.
- Dual-mode output limiter selected in the **CEILING** menu (`#47`): **True Peak** (default, 4× oversampled brickwall, about 3.5 ms at 48 kHz, dBTP ceiling) and **Zero Latency** (0 samples reported latency, dBFS sample-peak ceiling).
- vMix and OBS setup guide (`docs/vmix-obs-setup.md`), structured GitHub issue forms, Discussions routing, `FUNDING.yml`, `release.yml`, `CONTRIBUTING.md`, and `CHANGELOG.md`.

### Changed
- Limiter mode is a per-session setting (persisted in session state and untouched by factory or user presets). Switching modes or restoring session state updates reported host latency cleanly; new instances and pre-v3 sessions default to True Peak. The `truePeak` parameter ID and numeric range are unchanged; host labels use unitless `dB` (accepting legacy `dBTP` and `dBFS` text), and the editor shows `dBTP` or `dBFS` for the active mode.
- Added active device-type logging and empty-driver idle handling to `StandaloneDeviceLock`, plus Steinberg ASIO SDK (GPLv3) notices in `THIRD_PARTY_LICENSES.md` and `resources/installer/LICENSE.txt`.

## [1.1.4] - 2026-12-14

### Added
- Expanded real-time verification suite (`#44`): live buffer callback timing benchmark (`StreamLevelerBench --live`), two-hour offline soak test (`--soak`), and stronger hosted VST3/AU and recorded-audio checks.
- Reproducible AI-agent audit instructions, verified checksum/attestation steps, and documented live-use timing & detection limitations in `README.md`.

### Changed
- DSP algorithms and compiled neural weights are unchanged from `v1.1.3` (only a test-only accessor was added in `source/`).

## [1.1.3] - 2026-12-14

### Changed
- Dual-licensed standalone DSP headers under `source/dsp/` with the MIT License while keeping the plugin and distributed binaries under GNU AGPLv3.
- Hardened CI supply chain: pinned GitHub Actions to commit SHAs, split Windows signing, verified `pluginval` in CI, and added GitHub build provenance attestations.

### Fixed
- Hardened preset XML depth guard, bounded preset file reads, and fixed XML parsing edge cases.
- Eliminated a meter wrap spike and added regression tests.

## [1.1.2] - 2026-12-14

### Changed
- Guarded dormant licensing workers behind opt-in CMake flags, extracted `scripts/patch_juce_standalone.py`, and moved legacy keygen tools to `source/tools/`.
- Updated installer copy, `THIRD_PARTY_LICENSES.md`, and public-repo macOS/Windows release workflows.
- Synced `README.md`, Operator Manual (`docs/manual.md`), code wiki (`wiki/`), and `AGENTS.md`.

## [1.1.1] - 2026-12-13

### Changed
- First unlocked open-source release under GNU AGPLv3 with licensing, trial, and beta expiry disabled by default.
- Updated Voice Offset UI label (`OFFSET`).

### Fixed
- Fixed `musicAnchor` handoff behavior during speech/music transitions.

## [1.1.0] - 2026-12-13

### Added
- Pure-C++20 `NeuralVad` 1D-TCN voice, singing, and applause classifier (`source/dsp/NeuralVad.h`, 39,755 static weights, zero heap allocations, no external ML runtime) integrated with the acoustic front-end (`PhysicsHybrid` in `AgcLoop.h`).

[Unreleased]: https://github.com/mikekcurtis13/livestream-leveler/compare/v1.2.0...HEAD
[1.2.0]: https://github.com/mikekcurtis13/livestream-leveler/compare/v1.1.4...v1.2.0
[1.1.4]: https://github.com/mikekcurtis13/livestream-leveler/compare/v1.1.3...v1.1.4
[1.1.3]: https://github.com/mikekcurtis13/livestream-leveler/compare/v1.1.2...v1.1.3
[1.1.2]: https://github.com/mikekcurtis13/livestream-leveler/compare/v1.1.1...v1.1.2
[1.1.1]: https://github.com/mikekcurtis13/livestream-leveler/compare/v1.1.0...v1.1.1
[1.1.0]: https://github.com/mikekcurtis13/livestream-leveler/releases/tag/v1.1.0
