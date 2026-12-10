// sphere-compositor: windows (xdg-shell, Xwayland), layer surfaces, popups, focus, decorations,
// wlr-foreign-toplevel (the shell's Dock and menu bar), xdg-activation.
#include "server.h"

namespace sc {

constexpr int kTitleH = 28;

// ================================================================== View
wlr_surface* View::surface() const {
    if (xdg) return xdg->base->surface;
    if (xw) return xw->surface;
    return nullptr;
}
std::string View::title() const {
    const char* t = xdg ? xdg->title : xw ? xw->title : nullptr;
    return t ? t : "";
}
std::string View::appId() const {
    const char* t = xdg ? xdg->app_id : xw ? xw->class_ : nullptr;
    return t ? t : "";
}
int View::titleH() const { return ssd && !fullscreen ? kTitleH : 0; }
wlr_box View::geo() const {
    if (xdg) return xdg->base->geometry;
    if (xw) return {0, 0, xw->width, xw->height};
    return {};
}
wlr_box View::contentBox() const {
    wlr_box g = geo();
    return {x, y + titleH(), g.width, g.height};
}
wlr_box View::frameBox() const {
    wlr_box g = geo();
    return {x, y, g.width, g.height + titleH()};
}

void View::moveTo(int nx, int ny) {
    x = nx;
    y = ny;
    wlr_scene_node_set_position(&tree->node, x, y);
    if (xw) {
        wlr_box c = contentBox();
        wlr_xwayland_surface_configure(xw, c.x, c.y, c.width, c.height);
    }
}

void View::setContent(const wlr_box& b) {
    requested = b;
    x = b.x;
    y = b.y - titleH();
    wlr_scene_node_set_position(&tree->node, x, y);
    if (xdg) wlr_xdg_toplevel_set_size(xdg, b.width, b.height);
    else if (xw) wlr_xwayland_surface_configure(xw, b.x, b.y, b.width, b.height);
}

void View::sync() {
    if (!content) return;
    // (wlroots' xdg scene tree already puts the window geometry's corner at its origin)
    wlr_scene_node_set_position(&content->node, 0, titleH());
    deco.update();
}

void View::setActivated(bool on) {
    if (xdg) wlr_xdg_toplevel_set_activated(xdg, on);
    else if (xw) {
        wlr_xwayland_surface_activate(xw, on);
        if (on) wlr_xwayland_surface_restack(xw, nullptr, XCB_STACK_MODE_ABOVE);
    }
    if (ftl) wlr_foreign_toplevel_handle_v1_set_activated(ftl, on);
    deco.active = on;
    deco.update();
}

void View::setMaximized(bool on) {
    Output* o = lastOutput ? lastOutput : s->outputAt(x + 10, y + 10);
    if (!o) return;
    wlr_box before = frameBox();
    bool was = maximized;
    if (on && !maximized) restore = contentBox();
    maximized = on;
    if (xdg) {
        wlr_xdg_toplevel_set_maximized(xdg, on);
        wlr_xdg_toplevel_set_tiled(xdg, on ? WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT : WLR_EDGE_NONE);
    } else if (xw) wlr_xwayland_surface_set_maximized(xw, on, on);
    if (fullscreen) return;
    if (on) {
        wlr_box u = o->usable;
        setContent({u.x, u.y + titleH(), u.width, u.height - titleH()});
    } else if (restore.width > 0) setContent(restore);
    if (ftl) wlr_foreign_toplevel_handle_v1_set_maximized(ftl, on);
    if (was != on) s->animZoom(this, before, {x, y, requested.width, requested.height + titleH()});
}

void View::setFullscreen(bool on) {
    Output* o = lastOutput ? lastOutput : s->outputAt(x + 10, y + 10);
    if (!o) return;
    if (on && !fullscreen && !maximized) restore = contentBox();
    bool was = fullscreen;
    wlr_box before = frameBox();
    fullscreen = on;
    if (xdg) wlr_xdg_toplevel_set_fullscreen(xdg, on);
    else if (xw) wlr_xwayland_surface_set_fullscreen(xw, on);
    wlr_scene_node_reparent(&tree->node, on ? s->lFull : s->lViews);
    if (on) setContent(o->full);
    else if (was) {
        if (maximized) setMaximized(true);
        else if (restore.width > 0) setContent(restore);
    }
    sync();
    if (ftl) wlr_foreign_toplevel_handle_v1_set_fullscreen(ftl, on);
    if (was != on) s->animZoom(this, before, {x, y, requested.width, requested.height + titleH()});
}

void View::setMinimized(bool on) {
    if (minimized == on) return;
    if (on) s->saveMinimizedPicture(this);   // for the Dock's tile, before the shell hears of it
    if (on) s->animMinimize(this, true);   // snapshot while it is still shown
    minimized = on;
    if (xw) wlr_xwayland_surface_set_minimized(xw, on);
    wlr_scene_node_set_enabled(&tree->node, !on && mapped);
    if (!on) s->animMinimize(this, false);
    if (ftl) wlr_foreign_toplevel_handle_v1_set_minimized(ftl, on);
    if (on && s->focused == this) {
        setActivated(false);
        s->focused = nullptr;
        s->focusTop();
    }
}

void View::close() {
    if (xdg) wlr_xdg_toplevel_send_close(xdg);
    else if (xw) wlr_xwayland_surface_close(xw);
}

void View::updateForeign() {
    if (!ftl) return;
    wlr_foreign_toplevel_handle_v1_set_title(ftl, title().c_str());
    wlr_foreign_toplevel_handle_v1_set_app_id(ftl, appId().c_str());
}

void View::updateOutput() {
    wlr_box f = frameBox();
    Output* o = s->outputAt(f.x + f.width / 2.0, f.y + f.height / 2.0);
    if (o && o->usable.width > 0) outBox = o->usable;
    if (o == lastOutput) return;
    if (ftl && lastOutput) wlr_foreign_toplevel_handle_v1_output_leave(ftl, lastOutput->out);
    lastOutput = o;
    deco.update();   // dragged onto a screen of another scale: the frame is drawn for that one
    if (ftl && o) wlr_foreign_toplevel_handle_v1_output_enter(ftl, o->out);
}

// new windows: centred in the work area of the screen under the pointer, cascaded off earlier ones
void View::place() {
    Output* o = s->primaryOutput();
    if (!o) return;
    wlr_box u = o->usable, g = geo();
    if (xw && (xw->x || xw->y)) {   // X11 windows that asked for a place
        moveTo(xw->x, xw->y - titleH());
        return;
    }
    int fw = g.width, fh = g.height + titleH();
    int nx = u.x + (u.width - fw) / 2, ny = u.y + std::max(0, (u.height - fh) / 3);
    for (int i = 0; i < 20; i++) {
        bool clash = false;
        for (View* v : s->views)
            if (v != this && v->mapped && !v->minimized && v->x == nx && v->y == ny) clash = true;
        if (!clash) break;
        nx += 26;
        ny += 26;
    }
    nx = std::max(u.x, std::min(nx, u.x + u.width - std::min(fw, u.width)));
    ny = std::max(u.y, std::min(ny, u.y + u.height - kTitleH));
    moveTo(nx, ny);
}

void View::onMap() {
    mapped = true;
    if (!placed) {
        place();
        placed = true;
    }
    wlr_scene_node_set_enabled(&tree->node, true);
    deco.rule = s->ruleFor(appId());
    deco.raiseOver();
    sync();
    ftl = wlr_foreign_toplevel_handle_v1_create(s->ftlMgr);
    updateForeign();
    updateOutput();
    if (lastOutput) wlr_foreign_toplevel_handle_v1_output_enter(ftl, lastOutput->out);
    fActivate.on(&ftl->events.request_activate, [this](void*) {
        if (minimized) setMinimized(false);
        s->focusView(this);
    });
    fClose.on(&ftl->events.request_close, [this](void*) { close(); });
    fMin.on(&ftl->events.request_minimize, [this](void* d) {
        setMinimized(static_cast<wlr_foreign_toplevel_handle_v1_minimized_event*>(d)->minimized);
    });
    fMax.on(&ftl->events.request_maximize, [this](void* d) {
        setMaximized(static_cast<wlr_foreign_toplevel_handle_v1_maximized_event*>(d)->maximized);
    });
    fFull.on(&ftl->events.request_fullscreen, [this](void* d) {
        setFullscreen(static_cast<wlr_foreign_toplevel_handle_v1_fullscreen_event*>(d)->fullscreen);
    });
    fRect.on(&ftl->events.set_rectangle, [this](void* d) {
        // the shell tells where this window's Dock icon is (surface-local): genie target
        auto* e = static_cast<wlr_foreign_toplevel_handle_v1_set_rectangle_event*>(d);
        icon = {};
        if (e->width <= 0 || e->height <= 0 || !e->surface) return;
        for (LayerSurf* l : s->layers) {
            if (l->ls->surface != e->surface) continue;
            int lx, ly;
            wlr_scene_node_coords(&l->scene->tree->node, &lx, &ly);
            icon = {lx + e->x, ly + e->y, e->width, e->height};
        }
    });
    fDestroy.on(&ftl->events.destroy, [this](void*) {
        fActivate.off(); fClose.off(); fMin.off(); fMax.off(); fFull.off(); fRect.off(); fDestroy.off();
        ftl = nullptr;
    });
    s->focusView(this);
    s->overviewMapped(this);
    s->animOpen(this);
}

void View::onUnmap() {
    s->overviewForget(this);
    s->shotForget(this);
    s->animClose(this);   // a snapshot before the tree goes
    mapped = false;
    wlr_scene_node_set_enabled(&tree->node, false);
    if (s->grabView == this) {
        s->mode = CursorMode::Passthrough;
        s->grabView = nullptr;
    }
    if (ftl) {
        wlr_foreign_toplevel_handle_v1_destroy(ftl);   // fDestroy clears ftl
        ftl = nullptr;
    }
    lastOutput = nullptr;
    if (s->focused == this) {
        s->focused = nullptr;
        s->focusTop();
    }
    if (s->lastClickView == this) s->lastClickView = nullptr;
}

View* Server::viewFor(wlr_surface* surface) {
    if (!surface) return nullptr;
    wlr_surface* root = wlr_surface_get_root_surface(surface);
    for (View* v : views)
        if (v->surface() == root) return v;
    if (wlr_xdg_popup* p = wlr_xdg_popup_try_from_wlr_surface(root)) {
        while (p) {
            wlr_xdg_surface* parent = p->parent ? wlr_xdg_surface_try_from_wlr_surface(p->parent) : nullptr;
            if (!parent) break;
            if (parent->role == WLR_XDG_SURFACE_ROLE_TOPLEVEL) return viewFor(parent->surface);
            p = parent->popup;
        }
    }
    return nullptr;
}

// ================================================================== focus
static void keyboardEnter(Server* s, wlr_surface* surf) {
    wlr_keyboard* kb = wlr_seat_get_keyboard(s->seat);
    if (!surf) {
        wlr_seat_keyboard_notify_clear_focus(s->seat);
        return;
    }
    if (kb) wlr_seat_keyboard_notify_enter(s->seat, surf, kb->keycodes, kb->num_keycodes, &kb->modifiers);
    else wlr_seat_keyboard_notify_enter(s->seat, surf, nullptr, 0, nullptr);
}

void Server::focusView(View* v, bool raise) {
    if (!v || !v->mapped) return;
    if (v->minimized) v->setMinimized(false);
    if (raise) {
        wlr_scene_node_raise_to_top(&v->tree->node);
        views.remove(v);
        views.push_front(v);
    }
    if (focused != v) {
        if (focused) focused->setActivated(false);
        focused = v;
        v->setActivated(true);
    }
    // a layer surface that holds the keyboard (Spotlight, Launchpad) keeps it
    if (layerFocus && layerFocus->ls->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE)
        return;
    layerFocus = nullptr;
    keyboardEnter(this, v->surface());
}

void Server::focusTop() {
    for (View* v : views)
        if (v->mapped && !v->minimized) {
            focusView(v, false);
            return;
        }
    if (focused) focused->setActivated(false);
    focused = nullptr;
    if (!layerFocus) keyboardEnter(this, nullptr);
}

void Server::focusLayer(LayerSurf* l) {
    if (!l || !l->mapped) return;
    layerFocus = l;
    keyboardEnter(this, l->ls->surface);
}

void Server::cycle(bool backward) {
    std::vector<View*> list;
    for (View* v : views)
        if (v->mapped) list.push_back(v);
    if (list.size() < 2) {
        if (!list.empty()) focusView(list[0]);
        return;
    }
    if (backward) focusView(list.back());
    else {
        // the front window goes to the back of the line, the next one comes forward
        View* front = list[0];
        focusView(list[1]);
        views.remove(front);
        views.push_back(front);
        wlr_scene_node_lower_to_bottom(&front->tree->node);
    }
}

// ================================================================== popups
static void newPopup(Server* s, wlr_xdg_popup* popup) {
    wlr_xdg_surface* parent = popup->parent ? wlr_xdg_surface_try_from_wlr_surface(popup->parent) : nullptr;
    wlr_scene_tree* parentTree = nullptr;
    if (parent) parentTree = static_cast<wlr_scene_tree*>(parent->data);
    else if (wlr_layer_surface_v1* ls = popup->parent ? wlr_layer_surface_v1_try_from_wlr_surface(popup->parent) : nullptr)
        if (auto* l = static_cast<LayerSurf*>(ls->data)) parentTree = l->popups;
    if (!parentTree) return;
    wlr_scene_tree* t = wlr_scene_xdg_surface_create(parentTree, popup->base);
    popup->base->data = t;

    struct P {
        Server* s;
        wlr_xdg_popup* p;
        Hook commit, destroy, reposition;
    };
    auto* pp = new P{s, popup, {}, {}, {}};
    auto unconstrain = [pp] {
        // keep it on the screen the parent is on
        wlr_xdg_popup* p = pp->p;
        int lx = 0, ly = 0;
        wlr_scene_tree* pt = static_cast<wlr_scene_tree*>(static_cast<wlr_scene_tree*>(p->base->data)->node.parent);
        if (pt) wlr_scene_node_coords(&pt->node, &lx, &ly);
        Output* o = pp->s->outputAt(lx + p->scheduled.geometry.x, ly + p->scheduled.geometry.y);
        if (!o) return;
        wlr_box box = {o->full.x - lx, o->full.y - ly, o->full.width, o->full.height};
        wlr_xdg_popup_unconstrain_from_box(p, &box);
    };
    pp->commit.on(&popup->base->surface->events.commit, [pp, unconstrain](void*) {
        if (pp->p->base->initial_commit) {
            unconstrain();
            wlr_xdg_surface_schedule_configure(pp->p->base);
        }
    });
    pp->reposition.on(&popup->events.reposition, [unconstrain](void*) { unconstrain(); });
    pp->destroy.on(&popup->events.destroy, [pp](void*) { delete pp; });
}

// ================================================================== layer surfaces
LayerSurf::LayerSurf(Server* srv, wlr_layer_surface_v1* l) : s(srv), ls(l) {
    kind = Kind::Layer;
    l->data = this;
    if (!l->output) {   // no screen named: the main display (the shell's menu bar, Dock, popups)
        autoOutput = true;
        Output* o = s->mainOutput();
        if (!o) {
            wlr_layer_surface_v1_destroy(l);
            delete this;   // (not reached through destroy: the listeners are not set yet)
            return;
        }
        l->output = o->out;
    } else if (auto* o = static_cast<Output*>(l->output->data); !o || !o->active()) {
        // a screen that is off (or going): nothing to configure it to
        wlr_layer_surface_v1_destroy(l);
        delete this;
        return;
    }
    wlr_scene_tree* parent = s->lBackground;
    switch (l->pending.layer) {
    case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM: parent = s->lBottom; break;
    case ZWLR_LAYER_SHELL_V1_LAYER_TOP: parent = s->lTop; break;
    case ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY: parent = s->lOverlay; break;
    default: break;
    }
    scene = wlr_scene_layer_surface_v1_create(parent, l);
    scene->tree->node.data = static_cast<Tagged*>(this);
    popups = wlr_scene_tree_create(s->lPopups);
    s->layers.push_back(this);

    commit.on(&l->surface->events.commit, [this](void*) {
        if (!ls->initialized) return;
        // a change of layer moves it to that layer's tree
        wlr_scene_tree* want = s->lBackground;
        switch (ls->current.layer) {
        case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM: want = s->lBottom; break;
        case ZWLR_LAYER_SHELL_V1_LAYER_TOP: want = s->lTop; break;
        case ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY: want = s->lOverlay; break;
        default: break;
        }
        if (scene->tree->node.parent != want) wlr_scene_node_reparent(&scene->tree->node, want);
        if (ls->current.committed || ls->initial_commit)
            if (Output* o = ls->output ? static_cast<Output*>(ls->output->data) : nullptr) s->arrangeLayers(o);
        // keyboard: Spotlight / Launchpad take it while they are up, and give it back after
        bool wants = ls->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE &&
                     ls->current.layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP;
        if (mapped && wants && s->layerFocus != this) s->focusLayer(this);
        else if (s->layerFocus == this && ls->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE) {
            s->layerFocus = nullptr;
            s->focused = nullptr;
            s->focusTop();
        }
    });
    map.on(&l->surface->events.map, [this](void*) {
        mapped = true;
        if (Output* o = ls->output ? static_cast<Output*>(ls->output->data) : nullptr) s->arrangeLayers(o);
        if (ls->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE &&
            ls->current.layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP)
            s->focusLayer(this);
    });
    unmap.on(&l->surface->events.unmap, [this](void*) {
        mapped = false;
        if (s->layerFocus == this) {
            s->layerFocus = nullptr;
            View* f = s->focused;
            s->focused = nullptr;
            if (f && f->mapped && !f->minimized) s->focusView(f, false);
            else s->focusTop();
        }
        if (Output* o = ls->output ? static_cast<Output*>(ls->output->data) : nullptr) s->arrangeLayers(o);
    });
    destroy.on(&l->events.destroy, [this](void*) { delete this; });
    newPopup.on(&l->events.new_popup, [](void*) {});   // handled through xdg_shell.new_popup
}

LayerSurf::~LayerSurf() {
    if (!scene) return;   // refused in the constructor: ls is gone already, nothing was set up
    if (s->layerFocus == this) s->layerFocus = nullptr;
    s->layers.remove(this);
    wlr_scene_node_destroy(&popups->node);
    if (ls->output)
        if (Output* o = static_cast<Output*>(ls->output->data)) s->arrangeLayers(o);
}

// ================================================================== Xwayland override-redirect
Unmanaged::Unmanaged(Server* srv, wlr_xwayland_surface* x) : s(srv), xw(x) {
    kind = Kind::Unmanaged;
    associate.on(&x->events.associate, [this](void*) {
        map.on(&xw->surface->events.map, [this](void*) {
            tree = wlr_scene_subsurface_tree_create(s->lUnmanaged, xw->surface);
            tree->node.data = static_cast<Tagged*>(this);
            wlr_scene_node_set_position(&tree->node, xw->x, xw->y);
        });
        unmap.on(&xw->surface->events.unmap, [this](void*) {
            if (tree) wlr_scene_node_destroy(&tree->node);
            tree = nullptr;
        });
    });
    dissociate.on(&x->events.dissociate, [this](void*) { map.off(); unmap.off(); });
    configure.on(&x->events.request_configure, [this](void* d) {
        auto* ev = static_cast<wlr_xwayland_surface_configure_event*>(d);
        wlr_xwayland_surface_configure(xw, ev->x, ev->y, ev->width, ev->height);
    });
    setGeometry.on(&x->events.set_geometry, [this](void*) {
        if (tree) wlr_scene_node_set_position(&tree->node, xw->x, xw->y);
    });
    destroy.on(&x->events.destroy, [this](void*) { delete this; });
}
Unmanaged::~Unmanaged() {
    if (tree) wlr_scene_node_destroy(&tree->node);
}

// ================================================================== windows
static View* newView(Server* s) {
    auto* v = new View();
    v->kind = Kind::View;
    v->s = s;
    v->tree = wlr_scene_tree_create(s->lViews);
    v->tree->node.data = static_cast<Tagged*>(v);
    wlr_scene_node_set_enabled(&v->tree->node, false);
    v->deco.create(v);
    s->views.push_back(v);
    return v;
}

static void freeView(View* v) {
    Server* s = v->s;
    if (v->mapped) v->onUnmap();
    s->endAnims(v, false);
    s->overviewForget(v);
    s->shotForget(v);
    if (v->ftl) wlr_foreign_toplevel_handle_v1_destroy(v->ftl);
    v->deco.destroy();
    s->views.remove(v);
    if (s->focused == v) s->focused = nullptr;
    if (s->grabView == v) {
        s->grabView = nullptr;
        s->mode = CursorMode::Passthrough;
    }
    wlr_scene_node_destroy(&v->tree->node);
    delete v;
}

static void setSsd(View* v, bool on) {
    if (v->ssd == on) return;
    wlr_box c = v->contentBox();
    v->ssd = on;
    if (v->placed) v->moveTo(c.x, c.y - v->titleH());   // the content stays where it is
    v->sync();
}

static void decoModeFromClient(View* v) {
    if (!v->xdgDeco || !v->xdg->base->initialized) return;
    // SphereOS draws a frame for everyone who lets it (Qt, Electron with a frame, foot...); apps that
    // insist on client-side decorations (GTK, libadwaita) keep theirs
    auto want = v->xdgDeco->requested_mode;
    auto mode = want == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE ? WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE
                                                                         : WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
    wlr_xdg_toplevel_decoration_v1_set_mode(v->xdgDeco, mode);
    setSsd(v, mode == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

static void newXdgToplevel(Server* s, wlr_xdg_toplevel* t) {
    View* v = newView(s);
    v->xdg = t;
    v->content = wlr_scene_xdg_surface_create(v->tree, t->base);
    t->base->data = v->content;
    wlr_surface* surf = t->base->surface;

    v->map.on(&surf->events.map, [v](void*) { v->onMap(); });
    v->unmap.onFirst(&surf->events.unmap, [v](void*) { v->onUnmap(); });   // first: the close animation's snapshot
    v->commit.on(&surf->events.commit, [v](void*) {
        if (v->xdg->base->initial_commit) {
            decoModeFromClient(v);
            // full screen / zoomed before the first frame: ask for that size straight away
            wlr_xdg_toplevel_set_size(v->xdg, 0, 0);
            wlr_xdg_toplevel_set_wm_capabilities(v->xdg, WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE |
                                                             WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN |
                                                             WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE);
            return;
        }
        // resizing from the top / left edge keeps the opposite edge still
        Server* s = v->s;
        if (s->mode == CursorMode::Resize && s->grabView == v) {
            wlr_box g = v->geo();
            int nx = v->x, ny = v->y;
            if (s->resizeEdges & WLR_EDGE_LEFT) nx = s->grabBox.x + s->grabBox.width - g.width;
            if (s->resizeEdges & WLR_EDGE_TOP) ny = s->grabBox.y + s->grabBox.height - g.height - v->titleH();
            if (nx != v->x || ny != v->y) v->moveTo(nx, ny);
        }
        v->sync();
    });
    v->destroy.on(&t->events.destroy, [v](void*) { freeView(v); });
    // only while the button that asked for it is still down: a request that arrives after the
    // release would leave the pointer stuck moving the window
    v->reqMove.on(&t->events.request_move, [v](void* d) {
        auto* e = static_cast<wlr_xdg_toplevel_move_event*>(d);
        if (wlr_seat_validate_pointer_grab_serial(v->s->seat, v->surface(), e->serial)) v->s->beginMove(v);
    });
    v->reqResize.on(&t->events.request_resize, [v](void* d) {
        auto* e = static_cast<wlr_xdg_toplevel_resize_event*>(d);
        if (wlr_seat_validate_pointer_grab_serial(v->s->seat, v->surface(), e->serial)) v->s->beginResize(v, e->edges);
    });
    v->reqMax.on(&t->events.request_maximize, [v](void*) {
        if (v->xdg->base->initialized) {
            if (v->mapped) v->setMaximized(v->xdg->requested.maximized);
            else wlr_xdg_surface_schedule_configure(v->xdg->base);
        }
    });
    v->reqFull.on(&t->events.request_fullscreen, [v](void*) {
        if (v->xdg->base->initialized) {
            if (v->mapped) v->setFullscreen(v->xdg->requested.fullscreen);
            else wlr_xdg_surface_schedule_configure(v->xdg->base);
        }
    });
    v->reqMin.on(&t->events.request_minimize, [v](void*) { v->setMinimized(true); });
    v->setTitle.on(&t->events.set_title, [v](void*) {
        v->updateForeign();
        v->deco.update();
    });
    v->setAppId.on(&t->events.set_app_id, [v](void*) {
        v->updateForeign();
        v->deco.rule = v->s->ruleFor(v->appId());
        v->deco.update();
    });
}

static void newXSurface(Server* s, wlr_xwayland_surface* xs) {
    if (xs->override_redirect) {
        new Unmanaged(s, xs);
        return;
    }
    View* v = newView(s);
    v->xw = xs;
    v->ssd = xs->decorations == WLR_XWAYLAND_SURFACE_DECORATIONS_ALL;
    v->xAssociate.on(&xs->events.associate, [v](void*) {
        v->content = wlr_scene_subsurface_tree_create(v->tree, v->xw->surface);
        v->map.on(&v->xw->surface->events.map, [v](void*) { v->onMap(); });
        v->unmap.onFirst(&v->xw->surface->events.unmap, [v](void*) { v->onUnmap(); });
        v->commit.on(&v->xw->surface->events.commit, [v](void*) { v->sync(); });
    });
    v->xDissociate.on(&xs->events.dissociate, [v](void*) {
        v->map.off();
        v->unmap.off();
        v->commit.off();
        if (v->content) wlr_scene_node_destroy(&v->content->node);
        v->content = nullptr;
    });
    v->destroy.on(&xs->events.destroy, [v](void*) { freeView(v); });
    v->xConfigure.on(&xs->events.request_configure, [v](void* d) {
        auto* ev = static_cast<wlr_xwayland_surface_configure_event*>(d);
        if (!v->mapped) {
            wlr_xwayland_surface_configure(v->xw, ev->x, ev->y, ev->width, ev->height);
            return;
        }
        wlr_box c = v->contentBox();
        wlr_xwayland_surface_configure(v->xw, c.x, c.y, ev->width, ev->height);
    });
    v->xActivate.on(&xs->events.request_activate, [v](void*) { v->s->focusView(v); });
    v->reqMove.on(&xs->events.request_move, [v](void*) { v->s->beginMove(v); });
    v->reqResize.on(&xs->events.request_resize, [v](void* d) {
        v->s->beginResize(v, static_cast<wlr_xwayland_resize_event*>(d)->edges);
    });
    v->reqMax.on(&xs->events.request_maximize, [v](void*) {
        v->setMaximized(v->xw->maximized_horz || v->xw->maximized_vert ? !v->maximized : !v->maximized);
    });
    v->reqFull.on(&xs->events.request_fullscreen, [v](void*) { v->setFullscreen(v->xw->fullscreen); });
    v->reqMin.on(&xs->events.request_minimize, [v](void* d) {
        v->setMinimized(static_cast<wlr_xwayland_minimize_event*>(d)->minimize);
    });
    v->xClose.on(&xs->events.request_close, [v](void*) { v->close(); });
    v->setTitle.on(&xs->events.set_title, [v](void*) {
        v->updateForeign();
        v->deco.update();
    });
    v->xSetClass.on(&xs->events.set_class, [v](void*) {
        v->updateForeign();
        v->deco.rule = v->s->ruleFor(v->appId());
        v->deco.update();
    });
    v->xSetDecorations.on(&xs->events.set_decorations, [v](void*) {
        setSsd(v, v->xw->decorations == WLR_XWAYLAND_SURFACE_DECORATIONS_ALL);
    });
}

void Server::setupShell() {
    xdgShell = wlr_xdg_shell_create(dpy, 6);
    newXdgToplevel.on(&xdgShell->events.new_toplevel, [this](void* d) { sc::newXdgToplevel(this, static_cast<wlr_xdg_toplevel*>(d)); });
    newXdgPopup.on(&xdgShell->events.new_popup, [this](void* d) { newPopup(this, static_cast<wlr_xdg_popup*>(d)); });

    layerShell = wlr_layer_shell_v1_create(dpy, 4);
    newLayer.on(&layerShell->events.new_surface, [this](void* d) { new LayerSurf(this, static_cast<wlr_layer_surface_v1*>(d)); });

    // decorations: the frame is ours unless the app draws its own
    xdgDecoMgr = wlr_xdg_decoration_manager_v1_create(dpy);
    newXdgDeco.on(&xdgDecoMgr->events.new_toplevel_decoration, [this](void* d) {
        auto* deco = static_cast<wlr_xdg_toplevel_decoration_v1*>(d);
        wlr_xdg_toplevel* t = deco->toplevel;
        View* v = nullptr;
        for (View* w : views)
            if (w->xdg == t) v = w;
        if (!v) return;
        v->xdgDeco = deco;
        v->decoMode.on(&deco->events.request_mode, [v](void*) { decoModeFromClient(v); });
        v->decoDestroy.on(&deco->events.destroy, [v](void*) {
            v->decoMode.off();
            v->decoDestroy.off();
            v->xdgDeco = nullptr;
        });
        decoModeFromClient(v);
    });
    kdeDecoMgr = wlr_server_decoration_manager_create(dpy);
    wlr_server_decoration_manager_set_default_mode(kdeDecoMgr, WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);

    ftlMgr = wlr_foreign_toplevel_manager_v1_create(dpy);

    activation = wlr_xdg_activation_v1_create(dpy);
    reqActivate.on(&activation->events.request_activate, [this](void* d) {
        auto* ev = static_cast<wlr_xdg_activation_v1_request_activate_event*>(d);
        if (View* v = viewFor(ev->surface)) {
            if (v->minimized) v->setMinimized(false);   // macOS: activating a minimised window restores it
            if (v->mapped) focusView(v);
        }
    });

    idle = wlr_idle_notifier_v1_create(dpy);
    idleInhibit = wlr_idle_inhibit_v1_create(dpy);
    newInhibitor.on(&idleInhibit->events.new_inhibitor, [this](void* d) {
        auto* inh = static_cast<wlr_idle_inhibitor_v1*>(d);
        inhibitors++;
        wlr_idle_notifier_v1_set_inhibited(idle, true);
        struct I { Server* s; Hook destroy; };
        auto* i = new I{this, {}};
        i->destroy.on(&inh->events.destroy, [i](void*) {
            Server* s = i->s;
            s->inhibitors--;
            wlr_idle_notifier_v1_set_inhibited(s->idle, s->inhibitors > 0);
            delete i;
        });
    });

    if (!getenv("SPHERE_NO_XWAYLAND")) {
        xwayland = wlr_xwayland_create(dpy, compositor, true);
        if (xwayland) {
            xReady.on(&xwayland->events.ready, [this](void*) {
                wlr_xwayland_set_seat(xwayland, seat);
                if (wlr_xcursor* xc = wlr_xcursor_manager_get_xcursor(xcursor, "default", 1)) {
                    wlr_xcursor_image* im = xc->images[0];
                    wlr_xwayland_set_cursor(xwayland, im->buffer, im->width * 4, im->width, im->height, im->hotspot_x,
                                            im->hotspot_y);
                }
            });
            xNewSurface.on(&xwayland->events.new_surface, [this](void* d) { newXSurface(this, static_cast<wlr_xwayland_surface*>(d)); });
        } else fprintf(stderr, "[compositor] no Xwayland: X11 apps will not run\n");
    }
}

} // namespace sc
