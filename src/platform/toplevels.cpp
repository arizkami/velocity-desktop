// Other clients' windows through wlr-foreign-toplevel-management (labwc, sway,
// Wayfire, Hyprland...). Each handle's state arrives as a batch closed by
// "done"; the list the shell sees is republished after each batch.
#include <cmath>
#include "platform/wayland.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"

#include <wayland-client.h>
#include <algorithm>
#include <cstring>

namespace platform {

#define DPY(d) static_cast<Display*>(d)

static void h_title(void* d, zwlr_foreign_toplevel_handle_v1* h, const char* t) { DPY(d)->ftTitle(h, t); }
static void h_appid(void* d, zwlr_foreign_toplevel_handle_v1* h, const char* a) { DPY(d)->ftAppId(h, a); }
static void h_out_enter(void*, zwlr_foreign_toplevel_handle_v1*, wl_output*) {}
static void h_out_leave(void*, zwlr_foreign_toplevel_handle_v1*, wl_output*) {}
static void h_state(void* d, zwlr_foreign_toplevel_handle_v1* h, wl_array* a) {
    DPY(d)->ftState(h, (const uint32_t*)a->data, a->size / sizeof(uint32_t));
}
static void h_done(void* d, zwlr_foreign_toplevel_handle_v1* h) { DPY(d)->ftDone(h); }
static void h_closed(void* d, zwlr_foreign_toplevel_handle_v1* h) { DPY(d)->ftClosed(h); }
static void h_parent(void*, zwlr_foreign_toplevel_handle_v1*, zwlr_foreign_toplevel_handle_v1*) {}
static const zwlr_foreign_toplevel_handle_v1_listener kHandle = {h_title, h_appid, h_out_enter, h_out_leave,
                                                                 h_state, h_done, h_closed, h_parent};

static void m_toplevel(void* d, zwlr_foreign_toplevel_manager_v1*, zwlr_foreign_toplevel_handle_v1* h) { DPY(d)->ftNew(h); }
static void m_finished(void*, zwlr_foreign_toplevel_manager_v1*) {}
static const zwlr_foreign_toplevel_manager_v1_listener kManager = {m_toplevel, m_finished};

void Display::bindForeignToplevels(wl_registry* r, uint32_t name, uint32_t ver) {
    ftMgr_ = (zwlr_foreign_toplevel_manager_v1*)wl_registry_bind(r, name, &zwlr_foreign_toplevel_manager_v1_interface,
                                                                 std::min(ver, 3u));
    zwlr_foreign_toplevel_manager_v1_add_listener(ftMgr_, &kManager, this);
}

void Display::ftNew(zwlr_foreign_toplevel_handle_v1* h) {
    FtHandle f{h, {}};
    f.t.id = ++ftSeq_;
    ft_.push_back(f);
    zwlr_foreign_toplevel_handle_v1_add_listener(h, &kHandle, this);
}
static Display::FtHandle* findHandle(std::vector<Display::FtHandle>& v, zwlr_foreign_toplevel_handle_v1* h) {
    for (auto& f : v)
        if (f.h == h) return &f;
    return nullptr;
}
void Display::ftTitle(zwlr_foreign_toplevel_handle_v1* h, const char* t) {
    if (auto* f = findHandle(ft_, h)) f->t.title = t ? t : "";
}
void Display::ftAppId(zwlr_foreign_toplevel_handle_v1* h, const char* a) {
    if (auto* f = findHandle(ft_, h)) f->t.appId = a ? a : "";
}
void Display::ftState(zwlr_foreign_toplevel_handle_v1* h, const uint32_t* st, size_t n) {
    auto* f = findHandle(ft_, h);
    if (!f) return;
    f->t.activated = f->t.minimized = f->t.maximized = f->t.fullscreen = false;
    for (size_t i = 0; i < n; i++) {
        switch (st[i]) {
        case ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MAXIMIZED: f->t.maximized = true; break;
        case ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED: f->t.minimized = true; break;
        case ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED: f->t.activated = true; break;
        case ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN: f->t.fullscreen = true; break;
        }
    }
}
void Display::ftDone(zwlr_foreign_toplevel_handle_v1* h) {
    if (auto* f = findHandle(ft_, h)) f->fresh = false;
    ftPublish();
}
void Display::ftClosed(zwlr_foreign_toplevel_handle_v1* h) {
    ft_.erase(std::remove_if(ft_.begin(), ft_.end(), [h](const FtHandle& f) { return f.h == h; }), ft_.end());
    zwlr_foreign_toplevel_handle_v1_destroy(h);
    ftPublish();
}
void Display::ftPublish() {
    toplevels_.clear();
    for (auto& f : ft_)
        if (!f.fresh) toplevels_.push_back(f.t);
    if (onToplevelsChanged) onToplevelsChanged();
}

static zwlr_foreign_toplevel_handle_v1* handleOf(std::vector<Display::FtHandle>& v, uint32_t id) {
    for (auto& f : v)
        if (f.t.id == id) return f.h;
    return nullptr;
}
void Display::toplevelActivate(uint32_t id) {
    if (auto* h = handleOf(ft_, id); h && seat_) {
        zwlr_foreign_toplevel_handle_v1_activate(h, seat_);
        wl_display_flush(display_);
    }
}
void Display::toplevelClose(uint32_t id) {
    if (auto* h = handleOf(ft_, id)) { zwlr_foreign_toplevel_handle_v1_close(h); wl_display_flush(display_); }
}
void Display::toplevelSetMinimized(uint32_t id, bool on) {
    if (auto* h = handleOf(ft_, id)) {
        if (on) zwlr_foreign_toplevel_handle_v1_set_minimized(h);
        else zwlr_foreign_toplevel_handle_v1_unset_minimized(h);
        wl_display_flush(display_);
    }
}
void Display::toplevelSetMaximized(uint32_t id, bool on) {
    if (auto* h = handleOf(ft_, id)) {
        if (on) zwlr_foreign_toplevel_handle_v1_set_maximized(h);
        else zwlr_foreign_toplevel_handle_v1_unset_maximized(h);
        wl_display_flush(display_);
    }
}
void Display::toplevelSetFullscreen(uint32_t id, bool on) {
    auto* h = handleOf(ft_, id);
    if (!h || zwlr_foreign_toplevel_handle_v1_get_version(h) < 2) return;
    if (on) zwlr_foreign_toplevel_handle_v1_set_fullscreen(h, nullptr);
    else zwlr_foreign_toplevel_handle_v1_unset_fullscreen(h);
    wl_display_flush(display_);
}

void Display::toplevelSetRectangle(uint32_t id, Surface* on, const Rect& r) {
    auto* h = handleOf(ft_, id);
    if (!h || !on || !on->surface_) return;
    zwlr_foreign_toplevel_handle_v1_set_rectangle(h, on->surface_, (int)std::lround(r.x), (int)std::lround(r.y),
                                                  (int)std::lround(r.w), (int)std::lround(r.h));
    wl_display_flush(display_);
}

} // namespace platform
