// Other apps' tray icons (Discord, Steam, Telegram, Nextcloud...) in the menu bar, monochrome like macOS's
// menu bar extras. Apps announce them with the StatusNotifierItem protocol (org.kde.StatusNotifierItem,
// which libappindicator / libayatana-appindicator, Qt, Electron and KDE apps speak): the shell is the
// org.kde.StatusNotifierWatcher of the session, or, where something else already is (GNOME's AppIndicator
// extension), a host registered with that one. Menus come over com.canonical.dbusmenu.
#pragma once

#include "gfx/renderer.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shell {

struct TrayEntry {
    std::string label;
    int id = 0;
    bool separator = false, header = false, enabled = true, checked = false;
};

class Tray {
public:
    Tray();
    ~Tray();

    void start();
    // true once after the items or their icons changed (redraw)
    bool changed();

    struct Item {
        std::string key;      // "busname/object/path"
        std::string title;
        bool attention = false;   // NeedsAttention
        bool hasMenu = false;
    };
    // the items to show (Passive ones are hidden), in the order they registered
    std::vector<Item> items() const;

    // the item's icon in `c`: its own shape as a mask (a coloured tile icon becomes the logo cut out of it)
    void drawIcon(gfx::Renderer& r, const std::string& key, const Rect& f, Color c);

    void activate(const std::string& key, int x, int y);
    // the item's dbusmenu, read asynchronously; `done` gets nothing when it has none
    void menu(const std::string& key, std::function<void(std::vector<TrayEntry>)> done);
    void menuEvent(const std::string& key, int id);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace shell
