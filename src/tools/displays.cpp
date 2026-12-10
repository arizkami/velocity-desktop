// sphere-displays: sets up the screens on wlroots compositors (labwc, sway...)
// through wlr-output-management, from SphereOS's display settings.
//
//   sphere-displays apply    ~/.config/sphereos/displays.conf (System Settings > Displays);
//                            screens it doesn't mention: GNOME's ~/.config/monitors.xml
//                            scale, else 2x from 2560 px wide
//   sphere-displays list     what the compositor reports
//
// displays.conf: one line per connector,
//   eDP-1 mode=1920x1200@60 modeline=... scale=1.5 transform=normal main=yes
//   HDMI-A-1 mode=2560x1440@144 scale=1.25 pos=1280,0 enabled=yes
// main=yes: the main display (sphere-compositor puts the menu bar and the Dock there); screens without
// pos= go side by side, the main display first; enabled=no turns a screen off (never the last one).
#include "wlr-output-management-unstable-v1-client-protocol.h"

#include <wayland-client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct Mode {
    zwlr_output_mode_v1* obj = nullptr;
    int w = 0, h = 0, refresh = 0;   // mHz
    bool preferred = false;
};
struct Head {
    zwlr_output_head_v1* obj = nullptr;
    std::string name, description;
    std::vector<std::unique_ptr<Mode>> modes;
    Mode* current = nullptr;
    bool enabled = false;
    int x = 0, y = 0, transform = 0;
    double scale = 1;
};
struct State {
    zwlr_output_manager_v1* mgr = nullptr;
    std::vector<std::unique_ptr<Head>> heads;
    uint32_t serial = 0;
    bool done = false;
    int result = -1;   // 1 ok, 0 failed, 2 cancelled
};
State S;

Head* headOf(zwlr_output_head_v1* h) {
    for (auto& x : S.heads)
        if (x->obj == h) return x.get();
    return nullptr;
}

// ---- mode
void m_size(void* d, zwlr_output_mode_v1*, int32_t w, int32_t h) { static_cast<Mode*>(d)->w = w, static_cast<Mode*>(d)->h = h; }
void m_refresh(void* d, zwlr_output_mode_v1*, int32_t r) { static_cast<Mode*>(d)->refresh = r; }
void m_preferred(void* d, zwlr_output_mode_v1*) { static_cast<Mode*>(d)->preferred = true; }
void m_finished(void*, zwlr_output_mode_v1*) {}
const zwlr_output_mode_v1_listener kMode = {m_size, m_refresh, m_preferred, m_finished};

// ---- head
void h_name(void*, zwlr_output_head_v1* h, const char* n) { headOf(h)->name = n; }
void h_desc(void*, zwlr_output_head_v1* h, const char* n) { headOf(h)->description = n; }
void h_phys(void*, zwlr_output_head_v1*, int32_t, int32_t) {}
void h_mode(void*, zwlr_output_head_v1* h, zwlr_output_mode_v1* m) {
    auto mo = std::make_unique<Mode>();
    mo->obj = m;
    zwlr_output_mode_v1_add_listener(m, &kMode, mo.get());
    headOf(h)->modes.push_back(std::move(mo));
}
void h_enabled(void*, zwlr_output_head_v1* h, int32_t e) { headOf(h)->enabled = e; }
void h_current(void*, zwlr_output_head_v1* h, zwlr_output_mode_v1* m) {
    Head* hd = headOf(h);
    for (auto& mo : hd->modes)
        if (mo->obj == m) hd->current = mo.get();
}
void h_pos(void*, zwlr_output_head_v1* h, int32_t x, int32_t y) { headOf(h)->x = x, headOf(h)->y = y; }
void h_transform(void*, zwlr_output_head_v1* h, int32_t t) { headOf(h)->transform = t; }
void h_scale(void*, zwlr_output_head_v1* h, wl_fixed_t s) { headOf(h)->scale = wl_fixed_to_double(s); }
void h_finished(void*, zwlr_output_head_v1*) {}
void h_make(void*, zwlr_output_head_v1*, const char*) {}
void h_model(void*, zwlr_output_head_v1*, const char*) {}
void h_serial(void*, zwlr_output_head_v1*, const char*) {}
void h_sync(void*, zwlr_output_head_v1*, uint32_t) {}
const zwlr_output_head_v1_listener kHead = {h_name, h_desc, h_phys, h_mode, h_enabled, h_current, h_pos,
                                            h_transform, h_scale, h_finished, h_make, h_model, h_serial, h_sync};

// ---- manager
void mg_head(void*, zwlr_output_manager_v1*, zwlr_output_head_v1* h) {
    auto hd = std::make_unique<Head>();
    hd->obj = h;
    S.heads.push_back(std::move(hd));
    zwlr_output_head_v1_add_listener(h, &kHead, nullptr);
}
void mg_done(void*, zwlr_output_manager_v1*, uint32_t serial) { S.serial = serial, S.done = true; }
void mg_finished(void*, zwlr_output_manager_v1*) {}
const zwlr_output_manager_v1_listener kMgr = {mg_head, mg_done, mg_finished};

void reg_global(void*, wl_registry* r, uint32_t name, const char* iface, uint32_t ver) {
    if (!strcmp(iface, zwlr_output_manager_v1_interface.name)) {
        S.mgr = (zwlr_output_manager_v1*)wl_registry_bind(r, name, &zwlr_output_manager_v1_interface, std::min(ver, 4u));
        zwlr_output_manager_v1_add_listener(S.mgr, &kMgr, nullptr);
    }
}
void reg_remove(void*, wl_registry*, uint32_t) {}
const wl_registry_listener kReg = {reg_global, reg_remove};

void c_ok(void*, zwlr_output_configuration_v1*) { S.result = 1; }
void c_failed(void*, zwlr_output_configuration_v1*) { S.result = 0; }
void c_cancelled(void*, zwlr_output_configuration_v1*) { S.result = 2; }
const zwlr_output_configuration_v1_listener kConf = {c_ok, c_failed, c_cancelled};

// ---- settings
struct Want {
    int w = 0, h = 0, hz = 0;
    double scale = 0;
    int transform = -1;
    bool hasPos = false;
    int x = 0, y = 0;
    bool enabled = true, main = false;
};
bool yes(const std::string& v) { return v == "yes" || v == "1" || v == "true" || v == "on"; }
const char* kTransforms[] = {"normal", "rotate-90", "rotate-180", "rotate-270"};

std::string configDir() {
    const char* x = getenv("XDG_CONFIG_HOME");
    return x && *x ? x : std::string(getenv("HOME") ? getenv("HOME") : "") + "/.config";
}

std::map<std::string, Want> readConf() {
    std::map<std::string, Want> out;
    std::ifstream f(configDir() + "/sphereos/displays.conf");
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ss(line);
        std::string con, kv;
        ss >> con;
        Want& w = out[con];
        while (ss >> kv) {
            auto eq = kv.find('=');
            if (eq == std::string::npos) continue;
            std::string k = kv.substr(0, eq), v = kv.substr(eq + 1);
            if (k == "mode") sscanf(v.c_str(), "%dx%d@%d", &w.w, &w.h, &w.hz);
            else if (k == "scale") w.scale = atof(v.c_str());
            else if (k == "transform") {
                for (int i = 0; i < 4; i++)
                    if (v == kTransforms[i]) w.transform = i;
            } else if (k == "pos") w.hasPos = sscanf(v.c_str(), "%d,%d", &w.x, &w.y) == 2;
            else if (k == "main" || k == "primary") w.main = yes(v);
            else if (k == "enabled") w.enabled = yes(v);
        }
    }
    return out;
}

// GNOME's choice for this connector (first configuration that has it)
double gnomeScale(const std::string& connector) {
    std::ifstream f(configDir() + "/monitors.xml");
    std::string xml((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    size_t pos = 0;
    while ((pos = xml.find("<logicalmonitor>", pos)) != std::string::npos) {
        size_t end = xml.find("</logicalmonitor>", pos);
        std::string lm = xml.substr(pos, end - pos);
        pos = end;
        if (lm.find("<connector>" + connector + "</connector>") == std::string::npos) continue;
        size_t s = lm.find("<scale>");
        if (s != std::string::npos) return atof(lm.c_str() + s + 7);
    }
    return 0;
}

int list() {
    for (auto& h : S.heads) {
        printf("%s \"%s\" %s scale %.2f transform %d at %d,%d\n", h->name.c_str(), h->description.c_str(),
               h->enabled ? "on" : "off", h->scale, h->transform, h->x, h->y);
        for (auto& m : h->modes)
            printf("   %dx%d@%.3f%s%s\n", m->w, m->h, m->refresh / 1000.0, m->preferred ? " preferred" : "",
                   m.get() == h->current ? " current" : "");
    }
    return 0;
}

int apply(wl_display* dpy) {
    auto conf = readConf();
    zwlr_output_configuration_v1* cfg = zwlr_output_manager_v1_create_configuration(S.mgr, S.serial);
    zwlr_output_configuration_v1_add_listener(cfg, &kConf, nullptr);
    int x = 0;
    // screens with a saved position first (the others go right of them), then the main display,
    // then the others in the compositor's order
    std::vector<Head*> order;
    for (auto& h : S.heads)
        if (conf.count(h->name) && conf[h->name].hasPos) order.push_back(h.get());
    for (auto& h : S.heads)
        if (conf.count(h->name) && conf[h->name].main && std::find(order.begin(), order.end(), h.get()) == order.end())
            order.push_back(h.get());
    for (auto& h : S.heads)
        if (std::find(order.begin(), order.end(), h.get()) == order.end()) order.push_back(h.get());
    // never every screen off
    int on = 0;
    for (Head* h : order) on += !h->modes.empty() && (!conf.count(h->name) || conf[h->name].enabled);
    const char* comp = getenv("SPHEREOS_COMPOSITOR");
    bool sphere = comp && !strcmp(comp, "sphere");
    for (Head* h : order) {
        if (h->modes.empty()) continue;
        Want w = conf.count(h->name) ? conf[h->name] : Want{};
        if (!w.enabled && on > 0) {
            zwlr_output_configuration_v1_disable_head(cfg, h->obj);
            fprintf(stderr, "[displays] %s: off\n", h->name.c_str());
            continue;
        }
        // the mode: the saved one, else the current, else the preferred
        Mode* mode = nullptr;
        if (w.w)
            for (auto& m : h->modes)
                if (m->w == w.w && m->h == w.h && (w.hz == 0 || (int)std::lround(m->refresh / 1000.0) == w.hz)) mode = m.get();
        if (!mode && !w.w) mode = h->current;
        if (!mode && !w.w)
            for (auto& m : h->modes)
                if (m->preferred) mode = m.get();
        if (!mode && !w.w) mode = h->modes[0].get();
        double scale = w.scale;
        int width = mode ? mode->w : w.w, height = mode ? mode->h : w.h;
        if (scale <= 0) scale = gnomeScale(h->name);
        // sphere-compositor already chose from the screen's density when it came
        if (scale <= 0 && sphere && h->enabled && h->scale > 0) scale = h->scale;
        if (scale <= 0) scale = width >= 2560 ? 2 : 1;
        int tr = w.transform >= 0 ? w.transform : 0;

        zwlr_output_configuration_head_v1* ch = zwlr_output_configuration_v1_enable_head(cfg, h->obj);
        if (mode) zwlr_output_configuration_head_v1_set_mode(ch, mode->obj);
        else zwlr_output_configuration_head_v1_set_custom_mode(ch, w.w, w.h, w.hz * 1000);   // scaled by the panel fitter
        zwlr_output_configuration_head_v1_set_scale(ch, wl_fixed_from_double(scale));
        zwlr_output_configuration_head_v1_set_transform(ch, tr);
        bool rot = tr % 2 == 1;
        if (w.hasPos) {
            zwlr_output_configuration_head_v1_set_position(ch, w.x, w.y);
            x = std::max(x, w.x + (int)std::lround((rot ? height : width) / scale));
        } else {
            zwlr_output_configuration_head_v1_set_position(ch, x, 0);
            x += (int)std::lround((rot ? height : width) / scale);
        }
        fprintf(stderr, "[displays] %s: %dx%d@%d%s scale %.2f %s\n", h->name.c_str(), width, height,
                mode ? (int)std::lround(mode->refresh / 1000.0) : w.hz, mode ? "" : " (custom)", scale, kTransforms[tr & 3]);
    }
    zwlr_output_configuration_v1_apply(cfg);
    while (S.result < 0 && wl_display_dispatch(dpy) >= 0) {}
    zwlr_output_configuration_v1_destroy(cfg);
    const char* what[] = {"failed", "applied", "cancelled (the screens changed meanwhile)"};
    fprintf(stderr, "[displays] %s\n", S.result >= 0 ? what[S.result] : "no answer");
    return S.result == 1 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    std::string cmd = argc > 1 ? argv[1] : "apply";
    if (cmd != "apply" && cmd != "list") {
        fprintf(stderr, "usage: sphere-displays [apply|list]\n");
        return 2;
    }
    wl_display* dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "[displays] no Wayland display\n"); return 1; }
    wl_registry* reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &kReg, nullptr);
    wl_display_roundtrip(dpy);
    if (!S.mgr) { fprintf(stderr, "[displays] the compositor has no wlr-output-management\n"); return 1; }
    while (!S.done && wl_display_dispatch(dpy) >= 0) {}
    wl_display_roundtrip(dpy);   // the modes' own events
    int rc = cmd == "list" ? list() : apply(dpy);
    wl_display_disconnect(dpy);
    return rc;
}
