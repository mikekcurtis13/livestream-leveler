#!/usr/bin/env bash
#
# Build and install the local macOS AU/VST3 bundles for DAW testing.
#
# This intentionally builds StreamLeveler_All, not the shared-code
# StreamLeveler target. JUCE's format bundles are separate targets, and a
# shared-code-only build can leave Reaper/Logic loading stale binaries.
#
# Configuration:
#   BUILD_DIR                    Default: build
#   CONFIG                       Default: Release
#   STREAM_LEVELER_ENABLE_LICENSING
#                               Default: OFF (unlocked open-source build)
#   STREAM_LEVELER_ENABLE_BETA_EXPIRY
#                               Default: OFF
#   STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS
#                               Whether the build accepts legacy SLVL- tester
#                               keys. Default: follows BETA_EXPIRY.
#   SKIP_CONFIGURE=1             Do not run cmake configure
#   SKIP_BUILD=1                 Do not invoke cmake --build
#   INSTALL_STANDALONE=1         Also copy the standalone app
#   LOCAL_APP_DIR                Default: ~/Applications

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_DIR"

PRODUCT_NAME="Livestream Leveler"

BUILD_DIR="${BUILD_DIR:-build}"
CONFIG="${CONFIG:-Release}"
STREAM_LEVELER_ENABLE_LICENSING="${STREAM_LEVELER_ENABLE_LICENSING:-OFF}"
STREAM_LEVELER_ENABLE_BETA_EXPIRY="${STREAM_LEVELER_ENABLE_BETA_EXPIRY:-OFF}"
STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS="${STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS:-$STREAM_LEVELER_ENABLE_BETA_EXPIRY}"
SKIP_CONFIGURE="${SKIP_CONFIGURE:-0}"
SKIP_BUILD="${SKIP_BUILD:-0}"
INSTALL_STANDALONE="${INSTALL_STANDALONE:-0}"
LOCAL_APP_DIR="${LOCAL_APP_DIR:-$HOME/Applications}"

if [[ "$BUILD_DIR" != /* ]]; then
    BUILD_DIR="$REPO_DIR/$BUILD_DIR"
fi

ARTEFACTS_DIR="$BUILD_DIR/StreamLeveler_artefacts/$CONFIG"
AU_BUNDLE="$ARTEFACTS_DIR/AU/$PRODUCT_NAME.component"
VST3_BUNDLE="$ARTEFACTS_DIR/VST3/$PRODUCT_NAME.vst3"
APP_BUNDLE="$ARTEFACTS_DIR/Standalone/$PRODUCT_NAME.app"

AU_DEST="$HOME/Library/Audio/Plug-Ins/Components/$PRODUCT_NAME.component"
VST3_DEST="$HOME/Library/Audio/Plug-Ins/VST3/$PRODUCT_NAME.vst3"
APP_DEST="$LOCAL_APP_DIR/$PRODUCT_NAME.app"

say() { printf '\033[1;36m▸\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m!\033[0m %s\n' "$*" >&2; }
die() { printf '\033[1;31m✕ %s\033[0m\n' "$*" >&2; exit 1; }

require_cmd() {
    command -v "$1" >/dev/null 2>&1 || die "Missing required command: $1"
}

sha256() {
    shasum -a 256 "$1" | awk '{print $1}'
}

copy_bundle() {
    local src="$1"
    local dest="$2"
    local label="$3"

    [[ -d "$src" ]] || die "$label bundle missing: $src"

    say "Installing $label..."
    mkdir -p "$(dirname "$dest")"
    rm -rf "$dest"
    /usr/bin/ditto "$src" "$dest"
}

verify_bundle() {
    local src="$1"
    local dest="$2"
    local label="$3"
    local src_exe="$src/Contents/MacOS/$PRODUCT_NAME"
    local dest_exe="$dest/Contents/MacOS/$PRODUCT_NAME"
    local src_hash
    local dest_hash

    [[ -f "$src_exe" ]] || die "$label executable missing: $src_exe"
    [[ -f "$dest_exe" ]] || die "$label installed executable missing: $dest_exe"

    src_hash="$(sha256 "$src_exe")"
    dest_hash="$(sha256 "$dest_exe")"
    [[ "$src_hash" == "$dest_hash" ]] || die "$label install checksum mismatch."

    codesign --verify --strict --verbose=2 "$dest" >/dev/null
    say "  $label verified: $dest_hash"
}

[[ "$(uname)" == "Darwin" ]] || die "This script only runs on macOS."
require_cmd cmake
require_cmd codesign
require_cmd shasum
require_cmd awk

say "Installing local Livestream Leveler macOS bundles"

if [[ "$SKIP_CONFIGURE" != "1" ]]; then
    say "Configuring $CONFIG (licensing: $STREAM_LEVELER_ENABLE_LICENSING, beta expiry: $STREAM_LEVELER_ENABLE_BETA_EXPIRY, legacy beta keys: $STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS)..."
    cmake -S "$REPO_DIR" -B "$BUILD_DIR" \
          -DCMAKE_BUILD_TYPE="$CONFIG" \
          -DSTREAM_LEVELER_COPY_AFTER_BUILD=OFF \
          -DSTREAM_LEVELER_ENABLE_LICENSING="$STREAM_LEVELER_ENABLE_LICENSING" \
          -DSTREAM_LEVELER_ENABLE_BETA_EXPIRY="$STREAM_LEVELER_ENABLE_BETA_EXPIRY" \
          -DSTREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS="$STREAM_LEVELER_ENABLE_LEGACY_BETA_KEYS"
fi

if [[ "$SKIP_BUILD" != "1" ]]; then
    say "Building plugin format bundles..."
    cmake --build "$BUILD_DIR" --config "$CONFIG" --target StreamLeveler_All --parallel
fi

copy_bundle "$AU_BUNDLE" "$AU_DEST" "AU"
copy_bundle "$VST3_BUNDLE" "$VST3_DEST" "VST3"

if [[ "$INSTALL_STANDALONE" == "1" ]]; then
    copy_bundle "$APP_BUNDLE" "$APP_DEST" "Standalone"
fi

say "Verifying installed bundles match build artifacts..."
verify_bundle "$AU_BUNDLE" "$AU_DEST" "AU"
verify_bundle "$VST3_BUNDLE" "$VST3_DEST" "VST3"

if [[ "$INSTALL_STANDALONE" == "1" ]]; then
    verify_bundle "$APP_BUNDLE" "$APP_DEST" "Standalone"
fi

# The release .pkg installs the SAME bundle id to the system /Library. If a copy
# is there, DAWs scan both folders and which binary loads is host-dependent — the
# ~/Library build just verified above can be silently shadowed by an older
# /Library one, so a debugging session gets spent auditioning the wrong build.
check_system_shadow() {
    local sys="$1" label="$2"
    [[ -e "$sys" ]] || return 0
    local ver="unknown"
    if [[ -f "$sys/Contents/Info.plist" ]]; then
        ver="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' \
                 "$sys/Contents/Info.plist" 2>/dev/null || echo unknown)"
    fi
    warn "SYSTEM $label copy shadows this install: $sys (version $ver)"
    warn "  DAWs may load it instead of the ~/Library build just installed."
    warn "  Remove it with:  sudo rm -rf \"$sys\""
}

check_system_shadow "/Library/Audio/Plug-Ins/Components/$PRODUCT_NAME.component" "AU"
check_system_shadow "/Library/Audio/Plug-Ins/VST3/$PRODUCT_NAME.vst3" "VST3"

if pgrep -x "REAPER" >/dev/null 2>&1 || pgrep -x "Logic Pro" >/dev/null 2>&1; then
    warn "A DAW appears to be running. Quit/reopen or rescan plugins before judging this build."
else
    say "Restart or rescan your DAW before judging this build."
fi

say "Done."
