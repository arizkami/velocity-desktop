#!/usr/bin/env python3
# A StatusNotifierItem for testing the menu bar's tray (headless only):
#   tray-item.py tile|shape|name:ICON [STATUS]
# tile  = a blue disc with a white glyph (as Telegram / Discord draw theirs)
# shape = a coloured star with no tile (alpha is the icon)
# name:ICON = IconName from the icon theme
# It has a dbusmenu (a check item, a submenu, a disabled item, Quit) and prints the ids clicked.
import math, os, sys
import gi
gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib

kind = sys.argv[1] if len(sys.argv) > 1 else "tile"
status = sys.argv[2] if len(sys.argv) > 2 else "Active"
N = 32

def pixmap():
    px = bytearray()
    for y in range(N):
        for x in range(N):
            cx, cy = x + 0.5 - N / 2, y + 0.5 - N / 2
            a = r = g = b = 0
            if kind == "tile":
                if math.hypot(cx, cy) <= N / 2 - 1:
                    a, r, g, b = 255, 40, 150, 220
                    # a white triangle (paper plane-ish)
                    if -8 <= cx <= 8 and abs(cy) <= (8 - cx) * 0.55 and cx > -8:
                        r = g = b = 255
            else:
                ang = math.atan2(cy, cx)
                rad = 6 + 8 * (0.5 + 0.5 * math.cos(5 * ang))
                if math.hypot(cx, cy) <= rad:
                    a, r, g, b = 255, 230, 80 + int(4 * x), 40
            px += bytes([a, r, g, b])
    return [(N, N, bytes(px))]

ITEM_XML = """<node><interface name='org.kde.StatusNotifierItem'>
<property name='Category' type='s' access='read'/><property name='Id' type='s' access='read'/>
<property name='Title' type='s' access='read'/><property name='Status' type='s' access='read'/>
<property name='IconName' type='s' access='read'/><property name='IconPixmap' type='a(iiay)' access='read'/>
<property name='ItemIsMenu' type='b' access='read'/><property name='Menu' type='o' access='read'/>
<method name='Activate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>
<signal name='NewIcon'/><signal name='NewStatus'><arg type='s'/></signal>
</interface></node>"""

MENU_XML = """<node><interface name='com.canonical.dbusmenu'>
<method name='GetLayout'><arg type='i' direction='in'/><arg type='i' direction='in'/><arg type='as' direction='in'/>
<arg type='u' direction='out'/><arg type='(ia{sv}av)' direction='out'/></method>
<method name='AboutToShow'><arg type='i' direction='in'/><arg type='b' direction='out'/></method>
<method name='Event'><arg type='i' direction='in'/><arg type='s' direction='in'/><arg type='v' direction='in'/><arg type='u' direction='in'/></method>
</interface></node>"""

checked = [True]

def layout():
    def n(i, props, kids=()):
        return GLib.Variant("(ia{sv}av)", (i, {k: (GLib.Variant("s", v) if isinstance(v, str) else GLib.Variant("b", v)
                                                    if isinstance(v, bool) else GLib.Variant("i", v)) for k, v in props.items()},
                                           list(kids)))
    kids = [
        n(1, {"label": "Open Test _App"}),
        n(2, {"type": "separator"}),
        n(3, {"label": "Do Not Disturb", "toggle-type": "checkmark", "toggle-state": 1 if checked[0] else 0}),
        n(4, {"label": "Status", "children-display": "submenu"},
          [n(41, {"label": "Online", "toggle-type": "radio", "toggle-state": 1}),
           n(42, {"label": "Away", "toggle-type": "radio", "toggle-state": 0})]),
        n(5, {"label": "Hidden", "visible": False}),
        n(6, {"label": "Unavailable", "enabled": False}),
        n(7, {"type": "separator"}),
        n(8, {"label": "_Quit"}),
    ]
    return n(0, {"children-display": "submenu"}, kids)

def item_get(conn, sender, path, iface, prop):
    return {
        "Category": GLib.Variant("s", "ApplicationStatus"),
        "Id": GLib.Variant("s", "tray-test-" + kind),
        "Title": GLib.Variant("s", "Tray Test"),
        "Status": GLib.Variant("s", status),
        "IconName": GLib.Variant("s", kind[5:] if kind.startswith("name:") else ""),
        "IconPixmap": GLib.Variant("a(iiay)", [] if kind.startswith("name:") else pixmap()),
        "ItemIsMenu": GLib.Variant("b", False),
        "Menu": GLib.Variant("o", "/MenuBar"),
    }.get(prop)

def item_call(conn, sender, path, iface, method, params, inv):
    print("activate", params.unpack(), flush=True)
    inv.return_value(None)

def menu_call(conn, sender, path, iface, method, params, inv):
    if method == "GetLayout":
        inv.return_value(GLib.Variant.new_tuple(GLib.Variant("u", 1), layout()))
    elif method == "AboutToShow":
        inv.return_value(GLib.Variant("(b)", (False,)))
    elif method == "Event":
        i, ev, _, _ = params.unpack()
        print("event", i, ev, flush=True)
        if i == 3:
            checked[0] = not checked[0]
        inv.return_value(None)
        if i == 8:
            loop.quit()
    else:
        inv.return_dbus_error("org.freedesktop.DBus.Error.UnknownMethod", method)

bus = Gio.bus_get_sync(Gio.BusType.SESSION)
bus.register_object("/StatusNotifierItem", Gio.DBusNodeInfo.new_for_xml(ITEM_XML).interfaces[0], item_call, item_get, None)
bus.register_object("/MenuBar", Gio.DBusNodeInfo.new_for_xml(MENU_XML).interfaces[0], menu_call, None, None)
name = "org.kde.StatusNotifierItem-%d-1" % os.getpid()
Gio.bus_own_name_on_connection(bus, name, Gio.BusNameOwnerFlags.NONE, None, None)

def register():
    try:
        bus.call_sync("org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher",
                      "RegisterStatusNotifierItem", GLib.Variant("(s)", (name,)), None, Gio.DBusCallFlags.NONE, 2000, None)
        print("registered", name, flush=True)
        return False
    except GLib.Error:
        return True   # no watcher yet: try again

GLib.timeout_add(300, register)
loop = GLib.MainLoop()
loop.run()
