#include "shell/shell.h"
#include <gdk-pixbuf/gdk-pixbuf.h>
#include "sphere/sysinfo.h"
#include "sphere/system.h"
#include "sphere/wallpaper.h"

#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <linux/input-event-codes.h>
#include <optional>
#include <unistd.h>

namespace shell {

// dock padding around the icons and gap to the screen edge, relative to the icon size
constexpr float kDockPad = 0.19f, kDockMargin = 0.17f;

namespace fs = std::filesystem;
using gfx::GlassStyle;
using namespace text;
using namespace sphere;

namespace {
// menu / Control Center text: follows the appearance (sphere::setDark)
Color menuInk() { return isDark() ? Color::white(0.92f) : Color::black(0.85f); }

} // namespace

float Shell::now() const {
    return std::chrono::duration<float>(std::chrono::steady_clock::now() - t0_).count();
}

// ============================================================== start-up
static void usage() {
    printf("usage: sphere-shell [options]\n"
           "  --scale N            buffer scale (default: what the compositor prefers)\n"
           "  --fullscreen         one fullscreen window even if the compositor has layer-shell\n"
           "  --size WxH           size for the fullscreen window if the compositor leaves it to us\n"
           "  --blur K             frosted blur strength, 0.25-2 (default 1 = sigma 16 px)\n"
           "  --wallpaper FILE     photo wallpaper (JPEG/PNG...) instead of the procedural one\n"
           "  --icons DIR | --no-icons\n"
           "  --screenshot FILE    render, write a PNG and exit (implies --fullscreen)\n"
           "  --frames N           minimum frames before the screenshot (default 3)\n"
           "  --wallpaper-only     draw only the wallpaper\n"
           "  --send CMD           tell the running shell: mission-control | launchpad |\n"
           "                       volume-up | volume-down | volume-mute | brightness-up | brightness-down |\n"
           "                       menu-item MENU ITEM (the active app's menu bar)\n"
           "  --askpass [PROMPT]   ask for a password in the running shell, print it (SUDO_ASKPASS)\n"
           "  --script \"CMDS\"      scripted input, ';'-separated:\n"
           "                       move X Y | click X Y | dblclick X Y | rclick X Y | wait N |\n"
           "                       scroll X Y DY | type TEXT | key KEYSYM\n");
}

int Shell::run(int argc, char** argv) {
    int scale = 0, fw = 1440, fh = 900, frames = 3;
    bool forceSingle = false, noIcons = false;
    std::string script, iconDir;
    for (int i = 1; i < argc; i++) {
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (!strcmp(argv[i], "--scale")) scale = std::max(1, atoi(next()));
        else if (!strcmp(argv[i], "--size")) sscanf(next(), "%dx%d", &fw, &fh);
        else if (!strcmp(argv[i], "--blur")) blur_ = std::clamp((float)atof(next()), 0.25f, 2.0f);
        else if (!strcmp(argv[i], "--fullscreen")) forceSingle = true;
        else if (!strcmp(argv[i], "--send")) {   // tell the running shell (bind to a keyboard shortcut)
            std::string cmd = next();
            sphere::IpcConn c;
            if (!c.connect(sphere::ipcPath())) {
                fprintf(stderr, "[shell] no running sphere-shell at %s\n", sphere::ipcPath().c_str());
                return 1;
            }
            std::vector<std::string> msg{cmd};
            while (i + 1 < argc) msg.push_back(argv[++i]);   // menu-item MENU ITEM
            c.send(msg);
            return 0;
        }
        else if (!strcmp(argv[i], "--askpass")) {   // SUDO_ASKPASS / SSH_ASKPASS: prompt in the running shell
            std::string prompt;
            for (int k = i + 1; k < argc; k++) prompt += (prompt.empty() ? "" : " ") + std::string(argv[k]);
            return askpassClient(prompt);
        }
        else if (!strcmp(argv[i], "--screenshot")) shotPath_ = next();
        else if (!strcmp(argv[i], "--frames")) frames = std::max(1, atoi(next()));
        else if (!strcmp(argv[i], "--script")) script = next();
        else if (!strcmp(argv[i], "--wallpaper-only")) wallpaperOnly_ = true;
        else if (!strcmp(argv[i], "--wallpaper")) wallpaper_ = next();
        else if (!strcmp(argv[i], "--icons")) iconDir = next();
        else if (!strcmp(argv[i], "--no-icons")) noIcons = true;
        else { usage(); return strcmp(argv[i], "--help") ? 1 : 0; }
    }
    if (!shotPath_.empty()) {
        shotFrames_ = frames;
        forceSingle = true;
    }
    settings_.load();
    if (!dpy_.connect(scale)) return 1;
    if (!ts_.init(scale > 0 ? (float)scale : 1.f)) {
        fprintf(stderr, "[shell] no usable font found (fontconfig)\n");
        return 1;
    }
    layout_ = std::make_unique<ui::Layout>(ts_);
    icons_.setDir(noIcons ? "" : iconDir.empty() ? Icons::findDefault() : iconDir);
    dock_ = {
        {"files", "Files", 0, "Finder"},       {"", "Apps", 11, "Launchpad"},
        {"", "Browser", 1, "Safari"},          {"", "Mail", 2, "Mail"},
        {"", "Maps", 9, "Maps"},               {"", "Photos", 4, "Photos"},
        {"", "Calendar", 7, ""},               {"", "Notes", 6, "Notes"},
        {"", "Music", 3, "Music"},             {"terminal", "Terminal", 5, "Terminal"},
        {"settings", "System Settings", 8, "Settings"},
    };

    wallpaperFixed_ = !wallpaper_.empty();
    if (wallpaperFixed_) measureBarBackdrop();
    if (!wallpaperFixed_) refreshWallpaper(true);
    setDark(wantDark());
    single_ = forceSingle || !dpy_.hasLayerShell();
    if (!(single_ ? setupSingle(fw, fh) : setupLayers())) return 1;
    fprintf(stderr, "[shell] %.0fx%.0f @%dx, %s, on %s\n", W_, H_, scale_,
            single_ ? "one fullscreen surface (no layer-shell)"
                    : dpy_.isWestonShell() ? "Weston desktop-shell client (background + panel)" : "layer-shell surfaces",
            views_[PWall].r->glRendererName().c_str());
    fprintf(stderr, "[shell] UI font: %s\n", ts_.fontPath(Regular).c_str());
    if (!icons_.dir().empty()) fprintf(stderr, "[shell] icon theme: %s\n", icons_.dir().c_str());

    if (server_.listen(ipcPath())) {
        dpy_.watch(server_.fd(), [this] { acceptClients(); });
        fprintf(stderr, "[shell] apps connect at %s\n", ipcPath().c_str());
    } else {
        fprintf(stderr, "[shell] another shell owns %s; app menus won't show here\n", ipcPath().c_str());
    }
    dpy_.onToplevelsChanged = [this] { toplevelsChanged(); };
    if (!script.empty()) loadScript(script);
    // (not in scripted tests, which must not take the session's name, unless asked: SPHERE_NOTIFY_SERVER=1)
    if (script.empty() || getenv("SPHERE_NOTIFY_SERVER")) {
        startNotificationServer();
        appMenus_.startRegistrar();   // Qt / KDE / Electron menus (com.canonical.dbusmenu)
        startPolkitAgent();   // only where no other agent serves this session (not under GNOME)
    }
    if (const char* t = getenv("SPHERE_TEST_AUTH"))   // tests: show the password prompt
        showAuth({true, "SphereOS wants to make changes.", t, sysinfo::username(), "", "", ""});
    tick();
    dpy_.run([this] { tick(); });
    return 0;
}

// App icons: the SphereOS icon theme by name, a file by absolute path
// (installed apps, other apps' notifications), else the procedural tile.
void Shell::appIcon(const Rect& f, int procId, const std::string& file) {
    if (!file.empty() && file[0] == '/') {
        Rect in = f.inset(f.w * 0.04f);
        int px = (int)std::lround(in.w * R().scale());
        if (gfx::Texture t = R().loadImage(file, px, px, true)) {
            float k = std::min(in.w / t.w, in.h / t.h);
            R().image({in.cx() - t.w * k / 2, in.cy() - t.h * k / 2, t.w * k, t.h * k}, t.id, 0);
            return;
        }
    }
    icons_.appIcon(R(), f, procId, file);
}

bool Shell::setupSingle(int fw, int fh) {
    platform::SurfaceConfig c;
    c.role = platform::Role::Fullscreen;
    c.title = "Sphere Desktop";
    c.appId = "org.sphere.shell";
    c.width = fw;
    c.height = fh;
    platform::Surface* s = dpy_.create(c);
    if (!dpy_.waitConfigured(s)) return false;
    W_ = (float)s->width();
    H_ = (float)s->height();
    attach(PWall, s);
    return true;
}

bool Shell::setupLayers() {
    using namespace platform;
    SurfaceConfig wall;
    wall.role = Role::Layer;
    wall.layer = Layer::Background;
    wall.anchor = AnchorAll;
    wall.exclusive = -1;
    wall.width = wall.height = 0;
    wall.ns = "sphere-wallpaper";
    Surface* ws = dpy_.create(wall);
    if (!dpy_.waitConfigured(ws)) return false;
    W_ = (float)ws->width();
    H_ = (float)ws->height();
    attach(PWall, ws);

    SurfaceConfig bar;
    bar.role = Role::Layer;
    bar.layer = Layer::Top;
    bar.anchor = AnchorTop | AnchorLeft | AnchorRight;
    bar.width = 0;
    bar.height = (int)kMenuBarH;
    bar.exclusive = (int)kMenuBarH;
    bar.ns = "sphere-menubar";
    Surface* bs = dpy_.create(bar);

    SurfaceConfig dock;
    dock.role = Role::Layer;
    dock.layer = Layer::Top;
    dock.anchor = AnchorBottom | AnchorLeft | AnchorRight;
    dock.width = 0;
    dock.height = (int)std::ceil(dockSurfaceH());
    dock.exclusive = dockExclusive();
    dock.ns = "sphere-dock";
    Surface* ds = dpy_.create(dock);
    if (!dpy_.waitConfigured(bs) || !dpy_.waitConfigured(ds)) return false;
    attach(PBar, bs);
    attach(PDock, ds);
    // the wallpaper takes no input: clicks on the desktop go to the compositor
    ws->setInputRegion({});
    return true;
}

void Shell::attach(Part p, platform::Surface* s) {
    View& v = views_[p];
    v.surf = s;
    v.r = std::make_unique<gfx::Renderer>();
    if (!v.r->init()) {
        fprintf(stderr, "[shell] renderer init failed\n");
        dpy_.quit();
        return;
    }
    v.r->setBlurScale(blur_);
    // the compositor blurs live windows behind the dock and panels (sphere-compositor,
    // KWin...): draw only tint over it instead of a blur of the wallpaper
    const char* see = getenv("SPHERE_SEE_THROUGH");
    v.r->setSeeThrough((p == PDock || p == POverlay) && dpy_.canBlur() && !(see && !strcmp(see, "0")));
    if (!wallpaper_.empty()) v.r->setWallpaperImage(wallpaper_);
    scale_ = s->scale();
    ts_.setScale((float)scale_);   // no-op when unchanged
    v.r->resize(s->width() * scale_, s->height() * scale_, (float)scale_);
    layoutViews();
    s->onRender = [this, p] { renderPart(p); };
    s->onResize = [this, p](int w, int h) {
        View& vv = views_[p];
        int sc = vv.surf->scale();
        if (sc != scale_) {
            scale_ = sc;
            ts_.setScale((float)sc);
        }
        vv.r->resize(w * sc, h * sc, (float)sc);
        if (p == PWall) {
            W_ = (float)w;
            H_ = (float)h;
        }
        layoutViews();
        redrawAll();
    };
    s->onInput = [this, p](const platform::InputEvent& e) { surfaceInput(p, e); };
    if (p == POverlay) s->onClose = [] {};
    else s->onClose = [this] { dpy_.quit(); };
}

void Shell::layoutViews() {
    views_[PWall].rect = {0, 0, W_, H_};
    if (View& b = views_[PBar]; b.surf) b.rect = {0, 0, (float)b.surf->width(), (float)b.surf->height()};
    if (View& d = views_[PDock]; d.surf) d.rect = {0, H_ - d.surf->height(), (float)d.surf->width(), (float)d.surf->height()};
    if (View& o = views_[POverlay]; o.surf) o.rect = {0, 0, (float)o.surf->width(), (float)o.surf->height()};
}

// The dock surface is taller than the dock: magnified icons grow upward and
// the tooltip floats above them. Only the dock itself reserves space.
float Shell::dockSurfaceH() const {
    float t = settings_.num("dock.size");
    return t * (1.6f + 2 * kDockPad + kDockMargin) + 58;
}
int Shell::dockExclusive() const { return (int)std::ceil(settings_.num("dock.size") * (1 + 2 * kDockPad + kDockMargin)); }

bool Shell::overlayNeeded() const {
    return menuOpen_ >= 0 || !dockMenuFor_.empty() || ccOpen_ || ccAppear_ > 0 || lpOpen_ || lpAppear_ > 0 ||
           ncOpen_ || ncAppear_ > 0 || alert_.open || alertAppear_ > 0 || auth_.open || authAppear_ > 0 || mcOpen_ || mcAppear_ > 0 ||
           (now() - noteTime_ >= 0 && now() - noteTime_ <= 4.0f);
}

// Creates / removes the fullscreen overlay layer surface on demand (only
// from tick(), never inside a surface's own callbacks).
void Shell::updateOverlay() {
    if (single_) return;
    View& o = views_[POverlay];
    bool need = overlayNeeded();
    if (need && !o.surf) {
        platform::SurfaceConfig c;
        c.role = platform::Role::Layer;
        c.layer = platform::Layer::Overlay;
        c.anchor = platform::AnchorAll;
        c.exclusive = -1;
        c.width = c.height = 0;
        c.ns = "sphere-popups";
        c.keyboard = lpOpen_ || alert_.open || auth_.open || mcOpen_ ? 1 : 0;   // typing / Esc / Return
        attach(POverlay, dpy_.create(c));
    } else if (need && o.surf) {
        o.surf->setKeyboardInteractivity(lpOpen_ || alert_.open || auth_.open || mcOpen_ ? 1 : 0);
    } else if (!need && o.surf) {
        dpy_.destroy(o.surf);
        o.surf = nullptr;
        o.r.reset();
        o.hits.clear();
    }
}

void Shell::redrawAll() {
    for (int p = single_ ? PWall : PBar; p < PCount; p++)
        if (views_[p].surf) views_[p].surf->requestRedraw();
}

Rect Shell::hitRect(const std::string& id) const {
    for (auto& v : views_)
        for (auto& h : v.hits)
            if (h.id == id) return h.rect;
    return {};
}

std::string Shell::hitAt(float x, float y) const {
    // top-most surface first
    for (int p : {POverlay, PBar, PDock, PWall}) {
        const auto& hits = views_[p].hits;
        for (auto it = hits.rbegin(); it != hits.rend(); ++it)
            if (it->rect.contains(x, y)) return it->id;
    }
    return {};
}

// ================================================================ render
void Shell::renderPart(Part p) {
    View& v = views_[p];
    cur_ = &v;
    float t = now();
    frameDt_ = std::min(0.05f, t - v.lastFrame);
    v.lastFrame = t;
    if (p == PWall && single_ && !script_.empty()) {
        platform::InputEvent ev = script_.front();
        script_.erase(script_.begin());
        onInput(ev);
    }
    animating_ = false;

    gfx::Renderer& r = *v.r;
    r.setScreen(W_, H_);
    r.setOrigin(v.rect.x, v.rect.y);
    layout_->reset();
    v.hits.clear();

    if (single_) {
        r.beginFrame(false);
        r.drawWallpaper();
        if (!wallpaperOnly_) {
            // everything above the wallpaper samples a blur of it
            r.captureBackdrop();
            drawMissionControl();
            drawDock();
            r.setOpacity(1 - easeOut(mcAppear_));   // Mission Control hides the menu bar
            if (mcAppear_ < 1) drawMenuBar();
            r.setOpacity(1);
            drawNotification();
            drawNotificationCenter();
            drawLaunchpad();
            drawMenu();
            drawControlCenter();
            drawTooltip();
            drawAlert();
            drawAuth();
        }
    } else {
        switch (p) {
        case PWall:
            r.beginFrame(false);
            r.drawWallpaper();
            break;
        case PBar:
            r.beginFrame(true);
            drawMenuBar();
            break;
        case PDock:
            // glass needs what is behind: the wallpaper (windows never sit
            // under the dock), blurred, then the surface is cleared again
            r.beginFrame(true);
            if (!r.seeThrough()) {
                r.drawWallpaper();
                r.captureBackdrop();
                r.clear();
            }
            drawDock();
            drawTooltip();
            break;
        case POverlay:
            r.beginFrame(true);
            if (!r.seeThrough()) {
                r.drawWallpaper();
                r.captureBackdrop();
                r.clear();
            }
            drawMissionControl();
            drawNotification();
            drawNotificationCenter();
            drawLaunchpad();
            drawMenu();
            drawControlCenter();
            drawAlert();
            drawAuth();
            break;
        default: break;
        }
    }
    r.endFrame();
    if (p == PDock && !single_) sendDockIconRects();
    if (r.seeThrough()) {
        // blur region = this frame's glass panels (sent with this commit)
        const auto& g = r.glassRects();
        bool same = v.glassSent && g.size() == v.glass.size();
        for (size_t i = 0; same && i < g.size(); i++)
            same = g[i].x == v.glass[i].x && g[i].y == v.glass[i].y && g[i].w == v.glass[i].w && g[i].h == v.glass[i].h;
        if (!same) {
            v.glass = g;
            v.glassSent = true;
            v.surf->setBlurRegion(g);
        }
    }

    // input regions (surface-local)
    if (!single_) {
        if (p == PDock) {
            Rect z = dockRect_;
            float lift = mouseInDock_ ? settings_.num("dock.size") * 0.75f : 0;
            z.y -= lift;
            z.h += lift;
            v.surf->setInputRegion({z.offset(-v.rect.x, -v.rect.y)});
        } else if (p == POverlay) {
            if (menuOpen_ >= 0 || !dockMenuFor_.empty() || ccOpen_ || ncOpen_ || alert_.open || auth_.open)
                v.surf->setInputRegionAll();
            else if (lpOpen_ || mcOpen_) {
                // everything but the Dock, which stays clickable under Launchpad
                Rect d = dockRect_;
                std::vector<Rect> rs = {{0, 0, W_, d.y}, {0, d.y, d.x, H_ - d.y}, {d.x + d.w, d.y, W_ - d.x - d.w, H_ - d.y}};
                if (d.w <= 0) rs = {{0, 0, W_, H_}};
                for (auto& r : rs) r = r.offset(-v.rect.x, -v.rect.y);
                v.surf->setInputRegion(rs);
            } else v.surf->setInputRegion({noteRect_.offset(-v.rect.x, -v.rect.y)});
        }
    }

    std::string h = hitAt(mx_, my_);
    if (h != hover_) {
        hover_ = h;
        redrawAll();
    }
    if (animating_) v.surf->requestRedraw();

    // tests in a real compositor (Weston session): SPHERE_DUMP_DIR=dir saves each part once it has settled
    if (static const char* dump = getenv("SPHERE_DUMP_DIR"); dump && !single_ && !animating_ && t > 3 && !v.dumped) {
        static const char* names[] = {"wall", "bar", "dock", "overlay"};
        v.dumped = r.screenshot(std::string(dump) + "/" + names[p] + ".png");
    }
    if (p == PWall && shotFrames_ >= 0) {
        frameCount_++;
        bool settled = !animating_ && script_.empty();
        if (frameCount_ >= shotFrames_ && (settled || frameCount_ > 600)) {
            bool ok = r.screenshot(shotPath_);
            fprintf(stderr, "[shell] screenshot %s -> %s\n", ok ? "written" : "FAILED", shotPath_.c_str());
            shotFrames_ = -1;
            dpy_.quit();
        } else {
            v.surf->requestRedraw();
        }
    }
}

// ============================================================== menu bar
Client* Shell::activeClient() {
    Client* best = nullptr;
    for (auto& c : clients_)
        if (c.focused && !c.menus.empty() && (!best || c.focusSeq > best->focusSeq)) best = &c;
    return best;
}

std::vector<Menu> Shell::menus() {
    if (menuOpen_ >= 0) return openMenus_;
    if (Client* c = activeClient()) return c->menus;
    if (const platform::ForeignToplevel* t = activeForeign()) {
        std::vector<std::function<void()>> fns;
        return appMenus_.build(dpy_, *t, fns);
    }
    return desktopMenus();
}

// The compositor minimises a window into its Dock icon (genie): tell it where the icons are.
void Shell::sendDockIconRects() {
    platform::Surface* dock = views_[PDock].surf;
    if (!dock) return;
    for (auto it = iconRectsSent_.begin(); it != iconRectsSent_.end();) {   // windows that are gone
        bool alive = std::any_of(dpy_.toplevels().begin(), dpy_.toplevels().end(), [&](auto& t) { return t.id == it->first; });
        it = alive ? std::next(it) : iconRectsSent_.erase(it);
    }
    for (auto& t : dpy_.toplevels()) {
        auto it = dockIcons_.find(t.appId);
        if (it == dockIcons_.end() && t.appId.rfind("org.sphere.", 0) == 0) it = dockIcons_.find(t.appId.substr(11));
        if (it == dockIcons_.end()) continue;
        Rect r = it->second;
        auto sent = iconRectsSent_.find(t.id);
        if (sent != iconRectsSent_.end() && std::fabs(sent->second.x - r.x) < 0.5f && std::fabs(sent->second.y - r.y) < 0.5f &&
            std::fabs(sent->second.w - r.w) < 0.5f)
            continue;
        iconRectsSent_[t.id] = r;
        dpy_.toplevelSetRectangle(t.id, dock, r);
    }
}

// ------------------------------------------------ other apps' windows
static bool isSphereToplevel(const platform::ForeignToplevel& t) { return t.appId.rfind("org.sphere.", 0) == 0; }

const platform::ForeignToplevel* Shell::activeForeign() const {
    if (!foreignActive_) return nullptr;
    for (auto& t : dpy_.toplevels())
        if (t.id == foreignActive_) return &t;
    return nullptr;
}

void Shell::toplevelsChanged() {
    uint32_t act = 0;
    std::string app;
    bool sphereActive = false;
    for (auto& t : dpy_.toplevels())
        if (t.activated) {
            if (isSphereToplevel(t)) sphereActive = true;
            else { act = t.id; app = t.appId; }
        }
    // keep the last app while nothing is active (e.g. the menu bar was clicked)
    if (act || sphereActive || !activeForeign()) {
        if (app != foreignApp_ || act != foreignActive_) {
            if (!app.empty()) appMenus_.probe(app);   // its actions/menus, fresh (enabled states change)
            foreignApp_ = app;
            foreignActive_ = act;
        }
    }
    redrawAll();
}

std::vector<std::string> Shell::foreignApps() const {
    std::vector<std::string> out;
    for (auto& t : dpy_.toplevels())
        if (!isSphereToplevel(t) && !t.appId.empty() && std::find(out.begin(), out.end(), t.appId) == out.end())
            out.push_back(t.appId);
    return out;
}

void Shell::activateForeignApp(const std::string& appId) {
    // macOS: clicking a running app brings its windows forward (minimised ones only if nothing else is open)
    std::vector<platform::ForeignToplevel> wins;
    for (auto& t : dpy_.toplevels())
        if (t.appId == appId) wins.push_back(t);
    if (wins.empty()) return;
    bool anyVisible = std::any_of(wins.begin(), wins.end(), [](auto& t) { return !t.minimized; });
    for (auto& t : wins) {
        if (t.minimized && anyVisible) continue;
        if (t.minimized) dpy_.toplevelSetMinimized(t.id, false);
        dpy_.toplevelActivate(t.id);
    }
}

// macOS 26 menu bar: no background. Over a dark wallpaper the text is white with a soft, diffuse
// halo (a blurred shadow, not an offset copy); over a bright one it turns dark and needs none.
// The halo is drawn as faint copies on two rings around a point 0.5 px down: about a Gaussian blur
// of 1.3 px at ~30 % black where they all overlap.
template <class F> static void softShadow(bool dark, F&& draw) {
    if (dark) return;
    draw(0.f, 0.5f, Color::black(0.10f));
    for (int i = 0; i < 8; i++) {
        float a = i * 0.785398f;
        draw(std::cos(a) * 1.0f, 0.5f + std::sin(a) * 1.0f, Color::black(0.05f));
        draw(std::cos(a + 0.39f) * 2.0f, 0.6f + std::sin(a + 0.39f) * 2.0f, Color::black(0.018f));
    }
}

// How bright the wallpaper is where the menu bar sits (its top ~3 %), decoded small once per change.
void Shell::measureBarBackdrop() {
    barDark_ = false;
    if (wallpaper_.empty()) return;   // the Golden Gate scene: a deep sky up there
    GdkPixbuf* pb = gdk_pixbuf_new_from_file_at_scale(wallpaper_.c_str(), 192, -1, TRUE, nullptr);
    if (!pb) return;
    int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb), n = gdk_pixbuf_get_n_channels(pb);
    int stride = gdk_pixbuf_get_rowstride(pb);
    const guchar* px = gdk_pixbuf_read_pixels(pb);
    int rows = std::max(1, (int)std::lround(h * 0.035));
    double sum = 0;
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < w; x++) {
            const guchar* p = px + (size_t)y * stride + (size_t)x * n;
            sum += (0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]) / 255.0;
        }
    g_object_unref(pb);
    double mean = sum / (rows * (double)w);
    barDark_ = mean > 0.62;
    fprintf(stderr, "[shell] menu bar over %s wallpaper (%.2f): %s text\n", barDark_ ? "a bright" : "a dark", mean,
            barDark_ ? "dark" : "white");
}

void Shell::drawMenuBar() {
    // No bar background (macOS 26 dropped it): text and symbols carry their
    // own soft shadow, which keeps them legible over the sky.

    const bool dark = barDark_;
    const Color ink = dark ? Color::black(0.86f) : Color::white(0.97f);
    const Color openBg = dark ? Color::black(0.13f) : openBg;
    auto& L = *layout_;
    auto label = [&](const std::string& t, Font f, float size, Color c) -> ui::Node& {
        float w = ts_.measure(f, size, t), h = ts_.lineHeight(f, size);
        ui::Node& n = L.box().size(std::ceil(w) + 1, h);
        n.onPaint([this, t, f, size, c, dark](const Rect& rc) {
            softShadow(dark, [&](float dx, float dy, Color sc) { ts_.drawIn(R(), f, size, rc.offset(dx, dy), t, sc, 0); });
            ts_.drawIn(R(), f, size, rc, t, c, 0);
        });
        return n;
    };
    ui::Node& root = L.box().row().size(W_, kMenuBarH).align(YGAlignCenter).pad(10, 0);
    auto ms = menus();
    std::vector<std::string> titles{""};
    for (auto& m : ms) titles.push_back(m.title);
    menuBarRects_.assign(titles.size(), {});
    for (size_t i = 0; i < titles.size(); i++) {
        ui::Node& item = L.box().row().h(20).pad(i == 0 ? 10 : 8, 0).center();
        item.hit("menubar:" + std::to_string(i));
        int idx = (int)i;
        item.onPaint([this, idx, openBg](const Rect& f) {
            menuBarRects_[idx] = f;
            if (menuOpen_ == idx) R().rect(f, 4, openBg);
        });
        if (i == 0) {
            ui::Node& logo = L.box().size(14, 14);
            logo.onPaint([this, ink, dark](const Rect& f) {
                softShadow(dark, [&](float dx, float dy, Color sc) { R().icon(f.offset(dx, dy), 100, sc); });
                R().icon(f, 100, ink);
            });
            item.add(logo);
        } else {
            item.add(label(titles[i], i == 1 ? Bold : Regular, 13, ink));
        }
        root.add(item);
    }
    root.add(L.spacer());

    // status items with the same soft shadow as the text
    auto glyph = [&](const std::string& sym, int fallback, float w, float h, const std::string& id) {
        ui::Node& b = L.box().row().h(20).pad(8, 0).center().hit(id);
        bool open = (id == "status:control" && ccOpen_) || id == dockMenuFor_;
        b.onPaint([this, open, openBg](const Rect& f) { if (open) R().rect(f, 4, openBg); });
        ui::Node& ic = L.box().size(w, h);
        ic.onPaint([this, sym, fallback, ink, dark](const Rect& f) {
            softShadow(dark, [&](float dx, float dy, Color sc) { symbol(f.offset(dx, dy), sym, sc, fallback); });
            symbol(f, sym, ink, fallback);
        });
        b.add(ic);
        root.add(b);
    };
    if (doNotDisturb()) glyph("moon.fill", 123, 13, 13, "status:focus");
    if (sys::bluetooth().present ? sys::bluetooth().powered : settings_.flag("bluetooth")) glyph("mb:bluetooth", 121, 15, 15, "status:bt");
    int bat = sysinfo::batteryPercent();
    if (bat >= 0) {
        bool chg = sysinfo::batteryCharging();
        const char* lv = bat >= 88 ? "100" : bat >= 63 ? "75" : bat >= 38 ? "50" : bat >= 13 ? "25" : "0";
        std::string sym = chg ? "battery.100percent.bolt" : std::string("battery.") + lv + "percent";
        ui::Node& b = L.box().row().h(20).pad(8, 0).center().gap(5).hit("status:battery");
        bool bopen = dockMenuFor_ == "status:battery";
        b.onPaint([this, bopen, openBg](const Rect& f) { if (bopen) R().rect(f, 4, openBg); });
        if (sys::gsBool("org.gnome.desktop.interface", "show-battery-percentage", true))
            b.add(label(std::to_string(bat) + "%", Regular, 12, ink));
        ui::Node& ic = L.box().size(27, 13);
        ic.onPaint([this, sym, ink, dark](const Rect& f) {
            softShadow(dark, [&](float dx, float dy, Color sc) { symbol(f.offset(dx, dy), sym, sc, 102); });
            symbol(f, sym, ink, 102);
        });
        b.add(ic);
        root.add(b);
    }
    const sys::Wifi& wf = sys::wifi();
    bool wifi = wf.present ? wf.enabled : settings_.flag("wifi");
    glyph(!wifi ? "wifi.slash" : wf.present && wf.current.empty() ? "wifi.exclamationmark" : "wifi", 101, 18, 14, "status:wifi");
    if (settings_.flag("menubar.spotlight")) glyph("magnifyingglass", 103, 15, 15, "status:search");
    glyph("switch.2", 104, 18, 14, "status:control");
    ui::Node& clock = L.box().row().h(20).pad(7, 0).center().hit("status:clock");
    clock.onPaint([this, openBg](const Rect& f) { if (ncOpen_) R().rect(f, 4, openBg); });
    clock.add(label(clockText_, Regular, 13, ink));
    root.add(clock);

    L.compute(root, W_, kMenuBarH);
    L.paint(R(), root, &cur_->hits);
}

float Shell::menuWidth(const std::vector<MenuEntry>& entries, float minW) {
    float labelW = 0, keyW = 0, badge = 0, trail = 0;
    bool gutter = false;
    for (auto& e : entries) {
        labelW = std::max(labelW, ts_.measure(e.header ? Semibold : Regular, e.header ? 11.5f : 13, e.label));
        keyW = std::max(keyW, ts_.measure(Regular, 13, e.shortcut));
        gutter |= e.checked;
        if (!e.icon.empty()) badge = 34;
        if (!e.trailing.empty()) trail = 20;
    }
    return std::max(minW, labelW + keyW + (keyW > 0 ? 64 : 40) + (gutter ? 12 : 0) + badge + trail);
}

void Shell::drawPopupMenu(const std::vector<MenuEntry>& entries, float x, float y, const std::string& prefix, float minW) {
    auto& L = *layout_;
    bool gutter = std::any_of(entries.begin(), entries.end(), [](const MenuEntry& e) { return e.checked; });
    float width = menuWidth(entries, minW);
    x = std::clamp(x, 6.f, W_ - width - 6);

    ui::Node& root = L.box().column().w(width).pad(kMenuPad).hit(prefix + "bg");
    for (size_t i = 0; i < entries.size(); i++) {
        const MenuEntry& e = entries[i];
        if (e.separator) {
            ui::Node& s = L.box().h(11);
            s.onPaint([this](const Rect& f) { R().rect({f.x + 10, f.cy() - 0.5f, f.w - 20, 1}, 0, fg(0.12f)); });
            root.add(s);
            continue;
        }
        if (e.header) {
            ui::Node& row = L.box().row().h(22).pad(10.5f, 0).align(YGAlignCenter);
            row.add(L.label(e.label, Semibold, 11.5f, fg(0.50f)).grow().shrink(1));
            if (!e.shortcut.empty()) row.add(L.label(e.shortcut, Regular, 11.5f, fg(0.50f)));
            root.add(row);
            continue;
        }
        std::string id = prefix + std::to_string(i);
        bool hot = !e.disabled && hover_ == id;
        Color ink = e.disabled ? fg(0.30f) : hot ? Color::white() : menuInk();
        ui::Node& row = L.box().row().h(24).pad(gutter ? 4.f : 10.5f, 0).padEdge(YGEdgeRight, 10.5f).align(YGAlignCenter);
        if (!e.disabled) row.hit(id);
        row.onPaint([this, hot](const Rect& f) { if (hot) R().rect(f, kMenuHiR, kMenuAccent); });
        if (!e.icon.empty()) {   // round badge (Wi-Fi list), the row grows to fit it
            row.h(32);
            ui::Node& badge = L.box().size(26, 26).margin(YGEdgeRight, 8);
            badge.onPaint([this, e, hot](const Rect& f) {
                gfx::Renderer& r = R();
                r.rect(f, f.w / 2, e.iconOn ? (hot ? Color::white(0.28f) : kMenuAccent) : hot ? Color::white(0.28f) : fg(0.16f));
                Rect g{f.x + 6, f.y + 7, 14, 12};
                bool onColour = e.iconOn || hot || isDark();
                symbol(g, e.icon, onColour ? Color::white(0.32f) : fg(0.32f), 101);           // whole symbol, dim
                float lit = std::clamp(e.iconLevel, 0.f, 1.f);
                if (lit > 0) {
                    r.pushClip({g.x - 1, g.bottom() - g.h * lit, g.w + 2, g.h * lit + 1});
                    symbol(g, e.icon, onColour ? Color::white() : menuInk(), 101);             // the lit bars
                    r.popClip();
                }
            });
            row.add(badge);
        }
        if (gutter) {
            ui::Node& ck = L.box().size(18, 24);
            if (e.checked)
                ck.onPaint([this, ink](const Rect& f) { symbol({f.x + 3, f.cy() - 5.5f, 11, 11}, "checkmark", ink, 0); });
            row.add(ck);
        }
        row.add(L.label(e.label, Regular, 13, ink).grow().shrink(1));
        if (!e.shortcut.empty())
            row.add(L.label(e.shortcut, Regular, 13, e.disabled || hot ? ink : fg(0.45f)));
        if (!e.trailing.empty()) {
            ui::Node& tr = L.box().size(12, 14).margin(YGEdgeLeft, 8);
            Color tc = hot ? Color::white() : fg(0.50f);
            std::string sym = e.trailing;
            tr.onPaint([this, sym, tc](const Rect& f) { symbol(f.inset(1), sym, tc, 0); });
            row.add(tr);
        }
        root.add(row);
    }
    root.onPaint([this](const Rect& f) {
        R().shadow(f.offset(0, 10), kMenuR, 30, Color::black(isDark() ? 0.40f : 0.2f));
        R().glass(f, kMenuR, menuGlass());
        popoverBorder(R(), f, kMenuR);
    });
    L.compute(root, YGUndefined, YGUndefined, x, y);
    L.paint(R(), root, &cur_->hits);
}

void Shell::drawMenu() {
    if (dockMenuFor_.rfind("status:", 0) == 0) {   // status-item menus hang under the item
        bool fq = dockMenuFor_ == "status:forcequit";
        Rect icon = fq ? (menuBarRects_.empty() ? Rect{} : menuBarRects_[0]) : hitRect(dockMenuFor_);
        if (icon.w <= 0) return;
        float w = menuWidth(dockMenu_, fq ? 260 : 250);
        drawPopupMenu(dockMenu_, fq ? icon.x : icon.x + icon.w - w, kMenuBarH + 2, "dockmenu:", w);
        return;
    }
    if (!dockMenuFor_.empty()) {
        Rect icon = hitRect(dockMenuFor_);
        if (icon.w <= 0) return;
        float h = kMenuPad * 2;
        for (auto& e : dockMenu_) h += e.separator ? 11 : e.header ? 22 : !e.icon.empty() ? 32 : 24;
        float w = 200;
        drawPopupMenu(dockMenu_, icon.cx() - w / 2, icon.y - h - 12, "dockmenu:", w);
        return;
    }
    if (menuOpen_ < 0 || menuOpen_ >= (int)menuBarRects_.size()) return;
    const auto& items = menuOpen_ == 0 ? sphereMenu() : openMenus_[menuOpen_ - 1].items;
    drawPopupMenu(items, menuBarRects_[menuOpen_].x, kMenuBarH + 2, "menuitem:", 230);
}

void Shell::menuAction(int menu, const MenuEntry& e) {
    if (menu > 0 && menuClientFd_ == -2) {
        if (e.action > 0 && e.action <= (int)foreignFns_.size()) {
            auto fn = foreignFns_[e.action - 1];
            if (fn) fn();
        }
        return;
    }
    if (menu > 0 && menuClientFd_ >= 0) {
        for (auto& c : clients_)
            if (c.fd == menuClientFd_) c.conn->send({"action", std::to_string(e.action)});
        return;
    }
    shellAction(e.action);
}

// ================================================================== dock
void Shell::drawDock() {
    auto& L = *layout_;
    const float tile = settings_.num("dock.size");
    // Golden Gate / Tahoe dock metrics, all relative to the tile size
    // even padding on all sides; corners concentric with the icons' (icon radius 0.225 + padding)
    const float padTop = kDockPad * tile, padBot = kDockPad * tile, padX = kDockPad * tile;
    const float slot = 1.10f * tile, sepW = 0.50f * tile;
    const float radius = (0.225f + kDockPad) * tile, margin = kDockMargin * tile;
    const float large = 1.6f;          // magnified size / tile
    const float reach = 3.5f;          // slots affected on each side (cos² falloff)
    const bool magnify = settings_.flag("dock.magnify"), indicators = settings_.flag("dock.indicators");

    // ---- slots, in macOS order: pinned | running but not pinned | Downloads, Trash
    struct Slot { std::string id; int kind; int pin = -1; std::string app; };
    enum { KPin, KRun, KSep, KDownloads, KTrash, KForeign };
    std::vector<Slot> slots;
    for (int i = 0; i < (int)dock_.size(); i++) slots.push_back({"dock:" + std::to_string(i), KPin, i});
    bool sepRun = false;
    for (auto& c : clients_) {
        if (c.appId.empty()) continue;
        bool listed = std::any_of(dock_.begin(), dock_.end(), [&](auto& d) { return d.appId == c.appId; }) ||
                      std::any_of(slots.begin(), slots.end(), [&](auto& s) { return s.kind == KRun && s.app == c.appId; });
        if (listed) continue;
        if (!sepRun) { slots.push_back({"dock:sep0", KSep}); sepRun = true; }
        slots.push_back({"dock:run:" + c.appId, KRun, -1, c.appId});
    }
    for (const std::string& app : foreignApps()) {   // other apps with windows (compositors that tell us)
        if (!sepRun) { slots.push_back({"dock:sep0", KSep}); sepRun = true; }
        slots.push_back({"dock:fapp:" + app, KForeign, -1, app});
    }
    slots.push_back({"dock:sep1", KSep});
    slots.push_back({"dock:downloads", KDownloads});
    slots.push_back({"dock:trash", KTrash});

    // ---- magnification against the un-magnified layout
    float total = padX * 2;
    std::vector<float> c0;
    for (auto& sl : slots) {
        float wd = sl.kind == KSep ? sepW : slot;
        c0.push_back(total - padX * 2 + wd / 2);
        total += wd;
    }
    float left0 = (W_ - total) / 2 + padX;
    float kAnim = 1 - std::exp(-frameDt_ * 18);
    std::vector<float> scale(slots.size(), 1.f);
    for (size_t i = 0; i < slots.size(); i++) {
        if (slots[i].kind == KSep) continue;
        float target = 1;
        if (magnify && mouseInDock_ && dockMenuFor_.empty()) {
            float d = std::fabs(dockHoverX_ - (left0 + c0[i])) / slot;
            if (d < reach) {
                float k = std::cos(d / reach * 1.5707963f);
                target = 1 + (large - 1) * k * k;
            }
        }
        DockAnim& an = dockAnim_[slots[i].id];
        an.scale += (target - an.scale) * kAnim;
        if (std::fabs(target - an.scale) > 0.002f) animating_ = true;
        else an.scale = target;
        if (an.bounce >= 0) {
            an.bounce += frameDt_;
            if (an.bounce > 1.0f) an.bounce = -1;
            animating_ = true;
        }
        scale[i] = an.scale;
    }

    dockLabels_.clear();
    ui::Node& screen = L.box().column().size(W_, H_).justify(YGJustifyFlexEnd).align(YGAlignCenter).padEdge(YGEdgeBottom, margin);
    ui::Node& bar = L.box().row().h(tile + padTop + padBot).padEdge(YGEdgeTop, padTop).padEdge(YGEdgeBottom, padBot)
                        .padEdge(YGEdgeLeft, padX).padEdge(YGEdgeRight, padX).align(YGAlignFlexEnd);
    bar.onPaint([this, radius](const Rect& f) {
        dockRect_ = f;
        R().shadow(f.offset(0, 10), radius, 30, Color::black(isDark() ? 0.30f : 0.18f));
        GlassStyle g = liquidGlass();
        if (isDark()) {
            g.tint = Color{0.11f, 0.11f, 0.12f, 1};   // dark-mode dock glass
            g.tintAmount = 0.30f;
        } else {
            g.tint = Color::white();                  // light: clear, slightly milky
            g.tintAmount = 0.28f;
        }
        R().glass(f, radius, g);
    });

    for (size_t i = 0; i < slots.size(); i++) {
        const Slot sl = slots[i];
        if (sl.kind == KSep) {
            ui::Node& sep = L.box().size(sepW, tile).alignSelf(YGAlignCenter);
            sep.onPaint([this, tile](const Rect& f) {
                R().rect({f.cx() - 0.5f, f.cy() - tile * 0.40f, 1, tile * 0.80f}, 0, fg(0.28f));
            });
            bar.add(sep);
            continue;
        }
        float s = tile * scale[i];
        float gap = slot - tile;
        ui::Node& cell = L.box().size(s + gap * scale[i], s).center();
        ui::Node& icon = L.box().size(s, s).hit(sl.id);
        bool running = false;
        std::string label;
        switch (sl.kind) {
        case KPin:
            label = dock_[sl.pin].name;
            running = !dock_[sl.pin].appId.empty() && !clientsOf(dock_[sl.pin].appId).empty();
            break;
        case KRun: {
            auto cs = clientsOf(sl.app);
            label = cs.empty() ? sl.app : cs[0]->name;
            running = true;
            break;
        }
        case KForeign: label = appMenus_.info(sl.app).name; running = true; break;
        case KDownloads: label = "Downloads"; break;
        case KTrash: label = "Trash"; break;
        }
        dockLabels_[sl.id] = label;
        icon.onPaint([this, sl, running, padBot, indicators](const Rect& f0) {
            gfx::Renderer& r = R();
            Rect f = f0;
            {   // genie target for this app's windows (surface-local)
                std::string app = sl.kind == KPin ? std::string(dock_[sl.pin].appId) : sl.kind == KRun || sl.kind == KForeign ? sl.app : "";
                if (!app.empty()) dockIcons_[app] = Rect{f0.x - r.originX(), f0.y - r.originY(), f0.w, f0.h};
            }
            auto an = dockAnim_.find(sl.id);
            if (an != dockAnim_.end() && an->second.bounce >= 0) {
                float t = an->second.bounce;
                f.y -= std::fabs(std::sin(t * 3.14159f * 2.5f)) * 20 * (1 - t);
            }
            bool pressed = dockMenuFor_ == sl.id;
            switch (sl.kind) {
            case KPin: {
                const DockItem& it = dock_[sl.pin];
                if (!strcmp(it.name, "Calendar")) {
                    // drawn live so it shows today's date (the theme PNG has a fixed one)
                    float m = f.w * 0.06f, b = f.w - 2 * m;
                    Rect body{f.x + m, f.y + m, b, b};
                    r.shadow(body.offset(0, b * 0.02f), b * 0.225f, b * 0.05f, Color::black(0.30f));
                    r.rectGradient(body, b * 0.225f, Color::white(), Color{0.95f, 0.95f, 0.96f, 1});
                    time_t tt = time(nullptr);
                    tm lt{};
                    localtime_r(&tt, &lt);
                    char day[8], num[8];
                    strftime(day, sizeof day, "%a", &lt);
                    for (char* c = day; *c; c++) *c = (char)toupper(*c);
                    snprintf(num, sizeof num, "%d", lt.tm_mday);
                    ts_.drawIn(r, Semibold, b * 0.17f, {body.x, body.y + b * 0.08f, b, b * 0.22f}, day, Color{0.96f, 0.23f, 0.21f, 1}, 1);
                    ts_.drawIn(r, Regular, b * 0.56f, {body.x, body.y + b * 0.26f, b, b * 0.66f}, num, Color{0.16f, 0.16f, 0.17f, 1}, 1);
                } else {
                    if (!themeIcon(it.file))
                        r.shadow(f.inset(f.w * 0.1f).offset(0, f.h * 0.05f), f.w * 0.2f, f.w * 0.10f, Color::black(0.30f));
                    appIcon(f, it.icon, it.file);
                }
                break;
            }
            case KRun: {
                const AppDesc* d = findApp(sl.app);
                appIcon(f, d ? d->procIcon : 8, d ? d->iconFile : "");
                break;
            }
            case KForeign: {
                std::string ic = appMenus_.info(sl.app).icon;
                if (!ic.empty() && ic[0] == '/' && !themeIcon(ic))
                    r.shadow(f.inset(f.w * 0.1f).offset(0, f.h * 0.05f), f.w * 0.2f, f.w * 0.10f, Color::black(0.25f));
                appIcon(f, 8, ic);
                break;
            }
            case KDownloads:
                if (gfx::Texture t = themeIcon("folder downloads")) r.image(f.inset(-f.w * 0.06f), t.id, 0);
                else {
                    symbol(f.inset(f.w * 0.06f), "folder.fill", Color::rgb(100, 178, 255), 105);
                    symbol(f.inset(f.w * 0.34f).offset(0, f.h * 0.06f), "arrow.down.circle.fill", Color::white(0.9f), 114);
                }
                break;
            case KTrash:
                if (gfx::Texture t = themeIcon(trashFull_ ? "trashfull@2x" : "trashempty@2x")) r.image(f.inset(-f.w * 0.06f), t.id, 0);
                else symbol(f.inset(f.w * 0.12f), "trash", Color::white(0.85f), 10);
                break;
            }
            if (pressed) r.rect(f.inset(f.w * 0.06f), f.w * 0.2f, Color::black(0.35f));
            if (running && indicators)
                r.rect({f0.cx() - 2, dockRect_.bottom() - padBot * 0.5f - 2, 4, 4}, 2, fg(0.85f));
        });
        cell.add(icon);
        bar.add(cell);
    }
    screen.add(bar);
    L.compute(screen, W_, H_);
    L.paint(R(), screen, &cur_->hits);
}

void Shell::drawTooltip() {
    if (hover_.rfind("dock:", 0) != 0 || menuOpen_ >= 0 || !dockMenuFor_.empty()) return;
    auto lb = dockLabels_.find(hover_);
    if (lb == dockLabels_.end()) return;
    Rect icon = hitRect(hover_);
    if (icon.w <= 0) return;
    const std::string& name = lb->second;
    float tw = ts_.measure(Medium, 13, name);
    Rect tip{icon.cx() - tw / 2 - 12, icon.y - 40, tw + 24, 26};
    // Tahoe dock tooltip: a capsule
    R().shadow(tip.offset(0, 4), tip.h / 2, 12, Color::black(isDark() ? 0.35f : 0.18f));
    R().glass(tip, tip.h / 2, menuGlass());
    popoverBorder(R(), tip, tip.h / 2);
    ts_.drawIn(R(), Medium, 13, tip, name, menuInk(), 1);
}

// ------------------------------------------------------------ dock: apps
std::vector<Client*> Shell::clientsOf(const std::string& appId) {
    std::vector<Client*> out;
    for (auto& c : clients_)
        if (c.appId == appId) out.push_back(&c);
    std::sort(out.begin(), out.end(), [](Client* a, Client* b) { return a->focusSeq > b->focusSeq; });
    return out;
}

void Shell::startApp(const std::string& appId, const std::string& arg, const std::string& bounceId) {
    if (!bounceId.empty()) dockAnim_[bounceId].bounce = 0;
    else
        for (size_t i = 0; i < dock_.size(); i++)
            if (dock_[i].appId == appId && clientsOf(appId).empty()) dockAnim_["dock:" + std::to_string(i)].bounce = 0;
    std::vector<std::string> args;
    if (!arg.empty()) args.push_back(arg);
    platform::Surface* from = views_[single_ ? PWall : PDock].surf;
    dpy_.activationToken(from, "org.sphere." + appId, [appId, args](std::string token) {
        sphere::launch(appId, args, token);
    });
    redrawAll();
}

void Shell::activateApp(const std::string& appId) {
    auto cs = clientsOf(appId);
    if (cs.empty()) return;
    int fd = cs[0]->fd;
    platform::Surface* from = views_[single_ ? PWall : PDock].surf;
    dpy_.activationToken(from, "org.sphere." + appId, [this, fd](std::string token) {
        for (auto& c : clients_)
            if (c.fd == fd) c.conn->send({"activate", token});
    });
}

void Shell::dockClick(const std::string& h) {
    std::string home = sysinfo::homeDir();
    if (h != "dock:1") closeLaunchpad();
    if (h == "dock:downloads") { startApp("files", "downloads"); return; }
    if (h == "dock:trash") { startApp("files", "trash"); return; }
    if (h.rfind("dock:run:", 0) == 0) { activateApp(h.substr(9)); return; }
    if (h.rfind("dock:fapp:", 0) == 0) { activateForeignApp(h.substr(10)); return; }
    if (h.size() > 5 && isdigit((unsigned char)h[5])) {
        const DockItem& it = dock_[std::stoi(h.substr(5))];
        if (std::string(it.file) == "Launchpad") {
            if (lpOpen_) closeLaunchpad();
            else openLaunchpad();
            return;
        }
        closeLaunchpad();
        if (it.appId.empty()) {
            dockAnim_[h].bounce = 0;
            notify(it.name, std::string(it.name) + " isn't part of SphereOS yet.", it.icon, it.file);
        } else if (!clientsOf(it.appId).empty()) {
            activateApp(it.appId);
        } else {
            startApp(it.appId, "", h);
        }
    }
}

void Shell::openDockMenu(const std::string& h) {
    dockMenu_.clear();
    dockMenuFns_.clear();
    auto add = [&](const std::string& label, std::function<void()> fn, bool disabled = false) {
        dockMenu_.push_back({label, "", fn ? 1 : 0, false, disabled || !fn});
        dockMenuFns_.push_back(std::move(fn));
    };
    auto sep = [&] { dockMenu_.push_back(separator()); dockMenuFns_.push_back(nullptr); };

    std::string appId;
    if (h.size() > 5 && isdigit((unsigned char)h[5])) appId = dock_[std::stoi(h.substr(5))].appId;
    else if (h.rfind("dock:run:", 0) == 0) appId = h.substr(9);

    if (!appId.empty()) {
        auto cs = clientsOf(appId);
        for (Client* c : cs) {
            int fd = c->fd;
            add(c->title.empty() ? c->name : c->title, [this, fd, appId] {
                platform::Surface* from = views_[single_ ? PWall : PDock].surf;
                dpy_.activationToken(from, "org.sphere." + appId, [this, fd](std::string token) {
                    for (auto& x : clients_)
                        if (x.fd == fd) x.conn->send({"activate", token});
                });
            });
        }
        if (!cs.empty()) sep();
        add(cs.empty() ? "Open" : "New Window", [this, appId] { startApp(appId); });
        if (!cs.empty()) {
            add("Hide", [this, appId] { for (Client* c : clientsOf(appId)) c->conn->send({"hide"}); });
            add("Quit", [this, appId] { for (Client* c : clientsOf(appId)) c->conn->send({"quit"}); });
        }
    } else if (h.rfind("dock:fapp:", 0) == 0) {
        std::string app = h.substr(10);
        std::vector<platform::ForeignToplevel> wins;
        for (auto& t : dpy_.toplevels())
            if (t.appId == app) wins.push_back(t);
        for (auto& t : wins) {
            uint32_t id = t.id;
            add(t.title.empty() ? appMenus_.info(app).name : t.title, [this, id] {
                dpy_.toplevelSetMinimized(id, false);
                dpy_.toplevelActivate(id);
            });
        }
        if (!wins.empty()) sep();
        add("Hide", [this, app] {
            for (auto& t : dpy_.toplevels())
                if (t.appId == app) dpy_.toplevelSetMinimized(t.id, true);
        });
        add("Quit", [this, app] {
            std::vector<uint32_t> ids;
            for (auto& t : dpy_.toplevels())
                if (t.appId == app) ids.push_back(t.id);
            for (uint32_t id : ids) dpy_.toplevelClose(id);
        });
    } else if (h == "dock:downloads") {
        add("Open in Files", [this] { startApp("files", "downloads"); });
    } else if (h == "dock:trash") {
        add("Open", [this] { startApp("files", "trash"); });
        sep();
        add("Empty Trash", trashFull_ ? std::function<void()>([this] { shellAction(SEmptyTrash); }) : nullptr, !trashFull_);
    } else if (h.size() > 5 && isdigit((unsigned char)h[5])) {
        add("Open", [this, h] { dockClick(h); });
    }
    dockMenuFor_ = dockMenu_.empty() ? "" : h;
}

// ======================================================== control center
void Shell::drawControlCenter() {
    float target = ccOpen_ ? 1.f : 0.f;
    if (ccAppear_ != target) {
        float step = frameDt_ * 7;
        ccAppear_ = target > ccAppear_ ? std::min(target, ccAppear_ + step) : std::max(target, ccAppear_ - step);
        animating_ = true;
    }
    if (ccAppear_ <= 0) return;
    auto& L = *layout_;
    float e = easeOut(ccAppear_);
    const float CW = 324, pad = 12, gap = 10;
    float x = W_ - CW - 8, y = kMenuBarH + 4 - (1 - e) * 10;
    R().setOpacity(e);

    ui::Node& root = L.box().column().w(CW).pad(pad).gap(gap).hit("cc");
    root.onPaint([this](const Rect& f) {
        R().shadow(f.offset(0, 12), 28, 32, Color::black(isDark() ? 0.40f : 0.2f));
        R().glass(f, 28, menuGlass());
        popoverBorder(R(), f, 28);
    });
    auto card = [this](ui::Node& n) -> ui::Node& {
        // Tahoe modules: glass pills, concentric with the panel (28 - 12 = 16 + rim),
        // a specular rim brightest at the top-left
        n.onPaint([this](const Rect& f) {
            R().rect(f, 18, Color::white(isDark() ? 0.075f : 0.42f));
            const float inner[4] = {0.30f, 0.07f, 0.05f, 0.20f};
            const float innerLight[4] = {0.95f, 0.5f, 0.35f, 0.8f};
            R().rimGradient(f, 18, 1, Color::white(), isDark() ? inner : innerLight, 0.25f, 0.75f, true);
        });
        return n;
    };
    auto toggle = [&](int icon, const std::string& sym, bool on, const std::string& id, float d) -> ui::Node& {
        ui::Node& b = L.box().size(d, d).hit(id);
        b.onPaint([this, icon, sym, on, d](const Rect& f) {
            R().rect(f, d / 2, on ? kMenuAccent : fg(0.14f));
            symbol(f.inset(d * 0.275f), sym, on ? Color::white() : fg(0.85f), icon);
        });
        return b;
    };
    auto rowItem = [&](int icon, const std::string& sym, bool on, const std::string& id, const std::string& title, const std::string& sub) -> ui::Node& {
        ui::Node& row = L.box().row().align(YGAlignCenter).gap(9);
        row.add(toggle(icon, sym, on, id, 30));
        ui::Node& col = L.box().column().shrink(1);
        col.add(L.label(title, Semibold, 12.5f, menuInk()));
        col.add(L.label(sub, Regular, 11.5f, kInk2));
        row.add(col);
        return row;
    };
    const sys::Wifi& wf = sys::wifi();
    const sys::Bluetooth& bth = sys::bluetooth();
    bool wifi = wf.present ? wf.enabled : settings_.flag("wifi"), bt = bth.present ? bth.powered : settings_.flag("bluetooth"),
         nearby = settings_.flag("nearby"), focus = doNotDisturb();
    std::string wifiSub = !wifi ? "Off" : !wf.present ? "On" : wf.current.empty() ? "Not Connected" : wf.current;

    ui::Node& top = L.box().row().gap(gap);
    ui::Node& net = card(L.box().column().w((CW - pad * 2 - gap) / 2).pad(11).gap(11));
    net.add(rowItem(101, wifi ? "wifi" : "wifi.slash", wifi, "cc:wifi", "Wi-Fi", wifiSub));
    net.add(rowItem(121, "mb:bluetooth", bt, "cc:bluetooth", "Bluetooth", bt ? "On" : "Off"));
    net.add(rowItem(122, "dot.radiowaves.left.and.right", nearby, "cc:nearby", "Nearby", nearby ? "Everyone" : "Contacts Only"));
    top.add(net);
    ui::Node& right = L.box().column().grow(1).gap(gap);
    ui::Node& fc = card(L.box().row().grow(1).pad(11, 0).align(YGAlignCenter).gap(9));
    fc.add(toggle(123, "moon.fill", focus, "cc:focus", 30));
    fc.add(L.label("Focus", Semibold, 12.5f, menuInk()));
    right.add(fc);
    ui::Node& small = L.box().row().grow(1).gap(gap);
    for (int k = 0; k < 2; k++) {
        ui::Node& t = card(L.box().column().grow(1).center().gap(4).pad(6));
        if (k == 1) t.hit("cc:dark");
        ui::Node& ic = L.box().size(20, 16);
        int icon = k == 0 ? 112 : 134;
        std::string sym = k == 0 ? "rectangle.on.rectangle" : "circle.lefthalf.filled";
        ic.onPaint([this, icon, sym](const Rect& f) { symbol(f, sym, menuInk(), icon); });
        t.add(ic);
        t.add(L.label(k == 0 ? "Mirroring" : "Dark Mode", Medium, 10.5f, menuInk()));
        small.add(t);
    }
    right.add(small);
    top.add(right);
    root.add(top);

    auto slider = [&](int idx, const std::string& title, int iconL, float value) {
        ui::Node& c = card(L.box().column().pad(11).gap(8));
        c.add(L.label(title, Semibold, 12.5f, menuInk()));
        ui::Node& track = L.box().h(24).hit("cc:slider:" + std::to_string(idx));
        track.onPaint([this, idx, iconL, value](const Rect& f) {
            ccSlider_[idx] = f;
            R().rect(f, 12, fg(0.12f));
            float fw = std::max(f.h, f.w * value);
            R().rect({f.x, f.y, fw, f.h}, 12, Color::white(0.92f));
            if (!isDark()) R().rectBorder({f.x, f.y, fw, f.h}, 12, Color::black(0), 0.75f, Color::black(0.10f));   // white on a light card
            std::string sym = iconL == 124 ? "sun.max.fill"
                            : value <= 0.01f ? "speaker.slash.fill" : value < 0.34f ? "speaker.wave.1.fill"
                            : value < 0.67f ? "speaker.wave.2.fill" : "speaker.wave.3.fill";
            symbol({f.x + 6, f.cy() - 6.5f, iconL == 124 ? 13.f : 16.f, 13}, sym, Color::black(0.55f), iconL);
        });
        c.add(track);
        root.add(c);
    };
    slider(0, "Display", 124, sys::hasBacklight() ? sys::brightness() : settings_.num("display.brightness"));
    slider(1, "Sound", 125, sys::audio().ok ? (sys::audio().muted ? 0.f : std::min(1.f, sys::audio().volume)) : settings_.num("sound.volume"));

    ui::Node& np = card(L.box().row().pad(11).gap(11).align(YGAlignCenter));
    ui::Node& art = L.box().size(40, 40);
    art.onPaint([this](const Rect& f) { appIcon(f, 3, "Music"); });
    np.add(art);
    ui::Node& npc = L.box().column().grow(1);
    npc.add(L.label("Not Playing", Semibold, 12.5f, menuInk()));
    npc.add(L.label("Music", Regular, 11.5f, kInk2));
    np.add(npc);
    ui::Node& play = L.box().size(14, 16).hit("cc:play");
    play.onPaint([this](const Rect& f) { symbol(f, "play.fill", menuInk(), 126); });
    np.add(play);
    root.add(np);

    L.compute(root, YGUndefined, YGUndefined, x, y);
    L.paint(R(), root, &cur_->hits);
    R().setOpacity(1);
}

void Shell::setSlider(int idx, float x) {
    if (idx < 0 || idx > 1) return;
    Rect t = ccSlider_[idx];
    if (t.w <= 0) return;
    float v = std::clamp((x - t.x) / t.w, 0.f, 1.f);
    // the real backlight and sound server; settings.conf only without them
    if (idx == 0 && sys::hasBacklight()) sys::setBrightness(v);
    else if (idx == 1 && sys::audio().ok) sys::setVolume(v);
    else settings_.set(idx == 0 ? "display.brightness" : "sound.volume", v);
    redrawAll();
}

// ======================================================== notifications
void Shell::notify(const std::string& title, const std::string& body, int icon, const std::string& file) {
    history_.push_back({title, body, file, icon, time(nullptr)});   // Notification Center keeps them
    if (history_.size() > 30) history_.erase(history_.begin());
    if (doNotDisturb()) return;
    noteTitle_ = title;
    noteBody_ = body;
    noteIcon_ = icon;
    noteFile_ = file;
    noteTime_ = now();
    redrawAll();
}

void Shell::drawNotification() {
    float t = now() - noteTime_;
    const float life = 4.0f;
    noteRect_ = {};
    if (t < 0 || t > life) return;
    animating_ = true;
    float e = t < 0.4f ? easeOut(t / 0.4f) : t > life - 0.4f ? easeOut((life - t) / 0.4f) : 1.f;
    Rect f{W_ - 356 - 12 + (1 - e) * 380, kMenuBarH + 8 + (ccOpen_ ? 420 : 0), 356, 68};
    noteRect_ = f;
    R().shadow(f.offset(0, 10), 18, 28, Color::black(isDark() ? 0.35f : 0.18f));
    R().glass(f, 18, menuGlass());
    popoverBorder(R(), f, 18);
    if (noteIcon_ == 106 || noteIcon_ == 105)
        symbol({f.x + 14, f.y + 16, 36, 36}, noteIcon_ == 105 ? "folder.fill" : "text.document",
               noteIcon_ == 105 ? Color::rgb(100, 178, 255) : menuInk(), noteIcon_);
    else appIcon({f.x + 12, f.y + 14, 40, 40}, noteIcon_, noteFile_);
    ts_.draw(R(), Semibold, 13.5f, f.x + 62, f.y + 15, noteTitle_, menuInk());
    ts_.draw(R(), Regular, 12.5f, f.x + 62, f.y + 35, ts_.ellipsize(Regular, 12.5f, noteBody_, f.w - 74), fg(0.62f));
    cur_->hits.push_back({"note", f});
}

// ================================================================== ipc
void Shell::acceptClients() {
    int fd;
    while ((fd = server_.accept()) >= 0) {
        Client c;
        c.fd = fd;
        c.conn = std::make_unique<IpcConn>(fd);
        clients_.push_back(std::move(c));
        dpy_.watch(fd, [this, fd] {
            bool alive = true;
            for (auto& c : clients_)
                if (c.fd == fd) {
                    alive = c.conn->read([this, fd](const Msg& m) {
                        for (auto& x : clients_)
                            if (x.fd == fd) { clientMessage(x, m); break; }
                    });
                    break;
                }
            if (!alive) dropClient(fd);
        });
    }
}

void Shell::dropClient(int fd) {
    dpy_.unwatch(fd);
    for (auto& c : clients_)
        if (c.fd == fd && !c.snapPath.empty()) {
            for (auto& v : views_)
                if (v.r) v.r->dropImage(c.snapPath);
            unlink(c.snapPath.c_str());
        }
    clients_.erase(std::remove_if(clients_.begin(), clients_.end(), [&](auto& c) { return c.fd == fd; }), clients_.end());
    if (menuClientFd_ == fd && menuOpen_ > 0) menuOpen_ = -1;
    if (auth_.open && auth_.ownerFd == fd) {   // sudo gave up waiting
        auth_.cancel = nullptr;
        closeAuth();
    }
    redrawAll();
}

void Shell::clientMessage(Client& c, const Msg& m) {
    if (m.empty()) return;
    const std::string& v = m[0];
    if (v == "hello" && m.size() >= 4) {
        c.appId = m[1];
        c.name = m[2];
        c.pid = atoi(m[3].c_str());
    } else if (v == "askpass") {   // sphere-shell --askpass (sudo -A, ssh): ask, reply with the password
        askpass(c, m.size() >= 2 ? m[1] : "");
    } else if (v == "focus" && m.size() >= 2) {
        c.focused = m[1] == "1";
        if (c.focused) {
            c.focusSeq = ++focusSeq_;
            for (auto& o : clients_)
                if (&o != &c) o.focused = false;
        }
    } else if (v == "title" && m.size() >= 2) {
        c.title = m[1];
    } else if (v == "menus") {
        c.menus = decodeMenus(m, 1);
    } else if (v == "notify" && m.size() >= 4) {
        const AppDesc* d = findApp(c.appId);
        notify(m[1], m[2], d ? d->procIcon : 8, m[3]);
    } else if (v == "open" && m.size() >= 2) {
        startApp(m[1], m.size() >= 3 ? m[2] : "");
    } else if (v == "settings") {
        settingsChanged(&c);
    } else if (v == "snapshot") {
        snapshotReady(c, m);
    } else if (v == "mission-control") {   // sphere-shell --send mission-control (a keyboard shortcut)
        if (mcOpen_) closeMissionControl();
        else openMissionControl();
    } else if (v == "launchpad") {
        if (lpOpen_) closeLaunchpad();
        else openLaunchpad();
    } else if (v == "menu-item" && m.size() >= 3) {   // tests / scripting: sphere-shell --send menu-item View "Always on top"
        if (const platform::ForeignToplevel* t = activeForeign()) {
            std::vector<std::function<void()>> fns;
            for (auto& menu : appMenus_.build(dpy_, *t, fns))
                if (menu.title == m[1])
                    for (auto& e : menu.items)
                        if (e.label == m[2] && e.action > 0 && e.action <= (int)fns.size()) {
                            fprintf(stderr, "[shell] menu-item: %s > %s\n", m[1].c_str(), m[2].c_str());
                            fns[e.action - 1]();
                        }
        }
    } else if (v == "volume-up" || v == "volume-down" || v == "volume-mute") {   // media keys (labwc keybinds)
        sys::refreshStatus();
        if (v == "volume-mute") sys::setMuted(!sys::audio().muted);
        else {
            if (sys::audio().muted) sys::setMuted(false);
            sys::setVolume(std::clamp(sys::audio().volume + (v == "volume-up" ? 0.0625f : -0.0625f), 0.f, 1.f));
        }
    } else if (v == "brightness-up" || v == "brightness-down") {
        float b = sys::brightness();
        if (b >= 0) sys::setBrightness(std::clamp(b + (v == "brightness-up" ? 0.0625f : -0.0625f), 0.02f, 1.f));
    }
    redrawAll();
}

void Shell::settingsChanged(Client* from) {
    float oldTile = settings_.num("dock.size");
    settings_.load();
    for (auto& c : clients_)
        if (&c != from) c.conn->send({"settings"});
    if (settings_.num("dock.size") != oldTile && !single_ && views_[PDock].surf) {
        views_[PDock].surf->setExclusiveZone(dockExclusive());
        views_[PDock].surf->setLayerSize(0, (int)std::ceil(dockSurfaceH()));
    }
    redrawAll();
}

// ================================================================ input
void Shell::surfaceInput(Part p, platform::InputEvent e) {
    if (e.type == platform::EventType::Leave) {
        if (p == pointerPart_) {
            mx_ = my_ = -1;
            mouseInDock_ = false;
            hover_.clear();
            redrawAll();
        }
        return;
    }
    pointerPart_ = p;
    if (e.type != platform::EventType::Key) {
        e.x += views_[p].rect.x;
        e.y += views_[p].rect.y;
    }
    onInput(e);
}

void Shell::onInput(const platform::InputEvent& e) {
    using platform::EventType;
    switch (e.type) {
    case EventType::Leave:
        mx_ = my_ = -1;
        mouseInDock_ = false;
        hover_.clear();
        break;

    case EventType::Motion: {
        mx_ = e.x;
        my_ = e.y;
        if (ccDrag_ >= 0) {
            setSlider(ccDrag_, mx_);
            break;
        }
        Rect zone = dockRect_;
        float lift = mouseInDock_ ? 40.f : 0.f;
        zone.y -= lift;
        zone.h += lift;
        bool inDock = zone.contains(mx_, my_) && menuOpen_ < 0 && dockMenuFor_.empty();
        if (inDock != mouseInDock_ || inDock) {
            mouseInDock_ = inDock;
            dockHoverX_ = mx_;
        }
        std::string h = hitAt(mx_, my_);
        if (menuOpen_ >= 0 && h.rfind("menubar:", 0) == 0) menuOpen_ = std::stoi(h.substr(8));
        hover_ = h;
        break;
    }

    case EventType::Button: {
        if (e.button == BTN_RIGHT && e.pressed) {
            std::string h = hitAt(e.x, e.y);
            menuOpen_ = -1;
            ccOpen_ = false;
            if (alert_.open || mcOpen_) break;
            ncOpen_ = false;
            if (lpOpen_ && h.rfind("dock:", 0) != 0) break;
            if (h.rfind("dock:", 0) == 0) openDockMenu(h);
            else dockMenuFor_.clear();
            break;
        }
        if (e.button != BTN_LEFT) break;
        if (!e.pressed) {
            if (ccDrag_ >= 0) {
                settings_.save();
                settingsChanged(nullptr);
            }
            ccDrag_ = -1;
            break;
        }
        std::string h = hitAt(e.x, e.y);
        float t = now();
        lastClickId_ = h;
        lastClickTime_ = t;

        if (auth_.open) {   // modal
            authClick(h);
            break;
        }
        if (alert_.open) {   // modal
            alertClick(h);
            break;
        }
        if (!dockMenuFor_.empty()) {
            if (h.rfind("dockmenu:", 0) == 0 && h != "dockmenu:bg") {
                size_t i = std::stoul(h.substr(9));
                auto fn = i < dockMenuFns_.size() ? dockMenuFns_[i] : nullptr;
                dockMenuFor_.clear();
                if (fn) fn();
            } else if (h != "dockmenu:bg") {
                // another status item switches menus, as on macOS
                bool other = h.rfind("status:", 0) == 0 && h != dockMenuFor_;
                dockMenuFor_.clear();
                if (other) statusClick(h);
            }
            break;
        }
        if (mcOpen_) {
            missionClick(h);
            break;
        }
        if (ncOpen_ && h.rfind("nc:", 0) != 0) {
            ncOpen_ = false;
            if (h.rfind("status:", 0) == 0 && h != "status:clock") statusClick(h);
            break;
        }
        if (h == "nc:clear") {
            history_.clear();
            break;
        }
        if (h.rfind("nc:", 0) == 0) break;
        if (lpOpen_ && h.rfind("dock:", 0) != 0) {
            launchpadClick(h);
            break;
        }
        if (ccOpen_ && h.rfind("cc", 0) != 0 && h != "status:control") {
            ccOpen_ = false;
            break;
        }
        if (h.rfind("cc:", 0) == 0) {
            if (h.rfind("cc:slider:", 0) == 0) {
                ccDrag_ = h.back() - '0';
                setSlider(ccDrag_, e.x);
            } else if (h != "cc:play") {
                ccToggle(h.substr(3));
            }
            break;
        }
        if (menuOpen_ >= 0) {
            if (h.rfind("menuitem:", 0) == 0) {
                int i = std::stoi(h.substr(9));
                int menu = menuOpen_;
                const auto items = menu == 0 ? sphereMenu() : openMenus_[menu - 1].items;
                menuOpen_ = -1;
                if (i >= 0 && i < (int)items.size()) menuAction(menu, items[i]);
            } else if (h.rfind("menubar:", 0) == 0) {
                int i = std::stoi(h.substr(8));
                menuOpen_ = i == menuOpen_ ? -1 : i;
            } else if (h != "menuitem:bg") {
                menuOpen_ = -1;
            }
            break;
        }
        if (h.rfind("menubar:", 0) == 0) {
            // snapshot the menus (and their owner) for as long as the menu is open
            Client* c = activeClient();
            const platform::ForeignToplevel* ft = c ? nullptr : activeForeign();
            if (c) openMenus_ = c->menus;
            else if (ft) openMenus_ = appMenus_.build(dpy_, *ft, foreignFns_);
            else openMenus_ = desktopMenus();
            menuClientFd_ = c ? c->fd : ft ? -2 : -1;   // -2: another app's (foreignFns_)
            menuOpen_ = std::stoi(h.substr(8));
        } else if (h.rfind("dock:", 0) == 0) {
            dockClick(h);
        } else if (h.rfind("status:", 0) == 0) {
            statusClick(h);
        }
        break;
    }

    case EventType::Scroll:
        if (lpOpen_) launchpadScroll(e.scroll);
        break;

    case EventType::Key: {
        if (!e.pressed) return;
        if (auth_.open) {
            authKey(e);
            break;
        }
        if (alert_.open) {
            if (e.keysym == XKB_KEY_Escape) alertClick("alert:cancel");
            else if (e.keysym == XKB_KEY_Return || e.keysym == XKB_KEY_KP_Enter) alertClick("alert:ok");
            break;
        }
        if (e.keysym == XKB_KEY_F3 || (e.ctrl && e.keysym == XKB_KEY_Up)) {   // Mission Control
            if (mcOpen_) closeMissionControl();
            else openMissionControl();
            break;
        }
        if (mcOpen_) {
            if (e.keysym == XKB_KEY_Escape) closeMissionControl();
            break;
        }
        if (lpOpen_ && menuOpen_ < 0 && dockMenuFor_.empty()) {
            launchpadKey(e);
            break;
        }
        if (e.keysym == XKB_KEY_Escape) {
            menuOpen_ = -1;
            dockMenuFor_.clear();
            ccOpen_ = false;
            ncOpen_ = false;
        } else if ((e.ctrl || e.super) && (e.keysym == XKB_KEY_q || e.keysym == XKB_KEY_Q) && single_) {
            dpy_.quit();
            return;
        }
        break;
    }
    }
    redrawAll();
}

// Follows the wallpaper chosen in SphereOS settings / GNOME / KDE (polled:
// cheap, and needs no D-Bus or main-loop integration).
void Shell::refreshWallpaper(bool startup) {
    Settings cur;
    cur.load();
    Wallpaper w = resolveWallpaper(cur);
    if (!startup && w.path == wallpaper_) return;
    wallpaper_ = w.path;
    fprintf(stderr, "[shell] wallpaper (%s): %s\n", w.source.c_str(),
            w.path.empty() ? "procedural Golden Gate" : w.path.c_str());
    measureBarBackdrop();
    if (startup) return;
    for (auto& v : views_)
        if (v.r) v.r->setWallpaperImage(wallpaper_);
    redrawAll();
    if (View& wv = views_[PWall]; wv.surf) wv.surf->requestRedraw();
}

bool Shell::doNotDisturb() const {
    return settings_.flag("focus") || !sys::gsBool("org.gnome.desktop.notifications", "show-banners", true);
}

// Control Center switches act on the machine (NetworkManager, BlueZ,
// GSettings); settings.conf keeps a copy for machines without them.
void Shell::ccToggle(const std::string& what) {
    if (what == "wifi" && sys::wifi().present) {
        sys::setWifiEnabled(!sys::wifi().enabled);
    } else if (what == "bluetooth" && sys::bluetooth().present) {
        sys::setBluetoothPowered(!sys::bluetooth().powered);
    } else if (what == "focus") {
        bool on = !doNotDisturb();
        sys::gsSetBool("org.gnome.desktop.notifications", "show-banners", !on);
        settings_.setFlag("focus", on);
        settings_.save();
    } else if (what == "dark") {
        bool dark = sys::gsString("org.gnome.desktop.interface", "color-scheme") == "prefer-dark";
        sys::gsSetString("org.gnome.desktop.interface", "color-scheme", dark ? "default" : "prefer-dark");
    } else {
        settings_.toggle(what);
        settings_.save();
    }
    sys::refreshStatus();
    settingsChanged(nullptr);
    redrawAll();
}

void Shell::tick() {
    sys::pump();
    if (appMenus_.poll()) redrawAll();
    if (static const bool dumpMenus = getenv("SPHERE_DUMP_MENUS"); dumpMenus) {   // tests: print the menu bar's menus
        std::string all;
        for (auto& m : menus()) {
            all += "  [" + m.title + "]";
            for (auto& e : m.items)
                all += e.separator ? std::string(" |") : " " + std::string(e.header ? "#" : "") + e.label + (e.disabled ? "(-)" : "") + (e.checked ? "(v)" : "") + (e.shortcut.empty() ? "" : "[" + e.shortcut + "]");
            all += "\n";
        }
        static std::string last;
        if (all != last) { fprintf(stderr, "[menus]\n%s", all.c_str()); last = all; }
    }
    if (now() - statusChecked_ > 3) {   // Wi-Fi / Bluetooth / volume changed elsewhere
        statusChecked_ = now();
        sys::Wifi w0 = sys::wifi();
        bool bt0 = sys::bluetooth().powered;
        float v0 = sys::audio().volume;
        bool m0 = sys::audio().muted;
        sys::refreshStatus();
        if (w0.enabled != sys::wifi().enabled || w0.current != sys::wifi().current || bt0 != sys::bluetooth().powered ||
            v0 != sys::audio().volume || m0 != sys::audio().muted)
            redrawAll();
    }
    if (!wallpaperFixed_ && now() - wallpaperChecked_ > 2) {
        wallpaperChecked_ = now();
        refreshWallpaper(false);
        if (wantDark() != isDark()) {   // Dark Mode switched (Control Center, Settings)
            setDark(!isDark());
            redrawAll();
        }
    }
    char buf[64];
    time_t t = time(nullptr);
    tm lt{};
    localtime_r(&t, &lt);
    // the desktop's clock options (System Settings > Control Center > Clock)
    const char* I = "org.gnome.desktop.interface";
    std::string fmt;
    if (sys::gsBool(I, "clock-show-weekday", true)) fmt += "%a ";
    if (sys::gsBool(I, "clock-show-date", true)) fmt += "%b %-d  ";
    bool h12 = sys::gsString(I, "clock-format", "24h") == "12h", sec = sys::gsBool(I, "clock-show-seconds", false);
    fmt += h12 ? (sec ? "%-I:%M:%S %p" : "%-I:%M %p") : (sec ? "%H:%M:%S" : "%H:%M");
    strftime(buf, sizeof buf, fmt.c_str(), &lt);
    if (clockText_ != buf) {
        clockText_ = buf;
        if (View& v = views_[single_ ? PWall : PBar]; v.surf) v.surf->requestRedraw();
    }
    if (now() - trashChecked_ > 3) {
        trashChecked_ = now();
        std::error_code ec;
        fs::directory_iterator it(sysinfo::homeDir() + "/.local/share/Trash/files", ec);
        bool full = !ec && it != fs::directory_iterator();
        if (full != trashFull_) {
            trashFull_ = full;
            redrawAll();
        }
    }
    if (lpOpen_) {   // the search field's caret blinks
        bool on = std::fmod(now() - lpCaretT0_, 1.06f) < 0.53f;
        if (on != lpCaretOn_) {
            lpCaretOn_ = on;
            if (View& v = views_[single_ ? PWall : POverlay]; v.surf) v.surf->requestRedraw();
        }
    }
    updateOverlay();
}

void Shell::loadScript(const std::string& script) {
    for (int i = 0; i < 2; i++) script_.push_back({platform::EventType::Key});
    size_t pos = 0;
    while (pos < script.size()) {
        size_t end = script.find(';', pos);
        if (end == std::string::npos) end = script.size();
        std::string cmd = script.substr(pos, end - pos);
        pos = end + 1;
        char verb[16] = {0};
        float x = 0, y = 0;
        if (sscanf(cmd.c_str(), " %15s %f %f", verb, &x, &y) < 1) continue;
        std::string v = verb;
        if (v == "move" || v == "click" || v == "dblclick" || v == "rclick") {
            script_.push_back({platform::EventType::Motion, x, y});
            int clicks = v == "dblclick" ? 2 : v == "move" ? 0 : 1;
            for (int c = 0; c < clicks; c++) {
                platform::InputEvent b{platform::EventType::Button, x, y};
                b.button = v == "rclick" ? BTN_RIGHT : BTN_LEFT;
                b.pressed = true;
                script_.push_back(b);
                b.pressed = false;
                script_.push_back(b);
            }
        } else if (v == "wait") {
            for (int i = 0; i < (int)x; i++) script_.push_back({platform::EventType::Key});
        } else if (v == "scroll") {
            float dy = 0;
            sscanf(cmd.c_str(), " %*s %*f %*f %f", &dy);
            script_.push_back({platform::EventType::Motion, x, y});
            platform::InputEvent s{platform::EventType::Scroll, x, y};
            s.scroll = dy;
            script_.push_back(s);
        } else if (v == "type") {
            size_t at = cmd.find("type") + 5;
            for (size_t i = at; i < cmd.size(); i++) {
                platform::InputEvent k{platform::EventType::Key};
                k.pressed = true;
                k.utf32 = (unsigned char)cmd[i];
                k.keysym = k.utf32;
                script_.push_back(k);
            }
        } else if (v == "key") {
            char name[64] = {0};
            sscanf(cmd.c_str(), " %*s %63s", name);
            platform::InputEvent k{platform::EventType::Key};
            k.pressed = true;
            k.keysym = xkb_keysym_from_name(name, XKB_KEYSYM_CASE_INSENSITIVE);
            script_.push_back(k);
        }
    }
}

} // namespace shell
