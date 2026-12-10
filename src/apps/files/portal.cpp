// SphereOS's xdg-desktop-portal backend:
//   sphere-files --portal      (D-Bus activated as org.freedesktop.impl.portal.desktop.sphere)
// FileChooser: every app's Open / Save dialog becomes a Finder panel. For each OpenFile / SaveFile /
// SaveFiles call it starts `sphere-files --choose ...` (a Finder window in panel mode) and answers
// with what it prints.
// Access: "Allow Firefox to use the camera?" (camera, microphone, location, background apps,
// screenshots... whatever xdg-desktop-portal asks about) is the shell's permission dialog, through
// `sphere-shell --ask-access ...`. xdg-desktop-portal keeps the answer in its permission store.
// Request.Close on the handle closes the panel / dialog.
// Installed with session/sphere.portal + org.freedesktop.impl.portal.desktop.sphere.service, and
// sphereos-portals.conf picks it for FileChooser in the SphereOS session.
#include "common.h"

#include <gio/gio.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vector>

namespace finder {

namespace {

const char* kXml = R"(<node>
  <interface name="org.freedesktop.impl.portal.FileChooser">
    <method name="OpenFile">
      <arg type="o" name="handle" direction="in"/><arg type="s" name="app_id" direction="in"/>
      <arg type="s" name="parent_window" direction="in"/><arg type="s" name="title" direction="in"/>
      <arg type="a{sv}" name="options" direction="in"/>
      <arg type="u" name="response" direction="out"/><arg type="a{sv}" name="results" direction="out"/>
    </method>
    <method name="SaveFile">
      <arg type="o" name="handle" direction="in"/><arg type="s" name="app_id" direction="in"/>
      <arg type="s" name="parent_window" direction="in"/><arg type="s" name="title" direction="in"/>
      <arg type="a{sv}" name="options" direction="in"/>
      <arg type="u" name="response" direction="out"/><arg type="a{sv}" name="results" direction="out"/>
    </method>
    <method name="SaveFiles">
      <arg type="o" name="handle" direction="in"/><arg type="s" name="app_id" direction="in"/>
      <arg type="s" name="parent_window" direction="in"/><arg type="s" name="title" direction="in"/>
      <arg type="a{sv}" name="options" direction="in"/>
      <arg type="u" name="response" direction="out"/><arg type="a{sv}" name="results" direction="out"/>
    </method>
    <property name="version" type="u" access="read"/>
  </interface>
  <interface name="org.freedesktop.impl.portal.Access">
    <method name="AccessDialog">
      <arg type="o" name="handle" direction="in"/><arg type="s" name="app_id" direction="in"/>
      <arg type="s" name="parent_window" direction="in"/><arg type="s" name="title" direction="in"/>
      <arg type="s" name="subtitle" direction="in"/><arg type="s" name="body" direction="in"/>
      <arg type="a{sv}" name="options" direction="in"/>
      <arg type="u" name="response" direction="out"/><arg type="a{sv}" name="results" direction="out"/>
    </method>
  </interface>
  <interface name="org.freedesktop.impl.portal.Request">
    <method name="Close"/>
  </interface>
</node>)";

GDBusNodeInfo* gInfo = nullptr;
std::string gExe;

struct Call {
    GDBusMethodInvocation* inv = nullptr;
    GSubprocess* proc = nullptr;
    GDBusConnection* conn = nullptr;
    guint requestId = 0;
    std::string method;
    GVariant* filters = nullptr;                 // a(sa(us)) as given, for current_filter
    std::vector<std::string> saveNames;          // SaveFiles: the files' names
};

// a path sent as bytes ("ay"); usually nul-terminated, but not always
std::string bytesOf(GVariant* v) {
    gsize n = 0;
    auto* p = static_cast<const char*>(g_variant_get_fixed_array(v, &n, 1));
    std::string s(p ? p : "", p ? n : 0);
    while (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}

std::string bytes(GVariant* opts, const char* key) {
    GVariant* v = g_variant_lookup_value(opts, key, G_VARIANT_TYPE_BYTESTRING);
    if (!v) return "";
    std::string s = bytesOf(v);
    g_variant_unref(v);
    return s;
}

void finish(Call* c, guint32 response, GVariant* results) {
    if (c->requestId) g_dbus_connection_unregister_object(c->conn, c->requestId);
    g_dbus_method_invocation_return_value(c->inv, g_variant_new("(u@a{sv})", response, results));
    if (c->proc) g_object_unref(c->proc);
    if (c->filters) g_variant_unref(c->filters);
    delete c;
}

void done(GObject* src, GAsyncResult* res, gpointer data) {
    auto* c = static_cast<Call*>(data);
    gchar* out = nullptr;
    GError* e = nullptr;
    g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, nullptr, &e);
    if (e) g_error_free(e);
    std::vector<std::string> lines;
    for (const char* p = out ? out : ""; *p;) {
        const char* nl = strchr(p, '\n');
        lines.emplace_back(p, nl ? nl - p : strlen(p));
        if (!nl) break;
        p = nl + 1;
    }
    g_free(out);
    GVariantBuilder r;
    g_variant_builder_init(&r, G_VARIANT_TYPE("a{sv}"));
    if (lines.empty() || lines[0] != "ok") {
        finish(c, 1, g_variant_builder_end(&r));   // cancelled
        return;
    }
    GVariantBuilder uris;
    g_variant_builder_init(&uris, G_VARIANT_TYPE("as"));
    int filter = -1;
    for (size_t i = 1; i < lines.size(); i++) {
        if (lines[i].rfind("filter ", 0) == 0) filter = atoi(lines[i].c_str() + 7);
        else if (!lines[i].empty()) {
            if (c->method == "SaveFiles")   // a folder was chosen: the files go in it
                for (auto& n : c->saveNames) {
                    std::string u = lines[i] + (lines[i].back() == '/' ? "" : "/");
                    gchar* esc = g_uri_escape_string(n.c_str(), nullptr, FALSE);
                    g_variant_builder_add(&uris, "s", (u + esc).c_str());
                    g_free(esc);
                }
            else g_variant_builder_add(&uris, "s", lines[i].c_str());
        }
    }
    g_variant_builder_add(&r, "{sv}", "uris", g_variant_builder_end(&uris));
    if (c->filters && filter >= 0 && filter < (int)g_variant_n_children(c->filters))
        g_variant_builder_add(&r, "{sv}", "current_filter", g_variant_get_child_value(c->filters, filter));
    g_variant_builder_add(&r, "{sv}", "choices", g_variant_new_array(G_VARIANT_TYPE("(ss)"), nullptr, 0));
    finish(c, 0, g_variant_builder_end(&r));
}

void requestCall(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* method, GVariant*,
                 GDBusMethodInvocation* inv, gpointer data) {
    auto* c = static_cast<Call*>(data);
    if (!strcmp(method, "Close") && c->proc) g_subprocess_force_exit(c->proc);   // its output then says "cancelled"
    g_dbus_method_invocation_return_value(inv, nullptr);
}

const GDBusInterfaceVTable kRequestVt = {requestCall, nullptr, nullptr, {}};

void chooserCall(GDBusConnection* conn, const gchar*, const gchar*, const gchar*, const gchar* method, GVariant* params,
                 GDBusMethodInvocation* inv, gpointer) {
    const gchar *handle = nullptr, *appId = nullptr, *parent = nullptr, *title = nullptr;
    GVariant* opts = nullptr;
    g_variant_get(params, "(&o&s&s&s@a{sv})", &handle, &appId, &parent, &title, &opts);
    auto* c = new Call;
    c->inv = inv;
    c->conn = conn;
    c->method = method;
    bool save = strcmp(method, "OpenFile") != 0;
    std::vector<std::string> argv = {gExe, "--choose", save ? "save" : "open"};
    if (title && *title) argv.insert(argv.end(), {"--title", title});
    const gchar* s = nullptr;
    gboolean b = FALSE;
    if (g_variant_lookup(opts, "accept_label", "&s", &s) && s && *s) argv.insert(argv.end(), {"--accept", s});
    if (g_variant_lookup(opts, "multiple", "b", &b) && b) argv.push_back("--multiple");
    if (g_variant_lookup(opts, "directory", "b", &b) && b) argv.push_back("--directory");
    std::string folder = bytes(opts, "current_folder");
    if (std::string file = bytes(opts, "current_file"); !file.empty()) {   // Save: an existing file
        size_t sl = file.find_last_of('/');
        if (sl != std::string::npos) {
            folder = file.substr(0, sl ? sl : 1);
            argv.insert(argv.end(), {"--name", file.substr(sl + 1)});
        }
    } else if (g_variant_lookup(opts, "current_name", "&s", &s) && s && *s) {
        argv.insert(argv.end(), {"--name", s});
    }
    if (!folder.empty()) argv.insert(argv.end(), {"--folder", folder});
    if (!strcmp(method, "SaveFiles")) {   // pick a folder; the app's names go in it
        argv[2] = "open";
        argv.push_back("--directory");
        if (GVariant* fs = g_variant_lookup_value(opts, "files", G_VARIANT_TYPE("aay"))) {
            for (gsize i = 0; i < g_variant_n_children(fs); i++) {
                GVariant* n = g_variant_get_child_value(fs, i);
                c->saveNames.push_back(bytesOf(n));
                g_variant_unref(n);
            }
            g_variant_unref(fs);
        }
        if (!(title && *title)) argv.insert(argv.end(), {"--title", "Choose a Folder"});
        argv.insert(argv.end(), {"--accept", "Save"});
    }
    if ((c->filters = g_variant_lookup_value(opts, "filters", G_VARIANT_TYPE("a(sa(us))")))) {
        GVariant* cur = g_variant_lookup_value(opts, "current_filter", G_VARIANT_TYPE("(sa(us))"));
        const gchar* curName = nullptr;
        if (cur) g_variant_get(cur, "(&s@a(us))", &curName, nullptr);
        for (gsize i = 0; i < g_variant_n_children(c->filters); i++) {
            const gchar* name = nullptr;
            GVariant* pats = nullptr;
            g_variant_get_child(c->filters, i, "(&s@a(us))", &name, &pats);
            std::string spec = name ? name : "";
            for (gsize k = 0; k < g_variant_n_children(pats); k++) {
                guint32 kind = 0;
                const gchar* pat = nullptr;
                g_variant_get_child(pats, k, "(u&s)", &kind, &pat);
                spec += "\t" + std::to_string(kind) + "\t" + (pat ? pat : "");
            }
            g_variant_unref(pats);
            argv.insert(argv.end(), {"--filter", spec});
            if (curName && name && !strcmp(curName, name)) argv.insert(argv.end(), {"--current-filter", std::to_string(i)});
        }
        if (cur) g_variant_unref(cur);
    }
    g_variant_unref(opts);

    std::vector<const gchar*> a;
    for (auto& x : argv) a.push_back(x.c_str());
    a.push_back(nullptr);
    GError* e = nullptr;
    c->proc = g_subprocess_newv(a.data(), G_SUBPROCESS_FLAGS_STDOUT_PIPE, &e);
    if (!c->proc) {
        fprintf(stderr, "[portal] can't start the panel: %s\n", e ? e->message : "?");
        if (e) g_error_free(e);
        GVariantBuilder r;
        g_variant_builder_init(&r, G_VARIANT_TYPE("a{sv}"));
        finish(c, 2, g_variant_builder_end(&r));
        return;
    }
    c->requestId = g_dbus_connection_register_object(conn, handle, g_dbus_node_info_lookup_interface(gInfo, "org.freedesktop.impl.portal.Request"),
                                                     &kRequestVt, c, nullptr, nullptr);
    std::string cmd;
    for (size_t i = 1; i < argv.size(); i++) cmd += " " + argv[i];
    fprintf(stderr, "[portal] %s for %s:%s\n", method, appId && *appId ? appId : "(unsandboxed app)", cmd.c_str());
    g_subprocess_communicate_utf8_async(c->proc, nullptr, nullptr, done, c);
}

GVariant* chooserProp(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* prop, GError**, gpointer) {
    if (!strcmp(prop, "version")) return g_variant_new_uint32(4);
    return nullptr;
}

const GDBusInterfaceVTable kChooserVt = {chooserCall, chooserProp, nullptr, {}};

// ------------------------------------------------------------------ Access
void accessDone(GObject* src, GAsyncResult* res, gpointer data) {
    auto* c = static_cast<Call*>(data);
    gchar* out = nullptr;
    GError* e = nullptr;
    g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, nullptr, &e);
    if (e) g_error_free(e);
    bool allow = out && !strncmp(out, "allow", 5);
    g_free(out);
    fprintf(stderr, "[portal] access %s\n", allow ? "granted" : "denied");
    GVariantBuilder r;
    g_variant_builder_init(&r, G_VARIANT_TYPE("a{sv}"));
    // choices (checkboxes / radio groups in the dialog) aren't offered: answered with their defaults
    g_variant_builder_add(&r, "{sv}", "choices", g_variant_new_array(G_VARIANT_TYPE("(ss)"), nullptr, 0));
    finish(c, allow ? 0 : 1, g_variant_builder_end(&r));
}

std::string shellExe() {
    std::string dir = gExe.substr(0, gExe.rfind('/'));
    std::string p = dir + "/sphere-shell";
    return access(p.c_str(), X_OK) == 0 ? p : "sphere-shell";
}

void accessCall(GDBusConnection* conn, const gchar*, const gchar*, const gchar*, const gchar* method, GVariant* params,
                GDBusMethodInvocation* inv, gpointer) {
    const gchar *handle = nullptr, *appId = nullptr, *parent = nullptr, *title = nullptr, *subtitle = nullptr, *body = nullptr;
    GVariant* opts = nullptr;
    g_variant_get(params, "(&o&s&s&s&s&s@a{sv})", &handle, &appId, &parent, &title, &subtitle, &body, &opts);
    auto* c = new Call;
    c->inv = inv;
    c->conn = conn;
    c->method = method;
    std::vector<std::string> argv = {shellExe(), "--ask-access", "--app", appId ? appId : "", "--title", title ? title : "",
                                     "--subtitle", subtitle ? subtitle : "", "--body", body ? body : ""};
    const gchar* s = nullptr;
    if (g_variant_lookup(opts, "grant_label", "&s", &s) && s && *s) argv.insert(argv.end(), {"--grant", s});
    if (g_variant_lookup(opts, "deny_label", "&s", &s) && s && *s) argv.insert(argv.end(), {"--deny", s});
    if (g_variant_lookup(opts, "icon", "&s", &s) && s && *s) argv.insert(argv.end(), {"--icon", s});
    g_variant_unref(opts);
    std::vector<const gchar*> a;
    for (auto& x : argv) a.push_back(x.c_str());
    a.push_back(nullptr);
    GError* e = nullptr;
    c->proc = g_subprocess_newv(a.data(), G_SUBPROCESS_FLAGS_STDOUT_PIPE, &e);
    if (!c->proc) {   // no shell to ask: refuse rather than grant without asking
        fprintf(stderr, "[portal] can't ask: %s\n", e ? e->message : "?");
        if (e) g_error_free(e);
        GVariantBuilder r;
        g_variant_builder_init(&r, G_VARIANT_TYPE("a{sv}"));
        finish(c, 2, g_variant_builder_end(&r));
        return;
    }
    c->requestId = g_dbus_connection_register_object(conn, handle, g_dbus_node_info_lookup_interface(gInfo, "org.freedesktop.impl.portal.Request"),
                                                     &kRequestVt, c, nullptr, nullptr);
    fprintf(stderr, "[portal] AccessDialog for %s: %s\n", appId && *appId ? appId : "(unsandboxed app)", title ? title : "");
    g_subprocess_communicate_utf8_async(c->proc, nullptr, nullptr, accessDone, c);
}

const GDBusInterfaceVTable kAccessVt = {accessCall, nullptr, nullptr, {}};

} // namespace

int runPortal(int, char** argv) {
    char exe[4096];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    gExe = n > 0 ? std::string(exe, n) : argv[0];
    gInfo = g_dbus_node_info_new_for_xml(kXml, nullptr);
    GMainLoop* loop = g_main_loop_new(nullptr, FALSE);
    g_bus_own_name(
        G_BUS_TYPE_SESSION, "org.freedesktop.impl.portal.desktop.sphere", G_BUS_NAME_OWNER_FLAGS_REPLACE,
        [](GDBusConnection* conn, const gchar*, gpointer) {
            GError* e = nullptr;
            if (!g_dbus_connection_register_object(conn, "/org/freedesktop/portal/desktop",
                                                   g_dbus_node_info_lookup_interface(gInfo, "org.freedesktop.impl.portal.FileChooser"),
                                                   &kChooserVt, nullptr, nullptr, &e)) {
                fprintf(stderr, "[portal] %s\n", e ? e->message : "can't register");
                if (e) g_error_free(e);
            }
            if (!g_dbus_connection_register_object(conn, "/org/freedesktop/portal/desktop",
                                                   g_dbus_node_info_lookup_interface(gInfo, "org.freedesktop.impl.portal.Access"),
                                                   &kAccessVt, nullptr, nullptr, &e)) {
                fprintf(stderr, "[portal] %s\n", e ? e->message : "can't register Access");
                if (e) g_error_free(e);
            }
        },
        [](GDBusConnection*, const gchar* name, gpointer) { fprintf(stderr, "[portal] serving %s\n", name); },
        [](GDBusConnection*, const gchar* name, gpointer l) {
            fprintf(stderr, "[portal] lost %s\n", name);
            g_main_loop_quit(static_cast<GMainLoop*>(l));
        },
        loop, nullptr);
    g_main_loop_run(loop);
    return 0;
}

} // namespace finder
