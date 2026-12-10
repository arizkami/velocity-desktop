#!/usr/bin/env bash
# Headless test: a private labwc (SphereOS theme + window style) with sphere-shell,
# runs a command, takes a screenshot. Nothing appears on your screen.
# Run inside a private session bus:
#   dbus-run-session -- tools/headless/lab-shot.sh OUT.png "app command" [seconds]
# Env: NOSHELL=1 (no sphere-shell), LABAUTO=file (labwc autostart, for X11 apps),
#      SHELL_SCRIPT="wait 300; click X Y" (scripted input for the shell, logical px),
#      SHELL_ENV="VAR=x ..." (extra env for the shell), XWAYLAND=1
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$1"; APP="$2"; WAIT="${3:-6}"
T=$(mktemp -d)
mkdir -p "$T/l" "$T/share/themes" "$T/dconf/db.d"
ln -s "$ROOT/themes/SphereOS" "$T/share/themes/SphereOS"
printf "[org/gnome/desktop/wm/preferences]\nbutton-layout='close,minimize,maximize:'\n" > "$T/dconf/db.d/00"
dconf compile "$T/dconf/db" "$T/dconf/db.d" && printf "user-db:user\nfile-db:%s\n" "$T/dconf/db" > "$T/dconf/profile"
cat > "$T/l/rc.xml" <<XML
<?xml version="1.0"?>
<labwc_config>
  <core><decoration>server</decoration></core>
  <placement><policy>cascade</policy></placement>
  <theme><name>SphereOS</name><cornerRadius>10</cornerRadius><dropShadows>yes</dropShadows>
    <titlebar><layout>close,iconify,max:</layout><showTitle>yes</showTitle></titlebar></theme>
</labwc_config>
XML
echo "echo \"\$DISPLAY\" > $T/display" > "$T/l/autostart"   # labwc hands Xwayland's DISPLAY to its children
[ -n "${LABAUTO:-}" ] && cat "$LABAUTO" >> "$T/l/autostart"
export XDG_DATA_DIRS="$T/share:/usr/local/share:/usr/share"
export GTK_THEME=SphereOS:dark DCONF_PROFILE="$T/dconf/profile"
dbus-update-activation-environment GTK_THEME DCONF_PROFILE XDG_DATA_DIRS 2>/dev/null
WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_HEADLESS_OUTPUTS=1 labwc -C "$T/l" > "$T/labwc.log" 2>&1 &
LP=$!
sleep 1
export WAYLAND_DISPLAY=$(ls -t "$XDG_RUNTIME_DIR" | grep -E '^wayland-[0-9]+$' | head -1)
sleep 0.5
export DISPLAY=$(cat "$T/display" 2>/dev/null)
if [ -z "${NOSHELL:-}" ]; then
  # shellcheck disable=SC2086
  if [ -n "${SHELL_SCRIPT:-}" ]; then
    env ${SHELL_ENV:-} SPHERE_NOTIFY_SERVER=1 "$ROOT/build/sphere-shell" --script "$SHELL_SCRIPT" > "$T/shell.log" 2>&1 &
  else
    env ${SHELL_ENV:-} "$ROOT/build/sphere-shell" > "$T/shell.log" 2>&1 &
  fi
  sleep 1.5
fi
bash -c "$APP" > "$T/app.log" 2>&1 &
sleep "$WAIT"
"$ROOT/build/sphere-screenshot" "$OUT"
[ -n "${KEEPLOG:-}" ] && cp "$T/shell.log" "$KEEPLOG" 2>/dev/null
[ -n "${KEEPLOG:-}" ] && cp "$T/app.log" "$KEEPLOG.app" 2>/dev/null
kill $LP 2>/dev/null; wait $LP 2>/dev/null
pkill -P $$ 2>/dev/null
rm -rf "$T"
