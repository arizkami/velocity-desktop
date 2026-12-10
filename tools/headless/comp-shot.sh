#!/usr/bin/env bash
# Headless test of sphere-compositor: the compositor + sphere-shell + an app, then a screenshot.
# Nothing appears on your screen. Run inside a private session bus:
#   dbus-run-session -- tools/headless/comp-shot.sh OUT.png "app command" [seconds]
# Env: NOSHELL=1, COMP_ARGS="-v", SHELL_ENV="VAR=x ...", SHELL_ARGS="--no-icons", SHELL_SCRIPT="...", KEEPLOG=file, SIZE=1440x900, SCALE=1,
#      ACTIONS="cmd; cmd" (run before the shot; e.g. $VIN move 300 200 click: sphere-vinput for the screen)
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$1"; APP="$2"; WAIT="${3:-6}"
T=$(mktemp -d)
mkdir -p "$T/share/themes" "$T/dconf/db.d"
ln -s "$ROOT/themes/SphereOS" "$T/share/themes/SphereOS"
printf "[org/gnome/desktop/wm/preferences]\nbutton-layout='close,minimize,maximize:'\n" > "$T/dconf/db.d/00"
dconf compile "$T/dconf/db" "$T/dconf/db.d" && printf "user-db:user\nfile-db:%s\n" "$T/dconf/db" > "$T/dconf/profile"
export XDG_DATA_DIRS="$T/share:/usr/local/share:/usr/share"
export GTK_THEME=SphereOS:dark DCONF_PROFILE="$T/dconf/profile"
dbus-update-activation-environment GTK_THEME DCONF_PROFILE XDG_DATA_DIRS 2>/dev/null
cat > "$T/keys" <<KEYS
W-t exec echo W-t >> $T/keys.log
Super_L release exec echo Super_L >> $T/keys.log
W-S-3 exec echo W-S-3 >> $T/keys.log
A-Tab switcher
A-S-Tab switcher-back
W-Tab mission-control
W-Left snap-left
W-Up maximize
W-S-4 screenshot area
W-S-5 screenshot
KEYS
WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_HEADLESS_OUTPUTS=1 SPHERE_SCALE="${SCALE:-1}" SPHERE_HEADLESS_SIZE="${SIZE:-}" \
  "$ROOT/build/sphere-compositor" ${COMP_ARGS:-} --keys "$T/keys" -s "echo \"\$WAYLAND_DISPLAY \$DISPLAY\" > $T/env" > "$T/comp.log" 2>&1 &
CP=$!
for i in $(seq 1 50); do [ -s "$T/env" ] && break; sleep 0.1; done
read -r WD XD < "$T/env"
export WAYLAND_DISPLAY="$WD" DISPLAY="$XD"
dbus-update-activation-environment WAYLAND_DISPLAY DISPLAY 2>/dev/null
if [ -z "${NOSHELL:-}" ]; then
  # shellcheck disable=SC2086
  if [ -n "${SHELL_SCRIPT:-}" ]; then
    env SPHERE_TEST=1 ${SHELL_ENV:-} SPHERE_NOTIFY_SERVER=1 "$ROOT/build/sphere-shell" ${SHELL_ARGS:-} --script "$SHELL_SCRIPT" > "$T/shell.log" 2>&1 &
  else
    env SPHERE_TEST=1 ${SHELL_ENV:-} "$ROOT/build/sphere-shell" ${SHELL_ARGS:-} > "$T/shell.log" 2>&1 &
  fi
  sleep 1.5
fi
bash -c "$APP" > "$T/app.log" 2>&1 &
sleep "$WAIT"
export ROOT
export VIN="$ROOT/build/sphere-vinput ${SIZE:-1280x720}"
[ -n "${ACTIONS:-}" ] && bash -c "$ACTIONS"
"$ROOT/build/sphere-screenshot" "$OUT"
if [ -n "${KEEPLOG:-}" ]; then
  cp "$T/comp.log" "$KEEPLOG.comp" 2>/dev/null
  cp "$T/shell.log" "$KEEPLOG" 2>/dev/null
  cp "$T/app.log" "$KEEPLOG.app" 2>/dev/null
  cp "$T/keys.log" "$KEEPLOG.keys" 2>/dev/null
fi
kill $CP 2>/dev/null; wait $CP 2>/dev/null
pkill -P $$ 2>/dev/null
rm -rf "$T"
