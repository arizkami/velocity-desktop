#!/usr/bin/env bash
# The README's screenshots (screenshots/*.png), on a headless sphere-compositor: nothing appears on
# your screen. Dark appearance, the procedural Golden Gate wallpaper and the procedural icons only:
# the personal-use icons/ and wallpapers/ must never end up in a published picture.
#   tools/headless/readme-shots.sh [out-dir]     (default: screenshots/)
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$(cd "${1:-$ROOT/screenshots}" && pwd)"
W=$(mktemp -d)
# a scratch home and config: settings.conf picks the procedural wallpaper; Files lists generic folders
mkdir -p "$W/home" "$W/config/sphereos" "$W/cache"
for d in Desktop Documents Downloads Music Pictures Public Templates Videos Projects; do mkdir -p "$W/home/$d"; done
printf 'wallpaper = procedural\n' > "$W/config/sphereos/settings.conf"
export XDG_CONFIG_HOME="$W/config" XDG_CACHE_HOME="$W/cache" SPHERE_APPEARANCE=dark SIZE=1440x900
export SHELL_ARGS="--no-icons"
B="$ROOT/build"
APPS="cd $W/home; HOME=$W/home $B/sphere-files --no-icons & sleep 1.2; HOME=$W/home $B/sphere-terminal --no-icons & sleep 1; wait"
# Files up and left, Terminal down and right: Super+drag (they open centred, Terminal on top)
ARRANGE='$VIN hold super move 720 360 down wait 80 move 800 420 wait 50 move 1035 588 wait 50 up release super; sleep 0.3; $VIN hold super move 700 300 down wait 80 move 640 260 wait 50 move 550 247 wait 50 up release super; sleep 0.3; $VIN move 1200 720 click; sleep 0.4'
shot() {   # shot NAME "actions" (Terminal runs uname -srm by itself)
  ACTIONS="${ARRANGE:-}; $2" dbus-run-session -- "$ROOT/tools/headless/comp-shot.sh" "$OUT/$1.png" "$APPS" 4 >/dev/null 2>&1
  echo "screenshot: $OUT/$1.png"
}
shot desktop "sleep 0.3"
shot control-center "\$VIN move ${CC_X:-1315} 12 click; sleep 0.7"
shot menu "\$VIN move ${FILES_X:-500} ${FILES_Y:-480} click; sleep 0.5; \$VIN move ${VIEW_X:-194} 12 click; sleep 0.6"
shot settings "HOME=$W/home $B/sphere-settings --no-icons about & sleep 2"
rm -rf "$W"
