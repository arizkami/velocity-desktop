#!/usr/bin/env bash
# Removes an installed SphereOS (installed by scripts/install.sh) and its
# login-screen entry. Your settings in ~/.config/sphereos stay.
#   sudo /opt/sphereos/bin/uninstall.sh
set -euo pipefail
HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
PREFIX="$(dirname "$HERE")"
if [ ! -f "$PREFIX/.installed-prefix" ] || [ ! -x "$PREFIX/bin/sphere-shell" ]; then
  echo "$PREFIX doesn't look like a SphereOS install; nothing removed." >&2
  exit 1
fi
if [ "$(id -u)" != 0 ] && [ ! -w "$(dirname "$PREFIX")" ]; then
  exec sudo "$0" "$@"
fi
entry=/usr/share/wayland-sessions/sphereos.desktop
if [ -f "$entry" ] && grep -q "^Exec=$PREFIX/bin/sphereos-session" "$entry"; then rm -f "$entry"; fi
rm -rf "$PREFIX"
echo "[sphereos] removed $PREFIX"
