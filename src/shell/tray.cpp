// Tray icons: StatusNotifierWatcher / Host and monochrome menu bar icons (see tray.h).
#include "shell/tray.h"
#include "sphere/appindex.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gio/gio.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <unistd.h>

namespace shell {

namespace {

const char* kWatcher = "org.kde.StatusNotifierWatcher";
const char* kItemIface = "org.kde.StatusNotifierItem";

const char* kWatcherXml =
    "<node><interface name='org.kde.StatusNotifierWatcher'>"
    "<method name='RegisterStatusNotifierItem'><arg type='s' direction='in'/></method>"
    "<method name='RegisterStatusNotifierHost'><arg type='s' direction='in'/></method>"
    "<property name='RegisteredStatusNotifierItems' type='as' access='read'/>"
    "<property name='IsStatusNotifierHostRegistered' type='b' access='read'/>"
    "<property name='ProtocolVersion' type='i' access='read'/>"
    "<signal name='StatusNotifierItemRegistered'><arg type='s'/></signal>"
    "<signal name='StatusNotifierItemUnregistered'><arg type='s'/></signal>"
    "<signal name='StatusNotifierHostRegistered'/>"
    "<signal name='StatusNotifierHostUnregistered'/>"
    "</interface></node>";

struct Pixmap {
    int w = 0, h = 0;
    std::vector<unsigned char> argb;   // network byte order: A R G B
};

struct Icon {
    std::string sig;           // what it was made from (name / pixmap hash) and the size
    GLuint tex = 0;
    int w = 0, h = 0;
};

struct SniItem {
    std::string key, bus, path;
    std::string id, title, status = "Active";
    std::string iconName, attentionName, themePath, menuPath;
    std::vector<Pixmap> pixmaps, attentionPixmaps;
    bool itemIsMenu = false;
    bool loaded = false;       // properties read at least once
    guint watch = 0, sub = 0;
    uint64_t gen = 0;          // icon generation: bumps when the icon may have changed
    Icon icon;
    uint64_t iconGen = ~0ull;
};

std::string str(GVariant* d, const char* k) {
    std::string s;
    if (GVariant* v = g_variant_lookup_value(d, k, nullptr)) {
        if (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING) || g_variant_is_of_type(v, G_VARIANT_TYPE_OBJECT_PATH))
            s = g_variant_get_string(v, nullptr);
        g_variant_unref(v);
    }
    return s;
}

std::vector<Pixmap> pixmaps(GVariant* d, const char* k) {
    std::vector<Pixmap> out;
    GVariant* v = g_variant_lookup_value(d, k, G_VARIANT_TYPE("a(iiay)"));
    if (!v) return out;
    GVariantIter it;
    g_variant_iter_init(&it, v);
    gint32 w, h;
    GVariant* bytes;
    while (g_variant_iter_next(&it, "(ii@ay)", &w, &h, &bytes)) {
        gsize n = 0;
        const unsigned char* b = (const unsigned char*)g_variant_get_fixed_array(bytes, &n, 1);
        if (w > 0 && h > 0 && n >= (gsize)w * h * 4) {
            Pixmap p{w, h, std::vector<unsigned char>(b, b + (size_t)w * h * 4)};
            out.push_back(std::move(p));
        }
        g_variant_unref(bytes);
    }
    g_variant_unref(v);
    return out;
}

// "_File" -> "File", "__" -> "_"
std::string noMnemonic(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '_') {
            if (i + 1 < s.size() && s[i + 1] == '_') o += '_', i++;
            continue;
        }
        o += s[i];
    }
    return o;
}

void parseMenu(GVariant* node, std::vector<TrayEntry>& out, int depth) {
    gint32 id = 0;
    GVariant *props = nullptr, *kids = nullptr;
    g_variant_get(node, "(i@a{sv}@av)", &id, &props, &kids);
    GVariantIter it;
    g_variant_iter_init(&it, kids);
    GVariant* child;
    while ((child = g_variant_iter_next_value(&it))) {
        GVariant* c = g_variant_ref(child);
        while (g_variant_is_of_type(c, G_VARIANT_TYPE_VARIANT)) {   // (some apps wrap twice)
            GVariant* in = g_variant_get_variant(c);
            g_variant_unref(c);
            c = in;
        }
        if (!g_variant_is_of_type(c, G_VARIANT_TYPE("(ia{sv}av)"))) {   // not a menu item: ignored
            g_variant_unref(c);
            g_variant_unref(child);
            continue;
        }
        gint32 cid = 0;
        GVariant *cp = nullptr, *ck = nullptr;
        g_variant_get(c, "(i@a{sv}@av)", &cid, &cp, &ck);
        gboolean visible = TRUE, enabled = TRUE;
        g_variant_lookup(cp, "visible", "b", &visible);
        g_variant_lookup(cp, "enabled", "b", &enabled);
        std::string type = str(cp, "type"), label = noMnemonic(str(cp, "label")), tt = str(cp, "toggle-type"),
                    disp = str(cp, "children-display");
        gint32 state = 0;
        g_variant_lookup(cp, "toggle-state", "i", &state);
        if (visible) {
            if (type == "separator") {
                if (!out.empty() && !out.back().separator) out.push_back({"", 0, true});
            } else if (g_variant_n_children(ck) > 0 || disp == "submenu") {
                // no submenus in shell menus: the submenu's items under its title
                if (!out.empty() && !out.back().separator) out.push_back({"", 0, true});
                TrayEntry h{label, cid};
                h.header = true;
                out.push_back(h);
                if (depth < 3) parseMenu(c, out, depth + 1);
                out.push_back({"", 0, true});
            } else if (!label.empty()) {
                TrayEntry e{label, cid};
                e.enabled = enabled;
                e.checked = (tt == "checkmark" || tt == "radio") && state == 1;
                out.push_back(e);
            }
        }
        g_variant_unref(cp);
        g_variant_unref(ck);
        g_variant_unref(c);
        g_variant_unref(child);
    }
    g_variant_unref(props);
    g_variant_unref(kids);
}

// the item's picture at `px` square, straight RGBA top-down (empty when there is none)
std::vector<unsigned char> loadPixels(const SniItem& it, int px, int& w, int& h, bool& symbolic) {
    const bool att = it.status == "NeedsAttention";
    const std::string& name = att && !it.attentionName.empty() ? it.attentionName : it.iconName;
    const std::vector<Pixmap>& pms = att && !it.attentionPixmaps.empty() ? it.attentionPixmaps : it.pixmaps;
    GdkPixbuf* pb = nullptr;
    symbolic = false;
    if (!name.empty()) {
        std::vector<std::string> files;
        if (name[0] == '/') files.push_back(name);
        // a monochrome variant of the same icon first: drawn as it is
        for (const char* suffix : {"-symbolic", "-panel", ""}) {
            std::string n = name + suffix;
            if (!it.themePath.empty())
                for (const char* ext : {".svg", ".png"}) {
                    std::string f = it.themePath + "/" + n + ext;
                    if (access(f.c_str(), R_OK) == 0) files.push_back(f);
                }
            std::string f = sphere::apps::findIcon(n);
            if (!f.empty()) files.push_back(f);
        }
        for (auto& f : files) {
            pb = gdk_pixbuf_new_from_file_at_scale(f.c_str(), px, px, TRUE, nullptr);
            if (pb) {
                symbolic = f.find("-symbolic") != std::string::npos || f.find("-panel") != std::string::npos;
                break;
            }
        }
    }
    if (!pb && !pms.empty()) {
        // the smallest one at least this big, or the biggest
        const Pixmap* best = nullptr;
        for (auto& p : pms)
            if (!best || (best->w < px ? p.w > best->w : (p.w >= px && p.w < best->w))) best = &p;
        std::vector<unsigned char> rgba((size_t)best->w * best->h * 4);
        for (size_t i = 0; i < (size_t)best->w * best->h; i++) {
            rgba[i * 4 + 0] = best->argb[i * 4 + 1];
            rgba[i * 4 + 1] = best->argb[i * 4 + 2];
            rgba[i * 4 + 2] = best->argb[i * 4 + 3];
            rgba[i * 4 + 3] = best->argb[i * 4 + 0];
        }
        GdkPixbuf* src = gdk_pixbuf_new_from_data(rgba.data(), GDK_COLORSPACE_RGB, TRUE, 8, best->w, best->h, best->w * 4,
                                                  nullptr, nullptr);
        float k = (float)px / std::max(best->w, best->h);
        int dw = std::max(1, (int)std::lround(best->w * k)), dh = std::max(1, (int)std::lround(best->h * k));
        pb = gdk_pixbuf_scale_simple(src, dw, dh, GDK_INTERP_HYPER);
        g_object_unref(src);
    }
    if (!pb) return {};
    if (!gdk_pixbuf_get_has_alpha(pb)) {
        GdkPixbuf* a = gdk_pixbuf_add_alpha(pb, FALSE, 0, 0, 0);
        g_object_unref(pb);
        pb = a;
    }
    w = gdk_pixbuf_get_width(pb);
    h = gdk_pixbuf_get_height(pb);
    int stride = gdk_pixbuf_get_rowstride(pb);
    const guchar* p = gdk_pixbuf_get_pixels(pb);
    std::vector<unsigned char> out((size_t)w * h * 4);
    for (int y = 0; y < h; y++) memcpy(&out[(size_t)y * w * 4], p + (size_t)y * stride, (size_t)w * 4);
    g_object_unref(pb);
    return out;
}

// Monochrome: the alpha of a shape icon. An icon that is a coloured tile or disc with a logo on it
// (Telegram, Discord) would be a blob that way, so there the logo is what differs from the tile.
std::vector<unsigned char> toMask(const std::vector<unsigned char>& rgba, int w, int h, bool symbolic) {
    std::vector<unsigned char> m((size_t)w * h);
    auto A = [&](int x, int y) { return rgba[((size_t)y * w + x) * 4 + 3]; };
    for (size_t i = 0; i < m.size(); i++) m[i] = rgba[i * 4 + 3];
    if (symbolic) return m;
    int x0 = w, y0 = h, x1 = -1, y1 = -1, solid = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (A(x, y) > 128) {
                solid++;
                x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
            }
    if (x1 < 0) return m;
    float fill = (float)solid / ((x1 - x0 + 1) * (y1 - y0 + 1));
    if (fill < 0.72f) return m;   // a shape: its alpha is the icon
    // the tile's colour: the opaque pixels just inside its edge (a ring around the bounds' centre)
    float cx = (x0 + x1) / 2.f, cy = (y0 + y1) / 2.f, rad = std::min(x1 - x0, y1 - y0) / 2.f;
    double br = 0, bg = 0, bb = 0, n = 0;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            float d = std::hypot(x - cx, y - cy) / std::max(rad, 1.f);
            if (A(x, y) < 250 || d < 0.72f || d > 0.92f) continue;
            const unsigned char* p = &rgba[((size_t)y * w + x) * 4];
            br += p[0], bg += p[1], bb += p[2], n++;
        }
    if (n < 4) return m;
    br /= n, bg /= n, bb /= n;
    std::vector<unsigned char> logo(m.size());
    double sum = 0, total = 0;
    for (size_t i = 0; i < m.size(); i++) {
        const unsigned char* p = &rgba[i * 4];
        double d = std::sqrt((p[0] - br) * (p[0] - br) + (p[1] - bg) * (p[1] - bg) + (p[2] - bb) * (p[2] - bb)) / 255.0;
        double t = std::clamp((d - 0.12) / 0.30, 0.0, 1.0);
        logo[i] = (unsigned char)std::lround(p[3] * t * t * (3 - 2 * t));
        sum += logo[i];
        total += p[3];
    }
    // nothing on the tile (a plain colour square): the tile itself
    return sum > total * 0.04 ? logo : m;
}

} // namespace

struct Tray::Impl {
    GDBusConnection* bus = nullptr;
    bool watcher = false;              // we are the watcher (else a host of another)
    std::string hostName;
    std::vector<std::unique_ptr<SniItem>> items;
    bool dirty = true;
    guint regId = 0;

    SniItem* find(const std::string& key) {
        for (auto& i : items)
            if (i->key == key) return i.get();
        return nullptr;
    }

    std::vector<std::string> keys() const {
        std::vector<std::string> out;
        for (auto& i : items) out.push_back(i->key);
        return out;
    }

    void emit(const char* sig, GVariant* args) {
        if (watcher)
            g_dbus_connection_emit_signal(bus, nullptr, "/StatusNotifierWatcher", kWatcher, sig, args, nullptr);
        else if (args)
            g_variant_unref(g_variant_ref_sink(args));
    }

    // "service" as RegisterStatusNotifierItem gets it: a bus name, an object path (then the sender's), or both
    void add(const std::string& service, const std::string& sender) {
        std::string busName, path;
        if (service.empty()) return;
        if (service[0] == '/') busName = sender, path = service;
        else if (size_t s = service.find('/'); s != std::string::npos) busName = service.substr(0, s), path = service.substr(s);
        else busName = service, path = "/StatusNotifierItem";
        if (busName.empty()) return;
        std::string key = busName + path;
        if (find(key)) return;
        auto it = std::make_unique<SniItem>();
        it->key = key;
        it->bus = busName;
        it->path = path;
        SniItem* raw = it.get();
        items.push_back(std::move(it));
        // gone when its process is: the name vanishes
        raw->watch = g_bus_watch_name_on_connection(
            bus, busName.c_str(), G_BUS_NAME_WATCHER_FLAGS_NONE, nullptr,
            [](GDBusConnection*, const gchar* name, gpointer self) {
                auto* d = static_cast<Impl*>(self);
                std::vector<std::string> gone;
                for (auto& i : d->items)
                    if (i->bus == name) gone.push_back(i->key);
                for (auto& k : gone) d->remove(k);
            },
            this, nullptr);
        raw->sub = g_dbus_connection_signal_subscribe(
            bus, busName.c_str(), kItemIface, nullptr, path.c_str(), nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
            [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant*, gpointer data) {
                auto* sd = static_cast<std::pair<Impl*, std::string>*>(data);
                sd->first->refresh(sd->second);   // NewIcon / NewStatus / NewTitle...
            },
            new std::pair<Impl*, std::string>(this, key),
            [](gpointer data) { delete static_cast<std::pair<Impl*, std::string>*>(data); });
        refresh(key);
        emit("StatusNotifierItemRegistered", g_variant_new("(s)", key.c_str()));
        fprintf(stderr, "[shell] tray: %s\n", key.c_str());
    }

    void remove(const std::string& key) {
        for (size_t n = 0; n < items.size(); n++) {
            SniItem& i = *items[n];
            if (i.key != key) continue;
            if (i.watch) g_bus_unwatch_name(i.watch);
            if (i.sub) g_dbus_connection_signal_unsubscribe(bus, i.sub);
            if (i.icon.tex) glDeleteTextures(1, &i.icon.tex);
            items.erase(items.begin() + (long)n);
            emit("StatusNotifierItemUnregistered", g_variant_new("(s)", key.c_str()));
            dirty = true;
            return;
        }
    }

    void refresh(const std::string& key) {
        SniItem* i = find(key);
        if (!i) return;
        struct Req { Impl* d; std::string key; };
        g_dbus_connection_call(
            bus, i->bus.c_str(), i->path.c_str(), "org.freedesktop.DBus.Properties", "GetAll",
            g_variant_new("(s)", kItemIface), G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr,
            [](GObject* src, GAsyncResult* res, gpointer data) {
                auto* rq = static_cast<Req*>(data);
                GVariant* r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, nullptr);
                SniItem* it = rq->d->find(rq->key);
                if (r && it) {
                    GVariant* p = g_variant_get_child_value(r, 0);
                    it->id = str(p, "Id");
                    it->title = str(p, "Title");
                    std::string st = str(p, "Status");
                    if (!st.empty()) it->status = st;
                    it->iconName = str(p, "IconName");
                    it->attentionName = str(p, "AttentionIconName");
                    it->themePath = str(p, "IconThemePath");
                    it->menuPath = str(p, "Menu");
                    if (it->menuPath == "/") it->menuPath.clear();
                    it->pixmaps = pixmaps(p, "IconPixmap");
                    it->attentionPixmaps = pixmaps(p, "AttentionIconPixmap");
                    gboolean im = FALSE;
                    g_variant_lookup(p, "ItemIsMenu", "b", &im);
                    it->itemIsMenu = im;
                    it->loaded = true;
                    it->gen++;
                    rq->d->dirty = true;
                    g_variant_unref(p);
                }
                if (r) g_variant_unref(r);
                delete rq;
            },
            new Req{this, key});
    }

    // ------------------------------------------------------------- watcher
    void call(const char* method, GVariant* p, GDBusMethodInvocation* inv) {
        const char* sender = g_dbus_method_invocation_get_sender(inv);
        if (!strcmp(method, "RegisterStatusNotifierItem")) {
            const gchar* s = nullptr;
            g_variant_get(p, "(&s)", &s);
            add(s ? s : "", sender ? sender : "");
            g_dbus_method_invocation_return_value(inv, nullptr);
        } else if (!strcmp(method, "RegisterStatusNotifierHost")) {
            g_dbus_method_invocation_return_value(inv, nullptr);
        } else {
            g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", method);
        }
    }

    GVariant* property(const char* name) {
        if (!strcmp(name, "RegisteredStatusNotifierItems")) {
            GVariantBuilder b;
            g_variant_builder_init(&b, G_VARIANT_TYPE("as"));
            for (auto& k : keys()) g_variant_builder_add(&b, "s", k.c_str());
            return g_variant_builder_end(&b);
        }
        if (!strcmp(name, "IsStatusNotifierHostRegistered")) return g_variant_new_boolean(TRUE);
        if (!strcmp(name, "ProtocolVersion")) return g_variant_new_int32(0);
        return nullptr;
    }

    // ---------------------------------------------------------------- host
    // another watcher owns the name (GNOME's AppIndicator extension...): show what it knows
    void hostOf() {
        if (watcher) return;
        g_dbus_connection_call(bus, kWatcher, "/StatusNotifierWatcher", kWatcher, "RegisterStatusNotifierHost",
                               g_variant_new("(s)", hostName.c_str()), nullptr, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr,
                               nullptr, nullptr);
        g_dbus_connection_signal_subscribe(
            bus, kWatcher, kWatcher, nullptr, "/StatusNotifierWatcher", nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
            [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* sig, GVariant* p, gpointer self) {
                auto* d = static_cast<Impl*>(self);
                if (d->watcher || !g_variant_is_of_type(p, G_VARIANT_TYPE("(s)"))) return;
                const gchar* s = nullptr;
                g_variant_get(p, "(&s)", &s);
                if (!strcmp(sig, "StatusNotifierItemRegistered")) d->add(s, "");
                else if (!strcmp(sig, "StatusNotifierItemUnregistered")) {
                    std::string k = s;
                    if (!k.empty() && k.find('/') == std::string::npos) k += "/StatusNotifierItem";
                    d->remove(k);
                }
            },
            this, nullptr);
        g_dbus_connection_call(
            bus, kWatcher, "/StatusNotifierWatcher", "org.freedesktop.DBus.Properties", "Get",
            g_variant_new("(ss)", kWatcher, "RegisteredStatusNotifierItems"), G_VARIANT_TYPE("(v)"),
            G_DBUS_CALL_FLAGS_NONE, 3000, nullptr,
            [](GObject* src, GAsyncResult* res, gpointer self) {
                GVariant* r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, nullptr);
                if (!r) return;
                GVariant *v = nullptr;
                g_variant_get(r, "(v)", &v);
                if (v && g_variant_is_of_type(v, G_VARIANT_TYPE("as"))) {
                    GVariantIter it;
                    g_variant_iter_init(&it, v);
                    const gchar* s;
                    while (g_variant_iter_next(&it, "&s", &s)) static_cast<Impl*>(self)->add(s, "");
                }
                if (v) g_variant_unref(v);
                g_variant_unref(r);
            },
            this);
    }
};

Tray::Tray() : d_(std::make_unique<Impl>()) {}
Tray::~Tray() = default;

void Tray::start() {
    GError* err = nullptr;
    d_->bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
    if (!d_->bus) {
        if (err) g_error_free(err);
        return;
    }
    d_->hostName = "org.kde.StatusNotifierHost-" + std::to_string(getpid());
    g_bus_own_name_on_connection(d_->bus, d_->hostName.c_str(), G_BUS_NAME_OWNER_FLAGS_NONE, nullptr, nullptr, nullptr,
                                 nullptr);
    static GDBusNodeInfo* node = g_dbus_node_info_new_for_xml(kWatcherXml, nullptr);
    static const GDBusInterfaceVTable vt = {
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* method, GVariant* p,
           GDBusMethodInvocation* inv, gpointer self) { static_cast<Impl*>(self)->call(method, p, inv); },
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* prop, GError**, gpointer self) {
            return static_cast<Impl*>(self)->property(prop);
        },
        nullptr, {}};
    d_->regId = g_dbus_connection_register_object(d_->bus, "/StatusNotifierWatcher", node->interfaces[0], &vt, d_.get(),
                                                  nullptr, nullptr);
    g_bus_own_name_on_connection(
        d_->bus, kWatcher, G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,
        [](GDBusConnection* c, const gchar*, gpointer self) {
            auto* d = static_cast<Impl*>(self);
            d->watcher = true;
            g_dbus_connection_emit_signal(c, nullptr, "/StatusNotifierWatcher", kWatcher, "StatusNotifierHostRegistered",
                                          nullptr, nullptr);
            fprintf(stderr, "[shell] tray: StatusNotifierWatcher\n");
        },
        [](GDBusConnection*, const gchar*, gpointer self) {
            auto* d = static_cast<Impl*>(self);
            if (d->watcher) return;
            fprintf(stderr, "[shell] tray: another StatusNotifierWatcher runs; hosting its items\n");
            d->hostOf();
        },
        d_.get(), nullptr);
}

bool Tray::changed() {
    bool c = d_->dirty;
    d_->dirty = false;
    return c;
}

std::vector<Tray::Item> Tray::items() const {
    std::vector<Item> out;
    for (auto& i : d_->items) {
        if (!i->loaded || i->status == "Passive") continue;
        if (i->iconName.empty() && i->pixmaps.empty()) continue;
        out.push_back({i->key, i->title.empty() ? i->id : i->title, i->status == "NeedsAttention",
                       !i->menuPath.empty()});
    }
    return out;
}

void Tray::drawIcon(gfx::Renderer& r, const std::string& key, const Rect& f, Color c) {
    SniItem* i = nullptr;
    for (auto& it : d_->items)
        if (it->key == key) i = it.get();
    if (!i) return;
    int px = (int)std::ceil(std::max(f.w, f.h) * r.scale());
    std::string sig = std::to_string(px);
    if (i->iconGen != i->gen || i->icon.sig != sig) {
        i->iconGen = i->gen;
        i->icon.sig = sig;
        int w = 0, h = 0;
        bool symbolic = false;
        auto rgba = loadPixels(*i, px, w, h, symbolic);
        if (i->icon.tex) glDeleteTextures(1, &i->icon.tex);
        i->icon.tex = 0;
        if (!rgba.empty()) {
            auto m = toMask(rgba, w, h, symbolic);
            // white with the mask as alpha, premultiplied, bottom-up (as the renderer's textures are)
            std::vector<unsigned char> px4((size_t)w * h * 4);
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) {
                    unsigned char a = m[(size_t)(h - 1 - y) * w + x];
                    unsigned char* d = &px4[((size_t)y * w + x) * 4];
                    d[0] = d[1] = d[2] = d[3] = a;
                }
            glGenTextures(1, &i->icon.tex);
            glBindTexture(GL_TEXTURE_2D, i->icon.tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px4.data());
            i->icon.w = w;
            i->icon.h = h;
        }
    }
    if (!i->icon.tex) return;
    // keep the aspect, centred in f
    float k = std::min(f.w / i->icon.w, f.h / i->icon.h);
    float w = i->icon.w * k, h = i->icon.h * k;
    r.mask({f.cx() - w / 2, f.cy() - h / 2, w, h}, i->icon.tex, c);
}

void Tray::activate(const std::string& key, int x, int y) {
    SniItem* i = d_->find(key);
    if (!i) return;
    g_dbus_connection_call(d_->bus, i->bus.c_str(), i->path.c_str(), kItemIface, "Activate", g_variant_new("(ii)", x, y),
                           nullptr, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr, nullptr);
}

void Tray::menu(const std::string& key, std::function<void(std::vector<TrayEntry>)> done) {
    SniItem* i = d_->find(key);
    if (!i || i->menuPath.empty()) {
        done({});
        return;
    }
    // AboutToShow first (apps fill their menus lazily), then the layout: calls to one name keep their order
    g_dbus_connection_call(d_->bus, i->bus.c_str(), i->menuPath.c_str(), "com.canonical.dbusmenu", "AboutToShow",
                           g_variant_new("(i)", 0), nullptr, G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr, nullptr);
    const gchar* none[] = {nullptr};
    auto* cb = new std::function<void(std::vector<TrayEntry>)>(std::move(done));
    g_dbus_connection_call(
        d_->bus, i->bus.c_str(), i->menuPath.c_str(), "com.canonical.dbusmenu", "GetLayout",
        g_variant_new("(ii^as)", 0, -1, none), G_VARIANT_TYPE("(u(ia{sv}av))"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr,
        [](GObject* src, GAsyncResult* res, gpointer data) {
            auto* cb = static_cast<std::function<void(std::vector<TrayEntry>)>*>(data);
            std::vector<TrayEntry> out;
            if (GVariant* r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, nullptr)) {
                GVariant* root = g_variant_get_child_value(r, 1);
                parseMenu(root, out, 0);
                g_variant_unref(root);
                g_variant_unref(r);
            }
            while (!out.empty() && out.back().separator) out.pop_back();
            while (!out.empty() && out.front().separator) out.erase(out.begin());
            (*cb)(std::move(out));
            delete cb;
        },
        cb);
}

void Tray::menuEvent(const std::string& key, int id) {
    SniItem* i = d_->find(key);
    if (!i || i->menuPath.empty()) return;
    g_dbus_connection_call(d_->bus, i->bus.c_str(), i->menuPath.c_str(), "com.canonical.dbusmenu", "Event",
                           g_variant_new("(isvu)", id, "clicked", g_variant_new_int32(0), (guint32)time(nullptr)), nullptr,
                           G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr, nullptr);
}

} // namespace shell
