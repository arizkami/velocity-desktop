#!/usr/bin/env bash
# The whole SphereOS desktop inside a nested Weston: Weston starts
# sphere-shell as its desktop-shell client (wallpaper = Weston background,
# menu bar = Weston panel, dock and popups ride on the panel above windows),
# then sphere-files, sphere-terminal and sphere-settings open as ordinary
# windows that Weston moves, raises and maximises.
#
#   scripts/run-weston.sh                  # fullscreen on the current monitor
#   WINDOWED=1 WIDTH=1440 HEIGHT=900 scripts/run-weston.sh
#   APPS="files" scripts/run-weston.sh     # which apps to open at start ("" = none)
#   SCALE=2 scripts/run-weston.sh          # Weston output scale (default 1, see below)
# Weston's nested (wayland/x11) backend doesn't tell the host compositor its
# buffer scale: at --scale 2 the host treats the 2x buffer as twice as large,
# shrinks the window to the screen and Weston ends up with half the logical
# size (1440x900 requested -> 931x567 on a 1920x1200 GNOME at 150 %). So the
# nested desktop runs at 1x; the host scales it up (a little soft, but the
# right size). For a sharp 2x desktop use scripts/run-fullscreen.sh, which
# renders straight on the host.
# Close the Weston window (or Ctrl+Alt+Backspace in it) to quit.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
for b in shell files terminal settings; do
  [ -x "$ROOT/build/sphere-$b" ] || { echo "build first: cmake -S . -B build -G Ninja && cmake --build build"; exit 1; }
done
APPS="${APPS-files terminal settings}"

SCALE="${SCALE:-1}"

TMP="$(mktemp -d)"
SOCK="sphere-weston-$$"
cat > "$TMP/weston.ini" <<EOF
[core]
idle-time=0

[shell]
client=$ROOT/build/sphere-shell
panel-position=top
locking=false
animation=zoom
close-animation=fade
focus-animation=none
EOF

if [ -n "${WAYLAND_DISPLAY:-}" ]; then BACKEND=wayland; else BACKEND=x11; fi
BACKEND="${BACKEND_OVERRIDE:-$BACKEND}"
if [ -n "${WINDOWED:-}" ]; then
  SIZE=(--width="${WIDTH:-1440}" --height="${HEIGHT:-900}")
  echo "[run-weston] ${WIDTH:-1440}x${HEIGHT:-900} window @${SCALE}x"
else
  SIZE=(--fullscreen)
  echo "[run-weston] fullscreen @${SCALE}x"
fi

weston --backend="$BACKEND" "${SIZE[@]}" --scale="$SCALE" --shell=desktop \
       --config="$TMP/weston.ini" --socket="$SOCK" --log="$TMP/weston.log" &
WPID=$!
cleanup() {
  pkill -f "$ROOT/build/sphere-(files|terminal|settings)" 2>/dev/null || true
  kill "$WPID" 2>/dev/null || true
  wait "$WPID" 2>/dev/null || true
  rm -rf "$TMP"
}
trap cleanup EXIT
for _ in $(seq 100); do [ -S "$XDG_RUNTIME_DIR/$SOCK" ] && break; sleep 0.05; done

# let the shell come up (it owns the IPC socket the apps talk to)
for _ in $(seq 100); do [ -S "$XDG_RUNTIME_DIR/sphere-shell-$SOCK.sock" ] && break; sleep 0.05; done
for a in $APPS; do
  WAYLAND_DISPLAY="$SOCK" "$ROOT/build/sphere-$a" &
  sleep 0.3
done
wait "$WPID" || true
