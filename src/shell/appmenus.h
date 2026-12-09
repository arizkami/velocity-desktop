// Menus for other apps' windows (not SphereOS's own, which send theirs over IPC).
//
// The compositor (wlr-foreign-toplevel) tells which window is active and its
// app id. A GTK app (GApplication) owns that id on the session bus and exports
// its actions (org.gtk.Actions: about, preferences, quit, new-window...) and,
// when it has one, its menu bar (org.gtk.Menus); both are read on a worker
// thread and turned into SphereOS menus. Every app also gets the standard
// app / File / Window menus, which act on its windows through the compositor.
#pragma once

#include "platform/wayland.h"
#include "sphere/app.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shell {

class AppMenus {
public:
    AppMenus();
    ~AppMenus();

    struct Info { std::string name, icon; };   // display name, icon file ("" = none)
    Info info(const std::string& appId);

    // The menus for the active window `act`: the app menu (titled with the app's
    // name) first. MenuEntry::action is an index + 1 into `fns`.
    std::vector<sphere::Menu> build(platform::Display& dpy, const platform::ForeignToplevel& act,
                                    std::vector<std::function<void()>>& fns);

    // Reads the app's D-Bus menus/actions (again) in the background.
    void probe(const std::string& appId);
    // Takes finished probes in; true if any menus changed (redraw).
    bool poll();

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace shell
