// The clipboard: wl_data_device's selection, as text.
#include "platform/wayland.h"
#include <wayland-client.h>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <unistd.h>

namespace platform {

#define DPY(d) static_cast<Display*>(d)

static void offer_offer(void* d, wl_data_offer* o, const char* mime) { DPY(d)->offerMime(o, mime); }
static void offer_source_actions(void*, wl_data_offer*, uint32_t) {}
static void offer_action(void*, wl_data_offer*, uint32_t) {}
static const wl_data_offer_listener kOffer = {offer_offer, offer_source_actions, offer_action};

static void dd_data_offer(void* d, wl_data_device*, wl_data_offer* o) { DPY(d)->dataOffer(o); }
static void dd_enter(void*, wl_data_device*, uint32_t, wl_surface*, wl_fixed_t, wl_fixed_t, wl_data_offer*) {}
static void dd_leave(void*, wl_data_device*) {}
static void dd_motion(void*, wl_data_device*, uint32_t, wl_fixed_t, wl_fixed_t) {}
static void dd_drop(void*, wl_data_device*) {}
static void dd_selection(void* d, wl_data_device*, wl_data_offer* o) { DPY(d)->selection(o); }
static const wl_data_device_listener kDevice = {dd_data_offer, dd_enter, dd_leave, dd_motion, dd_drop, dd_selection};

static void src_target(void*, wl_data_source*, const char*) {}
static void src_send(void* d, wl_data_source* s, const char* mime, int fd) { DPY(d)->sourceSend(s, mime, fd); }
static void src_cancelled(void* d, wl_data_source* s) { DPY(d)->sourceCancelled(s); }
static void src_dnd_drop(void*, wl_data_source*) {}
static void src_dnd_finished(void*, wl_data_source*) {}
static void src_action(void*, wl_data_source*, uint32_t) {}
static const wl_data_source_listener kSource = {src_target, src_send, src_cancelled, src_dnd_drop, src_dnd_finished, src_action};

static const char* kTextMimes[] = {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "TEXT", "STRING"};

void Display::makeDataDevice() {
    if (dataDevice_ || !dataMgr_ || !seat_) return;
    dataDevice_ = wl_data_device_manager_get_data_device(dataMgr_, seat_);
    wl_data_device_add_listener(dataDevice_, &kDevice, this);
}

void Display::dataOffer(wl_data_offer* o) {
    offers_.push_back({o, {}});
    wl_data_offer_add_listener(o, &kOffer, this);
}

void Display::offerMime(wl_data_offer* o, const char* mime) {
    for (auto& [offer, mimes] : offers_)
        if (offer == o) mimes.push_back(mime);
}

void Display::dropOffer(wl_data_offer* o) {
    for (size_t i = 0; i < offers_.size(); i++)
        if (offers_[i].first == o) {
            offers_.erase(offers_.begin() + (long)i);
            break;
        }
    wl_data_offer_destroy(o);
}

void Display::selection(wl_data_offer* o) {
    if (selectionOffer_ && selectionOffer_ != o) dropOffer(selectionOffer_);
    selectionOffer_ = o;
    // offers that were neither the selection nor kept (drag and drop ones) go
    for (size_t i = 0; i < offers_.size();) {
        if (offers_[i].first != o) {
            wl_data_offer_destroy(offers_[i].first);
            offers_.erase(offers_.begin() + (long)i);
        } else {
            i++;
        }
    }
}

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

void Display::sourceSend(wl_data_source*, const char*, int fd) {
    // the reader is another client (or us, reading our own: then from clipText_ directly)
    int fl = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
    size_t off = 0;
    while (off < clipText_.size()) {
        ssize_t w = write(fd, clipText_.data() + off, clipText_.size() - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        off += (size_t)w;
    }
    close(fd);
}

void Display::sourceCancelled(wl_data_source* s) {
    wl_data_source_destroy(s);
    if (s == source_) source_ = nullptr;
}

void Display::readClipboard(std::function<void(std::string)> done) {
    if (source_) {   // ours
        done(clipText_);
        return;
    }
    const char* mime = nullptr;
    for (auto& [offer, mimes] : offers_)
        if (offer == selectionOffer_)
            for (const char* m : kTextMimes)
                if (!mime)
                    for (auto& have : mimes)
                        if (have == m) { mime = m; break; }
    int fds[2];
    if (!selectionOffer_ || !mime || pipe2(fds, O_CLOEXEC) != 0) {
        done("");
        return;
    }
    wl_data_offer_receive(selectionOffer_, mime, fds[1]);
    close(fds[1]);
    wl_display_flush(display_);
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    int rfd = fds[0];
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

} // namespace platform
