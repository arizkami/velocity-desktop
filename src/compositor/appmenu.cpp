// sphere-compositor: org_kde_kwin_appmenu (KDE's appmenu protocol).
//
// Apps that draw their own menus but export them as com.canonical.dbusmenu on the session bus
// (Chrome, Brave, Electron, Firefox with its global-menu prefs, Qt with KDE's platform theme) say
// where with this protocol on Wayland: a D-Bus service name and object path for a surface. The
// compositor is no D-Bus client, so it hands them to the shell in a file next to its control FIFO,
// $XDG_RUNTIME_DIR/sphere-compositor-<display>.appmenus, one "pid<TAB>service<TAB>path" line per
// window; the shell matches them to the active window by process, as it does registrations with
// com.canonical.AppMenu.Registrar.
#include "server.h"
#include "kde-appmenu-protocol.h"

#include <cstdio>
#include <list>

namespace sc {

namespace {

struct Menu {
    Server* s;
    wl_resource* res;
    pid_t pid = 0;
    std::string service, path;
};
std::list<Menu*> gMenus;

void publish(Server* s) {
    if (s->appmenuFile.empty()) return;
    std::string out;
    for (Menu* m : gMenus)
        if (!m->service.empty() && !m->path.empty())
            out += std::to_string(m->pid) + "\t" + m->service + "\t" + m->path + "\n";
    std::string tmp = s->appmenuFile + ".part";
    if (FILE* f = fopen(tmp.c_str(), "w")) {
        fputs(out.c_str(), f);
        fclose(f);
        rename(tmp.c_str(), s->appmenuFile.c_str());
    }
}

void menuSetAddress(wl_client*, wl_resource* r, const char* service, const char* path) {
    auto* m = static_cast<Menu*>(wl_resource_get_user_data(r));
    if (!m) return;
    m->service = service ? service : "";
    m->path = path ? path : "";
    if (getenv("SPHERE_ANIM_DEBUG") || getenv("SPHERE_CTL_DEBUG"))
        fprintf(stderr, "[compositor] appmenu: pid %d %s %s\n", (int)m->pid, m->service.c_str(), m->path.c_str());
    publish(m->s);
}
void menuRelease(wl_client*, wl_resource* r) { wl_resource_destroy(r); }
const struct org_kde_kwin_appmenu_interface kMenuImpl = {menuSetAddress, menuRelease};

void menuGone(wl_resource* r) {
    auto* m = static_cast<Menu*>(wl_resource_get_user_data(r));
    if (!m) return;
    gMenus.remove(m);
    Server* s = m->s;
    delete m;
    publish(s);
}

void mgrCreate(wl_client* c, wl_resource* mgr, uint32_t id, wl_resource* /*surface*/) {
    auto* s = static_cast<Server*>(wl_resource_get_user_data(mgr));
    wl_resource* r = wl_resource_create(c, &org_kde_kwin_appmenu_interface, wl_resource_get_version(mgr), id);
    if (!r) {
        wl_client_post_no_memory(c);
        return;
    }
    auto* m = new Menu{s, r};
    uid_t uid;
    gid_t gid;
    wl_client_get_credentials(c, &m->pid, &uid, &gid);
    gMenus.push_back(m);
    wl_resource_set_implementation(r, &kMenuImpl, m, menuGone);
}
void mgrRelease(wl_client*, wl_resource* r) { wl_resource_destroy(r); }
const struct org_kde_kwin_appmenu_manager_interface kMgrImpl = {mgrCreate, mgrRelease};

void mgrBind(wl_client* c, void* data, uint32_t version, uint32_t id) {
    wl_resource* r = wl_resource_create(c, &org_kde_kwin_appmenu_manager_interface, (int)std::min(version, 2u), id);
    if (!r) {
        wl_client_post_no_memory(c);
        return;
    }
    wl_resource_set_implementation(r, &kMgrImpl, data, nullptr);
}

} // namespace

void Server::setupAppmenu() {
    wl_global_create(dpy, &org_kde_kwin_appmenu_manager_interface, 2, this, mgrBind);
    publish(this);
}

} // namespace sc
