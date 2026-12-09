#include "sphere/wallpaper.h"
#include "sphere/sysinfo.h"
#include <cstdlib>
#include <fstream>
#include <gio/gio.h>
#include <unistd.h>

namespace sphere {

static bool readable(const std::string& p) { return !p.empty() && access(p.c_str(), R_OK) == 0; }

static std::string fromUri(const std::string& uri) {
    if (uri.rfind("file://", 0) != 0) return uri;   // plain path
    gchar* p = g_filename_from_uri(uri.c_str(), nullptr, nullptr);
    std::string r = p ? p : "";
    g_free(p);
    return r;
}

// GNOME slideshow / day-night .xml: the first <file> that is an image
static std::string firstXmlPicture(const std::string& xml) {
    std::ifstream f(xml);
    std::string t((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    for (size_t p = 0; (p = t.find("<file", p)) != std::string::npos;) {
        size_t gt = t.find('>', p), end = t.find("</file>", p);
        if (gt == std::string::npos || end == std::string::npos) break;
        std::string v = t.substr(gt + 1, end - gt - 1);
        size_t a = v.find_first_not_of(" \t\r\n"), b = v.find_last_not_of(" \t\r\n");
        if (a != std::string::npos && v.find('<') == std::string::npos) {
            v = v.substr(a, b - a + 1);
            if (readable(v)) return v;
        }
        p = end + 7;
    }
    return "";
}

static GSettings* gsettings(const char* schema) {
    GSettingsSchemaSource* src = g_settings_schema_source_get_default();
    if (!src) return nullptr;
    GSettingsSchema* sc = g_settings_schema_source_lookup(src, schema, TRUE);
    if (!sc) return nullptr;   // not installed: g_settings_new() would abort
    g_settings_schema_unref(sc);
    return g_settings_new(schema);
}

static std::string gstr(GSettings* s, const char* key) {
    GSettingsSchema* sc = nullptr;
    g_object_get(s, "settings-schema", &sc, nullptr);
    bool has = sc && g_settings_schema_has_key(sc, key);
    if (sc) g_settings_schema_unref(sc);
    if (!has) return "";
    gchar* v = g_settings_get_string(s, key);
    std::string r = v ? v : "";
    g_free(v);
    return r;
}

static std::string gnomeWallpaper() {
    // kept for the life of the process: reads go through dconf, which notices
    // changes by itself, so polling this picks up a new wallpaper
    static GSettings* bg = gsettings("org.gnome.desktop.background");
    static GSettings* ui = gsettings("org.gnome.desktop.interface");
    if (!bg) return "";
    if (gstr(bg, "picture-options") == "none") return "";
    bool dark = ui && gstr(ui, "color-scheme") == "prefer-dark";
    std::string uri = dark ? gstr(bg, "picture-uri-dark") : "";
    if (uri.empty()) uri = gstr(bg, "picture-uri");
    std::string p = fromUri(uri);
    if (p.size() > 4 && p.compare(p.size() - 4, 4, ".xml") == 0) p = firstXmlPicture(p);
    return readable(p) ? p : "";
}

static std::string kdeWallpaper() {
    const char* x = getenv("XDG_CONFIG_HOME");
    std::string cfg = (x && *x ? std::string(x) : sysinfo::homeDir() + "/.config") +
                      "/plasma-org.kde.plasma.desktop-appletsrc";
    std::ifstream f(cfg);
    std::string line, found;
    while (std::getline(f, line))
        if (line.rfind("Image=", 0) == 0) found = fromUri(line.substr(6));
    if (!found.empty() && found.back() == '/') return "";   // a wallpaper package dir, not a file
    return readable(found) ? found : "";
}

Wallpaper resolveWallpaper(const Settings& s) {
    std::string own = s.str("wallpaper");
    if (own == "procedural") return {"", "sphereos"};
    own = fromUri(own);
    if (readable(own)) return {own, "sphereos"};
    if (std::string g = gnomeWallpaper(); !g.empty()) return {g, "gnome"};
    if (std::string k = kdeWallpaper(); !k.empty()) return {k, "kde"};
    return {"", "default"};
}

} // namespace sphere
