#!/usr/bin/env bash
#
# Creates a Windows standalone zip from a downloaded CI .exe while stripping
# macOS metadata. This is for ad-hoc tester handoffs from a Mac; tagged Windows
# releases are packaged on Windows in .github/workflows/build-windows.yml.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
CALL_DIR="$(pwd)"

PRODUCT_EXE="Livestream Leveler.exe"

say() { printf '\033[1;36m>\033[0m %s\n' "$*"; }
die() { printf '\033[1;31m%s\033[0m\n' "$*" >&2; exit 1; }

usage() {
    cat <<EOF
Usage:
  scripts/package-windows-standalone.sh <exe-or-directory> [output-zip]

Examples:
  scripts/package-windows-standalone.sh /private/tmp/stream-leveler-windows-standalone
  scripts/package-windows-standalone.sh /private/tmp/stream-leveler-windows-standalone/Livestream\\ Leveler.exe dist/LivestreamLeveler-windows-standalone.zip
EOF
}

require_cmd() {
    command -v "$1" >/dev/null 2>&1 || die "Missing required command: $1"
}

resolve_path() {
    case "$1" in
        /*) printf '%s\n' "$1" ;;
        *) printf '%s/%s\n' "$CALL_DIR" "$1" ;;
    esac
}

[[ $# -ge 1 && $# -le 2 ]] || { usage; exit 64; }

require_cmd zip
require_cmd unzip
require_cmd shasum

SOURCE_PATH="$(resolve_path "$1")"

if [[ -d "$SOURCE_PATH" ]]; then
    EXE_PATH="$SOURCE_PATH/$PRODUCT_EXE"
elif [[ -f "$SOURCE_PATH" ]]; then
    EXE_PATH="$SOURCE_PATH"
else
    die "Source not found: $SOURCE_PATH"
fi

[[ -f "$EXE_PATH" ]] || die "Standalone exe not found: $EXE_PATH"

if [[ -z "${VERSION:-}" ]]; then
    VERSION="$(grep -E '^project\(StreamLeveler VERSION' "$REPO_DIR/CMakeLists.txt" \
                | sed -E 's/.*VERSION ([0-9.]+).*/\1/')"
fi

OUTPUT_ZIP="${2:-$REPO_DIR/dist/LivestreamLeveler-$VERSION-windows-standalone.zip}"
OUTPUT_ZIP="$(resolve_path "$OUTPUT_ZIP")"

mkdir -p "$(dirname "$OUTPUT_ZIP")"
rm -f "$OUTPUT_ZIP"

STAGE_DIR="$(mktemp -d)"
trap 'rm -rf "$STAGE_DIR"' EXIT

cp "$EXE_PATH" "$STAGE_DIR/$PRODUCT_EXE"

# Suppress AppleDouble files and extended-attribute payloads when packaging
# Windows handoff zips from macOS.
export COPYFILE_DISABLE=1
export COPY_EXTENDED_ATTRIBUTES_DISABLE=1

say "Creating $OUTPUT_ZIP"
( cd "$STAGE_DIR" && zip -X -q "$OUTPUT_ZIP" "$PRODUCT_EXE" )

if unzip -Z1 "$OUTPUT_ZIP" | grep -Eq '(^|/)\._|(^|/)__MACOSX(/|$)'; then
    die "Archive contains macOS metadata sidecars; refusing to ship it."
fi

say "Archive contents:"
unzip -Z1 "$OUTPUT_ZIP" | sed 's/^/  /'

say "SHA256:"
shasum -a 256 "$OUTPUT_ZIP"
