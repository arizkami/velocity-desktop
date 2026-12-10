#include "shell/appmenus.h"
#include "sphere/appindex.h"

#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <map>
#include <mutex>
#include <set>
#include <chrono>
#include <thread>

namespace shell {

using sphere::Menu;
using sphere::MenuEntry;
using platform::ForeignToplevel;

namespace {

using VarPtr = std::shared_ptr<GVariant>;
VarPtr keep(GVariant* v) { return v ? VarPtr(g_variant_ref_sink(v), g_variant_unref) : nullptr; }

struct GtkItem {
    std::string label, action;   // "app.quit", "win.find"
    VarPtr target;
    bool separator = false, header = false;
    // dbusmenu items (Qt, KDE, Electron...): their id, state as the app reports it
    int dbusId = -1;
    bool enabled = true;
    int toggle = -1;             // -1 none, 0 off, 1 on
    std::string shortcut;        // "⌃⇧S"
};
struct GtkMenu { std::string title; std::vector<GtkItem> items; };

// what a probe found out about one app
struct Probe {
    std::string appId;
    std::string bus, path, winPath;               // "" = not a GApplication on the bus
    std::map<std::string, bool> appActions, winActions;   // name -> enabled
    std::map<std::string, bool> toggles;          // "app.x"/"win.x" with a boolean state
    std::vector<GtkMenu> menubar;
    std::string dmBus, dmPath;                    // menus from com.canonical.dbusmenu (menubar items carry dbusId)
    bool chromium = false;                        // Electron / Chromium (View > Reload)
    std::vector<std::pair<std::string, std::string>> desktopActions;   // the desktop entry's actions: id, name
};

// a window's menu registered with com.canonical.AppMenu.Registrar
struct Reg {
    uint32_t window = 0;
    std::string sender, path;
    int pid = 0;
    uint64_t seq = 0;
};

// what a probe is given: the app, how to recognise its processes, the registered menus
struct ProbeIn {
    std::string appId, desktopId;
    std::vector<Reg> regs;
};

std::string objectPath(const std::string& appId) {
    std::string p = "/";
    for (char c : appId) p += c == '.' ? '/' : c == '-' ? '_' : c;
    return p;
}

// "_File" -> "File", "Save __As" -> "Save _As"
std::string mnemonicLess(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '_') {
            if (i + 1 < s.size() && s[i + 1] == '_') { o += '_'; i++; }
            continue;
        }
        o += s[i];
    }
    return o;
}

// "<Primary><Shift>s" -> "⌃⇧S"; dbusmenu's [["Control","Shift","s"]] goes through the same table
std::string keyGlyphs(const std::vector<std::string>& mods, std::string key) {
    std::string o;
    for (auto& m : mods) {
        std::string l = m;
        for (char& c : l) c = (char)tolower((unsigned char)c);
        o += l == "control" || l == "primary" || l == "ctrl" ? "⌃" : l == "shift" ? "⇧" : l == "alt" || l == "mod1" ? "⌥"
           : l == "super" || l == "meta" ? "⌘" : "";
    }
    static const std::map<std::string, std::string> names = {
        {"Return", "↩"}, {"Delete", "⌦"}, {"BackSpace", "⌫"}, {"Escape", "⎋"}, {"Tab", "⇥"}, {"Left", "←"},
        {"Right", "→"}, {"Up", "↑"}, {"Down", "↓"}, {"plus", "+"}, {"minus", "-"}, {"equal", "="}, {"comma", ","},
        {"period", "."}, {"slash", "/"}, {"space", "Space"}, {"Page_Up", "⇞"}, {"Page_Down", "⇟"}, {"Home", "↖"}, {"End", "↘"}};
    if (auto it = names.find(key); it != names.end()) key = it->second;
    else if (key.size() == 1 && ((unsigned char)key[0] < 0x20 || key[0] == 0x7f)) {
        // Chrome names some keys by the character they type: Shift+Esc, Ctrl+Shift+Delete
        switch (key[0]) {
        case 0x1b: key = "⎋"; break;
        case 0x7f: key = "⌦"; break;
        case 0x08: key = "⌫"; break;
        case '\t': key = "⇥"; break;
        case '\r': case '\n': key = "↩"; break;
        default: key.clear();
        }
    } else if (key.size() == 1) key[0] = (char)toupper((unsigned char)key[0]);
    return key.empty() ? "" : o + key;
}
std::string accelText(const std::string& accel) {
    std::vector<std::string> mods;
    size_t i = 0;
    while (i < accel.size() && accel[i] == '<') {
        size_t e = accel.find('>', i);
        if (e == std::string::npos) break;
        mods.push_back(accel.substr(i + 1, e - i - 1));
        i = e + 1;
    }
    return keyGlyphs(mods, accel.substr(i));
}

GVariant* callSync(GDBusConnection* bus, const std::string& name, const std::string& path, const char* iface,
                   const char* method, GVariant* args, const char* type) {
    GError* e = nullptr;
    GVariant* r = g_dbus_connection_call_sync(bus, name.c_str(), path.c_str(), iface, method, args,
                                              type ? G_VARIANT_TYPE(type) : nullptr, G_DBUS_CALL_FLAGS_NO_AUTO_START, 600,
                                              nullptr, &e);
    if (e) g_error_free(e);
    return r;
}

void describeActions(GDBusConnection* bus, Probe& p, const std::string& path, const char* prefix,
                     std::map<std::string, bool>& out) {
    GVariant* r = callSync(bus, p.bus, path, "org.gtk.Actions", "DescribeAll", nullptr, "(a{s(bgav)})");
    if (!r) return;
    GVariant* dict = g_variant_get_child_value(r, 0);
    GVariantIter it;
    g_variant_iter_init(&it, dict);
    const char* name;
    gboolean enabled;
    const char* sig;
    GVariant* state;
    while (g_variant_iter_next(&it, "{&s(b&g@av)}", &name, &enabled, &sig, &state)) {
        out[name] = enabled;
        if (g_variant_n_children(state) == 1) {
            GVariant* boxed = g_variant_get_child_value(state, 0);
            GVariant* v = g_variant_get_variant(boxed);
            if (g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN))
                p.toggles[std::string(prefix) + name] = g_variant_get_boolean(v);
            g_variant_unref(v);
            g_variant_unref(boxed);
        }
        g_variant_unref(state);
    }
    g_variant_unref(dict);
    g_variant_unref(r);
}

// org.gtk.Menus: groups of menus, items referring to sections and submenus by (group, menu)
struct MenuStore {
    std::map<std::pair<guint32, guint32>, std::vector<GVariant*>> menus;   // item dicts (a{sv})
    ~MenuStore() {
        for (auto& [k, v] : menus)
            for (GVariant* x : v) g_variant_unref(x);
    }
    bool load(GDBusConnection* bus, const Probe& p, const std::string& path, std::vector<guint32> groups) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("au"));
        for (guint32 g : groups) g_variant_builder_add(&b, "u", g);
        GVariant* r = callSync(bus, p.bus, path, "org.gtk.Menus", "Start", g_variant_new("(au)", &b), "(a(uuaa{sv}))");
        if (!r) return false;
        GVariant* arr = g_variant_get_child_value(r, 0);
        GVariantIter it;
        g_variant_iter_init(&it, arr);
        guint32 grp, men;
        GVariant* items;
        while (g_variant_iter_next(&it, "(uu@aa{sv})", &grp, &men, &items)) {
            auto& v = menus[{grp, men}];
            for (gsize i = 0; i < g_variant_n_children(items); i++) v.push_back(g_variant_get_child_value(items, i));
            g_variant_unref(items);
        }
        g_variant_unref(arr);
        g_variant_unref(r);
        GVariantBuilder e;
        g_variant_builder_init(&e, G_VARIANT_TYPE("au"));
        for (guint32 g : groups) g_variant_builder_add(&e, "u", g);
        if (GVariant* x = callSync(bus, p.bus, path, "org.gtk.Menus", "End", g_variant_new("(au)", &e), nullptr))
            g_variant_unref(x);
        return true;
    }
    static bool link(GVariant* item, const char* key, guint32& g, guint32& m) {
        GVariant* v = g_variant_lookup_value(item, key, G_VARIANT_TYPE("(uu)"));
        if (!v) return false;
        g_variant_get(v, "(uu)", &g, &m);
        g_variant_unref(v);
        return true;
    }
    static std::string str(GVariant* item, const char* key) {
        GVariant* v = g_variant_lookup_value(item, key, G_VARIANT_TYPE_STRING);
        if (!v) return "";
        std::string s = g_variant_get_string(v, nullptr);
        g_variant_unref(v);
        return s;
    }
    // groups referenced but not loaded yet
    std::vector<guint32> missing() const {
        std::set<guint32> have, need;
        for (auto& [k, v] : menus) {
            have.insert(k.first);
            for (GVariant* it : v) {
                guint32 g, m;
                if (link(it, ":section", g, m) || link(it, ":submenu", g, m)) need.insert(g);
            }
        }
        std::vector<guint32> out;
        for (guint32 g : need)
            if (!have.count(g)) out.push_back(g);
        return out;
    }
    // a menu's items, sections inlined (separated), deeper submenus as a header + their items
    void flatten(std::pair<guint32, guint32> key, std::vector<GtkItem>& out, int depth) const {
        auto it = menus.find(key);
        if (it == menus.end() || depth > 4) return;
        for (GVariant* item : it->second) {
            guint32 g, m;
            if (link(item, ":section", g, m)) {
                if (!out.empty() && !out.back().separator) out.push_back({"", "", nullptr, true});
                std::string lbl = str(item, "label");
                if (!lbl.empty()) out.push_back({mnemonicLess(lbl), "", nullptr, false, true});
                flatten({g, m}, out, depth + 1);
                continue;
            }
            if (link(item, ":submenu", g, m)) {
                out.push_back({mnemonicLess(str(item, "label")), "", nullptr, false, true});
                flatten({g, m}, out, depth + 1);
                continue;
            }
            GtkItem gi;
            gi.label = mnemonicLess(str(item, "label"));
            gi.action = str(item, "action");
            gi.target = keep(g_variant_lookup_value(item, "target", nullptr));
            gi.shortcut = accelText(str(item, "accel"));
            if (!gi.label.empty()) out.push_back(gi);
        }
        while (!out.empty() && out.back().separator) out.pop_back();
    }
};

void readMenubar(GDBusConnection* bus, Probe& p) {
    std::string path = p.path + "/menus/menubar";
    MenuStore st;
    if (!st.load(bus, p, path, {0})) return;
    for (int round = 0; round < 4; round++) {
        auto miss = st.missing();
        if (miss.empty() || !st.load(bus, p, path, miss)) break;
    }
    auto top = st.menus.find({0, 0});
    if (top == st.menus.end()) return;
    std::vector<GtkItem> tops;
    // the menubar's items are submenus (File, Edit...), possibly inside sections
    std::function<void(std::pair<guint32, guint32>)> walk = [&](std::pair<guint32, guint32> key) {
        auto it = st.menus.find(key);
        if (it == st.menus.end()) return;
        for (GVariant* item : it->second) {
            guint32 g, m;
            if (MenuStore::link(item, ":submenu", g, m)) {
                GtkMenu gm;
                gm.title = mnemonicLess(MenuStore::str(item, "label"));
                st.flatten({g, m}, gm.items, 0);
                if (!gm.title.empty() && !gm.items.empty()) p.menubar.push_back(std::move(gm));
            } else if (MenuStore::link(item, ":section", g, m)) {
                walk({g, m});
            }
        }
    };
    walk({0, 0});
}

// <path>/window/N: GtkApplicationWindow's "win." actions. Which one belongs to
// the active toplevel isn't known on Wayland; the newest window is used.
std::string newestWindow(GDBusConnection* bus, const Probe& p) {
    GVariant* r = callSync(bus, p.bus, p.path + "/window", "org.freedesktop.DBus.Introspectable", "Introspect", nullptr, "(s)");
    if (!r) return "";
    const char* xml;
    g_variant_get(r, "(&s)", &xml);
    long best = -1;
    std::string s = xml;
    for (size_t pos = 0; (pos = s.find("<node name=\"", pos)) != std::string::npos;) {
        pos += 12;
        long n = atol(s.c_str() + pos);
        if (n > best) best = n;
    }
    g_variant_unref(r);
    return best >= 0 ? p.path + "/window/" + std::to_string(best) : "";
}

// ------------------------------------------------------------ com.canonical.dbusmenu
// GetLayout's node: (id, properties, children as variants of the same)
void dmItems(GVariant* node, std::vector<GtkItem>& out, int depth) {
    GVariant* kids = g_variant_get_child_value(node, 2);
    for (gsize i = 0; i < g_variant_n_children(kids); i++) {
        GVariant* boxed = g_variant_get_child_value(kids, i);
        GVariant* ch = g_variant_get_variant(boxed);
        gint32 id;
        GVariant* props;
        g_variant_get(ch, "(i@a{sv}@av)", &id, &props, nullptr);
        auto str = [&](const char* k) {
            const char* v = nullptr;
            return g_variant_lookup(props, k, "&s", &v) && v ? std::string(v) : std::string();
        };
        gboolean b = TRUE;
        bool visible = !g_variant_lookup(props, "visible", "b", &b) || b;
        if (visible) {
            if (str("type") == "separator") {
                if (!out.empty() && !out.back().separator) out.push_back({"", "", nullptr, true});
            } else if (str("children-display") == "submenu") {
                GtkItem h;
                h.label = mnemonicLess(str("label"));
                h.header = true;
                size_t at = out.size();
                if (depth < 4) dmItems(ch, out, depth + 1);
                if (out.size() > at) out.insert(out.begin() + (long)at, h);   // empty submenus are left out
            } else {
                GtkItem gi;
                gi.label = mnemonicLess(str("label"));
                gi.dbusId = id;
                gi.enabled = !g_variant_lookup(props, "enabled", "b", &b) || b;
                std::string tt = str("toggle-type");
                gint32 ts = 0;
                if (!tt.empty()) gi.toggle = g_variant_lookup(props, "toggle-state", "i", &ts) && ts == 1 ? 1 : 0;
                if (GVariant* sc = g_variant_lookup_value(props, "shortcut", G_VARIANT_TYPE("aas"))) {
                    if (g_variant_n_children(sc) > 0) {
                        GVariant* first = g_variant_get_child_value(sc, 0);
                        gsize n = 0;
                        const gchar** keys = g_variant_get_strv(first, &n);
                        if (n > 0) {
                            std::vector<std::string> mods(keys, keys + n - 1);
                            gi.shortcut = keyGlyphs(mods, keys[n - 1]);
                        }
                        g_free(keys);
                        g_variant_unref(first);
                    }
                    g_variant_unref(sc);
                }
                if (!gi.label.empty()) out.push_back(gi);
            }
        }
        g_variant_unref(props);
        g_variant_unref(ch);
        g_variant_unref(boxed);
    }
    g_variant_unref(kids);
    while (!out.empty() && out.back().separator) out.pop_back();
}

GVariant* dmLayout(GDBusConnection* bus, const std::string& name, const std::string& path) {
    const gchar* none[] = {nullptr};
    GVariant* r = callSync(bus, name, path, "com.canonical.dbusmenu", "GetLayout", g_variant_new("(ii^as)", 0, -1, none),
                           "(u(ia{sv}av))");
    if (!r) return nullptr;
    GVariant* layout = g_variant_get_child_value(r, 1);
    g_variant_unref(r);
    return layout;
}

void dmAboutToShow(GDBusConnection* bus, const std::string& name, const std::string& path, gint32 id) {
    if (GVariant* r = callSync(bus, name, path, "com.canonical.dbusmenu", "AboutToShow", g_variant_new("(i)", id), nullptr))
        g_variant_unref(r);
}

bool readDbusMenu(GDBusConnection* bus, Probe& p, const std::string& name, const std::string& path) {
    dmAboutToShow(bus, name, path, 0);
    GVariant* layout = dmLayout(bus, name, path);
    if (!layout) return false;
    // menus fill themselves in when about to be shown (Qt, Chromium): ask each, then read again
    GVariant* kids = g_variant_get_child_value(layout, 2);
    gsize n = std::min<gsize>(g_variant_n_children(kids), 16);
    for (gsize i = 0; i < n; i++) {
        GVariant* boxed = g_variant_get_child_value(kids, i);
        GVariant* ch = g_variant_get_variant(boxed);
        gint32 id;
        g_variant_get(ch, "(i@a{sv}@av)", &id, nullptr, nullptr);
        dmAboutToShow(bus, name, path, id);
        g_variant_unref(ch);
        g_variant_unref(boxed);
    }
    g_variant_unref(kids);
    if (GVariant* again = dmLayout(bus, name, path)) {
        g_variant_unref(layout);
        layout = again;
    }
    // the root's children are the menu bar's menus
    kids = g_variant_get_child_value(layout, 2);
    for (gsize i = 0; i < g_variant_n_children(kids); i++) {
        GVariant* boxed = g_variant_get_child_value(kids, i);
        GVariant* ch = g_variant_get_variant(boxed);
        GVariant* props = g_variant_get_child_value(ch, 1);
        const char* lbl = nullptr;
        gboolean vis = TRUE;
        bool visible = !g_variant_lookup(props, "visible", "b", &vis) || vis;
        GtkMenu gm;
        if (g_variant_lookup(props, "label", "&s", &lbl) && lbl) gm.title = mnemonicLess(lbl);
        if (visible) dmItems(ch, gm.items, 0);
        if (!gm.title.empty() && !gm.items.empty()) p.menubar.push_back(std::move(gm));
        g_variant_unref(props);
        g_variant_unref(ch);
        g_variant_unref(boxed);
    }
    g_variant_unref(kids);
    g_variant_unref(layout);
    if (p.menubar.empty()) return false;
    p.dmBus = name;
    p.dmPath = path;
    return true;
}

// ------------------------------------------------------------ which process is the app
std::string lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
std::string baseName(const std::string& s) {
    auto b = s.substr(s.rfind('/') == std::string::npos ? 0 : s.rfind('/') + 1);
    if (b.size() > 8 && b.compare(b.size() - 8, 8, ".desktop") == 0) b.resize(b.size() - 8);
    return lower(b);
}
std::string readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// names a process goes by: its command, executable, argv[0], the desktop file it was launched from
std::set<std::string> processKeys(int pid) {
    std::set<std::string> k;
    std::string base = "/proc/" + std::to_string(pid);
    std::string comm = readFile(base + "/comm");
    while (!comm.empty() && comm.back() == '\n') comm.pop_back();
    if (!comm.empty()) k.insert(lower(comm));
    std::error_code ec;
    auto exe = std::filesystem::read_symlink(base + "/exe", ec);
    if (!ec) k.insert(baseName(exe.string()));
    std::string cmd = readFile(base + "/cmdline");
    if (!cmd.empty()) k.insert(baseName(cmd.c_str()));
    std::string env = readFile(base + "/environ");
    for (size_t i = 0; i < env.size();) {
        const char* e = env.c_str() + i;
        size_t len = strlen(e);
        for (const char* var : {"GIO_LAUNCHED_DESKTOP_FILE=", "BAMF_DESKTOP_FILE_HINT=", "SNAP_NAME=", "FLATPAK_ID="})
            if (!strncmp(e, var, strlen(var))) k.insert(baseName(e + strlen(var)));
        i += len + 1;
    }
    k.erase("");
    return k;
}

// names the app goes by: its app id, desktop id, the desktop entry's executable and window class
std::set<std::string> appKeys(const ProbeIn& in) {
    std::set<std::string> k;
    auto add = [&](std::string s) {
        s = baseName(s);
        if (s.empty()) return;
        k.insert(s);
        if (auto u = s.find('_'); u != std::string::npos) k.insert(s.substr(u + 1));   // snap: firefox_firefox
        if (auto d = s.rfind('.'); d != std::string::npos && d + 1 < s.size()) k.insert(s.substr(d + 1));
    };
    add(in.appId);
    add(in.desktopId);
    if (!in.desktopId.empty())
        if (GDesktopAppInfo* di = g_desktop_app_info_new(in.desktopId.c_str())) {
            if (const char* exe = g_app_info_get_executable(G_APP_INFO(di))) {
                add(exe);
                // launcher scripts (/usr/bin/google-chrome-stable -> /opt/google/chrome/google-chrome):
                // the directory they live in names the real program (chrome)
                gchar* full = g_find_program_in_path(exe);
                std::error_code ec;
                auto real = std::filesystem::canonical(full ? full : exe, ec);
                g_free(full);
                if (!ec) {
                    add(real.string());
                    std::string dir = baseName(real.parent_path().string());
                    if (dir != "bin" && dir != "sbin" && dir != "usr" && dir != "local" && dir != "opt") k.insert(dir);
                }
            }
            if (const char* wm = g_desktop_app_info_get_startup_wm_class(di)) add(wm);
            g_object_unref(di);
        }
    return k;
}

bool sameApp(const std::set<std::string>& proc, const std::set<std::string>& app) {
    for (auto& a : app)
        for (auto& p : proc) {
            if (a == p) return true;
            // "brave" / "brave-browser", "google-chrome" / "google-chrome-stable"
            const std::string& s = a.size() < p.size() ? a : p;
            const std::string& l = a.size() < p.size() ? p : a;
            if (s.size() >= 4 && l.compare(0, s.size(), s) == 0 && (l[s.size()] == '-' || l[s.size()] == '.')) return true;
        }
    return false;
}

int namePid(GDBusConnection* bus, const std::string& name) {
    GVariant* r = callSync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                           "GetConnectionUnixProcessID", g_variant_new("(s)", name.c_str()), "(u)");
    guint32 pid = 0;
    if (r) { g_variant_get(r, "(u)", &pid); g_variant_unref(r); }
    return (int)pid;
}

// a GApplication whose bus name isn't the window's app id (gedit, older GTK 3 apps): the
// well-known names owned by the app's processes
std::string gappByProcess(GDBusConnection* bus, const std::set<std::string>& keys) {
    std::set<int> pids;
    std::error_code ec;
    uid_t me = getuid();
    for (auto& e : std::filesystem::directory_iterator("/proc", ec)) {
        std::string n = e.path().filename().string();
        if (n.empty() || !isdigit((unsigned char)n[0])) continue;
        struct stat st;
        if (stat(e.path().c_str(), &st) != 0 || st.st_uid != me) continue;
        if (sameApp(processKeys(atoi(n.c_str())), keys)) pids.insert(atoi(n.c_str()));
    }
    if (pids.empty()) return "";
    GVariant* r = callSync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "ListNames", nullptr, "(as)");
    if (!r) return "";
    GVariantIter* it;
    const char* name;
    std::string found;
    g_variant_get(r, "(as)", &it);
    while (found.empty() && g_variant_iter_next(it, "&s", &name))
        if (name[0] != ':' && strchr(name, '.') && pids.count(namePid(bus, name))) found = name;
    g_variant_iter_free(it);
    g_variant_unref(r);
    return found;
}

// Electron and Chromium apps ship their .pak files next to the executable
bool chromiumApp(const std::string& desktopId) {
    if (desktopId.empty()) return false;
    GDesktopAppInfo* di = g_desktop_app_info_new(desktopId.c_str());
    if (!di) return false;
    bool yes = false;
    if (const char* exe = g_app_info_get_executable(G_APP_INFO(di))) {
        gchar* full = g_find_program_in_path(exe);
        std::error_code ec;
        auto real = std::filesystem::canonical(full ? full : exe, ec);
        g_free(full);
        if (!ec) {
            auto dir = real.parent_path();
            yes = std::filesystem::exists(dir / "chrome_100_percent.pak", ec) || std::filesystem::exists(dir / "resources" / "app.asar", ec);
        }
    }
    g_object_unref(di);
    return yes;
}

Probe runProbe(const ProbeIn& in) {
    Probe p;
    p.appId = in.appId;
    p.chromium = chromiumApp(in.desktopId);
    if (!in.desktopId.empty())
        if (GDesktopAppInfo* di = g_desktop_app_info_new(in.desktopId.c_str())) {
            if (const gchar* const* acts = g_desktop_app_info_list_actions(di))
                for (; *acts; acts++) {
                    gchar* name = g_desktop_app_info_get_action_name(di, *acts);
                    if (name && *name) p.desktopActions.push_back({*acts, name});
                    g_free(name);
                }
            g_object_unref(di);
        }
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) return p;
    std::set<std::string> keys = appKeys(in);
    // 1. a GApplication named after the app id, or owned by the app's processes
    std::string gname;
    if (g_dbus_is_name(in.appId.c_str())) {
        GVariant* r = callSync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                               g_variant_new("(s)", in.appId.c_str()), "(b)");
        gboolean owned = false;
        if (r) { g_variant_get(r, "(b)", &owned); g_variant_unref(r); }
        if (owned) gname = in.appId;
    }
    if (gname.empty() && in.regs.empty()) gname = gappByProcess(bus, keys);
    if (!gname.empty()) {
        p.bus = gname;
        p.path = objectPath(gname);
        describeActions(bus, p, p.path, "app.", p.appActions);
        if (p.appActions.empty()) {   // not a GApplication after all
            p.bus.clear();
        } else {
            p.winPath = newestWindow(bus, p);
            if (!p.winPath.empty()) describeActions(bus, p, p.winPath, "win.", p.winActions);
            readMenubar(bus, p);
        }
    }
    // 2. a dbusmenu registered by one of the app's processes (the newest registration wins)
    if (p.menubar.empty()) {
        std::vector<Reg> mine;
        for (auto& r : in.regs)
            if (r.pid > 0 && sameApp(processKeys(r.pid), keys)) mine.push_back(r);
        std::sort(mine.begin(), mine.end(), [](const Reg& a, const Reg& b) { return a.seq > b.seq; });
        for (auto& r : mine)
            if (readDbusMenu(bus, p, r.sender, r.path)) break;
    }
    g_object_unref(bus);
    return p;
}

void dmEvent(const Probe& p, int id) {
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus || p.dmBus.empty()) {
        if (bus) g_object_unref(bus);
        return;
    }
    g_dbus_connection_call(bus, p.dmBus.c_str(), p.dmPath.c_str(), "com.canonical.dbusmenu", "Event",
                           g_variant_new("(isvu)", id, "clicked", g_variant_new_int32(0), (guint32)(g_get_real_time() / 1000)),
                           nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr, nullptr);
    g_object_unref(bus);
}

void activate(const Probe& p, const std::string& action, VarPtr target) {
    std::string path = action.rfind("app.", 0) == 0 ? p.path : action.rfind("win.", 0) == 0 ? p.winPath : "";
    if (path.empty() || p.bus.empty()) return;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) return;
    GVariantBuilder params, pd;
    g_variant_builder_init(&params, G_VARIANT_TYPE("av"));
    if (target) g_variant_builder_add(&params, "v", target.get());
    g_variant_builder_init(&pd, G_VARIANT_TYPE("a{sv}"));
    g_dbus_connection_call(bus, p.bus.c_str(), path.c_str(), "org.gtk.Actions", "Activate",
                           g_variant_new("(sava{sv})", action.c_str() + 4, &params, &pd), nullptr, G_DBUS_CALL_FLAGS_NONE,
                           2000, nullptr, nullptr, nullptr);
    g_object_unref(bus);
}

} // namespace

struct AppMenus::Impl {
    std::map<std::string, Probe> probes;
    // com.canonical.AppMenu.Registrar
    GDBusConnection* conn = nullptr;
    guint ownId = 0, objId = 0;
    std::vector<Reg> regs;
    uint64_t seq = 0;
    struct Watch { guint name = 0, signals = 0; };
    std::map<std::string, Watch> watches;          // per registering connection
    bool regsChanged = false;
    std::set<std::string> dirtySenders;            // their menus changed (LayoutUpdated...)
    std::string current;                           // the app whose menus are shown
    std::chrono::steady_clock::time_point lastProbe;
    // menus announced to the compositor with org_kde_kwin_appmenu (Chrome, Brave, Electron, Firefox
    // on Wayland), from its .appmenus file: "pid<TAB>service<TAB>path"
    std::vector<Reg> waylandRegs;
    std::string waylandText;
    std::map<std::string, guint> waylandSubs;      // dbusmenu signal subscriptions, per unique name
    std::chrono::steady_clock::time_point waylandChecked;
    void readWaylandMenus();
    void forget(const std::string& sender) {
        regs.erase(std::remove_if(regs.begin(), regs.end(), [&](const Reg& r) { return r.sender == sender; }), regs.end());
        auto w = watches.find(sender);
        if (w == watches.end()) return;
        if (w->second.name) g_bus_unwatch_name(w->second.name);
        if (w->second.signals && conn) g_dbus_connection_signal_unsubscribe(conn, w->second.signals);
        watches.erase(w);
        regsChanged = true;
    }
    struct Retry { int tries = 0; std::chrono::steady_clock::time_point at; };
    std::map<std::string, Retry> retries;   // apps not (yet) on the bus: a just-started app exports a moment later
    std::set<std::string> running;
    std::mutex mx;
    std::vector<Probe> done;
    // per app id: its Info with the English name ("Application" when nothing is known), and the
    // entry's Thai name ("" = none); info() picks the name of the language in use
    struct CachedInfo { Info inf; std::string nameTh; bool unknown = false; };
    std::map<std::string, CachedInfo> infos;
};

void AppMenus::Impl::readWaylandMenus() {
    const char* rt = getenv("XDG_RUNTIME_DIR");
    const char* wd = getenv("WAYLAND_DISPLAY");
    if (!rt || !*rt || !wd || !*wd || wd[0] == '/') return;
    std::string text = readFile(std::string(rt) + "/sphere-compositor-" + wd + ".appmenus");
    if (text == waylandText) return;
    waylandText = text;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) return;
    std::vector<Reg> regs;
    std::set<std::string> live;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        size_t a = line.find('\t'), b = a == std::string::npos ? a : line.find('\t', a + 1);
        if (b == std::string::npos) continue;
        Reg r;
        r.pid = atoi(line.c_str());
        std::string service = line.substr(a + 1, b - a - 1);
        r.path = line.substr(b + 1);
        if (service.empty() || !g_variant_is_object_path(r.path.c_str()) || !g_dbus_is_name(service.c_str())) continue;
        // the unique name: dbusmenu's change signals come from it
        r.sender = service;
        if (service[0] != ':') {
            GVariant* o = callSync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner",
                                   g_variant_new("(s)", service.c_str()), "(s)");
            if (!o) continue;   // not on the bus (yet): the next change of the file brings it
            const char* u;
            g_variant_get(o, "(&s)", &u);
            r.sender = u;
            g_variant_unref(o);
        }
        // the same window's earlier registration keeps its place; a new one is the newest
        auto old = std::find_if(waylandRegs.begin(), waylandRegs.end(),
                                [&](const Reg& w) { return w.sender == r.sender && w.path == r.path; });
        r.seq = old != waylandRegs.end() ? old->seq : ++seq;
        regs.push_back(r);
        live.insert(r.sender);
        if (!waylandSubs.count(r.sender))
            waylandSubs[r.sender] = g_dbus_connection_signal_subscribe(
                bus, r.sender.c_str(), "com.canonical.dbusmenu", nullptr, nullptr, nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
                [](GDBusConnection*, const gchar* snd, const gchar*, const gchar*, const gchar*, GVariant*, gpointer ud) {
                    static_cast<Impl*>(ud)->dirtySenders.insert(snd);
                },
                this, nullptr);
    }
    for (auto it = waylandSubs.begin(); it != waylandSubs.end();)
        if (!live.count(it->first)) {
            g_dbus_connection_signal_unsubscribe(bus, it->second);
            it = waylandSubs.erase(it);
        } else ++it;
    waylandRegs = std::move(regs);
    regsChanged = true;
    g_object_unref(bus);
}

AppMenus::AppMenus() : d_(std::make_unique<Impl>()) {}
AppMenus::~AppMenus() {
    for (auto& [s, w] : d_->watches) {
        if (w.name) g_bus_unwatch_name(w.name);
        if (w.signals && d_->conn) g_dbus_connection_signal_unsubscribe(d_->conn, w.signals);
    }
    if (d_->objId && d_->conn) g_dbus_connection_unregister_object(d_->conn, d_->objId);
    if (d_->ownId) g_bus_unown_name(d_->ownId);
    if (d_->conn) g_object_unref(d_->conn);
}

namespace {
const char* kRegistrarXml = R"(<node><interface name="com.canonical.AppMenu.Registrar">
  <method name="RegisterWindow"><arg type="u" name="windowId" direction="in"/><arg type="o" name="menuObjectPath" direction="in"/></method>
  <method name="UnregisterWindow"><arg type="u" name="windowId" direction="in"/></method>
  <method name="GetMenuForWindow"><arg type="u" name="windowId" direction="in"/><arg type="s" name="service" direction="out"/><arg type="o" name="menuObjectPath" direction="out"/></method>
  <signal name="WindowRegistered"><arg type="u" name="windowId"/><arg type="s" name="service"/><arg type="o" name="menuObjectPath"/></signal>
  <signal name="WindowUnregistered"><arg type="u" name="windowId"/></signal>
</interface></node>)";
} // namespace

void AppMenus::startRegistrar() {
    if (d_->ownId) return;
    Impl* d = d_.get();
    static GDBusInterfaceVTable vt = {
        [](GDBusConnection* c, const gchar* sender, const gchar*, const gchar*, const gchar* method, GVariant* params,
           GDBusMethodInvocation* inv, gpointer ud) {
            Impl* d = static_cast<Impl*>(ud);
            if (!strcmp(method, "RegisterWindow")) {
                guint32 win;
                const char* path;
                g_variant_get(params, "(u&o)", &win, &path);
                d->regs.erase(std::remove_if(d->regs.begin(), d->regs.end(),
                                             [&](const Reg& r) { return r.sender == sender && r.window == win; }),
                              d->regs.end());
                Reg r;
                r.window = win;
                r.sender = sender;
                r.path = path;
                r.pid = namePid(c, sender);
                r.seq = ++d->seq;
                d->regs.push_back(r);
                if (!d->watches.count(sender)) {
                    Impl::Watch w;
                    w.name = g_bus_watch_name_on_connection(
                        c, sender, G_BUS_NAME_WATCHER_FLAGS_NONE, nullptr,
                        [](GDBusConnection*, const gchar* name, gpointer ud) { static_cast<Impl*>(ud)->forget(name); }, d, nullptr);
                    w.signals = g_dbus_connection_signal_subscribe(
                        c, sender, "com.canonical.dbusmenu", nullptr, nullptr, nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
                        [](GDBusConnection*, const gchar* snd, const gchar*, const gchar*, const gchar*, GVariant*, gpointer ud) {
                            static_cast<Impl*>(ud)->dirtySenders.insert(snd);
                        },
                        d, nullptr);
                    d->watches[sender] = w;
                }
                d->regsChanged = true;
                g_dbus_connection_emit_signal(c, nullptr, "/com/canonical/AppMenu/Registrar", "com.canonical.AppMenu.Registrar",
                                              "WindowRegistered", g_variant_new("(uso)", win, sender, path), nullptr);
                g_dbus_method_invocation_return_value(inv, nullptr);
            } else if (!strcmp(method, "UnregisterWindow")) {
                guint32 win;
                g_variant_get(params, "(u)", &win);
                d->regs.erase(std::remove_if(d->regs.begin(), d->regs.end(),
                                             [&](const Reg& r) { return r.sender == sender && r.window == win; }),
                              d->regs.end());
                d->regsChanged = true;
                g_dbus_connection_emit_signal(c, nullptr, "/com/canonical/AppMenu/Registrar", "com.canonical.AppMenu.Registrar",
                                              "WindowUnregistered", g_variant_new("(u)", win), nullptr);
                g_dbus_method_invocation_return_value(inv, nullptr);
            } else if (!strcmp(method, "GetMenuForWindow")) {
                guint32 win;
                g_variant_get(params, "(u)", &win);
                for (auto it = d->regs.rbegin(); it != d->regs.rend(); ++it)
                    if (it->window == win) {
                        g_dbus_method_invocation_return_value(inv, g_variant_new("(so)", it->sender.c_str(), it->path.c_str()));
                        return;
                    }
                g_dbus_method_invocation_return_dbus_error(inv, "com.canonical.AppMenu.Registrar.Error.NotFound", "no menu for this window");
            }
        },
        nullptr, nullptr, {}};
    d->ownId = g_bus_own_name(
        G_BUS_TYPE_SESSION, "com.canonical.AppMenu.Registrar", G_BUS_NAME_OWNER_FLAGS_NONE,
        [](GDBusConnection* c, const gchar*, gpointer ud) {
            Impl* d = static_cast<Impl*>(ud);
            d->conn = G_DBUS_CONNECTION(g_object_ref(c));
            GDBusNodeInfo* node = g_dbus_node_info_new_for_xml(kRegistrarXml, nullptr);
            d->objId = g_dbus_connection_register_object(c, "/com/canonical/AppMenu/Registrar", node->interfaces[0], &vt, d,
                                                         nullptr, nullptr);
            g_dbus_node_info_unref(node);
        },
        [](GDBusConnection*, const gchar*, gpointer) { fprintf(stderr, "[shell] app menu registrar: on\n"); },
        [](GDBusConnection*, const gchar*, gpointer) {
            fprintf(stderr, "[shell] app menu registrar: another one runs (com.canonical.AppMenu.Registrar)\n");
        },
        d, nullptr);
}

AppMenus::Info AppMenus::info(const std::string& appId) {
    auto shown = [](const Impl::CachedInfo& c) {   // the name in the language in use (it can change at any time)
        Info inf = c.inf;
        if (c.unknown) inf.name = tr("Application");
        else if (i18n::thai() && !c.nameTh.empty()) inf.name = c.nameTh;
        return inf;
    };
    auto it = d_->infos.find(appId);
    if (it != d_->infos.end()) return shown(it->second);
    Impl::CachedInfo c;
    Info& inf = c.inf;
    std::string want = lower(appId);
    std::string tail = want.substr(want.rfind('.') == std::string::npos ? 0 : want.rfind('.') + 1);
    const sphere::apps::App* best = nullptr;
    int bestScore = 0;
    for (const auto& a : sphere::apps::all()) {
        if (a.sphere) continue;
        std::string id = lower(a.id);
        if (id.size() > 8 && id.compare(id.size() - 8, 8, ".desktop") == 0) id.resize(id.size() - 8);
        int score = 0;
        if (id == want) score = 4;
        else if (id.find('_') != std::string::npos && id.substr(id.find('_') + 1) == want) score = 3;   // snap: firefox_firefox
        else if (id.substr(id.rfind('.') == std::string::npos ? 0 : id.rfind('.') + 1) == tail && !tail.empty()) score = 2;
        else if (lower(a.name) == want) score = 1;
        if (score > bestScore) { bestScore = score; best = &a; }
    }
    if (best) {
        inf.name = best->name;
        c.nameTh = best->nameTh;
        inf.desktopId = best->id;
        inf.icon = !best->themeFile.empty() ? best->themeFile : best->iconPath;
    } else {
        inf.name = appId.substr(appId.rfind('.') == std::string::npos ? 0 : appId.rfind('.') + 1);
        if (!inf.name.empty()) inf.name[0] = (char)toupper((unsigned char)inf.name[0]);
        if (inf.name.empty()) {
            inf.name = N_("Application");
            c.unknown = true;
        }
        inf.icon = sphere::apps::findIcon(appId);
    }
    d_->infos[appId] = c;
    return shown(c);
}

void AppMenus::probe(const std::string& appId) {
    if (appId.empty()) return;
    d_->current = appId;
    d_->lastProbe = std::chrono::steady_clock::now();
    if (d_->running.count(appId)) return;
    d_->running.insert(appId);
    Impl* d = d_.get();
    ProbeIn in;
    in.appId = appId;
    in.desktopId = info(appId).desktopId;
    in.regs = d_->regs;
    in.regs.insert(in.regs.end(), d_->waylandRegs.begin(), d_->waylandRegs.end());
    std::thread([d, in] {
        Probe p = runProbe(in);
        std::lock_guard<std::mutex> l(d->mx);
        d->done.push_back(std::move(p));
    }).detach();
}

bool AppMenus::poll() {
    std::vector<Probe> got;
    {
        std::lock_guard<std::mutex> l(d_->mx);
        got.swap(d_->done);
    }
    auto now = std::chrono::steady_clock::now();
    if (now - d_->waylandChecked > std::chrono::milliseconds(250)) {
        d_->waylandChecked = now;
        d_->readWaylandMenus();
    }
    for (auto& p : got) {
        d_->running.erase(p.appId);
        auto& r = d_->retries[p.appId];
        bool found = !p.bus.empty() || !p.dmBus.empty();
        if (!found && r.tries < 3) { r.tries++; r.at = now + std::chrono::milliseconds(1200 * r.tries); }
        else if (found) r.tries = 3;
        d_->probes[p.appId] = std::move(p);
    }
    for (auto& [app, r] : d_->retries)
        if (r.tries > 0 && r.tries <= 3 && r.at.time_since_epoch().count() && now >= r.at) {
            r.at = {};
            if (app == d_->current) probe(app);
        }
    // a menu was registered, or the shown app's dbusmenu changed: read it again (at most ~3 times a second)
    if (!d_->current.empty() && now - d_->lastProbe > std::chrono::milliseconds(350)) {
        auto pit = d_->probes.find(d_->current);
        bool dirty = d_->regsChanged ||
                     (pit != d_->probes.end() && !pit->second.dmBus.empty() && d_->dirtySenders.count(pit->second.dmBus));
        if (dirty) {
            d_->regsChanged = false;
            d_->dirtySenders.clear();
            probe(d_->current);
        }
    }
    if (d_->dirtySenders.size() > 64) d_->dirtySenders.clear();
    return !got.empty();
}

std::vector<Menu> AppMenus::build(platform::Display& dpy, const ForeignToplevel& act, std::vector<std::function<void()>>& fns) {
    fns.clear();
    Info inf = info(act.appId);
    const std::string appId = act.appId;
    const uint32_t win = act.id;
    platform::Display* D = &dpy;
    static const Probe kNone;
    auto pit = d_->probes.find(appId);
    const Probe& p = pit != d_->probes.end() ? pit->second : kNone;
    auto probe = std::make_shared<Probe>(p);   // what the menu items act on (survives a re-probe)

    auto item = [&](std::vector<MenuEntry>& v, const std::string& label, std::function<void()> fn, bool checked = false) {
        MenuEntry e{label, "", 0, false, !fn};
        e.checked = checked;
        if (fn) {
            fns.push_back(std::move(fn));
            e.action = (int)fns.size();
        }
        v.push_back(e);
    };
    auto sep = [](std::vector<MenuEntry>& v) {
        if (!v.empty() && !v.back().separator) v.push_back(sphere::separator());
    };
    auto has = [&](const std::string& a) {
        auto& m = a.rfind("app.", 0) == 0 ? p.appActions : p.winActions;
        auto it = m.find(a.substr(4));
        return it != m.end() ? (it->second ? 1 : 0) : -1;   // -1 unknown, 0 disabled, 1 enabled
    };
    auto gtkAction = [&](std::vector<MenuEntry>& v, const std::string& label, const std::string& action) {
        int h = has(action);
        if (h < 0) return false;
        item(v, label, h ? std::function<void()>([probe, action] { activate(*probe, action, nullptr); }) : nullptr);
        return true;
    };
    auto windowsOf = [D, appId] {
        std::vector<ForeignToplevel> w;
        for (auto& t : D->toplevels())
            if (t.appId == appId) w.push_back(t);
        return w;
    };

    std::vector<Menu> out;
    // dbusmenu apps: About / Settings / Quit are somewhere in their own menus; found by label
    auto dmFind = [&](std::initializer_list<const char*> starts) -> const GtkItem* {
        for (auto& gm : p.menubar)
            for (auto& gi : gm.items)
                if (gi.dbusId >= 0 && gi.enabled)
                    for (const char* st : starts)
                        if (lower(gi.label).rfind(st, 0) == 0) return &gi;
        return nullptr;
    };
    auto dmItem = [&](std::vector<MenuEntry>& v, const std::string& label, const GtkItem* gi) {
        if (!gi) return false;
        int id = gi->dbusId;
        item(v, label, [probe, id] { dmEvent(*probe, id); });
        v.back().shortcut = gi->shortcut;
        return true;
    };
    // ---- the app menu
    Menu app{inf.name};
    // (dmFind's words are matched against the app's own labels, as the app gives them: not translated)
    const std::string about = trf("About %1", inf.name);
    if (!gtkAction(app.items, about, "app.about") && !dmItem(app.items, about, dmFind({"about"})))
        item(app.items, about, nullptr);
    sep(app.items);
    if (!gtkAction(app.items, tr("Settings…"), "app.preferences") && !gtkAction(app.items, tr("Settings…"), "app.settings"))
        dmItem(app.items, tr("Settings…"), dmFind({"preferences", "settings", "configure", "options"}));
    sep(app.items);
    item(app.items, trf("Hide %1", inf.name), [D, windowsOf] {
        for (auto& t : windowsOf()) D->toplevelSetMinimized(t.id, true);
    });
    item(app.items, tr("Hide Others"), [D, appId] {
        for (auto& t : D->toplevels())
            if (t.appId != appId) D->toplevelSetMinimized(t.id, true);
    });
    item(app.items, tr("Show All"), [D] {
        for (auto& t : D->toplevels())
            if (t.minimized) D->toplevelSetMinimized(t.id, false);
    });
    sep(app.items);
    const std::string quit = trf("Quit %1", inf.name);
    if (has("app.quit") == 1) item(app.items, quit, [probe] { activate(*probe, "app.quit", nullptr); });
    else if (dmItem(app.items, quit, dmFind({"quit", "exit"}))) {}
    else item(app.items, quit, [D, windowsOf] {
        for (auto& t : windowsOf()) D->toplevelClose(t.id);
    });
    out.push_back(app);

    // ---- the app's own menu bar (GTK apps that have one), else a File menu
    auto gtkMenu = [&](const GtkMenu& gm) {
        Menu m{gm.title};
        for (auto& gi : gm.items) {
            if (gi.separator) { sep(m.items); continue; }
            if (gi.header) {
                MenuEntry h{gi.label};
                h.header = true;
                m.items.push_back(h);
                continue;
            }
            if (gi.dbusId >= 0) {   // dbusmenu
                int id = gi.dbusId;
                item(m.items, gi.label, gi.enabled ? std::function<void()>([probe, id] { dmEvent(*probe, id); }) : nullptr,
                     gi.toggle == 1);
                m.items.back().shortcut = gi.shortcut;
                continue;
            }
            int h = gi.action.empty() ? 0 : has(gi.action);
            bool checked = false;
            if (auto t = p.toggles.find(gi.action); t != p.toggles.end()) checked = t->second;
            std::string action = gi.action;
            VarPtr target = gi.target;
            item(m.items, gi.label, h != 0 ? std::function<void()>([probe, action, target] { activate(*probe, action, target); }) : nullptr,
                 checked);
            m.items.back().shortcut = gi.shortcut;
        }
        while (!m.items.empty() && m.items.back().separator) m.items.pop_back();
        if (!m.items.empty()) out.push_back(m);
    };
    bool hadFile = false;
    for (auto& gm : p.menubar) {
        if (lower(gm.title) == "help" || lower(gm.title) == "window") continue;   // ours, below
        hadFile |= lower(gm.title) == "file";
        gtkMenu(gm);
    }
    // the desktop entry's actions (New Chat, New Window, New Private Window...): what the Dock's menu offers too
    std::string desktopId = inf.desktopId;
    bool gtkNewWindow = false;   // (our label is translated: compare the desktop action with the English)
    auto desktopAction = [&](std::vector<MenuEntry>& v, const std::pair<std::string, std::string>& a) {
        std::string id = a.first;
        if (gtkNewWindow && lower(a.second) == "new window") return;   // GTK's own New Window already
        for (auto& e : v)
            if (lower(e.label) == lower(a.second)) return;
        item(v, a.second, [desktopId, id] {
            if (GDesktopAppInfo* di = g_desktop_app_info_new(desktopId.c_str())) {
                g_desktop_app_info_launch_action(di, id.c_str(), nullptr);
                g_object_unref(di);
            }
        });
    };
    if (!hadFile) {
        Menu file{tr("File")};
        gtkNewWindow = gtkAction(file.items, tr("New Window"), "app.new-window") ||
                       gtkAction(file.items, tr("New Window"), "win.new-window");
        if (!desktopId.empty())
            for (auto& a : p.desktopActions) desktopAction(file.items, a);
        gtkAction(file.items, tr("Open…"), "win.open") || gtkAction(file.items, tr("Open…"), "app.open");
        sep(file.items);
        gtkAction(file.items, tr("Save"), "win.save");
        gtkAction(file.items, tr("Save As…"), "win.save-as");
        gtkAction(file.items, tr("Print…"), "win.print");
        sep(file.items);
        item(file.items, tr("Close Window"), [D, win] { D->toplevelClose(win); });
        out.insert(out.begin() + 1, file);   // right after the app menu, as on a Mac
    }

    // ---- Edit and View for apps that export no menus of their own (Electron on Wayland, GTK 4
    // apps without a menu bar): the usual shortcuts, typed into the window by the compositor
    bool keys = compositorCtlAvailable();
    auto hasMenu = [&](const char* t) {
        for (auto& gm : p.menubar)
            if (lower(gm.title) == t) return true;
        return false;
    };
    auto keyItem = [&](std::vector<MenuEntry>& v, const std::string& label, const std::string& accel, const std::string& combo) {
        item(v, label, [combo] { compositorCtl("key " + combo); });
        v.back().shortcut = accelText(accel);
    };
    size_t at = 2;   // after the app and File menus (ours is at 1, titled in the user's language)
    for (size_t i = 1; i < out.size(); i++)
        if (lower(out[i].title) == "file" || (!hadFile && i == 1)) at = i + 1;
    at = std::min(at, out.size());
    bool view = false;
    if (keys && !hasMenu("edit")) {
        Menu ed{tr("Edit")};
        keyItem(ed.items, tr("Undo"), "<Control>z", "ctrl+z");
        keyItem(ed.items, tr("Redo"), "<Shift><Control>z", "ctrl+shift+z");
        sep(ed.items);
        keyItem(ed.items, tr("Cut"), "<Control>x", "ctrl+x");
        keyItem(ed.items, tr("Copy"), "<Control>c", "ctrl+c");
        keyItem(ed.items, tr("Paste"), "<Control>v", "ctrl+v");
        keyItem(ed.items, tr("Select All"), "<Control>a", "ctrl+a");
        sep(ed.items);
        keyItem(ed.items, tr("Find…"), "<Control>f", "ctrl+f");
        out.insert(out.begin() + at++, ed);
    }
    if (keys && !hasMenu("view")) {
        Menu vw{trc("menu", "View")};
        if (p.chromium) {
            keyItem(vw.items, tr("Reload"), "<Control>r", "ctrl+r");
            sep(vw.items);
        }
        keyItem(vw.items, tr("Zoom In"), "<Control>plus", "ctrl+equal");
        keyItem(vw.items, tr("Zoom Out"), "<Control>minus", "ctrl+minus");
        keyItem(vw.items, tr("Actual Size"), "<Control>0", "ctrl+0");
        sep(vw.items);
        item(vw.items, act.fullscreen ? tr("Exit Full Screen") : tr("Enter Full Screen"),
             [D, win, fs = act.fullscreen] { D->toplevelSetFullscreen(win, !fs); });
        out.insert(out.begin() + at++, vw);
        view = true;
    }

    // ---- Window
    Menu w{tr("Window")};
    item(w.items, tr("Minimize"), [D, win] { D->toplevelSetMinimized(win, true); });
    item(w.items, act.maximized ? tr("Unzoom") : tr("Zoom"), [D, win, mx = act.maximized] { D->toplevelSetMaximized(win, !mx); });
    if (!view)   // on a Mac it is in View
        item(w.items, act.fullscreen ? tr("Exit Full Screen") : tr("Enter Full Screen"),
             [D, win, fs = act.fullscreen] { D->toplevelSetFullscreen(win, !fs); });
    sep(w.items);
    item(w.items, tr("Bring All to Front"), [D, windowsOf, win] {
        for (auto& t : windowsOf())
            if (t.id != win) D->toplevelActivate(t.id);
        D->toplevelActivate(win);   // the active one stays on top
    });
    auto wins = windowsOf();
    if (!wins.empty()) sep(w.items);
    for (auto& t : wins) {
        uint32_t id = t.id;
        item(w.items, t.title.empty() ? inf.name : t.title, [D, id] {
            D->toplevelSetMinimized(id, false);
            D->toplevelActivate(id);
        }, t.id == win);
    }
    out.push_back(w);

    // ---- Help
    Menu help{tr("Help")};
    for (auto& gm : p.menubar)
        if (lower(gm.title) == "help") {
            size_t n = out.size();
            gtkMenu(gm);
            if (out.size() > n) {
                help = out.back();
                out.pop_back();
            }
        }
    if (help.items.empty()) {
        const std::string appHelp = trf("%1 Help", inf.name);
        if (!gtkAction(help.items, appHelp, "app.help")) item(help.items, appHelp, nullptr);
        gtkAction(help.items, tr("Keyboard Shortcuts"), "win.show-help-overlay") ||
            gtkAction(help.items, tr("Keyboard Shortcuts"), "app.shortcuts");
    }
    out.push_back(help);
    return out;
}

} // namespace shell
