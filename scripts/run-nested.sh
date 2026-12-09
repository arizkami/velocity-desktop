#!/usr/bin/env bash
# Interactive test: open Weston as a window inside your current session
# (Wayland or X11) and run sphere-shell in it (kiosk-shell: apps started from
# the dock open fullscreen on top until the SphereOS compositor exists), in HiDPI (buffer scale 2) by
# default: the window is WIDTH x HEIGHT logical px, rendered at 2x, so on a
# HiDPI or fractionally scaled desktop (e.g. GNOME at 150 %) the compositor
# only scales it down and text and glass stay sharp.
#   SCALE=1 scripts/run-nested.sh            # old 1x behaviour
#   SCALE=3 WIDTH=1280 HEIGHT=800 scripts/run-nested.sh
# Quit with Ctrl+Q (or Super+Q) inside the shell: the shell exits first and
# Weston is then stopped cleanly. Closing the Weston window instead works too,
# but Weston 14's kiosk-shell segfaults during its own teardown when a client
# surface is still mapped ("BUG: finalizing a layer with views still on it") -
# harmless, just noisy.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/build/sphere-shell"
WIDTH="${WIDTH:-1440}" HEIGHT="${HEIGHT:-900}"

# Buffer scale: $SCALE, else the host's monitor scale rounded up (GNOME/mutter
# reports it over D-Bus), never below 2.
if [ -z "${SCALE:-}" ]; then
  SCALE=2
  host=$(gdbus call --session --dest org.gnome.Mutter.DisplayConfig \
           --object-path /org/gnome/Mutter/DisplayConfig \
           --method org.gnome.Mutter.DisplayConfig.GetCurrentState 2>/dev/null |
         grep -oE '\(-?[0-9]+, -?[0-9]+, [0-9.]+, uint32 [0-9]+, true' | head -1 |
         awk -F', ' '{print $3}') || true
  if [ -n "${host:-}" ]; then
    up=$(awk -v s="$host" 'BEGIN { c = int(s); if (c < s) c++; print c }')
    [ "$up" -gt "$SCALE" ] && SCALE=$up
  fi
fi
echo "[run-nested] ${WIDTH}x${HEIGHT} logical @${SCALE}x${host:+ (host monitor scale $host)}"

SOCK="sphere-nested-$$"
if [ -n "${WAYLAND_DISPLAY:-}" ]; then BACKEND=wayland; else BACKEND=x11; fi
BACKEND="${BACKEND_OVERRIDE:-$BACKEND}"

weston --backend="$BACKEND" --width="$WIDTH" --height="$HEIGHT" --scale="$SCALE" \
       --shell=kiosk --socket="$SOCK" --idle-time=0 &
WPID=$!
trap 'kill $WPID 2>/dev/null || true; wait $WPID 2>/dev/null || true' EXIT
for _ in $(seq 100); do [ -S "$XDG_RUNTIME_DIR/$SOCK" ] && break; sleep 0.05; done

WAYLAND_DISPLAY="$SOCK" "$BIN" --scale "$SCALE" "$@"
