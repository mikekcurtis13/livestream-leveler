# Codex Release Hardening Handoff

Prepared after the release-readiness pass that landed on top of tag
`v0.8.5` / commit `f2de401`.

Current reviewed range:

```bash
git log --oneline f2de401..HEAD
```

Expected commits:

```text
f436aa6 Polish release warnings and Bluetooth MIDI handling
929dd8c Improve AGC applause hold detection
a227677 Tighten Mosaic AGC golden diagnostics
f62fbf6 Add AGC diagnostics and detector cleanup
95ff004 Add generated and optional Mosaic golden tests
832b4b0 Add CTest smoke test target
b268574 Harden activation and gate beta expiry by build config
```

## Working Tree Note

At handoff, the repo is committed through `f436aa6`. The only untracked
paths seen were pre-existing local/workspace folders and were intentionally
left alone:

```text
analysis/v04/__pycache__/
docs/.obsidian/
resources/screenshots/
```

This handoff file itself was committed in `bfa20c3`. Later cleanup patches may
also be present after `f436aa6`; see the post-handoff sections below.

## Verification Already Run

These passed during the pass:

```bash
cmake --build build --parallel
cmake --build build --target StreamLeveler_Standalone --parallel
ctest --test-dir build --output-on-failure
git diff --check
```

The remaining app-level compiler warnings at the original handoff were:

- `juce::SystemStats::getDeviceIdentifiers()` deprecation in
  `source/ActivationConfig.h`
- `juce::Font::getStringWidth()` deprecation in `source/PluginEditor.cpp`

These were handled in a later JUCE compatibility cleanup. Remaining warnings
seen after that cleanup are inside JUCE's own macOS implementation, not app
source.

## Commit Walkthrough

### `b268574` - Harden activation and gate beta expiry by build config

Files:

- `CMakeLists.txt`
- `source/BetaConfig.h`
- `source/PluginProcessor.cpp`

What changed:

- Added `STREAM_LEVELER_ENABLE_BETA_EXPIRY`, defaulting to `ON`, and threaded
  it into the plugin and test targets as a compile definition.
- Made `mkc::beta::isExpired()` return `false` when the compile definition is
  disabled.
- Kept the beta expiration date centralized in `BetaConfig.h`.
- Adjusted activation/license behavior so beta expiration is the only time
  gate, separate from the release/demo activation path.

Review focus:

- Confirm any release package is built with
  `STREAM_LEVELER_ENABLE_BETA_EXPIRY=OFF`. This is now the default in
  `scripts/package-mac.sh`; set it to `ON` only for time-limited beta packages.

### `832b4b0` - Add CTest smoke test target

Files:

- `CMakeLists.txt`
- `tests/StreamLevelerTests.cpp`

What changed:

- Added `StreamLevelerTests`, a small no-framework JUCE console test target.
- Registered the target with CTest as `StreamLevelerTests`.
- Added early smoke coverage for license round-trip, K-weighting, loudness
  meter sanity, true-peak limiter ceiling, AGC generated gain direction, and
  generated Vari Comp/Sat safety.

How to run:

```bash
cmake --build build --target StreamLevelerTests --parallel
ctest --test-dir build --output-on-failure
```

### `95ff004` - Add generated and optional Mosaic golden tests

Files:

- `CMakeLists.txt`
- `tests/StreamLevelerTests.cpp`

What changed:

- Expanded generated DSP/AGC regression coverage.
- Added optional real-audio Mosaic golden-window tests.
- The optional test uses `STREAM_LEVELER_MOSAIC_PRE_WAV`, either from the CMake
  cache variable or directly as an environment variable.
- Added `STREAM_LEVELER_PRINT_MOSAIC_METRICS` for printing window metrics when
  debugging thresholds.

Reference audio path used during this pass:

```text
/Users/michaelcurtis/Library/CloudStorage/GoogleDrive-michael@producedbymkc.com/My Drive/01 Projects/Livestream Leveler/Beta Releases_Livestream Leveler/Mosaic Church Service_Pre Livestream Leveler.wav
```

Optional run:

```bash
cmake -S . -B build \
  -DSTREAM_LEVELER_MOSAIC_PRE_WAV="/Users/michaelcurtis/Library/CloudStorage/GoogleDrive-michael@producedbymkc.com/My Drive/01 Projects/Livestream Leveler/Beta Releases_Livestream Leveler/Mosaic Church Service_Pre Livestream Leveler.wav"
cmake --build build --target StreamLevelerTests --parallel
ctest --test-dir build --output-on-failure
```

For printed diagnostics:

```bash
STREAM_LEVELER_PRINT_MOSAIC_METRICS=1 ctest --test-dir build -V
```

### `f62fbf6` - Add AGC diagnostics and detector cleanup

Files:

- `source/dsp/AgcLoop.h`
- `tests/StreamLevelerTests.cpp`

What changed:

- Added `AgcLoop::Diagnostics` and `getDiagnostics()` so tests can inspect the
  detector state without scraping private internals.
- Exposed metrics such as speech fraction, center dominance, modulation index,
  voice score, sparseness, gate state, spectral-collapse state, and later
  applause evidence.
- Cleaned detector state updates so generated and Mosaic tests can assert on
  behavior rather than only output levels.

Review focus:

- Confirm diagnostics are read-only, cheap enough for test/inspection use, and
  not coupled to UI behavior.

### `a227677` - Tighten Mosaic AGC golden diagnostics

Files:

- `tests/StreamLevelerTests.cpp`

What changed:

- Tightened optional Mosaic assertions around the key windows:
  prayer, chorus, and sermon.
- Asserts are based on measured diagnostics, not raw audio snapshots.
- The goal is to protect the tuned AGC behavior around the stress case:
  very quiet prayer with vocal + pads, loud worship choruses, and projected
  sermon/dialog.

Review focus:

- If these ever fail on a different machine/build, compare printed metrics
  before loosening thresholds. The optional test depends on the external WAV
  and is intentionally skipped when the WAV path is unset.

### `929dd8c` - Improve AGC applause hold detection

Files:

- `source/dsp/AgcLoop.h`
- `tests/StreamLevelerTests.cpp`

What changed:

- Added an applause evidence path using broadband/hi-frequency/flatness
  evidence.
- Added hysteresis and hold behavior so applause after speech preserves dialog
  confidence instead of dropping immediately like non-speech noise.
- Added generated regression coverage that verifies applause holds dialog score
  while a tonal non-speech case does not.

Review focus:

- Listen for false positives on cymbal-heavy music and loud crowd noise.
- If beta recordings show DBIAS hanging too long over music, tune the applause
  thresholds rather than removing the hold.

### `f436aa6` - Polish release warnings and Bluetooth MIDI handling

Files:

- `CMakeLists.txt`
- `docs/manual.md`
- `docs/manual.html`
- `notes/next-release-backlog.md`
- `resources/installer/entitlements/standalone.entitlements`
- `source/PluginEditor.cpp`
- `source/PluginProcessor.cpp`
- `source/VariModePill.h`

What changed:

- Fixed local shadow/unused/sign-conversion warnings:
  `rampStep` -> `bypassRampStep`, `target` -> `wetTarget`, removed dead editor
  constants/helpers, and cast the gain-reduction history index.
- Added `NSBluetoothAlwaysUsageDescription` to the generated standalone
  `Info.plist` via the Apple post-build step.
- Added `com.apple.security.device.bluetooth` to standalone entitlements.
- Left AU/VST3 Bluetooth permissions untouched.
- Verified that JUCE's generated standalone does not expose a clean
  Bluetooth-only hide flag. The Bluetooth MIDI button appears because JUCE
  hardcodes MIDI input options on in the standalone settings panel and creates
  the Bluetooth button when the platform reports BLE MIDI support.
- Renamed `notes/v0.7.3-backlog.md` to `notes/next-release-backlog.md`.
- Added Windows standalone `.exe` investigation to the next-release backlog.
- Corrected stale Vari Mode text: actual and stable parameter order is
  `Auto -> Dialog -> Music -> Auto`.

Review focus:

- Confirm final signed/notarized standalone still contains both Bluetooth
  permission pieces after `scripts/package-mac.sh` re-signs the bundle.
- Confirm AU/VST3 do not gain Bluetooth permission text or entitlements.
- Confirm the user-facing Bluetooth permission copy is acceptable:
  "Livestream Leveler uses Bluetooth only when you open Bluetooth MIDI pairing
  in Audio/MIDI Settings."

## Bluetooth MIDI Notes

The selected fix is permission/entitlement, not hiding the button.

Why:

- Stream Leveler does not need MIDI, so hiding the button would be cleaner UX.
- JUCE's generated standalone wrapper does not expose a Bluetooth-only hide
  control.
- Hiding it cleanly would require a custom standalone settings panel or a JUCE
  wrapper patch, which is more invasive than declaring the permission before
  release.

Validation that was performed:

- Built `StreamLeveler_Standalone`.
- Checked the built standalone `Info.plist` for
  `NSBluetoothAlwaysUsageDescription`.
- Checked the standalone signature entitlements for
  `com.apple.security.device.bluetooth`.
- Checked generated AU/VST3 plists did not contain the Bluetooth usage text.

## Post-Handoff Package-Script Patch

The other review session correctly flagged that `STREAM_LEVELER_ENABLE_BETA_EXPIRY`
defaulted `ON` at the CMake level while `scripts/package-mac.sh` only built the
existing `BUILD_DIR`. That meant a normal release package could accidentally
ship with beta expiry active if the build directory had not been reconfigured
first.

Patch applied after `f436aa6`:

- Added `STREAM_LEVELER_ENABLE_BETA_EXPIRY` to `scripts/package-mac.sh`
  configuration docs.
- Defaulted the package script to `STREAM_LEVELER_ENABLE_BETA_EXPIRY=OFF`.
- Added an explicit CMake configure step before `cmake --build`:

  ```bash
  cmake -S "$REPO_DIR" -B "$BUILD_DIR" \
        -DCMAKE_BUILD_TYPE="$CONFIG" \
        -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF \
        -DSTREAM_LEVELER_ENABLE_BETA_EXPIRY="$STREAM_LEVELER_ENABLE_BETA_EXPIRY"
  ```

- The package script now forces package-safe build settings instead of relying
  on the current build cache: `CMAKE_BUILD_TYPE=$CONFIG`,
  `STREAM_LEVELER_COPY_AFTER_BUILD=OFF`, and beta expiry controlled by the
  package-script environment variable.
- The package script also writes `NSBluetoothAlwaysUsageDescription` into the
  standalone `Info.plist` immediately before signing, so the final package does
  not rely on CMake post-build commands running for an already-up-to-date
  standalone target.

Normal release package:

```bash
scripts/package-mac.sh
```

Time-limited beta package:

```bash
STREAM_LEVELER_ENABLE_BETA_EXPIRY=ON scripts/package-mac.sh
```

## Post-Handoff JUCE Compatibility Cleanup

A later cleanup removed the remaining app-source JUCE deprecation warnings:

- `source/ActivationConfig.h` now uses JUCE's current
  `SystemStats::getUniqueDeviceID()` path for new activations.
- The old v0.8.x machine hash remains available through a non-deprecated
  `getMachineIdentifiers()` fallback so existing paid activation tokens still
  validate.
- `source/PluginEditor.cpp` now uses
  `juce::GlyphArrangement::getStringWidthInt()` for the title/version offset.
- `CMakeLists.txt` no longer defines the stale JUCE 8
  `JUCE_DISPLAY_SPLASH_SCREEN=0` flag.
- `tests/StreamLevelerTests.cpp` includes a small machine-ID helper smoke test.

## Remaining Proposed Changes And Enhancements

### Least invasive / release-adjacent

1. **Bluetooth MIDI manual QA**

   On a fresh macOS install or reset TCC state, open the standalone, click
   `AUDIO I/O`, then click `Bluetooth MIDI`. Expected behavior is a system
   permission prompt or a BLE MIDI pairing UI, not a crash.

2. **Host smoke pass**

   Run at least Logic/AU, Reaper/VST3, and Standalone after the final package
   signing/notarization step. Focus on activation/demo state, mic permission,
   Bluetooth MIDI click, preset load, and bypass crossfade.

### Next release backlog

1. **Windows standalone `.exe` investigation**

   Current CMake already requests `VST3 Standalone` on non-Apple platforms, and
   the Windows workflow now builds/uploads the standalone `.exe` beside the VST3.
   The standalone has launched successfully on Windows. The workflow now also
   builds an unsigned Inno Setup installer that installs both the standalone app
   and VST3 bundle; next verification is to run that installer on Windows and
   confirm activation plus audio-device behavior.

2. **Vari Sat program-dependent drive**

   Add a slow program-level follower before the saturation shaper so quiet
   material stays close to linear and loud material gets more harmonic drive.
   Suggested starting shape:

   - Attack around 50 ms.
   - Release around 300 ms or slower.
   - Modulate Tube2 input drive from the envelope.
   - Add inverse output compensation so the knob does not become a hidden gain
     control.
   - Make it cooperate with existing target-relative Lo Pop drive scaling.

3. **DBIAS applause threshold tuning**

   The generated applause test now guards the intended behavior, but real beta
   recordings should decide whether thresholds need adjustment. Watch for
   cymbal-heavy music or crowd noise causing DBIAS to remain in dialog too long.

4. **Optional custom standalone settings panel**

   If Bluetooth MIDI remains undesirable in the UI even after the crash fix,
   build a small custom audio settings dialog that disables MIDI input controls
   entirely. This is cleaner UX but more invasive than the current permission
   fix.

### AGC robustness ideas worth exploring later

1. **Expand real-audio golden coverage**

   The Mosaic PRE file is now a useful optional fixture. Add more short,
   labeled windows for:

   - Spontaneous worship / sung prayer over pads around 19:35-23:00.
   - Prechorus-to-chorus transition around 23:00-24:55.
   - Tender acoustic/vocal section around 25:16.
   - Loud projected dialog before sermon body around 26:35-27:55.

2. **Detector confusion corpus**

   Create generated or real snippets that specifically separate:

   - Applause after speech.
   - Cymbal-heavy chorus.
   - Solo sustained instruments.
   - Quiet vocal over pads.
   - Projected sermon voice with room/reverb.

   This would make the detector more robust without tuning only against one
   service.

3. **AGC diagnostics export**

   The internal diagnostics now exist for tests. A debug-only CSV dump or
   command-line analysis helper could make future tuning much faster by
   plotting voice score, speech fraction, sparseness, gate state, applause
   evidence, gain, and GR over time.

4. **Program-transition tests**

   Add generated tests for sharp section transitions: loud worship into quiet
   prayer, quiet pads into projected dialog, and dialog into full-band chorus.
   These are the places where AGC holds, release timing, and gate behavior can
   fight each other.

5. **Low-SNR / clipped input scenarios**

   Add tests or beta notes for noisy camera feeds, clipped mixer outputs, and
   low-level laptop audio. These are common livestream realities and can expose
   detector assumptions that pristine generated audio will miss.

## Suggested Review Path For Another Session

1. Start with:

   ```bash
   git status --short
   git log --oneline f2de401..HEAD
   git diff --stat f2de401..HEAD
   ```

2. Review commits one at a time:

   ```bash
   git show --stat b268574
   git show --stat 832b4b0
   git show --stat 95ff004
   git show --stat f62fbf6
   git show --stat a227677
   git show --stat 929dd8c
   git show --stat f436aa6
   ```

3. Run the default build/test pass:

   ```bash
   cmake --build build --parallel
   ctest --test-dir build --output-on-failure
   ```

4. If the Mosaic WAV is available, run the optional golden windows and inspect
   printed metrics before changing thresholds.

5. Confirm `scripts/package-mac.sh` configures release packages with beta
   expiry off, and use `STREAM_LEVELER_ENABLE_BETA_EXPIRY=ON` only for beta
   packages.
