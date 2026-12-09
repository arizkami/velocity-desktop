#!/usr/bin/env bash
# Boot a throw-away headless Weston (virtual display, no monitor needed), run
# a SphereOS program inside it, save a PNG of what it rendered and shut down.
#
#   scripts/run-headless.sh [out.png] [extra args...]            # the shell
#   APP=files scripts/run-headless.sh files.png [--script ...]     # an app window
#   WIDTH=1920 HEIGHT=1080 SCALE=2 RENDERER=pixman scripts/run-headless.sh
# The shell runs under kiosk-shell (one fullscreen surface: Weston has no
# layer-shell); apps run under desktop-shell as normal windows.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
APP="${APP:-shell}"
BIN="$ROOT/build/sphere-$APP"
if [ "$APP" = shell ]; then WSHELL=kiosk; else WSHELL=desktop; fi
OUT="${1:-$ROOT/screenshots/desktop.png}"
shift || true
WIDTH="${WIDTH:-1440}" HEIGHT="${HEIGHT:-900}" SCALE="${SCALE:-1}"
SOCK="sphere-headless-$$"
LOG="${WESTON_LOG:-$(mktemp -t sphere-weston.XXXXXX.log)}"
: "${XDG_RUNTIME_DIR:?XDG_RUNTIME_DIR must be set}"

[ -x "$BIN" ] || { echo "build first: cmake -S . -B build -G Ninja && cmake --build build"; exit 1; }
mkdir -p "$(dirname "$OUT")"

weston --backend=headless --renderer="${RENDERER:-gl}" \
       --width="$WIDTH" --height="$HEIGHT" --scale="$SCALE" \
       --shell="$WSHELL" --socket="$SOCK" --idle-time=0 --log="$LOG" &
WPID=$!
trap 'kill $WPID 2>/dev/null || true; wait $WPID 2>/dev/null || true' EXIT

for _ in $(seq 100); do [ -S "$XDG_RUNTIME_DIR/$SOCK" ] && break; sleep 0.05; done
[ -S "$XDG_RUNTIME_DIR/$SOCK" ] || { echo "weston did not start, log: $LOG"; cat "$LOG"; exit 1; }

WAYLAND_DISPLAY="$SOCK" "$BIN" --scale "$SCALE" --screenshot "$OUT" --frames "${FRAMES:-4}" "$@"
echo "screenshot: $OUT   (weston log: $LOG)"
