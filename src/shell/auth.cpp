// Password prompts: the session's polkit authentication agent (apps asking for
// administrator rights: pkexec, Software, Disks, NetworkManager...) and sudo's
// askpass helper (sudo -A, SUDO_ASKPASS=sphereos-askpass). Both show the same
// glass dialog in the shell; the password never leaves this process except
// to polkit's own helper (libpolkit-agent-1) or, for askpass, back to the
// sphere-shell --askpass process that sudo started (over the user-only IPC socket).
#include "shell/shell.h"
#include "sphere/sysinfo.h"

#include <gio/gio.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <dlfcn.h>
#include <poll.h>
#include <pwd.h>
#include <unistd.h>
#include <cstring>

namespace shell {

using namespace sphere;

namespace {

void wipe(std::string& s) {
    volatile char* p = s.data();
    for (size_t i = 0; i < s.size(); i++) p[i] = 0;
    s.clear();
}

std::string utf8(uint32_t c) {
    std::string o;
    if (c < 0x80) o += (char)c;
    else if (c < 0x800) { o += (char)(0xC0 | (c >> 6)); o += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { o += (char)(0xE0 | (c >> 12)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
    else { o += (char)(0xF0 | (c >> 18)); o += (char)(0x80 | ((c >> 12) & 0x3F)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
    return o;
}

// "Full Name" from the password database, else the login name
std::string personName(uid_t uid) {
    struct passwd* pw = getpwuid(uid);
    if (!pw) return uid == 0 ? "root" : std::to_string(uid);
    std::string g = pw->pw_gecos ? pw->pw_gecos : "";
    g = g.substr(0, g.find(','));
    return g.empty() ? pw->pw_name : g;
}

// libpolkit-agent-1 / libpolkit-gobject-1, loaded at run time (only the runtime
// libraries are installed by default, not their headers)
struct PolkitLib {
    void* (*unixUserNew)(int uid) = nullptr;
    void* (*sessionNew)(void* identity, const char* cookie) = nullptr;
    void (*initiate)(void* session) = nullptr;
    void (*response)(void* session, const char* text) = nullptr;
    void (*cancel)(void* session) = nullptr;
    bool ok = false;
    PolkitLib() {
        void* g = dlopen("libpolkit-gobject-1.so.0", RTLD_NOW | RTLD_GLOBAL);
        void* a = dlopen("libpolkit-agent-1.so.0", RTLD_NOW | RTLD_GLOBAL);
        if (!g || !a) return;
        unixUserNew = (decltype(unixUserNew))dlsym(g, "polkit_unix_user_new");
        sessionNew = (decltype(sessionNew))dlsym(a, "polkit_agent_session_new");
        initiate = (decltype(initiate))dlsym(a, "polkit_agent_session_initiate");
        response = (decltype(response))dlsym(a, "polkit_agent_session_response");
        cancel = (decltype(cancel))dlsym(a, "polkit_agent_session_cancel");
        ok = unixUserNew && sessionNew && initiate && response && cancel;
    }
};
PolkitLib& polkitLib() {
    static PolkitLib lib;
    return lib;
}

const char* kAgentXml =
    "<node><interface name='org.freedesktop.PolicyKit1.AuthenticationAgent'>"
    "<method name='BeginAuthentication'><arg type='s' name='action_id' direction='in'/>"
    "<arg type='s' name='message' direction='in'/><arg type='s' name='icon_name' direction='in'/>"
    "<arg type='a{ss}' name='details' direction='in'/><arg type='s' name='cookie' direction='in'/>"
    "<arg type='a(sa{sv})' name='identities' direction='in'/></method>"
    "<method name='CancelAuthentication'><arg type='s' name='cookie' direction='in'/></method>"
    "</interface></node>";
const char* kAgentPath = "/org/sphere/PolicyKit1/AuthenticationAgent";

} // namespace

// one request at a time (polkitd serialises them per agent)
struct Shell::PolkitAgent {
    GDBusConnection* bus = nullptr;
    GDBusMethodInvocation* pending = nullptr;   // BeginAuthentication waiting for its answer
    std::string cookie;
    int uid = -1;
    void* session = nullptr;                    // PolkitAgentSession, while checking
    std::string password;                       // until the helper asks for it
    bool asked = false;

    void endSession() {
        if (session) {
            g_signal_handlers_disconnect_matched(session, G_SIGNAL_MATCH_DATA, 0, 0, nullptr, nullptr, this);
            polkitLib().cancel(session);
            g_object_unref(session);
            session = nullptr;
        }
        wipe(password);
    }
    void finish(bool ok) {
        endSession();
        if (!pending) return;
        if (ok) g_dbus_method_invocation_return_value(pending, nullptr);
        else g_dbus_method_invocation_return_dbus_error(pending, "org.freedesktop.PolicyKit1.Error.Cancelled",
                                                        "Authentication was cancelled");
        pending = nullptr;
        cookie.clear();
    }
};

// ------------------------------------------------------------- the dialog
void Shell::showAuth(AuthPrompt p) {
    if (auth_.open && auth_.cancel) auth_.cancel();   // a new request replaces an older one
    wipe(auth_.password);
    auth_ = std::move(p);
    auth_.open = true;
    menuOpen_ = -1;
    dockMenuFor_.clear();
    ccOpen_ = false;
    ncOpen_ = false;
    redrawAll();
}

void Shell::closeAuth() {
    wipe(auth_.password);
    auth_.open = false;
    auth_.busy = false;
    auth_.submit = nullptr;
    auth_.cancel = nullptr;
    redrawAll();
}

void Shell::authFailed(const std::string& error) {
    wipe(auth_.password);
    auth_.busy = false;
    auth_.error = error;
    auth_.shake = 0;
    redrawAll();
}

void Shell::authClick(const std::string& h) {
    if (h == "auth:cancel") {
        auto fn = auth_.cancel;
        auth_.cancel = nullptr;
        closeAuth();
        if (fn) fn();
    } else if (h == "auth:ok" && !auth_.busy && !auth_.password.empty() && auth_.submit) {
        auth_.busy = true;
        auth_.error.clear();
        std::string pw = auth_.password;
        auth_.submit(pw);
        wipe(pw);
    }
    redrawAll();
}

void Shell::authKey(const platform::InputEvent& e) {
    if (e.keysym == XKB_KEY_Escape) { authClick("auth:cancel"); return; }
    if (e.keysym == XKB_KEY_Return || e.keysym == XKB_KEY_KP_Enter) { authClick("auth:ok"); return; }
    if (auth_.busy) return;
    if (e.keysym == XKB_KEY_BackSpace) {
        std::string& p = auth_.password;
        while (!p.empty() && ((unsigned char)p.back() & 0xC0) == 0x80) p.pop_back();   // a whole UTF-8 character
        if (!p.empty()) p.pop_back();
    } else if (e.ctrl && (e.keysym == XKB_KEY_u || e.keysym == XKB_KEY_U)) {
        wipe(auth_.password);
    } else if (e.utf32 >= 0x20 && e.utf32 != 0x7F && !e.ctrl) {
        auth_.password += utf8(e.utf32);
        auth_.error.clear();
    }
    redrawAll();
}

// ------------------------------------------------------------- polkit agent
void Shell::startPolkitAgent() {
    if (!polkitLib().ok) {
        fprintf(stderr, "[shell] polkit agent: libpolkit-agent-1 not found\n");
        return;
    }
    GError* err = nullptr;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, nullptr, &err);
    if (!bus) { if (err) g_error_free(err); return; }
    auto agent = std::make_shared<PolkitAgent>();
    agent->bus = bus;
    polkit_ = agent;

    static GDBusNodeInfo* node = g_dbus_node_info_new_for_xml(kAgentXml, nullptr);
    static const GDBusInterfaceVTable vtable = {
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* method, GVariant* p,
           GDBusMethodInvocation* inv, gpointer self) {
            Shell* sh = static_cast<Shell*>(self);
            PolkitAgent& a = *sh->polkit_;
            if (!strcmp(method, "CancelAuthentication")) {
                const gchar* cookie;
                g_variant_get(p, "(&s)", &cookie);
                if (a.cookie == cookie) {
                    a.finish(false);
                    sh->closeAuth();
                }
                g_dbus_method_invocation_return_value(inv, nullptr);
                return;
            }
            // BeginAuthentication
            const gchar *action, *message, *icon, *cookie;
            GVariant *details, *identities;
            g_variant_get(p, "(&s&s&s@a{ss}&s@a(sa{sv}))", &action, &message, &icon, &details, &cookie, &identities);
            // whom to ask for: ourselves if allowed, else the first administrator offered
            int uid = -1;
            GVariantIter it;
            g_variant_iter_init(&it, identities);
            const gchar* kind;
            GVariant* dict;
            while (g_variant_iter_next(&it, "(&s@a{sv})", &kind, &dict)) {
                if (!strcmp(kind, "unix-user")) {
                    GVariant* u = g_variant_lookup_value(dict, "uid", G_VARIANT_TYPE_UINT32);
                    if (u) {
                        int id = (int)g_variant_get_uint32(u);
                        if (id == (int)getuid() || uid < 0) uid = id;
                        g_variant_unref(u);
                    }
                }
                g_variant_unref(dict);
            }
            g_variant_unref(identities);
            g_variant_unref(details);
            if (uid < 0 || a.pending) {
                g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.PolicyKit1.Error.Failed",
                                                           uid < 0 ? "No user to authenticate as" : "Busy");
                return;
            }
            a.pending = inv;
            a.cookie = cookie;
            a.uid = uid;
            fprintf(stderr, "[shell] polkit: %s\n", action);
            AuthPrompt pr;
            // (the dialog lasts a moment: its text is taken in the language of the moment it opens;
            // polkit's message comes translated by polkit, for the locale we registered with)
            pr.title = tr("Authentication Required");
            pr.message = *message ? std::string(message) : tr("An application wants to make changes. Enter your password to allow this.");
            pr.user = personName((uid_t)uid);
            pr.icon = *icon ? apps::findIcon(icon) : "";
            pr.cancel = [sh] { if (sh->polkit_) sh->polkit_->finish(false); };
            pr.submit = [sh](const std::string& pw) {
                PolkitAgent& ag = *sh->polkit_;
                ag.endSession();
                ag.password = pw;
                ag.asked = false;
                void* ident = polkitLib().unixUserNew(ag.uid);
                ag.session = polkitLib().sessionNew(ident, ag.cookie.c_str());
                g_object_unref(ident);
                struct Cb {   // GObject signal handlers (user data = the agent; the shell via a static)
                    static Shell*& shell() { static Shell* s = nullptr; return s; }
                    static void request(void* session, const char* text, gboolean echo, gpointer d) {
                        auto* a = static_cast<PolkitAgent*>(d);
                        if (!a->asked && !a->password.empty()) {
                            a->asked = true;
                            polkitLib().response(session, a->password.c_str());
                            wipe(a->password);
                        } else {   // asked again (another PAM prompt we can't answer here): give up this round
                            polkitLib().response(session, "");
                        }
                    }
                    static void showError(void*, const char* text, gpointer) {
                        if (shell()) fprintf(stderr, "[shell] polkit: %s\n", text);
                    }
                    static void completed(void*, gboolean gained, gpointer d) {
                        auto* a = static_cast<PolkitAgent*>(d);
                        Shell* s = shell();
                        if (gained) {
                            a->finish(true);
                            if (s) s->closeAuth();
                        } else {
                            a->endSession();
                            if (s) s->authFailed(tr("Incorrect password. Try again."));
                        }
                    }
                };
                Cb::shell() = sh;
                g_signal_connect(ag.session, "request", G_CALLBACK(Cb::request), &ag);
                g_signal_connect(ag.session, "show-error", G_CALLBACK(Cb::showError), &ag);
                g_signal_connect(ag.session, "completed", G_CALLBACK(Cb::completed), &ag);
                polkitLib().initiate(ag.session);
            };
            sh->showAuth(std::move(pr));
        },
        nullptr, nullptr, {}};
    guint reg = g_dbus_connection_register_object(bus, kAgentPath, node->interfaces[0], &vtable, this, nullptr, &err);
    if (!reg) {
        if (err) g_error_free(err);
        polkit_.reset();
        return;
    }
    // the subject: this login session
    GVariantBuilder d;
    g_variant_builder_init(&d, G_VARIANT_TYPE("a{sv}"));
    const char* sid = getenv("XDG_SESSION_ID");
    const char* kind = "unix-session";
    if (sid && *sid) {
        g_variant_builder_add(&d, "{sv}", "session-id", g_variant_new_string(sid));
    } else {
        kind = "unix-process";
        unsigned long long start = 0;
        if (FILE* f = fopen("/proc/self/stat", "r")) {   // field 22: start time (after the ')' of the comm field)
            char buf[1024];
            size_t n = fread(buf, 1, sizeof buf - 1, f);
            fclose(f);
            buf[n] = 0;
            if (char* q = strrchr(buf, ')')) {
                int field = 2;
                for (char* t = strtok(q + 1, " "); t; t = strtok(nullptr, " "))
                    if (++field == 22) { start = strtoull(t, nullptr, 10); break; }
            }
        }
        g_variant_builder_add(&d, "{sv}", "pid", g_variant_new_uint32((guint32)getpid()));
        g_variant_builder_add(&d, "{sv}", "start-time", g_variant_new_uint64(start));
    }
    // polkit translates the actions' messages for this locale: the user-interface language's
    const char* locale = getenv("LANG");
    if (i18n::thai()) locale = "th_TH.UTF-8";
    else if (locale && !strncmp(locale, "th", 2)) locale = "C";
    GVariant* r = g_dbus_connection_call_sync(
        bus, "org.freedesktop.PolicyKit1", "/org/freedesktop/PolicyKit1/Authority", "org.freedesktop.PolicyKit1.Authority",
        "RegisterAuthenticationAgent", g_variant_new("((sa{sv})ss)", kind, &d, locale && *locale ? locale : "C", kAgentPath),
        nullptr, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &err);
    if (r) {
        g_variant_unref(r);
        fprintf(stderr, "[shell] polkit agent: on (%s)\n", g_dbus_connection_get_unique_name(bus));
    } else {
        fprintf(stderr, "[shell] polkit agent: not registered (%s)\n", err ? err->message : "?");
        if (err) g_error_free(err);
        g_dbus_connection_unregister_object(bus, reg);
        polkit_.reset();
    }
}

// ------------------------------------------------------------- askpass
void Shell::askpass(Client& c, const std::string& prompt) {
    int fd = c.fd;
    AuthPrompt pr;
    pr.title = tr("Administrator Password");
    std::string p = prompt;
    while (!p.empty() && (p.back() == ' ' || p.back() == ':')) p.pop_back();
    pr.message = p.empty() || p.rfind("[sudo]", 0) == 0 ? tr("A command in Terminal needs your password to make changes.") : p + ".";
    pr.user = personName(getuid());
    auto reply = [this, fd](Msg m) {
        for (auto& x : clients_)
            if (x.fd == fd) x.conn->send(m);
        for (auto& f : m) wipe(f);
    };
    pr.submit = [this, reply](const std::string& pw) {
        reply({"askpass", "ok", pw});
        closeAuth();
    };
    pr.cancel = [reply] { reply({"askpass", "cancel"}); };
    pr.ownerFd = fd;
    showAuth(std::move(pr));
}

int Shell::askpassClient(const std::string& prompt) {
    IpcConn c;
    if (!c.connect(ipcPath())) {
        fprintf(stderr, "sphere-shell --askpass: no running shell at %s\n", ipcPath().c_str());
        return 1;
    }
    c.send({"askpass", prompt});
    int rc = 1;
    bool done = false;
    while (!done) {
        pollfd p{c.fd(), POLLIN, 0};
        if (poll(&p, 1, -1) < 0) break;
        if (!c.read([&](const Msg& m) {
                if (m.size() >= 2 && m[0] == "askpass") {
                    if (m[1] == "ok" && m.size() >= 3) {
                        fprintf(stdout, "%s\n", m[2].c_str());
                        fflush(stdout);
                        rc = 0;
                    }
                    done = true;
                }
            }))
            break;
    }
    return rc;
}

} // namespace shell
