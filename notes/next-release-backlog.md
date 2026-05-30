# Next Release Backlog

Items collected during beta + planning. Roughly ordered easy → hard.

## 1. Standalone crashes on Bluetooth MIDI click (Jesse Stern, v0.7.2 beta)

Clicking the **Bluetooth MIDI** button inside the JUCE standalone's
Audio/MIDI settings dialog (opened via the AUDIO I/O button in the
header) immediately crashes the app.

**Root cause (confirmed):** macOS terminates any process that tries
to access Bluetooth without declaring the intent up front. The
standalone is missing both:
- `NSBluetoothAlwaysUsageDescription` in `Info.plist`
- `com.apple.security.device.bluetooth` entitlement in
  `resources/installer/entitlements/standalone.entitlements`

JUCE's audio settings dialog opens the BLE MIDI scanner the instant
the button is clicked, which trips the OS termination path before
JUCE can prompt the user.

**Status:** fixed for the current release by declaring the permission
and entitlement. The built standalone's `Info.plist` now includes
`NSBluetoothAlwaysUsageDescription`, and its signature entitlements
include `com.apple.security.device.bluetooth`.

**Notes on hiding the button:**

a. **Declare the permission and ship Bluetooth MIDI working** —
   add the usage description string + entitlement, rebuild. Lets
   users actually use BLE MIDI controllers. Two-line change.

b. **Hide the Bluetooth MIDI button** — Stream Leveler is an audio-
   only loudness plugin; it accepts no MIDI. Bluetooth MIDI in the
   standalone serves no purpose. In JUCE's generated standalone,
   though, the Audio/MIDI settings panel hardcodes MIDI input options
   on, and the Bluetooth button is created inside that section when
   the platform reports BLE MIDI support. There is no Bluetooth-only
   flag exposed through the generated standalone wrapper.

**Recommendation:** keep option (a) for the current release. Revisit
button hiding only if we build a custom standalone settings panel or
patch the JUCE wrapper later.

**Fix size:** complete for option (a); medium for a clean option (b).

## 2. Windows standalone `.exe` build investigation

Investigate what it would take to ship a Windows standalone `.exe`
alongside the Windows VST3. Current CMake formats already request
`VST3 Standalone` on non-Apple platforms, and docs mention Windows
standalone support, but the release flow only packages macOS bundles
and the prior Windows beta appears to have shipped VST3-only.

**Status:** CI now builds `StreamLeveler_Standalone`, uploads a
`windows-standalone` artifact, builds a combined Windows installer, and
attaches the installer plus standalone/VST3 zips to tagged GitHub
Releases. The standalone `.exe` has launched successfully on a Windows
machine. Next check is to verify the installer writes both the app and
VST3 bundle to the expected Windows locations, then test activation and
audio-device behavior from the installed app.

**Questions to answer later:**
- Do we need a Windows-specific icon/resource path beyond
  `ICON_BIG resources/app_icon.png`?
- Where should user-facing activation/license state live on Windows,
  and does the current JUCE `userApplicationDataDirectory` path match
  the manual?
- Confirm whether the installer should be the primary beta handoff, with
  the raw standalone/VST3 zips kept as fallback artifacts.
- Add Windows code-signing once the unsigned installer flow is proven.
- Should cross-compiling from macOS be avoided in favor of a native
  Windows or CI build machine?

**Fix size:** CI build/upload path and unsigned installer added; signing
remains future work.

## 3. Vari Sat — keep it subtle

**Decision:** do not add program-dependent saturation drive.

The current Vari Sat pitch is intentionally narrow: help low end pop
on small speakers by blending controlled 2nd harmonic, while staying
subtle enough for livestream leveling. It is not intended to become a
broad color box or dynamic saturation effect.

Current behavior to keep:
- Target-relative drive scaling keeps the knob consistent across LUFS
  targets.
- Dialog tilt/cap backs the low-end harmonic assist away from voice
  content.
- Amount remains a simple operator-facing intensity knob.

Only revisit this if beta listening shows low-end translation is still
too weak at conservative knob settings. Prefer small static voicing
tweaks over envelope-modulated drive.

**Fix size:** no action planned.

## 4. Other items rolled forward from v0.7.1 backlog

These were not addressed in v0.7.2:

- **DBIAS applause threshold tuning** — first-pass values shipped in
  v0.7.1 (speechFrac < 0.45, hiFrac > 0.30). Tune against beta
  recordings if applause behavior is off.
- **Vari Mode pill click-through validation** — validated in source:
  the click-cycle already follows the stable parameter order (Auto →
  Dialog → Music → Auto). Comments, tooltip, and manual copy were
  corrected to match.

## Suggested order

1. Bluetooth MIDI crash — small, ship-blocker for any standalone
   user who clicks that button.
2. Windows standalone `.exe` build investigation — packaging/release
   clarity, but no DSP risk.
3. DBIAS applause threshold tuning — opportunistic, only if beta
   recordings show a miss.
4. Optional custom standalone settings panel — only if the stock JUCE
   settings UI remains confusing after Bluetooth MIDI is stable.

mkc
