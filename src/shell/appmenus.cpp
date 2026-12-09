#include "shell/appmenus.h"
#include "sphere/appindex.h"

#include <gio/gio.h>

#include <algorithm>
#include <cctype>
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
};
struct GtkMenu { std::string title; std::vector<GtkItem> items; };

// what a probe found out about one app
struct Probe {
    std::string appId;
    std::string bus, path, winPath;               // "" = not a GApplication on the bus
    std::map<std::string, bool> appActions, winActions;   // name -> enabled
    std::map<std::string, bool> toggles;          // "app.x"/"win.x" with a boolean state
    std::vector<GtkMenu> menubar;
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

Probe runProbe(const std::string& appId) {
    Probe p;
    p.appId = appId;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus || !g_dbus_is_name(appId.c_str())) {
        if (bus) g_object_unref(bus);
        return p;
    }
    GVariant* r = callSync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                           g_variant_new("(s)", appId.c_str()), "(b)");
    gboolean owned = false;
    if (r) { g_variant_get(r, "(b)", &owned); g_variant_unref(r); }
    if (owned) {
        p.bus = appId;
        p.path = objectPath(appId);
        describeActions(bus, p, p.path, "app.", p.appActions);
        if (p.appActions.empty()) {   // not a GApplication after all
            p.bus.clear();
        } else {
            p.winPath = newestWindow(bus, p);
            if (!p.winPath.empty()) describeActions(bus, p, p.winPath, "win.", p.winActions);
            readMenubar(bus, p);
        }
    }
    g_object_unref(bus);
    return p;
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

std::string lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

} // namespace

struct AppMenus::Impl {
    std::map<std::string, Probe> probes;
    struct Retry { int tries = 0; std::chrono::steady_clock::time_point at; };
    std::map<std::string, Retry> retries;   // apps not (yet) on the bus: a just-started app exports a moment later
    std::set<std::string> running;
    std::mutex mx;
    std::vector<Probe> done;
    std::map<std::string, Info> infos;
};

AppMenus::AppMenus() : d_(std::make_unique<Impl>()) {}
AppMenus::~AppMenus() = default;

AppMenus::Info AppMenus::info(const std::string& appId) {
    auto it = d_->infos.find(appId);
    if (it != d_->infos.end()) return it->second;
    Info inf;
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
        inf.icon = !best->themeFile.empty() ? best->themeFile : best->iconPath;
    } else {
        inf.name = appId.substr(appId.rfind('.') == std::string::npos ? 0 : appId.rfind('.') + 1);
        if (!inf.name.empty()) inf.name[0] = (char)toupper((unsigned char)inf.name[0]);
        if (inf.name.empty()) inf.name = "Application";
        inf.icon = sphere::apps::findIcon(appId);
    }
    d_->infos[appId] = inf;
    return inf;
}

void AppMenus::probe(const std::string& appId) {
    if (appId.empty() || d_->running.count(appId)) return;
    d_->running.insert(appId);
    Impl* d = d_.get();
    std::thread([d, appId] {
        Probe p = runProbe(appId);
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
    for (auto& p : got) {
        d_->running.erase(p.appId);
        auto& r = d_->retries[p.appId];
        if (p.bus.empty() && r.tries < 3) { r.tries++; r.at = now + std::chrono::milliseconds(1200 * r.tries); }
        else if (!p.bus.empty()) r.tries = 3;
        d_->probes[p.appId] = std::move(p);
    }
    for (auto& [app, r] : d_->retries)
        if (r.tries > 0 && r.tries <= 3 && r.at.time_since_epoch().count() && now >= r.at) {
            r.at = {};
            probe(app);
        }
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
    // ---- the app menu
    Menu app{inf.name};
    if (!gtkAction(app.items, "About " + inf.name, "app.about")) item(app.items, "About " + inf.name, nullptr);
    sep(app.items);
    if (!gtkAction(app.items, "Settings…", "app.preferences")) gtkAction(app.items, "Settings…", "app.settings");
    sep(app.items);
    item(app.items, "Hide " + inf.name, [D, windowsOf] {
        for (auto& t : windowsOf()) D->toplevelSetMinimized(t.id, true);
    });
    item(app.items, "Hide Others", [D, appId] {
        for (auto& t : D->toplevels())
            if (t.appId != appId) D->toplevelSetMinimized(t.id, true);
    });
    item(app.items, "Show All", [D] {
        for (auto& t : D->toplevels())
            if (t.minimized) D->toplevelSetMinimized(t.id, false);
    });
    sep(app.items);
    if (has("app.quit") == 1) item(app.items, "Quit " + inf.name, [probe] { activate(*probe, "app.quit", nullptr); });
    else item(app.items, "Quit " + inf.name, [D, windowsOf] {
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
            int h = gi.action.empty() ? 0 : has(gi.action);
            bool checked = false;
            if (auto t = p.toggles.find(gi.action); t != p.toggles.end()) checked = t->second;
            std::string action = gi.action;
            VarPtr target = gi.target;
            item(m.items, gi.label, h != 0 ? std::function<void()>([probe, action, target] { activate(*probe, action, target); }) : nullptr,
                 checked);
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
    if (!hadFile) {
        Menu file{"File"};
        if (!gtkAction(file.items, "New Window", "app.new-window")) gtkAction(file.items, "New Window", "win.new-window");
        gtkAction(file.items, "Open…", "win.open") || gtkAction(file.items, "Open…", "app.open");
        sep(file.items);
        item(file.items, "Close Window", [D, win] { D->toplevelClose(win); });
        out.push_back(file);
    }

    // ---- Window
    Menu w{"Window"};
    item(w.items, "Minimize", [D, win] { D->toplevelSetMinimized(win, true); });
    item(w.items, act.maximized ? "Unzoom" : "Zoom", [D, win, mx = act.maximized] { D->toplevelSetMaximized(win, !mx); });
    item(w.items, act.fullscreen ? "Exit Full Screen" : "Enter Full Screen",
         [D, win, fs = act.fullscreen] { D->toplevelSetFullscreen(win, !fs); });
    sep(w.items);
    item(w.items, "Bring All to Front", [D, windowsOf, win] {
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
    Menu help{"Help"};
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
        if (!gtkAction(help.items, inf.name + " Help", "app.help")) item(help.items, inf.name + " Help", nullptr);
        gtkAction(help.items, "Keyboard Shortcuts", "win.show-help-overlay") || gtkAction(help.items, "Keyboard Shortcuts", "app.shortcuts");
    }
    out.push_back(help);
    return out;
}

} // namespace shell
