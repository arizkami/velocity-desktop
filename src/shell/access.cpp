// "Allow … ?" permission dialogs, one at a time (the others wait their turn):
//  - apps asking for the camera, microphone, location, screenshots, running in the background...:
//    xdg-desktop-portal's Access dialog, which our portal backend (sphere-files --portal) hands to
//    `sphere-shell --ask-access`; xdg-desktop-portal remembers the answer in its permission store
//    (System Settings ▸ Privacy & Security lists it and can take it back)
//  - disks: a USB stick or SD card that is plugged in isn't opened (mounted) until allowed; an
//    allowed disk is remembered (sphere::perms, ~/.config/sphereos/permissions.conf) and opens by
//    itself the next time
// A click that lands right as a dialog appears doesn't count: nothing gets allowed by a click that
// was meant for what was under it. Return doesn't allow either; Esc says no.
#include "shell/shell.h"
#include "sphere/ipc.h"
#include "sphere/permissions.h"

#include <gio/gio.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <poll.h>
#include <algorithm>
#include <cstring>

namespace shell {

using namespace text;
using namespace sphere;

namespace {

constexpr float kArmDelay = 0.6f;   // seconds before Allow takes clicks

Color panelInk() { return isDark() ? Color::white(0.92f) : Color::black(0.85f); }

std::string lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// what is asked for, from the portal's words and icon name
std::string kindOf(const std::string& title, const std::string& sub, const std::string& icon) {
    std::string t = lower(title + " " + sub + " " + icon);
    auto has = [&](const char* w) { return t.find(w) != std::string::npos; };
    if (has("camera") || has("webcam")) return "camera";
    if (has("microphone") || has("audio-input") || has("record audio")) return "microphone";
    if (has("location") || has("find-location")) return "location";
    if (has("screenshot") || has("screen")) return "screen";
    if (has("background") || has("autostart")) return "background";
    if (has("speaker") || has("audio-output")) return "speaker";
    if (has("notification")) return "notification";
    if (has("disk") || has("drive") || has("usb")) return "disk";
    return "";
}

struct KindLook {
    const char* symbol;
    Color tint;
};
KindLook lookOf(const std::string& k) {
    if (k == "camera") return {"camera.fill", Color::rgb(52, 199, 89)};
    if (k == "microphone") return {"microphone.fill", Color::rgb(255, 149, 0)};
    if (k == "location") return {"location.fill", Color::rgb(10, 122, 255)};
    if (k == "screen") return {"camera.viewfinder", Color::rgb(175, 82, 222)};
    if (k == "background") return {"clock.fill", Color::rgb(94, 92, 230)};
    if (k == "speaker") return {"speaker.wave.2.fill", Color::rgb(255, 55, 95)};
    if (k == "notification") return {"bell.fill", Color::rgb(255, 59, 48)};
    if (k == "disk") return {"externaldrive", Color::rgb(142, 142, 147)};
    return {"hand.raised.fill", Color::rgb(10, 122, 255)};
}

std::string volumeId(GVolume* v) {
    gchar* id = g_volume_get_uuid(v);
    if (!id) id = g_volume_get_identifier(v, G_VOLUME_IDENTIFIER_KIND_UUID);
    if (!id) id = g_volume_get_identifier(v, G_VOLUME_IDENTIFIER_KIND_UNIX_DEVICE);
    std::string s = id ? id : "";
    g_free(id);
    return s;
}

std::string volumeName(GVolume* v) {
    gchar* n = g_volume_get_name(v);
    std::string s = n ? std::string(n) : tr("Untitled");
    g_free(n);
    return s;
}

std::string driveName(GVolume* v) {
    GDrive* d = g_volume_get_drive(v);
    if (!d) return "";
    gchar* n = g_drive_get_name(d);
    std::string s = n ? n : "";
    g_free(n);
    g_object_unref(d);
    return s;
}

} // namespace

AccessAsk Shell::diskAsk(const std::string& name, const std::string& drive) {
    AccessAsk a;
    a.kind = "disk";
    a.app = name;
    // (a dialog's text is taken in the language of the moment it comes up)
    a.title = trf("Allow “%1” to connect?", name);
    a.message = drive.empty() || drive == name
                    ? tr("A disk was connected. Allow it to open its files in Finder and in your apps.")
                    : trf("“%1” was connected. Allow it to open its files in Finder and in your apps.", drive);
    a.fine = tr("Only allow disks you know. It will open by itself next time.");
    return a;
}

// ------------------------------------------------- sphere-shell --ask-access
// --app ID --title T --subtitle S --body B [--grant L] [--deny L] [--icon NAME]
// Prints "allow" (exit 0) or "deny" (exit 1). No running shell: "deny".
int Shell::askAccessClient(int argc, char** argv, int i) {
    std::string app, title, sub, body, grant, deny, icon;
    for (i = i + 1; i < argc; i++) {
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (!strcmp(argv[i], "--app")) app = next();
        else if (!strcmp(argv[i], "--title")) title = next();
        else if (!strcmp(argv[i], "--subtitle")) sub = next();
        else if (!strcmp(argv[i], "--body")) body = next();
        else if (!strcmp(argv[i], "--grant")) grant = next();
        else if (!strcmp(argv[i], "--deny")) deny = next();
        else if (!strcmp(argv[i], "--icon")) icon = next();
    }
    IpcConn c;
    bool allow = false;
    if (!c.connect(ipcPath())) {
        fprintf(stderr, "sphere-shell --ask-access: no running shell at %s\n", ipcPath().c_str());
    } else {
        c.send({"ask-access", app, title, sub, body, grant, deny, icon});
        bool done = false;
        while (!done) {
            pollfd p{c.fd(), POLLIN, 0};
            if (poll(&p, 1, -1) < 0) break;
            if (!c.read([&](const Msg& r) {
                    if (r.size() >= 2 && r[0] == "ask-access") {
                        allow = r[1] == "allow";
                        done = true;
                    }
                }))
                break;
        }
    }
    printf("%s\n", allow ? "allow" : "deny");
    return allow ? 0 : 1;
}

void Shell::askAccess(Client& c, const Msg& m) {
    auto f = [&](size_t i) { return i < m.size() ? m[i] : std::string(); };
    AccessAsk a;
    std::string appId = f(1), icon = f(7);
    a.title = f(2);
    a.message = f(3);
    a.fine = f(4);
    if (a.message.empty()) std::swap(a.message, a.fine);
    if (!f(5).empty()) a.allow = f(5);
    if (!f(6).empty()) a.deny = f(6);
    a.kind = kindOf(a.title, a.message, icon);
    a.ownerFd = c.fd;
    if (!appId.empty()) {
        AppMenus::Info inf = appMenus_.info(appId);
        a.app = inf.name.empty() ? appId : inf.name;
        a.icon = inf.icon;
    } else if (Client* x = activeClient()) {   // an unsandboxed app: the one in front asked
        a.app = x->name.empty() ? x->appId : x->name;
        a.icon = appMenus_.info(x->appId).icon;
    } else if (const platform::ForeignToplevel* t = activeForeign()) {
        AppMenus::Info inf = appMenus_.info(t->appId);
        a.app = inf.name.empty() ? t->appId : inf.name;
        a.icon = inf.icon;
    }
    if (a.app.empty()) a.app = tr("An app");
    if (a.title.empty()) a.title = trf("Allow “%1” access?", a.app);
    pushAsk(std::move(a));
}

void Shell::pushAsk(AccessAsk a) {
    asks_.push_back(std::move(a));
    if (asks_.size() == 1) asks_.front().shownAt = now();
    redrawAll();
}

// the front dialog's answer: tell whoever asked, then the next one comes up
void Shell::answerAsk(bool allow) {
    if (asks_.empty()) return;
    AccessAsk a = std::move(asks_.front());
    asks_.pop_front();
    if (!asks_.empty()) asks_.front().shownAt = now();
    if (a.ownerFd >= 0)
        for (auto& x : clients_)
            if (x.fd == a.ownerFd) x.conn->send({"ask-access", allow ? "allow" : "deny"});
    if (a.volume) {
        auto* v = static_cast<GVolume*>(a.volume);
        if (allow) {
            perms::remember("disk", volumeId(v), true, a.app);
            mountDisk(v);
        }
        g_object_unref(v);
    }
    redrawAll();
}

// the asking connection went away (the portal's request was closed): its dialog goes too
void Shell::dropAsks(int fd) {
    bool front = !asks_.empty() && asks_.front().ownerFd == fd;
    asks_.erase(std::remove_if(asks_.begin(), asks_.end(), [&](const AccessAsk& a) { return a.ownerFd == fd; }), asks_.end());
    if (front && !asks_.empty()) asks_.front().shownAt = now();
}

void Shell::accessClick(const std::string& h) {
    if (asks_.empty()) return;
    if (h == "access:deny") answerAsk(false);
    else if (h == "access:allow" && now() - asks_.front().shownAt >= kArmDelay) answerAsk(true);
}

void Shell::accessKey(const platform::InputEvent& e) {
    if (e.keysym == XKB_KEY_Escape) answerAsk(false);
}

void Shell::drawAccess() {
    askAppear_ = tweenTo(askTw_, !asks_.empty(), motion::kQuick, motion::kFast);
    if (askAppear_ <= 0) return;
    if (asks_.empty()) {   // fading out: draw the last one as it was
        if (!askLast_) return;
    } else {
        askLast_ = std::make_unique<AccessAsk>(asks_.front());
    }
    const AccessAsk& a = *askLast_;
    float e = askAppear_;
    BlurFx fx{this, 1 - e};
    const float AW = 300, pad = 20;
    auto title = wrapLines(ts_, Bold, 13, a.title, AW - 2 * pad);
    auto msg = wrapLines(ts_, Regular, 11.5f, a.message, AW - 2 * pad);
    auto fine = wrapLines(ts_, Regular, 10.5f, a.fine, AW - 2 * pad);
    float h = pad + 64 + 12 + title.size() * 17 + 6 + msg.size() * 15 + (fine.empty() ? 0 : 8 + fine.size() * 14) + 18 + 30 + pad;
    Rect P{std::round((W_ - AW) / 2), std::round(H_ * 0.28f - (1 - e) * 8), AW, h};
    auto& hits = cur_->hits;
    hits.push_back({"access:bg", {0, 0, W_, H_}});
    fx.r = P;
    fx.rad = 26;
    gfx::Renderer& r = R();
    r.setOpacity(e);
    r.rect({0, 0, W_, H_}, 0, Color::black(0.18f));
    r.shadow(P.offset(0, 18), 26, 40, Color::black(0.45f));
    r.glass(P, 26, menuGlass());
    popoverBorder(r, P, 26);
    hits.push_back({"access:panel", P});

    // who asks (a disk: the disk), with what it asks for on a badge
    KindLook look = lookOf(a.kind);
    Rect ic{P.cx() - 32, P.y + pad, 64, 64};
    if (a.kind == "disk") {
        r.rect(ic.inset(2), 14, fg(0.10f));
        symbol(ic.inset(12), "externaldrive", panelInk(), 116);
    } else {
        appIcon(ic, 0, a.icon);
        Rect badge{ic.right() - 22, ic.bottom() - 22, 28, 28};
        r.rect(badge.inset(-2), 16, isDark() ? Color::rgb(40, 40, 42) : Color::white());
        r.rect(badge, 14, look.tint);
        symbol(badge.inset(6), look.symbol, Color::white(), 0);
    }
    float y = ic.bottom() + 12;
    for (auto& l : title) { ts_.drawIn(r, Bold, 13, {P.x + pad, y, AW - 2 * pad, 17}, l, panelInk(), 1); y += 17; }
    y += 6;
    for (auto& l : msg) { ts_.drawIn(r, Regular, 11.5f, {P.x + pad, y, AW - 2 * pad, 15}, l, fg(0.80f), 1); y += 15; }
    if (!fine.empty()) {
        y += 8;
        for (auto& l : fine) { ts_.drawIn(r, Regular, 10.5f, {P.x + pad, y, AW - 2 * pad, 14}, l, fg(0.55f), 1); y += 14; }
    }
    y += 18;
    float bw = (AW - 2 * pad - 10) / 2;
    Rect deny{P.x + pad, y, bw, 30}, allow{P.x + pad + bw + 10, y, bw, 30};
    r.rect(deny, 15, fg(hover_ == "access:deny" ? 0.22f : 0.14f));
    // the default labels are kept in English (shell.h) and shown translated; a portal's own are shown as given
    const std::string& denyL = a.deny == "Don't Allow" ? tr("Don't Allow") : a.deny;
    const std::string& allowL = a.allow == "Allow" ? tr("Allow") : a.allow;
    ts_.drawIn(r, Medium, 13, deny, ts_.ellipsize(Medium, 13, denyL, bw - 12), panelInk(), 1);
    // Allow waits a moment before it takes clicks; it shows that by coming up to full strength
    bool armed = asks_.empty() || now() - asks_.front().shownAt >= kArmDelay;
    if (!armed) animating_ = true;
    r.rect(allow, 15, kMenuAccent.alpha(armed ? 1.f : 0.45f));
    if (armed && hover_ == "access:allow") r.rect(allow, 15, Color::white(0.10f));
    ts_.drawIn(r, Semibold, 13, allow, ts_.ellipsize(Semibold, 13, allowL, bw - 12), Color::white(armed ? 1.f : 0.6f), 1);
    hits.push_back({"access:deny", deny});
    hits.push_back({"access:allow", allow});
    if (asks_.size() > 1) {   // more waiting
        std::string more = trf("+%1 more", asks_.size() - 1);
        ts_.drawIn(r, Regular, 10.5f, {P.x, P.bottom() - pad + 2, AW, 14}, more, fg(0.45f), 1);
    }
    r.setOpacity(1);
}

// ------------------------------------------------------------------ disks
void Shell::startDiskWatch() {
    GVolumeMonitor* vm = g_volume_monitor_get();   // kept for the session
    g_signal_connect(vm, "volume-added", G_CALLBACK(+[](GVolumeMonitor*, GVolume* v, gpointer self) {
                         static_cast<Shell*>(self)->diskAdded(v);
                     }), this);
    g_signal_connect(vm, "volume-removed", G_CALLBACK(+[](GVolumeMonitor*, GVolume* v, gpointer self) {
                         static_cast<Shell*>(self)->diskRemoved(v);
                     }), this);
}

void Shell::diskAdded(void* p) {
    auto* v = static_cast<GVolume*>(p);
    if (!g_volume_can_mount(v)) return;
    if (GMount* m = g_volume_get_mount(v)) {   // already open
        g_object_unref(m);
        return;
    }
    // disks that come and go (USB, SD cards, loop images set up by the user); not the
    // computer's own partitions, which stay as the system set them up
    if (!g_volume_should_automount(v)) return;
    std::string id = volumeId(v), name = volumeName(v);
    if (id.empty()) return;
    if (settings_.flag("disks.allowAll") || perms::lookup("disk", id) == "allow") {
        mountDisk(v);
        return;
    }
    AccessAsk a = diskAsk(name, driveName(v));
    a.volume = g_object_ref(v);
    pushAsk(std::move(a));
}

void Shell::diskRemoved(void* p) {
    bool front = !asks_.empty() && asks_.front().volume == p;
    for (auto it = asks_.begin(); it != asks_.end();) {
        if (it->volume == p) {
            g_object_unref(static_cast<GVolume*>(it->volume));
            it = asks_.erase(it);
        } else ++it;
    }
    if (front && !asks_.empty()) asks_.front().shownAt = now();
    redrawAll();
}

void Shell::mountDisk(void* p) {
    auto* v = static_cast<GVolume*>(p);
    struct Ctx {
        Shell* s;
        std::string name;
    };
    auto* ctx = new Ctx{this, volumeName(v)};
    GMountOperation* op = g_mount_operation_new();
    g_volume_mount(v, G_MOUNT_MOUNT_NONE, op, nullptr, +[](GObject* src, GAsyncResult* res, gpointer d) {
        auto* c = static_cast<Ctx*>(d);
        GError* e = nullptr;
        if (g_volume_mount_finish(G_VOLUME(src), res, &e)) {
            c->s->notify(c->name, tr("Connected. Its files are in Finder."), 108, "");
        } else {
            fprintf(stderr, "[shell] can't mount %s: %s\n", c->name.c_str(), e ? e->message : "?");
            c->s->notify(c->name, e ? trf("Couldn't open the disk: %1", e->message) : tr("Couldn't open the disk."), 108, "");
        }
        if (e) g_error_free(e);
        c->s->redrawAll();
        delete c;
    }, ctx);
    g_object_unref(op);
}

} // namespace shell
