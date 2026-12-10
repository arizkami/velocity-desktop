// wl_data_device: the clipboard (its selection, as text) and drag and drop (both ways: dragging out
// of our surfaces, and drops onto them from us or other clients).
#include "platform/wayland.h"
#include <wayland-client.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <sys/mman.h>
#include <unistd.h>

namespace platform {

#define DPY(d) static_cast<Display*>(d)

static void offer_offer(void* d, wl_data_offer* o, const char* mime) { DPY(d)->offerMime(o, mime); }
static void offer_source_actions(void* d, wl_data_offer* o, uint32_t a) { DPY(d)->offerSourceActions(o, a); }
static void offer_action(void* d, wl_data_offer* o, uint32_t a) { DPY(d)->offerAction(o, a); }
static const wl_data_offer_listener kOffer = {offer_offer, offer_source_actions, offer_action};

static void dd_data_offer(void* d, wl_data_device*, wl_data_offer* o) { DPY(d)->dataOffer(o); }
static void dd_enter(void* d, wl_data_device*, uint32_t serial, wl_surface* s, wl_fixed_t x, wl_fixed_t y, wl_data_offer* o) {
    DPY(d)->dndEnter(serial, s, (float)wl_fixed_to_double(x), (float)wl_fixed_to_double(y), o);
}
static void dd_leave(void* d, wl_data_device*) { DPY(d)->dndLeave(); }
static void dd_motion(void* d, wl_data_device*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
    DPY(d)->dndMotion((float)wl_fixed_to_double(x), (float)wl_fixed_to_double(y));
}
static void dd_drop(void* d, wl_data_device*) { DPY(d)->dndDrop(); }
static void dd_selection(void* d, wl_data_device*, wl_data_offer* o) { DPY(d)->selection(o); }
static const wl_data_device_listener kDevice = {dd_data_offer, dd_enter, dd_leave, dd_motion, dd_drop, dd_selection};

static void src_target(void*, wl_data_source*, const char*) {}
static void src_send(void* d, wl_data_source* s, const char* mime, int fd) { DPY(d)->sourceSend(s, mime, fd); }
static void src_cancelled(void* d, wl_data_source* s) { DPY(d)->sourceCancelled(s); }
static void src_dnd_drop(void* d, wl_data_source* s) { DPY(d)->sourceDropped(s); }
static void src_dnd_finished(void* d, wl_data_source* s) { DPY(d)->sourceFinished(s); }
static void src_action(void* d, wl_data_source* s, uint32_t a) { DPY(d)->sourceAction(s, a); }
static const wl_data_source_listener kSource = {src_target, src_send, src_cancelled, src_dnd_drop, src_dnd_finished, src_action};

static const char* kTextMimes[] = {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "TEXT", "STRING"};

void Display::makeDataDevice() {
    if (dataDevice_ || !dataMgr_ || !seat_) return;
    dataDevice_ = wl_data_device_manager_get_data_device(dataMgr_, seat_);
    wl_data_device_add_listener(dataDevice_, &kDevice, this);
}

// ---------------------------------------------------------------------------------- offers

Display::Offer* Display::offerOf(wl_data_offer* o) {
    for (auto& of : offers_)
        if (of.o == o) return &of;
    return nullptr;
}

void Display::dataOffer(wl_data_offer* o) {
    Offer of;
    of.o = o;
    offers_.push_back(std::move(of));
    wl_data_offer_add_listener(o, &kOffer, this);
}

void Display::offerMime(wl_data_offer* o, const char* mime) {
    if (Offer* of = offerOf(o)) of->mimes.push_back(mime);
}

void Display::offerSourceActions(wl_data_offer* o, uint32_t a) {
    if (Offer* of = offerOf(o)) of->sourceActions = a;
}

void Display::offerAction(wl_data_offer* o, uint32_t a) {
    if (Offer* of = offerOf(o)) of->action = a;
}

void Display::dropOffer(wl_data_offer* o) {
    for (size_t i = 0; i < offers_.size(); i++)
        if (offers_[i].o == o) {
            offers_.erase(offers_.begin() + (long)i);
            break;
        }
    wl_data_offer_destroy(o);
}

void Display::selection(wl_data_offer* o) {
    if (selectionOffer_ && selectionOffer_ != o) dropOffer(selectionOffer_);
    selectionOffer_ = o;
    // offers that are neither the selection nor a drag going on (or a drop being read) go
    for (size_t i = 0; i < offers_.size();) {
        if (offers_[i].o != o && offers_[i].o != dndOffer_ && !offers_[i].busy) {
            wl_data_offer_destroy(offers_[i].o);
            offers_.erase(offers_.begin() + (long)i);
        } else {
            i++;
        }
    }
}

// Reads fd to its end (in the main loop), then closes it and calls done.
void Display::readFd(int rfd, std::function<void(std::string)> done) {
    fcntl(rfd, F_SETFL, O_NONBLOCK);
    auto buf = std::make_shared<std::string>();
    watch(rfd, [this, rfd, buf, done] {
        char tmp[65536];
        for (;;) {
            ssize_t n = read(rfd, tmp, sizeof tmp);
            if (n > 0) {
                buf->append(tmp, (size_t)n);
                if (buf->size() > (64u << 20)) n = 0;   // 64 MB is plenty
                else continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;   // more later
            unwatch(rfd);
            close(rfd);
            done(*buf);
            return;
        }
    });
}

static void writeAll(int fd, const std::string& data) {
    int fl = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
    size_t off = 0;
    while (off < data.size()) {
        ssize_t w = write(fd, data.data() + off, data.size() - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        off += (size_t)w;
    }
    close(fd);
}

// ------------------------------------------------------------------------------ clipboard

void Display::setClipboard(const std::string& text) {
    if (!dataMgr_ || !dataDevice_) return;
    if (source_) wl_data_source_destroy(source_);
    clipText_ = text;
    source_ = wl_data_device_manager_create_data_source(dataMgr_);
    wl_data_source_add_listener(source_, &kSource, this);
    for (const char* m : kTextMimes) wl_data_source_offer(source_, m);
    wl_data_device_set_selection(dataDevice_, source_, inputSerial_);
    wl_display_flush(display_);
}

void Display::sourceSend(wl_data_source* s, const char* mime, int fd) {
    // the reader is another client (or us, reading our own: then from clipText_ / dragData_ directly)
    if (s && s == dragSource_) {
        for (auto& [m, data] : dragData_)
            if (m == mime) {
                writeAll(fd, data);
                return;
            }
        close(fd);
        return;
    }
    writeAll(fd, clipText_);
}

void Display::sourceCancelled(wl_data_source* s) {
    if (s && s == dragSource_) {   // dropped nowhere, refused, or another drag took over
        endDrag(DndNone);
        return;
    }
    wl_data_source_destroy(s);
    if (s == source_) source_ = nullptr;
}

void Display::readClipboard(std::function<void(std::string)> done) {
    if (source_) {   // ours
        done(clipText_);
        return;
    }
    const char* mime = nullptr;
    if (Offer* of = selectionOffer_ ? offerOf(selectionOffer_) : nullptr)
        for (const char* m : kTextMimes)
            if (!mime)
                for (auto& have : of->mimes)
                    if (have == m) { mime = m; break; }
    int fds[2];
    if (!selectionOffer_ || !mime || pipe2(fds, O_CLOEXEC) != 0) {
        done("");
        return;
    }
    wl_data_offer_receive(selectionOffer_, mime, fds[1]);
    close(fds[1]);
    wl_display_flush(display_);
    readFd(fds[0], std::move(done));
}

// ---------------------------------------------------------------- drag and drop: the source

// A wl_shm buffer holding the drag image.
static wl_buffer* imageBuffer(wl_shm* shm, const DragImage& img) {
    // a scaled buffer's size must be a multiple of its scale
    int sc = std::max(1, img.scale), w = img.width - img.width % sc, h = img.height - img.height % sc;
    size_t stride = (size_t)w * 4, size = stride * (size_t)h;
    if (!shm || !size || img.argb.size() < (size_t)img.width * img.height) return nullptr;
    int fd = memfd_create("sphere-drag-icon", MFD_CLOEXEC);
    if (fd < 0) return nullptr;
    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        return nullptr;
    }
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        close(fd);
        return nullptr;
    }
    for (int y = 0; y < h; y++) memcpy((char*)p + stride * y, &img.argb[(size_t)y * img.width], stride);
    munmap(p, size);
    wl_shm_pool* pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    wl_buffer* buf = wl_shm_pool_create_buffer(pool, 0, w, h, (int32_t)stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return buf;
}

bool Display::startDrag(Surface* from, std::vector<std::pair<std::string, std::string>> data, uint32_t actions,
                        const DragImage* image, std::function<void(uint32_t)> done) {
    if (!dataMgr_ || !dataDevice_ || !from || !from->surface_ || data.empty() || !pressSerial_) return false;
    if (dragSource_) endDrag(DndNone);
    dragSource_ = wl_data_device_manager_create_data_source(dataMgr_);
    wl_data_source_add_listener(dragSource_, &kSource, this);
    for (auto& [mime, bytes] : data) wl_data_source_offer(dragSource_, mime.c_str());
    if (wl_data_source_get_version(dragSource_) >= WL_DATA_SOURCE_SET_ACTIONS_SINCE_VERSION)
        wl_data_source_set_actions(dragSource_, actions & (DndCopy | DndMove));
    dragData_ = std::move(data);
    dragDone_ = std::move(done);
    dragAction_ = 0;
    if (image && image->width > 0 && image->height > 0 && shm_) {
        dragIconBuf_ = imageBuffer(shm_, *image);
        if (dragIconBuf_) dragIcon_ = wl_compositor_create_surface(compositor_);
    }
    wl_data_device_start_drag(dataDevice_, dragSource_, from->surface_, dragIcon_, pressSerial_);
    if (dragIcon_) {
        // after start_drag: the compositor follows the icon's offset from then on
        int sc = std::max(1, image->scale);
        if (compositorVersion_ >= 3) wl_surface_set_buffer_scale(dragIcon_, sc);
        if (compositorVersion_ >= WL_SURFACE_OFFSET_SINCE_VERSION) {
            wl_surface_attach(dragIcon_, dragIconBuf_, 0, 0);
            wl_surface_offset(dragIcon_, -image->hotX, -image->hotY);
        } else {
            wl_surface_attach(dragIcon_, dragIconBuf_, -image->hotX, -image->hotY);
        }
        wl_surface_damage(dragIcon_, 0, 0, image->width / sc + 1, image->height / sc + 1);
        wl_surface_commit(dragIcon_);
    }
    wl_display_flush(display_);
    return true;
}

void Display::sourceAction(wl_data_source* s, uint32_t a) {
    if (s && s == dragSource_) dragAction_ = a;
}

void Display::sourceDropped(wl_data_source*) {}   // dnd_finished (or cancelled) follows

void Display::sourceFinished(wl_data_source* s) {
    if (s && s == dragSource_) endDrag(dragAction_ ? dragAction_ : DndCopy);
}

void Display::endDrag(uint32_t action) {
    auto done = std::move(dragDone_);
    dragDone_ = nullptr;
    if (dragSource_) wl_data_source_destroy(dragSource_);
    dragSource_ = nullptr;
    dragData_.clear();
    dragAction_ = 0;
    if (dragIcon_) wl_surface_destroy(dragIcon_);
    if (dragIconBuf_) wl_buffer_destroy(dragIconBuf_);
    dragIcon_ = nullptr;
    dragIconBuf_ = nullptr;
    wl_display_flush(display_);
    if (done) done(action);
}

// ---------------------------------------------------------------- drag and drop: the target

void Display::dndEnter(uint32_t serial, wl_surface* ws, float x, float y, wl_data_offer* o) {
    if (dndOffer_ && dndOffer_ != o) dndLeave();
    dndOffer_ = o;   // null: a drag inside another client, with nothing to give
    dndSurface_ = find(ws);
    dndSerial_ = serial;
    dndX_ = x;
    dndY_ = y;
    dndAnswer_ = {};
    dndUpdate();
}

void Display::dndMotion(float x, float y) {
    dndX_ = x;
    dndY_ = y;
    dndUpdate();
}

void Display::dndUpdate() {
    if (!dndOffer_) return;
    DropAnswer a;
    if (dndSurface_ && dndSurface_->onDragOver) {
        DragOffer d;
        d.x = dndX_;
        d.y = dndY_;
        if (Offer* of = offerOf(dndOffer_)) {
            d.mimes = of->mimes;
            d.sourceActions = of->sourceActions;
        }
        if (wl_data_offer_get_version(dndOffer_) < WL_DATA_OFFER_SET_ACTIONS_SINCE_VERSION) d.sourceActions = DndCopy;
        d.fromUs = dragSource_ != nullptr;
        a = dndSurface_->onDragOver(d);
    }
    a.actions &= DndCopy | DndMove;
    if (!a.actions || a.mime.empty()) a = {};
    if (!(a.preferred & a.actions) || (a.preferred != DndCopy && a.preferred != DndMove)) a.preferred = DndNone;
    dndAnswer_ = a;
    // sent on every motion, even unchanged: the compositor makes its choice again (modifier keys)
    wl_data_offer_accept(dndOffer_, dndSerial_, a.mime.empty() ? nullptr : a.mime.c_str());
    if (wl_data_offer_get_version(dndOffer_) >= WL_DATA_OFFER_SET_ACTIONS_SINCE_VERSION)
        wl_data_offer_set_actions(dndOffer_, a.actions, a.preferred);
    wl_display_flush(display_);
}

void Display::dndLeave() {
    Surface* s = dndSurface_;
    wl_data_offer* o = dndOffer_;
    dndOffer_ = nullptr;
    dndSurface_ = nullptr;
    dndAnswer_ = {};
    if (o) {
        Offer* of = offerOf(o);
        if (!of || !of->busy) dropOffer(o);
    }
    if (s && s->onDragLeave) s->onDragLeave();
}

void Display::dndDrop() {
    wl_data_offer* o = dndOffer_;
    Surface* s = dndSurface_;
    Offer* of = o ? offerOf(o) : nullptr;
    if (!o || !of || !s || !s->onDrop || dndAnswer_.mime.empty()) return;   // the leave that follows tidies up
    uint32_t action = wl_data_offer_get_version(o) >= WL_DATA_OFFER_ACTION_SINCE_VERSION ? of->action : (uint32_t)DndCopy;
    if (!(action & (DndCopy | DndMove))) return;
    of->busy = true;
    dndOffer_ = nullptr;   // the leave that follows the drop must not take it: it is read now
    float x = dndX_, y = dndY_;
    std::string mime = dndAnswer_.mime;
    auto finish = [this, o, s, x, y, action, mime](std::string data) {
        if (wl_data_offer_get_version(o) >= WL_DATA_OFFER_FINISH_SINCE_VERSION) wl_data_offer_finish(o);
        dropOffer(o);
        wl_display_flush(display_);
        // the surface may have gone while the data came
        bool alive = std::any_of(surfaces_.begin(), surfaces_.end(), [&](auto& p) { return p.get() == s; });
        if (alive && s->onDrop) s->onDrop(x, y, action, mime, data);
    };
    if (dragSource_) {   // our own drag: no round trip through a pipe to ourselves
        std::string data;
        for (auto& [m, bytes] : dragData_)
            if (m == mime) data = bytes;
        finish(data);
        return;
    }
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) {
        finish("");
        return;
    }
    wl_data_offer_receive(o, mime.c_str(), fds[1]);
    close(fds[1]);
    wl_display_flush(display_);
    readFd(fds[0], finish);
}

} // namespace platform
