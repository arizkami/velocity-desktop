// sphere-compositor: screens, layer-shell arrangement (work area), wlr-output-management, gamma.
//
// Several screens: each is placed in one layout (side by side unless displays.conf gives a position),
// set up from ~/.config/sphereos/displays.conf as it comes (so a monitor plugged in later gets its
// saved mode / scale / rotation without waiting for the next login), and drawn by its own scene output.
// The main display holds what sphere-shell puts up without naming a screen (menu bar, Dock, popups,
// its wallpaper); the shell adds a wallpaper of its own on each other screen. When a screen goes away
// or is turned off, its windows move to the main display (same place relative to the work area,
// zoomed and full-screen ones again so), the shell's surfaces follow the main display, and the
// layer surfaces that asked for that very screen are closed (the shell drops them).
#include "server.h"
#include <fstream>
#include <sstream>

namespace sc {

static bool isBuiltin(const char* name) {
    return name && (!strncmp(name, "eDP", 3) || !strncmp(name, "LVDS", 4) || !strncmp(name, "DSI", 3));
}

bool Output::active() const { return out->enabled && wlr_output_layout_get(s->layout, out) != nullptr; }

// ---------------------------------------------------------------- displays.conf
static std::string displaysConfPath() {
    const char* x = getenv("XDG_CONFIG_HOME");
    std::string base = x && *x ? x : std::string(getenv("HOME") ? getenv("HOME") : "") + "/.config";
    return base + "/sphereos/displays.conf";
}

static bool yes(const std::string& v) { return v == "yes" || v == "1" || v == "true" || v == "on"; }

void Server::loadDisplayPrefs() {
    static const char* kTransforms[] = {"normal", "rotate-90", "rotate-180", "rotate-270"};
    displayPrefs.clear();
    mainName.clear();
    std::ifstream f(displaysConfPath());
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ss(line);
        std::string con, kv;
        ss >> con;
        if (con.empty()) continue;
        DisplayPrefs& p = displayPrefs[con];
        while (ss >> kv) {
            auto eq = kv.find('=');
            if (eq == std::string::npos) continue;
            std::string k = kv.substr(0, eq), v = kv.substr(eq + 1);
            if (k == "mode") sscanf(v.c_str(), "%dx%d@%d", &p.w, &p.h, &p.hz);
            else if (k == "scale") p.scale = atof(v.c_str());
            else if (k == "transform") {
                for (int i = 0; i < 4; i++)
                    if (v == kTransforms[i]) p.transform = i;
            } else if (k == "pos") p.hasPos = sscanf(v.c_str(), "%d,%d", &p.x, &p.y) == 2;
            else if (k == "main" || k == "primary") p.main = yes(v);
            else if (k == "enabled") p.enabled = yes(v);
        }
        if (p.main) mainName = con;
    }
    if (const char* m = getenv("SPHERE_MAIN_DISPLAY"); m && *m && mainName.empty()) mainName = m;
}

// No saved scale: from the screen's density when it reports a size (HiDPI panels and 4K monitors
// at 2x, the 1.5x laptops of ~150-190 dpi), else 1. sphere-displays (at login) and Settings decide
// the same way from then on.
static float autoScale(wlr_output* o, int width, bool builtin) {
    if (const char* sc = getenv("SPHERE_SCALE")) return std::max(0.5f, (float)atof(sc));
    if (o->phys_width <= 0 || width <= 0) return 1;
    double dpi = width / (o->phys_width / 25.4);
    if (dpi >= 190) return 2;
    if (builtin && dpi >= 150) return 1.5f;
    return 1;
}

static wlr_output_mode* findMode(wlr_output* o, const DisplayPrefs& p) {
    wlr_output_mode* best = nullptr;
    wlr_output_mode* m;
    wl_list_for_each(m, &o->modes, link) {
        if (m->width != p.w || m->height != p.h) continue;
        if (p.hz && (int)std::lround(m->refresh / 1000.0) == p.hz) return m;
        if (!best || m->refresh > best->refresh) best = m;
    }
    return p.hz ? nullptr : best;
}

// ---------------------------------------------------------------- one screen
Output::Output(Server* srv, wlr_output* o) : s(srv), out(o) {
    o->data = this;
    builtin = isBuiltin(o->name);
    wlr_output_init_render(o, s->allocator, s->renderer);
    s->loadDisplayPrefs();   // re-read: Settings may have saved since the last screen came
    DisplayPrefs p = s->displayPrefs.count(o->name) ? s->displayPrefs[o->name] : DisplayPrefs{};
    // never turn off the only screen there is
    bool others = false;
    for (Output* x : s->outputs) others |= x->active();
    bool enable = p.enabled || !others;

    auto commit = [&](bool saved) {
        wlr_output_state st;
        wlr_output_state_init(&st);
        wlr_output_state_set_enabled(&st, enable);
        wlr_output_mode* mode = saved && p.w ? findMode(o, p) : nullptr;
        int width = 0;
        if (mode) wlr_output_state_set_mode(&st, mode), width = mode->width;
        else if (saved && p.w && !wl_list_empty(&o->modes)) wlr_output_state_set_custom_mode(&st, p.w, p.h, p.hz * 1000), width = p.w;
        else if (wlr_output_mode* m = wlr_output_preferred_mode(o)) wlr_output_state_set_mode(&st, m), width = m->width;
        // headless tests: SPHERE_HEADLESS_SIZE=1440x900 (outputs without modes take any size)
        if (const char* hs = getenv("SPHERE_HEADLESS_SIZE"); hs && wl_list_empty(&o->modes)) {
            int w = 0, h = 0;
            if (sscanf(hs, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) wlr_output_state_set_custom_mode(&st, w, h, 0);
        }
        float sc = saved && p.scale > 0 ? (float)p.scale : autoScale(o, width, builtin);
        wlr_output_state_set_scale(&st, sc);
        if (saved && p.transform >= 0) wlr_output_state_set_transform(&st, (wl_output_transform)p.transform);
        bool ok = wlr_output_commit_state(o, &st);
        wlr_output_state_finish(&st);
        return ok;
    };
    if (!commit(true)) {
        fprintf(stderr, "[compositor] %s: the saved setup failed, using the preferred mode\n", o->name);
        commit(false);
    }

    frame.on(&o->events.frame, [this](void*) {
        if (!so) return;
        s->tickAnims();
        s->tickOverview();
        s->updateBlur();
        wlr_scene_output_commit(so, nullptr);
        timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        wlr_scene_output_send_frame_done(so, &now);
    });
    requestState.on(&o->events.request_state, [this](void* d) {
        // nested (a window on another desktop) or headless: the host resized us
        auto* ev = static_cast<wlr_output_event_request_state*>(d);
        wlr_output_commit_state(out, ev->state);
        s->outputsChanged();
    });
    destroy.on(&o->events.destroy, [this](void*) { delete this; });

    s->outputs.push_back(this);
    if (enable) place(p.hasPos, p.x, p.y);
    fprintf(stderr, "[compositor] output %s%s %dx%d @%.2f%s\n", o->name, builtin ? " (built-in)" : "", o->width,
            o->height, o->scale, enable ? "" : " (off: displays.conf)");
}

// In the layout (at x, y, or right of the others), with a scene output tied to it. wlroots drops the
// scene output when the screen leaves the layout, so a screen turned back on gets a new one.
void Output::place(bool hasPos, int x, int y) {
    bool fresh = wlr_output_layout_get(s->layout, out) == nullptr;
    wlr_output_layout_output* lo = hasPos ? wlr_output_layout_add(s->layout, out, x, y) : wlr_output_layout_add_auto(s->layout, out);
    if (!lo || !fresh) return;
    if (!so) {
        so = wlr_scene_output_create(s->scene, out);
        soDestroy.on(&so->events.destroy, [this](void*) {
            soDestroy.off();
            so = nullptr;
        });
    }
    wlr_scene_output_layout_add_output(s->sceneLayout, lo, so);
}

Output::~Output() {
    s->outputs.remove(this);
    if (so) {
        soDestroy.off();
        so = nullptr;   // wlroots destroys it with the output
    }
    // the shell's own surfaces move to the main display; ones made for this screen close
    std::vector<wlr_layer_surface_v1*> close;
    for (LayerSurf* l : s->layers) {
        if (l->ls->output != out) continue;
        l->ls->output = nullptr;
        if (!l->autoOutput) close.push_back(l->ls);
    }
    for (View* v : s->views)
        if (v->lastOutput == this) v->lastOutput = nullptr;   // outBox still says where it was
    for (wlr_layer_surface_v1* ls : close) wlr_layer_surface_v1_destroy(ls);
    s->outputsChanged();
}

// ---------------------------------------------------------------- which screen
Output* Server::outputAt(double lx, double ly) {
    wlr_output* o = wlr_output_layout_output_at(layout, lx, ly);
    if (o) return static_cast<Output*>(o->data);
    return primaryOutput();
}

Output* Server::primaryOutput() {
    if (wlr_output* o = wlr_output_layout_output_at(layout, cursor->x, cursor->y)) return static_cast<Output*>(o->data);
    return mainOutput();
}

Output* Server::mainOutput() {
    Output *first = nullptr, *built = nullptr;
    for (Output* o : outputs) {
        if (!o->active()) continue;
        if (!mainName.empty() && mainName == o->out->name) return o;
        if (!first) first = o;
        if (o->builtin && !built) built = o;
    }
    return built ? built : first;
}

Output* Server::outputNear(Output* from, int dir) {
    if (!from) return mainOutput();
    std::vector<Output*> act;
    for (Output* o : outputs)
        if (o->active()) act.push_back(o);
    if (dir == 4) {
        for (size_t i = 0; i < act.size(); i++)
            if (act[i] == from) return act[(i + 1) % act.size()];
        return act.empty() ? nullptr : act.front();
    }
    const wlr_box& f = from->full;
    double fx = f.x + f.width / 2.0, fy = f.y + f.height / 2.0;
    Output* best = nullptr;
    double bestD = 1e18;
    for (Output* o : act) {
        if (o == from) continue;
        const wlr_box& b = o->full;
        double cx = b.x + b.width / 2.0, cy = b.y + b.height / 2.0, dx = cx - fx, dy = cy - fy;
        bool ok = dir == 0 ? dx < 0 && std::fabs(dx) >= std::fabs(dy) * 0.5
                : dir == 1 ? dx > 0 && std::fabs(dx) >= std::fabs(dy) * 0.5
                : dir == 2 ? dy < 0 && std::fabs(dy) >= std::fabs(dx) * 0.5
                           : dy > 0 && std::fabs(dy) >= std::fabs(dx) * 0.5;
        double d = dx * dx + dy * dy;
        if (ok && d < bestD) best = o, bestD = d;
    }
    return best;
}

float Server::maxScale() {
    float m = 1;
    for (Output* o : outputs)
        if (o->out->enabled) m = std::max(m, o->out->scale);
    return m;
}

// ---------------------------------------------------------------- windows between screens
static int mapAxis(int pos, int size, int fromPos, int fromSize, int toPos, int toSize) {
    if (toSize <= size) return toPos;
    double rel = fromSize > size ? std::clamp((double)(pos - fromPos) / (fromSize - size), 0.0, 1.0) : 0.5;
    return toPos + (int)std::lround(rel * (toSize - size));
}

// Moves a window to another screen: the same place relative to the work area (smaller if it would
// not fit), zoomed / full-screen again there, its un-zoomed size kept for later.
void Server::moveToOutput(View* v, Output* to) {
    if (!v || !to || !to->active()) return;
    Output* was = v->lastOutput;
    if (was == to && was->active()) return;
    endAnims(v, true);
    wlr_box from = was && was->active() ? was->usable : v->outBox;
    wlr_box u = to->usable.width > 0 ? to->usable : to->full;
    if (from.width <= 0 || from.height <= 0) from = u;
    if (v->ftl && was && was != to) wlr_foreign_toplevel_handle_v1_output_leave(v->ftl, was->out);
    v->lastOutput = to;
    v->outBox = u;
    if (v->ftl) wlr_foreign_toplevel_handle_v1_output_enter(v->ftl, to->out);

    auto mapBox = [&](wlr_box c) {   // a content box from `from` to `u`
        int th = v->titleH();
        c.width = std::min(c.width, u.width);
        c.height = std::min(c.height, std::max(1, u.height - th));
        int fx = mapAxis(c.x, c.width, from.x, from.width, u.x, u.width);
        int fy = mapAxis(c.y - th, c.height + th, from.y, from.height, u.y, u.height);
        return wlr_box{fx, fy + th, c.width, c.height};
    };
    if (v->restore.width > 0) v->restore = mapBox(v->restore);
    if (v->fullscreen) v->setFullscreen(true);
    else if (v->maximized) v->setMaximized(true);
    else {
        wlr_box c = v->contentBox();
        wlr_box n = mapBox(c);
        if (n.width != c.width || n.height != c.height) v->setContent(n);
        else v->moveTo(n.x, n.y - v->titleH());
    }
    v->deco.update();   // the frame's pixels follow the new screen's scale
    for (Output* o : outputs) wlr_output_schedule_frame(o->out);
}

static void shiftView(View* v, int dx, int dy) {
    v->moveTo(v->x + dx, v->y + dy);
    v->requested.x += dx;
    v->requested.y += dy;
    if (v->restore.width > 0) {
        v->restore.x += dx;
        v->restore.y += dy;
    }
}

void Server::outputsChanged() {
    // 1. a screen that moved in the layout takes its windows along
    for (Output* o : outputs) {
        wlr_box now{};
        if (o->active()) wlr_output_layout_get_box(layout, o->out, &now);
        if (o->full.width <= 0 || now.width <= 0) continue;
        int dx = now.x - o->full.x, dy = now.y - o->full.y;
        if (!dx && !dy) continue;
        for (View* v : views)
            if (v->lastOutput == o) shiftView(v, dx, dy);
    }
    // 2. the shell's surfaces live on the main display; those made for a screen that is off close
    Output* m = mainOutput();
    std::vector<wlr_layer_surface_v1*> close;
    std::vector<Output*> rearrange;
    for (LayerSurf* l : layers) {
        Output* lo = l->ls->output ? static_cast<Output*>(l->ls->output->data) : nullptr;
        if (l->autoOutput) {
            if (m && lo != m) {
                l->ls->output = m->out;
                if (lo) rearrange.push_back(lo);
            }
        } else if (lo && !lo->active()) close.push_back(l->ls);
    }
    for (wlr_layer_surface_v1* ls : close) wlr_layer_surface_v1_destroy(ls);
    // 3. work areas
    for (Output* o : outputs) {
        if (o->active()) arrangeLayers(o);
        else o->full = o->usable = {};
    }
    // 4. windows on no screen (it went away, was turned off, or shrank under them) go to the main one
    for (View* v : views) {
        if (!v->placed || !v->mapped) continue;
        Output* lo = v->lastOutput;
        bool ok = lo && lo->active();
        if (ok) {
            wlr_box f = v->frameBox();
            wlr_box bar{f.x, f.y, std::max(1, f.width), std::max(24, v->titleH())};   // something to grab
            ok = wlr_output_layout_intersects(layout, nullptr, &bar);
        }
        if (!ok && m) {
            if (lo && lo->active()) v->outBox = lo->usable;
            v->lastOutput = lo && lo->active() ? lo : nullptr;
            moveToOutput(v, lo && lo->active() ? lo : m);
            if (v->lastOutput == lo && lo) {   // shrank under it, same screen: pull it back in
                wlr_box u = lo->usable;
                wlr_box f = v->frameBox();
                int nx = std::clamp(f.x, u.x, std::max(u.x, u.x + u.width - f.width));
                int ny = std::clamp(f.y, u.y, std::max(u.y, u.y + u.height - f.height));
                v->moveTo(nx, ny);
            }
        } else if (ok) {
            v->outBox = lo->usable;
        }
    }
    updateOutputConfig();
    overviewScreensChanged();
    shotScreensChanged();
    // the pointer never stays on a screen that is gone
    if (m && cursor && !wlr_output_layout_output_at(layout, cursor->x, cursor->y)) {
        wlr_cursor_warp(cursor, nullptr, m->full.x + m->full.width / 2.0, m->full.y + m->full.height / 2.0);
        pointerRefocus();
    }
    for (Output* o : outputs)
        if (o->out->enabled) wlr_output_schedule_frame(o->out);
}

// ---------------------------------------------------------------- work area
void Server::arrangeLayers(Output* o) {
    wlr_box full{};
    wlr_output_layout_get_box(layout, o->out, &full);
    o->full = full;
    wlr_box usable = full;
    // exclusive zones first (top to bottom), then everything else in what is left
    const zwlr_layer_shell_v1_layer order[] = {ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, ZWLR_LAYER_SHELL_V1_LAYER_TOP,
                                               ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND};
    for (int pass = 0; pass < 2; pass++)
        for (auto layer : order)
            for (LayerSurf* l : layers) {
                if (l->ls->output != o->out || l->ls->current.layer != layer || !l->ls->initialized) continue;
                bool excl = l->ls->current.exclusive_zone > 0;
                if ((pass == 0) != excl) continue;
                wlr_scene_layer_surface_v1_configure(l->scene, &full, &usable);
                int lx, ly;
                wlr_scene_node_coords(&l->scene->tree->node, &lx, &ly);
                wlr_scene_node_set_position(&l->popups->node, lx, ly);
            }
    bool changed = usable.x != o->usable.x || usable.y != o->usable.y || usable.width != o->usable.width ||
                   usable.height != o->usable.height;
    o->usable = usable;
    if (changed)
        for (View* v : views) {
            if (v->lastOutput != o) continue;
            v->outBox = usable;
            if (v->maximized) v->setMaximized(true);
            if (v->fullscreen) v->setFullscreen(true);
        }
}

void Server::arrangeAll() { outputsChanged(); }

void Server::updateOutputConfig() {
    wlr_output_configuration_v1* cfg = wlr_output_configuration_v1_create();
    for (Output* o : outputs) {
        wlr_output_configuration_head_v1* h = wlr_output_configuration_head_v1_create(cfg, o->out);
        wlr_box b{};
        wlr_output_layout_get_box(layout, o->out, &b);
        h->state.enabled = o->active();
        h->state.x = b.x;
        h->state.y = b.y;
    }
    wlr_output_manager_v1_set_configuration(outputMgr, cfg);
}

static bool applyConfig(Server* s, wlr_output_configuration_v1* cfg, bool test) {
    bool ok = true;
    // never turn every screen off
    bool anyOn = false;
    wlr_output_configuration_head_v1* h;
    wl_list_for_each(h, &cfg->heads, link) anyOn |= h->state.enabled;
    if (!anyOn) return false;
    wl_list_for_each(h, &cfg->heads, link) {
        wlr_output_state st;
        wlr_output_state_init(&st);
        wlr_output_head_v1_state_apply(&h->state, &st);
        if (test) ok &= wlr_output_test_state(h->state.output, &st);
        else ok &= wlr_output_commit_state(h->state.output, &st);
        wlr_output_state_finish(&st);
    }
    if (!test && ok) {
        // turned off first (their windows wait for the new layout), then placed
        wl_list_for_each(h, &cfg->heads, link)
            if (!h->state.enabled) wlr_output_layout_remove(s->layout, h->state.output);
        wl_list_for_each(h, &cfg->heads, link) {
            if (!h->state.enabled) continue;
            if (auto* o = static_cast<Output*>(h->state.output->data)) o->place(true, h->state.x, h->state.y);
        }
    }
    return ok;
}

void Server::setupOutputs() {
    loadDisplayPrefs();
    newOutput.on(&backend->events.new_output, [this](void* d) { new Output(this, static_cast<wlr_output*>(d)); });
    layoutChange.on(&layout->events.change, [this](void*) { outputsChanged(); });

    outputMgr = wlr_output_manager_v1_create(dpy);
    outApply.on(&outputMgr->events.apply, [this](void* d) {
        auto* cfg = static_cast<wlr_output_configuration_v1*>(d);
        loadDisplayPrefs();   // sphere-displays applies what Settings saved: the main display may have changed
        if (applyConfig(this, cfg, false)) wlr_output_configuration_v1_send_succeeded(cfg);
        else wlr_output_configuration_v1_send_failed(cfg);
        wlr_output_configuration_v1_destroy(cfg);
        outputsChanged();
        for (View* v : views) v->deco.update();   // the frame's pixels follow the scale
    });
    outTest.on(&outputMgr->events.test, [this](void* d) {
        auto* cfg = static_cast<wlr_output_configuration_v1*>(d);
        if (applyConfig(this, cfg, true)) wlr_output_configuration_v1_send_succeeded(cfg);
        else wlr_output_configuration_v1_send_failed(cfg);
        wlr_output_configuration_v1_destroy(cfg);
    });

    gamma = wlr_gamma_control_manager_v1_create(dpy);
    setGamma.on(&gamma->events.set_gamma, [](void* d) {
        auto* ev = static_cast<wlr_gamma_control_manager_v1_set_gamma_event*>(d);
        wlr_output_state st;
        wlr_output_state_init(&st);
        if (wlr_gamma_control_v1_apply(ev->control, &st)) {
            if (!wlr_output_test_state(ev->output, &st)) wlr_gamma_control_v1_send_failed_and_destroy(ev->control);
            else wlr_output_commit_state(ev->output, &st);
        }
        wlr_output_state_finish(&st);
    });
}

} // namespace sc
