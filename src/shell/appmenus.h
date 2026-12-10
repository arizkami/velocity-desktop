// Menus for other apps' windows (not SphereOS's own, which send theirs over IPC).
//
// The compositor (wlr-foreign-toplevel) tells which window is active and its
// app id. A GTK app (GApplication) owns that id on the session bus and exports
// its actions (org.gtk.Actions: about, preferences, quit, new-window...) and,
// when it has one, its menu bar (org.gtk.Menus); both are read on a worker
// thread and turned into SphereOS menus. Every app also gets the standard
// app / File / Window menus, which act on its windows through the compositor.
//
// Qt / KDE apps, Electron and Chromium (on X11) and GTK 3 apps with
// appmenu-gtk-module export theirs with com.canonical.dbusmenu and register
// them with com.canonical.AppMenu.Registrar, which the shell provides. The
// registration names a window id that means nothing on Wayland, so the menu
// is matched to the active window by the registering process (its pid against
// the window's app id, the desktop file it was launched from, its executable).
#pragma once

#include "platform/wayland.h"
#include "sphere/app.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shell {

// sphere-compositor's control FIFO (shell.cpp): "layout N", "key ctrl+c"; false without one (labwc)
bool compositorCtl(const std::string& line);
bool compositorCtlAvailable();

class AppMenus {
public:
    AppMenus();
    ~AppMenus();

    struct Info { std::string name, icon, desktopId; };   // display name, icon file ("" = none), desktop entry
    Info info(const std::string& appId);

    // The menus for the active window `act`: the app menu (titled with the app's
    // name) first. MenuEntry::action is an index + 1 into `fns`.
    std::vector<sphere::Menu> build(platform::Display& dpy, const platform::ForeignToplevel& act,
                                    std::vector<std::function<void()>>& fns);

    // Provides com.canonical.AppMenu.Registrar on the session bus.
    void startRegistrar();

    // Reads the app's D-Bus menus/actions (again) in the background.
    void probe(const std::string& appId);
    // Takes finished probes in; true if any menus changed (redraw).
    bool poll();

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace shell
