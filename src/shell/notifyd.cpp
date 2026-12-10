// The freedesktop notification server (org.freedesktop.Notifications) for
// sessions where nothing else provides one (the SphereOS session on Weston):
// any app's notify-send / libnotify / GNotification fallback becomes a
// SphereOS banner and lands in Notification Center. Under GNOME the name is
// GNOME Shell's and we stay out of the way (no replacing, no queueing).
#include "shell/shell.h"
#include "sphere/appindex.h"

#include <gio/gio.h>

namespace shell {

using namespace sphere;

namespace {
const char* kXml =
    "<node><interface name='org.freedesktop.Notifications'>"
    "<method name='GetCapabilities'><arg type='as' direction='out'/></method>"
    "<method name='Notify'>"
    "<arg type='s' direction='in'/><arg type='u' direction='in'/><arg type='s' direction='in'/>"
    "<arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='as' direction='in'/>"
    "<arg type='a{sv}' direction='in'/><arg type='i' direction='in'/><arg type='u' direction='out'/></method>"
    "<method name='CloseNotification'><arg type='u' direction='in'/></method>"
    "<method name='GetServerInformation'><arg type='s' direction='out'/><arg type='s' direction='out'/>"
    "<arg type='s' direction='out'/><arg type='s' direction='out'/></method>"
    "<signal name='NotificationClosed'><arg type='u'/><arg type='u'/></signal>"
    "<signal name='ActionInvoked'><arg type='u'/><arg type='s'/></signal>"
    "</interface></node>";

// body markup (<b>, <i>, <a href>...) and entities to plain text
std::string plain(const std::string& s) {
    std::string out;
    bool tag = false;
    for (char c : s) {
        if (c == '<') tag = true;
        else if (c == '>') tag = false;
        else if (!tag) out += c;
    }
    const std::pair<const char*, const char*> ent[] = {{"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"},
                                                      {"&#39;", "'"}, {"&amp;", "&"}};
    for (auto& [k, v] : ent)
        for (size_t p; (p = out.find(k)) != std::string::npos;) out.replace(p, strlen(k), v);
    return out;
}

std::string hintString(GVariant* hints, const char* key) {
    GVariant* v = g_variant_lookup_value(hints, key, G_VARIANT_TYPE_STRING);
    if (!v) return "";
    std::string s = g_variant_get_string(v, nullptr);
    g_variant_unref(v);
    return s;
}
} // namespace

void Shell::startNotificationServer() {
    GError* err = nullptr;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
    if (!bus) {
        if (err) g_error_free(err);
        return;
    }
    static GDBusNodeInfo* node = g_dbus_node_info_new_for_xml(kXml, nullptr);
    static const GDBusInterfaceVTable vtable = {
        [](GDBusConnection* c, const gchar*, const gchar*, const gchar*, const gchar* method, GVariant* p,
           GDBusMethodInvocation* inv, gpointer self) {
            static_cast<Shell*>(self)->notificationCall(c, method, p, inv);
        },
        nullptr, nullptr, {}};
    guint reg = g_dbus_connection_register_object(bus, "/org/freedesktop/Notifications", node->interfaces[0], &vtable,
                                                  this, nullptr, &err);
    if (!reg) {
        if (err) g_error_free(err);
        return;
    }
    notifyBus_ = bus;
    g_bus_own_name_on_connection(
        bus, "org.freedesktop.Notifications", G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,
        [](GDBusConnection*, const gchar*, gpointer) { fprintf(stderr, "[shell] notification server: on\n"); },
        [](GDBusConnection*, const gchar*, gpointer) {
            fprintf(stderr, "[shell] notification server: another one is running (GNOME Shell...)\n");
        },
        nullptr, nullptr);
}

void Shell::notificationCall(GDBusConnection* bus, const char* method, GVariant* p, GDBusMethodInvocation* inv) {
    std::string m = method;
    if (m == "GetCapabilities") {
        const gchar* caps[] = {"body", "persistence", nullptr};
        g_dbus_method_invocation_return_value(inv, g_variant_new("(^as)", caps));
    } else if (m == "GetServerInformation") {
        g_dbus_method_invocation_return_value(inv, g_variant_new("(ssss)", "SphereOS", "SphereOS", "1.0", "1.2"));
    } else if (m == "CloseNotification") {
        guint32 id = 0;
        g_variant_get(p, "(u)", &id);
        if (id == noteId_) noteTime_ = -100;
        g_dbus_connection_emit_signal(bus, nullptr, "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
                                      "NotificationClosed", g_variant_new("(uu)", id, 3u), nullptr);
        g_dbus_method_invocation_return_value(inv, nullptr);
        redrawAll();
    } else if (m == "Notify") {
        const gchar *app, *icon, *summary, *body;
        guint32 replaces = 0;
        GVariant *actions = nullptr, *hints = nullptr;
        gint32 timeout = 0;
        g_variant_get(p, "(&su&s&s&s@as@a{sv}i)", &app, &replaces, &icon, &summary, &body, &actions, &hints, &timeout);
        // the icon: the sender's desktop entry, then its app_icon (file or icon name)
        std::string file;
        std::string entry = hintString(hints, "desktop-entry");
        for (const auto& a : apps::all()) {
            bool match = (!entry.empty() && (a.id == entry + ".desktop" || a.id == entry)) ||
                         (entry.empty() && *app && a.name == app);
            if (match) { file = !a.themeFile.empty() ? a.themeFile : a.iconPath; break; }
        }
        std::string ic = *icon ? icon : hintString(hints, "image-path");
        if (file.empty() && !ic.empty()) {
            if (ic.rfind("file://", 0) == 0) ic = ic.substr(7);
            file = ic[0] == '/' ? ic : apps::findIcon(ic);
        }
        std::string title = *summary ? summary : app, text = plain(body);
        if (*summary && *app && text.empty()) { text = summary; title = app; }
        guint32 id = replaces ? replaces : ++noteSeq_;
        notify(title, text, 8, file, *app ? app : "");
        noteId_ = id;
        g_variant_unref(actions);
        g_variant_unref(hints);
        g_dbus_method_invocation_return_value(inv, g_variant_new("(u)", id));
    } else {
        g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", method);
    }
}

} // namespace shell
