#pragma once
// Which picture the desktop shows. Wayland itself has no wallpaper protocol,
// so this reads the desktop configuration, first match wins:
//   1. ~/.config/sphereos/settings.conf   wallpaper = /path/photo.jpg
//      ("procedural" forces the built-in Golden Gate scene)
//   2. GNOME (GSettings org.gnome.desktop.background): picture-uri, or
//      picture-uri-dark when the colour scheme prefers dark; GNOME's
//      slideshow .xml files give their first picture
//   3. KDE Plasma (plasma-org.kde.plasma.desktop-appletsrc, Image=)
// An empty path means the procedural scene.
#include "sphere/settings.h"
#include <string>

namespace sphere {

struct Wallpaper {
    std::string path;     // image file, "" = procedural
    std::string source;   // "sphereos", "gnome", "kde", "default" (for logs)
    bool operator==(const Wallpaper& o) const { return path == o.path; }
};

Wallpaper resolveWallpaper(const Settings& s);

} // namespace sphere
