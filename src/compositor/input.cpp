// sphere-compositor: seat, keyboards, pointer, interactive move / resize, key bindings.
// Bindings file (--keys), one per line, labwc-style key names:
//   W-t      exec sphere-terminal        (W Super, A Alt, C Ctrl, S Shift)
//   Super_L  release exec sphere-shell --send launchpad   ("release": runs when the key alone is let go)
//   A-Tab    switcher         actions: exec CMD, close, minimize, maximize, unmaximize, fullscreen,
//                                      snap-left, snap-right, switcher, switcher-back (the Alt-Tab
//                                      panel), mission-control, next-window, prev-window, exit,
//                                      screenshot [screen|area|window] (none: the bar)
#include "server.h"
#include <filesystem>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstring>
#include <fstream>
#include <sstream>

namespace sc {

constexpr int kBorder = 6;   // invisible resize border around windows with a SphereOS frame

// ================================================================== hit testing
Tagged* tagAt(Server* s, double lx, double ly, wlr_surface** surface, double* sx, double* sy, wlr_scene_node** nodeOut) {
    *surface = nullptr;
    wlr_scene_node* node = wlr_scene_node_at(&s->scene->tree.node, lx, ly, sx, sy);
    if (nodeOut) *nodeOut = node;
    if (!node) return nullptr;
    if (node->type == WLR_SCENE_NODE_BUFFER) {
        wlr_scene_buffer* b = wlr_scene_buffer_from_node(node);
        if (wlr_scene_surface* ss = wlr_scene_surface_try_from_buffer(b)) *surface = ss->surface;
    }
    for (wlr_scene_node* n = node; n; n = n->parent ? &n->parent->node : nullptr)
        if (n->data) return static_cast<Tagged*>(n->data);
    return nullptr;
}

// the resize edges of a framed window whose border is at (lx, ly)
static uint32_t borderEdges(View* v, double lx, double ly) {
    if (!v->ssd || v->maximized || v->fullscreen || !v->mapped || v->minimized) return 0;
    wlr_box f = v->frameBox();
    if (lx < f.x - kBorder || ly < f.y - kBorder || lx > f.x + f.width + kBorder || ly > f.y + f.height + kBorder) return 0;
    uint32_t e = 0;
    if (lx < f.x) e |= WLR_EDGE_LEFT;
    if (lx >= f.x + f.width) e |= WLR_EDGE_RIGHT;
    if (ly < f.y) e |= WLR_EDGE_TOP;
    if (ly >= f.y + f.height) e |= WLR_EDGE_BOTTOM;
    // corners are a little larger than the border
    const int c = 14;
    if (e && (e & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) == 0) {
        if (lx < f.x + c) e |= WLR_EDGE_LEFT;
        else if (lx > f.x + f.width - c) e |= WLR_EDGE_RIGHT;
    } else if (e && (e & (WLR_EDGE_TOP | WLR_EDGE_BOTTOM)) == 0) {
        if (ly > f.y + f.height - c) e |= WLR_EDGE_BOTTOM;
    }
    return e;
}

static const char* edgeCursor(uint32_t e) {
    switch (e) {
    case WLR_EDGE_TOP: return "n-resize";
    case WLR_EDGE_BOTTOM: return "s-resize";
    case WLR_EDGE_LEFT: return "w-resize";
    case WLR_EDGE_RIGHT: return "e-resize";
    case WLR_EDGE_TOP | WLR_EDGE_LEFT: return "nw-resize";
    case WLR_EDGE_TOP | WLR_EDGE_RIGHT: return "ne-resize";
    case WLR_EDGE_BOTTOM | WLR_EDGE_LEFT: return "sw-resize";
    case WLR_EDGE_BOTTOM | WLR_EDGE_RIGHT: return "se-resize";
    default: return "default";
    }
}

// a window border under the pointer, unless something above that window covers the point
static View* borderAt(Server* s, double lx, double ly, Tagged* hit, uint32_t* edges) {
    if (hit && hit->kind == Kind::Layer) {
        auto* l = static_cast<LayerSurf*>(hit);
        if (l->ls->current.layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP) return nullptr;
    }
    if (hit && hit->kind == Kind::Unmanaged) return nullptr;
    View* owner = nullptr;
    if (hit && hit->kind == Kind::View) owner = static_cast<View*>(hit);
    if (hit && hit->kind == Kind::Deco) owner = static_cast<Deco*>(hit)->v;
    for (View* v : s->views) {
        if (v == owner) return nullptr;
        if (uint32_t e = borderEdges(v, lx, ly)) {
            *edges = e;
            return v;
        }
    }
    return nullptr;
}

void Server::setCursor(const char* name) {
    if (cursorName == name) return;
    cursorName = name;
    wlr_cursor_set_xcursor(cursor, xcursor, name);
}

// ================================================================== pointer
void Server::processMotion(uint32_t timeMs) {
    wlr_idle_notifier_v1_notify_activity(idle, seat);
    if (dragIcon) wlr_scene_node_set_position(&dragIcon->node, (int)std::lround(cursor->x), (int)std::lround(cursor->y));
    if (mode == CursorMode::Move && grabView) {
        View* v = grabView;
        int nx = (int)std::lround(cursor->x - grabX), ny = (int)std::lround(cursor->y - grabY);
        // the titlebar never goes under the menu bar
        if (Output* o = outputAt(cursor->x, cursor->y)) ny = std::max(ny, o->usable.y);
        v->moveTo(nx, ny);
        return;
    }
    if (mode == CursorMode::Resize && grabView) {
        View* v = grabView;
        double dx = cursor->x - grabX, dy = cursor->y - grabY;
        wlr_box b = grabBox;   // content box when the drag began
        int left = b.x, right = b.x + b.width, top = b.y, bottom = b.y + b.height;
        if (resizeEdges & WLR_EDGE_LEFT) left = std::min((int)(b.x + dx), right - 100);
        if (resizeEdges & WLR_EDGE_RIGHT) right = std::max((int)(b.x + b.width + dx), left + 100);
        if (resizeEdges & WLR_EDGE_TOP) top = std::min((int)(b.y + dy), bottom - 60);
        if (resizeEdges & WLR_EDGE_BOTTOM) bottom = std::max((int)(b.y + b.height + dy), top + 60);
        if (v->xdg) wlr_xdg_toplevel_set_size(v->xdg, right - left, bottom - top);   // position follows in commit
        else v->setContent({left, top, right - left, bottom - top});
        return;
    }
    if (shotMotion()) return;
    if (overviewMotion()) return;
    wlr_surface* surf;
    double sx, sy;
    Tagged* hit = tagAt(this, cursor->x, cursor->y, &surf, &sx, &sy, nullptr);
    // the traffic lights light up while the pointer is over them
    for (View* v : views) {
        int want = -1;
        if (hit == &v->deco) want = v->deco.buttonAt(cursor->x - v->x, cursor->y - v->y) >= 0 ? 3 : -1;
        if (mode == CursorMode::DecoButton && grabView == v) want = 3;
        if (v->deco.hover != want) {
            v->deco.hover = want;
            v->deco.update();
        }
    }
    if (mode == CursorMode::DecoButton) return;
    uint32_t edges = 0;
    if (View* bv = borderAt(this, cursor->x, cursor->y, hit, &edges)) {
        (void)bv;
        wlr_seat_pointer_clear_focus(seat);
        setCursor(edgeCursor(edges));
        return;
    }
    if (surf) {
        if (seat->pointer_state.focused_surface != surf) cursorName.clear();   // the client sets its own
        wlr_seat_pointer_notify_enter(seat, surf, sx, sy);
        wlr_seat_pointer_notify_motion(seat, timeMs, sx, sy);
    } else {
        wlr_seat_pointer_clear_focus(seat);
        setCursor("default");
    }
}

void Server::pointerRefocus() {
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    processMotion((uint32_t)(now.tv_sec * 1000 + now.tv_nsec / 1000000));
}

void Server::beginMove(View* v) {
    if (!v || v->fullscreen) return;
    if (v->maximized) {
        // drag a zoomed window out of its zoom: it shrinks back under the pointer
        double rel = (cursor->x - v->x) / std::max(1, v->geo().width);
        v->setMaximized(false);
        v->moveTo((int)(cursor->x - rel * v->restore.width), v->y);
    }
    mode = CursorMode::Move;
    grabView = v;
    grabX = cursor->x - v->x;
    grabY = cursor->y - v->y;
    wlr_seat_pointer_clear_focus(seat);
    setCursor("grabbing");
}

void Server::beginResize(View* v, uint32_t edges) {
    if (!v || v->fullscreen || !edges) return;
    if (v->maximized) v->setMaximized(false);
    mode = CursorMode::Resize;
    grabView = v;
    grabX = cursor->x;
    grabY = cursor->y;
    grabBox = v->contentBox();
    resizeEdges = edges;
    if (v->xdg) wlr_xdg_toplevel_set_resizing(v->xdg, true);
    wlr_seat_pointer_clear_focus(seat);
    setCursor(edgeCursor(edges));
}

static void endGrab(Server* s) {
    if (s->mode == CursorMode::Resize && s->grabView && s->grabView->xdg) wlr_xdg_toplevel_set_resizing(s->grabView->xdg, false);
    if (s->grabView && s->mode == CursorMode::Move) s->grabView->updateOutput();
    s->mode = CursorMode::Passthrough;
    s->grabView = nullptr;
    s->cursorName.clear();
    s->pointerRefocus();
}

static void onButton(Server* s, wlr_pointer_button_event* ev) {
    wlr_idle_notifier_v1_notify_activity(s->idle, s->seat);
    s->superAlone = false;
    bool press = ev->state == WL_POINTER_BUTTON_STATE_PRESSED;
    if (s->shotButton(press)) return;
    if (s->mode == CursorMode::Passthrough && s->overviewButton(press)) return;
    if (!press) {
        if (s->mode == CursorMode::DecoButton && s->grabView) {
            View* v = s->grabView;
            int b = v->deco.buttonAt(s->cursor->x - v->x, s->cursor->y - v->y);
            int pressed = v->deco.pressed;
            v->deco.pressed = -1;
            v->deco.update();
            s->mode = CursorMode::Passthrough;
            s->grabView = nullptr;
            if (b == pressed) {
                if (b == 0) v->close();
                else if (b == 1) v->setMinimized(true);
                else if (b == 2) {
                    // Option-click zooms; a plain click goes full screen, as on a Mac
                    wlr_keyboard* kb = wlr_seat_get_keyboard(s->seat);
                    bool alt = kb && (wlr_keyboard_get_modifiers(kb) & WLR_MODIFIER_ALT);
                    if (alt || !v->xdg) v->setMaximized(!v->maximized);
                    else v->setFullscreen(!v->fullscreen);
                }
            }
            s->pointerRefocus();
            return;
        }
        if (s->mode != CursorMode::Passthrough) {
            endGrab(s);
            return;
        }
        wlr_seat_pointer_notify_button(s->seat, ev->time_msec, ev->button, ev->state);
        return;
    }

    wlr_surface* surf;
    double sx, sy;
    Tagged* hit = tagAt(s, s->cursor->x, s->cursor->y, &surf, &sx, &sy, nullptr);
    uint32_t edges = 0;
    if (View* bv = borderAt(s, s->cursor->x, s->cursor->y, hit, &edges)) {
        s->focusView(bv);
        s->beginResize(bv, edges);
        return;
    }
    View* view = nullptr;
    if (hit && hit->kind == Kind::View) view = static_cast<View*>(hit);
    if (hit && hit->kind == Kind::Deco) view = static_cast<Deco*>(hit)->v;
    if (!view && surf) view = s->viewFor(surf);   // popups
    if (view) s->focusView(view);
    if (hit && hit->kind == Kind::Layer) {
        auto* l = static_cast<LayerSurf*>(hit);
        if (l->ls->current.keyboard_interactive != ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE) s->focusLayer(l);
    }

    // Super-drag moves any window
    wlr_keyboard* kb = wlr_seat_get_keyboard(s->seat);
    uint32_t mods = kb ? wlr_keyboard_get_modifiers(kb) : 0;
    if (view && (mods & WLR_MODIFIER_LOGO) && ev->button == 0x110 /*BTN_LEFT*/) {
        s->beginMove(view);
        return;
    }
    if (hit && hit->kind == Kind::Deco && ev->button == 0x110) {
        View* v = view;
        int b = v->deco.buttonAt(s->cursor->x - v->x, s->cursor->y - v->y);
        if (b >= 0) {
            v->deco.pressed = b;
            v->deco.update();
            s->mode = CursorMode::DecoButton;
            s->grabView = v;
            return;
        }
        // double-click on the titlebar zooms
        if (s->lastClickView == v && ev->time_msec - s->lastClickMs < 400) {
            s->lastClickView = nullptr;
            v->setMaximized(!v->maximized);
            return;
        }
        s->lastClickView = v;
        s->lastClickMs = ev->time_msec;
        s->beginMove(v);
        return;
    }
    if (hit && hit->kind == Kind::Deco) return;
    wlr_seat_pointer_notify_button(s->seat, ev->time_msec, ev->button, ev->state);
}

// ================================================================== keyboard
static uint32_t parseMods(const std::string& key, std::string* rest) {
    uint32_t m = 0;
    size_t i = 0;
    while (i + 1 < key.size() && key[i + 1] == '-') {
        switch (key[i]) {
        case 'W': m |= WLR_MODIFIER_LOGO; break;
        case 'A': m |= WLR_MODIFIER_ALT; break;
        case 'C': m |= WLR_MODIFIER_CTRL; break;
        case 'S': m |= WLR_MODIFIER_SHIFT; break;
        default: break;
        }
        i += 2;
    }
    *rest = key.substr(i);
    return m;
}

void Server::loadBindings(const std::string& path) {
    bindings.clear();
    if (path.empty()) {
        // a few defaults when the session gives none
        for (const char* l : {"A-Tab switcher", "A-S-Tab switcher-back", "W-Tab mission-control", "A-F4 close", "W-w close", "W-m minimize",
                              "W-Up maximize", "W-Down unmaximize", "W-Left snap-left", "W-Right snap-right", "W-f fullscreen",
                              "Print screenshot screen", "W-S-3 screenshot screen", "C-W-S-3 screenshot screen",
                              "W-S-4 screenshot area", "C-W-S-4 screenshot area", "W-S-5 screenshot",
                              "W-S-Left display-left", "W-S-Right display-right", "W-S-Up display-up",
                              "W-S-Down display-down", "C-W-S-Right display-next"}) {
            std::istringstream is(l);
            std::string k, a;
            is >> k >> a;
            Binding b;
            std::string name;
            b.mods = parseMods(k, &name);
            b.sym = xkb_keysym_from_name(name.c_str(), XKB_KEYSYM_CASE_INSENSITIVE);
            b.action = a;
            is >> b.arg;
            bindings.push_back(b);
        }
        return;
    }
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream is(line);
        std::string key, action;
        is >> key >> action;
        Binding b;
        if (action == "release") {
            b.onRelease = true;
            is >> action;
        }
        std::string name;
        b.mods = parseMods(key, &name);
        b.sym = xkb_keysym_from_name(name.c_str(), XKB_KEYSYM_NO_FLAGS);
        if (b.sym == XKB_KEY_NoSymbol) b.sym = xkb_keysym_from_name(name.c_str(), XKB_KEYSYM_CASE_INSENSITIVE);
        if (b.sym == XKB_KEY_NoSymbol) {
            fprintf(stderr, "[compositor] keys: unknown key %s\n", key.c_str());
            continue;
        }
        b.action = action;
        std::getline(is, b.arg);
        size_t p = b.arg.find_first_not_of(' ');
        b.arg = p == std::string::npos ? "" : b.arg.substr(p);
        bindings.push_back(b);
    }
    fprintf(stderr, "[compositor] %zu key bindings from %s\n", bindings.size(), path.c_str());
}

void Server::runAction(const std::string& a, const std::string& arg) {
    View* v = focused && focused->mapped ? focused : nullptr;
    if (a == "exec") spawn(arg);
    else if (a == "close") { if (v) v->close(); }
    else if (a == "minimize") { if (v) v->setMinimized(true); }
    else if (a == "maximize") { if (v) v->setMaximized(!v->maximized); }
    else if (a == "unmaximize") { if (v && v->maximized) v->setMaximized(false); }
    else if (a == "fullscreen") { if (v) v->setFullscreen(!v->fullscreen); }
    else if (a == "switcher") switcher(false);
    else if (a == "switcher-back") switcher(true);
    else if (a == "mission-control") missionControl(-1);
    else if (a == "screenshot") screenshot(arg);
    else if (a == "next-window") cycle(false);
    else if (a == "prev-window") cycle(true);
    else if ((a == "snap-left" || a == "snap-right") && v) {
        Output* o = v->lastOutput ? v->lastOutput : primaryOutput();
        if (!o) return;
        if (!v->maximized && !v->fullscreen) v->restore = v->contentBox();
        if (v->maximized) {
            endAnims(v, true);
            v->setMaximized(false);
            endAnims(v, true);   // one glide, from where it is now
        }
        wlr_box before = v->frameBox();
        wlr_box u = o->usable;
        int w = u.width / 2, th = v->titleH();
        v->setContent({a == "snap-left" ? u.x : u.x + u.width - w, u.y + th, w, u.height - th});
        animZoom(v, before, {v->x, v->y, w, u.height});
    } else if (a.rfind("display-", 0) == 0 && v) {
        // to the screen on that side (display-left / right / up / down) or the next one (display-next)
        static const char* dirs[] = {"display-left", "display-right", "display-up", "display-down", "display-next"};
        for (int d = 0; d < 5; d++)
            if (a == dirs[d]) {
                Output* from = v->lastOutput ? v->lastOutput : outputAt(v->x + 10, v->y + 10);
                if (Output* to = outputNear(from, d)) {
                    moveToOutput(v, to);
                    // the pointer goes along, so the window stays under it
                    if (!wlr_output_layout_contains_point(layout, to->out, cursor->x, cursor->y)) {
                        wlr_box f = v->frameBox();
                        wlr_cursor_warp(cursor, nullptr, f.x + f.width / 2.0, f.y + std::min(14, f.height / 2));
                        pointerRefocus();
                    }
                }
            }
    } else if (a == "exit") wl_display_terminate(dpy);
}

bool Server::runBinding(uint32_t mods, xkb_keysym_t sym, bool release) {
    xkb_keysym_t lower = xkb_keysym_to_lower(sym);
    for (const Binding& b : bindings) {
        if (b.onRelease != release || b.mods != mods) continue;
        if (b.sym != sym && xkb_keysym_to_lower(b.sym) != lower) continue;
        runAction(b.action, b.arg);
        return true;
    }
    return false;
}

static void onKey(Keyboard* k, wlr_keyboard_key_event* ev) {
    Server* s = k->s;
    if (!k->kb->xkb_state || !k->kb->keymap) return;   // a virtual keyboard before its keymap
    wlr_idle_notifier_v1_notify_activity(s->idle, s->seat);
    uint32_t code = ev->keycode + 8;
    const xkb_keysym_t* syms;
    int n = xkb_state_key_get_syms(k->kb->xkb_state, code, &syms);
    // the key without Shift & co. too, so "W-S-3" matches Super+Shift+3 (numbersign)
    const xkb_keysym_t* raw;
    xkb_layout_index_t lay = xkb_state_key_get_layout(k->kb->xkb_state, code);
    int nr = xkb_keymap_key_get_syms_by_level(k->kb->keymap, code, lay, 0, &raw);
    // and as on the first layout (usually US): shortcuts work the same while typing Thai
    const xkb_keysym_t* base;
    int nb = lay == 0 ? 0 : xkb_keymap_key_get_syms_by_level(k->kb->keymap, code, 0, 0, &base);
    uint32_t mods = wlr_keyboard_get_modifiers(k->kb) & (WLR_MODIFIER_LOGO | WLR_MODIFIER_ALT | WLR_MODIFIER_CTRL | WLR_MODIFIER_SHIFT);
    bool handled = false;

    if (ev->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        bool superKey = false;
        for (int i = 0; i < n; i++) {
            xkb_keysym_t sym = syms[i];
            if (sym == XKB_KEY_Super_L || sym == XKB_KEY_Super_R) superKey = true;
            // switching VTs always works
            if (sym >= XKB_KEY_XF86Switch_VT_1 && sym <= XKB_KEY_XF86Switch_VT_12) {
                if (s->session) wlr_session_change_vt(s->session, sym - XKB_KEY_XF86Switch_VT_1 + 1);
                return;
            }
        }
        s->superAlone = superKey && mods == 0;
        if (!superKey) s->superAlone = false;
        // picking what to screenshot: the keys are its own
        if (s->shot && n > 0 && s->shotKey(mods, syms[0], true)) return;
        // Mission Control / the switcher take the keys while they are up
        if (s->ov && (n > 0 || nr > 0) && s->overviewKey(mods, n > 0 ? syms[0] : raw[0], true)) return;
        for (int i = 0; i < n && !handled; i++) handled = s->runBinding(mods, syms[i], false);
        for (int i = 0; i < nr && !handled; i++) handled = s->runBinding(mods, raw[i], false);
        for (int i = 0; i < nb && !handled; i++) handled = s->runBinding(mods, base[i], false);
    } else {
        if (s->ov && n > 0) s->overviewKey(mods, syms[0], false);   // Alt up: the switcher picks
        for (int i = 0; i < n; i++)
            if ((syms[i] == XKB_KEY_Super_L || syms[i] == XKB_KEY_Super_R) && s->superAlone) {
                s->superAlone = false;
                s->runBinding(0, syms[i], true);
            }
    }
    if (handled) return;
    wlr_seat_set_keyboard(s->seat, k->kb);
    wlr_seat_keyboard_notify_key(s->seat, ev->time_msec, ev->keycode, ev->state);
}

static Keyboard* addKeyboard(Server* s, wlr_input_device* dev);

static void newKeyboard(Server* s, wlr_input_device* dev) {
    Keyboard* k = addKeyboard(s, dev);
    k->own = true;
    xkb_context* ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    xkb_keymap* km = xkb_keymap_new_from_names(ctx, nullptr, XKB_KEYMAP_COMPILE_NO_FLAGS);   // XKB_DEFAULT_* from the session
    if (!km) {
        xkb_rule_names us{};
        us.layout = "us";
        km = xkb_keymap_new_from_names(ctx, &us, XKB_KEYMAP_COMPILE_NO_FLAGS);
    }
    wlr_keyboard_set_keymap(k->kb, km);
    xkb_keymap_unref(km);
    xkb_context_unref(ctx);
    int rate = getenv("SPHERE_KEY_RATE") ? atoi(getenv("SPHERE_KEY_RATE")) : 30;
    int delay = getenv("SPHERE_KEY_DELAY") ? atoi(getenv("SPHERE_KEY_DELAY")) : 500;
    wlr_keyboard_set_repeat_info(k->kb, rate, delay);
}

static Keyboard* addKeyboard(Server* s, wlr_input_device* dev) {
    auto* k = new Keyboard{s, wlr_keyboard_from_input_device(dev), {}, {}, {}};
    k->modifiers.on(&k->kb->events.modifiers, [k](void*) {
        wlr_seat_set_keyboard(k->s->seat, k->kb);
        wlr_seat_keyboard_notify_modifiers(k->s->seat, &k->kb->modifiers);
        k->s->layoutChanged(k->kb);
        k->s->overviewModifiers(wlr_keyboard_get_modifiers(k->kb));
        k->s->dragModifiers(wlr_keyboard_get_modifiers(k->kb));
    });
    k->key.on(&k->kb->events.key, [k](void* d) { onKey(k, static_cast<wlr_keyboard_key_event*>(d)); });
    k->destroy.on(&dev->events.destroy, [k](void*) {
        k->s->keyboards.remove(k);
        delete k;
    });
    wlr_seat_set_keyboard(s->seat, k->kb);
    s->keyboards.push_back(k);
    return k;
}

static void newPointer(Server* s, wlr_input_device* dev) {
    if (wlr_input_device_is_libinput(dev)) {
        libinput_device* li = wlr_libinput_get_device_handle(dev);
        auto on = [](const char* var, bool def) {
            const char* v = getenv(var);
            return v ? (strcmp(v, "1") == 0 || strcmp(v, "true") == 0 || strcmp(v, "yes") == 0) : def;
        };
        if (libinput_device_config_tap_get_finger_count(li) > 0) {
            libinput_device_config_tap_set_enabled(li, on("SPHERE_TAP", true) ? LIBINPUT_CONFIG_TAP_ENABLED : LIBINPUT_CONFIG_TAP_DISABLED);
            if (libinput_device_config_scroll_has_natural_scroll(li))
                libinput_device_config_scroll_set_natural_scroll_enabled(li, on("SPHERE_NATURAL_SCROLL", true));
            libinput_device_config_dwt_set_enabled(li, LIBINPUT_CONFIG_DWT_ENABLED);
        }
    }
    wlr_cursor_attach_input_device(s->cursor, dev);
}

void Server::setupInput() {
    cursor = wlr_cursor_create();
    wlr_cursor_attach_output_layout(cursor, layout);
    const char* theme = getenv("XCURSOR_THEME");
    int size = getenv("XCURSOR_SIZE") ? atoi(getenv("XCURSOR_SIZE")) : 24;
    xcursor = wlr_xcursor_manager_create(theme, size > 0 ? size : 24);
    seat = wlr_seat_create(dpy, "seat0");
    relPointer = wlr_relative_pointer_manager_v1_create(dpy);

    newInput.on(&backend->events.new_input, [this](void* d) {
        auto* dev = static_cast<wlr_input_device*>(d);
        if (dev->type == WLR_INPUT_DEVICE_KEYBOARD) newKeyboard(this, dev);
        else if (dev->type == WLR_INPUT_DEVICE_POINTER) newPointer(this, dev);
        uint32_t caps = WL_SEAT_CAPABILITY_POINTER;
        if (!keyboards.empty()) caps |= WL_SEAT_CAPABILITY_KEYBOARD;
        wlr_seat_set_capabilities(seat, caps);
    });
    // headless / no devices: still a keyboard capability, so clients behave as usual
    wlr_seat_set_capabilities(seat, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);

    cursorMotion.on(&cursor->events.motion, [this](void* d) {
        auto* ev = static_cast<wlr_pointer_motion_event*>(d);
        wlr_cursor_move(cursor, &ev->pointer->base, ev->delta_x, ev->delta_y);
        wlr_relative_pointer_manager_v1_send_relative_motion(relPointer, seat, (uint64_t)ev->time_msec * 1000, ev->delta_x,
                                                             ev->delta_y, ev->unaccel_dx, ev->unaccel_dy);
        processMotion(ev->time_msec);
    });
    cursorMotionAbs.on(&cursor->events.motion_absolute, [this](void* d) {
        auto* ev = static_cast<wlr_pointer_motion_absolute_event*>(d);
        wlr_cursor_warp_absolute(cursor, &ev->pointer->base, ev->x, ev->y);
        processMotion(ev->time_msec);
    });
    cursorButton.on(&cursor->events.button, [this](void* d) { onButton(this, static_cast<wlr_pointer_button_event*>(d)); });
    cursorAxis.on(&cursor->events.axis, [this](void* d) {
        auto* ev = static_cast<wlr_pointer_axis_event*>(d);
        wlr_idle_notifier_v1_notify_activity(idle, seat);
        wlr_seat_pointer_notify_axis(seat, ev->time_msec, ev->orientation, ev->delta, ev->delta_discrete, ev->source,
                                     ev->relative_direction);
    });
    cursorFrame.on(&cursor->events.frame, [this](void*) { wlr_seat_pointer_notify_frame(seat); });

    // virtual input (wtype, wlrctl, tests: tools/headless): keyboards bring their own keymap
    wlr_virtual_keyboard_manager_v1* vkb = wlr_virtual_keyboard_manager_v1_create(dpy);
    newVKeyboard.on(&vkb->events.new_virtual_keyboard, [this](void* d) {
        auto* vk = static_cast<wlr_virtual_keyboard_v1*>(d);
        addKeyboard(this, &vk->keyboard.base);
    });
    wlr_virtual_pointer_manager_v1* vptr = wlr_virtual_pointer_manager_v1_create(dpy);
    newVPointer.on(&vptr->events.new_virtual_pointer, [this](void* d) {
        auto* ev = static_cast<wlr_virtual_pointer_v1_new_pointer_event*>(d);
        wlr_cursor_attach_input_device(cursor, &ev->new_pointer->pointer.base);
    });

    reqCursor.on(&seat->events.request_set_cursor, [this](void* d) {
        auto* ev = static_cast<wlr_seat_pointer_request_set_cursor_event*>(d);
        if (mode != CursorMode::Passthrough) return;
        if (seat->pointer_state.focused_client == ev->seat_client) {
            wlr_cursor_set_surface(cursor, ev->surface, ev->hotspot_x, ev->hotspot_y);
            cursorName = "(client)";
        }
    });
    cursorShape = wlr_cursor_shape_manager_v1_create(dpy, 1);
    reqShape.on(&cursorShape->events.request_set_shape, [this](void* d) {
        auto* ev = static_cast<wlr_cursor_shape_manager_v1_request_set_shape_event*>(d);
        if (mode != CursorMode::Passthrough) return;
        if (seat->pointer_state.focused_client == ev->seat_client) {
            wlr_cursor_set_xcursor(cursor, xcursor, wlr_cursor_shape_v1_name(ev->shape));
            cursorName = "(client)";
        }
    });
    reqSetSel.on(&seat->events.request_set_selection, [this](void* d) {
        auto* ev = static_cast<wlr_seat_request_set_selection_event*>(d);
        wlr_seat_set_selection(seat, ev->source, ev->serial);
    });
    reqSetPrimary.on(&seat->events.request_set_primary_selection, [this](void* d) {
        auto* ev = static_cast<wlr_seat_request_set_primary_selection_event*>(d);
        wlr_seat_set_primary_selection(seat, ev->source, ev->serial);
    });
    reqStartDrag.on(&seat->events.request_start_drag, [this](void* d) {
        auto* ev = static_cast<wlr_seat_request_start_drag_event*>(d);
        if (wlr_seat_validate_pointer_grab_serial(seat, ev->origin, ev->serial))
            wlr_seat_start_pointer_drag(seat, ev->drag, ev->serial);
        else wlr_data_source_destroy(ev->drag->source);
    });
    startDrag.on(&seat->events.start_drag, [this](void* d) {
        auto* drag = static_cast<wlr_drag*>(d);
        wlr_keyboard* kb = wlr_seat_get_keyboard(seat);
        dragModifiers(kb ? wlr_keyboard_get_modifiers(kb) : 0);
        if (!drag->icon) return;
        // the icon follows the pointer (processMotion), whatever moves it
        dragIcon = wlr_scene_drag_icon_create(lDrag, drag->icon);
        wlr_scene_node_set_position(&dragIcon->node, (int)std::lround(cursor->x), (int)std::lround(cursor->y));
        dragIconGone.on(&drag->icon->events.destroy, [this](void*) {
            dragIcon = nullptr;   // wlr_scene_drag_icon removes its own nodes
            dragIconGone.off();
        });
    });
}

// Modifier keys while dragging pick what the drop does (the client underneath gets no keys during
// a drag): Option or Ctrl copies, Shift or ⌘ moves; none leaves it to the drop target.
void Server::dragModifiers(uint32_t mods) {
    if (!seat->drag || !seat->drag->source) return;
    uint32_t want = (mods & (WLR_MODIFIER_ALT | WLR_MODIFIER_CTRL))    ? WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY
                    : (mods & (WLR_MODIFIER_SHIFT | WLR_MODIFIER_LOGO)) ? WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE
                                                                       : WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
    if (seat->drag->source->compositor_action == want) return;
    seat->drag->source->compositor_action = want;
    // a motion event: the target answers with its actions again, and the choice is made anew
    pointerRefocus();
}


// ------------------------------------------------------------- keyboard layouts

void Server::setupControl(const char* socket) {
    const char* rt = getenv("XDG_RUNTIME_DIR");
    std::string base = std::string(rt && *rt ? rt : "/tmp") + "/sphere-compositor-" + socket;
    layoutFile = base + ".layout";
    ctlPath = base + ".ctl";
    appmenuFile = base + ".appmenus";
    minimizedDir = base + ".minimized";   // this session's own: other compositors (tests) keep theirs
    {
        std::error_code ec;
        std::filesystem::remove_all(minimizedDir, ec);
        std::filesystem::create_directories(minimizedDir, ec);
    }
    unlink(ctlPath.c_str());
    if (mkfifo(ctlPath.c_str(), 0600) != 0) return;
    ctlFd = open(ctlPath.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);   // RDWR: never sees EOF
    if (ctlFd < 0) return;
    wl_event_loop_add_fd(loop, ctlFd, WL_EVENT_READABLE, [](int fd, uint32_t, void* d) {
        auto* s = static_cast<Server*>(d);
        char buf[512];
        ssize_t n = read(fd, buf, sizeof buf - 1);
        if (n <= 0) return 0;
        buf[n] = 0;
        if (getenv("SPHERE_CTL_DEBUG")) fprintf(stderr, "[compositor] ctl: %s", buf);
        char* save = nullptr;
        for (char* line = strtok_r(buf, "\n", &save); line; line = strtok_r(nullptr, "\n", &save)) {
            if (!strncmp(line, "layout ", 7)) s->setLayout(!strcmp(line + 7, "next") ? -1 : atoi(line + 7));
            else if (!strncmp(line, "key ", 4)) s->sendShortcut(line + 4);
            else if (!strcmp(line, "mission-control")) s->missionControl(-1);   // the shell's Mission Control
            else if (!strcmp(line, "switcher")) s->switcher(false);
            else if (!strcmp(line, "screenshot")) s->screenshot("");   // the shell: Spotlight, menus
            else if (!strncmp(line, "screenshot ", 11)) s->screenshot(line + 11);
        }
        return 0;
    }, this);
    publishLayout(0);
    setupAppmenu();
}

void Server::layoutChanged(wlr_keyboard* from) {
    if (!from || !from->keymap || !from->xkb_state) return;
    bool own = false;
    for (Keyboard* k : keyboards) own |= k->kb == from && k->own;
    if (!own) return;   // virtual keyboards (input tools) bring their own keymaps
    int group = (int)xkb_state_serialize_layout(from->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    // every real keyboard types in the same layout (the laptop's and a USB one)
    for (Keyboard* k : keyboards)
        if (k->own && k->kb != from && k->kb->keymap && k->kb->modifiers.group != (xkb_layout_index_t)group &&
            xkb_keymap_num_layouts(k->kb->keymap) > (xkb_layout_index_t)group)
            wlr_keyboard_notify_modifiers(k->kb, k->kb->modifiers.depressed, k->kb->modifiers.latched,
                                          k->kb->modifiers.locked, group);
    publishLayout(group);
}

void Server::publishLayout(int group) {
    if (group == layoutShown || layoutFile.empty()) return;
    layoutShown = group;
    static xkb_keymap* km = [] {   // the session's layouts (XKB_DEFAULT_*), for their names
        xkb_context* ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        xkb_keymap* m = xkb_keymap_new_from_names(ctx, nullptr, XKB_KEYMAP_COMPILE_NO_FLAGS);
        xkb_context_unref(ctx);
        return m;
    }();
    if (!km) return;
    if (group >= (int)xkb_keymap_num_layouts(km)) group = layoutShown = 0;
    std::vector<std::string> codes;
    if (const char* l = getenv("XKB_DEFAULT_LAYOUT")) {
        std::string all = l;
        size_t p = 0;
        while (p <= all.size()) {
            size_t q = all.find(',', p);
            if (q == std::string::npos) q = all.size();
            codes.push_back(all.substr(p, q - p));
            p = q + 1;
        }
    }
    std::string out = std::to_string(group) + "\n";
    xkb_layout_index_t n = xkb_keymap_num_layouts(km);
    for (xkb_layout_index_t i = 0; i < n; i++) {
        const char* name = xkb_keymap_layout_get_name(km, i);
        out += (i < codes.size() && !codes[i].empty() ? codes[i] : std::string("us")) + "\t" + (name ? name : "") + "\n";
    }
    std::string tmp = layoutFile + ".part";
    if (FILE* f = fopen(tmp.c_str(), "w")) {
        fputs(out.c_str(), f);
        fclose(f);
        rename(tmp.c_str(), layoutFile.c_str());
    }
}

void Server::setLayout(int index) {
    wlr_keyboard* kb = nullptr;
    for (Keyboard* k : keyboards)
        if (k->own && (!kb || k->kb == wlr_seat_get_keyboard(seat))) kb = k->kb;
    if (!kb) {   // no keyboard (headless): only the menu bar follows
        publishLayout(index < 0 ? layoutShown + 1 : index);
        return;
    }
    if (!kb->keymap) return;
    int n = (int)xkb_keymap_num_layouts(kb->keymap);
    if (n <= 0) return;
    int cur = (int)kb->modifiers.group;
    int g = index < 0 ? (cur + 1) % n : std::clamp(index, 0, n - 1);
    wlr_keyboard_notify_modifiers(kb, kb->modifiers.depressed, kb->modifiers.latched, kb->modifiers.locked, g);
}

void Server::sendShortcut(const std::string& combo) {
    wlr_keyboard* kb = wlr_seat_get_keyboard(seat);
    if (!kb)
        for (Keyboard* k : keyboards)
            if (k->own) kb = k->kb;
    if (!kb || !kb->keymap || !seat->keyboard_state.focused_surface) return;
    wlr_seat_set_keyboard(seat, kb);
    xkb_keymap* km = kb->keymap;
    // ctrl+shift+z: modifiers, then the key, named as an xkb keysym (c, z, equal, minus, 0, F5...)
    xkb_mod_mask_t mask = 0;
    std::string key;
    size_t p = 0;
    while (p <= combo.size()) {
        size_t q = combo.find('+', p);
        if (q == std::string::npos) q = combo.size();
        std::string t = combo.substr(p, q - p);
        p = q + 1;
        if (t.empty()) { if (q < combo.size()) key = "plus"; continue; }
        const char* mod = t == "ctrl" || t == "control" ? XKB_MOD_NAME_CTRL : t == "shift" ? XKB_MOD_NAME_SHIFT
                        : t == "alt" ? XKB_MOD_NAME_ALT : t == "super" || t == "logo" ? XKB_MOD_NAME_LOGO : nullptr;
        if (mod && q < combo.size()) {
            xkb_mod_index_t i = xkb_keymap_mod_get_index(km, mod);
            if (i != XKB_MOD_INVALID) mask |= 1u << i;
        } else key = t;
    }
    xkb_keysym_t sym = xkb_keysym_from_name(key.c_str(), XKB_KEYSYM_CASE_INSENSITIVE);
    if (sym == XKB_KEY_NoSymbol) return;
    // the key that types it on the first layout (US), level 1
    xkb_keycode_t code = 0;
    for (xkb_keycode_t kc = xkb_keymap_min_keycode(km); kc <= xkb_keymap_max_keycode(km) && !code; kc++) {
        const xkb_keysym_t* syms;
        int n = xkb_keymap_key_get_syms_by_level(km, kc, 0, 0, &syms);
        for (int i = 0; i < n; i++)
            if (syms[i] == sym || xkb_keysym_to_lower(syms[i]) == xkb_keysym_to_lower(sym)) code = kc;
    }
    if (!code || code < 8) return;
    wlr_keyboard_modifiers saved = kb->modifiers, m = saved;
    m.depressed = mask;
    m.latched = 0;
    m.group = 0;   // read on the first layout, so Ctrl+C is Ctrl+C while typing Thai
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint32_t ms = (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
    wlr_seat_keyboard_notify_modifiers(seat, &m);
    wlr_seat_keyboard_notify_key(seat, ms, code - 8, WL_KEYBOARD_KEY_STATE_PRESSED);
    wlr_seat_keyboard_notify_key(seat, ms + 1, code - 8, WL_KEYBOARD_KEY_STATE_RELEASED);
    wlr_seat_keyboard_notify_modifiers(seat, &saved);
}

} // namespace sc
