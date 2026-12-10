#!/usr/bin/env bash
# Builds SphereOS (Release) and installs it into /opt/sphereos, plus a
# "SphereOS" entry for the login screen (/usr/share/wayland-sessions).
# Run it as yourself: it builds as you and asks sudo only for the copy.
#
#   scripts/install.sh                     # build + install to /opt/sphereos
#   scripts/install.sh --prefix /opt/foo   # elsewhere
#   scripts/install.sh --no-build          # install what build-release/ has
#   scripts/install.sh --no-assets         # without ./icons and ./wallpapers
#   scripts/install.sh --dest /tmp/stage   # stage into a directory (no sudo; for packaging/tests)
#
# Needs labwc (sudo apt install labwc; Weston works too, with less).
# Afterwards: log out, pick "SphereOS" with the gear button on the login
# screen, log in. Remove with: sudo /opt/sphereos/bin/uninstall.sh
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PREFIX=/opt/sphereos
DEST=""
BUILD=1
ASSETS=1
SESSION=1
while [ $# -gt 0 ]; do
  case "$1" in
    --prefix) PREFIX="$2"; shift ;;
    --dest) DEST="$(mkdir -p "$2" && cd "$2" && pwd)"; shift ;;
    --no-build) BUILD=0 ;;
    --no-assets) ASSETS=0 ;;
    --no-session) SESSION=0 ;;
    -h|--help) sed -n '2,16p' "$0"; exit 0 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
  shift
done
say() { printf '\033[1m[sphereos]\033[0m %s\n' "$*"; }
BUILD_DIR="$ROOT/build-release"

# ---- build (never as root: the tree stays yours)
if [ "$BUILD" = 1 ]; then
  if [ "$(id -u)" = 0 ]; then
    echo "Run this as your normal user (it calls sudo itself for the copy)." >&2
    exit 1
  fi
  missing=()
  for p in wayland-client wayland-egl wayland-protocols egl glesv2 xkbcommon freetype2 harfbuzz fontconfig \
           gdk-pixbuf-2.0 libpng gio-2.0 gio-unix-2.0 libpulse libdrm; do
    pkg-config --exists "$p" || missing+=("$p")
  done
  for t in cmake pkg-config wayland-scanner; do command -v "$t" >/dev/null || missing+=("$t"); done
  if [ ${#missing[@]} -gt 0 ]; then
    echo "Missing build dependencies: ${missing[*]}" >&2
    echo "On Ubuntu/Debian: sudo apt install build-essential cmake ninja-build pkg-config wayland-protocols \\" >&2
    echo "  libwayland-dev libegl-dev libgles-dev libxkbcommon-dev libfreetype-dev libharfbuzz-dev \\" >&2
    echo "  libfontconfig-dev libgdk-pixbuf-2.0-dev libpng-dev libglib2.0-dev libpulse-dev libdrm-dev" >&2
    exit 1
  fi
  # sphere-compositor (window animations, blur) is built only when wlroots 0.19 is there
  comp_missing=()
  for p in wlroots-0.19 wayland-server libinput xcb pangocairo cairo pixman-1; do
    pkg-config --exists "$p" || comp_missing+=("$p")
  done
  if [ ${#comp_missing[@]} -gt 0 ]; then
    echo "note: sphere-compositor can't be built (missing: ${comp_missing[*]}), so the session will use" >&2
    echo "      labwc: no window animations and no blur behind glass. To build it:" >&2
    echo "      sudo apt install libwlroots-0.19-dev libinput-dev libxcb1-dev libpango1.0-dev libcairo2-dev libpixman-1-dev" >&2
  fi
  gen=(); command -v ninja >/dev/null && gen=(-G Ninja)
  extra=()
  # reuse the Yoga checkout of the dev build instead of fetching it again
  [ -d "$ROOT/build/_deps/yoga-src" ] && extra+=("-DFETCHCONTENT_SOURCE_DIR_YOGA=$ROOT/build/_deps/yoga-src")
  if [ ! -f "$BUILD_DIR/CMakeCache.txt" ]; then
    say "configuring ($BUILD_DIR)"
    cmake -S "$ROOT" -B "$BUILD_DIR" "${gen[@]}" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" "${extra[@]}"
  else
    cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_INSTALL_PREFIX="$PREFIX" >/dev/null
  fi
  say "building"
  cmake --build "$BUILD_DIR" --parallel
fi
[ -x "$BUILD_DIR/sphere-shell" ] || { echo "no build in $BUILD_DIR (drop --no-build)" >&2; exit 1; }

# ---- privileges for the copy
SUDO=()
target="${DEST:-/}"
if [ "$(id -u)" != 0 ] && { [ -z "$DEST" ] || [ ! -w "$DEST" ]; }; then
  SUDO=(sudo)
  say "installing into $target${PREFIX#/} needs root; sudo will ask for your password"
fi
run() { "${SUDO[@]}" "$@"; }

# which compositor the session will run (sphereos-session: sphere-compositor > labwc > Weston)
if [ -x "$BUILD_DIR/sphere-compositor" ]; then
  say "compositor: sphere-compositor (window animations, blur); labwc if it fails to start"
elif command -v labwc >/dev/null; then
  say "compositor: labwc (sphere-compositor wasn't built: no window animations or blur)"
fi
# an older install's sphere-compositor must not stay behind when this build has none
if [ ! -x "$BUILD_DIR/sphere-compositor" ] && [ -e "$DEST$PREFIX/bin/sphere-compositor" ]; then
  say "removing the old sphere-compositor (this build has none)"
fi

if [ -z "$DEST" ] && [ ! -x "$BUILD_DIR/sphere-compositor" ] && ! command -v labwc >/dev/null; then
  if command -v weston >/dev/null; then
    echo "note: labwc isn't installed; the session will use Weston (no other apps' menus or windows in the" >&2
    echo "      dock, fixed display settings). For the full session: sudo apt install labwc" >&2
  else
    echo "The SphereOS session needs a compositor: sudo apt install labwc" >&2
    exit 1
  fi
fi

# a previous install's binaries go away first (assets are replaced below)
if [ -d "$DEST$PREFIX/bin" ]; then run rm -f "$DEST$PREFIX"/bin/sphere-*; fi

say "installing to $DEST$PREFIX"
run env DESTDIR="$DEST" cmake --install "$BUILD_DIR" --prefix "$PREFIX" >/dev/null
# only our files: drop anything a bundled dependency (Yoga) installs
run rm -rf "$DEST$PREFIX/include" "$DEST$PREFIX/lib" "$DEST$PREFIX/share/cmake"

# SphereOS fonts (Inter, Google Sans; OFL): scripts/get-fonts.sh puts them in data/fonts
if [ -d "$ROOT/data/fonts" ] && ls "$ROOT"/data/fonts/*.ttf >/dev/null 2>&1; then
  say "copying fonts (Inter, Google Sans)"
  run rm -rf "$DEST$PREFIX/share/sphereos/fonts"
  run mkdir -p "$DEST$PREFIX/share/sphereos"
  run cp -r "$ROOT/data/fonts" "$DEST$PREFIX/share/sphereos/fonts"
else
  say "note: no data/fonts (run scripts/get-fonts.sh for Inter and Google Sans; until then the system's fonts are used)"
fi

if [ "$ASSETS" = 1 ]; then
  # icons/ and wallpapers/ are your own local, personal-use copies (git-ignored, never distributed)
  for d in icons wallpapers; do
    if [ -d "$ROOT/$d" ]; then
      say "copying $d/ (personal use)"
      run rm -rf "$DEST$PREFIX/$d"
      run cp -r "$ROOT/$d" "$DEST$PREFIX/$d"
    fi
  done
fi

if [ "$SESSION" = 1 ]; then
  sessions="$DEST/usr/share/wayland-sessions"
  say "login screen entry: $sessions/sphereos.desktop"
  run mkdir -p "$sessions"
  sed "s|@PREFIX@|$PREFIX|g" "$ROOT/session/sphereos.desktop" | run tee "$sessions/sphereos.desktop" >/dev/null
  run chmod 644 "$sessions/sphereos.desktop"
  # Open / Save dialogs as Finder panels: xdg-desktop-portal only reads backends from /usr/share
  portals="$DEST/usr/share/xdg-desktop-portal/portals"
  services="$DEST/usr/share/dbus-1/services"
  say "portal (file chooser, permission dialogs): $portals/sphere.portal"
  run mkdir -p "$portals" "$services"
  run install -m 644 "$ROOT/session/sphere.portal" "$portals/sphere.portal"
  sed "s|@PREFIX@|$PREFIX|g" "$ROOT/session/org.freedesktop.impl.portal.desktop.sphere.service" |
    run tee "$services/org.freedesktop.impl.portal.desktop.sphere.service" >/dev/null
  run chmod 644 "$services/org.freedesktop.impl.portal.desktop.sphere.service"
  # screen sharing: xdg-desktop-portal-wlr asks in the shell's "Choose what to share" sheet. It reads
  # its config only from /etc/xdg (or ~/.config), in a file named after the desktop
  xdpw="$DEST/etc/xdg/xdg-desktop-portal-wlr"
  say "screen sharing chooser: $xdpw/SphereOS"
  run mkdir -p "$xdpw"
  sed "s|@PREFIX@|$PREFIX|g" "$ROOT/session/xdg-desktop-portal-wlr.conf" | run tee "$xdpw/SphereOS" >/dev/null
  run chmod 644 "$xdpw/SphereOS"
  if [ ! -x /usr/libexec/xdg-desktop-portal-wlr ] && [ ! -x /usr/lib/xdg-desktop-portal-wlr ]; then
    say "note: screen sharing needs xdg-desktop-portal-wlr (sudo apt install xdg-desktop-portal-wlr)"
  fi
fi
# readable and runnable by every user of the machine
run chmod -R a+rX "$DEST$PREFIX"
run sh -c "printf '%s\n' '$PREFIX' > '$DEST$PREFIX/.installed-prefix'"

say "done."
if [ -z "$DEST" ]; then
  cat <<MSG

  Log out, click the gear icon on the login screen, choose "SphereOS", log in.
  Session log:   ~/.local/state/sphereos/session.log   (compositor: \$XDG_RUNTIME_DIR/sphereos/weston.log)
  Uninstall:     sudo $PREFIX/bin/uninstall.sh
MSG
fi
