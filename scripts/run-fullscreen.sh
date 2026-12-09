#!/usr/bin/env bash
# Fullscreen test: run sphere-shell directly in your current Wayland session
# (no nested Weston). Without layer-shell (GNOME) it is one fullscreen window
# covering the monitor at its logical size (e.g. 1920x1200 on a 2880x1800
# panel at 150 %), rendered at buffer scale 2 (or the host scale rounded up).
# Apps started from the dock (sphere-files/-terminal/-settings) open as
# normal windows of your desktop, with their own decorations.
#   Quit:  Ctrl+Q  (or Super+Q)
#   SCALE=1 scripts/run-fullscreen.sh        # force 1x
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/build/sphere-shell"
if [ -z "${WAYLAND_DISPLAY:-}" ]; then
  echo "run-fullscreen: needs a Wayland session (use scripts/run-nested.sh on X11)" >&2
  exit 1
fi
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
echo "[run-fullscreen] fullscreen @${SCALE}x${host:+ (host monitor scale $host)} - Ctrl+Q to quit"
exec "$BIN" --scale "$SCALE" "$@"
