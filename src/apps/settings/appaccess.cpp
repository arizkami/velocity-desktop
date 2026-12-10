#include "appaccess.h"

#include "sphere/i18n.h"

#include <gio/gio.h>

#include <chrono>

namespace appaccess {

namespace {

constexpr const char* kBus = "org.freedesktop.impl.portal.PermissionStore";
constexpr const char* kPath = "/org/freedesktop/impl/portal/PermissionStore";

std::vector<Grant> gCache;
std::string gError;
double gReadAt = -100;

double nowS() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

GDBusConnection* bus() {
    static GDBusConnection* c = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    return c;
}

GVariant* call(const char* method, GVariant* args, const char* reply, GError** e) {
    if (!bus()) return nullptr;
    return g_dbus_connection_call_sync(bus(), kBus, kPath, kBus, method, args, reply ? G_VARIANT_TYPE(reply) : nullptr,
                                       G_DBUS_CALL_FLAGS_NONE, 800, nullptr, e);
}

void read() {
    gCache.clear();
    gError.clear();
    if (!bus()) {
        gError = N_("No session bus");
        return;
    }
    for (const Kind& k : kinds()) {
        GError* e = nullptr;
        GVariant* r = call("Lookup", g_variant_new("(ss)", k.table, k.id), "(a{sas}v)", &e);
        if (!r) {
            // "no entry" just means nobody asked yet; a store that isn't there is worth saying
            if (e && (g_error_matches(e, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN) ||
                      g_error_matches(e, G_DBUS_ERROR, G_DBUS_ERROR_NAME_HAS_NO_OWNER)))
                gError = N_("The permission store (xdg-permission-store) isn't running.");
            if (e) g_error_free(e);
            continue;
        }
        GVariant* perms = g_variant_get_child_value(r, 0);
        GVariantIter it;
        g_variant_iter_init(&it, perms);
        const gchar* app = nullptr;
        GVariant* val = nullptr;
        while (g_variant_iter_next(&it, "{&s@as}", &app, &val)) {
            Grant g{k.table, k.id, app ? app : "", {}};
            gsize n = 0;
            const gchar** v = g_variant_get_strv(val, &n);
            for (gsize i = 0; i < n; i++) g.value.push_back(v[i]);
            g_free(v);
            g_variant_unref(val);
            if (!g.app.empty()) gCache.push_back(std::move(g));
        }
        g_variant_unref(perms);
        g_variant_unref(r);
    }
    gReadAt = nowS();
}

} // namespace

const std::vector<Kind>& kinds() {
    static const std::vector<Kind> k = {
        {"devices", "camera", N_("Camera"), "camera.fill"},
        {"devices", "microphone", N_("Microphone"), "microphone.fill"},
        {"location", "location", N_("Location Services"), "location.fill"},
        {"screenshot", "screenshot", N_("Screenshots"), "camera.viewfinder"},
        {"background", "background", N_("Background Apps"), "clock.fill"},
        {"devices", "speakers", N_("Speakers"), "speaker.wave.2.fill"},
        {"notifications", "notification", N_("Notifications"), "bell.fill"},
    };
    return k;
}

bool Grant::allowed() const {
    if (value.empty()) return false;
    if (table == "location") return value[0] != "NONE";   // [accuracy, last used]
    return value[0] == "yes";
}

const std::vector<Grant>& grants() {
    if (nowS() - gReadAt > 2) read();
    return gCache;
}

std::vector<Grant> grantsFor(const Kind& k) {
    std::vector<Grant> out;
    for (auto& g : grants())
        if (g.table == k.table && g.id == k.id) out.push_back(g);
    return out;
}

void set(const Grant& g, bool allow) {
    std::vector<std::string> v = g.value;
    if (v.empty()) v.push_back("");
    if (g.table == "location") v[0] = allow ? "EXACT" : "NONE";
    else v = {allow ? "yes" : "no"};
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("as"));
    for (auto& s : v) g_variant_builder_add(&b, "s", s.c_str());
    GError* e = nullptr;
    GVariant* r = call("SetPermission", g_variant_new("(sbss@as)", g.table.c_str(), TRUE, g.id.c_str(), g.app.c_str(),
                                                      g_variant_builder_end(&b)), nullptr, &e);
    if (r) g_variant_unref(r);
    if (e) {
        fprintf(stderr, "[settings] can't change %s/%s for %s: %s\n", g.table.c_str(), g.id.c_str(), g.app.c_str(), e->message);
        g_error_free(e);
    }
    gReadAt = -100;
}

void remove(const Grant& g) {
    GError* e = nullptr;
    GVariant* r = call("DeletePermission", g_variant_new("(sss)", g.table.c_str(), g.id.c_str(), g.app.c_str()), nullptr, &e);
    if (r) g_variant_unref(r);
    if (e) g_error_free(e);
    gReadAt = -100;
}

std::string error() {
    grants();
    return gError.empty() ? std::string() : tr(gError);   // in the language of the moment
}

} // namespace appaccess
