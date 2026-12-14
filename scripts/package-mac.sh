#!/usr/bin/env bash
#
# Builds Livestream Leveler, code-signs the AU/VST3/Standalone, builds component
# .pkg files, combines them into a distribution .pkg, optionally notarizes
# and staples, and (optionally) wraps the result in a .dmg.
#
# ──────────────────────────────────────────────────────────────────────────
# Configuration (override via environment)
# ──────────────────────────────────────────────────────────────────────────
#   DEVELOPER_ID_APP        Common name of the Developer ID Application cert
#                           (e.g. "Developer ID Application: Michael Curtis (XXXXXXXXXX)").
#                           Empty = ad-hoc sign with `-` and skip notarization.
#
#   DEVELOPER_ID_INSTALLER  Common name of the Developer ID Installer cert
#                           (e.g. "Developer ID Installer: Michael Curtis (XXXXXXXXXX)").
#                           Empty = leave the .pkg unsigned.
#
#   NOTARY_PROFILE          Name of a `notarytool store-credentials` keychain profile.
#                           Empty = skip notarize + staple.
#
#   VERSION                 Override version string. Default: read from CMakeLists.txt.
#
#   BUILD_DIR               Default: build
#   DIST_DIR                Default: dist
#   CONFIG                  CMake config. Default: Release
#   MAKE_DMG                "1" wraps the .pkg in a .dmg. Default: 0.
#   STREAM_LEVELER_ENABLE_LICENSING
#                           OFF for open-source unlocked packages. Default: OFF.
#   STREAM_LEVELER_ENABLE_BETA_EXPIRY
#                           OFF for normal release packages. Set ON only for
#                           time-limited beta packages. Default: OFF.
#   STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS
#                           Whether the build accepts legacy SLVL- tester keys.
#                           Default: follows BETA_EXPIRY.
#   STREAM_LEVELER_LOAD_ENV "0" skips loading .env. Useful for ad-hoc dry runs.
#                           Default: 1.
#
# ──────────────────────────────────────────────────────────────────────────
# First-time setup for notarization (run once, manually):
#
#   xcrun notarytool store-credentials "stream-leveler-notary" \
#     --apple-id "you@example.com" \
#     --team-id "XXXXXXXXXX" \
#     --password "app-specific-password-from-appleid.apple.com"
#
# Then export NOTARY_PROFILE=stream-leveler-notary before running this script.
# ──────────────────────────────────────────────────────────────────────────

set -euo pipefail

# Resolve script + repo dirs (works regardless of where you run from).
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_DIR"

# Source .env from repo root if present, so DEVELOPER_ID_APP /
# DEVELOPER_ID_INSTALLER / NOTARY_PROFILE / etc. can live there instead
# of being typed on each invocation. .env is gitignored — it holds your
# personal cert names and notary profile, not secrets.
STREAM_LEVELER_LOAD_ENV="${STREAM_LEVELER_LOAD_ENV:-1}"
if [[ "$STREAM_LEVELER_LOAD_ENV" != "0" && -f "$REPO_DIR/.env" ]]; then
    set -a
    # shellcheck disable=SC1091
    source "$REPO_DIR/.env"
    set +a
fi

# ── Config ────────────────────────────────────────────────────────────────
PRODUCT_NAME="Livestream Leveler"
BUNDLE_ID="com.michaelcurtis.streamleveler"   # kept for state/session compat with prior "Stream Leveler" installs

BUILD_DIR="${BUILD_DIR:-build}"
DIST_DIR="${DIST_DIR:-dist}"
CONFIG="${CONFIG:-Release}"
MAKE_DMG="${MAKE_DMG:-0}"
STREAM_LEVELER_ENABLE_LICENSING="${STREAM_LEVELER_ENABLE_LICENSING:-OFF}"
STREAM_LEVELER_ENABLE_BETA_EXPIRY="${STREAM_LEVELER_ENABLE_BETA_EXPIRY:-OFF}"
STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS="${STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS:-$STREAM_LEVELER_ENABLE_BETA_EXPIRY}"

DEVELOPER_ID_APP="${DEVELOPER_ID_APP:-}"
DEVELOPER_ID_INSTALLER="${DEVELOPER_ID_INSTALLER:-}"
NOTARY_PROFILE="${NOTARY_PROFILE:-}"

INSTALLER_RES="$REPO_DIR/resources/installer"
ENTITLEMENTS_PLUGIN="$INSTALLER_RES/entitlements/plugin.entitlements"
ENTITLEMENTS_STANDALONE="$INSTALLER_RES/entitlements/standalone.entitlements"
BLUETOOTH_PERMISSION_TEXT="Livestream Leveler uses Bluetooth only when you open Bluetooth MIDI pairing in Audio/MIDI Settings."

if [[ -z "${VERSION:-}" ]]; then
    VERSION="$(grep -E '^project\(StreamLeveler VERSION' CMakeLists.txt \
                | sed -E 's/.*VERSION ([0-9.]+).*/\1/')"
fi

ARTEFACTS_DIR="$BUILD_DIR/StreamLeveler_artefacts/$CONFIG"
COMPONENTS_DIR="$DIST_DIR/components"
FINAL_PKG="$DIST_DIR/LivestreamLeveler-$VERSION.pkg"
FINAL_DMG="$DIST_DIR/LivestreamLeveler-$VERSION.dmg"

AU_BUNDLE="$ARTEFACTS_DIR/AU/$PRODUCT_NAME.component"
VST3_BUNDLE="$ARTEFACTS_DIR/VST3/$PRODUCT_NAME.vst3"
APP_BUNDLE="$ARTEFACTS_DIR/Standalone/$PRODUCT_NAME.app"

# ── Helpers ───────────────────────────────────────────────────────────────
say() { printf '\033[1;36m▸\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m!\033[0m %s\n' "$*" >&2; }
die() { printf '\033[1;31m✕ %s\033[0m\n' "$*" >&2; exit 1; }

require_cmd() {
    command -v "$1" >/dev/null 2>&1 || die "Missing required command: $1"
}

# ── Sanity checks ─────────────────────────────────────────────────────────
[[ "$(uname)" == "Darwin" ]] || die "This script only runs on macOS."
require_cmd cmake
require_cmd codesign
require_cmd pkgbuild
require_cmd productbuild
require_cmd hdiutil

say "Livestream Leveler $VERSION — packaging for macOS"

if [[ -z "$DEVELOPER_ID_APP" ]]; then
    warn "DEVELOPER_ID_APP not set — using ad-hoc signing (Gatekeeper will warn users)."
fi

if [[ -z "$DEVELOPER_ID_INSTALLER" ]]; then
    warn "DEVELOPER_ID_INSTALLER not set — final .pkg will be unsigned."
fi

if [[ -z "$NOTARY_PROFILE" ]]; then
    warn "NOTARY_PROFILE not set — skipping notarization + staple."
fi

# ── Build ─────────────────────────────────────────────────────────────────
say "Configuring $CONFIG (licensing: $STREAM_LEVELER_ENABLE_LICENSING, beta expiry: $STREAM_LEVELER_ENABLE_BETA_EXPIRY, legacy beta keys: $STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS)..."
cmake -S "$REPO_DIR" -B "$BUILD_DIR" \
      -DCMAKE_BUILD_TYPE="$CONFIG" \
      -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF \
      -DSTREAM_LEVELER_ENABLE_LICENSING="$STREAM_LEVELER_ENABLE_LICENSING" \
      -DSTREAM_LEVELER_ENABLE_BETA_EXPIRY="$STREAM_LEVELER_ENABLE_BETA_EXPIRY" \
      -DSTREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS="$STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS"

say "Building $CONFIG plugin bundles..."
cmake --build "$BUILD_DIR" --config "$CONFIG" --target StreamLeveler_All --parallel

[[ -d "$AU_BUNDLE"   ]] || die "AU bundle missing: $AU_BUNDLE"
[[ -d "$VST3_BUNDLE" ]] || die "VST3 bundle missing: $VST3_BUNDLE"
[[ -d "$APP_BUNDLE"  ]] || die "Standalone bundle missing: $APP_BUNDLE"

# ── Sign ──────────────────────────────────────────────────────────────────
sign_bundle() {
    local bundle="$1"
    local entitlements="$2"
    local label="$3"

    if [[ -n "$DEVELOPER_ID_APP" ]]; then
        say "  signing $label (Developer ID): $bundle"
        codesign --force \
                 --options runtime \
                 --timestamp \
                 --sign "$DEVELOPER_ID_APP" \
                 --entitlements "$entitlements" \
                 "$bundle"
    else
        say "  signing $label (ad-hoc): $bundle"
        # Hardened runtime stays on for parity with the signed flow, but
        # --timestamp is dropped (requires real cert + network).
        codesign --force \
                 --options runtime \
                 --sign - \
                 --entitlements "$entitlements" \
                 "$bundle"
    fi
}

say "Signing bundles..."
plutil -replace NSBluetoothAlwaysUsageDescription -string "$BLUETOOTH_PERMISSION_TEXT" "$APP_BUNDLE/Contents/Info.plist"
sign_bundle "$AU_BUNDLE"   "$ENTITLEMENTS_PLUGIN"     "AU"
sign_bundle "$VST3_BUNDLE" "$ENTITLEMENTS_PLUGIN"     "VST3"
sign_bundle "$APP_BUNDLE"  "$ENTITLEMENTS_STANDALONE" "Standalone"

# Verify (catches expired certs, missing entitlements, etc.).
codesign --verify --strict --verbose=2 "$AU_BUNDLE"   2>&1 | tail -3
codesign --verify --strict --verbose=2 "$VST3_BUNDLE" 2>&1 | tail -3
codesign --verify --strict --verbose=2 "$APP_BUNDLE"  2>&1 | tail -3

# ── Bundle-level notarization ─────────────────────────────────────────────
# Notarizing the .pkg alone isn't enough: when the installer extracts the
# AU/VST3 bundles to /Library/Audio/Plug-Ins, those bundles need their own
# stapled tickets so DAWs can validate them offline. Without this, hosts
# like Waves SuperRack hit a Gatekeeper "blocked" prompt because Apple's
# CDN lookup is unreliable.
#
# Bundle all three into one zip, submit once, then staple each in place.
if [[ -n "$NOTARY_PROFILE" && -n "$DEVELOPER_ID_APP" ]]; then
    say "Notarizing plugin bundles..."
    # Absolute paths — the ditto subshell cd's into the staging dir, so
    # any relative path resolves there instead of $REPO_DIR.
    NOTARIZE_ZIP="$REPO_DIR/$DIST_DIR/bundles-notarize.zip"
    NOTARIZE_STAGE="$(mktemp -d)"
    trap 'rm -rf "$NOTARIZE_STAGE" "$NOTARIZE_ZIP"' EXIT

    cp -R "$AU_BUNDLE"   "$NOTARIZE_STAGE/"
    cp -R "$VST3_BUNDLE" "$NOTARIZE_STAGE/"
    cp -R "$APP_BUNDLE"  "$NOTARIZE_STAGE/"
    ( cd "$NOTARIZE_STAGE" && /usr/bin/ditto -c -k --sequesterRsrc --keepParent . "$NOTARIZE_ZIP" )

    xcrun notarytool submit "$NOTARIZE_ZIP" \
                            --keychain-profile "$NOTARY_PROFILE" \
                            --wait

    say "  stapling tickets to bundles..."
    xcrun stapler staple "$AU_BUNDLE"
    xcrun stapler staple "$VST3_BUNDLE"
    xcrun stapler staple "$APP_BUNDLE"

    rm -rf "$NOTARIZE_STAGE" "$NOTARIZE_ZIP"
    trap - EXIT
elif [[ -n "$NOTARY_PROFILE" ]]; then
    warn "NOTARY_PROFILE is set but DEVELOPER_ID_APP is not — skipping bundle notarize."
fi

# ── Component .pkg builds ─────────────────────────────────────────────────
say "Building component .pkg files..."
rm -rf "$COMPONENTS_DIR"
mkdir -p "$COMPONENTS_DIR"

PKG_WORK="$DIST_DIR/pkg-work"
rm -rf "$PKG_WORK"
mkdir -p "$PKG_WORK"

LEGACY_NAME="Stream Leveler"   # bundle name shipped through v0.7.3 (pre-rename)

# Build one component .pkg with:
#   • a non-relocatable / non-version-checked component plist, so the install
#     always lands at --install-location (never follows a Spotlight-indexed
#     stray copy of the same bundle id) and a DOWNGRADE actually installs
#     instead of silently no-opping while the UI still says "successful" — the
#     latter breaks beta bisects that reinstall an older build. pkgbuild only
#     honours --component-plist on a --root build, so the bundle is staged into
#     a clean payload root of its own.
#   • a preinstall that removes the pre-rename "Stream Leveler" bundle, so an
#     upgrade from ≤ v0.7.3 can't leave two bundles registering the same AU
#     manufacturer/subtype and CFBundleIdentifier (mirrors the Windows
#     installer's [InstallDelete]).
# args: <bundle> <install-loc> <identifier> <bundle-basename> <legacy-abs-path> <out.pkg>
build_component_pkg() {
    local bundle="$1" install_loc="$2" identifier="$3" base="$4" legacy="$5" out="$6"
    local stem; stem="$(basename "$out" .pkg)"
    local root="$PKG_WORK/root-$stem"
    local plist="$PKG_WORK/$stem-component.plist"
    local scripts="$PKG_WORK/scripts-$stem"

    mkdir -p "$root" "$scripts"
    cp -R "$bundle" "$root/"

    cat > "$plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<array>
	<dict>
		<key>BundleHasStrictIdentifier</key>
		<true/>
		<key>BundleIsRelocatable</key>
		<false/>
		<key>BundleIsVersionChecked</key>
		<false/>
		<key>BundleOverwriteAction</key>
		<string>upgrade</string>
		<key>RootRelativeBundlePath</key>
		<string>$base</string>
	</dict>
</array>
</plist>
PLIST

    cat > "$scripts/preinstall" <<SCRIPT
#!/bin/sh
# Remove the pre-rename "$LEGACY_NAME" bundle (shipped through v0.7.3). macOS pkg
# upgrades never delete files at old paths, so without this the legacy bundle
# lingers beside the renamed one and both register the same plugin codes. \$3 is
# the target volume the installer is writing to.
VOL="\${3:-/}"
rm -rf "\${VOL%/}$legacy"
exit 0
SCRIPT
    chmod +x "$scripts/preinstall"

    pkgbuild --root             "$root" \
             --component-plist  "$plist" \
             --scripts          "$scripts" \
             --install-location "$install_loc" \
             --identifier       "$identifier" \
             --version          "$VERSION" \
             "$out"
}

build_component_pkg "$AU_BUNDLE"   "/Library/Audio/Plug-Ins/Components" "$BUNDLE_ID.au" \
    "$PRODUCT_NAME.component" "/Library/Audio/Plug-Ins/Components/$LEGACY_NAME.component" \
    "$COMPONENTS_DIR/au.pkg"

build_component_pkg "$VST3_BUNDLE" "/Library/Audio/Plug-Ins/VST3" "$BUNDLE_ID.vst3" \
    "$PRODUCT_NAME.vst3" "/Library/Audio/Plug-Ins/VST3/$LEGACY_NAME.vst3" \
    "$COMPONENTS_DIR/vst3.pkg"

build_component_pkg "$APP_BUNDLE"  "/Applications" "$BUNDLE_ID.standalone" \
    "$PRODUCT_NAME.app" "/Applications/$LEGACY_NAME.app" \
    "$COMPONENTS_DIR/standalone.pkg"

# ── Distribution .pkg (productbuild combines components + adds GUI) ───────
say "Building distribution .pkg..."
UNSIGNED_PKG="$DIST_DIR/LivestreamLeveler-$VERSION-unsigned.pkg"
productbuild --distribution "$INSTALLER_RES/Distribution.xml" \
             --resources    "$INSTALLER_RES" \
             --package-path "$COMPONENTS_DIR" \
             --version      "$VERSION" \
             "$UNSIGNED_PKG"

# ── Sign the distribution .pkg ────────────────────────────────────────────
if [[ -n "$DEVELOPER_ID_INSTALLER" ]]; then
    say "Signing distribution .pkg with Developer ID Installer..."
    productsign --sign "$DEVELOPER_ID_INSTALLER" \
                "$UNSIGNED_PKG" \
                "$FINAL_PKG"
    rm -f "$UNSIGNED_PKG"
else
    mv "$UNSIGNED_PKG" "$FINAL_PKG"
fi

# ── Notarize + staple ─────────────────────────────────────────────────────
if [[ -n "$NOTARY_PROFILE" && -n "$DEVELOPER_ID_INSTALLER" ]]; then
    say "Submitting to notarization (this can take 1–10 minutes)..."
    xcrun notarytool submit "$FINAL_PKG" \
                            --keychain-profile "$NOTARY_PROFILE" \
                            --wait

    say "Stapling notarization ticket..."
    xcrun stapler staple "$FINAL_PKG"
elif [[ -n "$NOTARY_PROFILE" ]]; then
    warn "NOTARY_PROFILE is set but DEVELOPER_ID_INSTALLER is not — skipping notarize."
fi

# ── Optional .dmg wrap ────────────────────────────────────────────────────
if [[ "$MAKE_DMG" == "1" ]]; then
    say "Wrapping in .dmg..."
    DMG_STAGING="$DIST_DIR/dmg-staging"
    rm -rf "$DMG_STAGING"
    mkdir -p "$DMG_STAGING"
    cp "$FINAL_PKG" "$DMG_STAGING/"
    rm -f "$FINAL_DMG"
    hdiutil create -volname "Livestream Leveler $VERSION" \
                   -srcfolder "$DMG_STAGING" \
                   -ov -format UDZO \
                   "$FINAL_DMG"
    rm -rf "$DMG_STAGING"
    say "  → $FINAL_DMG"
fi

say "Done."
echo
echo "Output:"
echo "  $FINAL_PKG"
[[ "$MAKE_DMG" == "1" ]] && echo "  $FINAL_DMG"
echo
if [[ -z "$DEVELOPER_ID_APP" ]]; then
    echo "  (ad-hoc signed — for local testing only)"
fi
