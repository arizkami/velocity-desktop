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
service=/usr/share/dbus-1/services/org.freedesktop.impl.portal.desktop.sphere.service
if [ -f "$service" ] && grep -q "^Exec=$PREFIX/bin/sphere-files" "$service"; then
  rm -f "$service" /usr/share/xdg-desktop-portal/portals/sphere.portal
fi
xdpw=/etc/xdg/xdg-desktop-portal-wlr/SphereOS
if [ -f "$xdpw" ] && grep -q "^chooser_cmd=$PREFIX/bin/sphere-shell" "$xdpw"; then rm -f "$xdpw"; fi
rm -rf "$PREFIX"
echo "[sphereos] removed $PREFIX"
