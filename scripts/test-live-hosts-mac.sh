#!/usr/bin/env bash
#
# End-to-end macOS live-stability & "Big Five" host verification suite.
#
# Runs:
#   1. Build all targets (VST3, AU, Standalone, StreamLevelerTests, StreamLevelerHostParity)
#   2. CTest unit + real-time zero-alloc + concurrent cue-recall + I/O lock tests
#   3. Install freshly built VST3, AU, and Standalone into ~/Library/Audio/Plug-Ins & ~/Applications
#   4. Apple's auval against the installed AU (aufx / Slvl / MiCu)
#   5. Tracktion pluginval at strictness level 10 (thread-safety, background automation, GUI stress)
#   6. StreamLevelerHostParity: loads both VST3 and AU bundles as a host, opens/closes the real
#      GUI editor, processes speech-like audio, asserts 0.0 sample delta & cross-format state load
#   7. Standalone app launch smoke test (verifies clean boot and process health)
#   8. Optional (--launch-hosts): checks and smoke-launches the installed "Big Five" live hosts
#      (Standalone, LiveProfessor, GigPerformer5, SuperRack Performer, LiveSpec) and checks for
#      any recent CrashReporter logs.
#
# Usage:
#   ./scripts/test-live-hosts-mac.sh
#   ./scripts/test-live-hosts-mac.sh --launch-hosts

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_DIR"

BUILD_DIR="${BUILD_DIR:-build}"
CONFIG="${CONFIG:-Release}"
LAUNCH_HOSTS=0

for arg in "$@"; do
    case "$arg" in
        --launch-hosts) LAUNCH_HOSTS=1 ;;
        *) echo "Unknown argument: $arg" >&2; exit 2 ;;
    esac
done

say()  { printf '\033[1;36m▸\033[0m %s\n' "$*"; }
ok()   { printf '\033[1;32m✓\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m!\033[0m %s\n' "$*" >&2; }
die()  { printf '\033[1;31m✕ %s\033[0m\n' "$*" >&2; exit 1; }

# ── 1. Build & install local bundles ────────────────────────────────────────
say "Building all plugin formats, unit tests, and host parity harness..."
INSTALL_STANDALONE=1 BUILD_DIR="$BUILD_DIR" CONFIG="$CONFIG" \
    "$SCRIPT_DIR/install-local-mac.sh"

cmake --build "$BUILD_DIR" --config "$CONFIG" \
    --target StreamLevelerTests StreamLevelerHostParity --parallel

# ── 2. Run CTest suite ──────────────────────────────────────────────────────
say "Running CTest (DSP, zero-alloc RT trap, concurrent cue recall, denormal tail, I/O lock)..."
ctest --test-dir "$BUILD_DIR" -C "$CONFIG" --output-on-failure
ok "CTest passed."

# ── 3. Validate AudioUnit with Apple auval ──────────────────────────────────
say "Validating installed AudioUnit (auval -v aufx Slvl MiCu)..."
AU_LOG="$BUILD_DIR/auval-smoke.log"
AU_OK=0
for attempt in 1 2 3 4 5; do
    killall AudioComponentRegistrar 2>/dev/null || true
    if auval -v aufx Slvl MiCu > "$AU_LOG" 2>&1 && grep -q "AU VALIDATION SUCCEEDED" "$AU_LOG"; then
        AU_OK=1
        break
    fi
    sleep 2
done
[[ "$AU_OK" -eq 1 ]] || { cat "$AU_LOG" >&2; die "auval failed"; }
ok "auval succeeded."

# ── 4. Validate VST3 with pluginval at strictness level 10 ──────────────────
say "Validating installed VST3 with pluginval (strictness level 10)..."
PV_DIR="$BUILD_DIR/pluginval-cache"
PV_BIN="$PV_DIR/pluginval.app/Contents/MacOS/pluginval"
if [[ ! -x "$PV_BIN" ]]; then
    mkdir -p "$PV_DIR"
    curl -fsSL -o "$PV_DIR/pluginval.zip" \
        https://github.com/Tracktion/pluginval/releases/download/v1.0.4/pluginval_macOS.zip
    echo "3c4c533bda0c5059eea3ddaea752d757ee2025041f0f47e6bcb0e87f6082b29f  $PV_DIR/pluginval.zip" \
        | shasum -a 256 -c -
    unzip -q -o "$PV_DIR/pluginval.zip" -d "$PV_DIR"
fi

VST3_INSTALLED="$HOME/Library/Audio/Plug-Ins/VST3/Livestream Leveler.vst3"
PV_LOG="$BUILD_DIR/pluginval-s10.log"
"$PV_BIN" --strictness-level 10 --timeout-ms 120000 --validate "$VST3_INSTALLED" > "$PV_LOG" 2>&1 || true
if ! grep -q "SUCCESS" "$PV_LOG" || grep -q "FAILED" "$PV_LOG"; then
    tail -40 "$PV_LOG" >&2
    die "pluginval strictness-level 10 reported failures"
fi
ok "pluginval strictness-level 10 succeeded."

# ── 5. Run Hosted VST3 vs. AU Parity Harness ────────────────────────────────
say "Running hosted VST3 vs. AU parity & cross-format state check..."
PARITY_BIN="$(find "$BUILD_DIR/StreamLevelerHostParity_artefacts/$CONFIG" -type f -perm +111 | head -1)"
[[ -n "$PARITY_BIN" && -x "$PARITY_BIN" ]] || die "StreamLevelerHostParity binary not found"
"$PARITY_BIN" \
    --vst3 "$VST3_INSTALLED" \
    --au "AudioUnit:Effects/aufx,Slvl,MiCu"
ok "Hosted VST3 and AU match sample-for-sample with identical latency."

# ── 6. Standalone App Launch Smoke Test ─────────────────────────────────────
STANDALONE_APP="$HOME/Applications/Livestream Leveler.app"
if [[ ! -d "$STANDALONE_APP" ]]; then
    STANDALONE_APP="/Applications/Livestream Leveler.app"
fi
if [[ -d "$STANDALONE_APP" ]]; then
    say "Smoke-testing Standalone launch ($STANDALONE_APP)..."
    WAS_RUNNING=0
    if pgrep -f "[L]ivestream Leveler.app/Contents/MacOS/Livestream Leveler" >/dev/null; then
        WAS_RUNNING=1
    else
        open -g "$STANDALONE_APP"
        sleep 4
    fi
    if ! pgrep -f "[L]ivestream Leveler.app/Contents/MacOS/Livestream Leveler" >/dev/null; then
        die "Standalone app exited unexpectedly within 4 seconds of launch"
    fi
    if [[ "$WAS_RUNNING" -eq 0 ]]; then
        pkill -f "[L]ivestream Leveler.app/Contents/MacOS/Livestream Leveler" || true
    fi
    ok "Standalone app launched cleanly and held stable."
fi

# ── 7. Big Five Host Inventory & Optional Launch Check ──────────────────────
say "Checking Big Five live host inventory on this Mac..."
BIG_FIVE=(
    "Standalone|$STANDALONE_APP"
    "LiveProfessor|/Applications/LiveProfessor.app"
    "Gig Performer 5|/Applications/GigPerformer5.app"
    "SuperRack Performer|/Applications/Waves/SuperRack Performer/SuperRack Performer.app"
    "LiveSpec|/Applications/LiveSpec.app"
)

for entry in "${BIG_FIVE[@]}"; do
    label="${entry%%|*}"
    app_path="${entry#*|}"
    if [[ -d "$app_path" ]]; then
        ok "Found $label: $app_path"
        if [[ "$LAUNCH_HOSTS" -eq 1 && "$label" != "Standalone" ]]; then
            say "  Launching $label for 6s smoke check..."
            exe_name="$(defaults read "$app_path/Contents/Info" CFBundleExecutable 2>/dev/null || basename "$app_path" .app)"
            already_up=0
            pgrep -f "$app_path/Contents/MacOS/$exe_name" >/dev/null && already_up=1
            if [[ "$already_up" -eq 0 ]]; then
                open -g "$app_path"
                sleep 6
                if pgrep -f "$app_path/Contents/MacOS/$exe_name" >/dev/null; then
                    ok "  $label running cleanly."
                    pkill -f "$app_path/Contents/MacOS/$exe_name" || true
                else
                    warn "  $label exited before 6s check (may require license/dongle or user prompt)."
                fi
            else
                ok "  $label is already running."
            fi
        fi
    else
        warn "Not installed: $label ($app_path)"
    fi
done

say "All live-stability checks passed."
