#include "sphere/app.h"
#include "sphere/sysinfo.h"

#include <xkbcommon/xkbcommon-keysyms.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <linux/input-event-codes.h>
#include <sys/wait.h>
#include <unistd.h>

namespace sphere {

// ================================================================ registry
const std::vector<AppDesc>& knownApps() {
    static const std::vector<AppDesc> apps = {
        // names in English (shown through tr())
        {"files", N_("Files"), 0, "Finder"},
        {"terminal", N_("Terminal"), 5, "Terminal"},
        {"settings", N_("System Settings"), 8, "Settings"},
        {"activity", N_("Activity Monitor"), 12, "Activity Monitor"},
    };
    return apps;
}

const AppDesc* findApp(const std::string& id) {
    for (auto& a : knownApps())
        if (id == a.id) return &a;
    return nullptr;
}

bool launch(const std::string& id, const std::vector<std::string>& args, const std::string& token) {
    std::string exe = "sphere-" + id;
    std::error_code ec;
    auto self = std::filesystem::read_symlink("/proc/self/exe", ec);
    std::string path = exe;
    if (!ec && access((self.parent_path() / exe).c_str(), X_OK) == 0) path = (self.parent_path() / exe).string();
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        // double fork: the app is reparented to init, no zombie for us to reap
        if (fork() != 0) _exit(0);
        setsid();
        if (!token.empty()) setenv("XDG_ACTIVATION_TOKEN", token.c_str(), 1);
        else unsetenv("XDG_ACTIVATION_TOKEN");
        std::vector<char*> argv{(char*)path.c_str()};
        for (auto& a : args) argv.push_back((char*)a.c_str());
        argv.push_back(nullptr);
        execvp(path.c_str(), argv.data());
        fprintf(stderr, "[launch] can't run %s\n", path.c_str());
        _exit(127);
    }
    int st;
    waitpid(pid, &st, 0);
    return true;
}

// =================================================================== menus
Msg encodeMenus(const std::vector<Menu>& menus) {
    Msg m{"menus"};
    for (auto& menu : menus) {
        m.push_back(menu.title);
        m.push_back(std::to_string(menu.items.size()));
        for (auto& e : menu.items) {
            std::string flags = std::string(e.separator ? "s" : "") + (e.disabled ? "d" : "") + (e.checked ? "c" : "");
            m.push_back(e.label + '\x1f' + e.shortcut + '\x1f' + std::to_string(e.action) + '\x1f' + flags);
        }
    }
    return m;
}

std::vector<Menu> decodeMenus(const Msg& m, size_t i) {
    std::vector<Menu> out;
    while (i + 1 < m.size()) {
        Menu menu{m[i], {}};
        size_t n = (size_t)atoi(m[i + 1].c_str());
        i += 2;
        for (size_t k = 0; k < n && i < m.size(); k++, i++) {
            std::vector<std::string> f(1);
            for (char c : m[i]) {
                if (c == '\x1f') f.emplace_back();
                else f.back() += c;
            }
            f.resize(4);
            MenuEntry e{f[0], f[1], atoi(f[2].c_str())};
            e.separator = f[3].find('s') != std::string::npos;
            e.disabled = f[3].find('d') != std::string::npos;
            e.checked = f[3].find('c') != std::string::npos;
            menu.items.push_back(e);
        }
        out.push_back(std::move(menu));
    }
    return out;
}

// ===================================================================== App
App::App(const AppDesc& desc, int width, int height) : desc_(desc), initW_(width), initH_(height), layout_(ts_) {}

float App::now() const {
    return std::chrono::duration<float>(std::chrono::steady_clock::now() - t0_).count();
}

// SPHERE_TEST_FOCUS=1: act as the focused window (headless compositors
// without a keyboard never activate anything)
// The window's blur region: its rounded rectangle as whole-pixel rows (a plain rect would let the
// blurred backdrop show as square corners outside the rounded ones).
static std::vector<Rect> roundedRegion(const Rect& r, float radius) {
    std::vector<Rect> out;
    float rad = std::min(radius, std::min(r.w, r.h) / 2);
    int rows = (int)std::ceil(rad);
    auto inset = [&](float d) {   // how far the curve is in from the side, d px from the top / bottom
        float k = rad - d;
        return d >= rad ? 0.f : rad - std::sqrt(std::max(0.f, rad * rad - k * k));
    };
    for (int i = 0; i < rows; i++) {
        float dx = std::ceil(inset(i + 0.5f));
        out.push_back({r.x + dx, r.y + i, r.w - 2 * dx, 1});
        out.push_back({r.x + dx, r.y + r.h - i - 1, r.w - 2 * dx, 1});
    }
    out.push_back({r.x, r.y + rows, r.w, r.h - 2 * rows});
    return out;
}

static bool testFocus() {
    static const bool v = getenv("SPHERE_TEST_FOCUS") != nullptr;
    return v;
}

bool App::focused() const { return (surf_ && surf_->activated()) || shotFrames_ >= 0 || testFocus(); }
void App::redraw() { if (surf_) surf_->requestRedraw(); }
void App::quit() { dpy_.quit(); }

void App::setTitle(const std::string& t) {
    titleIsName_ = t == tr(desc_.name);
    if (t == title_) return;
    title_ = t;
    if (surf_) surf_->setTitle(t);
    shell_.send({"title", t});
}

void App::notify(const std::string& title, const std::string& body) {
    if (shell_.connected()) shell_.send({"notify", title, body, desc_.iconFile});
    else fprintf(stderr, "[%s] %s: %s\n", desc_.id, title.c_str(), body.c_str());
}

void App::openApp(const std::string& id, const std::string& arg) {
    if (shell_.connected()) {
        shell_.send({"open", id, arg});
        return;
    }
    std::vector<std::string> args;
    if (!arg.empty()) args.push_back(arg);
    dpy_.activationToken(surf_, "org.sphere." + id, [id, args](std::string token) { launch(id, args, token); });
}

void App::withToken(std::function<void(std::string)> done) { dpy_.activationToken(surf_, "", std::move(done)); }
void App::watchFd(int fd, std::function<void()> cb) { dpy_.watch(fd, std::move(cb)); }
void App::unwatchFd(int fd) { dpy_.unwatch(fd); }

void App::saveSettings() {
    settings_.save();
    shell_.send({"settings"});
}

static void usage(const char* exe) {
    printf("usage: %s [options] [args]\n"
           "  --scale N            buffer scale (default: what the compositor prefers)\n"
           "  --icons DIR | --no-icons\n"
           "  --screenshot FILE    render, write a PNG of the window and exit\n"
           "  --frames N           minimum frames before the screenshot (default 3)\n"
           "  --bare               screenshot without the desktop behind the window\n"
           "  --script \"CMDS\"      scripted input, window coordinates, ';'-separated:\n"
           "                       move X Y | click X Y | dblclick X Y | rclick X Y | type TEXT | enter | wait N\n",
           exe);
}

int App::run(int argc, char** argv) {
    int scale = 0, frames = 3;
    float blur = 1;
    std::string script, iconDir;
    bool noIcons = false;
    std::vector<std::string> args;
    for (int i = 1; i < argc; i++) {
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (!strcmp(argv[i], "--scale")) scale = std::max(1, atoi(next()));
        else if (!strcmp(argv[i], "--screenshot")) shotPath_ = next();
        else if (!strcmp(argv[i], "--frames")) frames = std::max(1, atoi(next()));
        else if (!strcmp(argv[i], "--script")) script = next();
        else if (!strcmp(argv[i], "--icons")) iconDir = next();
        else if (!strcmp(argv[i], "--no-icons")) noIcons = true;
        else if (!strcmp(argv[i], "--bare")) shotOnDesktop_ = false;
        else if (!strcmp(argv[i], "--blur")) blur = std::clamp((float)atof(next()), 0.25f, 2.0f);
        else if (!strcmp(argv[i], "--help")) { usage(argv[0]); return 0; }
        else if (argv[i][0] == '-' && argv[i][1] == '-') { usage(argv[0]); return 1; }
        else args.push_back(argv[i]);
    }
    if (!shotPath_.empty()) shotFrames_ = frames;
    settings_.load();
    if (!dpy_.connect(scale)) return 1;

    platform::SurfaceConfig cfg;
    cfg.role = platform::Role::Toplevel;
    cfg.title = title_ = tr(desc_.name);
    cfg.appId = std::string("org.sphere.") + desc_.id;
    cfg.width = initW_;
    cfg.height = initH_;
    cfg.minW = minW_;
    cfg.minH = minH_;
    // room for the shadow: blur 50 px, 22 px down
    cfg.marginL = cfg.marginR = 50;
    cfg.marginT = 30;
    cfg.marginB = 74;
    surf_ = dpy_.create(cfg);
    if (!dpy_.waitConfigured(surf_)) return 1;

    if (!r_.init()) {
        fprintf(stderr, "[%s] renderer init failed\n", desc_.id);
        return 1;
    }
    r_.setBlurScale(blur);
    int sc = surf_->scale();
    r_.resize(surf_->width() * sc, surf_->height() * sc, (float)sc);
    if (!ts_.init((float)sc)) {
        fprintf(stderr, "[%s] no usable font found (fontconfig)\n", desc_.id);
        return 1;
    }
    icons_.setDir(noIcons ? "" : iconDir.empty() ? Icons::findDefault() : iconDir);
    setDark(wantDark());
    seeThrough_ = dpy_.canBlur();
    if (seeThrough_) surf_->setBlurRegion(roundedRegion(surf_->content(), kWinR));
    fprintf(stderr, "[%s] %dx%d @%dx, compositor blur: %s\n", desc_.id, (int)surf_->content().w,
            (int)surf_->content().h, sc, seeThrough_ ? "yes" : "no");

    if (const char* tok = getenv("XDG_ACTIVATION_TOKEN")) {
        surf_->activate(tok);
        unsetenv("XDG_ACTIVATION_TOKEN");
    }

    surf_->onRender = [this] { render(); };
    surf_->onResize = [this](int w, int h) {
        int s = surf_->scale();
        if (s != (int)r_.scale()) ts_.setScale((float)s);
        r_.resize(w * s, h * s, (float)s);
        if (seeThrough_) {
            bool square = surf_->maximized() || surf_->fullscreen();
            surf_->setBlurRegion(square ? std::vector<Rect>{surf_->content()} : roundedRegion(surf_->content(), kWinR));
        }
        redraw();
    };
    surf_->onInput = [this](const platform::InputEvent& e) { input(e); };
    surf_->onDragOver = [this](const platform::DragOffer& o) {
        platform::DropAnswer a = dragOver(o);
        redraw();
        return a;
    };
    surf_->onDragLeave = [this] {
        dragLeave();
        redraw();
    };
    surf_->onDrop = [this](float x, float y, uint32_t action, const std::string& mime, const std::string& data) {
        drop(x, y, action, mime, data);
        redraw();
    };
    surf_->onClose = [this] { quit(); };
    surf_->onActivated = [this](bool) { syncShell(); redraw(); };
    r_.setLite(dpy_.lite());
    // sphere-compositor found this GPU too slow for blur: flat panels from now on
    dpy_.onGraphicsChanged = [this] {
        seeThrough_ = dpy_.canBlur();
        r_.setLite(dpy_.lite());
        if (seeThrough_) surf_->setBlurRegion(roundedRegion(surf_->content(), kWinR));
        else surf_->setBlurRegion({});
        redraw();
    };

    connectShell();
    if (!script.empty()) loadScript(script);
    started(args);
    dpy_.run([this] {
        // light / dark: dconf reads see a new value without a main loop
        if (now() - lastAppearance_ > 1) {
            lastAppearance_ = now();
            bool d = wantDark();
            if (d != isDark()) {
                setDark(d);
                settingsChanged();
                redraw();
            }
        }
        tick();
        if (!shell_.connected() && now() - lastConnectTry_ > 3) connectShell();
    });
    return 0;
}

// -------------------------------------------------------------------- shell
void App::connectShell() {
    lastConnectTry_ = now();
    if (!shell_.connect(ipcPath())) return;
    helloSent_ = false;
    sentMenus_.clear();
    dpy_.watch(shell_.fd(), [this] {
        int fd = shell_.fd();
        if (!shell_.read([this](const Msg& m) { shellMessage(m); })) dpy_.unwatch(fd);
    });
    syncShell();
}

void App::shellMessage(const Msg& m) {
    if (m.empty()) return;
    const std::string& v = m[0];
    if (v == "action" && m.size() > 1) {
        int id = atoi(m[1].c_str());
        if (id >= 1000) baseAction(id);
        else action(id);
    } else if (v == "activate" && m.size() > 1) {
        surf_->activate(m[1]);
    } else if (v == "snapshot" && m.size() > 1) {
        snapPath_ = m[1];
    } else if (v == "hide") {
        surf_->minimize();
    } else if (v == "quit") {
        quit();
    } else if (v == "settings") {
        settings_.load();
        if (i18n::reload()) {
            if (titleIsName_) setTitle(tr(desc_.name));
            languageChanged();
        }
        settingsChanged();
    }
    redraw();
}

void App::syncShell() {
    if (!shell_.connected()) return;
    if (!helloSent_) {
        shell_.send({"hello", desc_.id, desc_.name, std::to_string(getpid())});
        shell_.send({"title", title_});
        helloSent_ = true;
        sentFocus_ = !focused();
    }
    bool f = (surf_ && surf_->activated()) || testFocus();
    if (f != sentFocus_) {
        shell_.send({"focus", f ? "1" : "0"});
        sentFocus_ = f;
    }
    std::string name = tr(desc_.name);
    std::vector<Menu> all;
    all.push_back({name, {{trf("About %1", name), "", ActAbout}, separator(), {tr("Settings…"), "⌘,", ActSettings}, separator(),
                          {trf("Hide %1", name), "⌘H", ActHide}, {trf("Quit %1", name), "⌘Q", ActQuit}}});
    for (auto& m : menus()) all.push_back(m);
    all.push_back({tr("Window"), {{tr("Minimize"), "⌘M", ActMinimize}, {tr("Zoom"), "", ActZoom}, separator(),
                                  {tr("Close Window"), "⌘W", ActClose}}});
    all.push_back({tr("Help"), {{trf("%1 Help", name), "", 0, false, true}}});
    Msg msg = encodeMenus(all);
    std::string enc = ipcEncode(msg);
    if (enc != sentMenus_) {
        shell_.send(msg);
        sentMenus_ = enc;
    }
}

void App::baseAction(int id) {
    switch (id) {
    case ActAbout: openApp("settings", "about"); break;
    case ActSettings: openApp("settings"); break;
    case ActHide:
    case ActMinimize: surf_->minimize(); break;
    case ActZoom: surf_->toggleMaximize(); break;
    case ActQuit:
    case ActClose: quit(); break;
    }
}

// ------------------------------------------------------------------- render
void App::trafficLights(ui::Node& root, bool focused) {
    // macOS 26/27 (WacOS lights_layout): 14 pt buttons, 23 pt between centres
    const float d = 14, pitch = 23;
    bool tool = toolbarWindow();
    float cx = tool ? 26 : 20, cy = tool ? 26 : titleBarH() / 2;
    bool groupHot = hover_ == "close" || hover_ == "min" || hover_ == "zoom";
    const char* parts[3] = {"close", "min", "zoom"};
    for (int i = 0; i < 3; i++) {
        ui::Node& b = layout_.box().absolute(cx + i * pitch - d / 2, cy - d / 2).size(d, d).hit(parts[i]);
        b.onPaint([this, i, focused, groupHot](const Rect& f) { r_.trafficLight(f, focused || groupHot ? i : isDark() ? 4 : 3, groupHot); });
        root.add(b);
    }
}

void App::render() {
    // one scripted input event per frame (headless testing), in window coords
    if (!script_.empty()) {
        platform::InputEvent ev = script_.front();
        script_.erase(script_.begin());
        if (ev.type == platform::EventType::Motion || ev.type == platform::EventType::Button) {
            ev.x += win_.x;
            ev.y += win_.y;
        }
        input(ev);
    }
    animating_ = false;
    bool shot = shotFrames_ >= 0;
    win_ = surf_->content();
    bool fs = surf_->fullscreen(), max = surf_->maximized();
    bool foc = focused();

    r_.beginFrame(!(shot && shotOnDesktop_));
    if (shot && shotOnDesktop_) r_.drawWallpaper();
    if (!fs && !max) windowShadow(r_, win_, foc);
    layout_.reset();
    hits_.clear();
    ui::Node& root = layout_.box().size(win_.w, win_.h).hit("body");
    build(root, foc);
    if (!fs) trafficLights(root, foc);
    layout_.compute(root, win_.w, win_.h, win_.x, win_.y);
    layout_.paint(r_, root, &hits_);
    if (!fs) windowFrame(r_, win_, foc);
    r_.endFrame();

    // input only over the window (+ a resize border), not its shadow
    static Rect lastRegion;
    Rect region = (fs || max) ? win_ : win_.inset(-8);
    if (region.x != lastRegion.x || region.y != lastRegion.y || region.w != lastRegion.w || region.h != lastRegion.h) {
        surf_->setInputRegion({region});
        lastRegion = region;
    }

    lastHits_ = hits_;
    std::string h = hitAt(mx_, my_);
    if (h != hover_) {
        hover_ = h;
        animating_ = true;
    }
    syncShell();
    if (!snapPath_.empty()) {   // after this frame: the window as it looks now
        bool ok = shell_.connected() && r_.snapshot(snapPath_, win_, 1400);
        if (shell_.connected())
            shell_.send({"snapshot", snapPath_, ok ? "1" : "0", std::to_string((int)win_.w), std::to_string((int)win_.h)});
        snapPath_.clear();
    }
    frameCount_++;
    bool settled = !animating_ && script_.empty();
    if (shot && frameCount_ >= shotFrames_ && (settled || frameCount_ > 600)) {
        bool ok = r_.screenshot(shotPath_);
        fprintf(stderr, "[%s] screenshot %s -> %s\n", desc_.id, ok ? "written" : "FAILED", shotPath_.c_str());
        shotFrames_ = -1;
        quit();
    }
    if (animating_ || !script_.empty() || shotFrames_ >= 0) redraw();
}

std::string App::hitAt(float x, float y) const {
    for (auto it = lastHits_.rbegin(); it != lastHits_.rend(); ++it)
        if (it->rect.contains(x, y)) return it->id;
    return {};
}

uint32_t App::edgeAt(float x, float y) const {
    if (!surf_ || surf_->maximized() || surf_->fullscreen()) return platform::EdgeNone;
    const Rect& c = win_;
    if (c.contains(x, y)) {
        // the squircle corners: a little grab area just inside them too
        bool l = x < c.x + 10, r = x >= c.right() - 10, t = y < c.y + 10, b = y >= c.bottom() - 10;
        if ((l || r) && (t || b)) return (t ? platform::EdgeTop : platform::EdgeBottom) | (l ? platform::EdgeLeft : platform::EdgeRight);
        return platform::EdgeNone;
    }
    uint32_t e = 0;
    if (x < c.x) e |= platform::EdgeLeft;
    if (x >= c.right()) e |= platform::EdgeRight;
    if (y < c.y) e |= platform::EdgeTop;
    if (y >= c.bottom()) e |= platform::EdgeBottom;
    return e;
}

static const char* edgeCursor(uint32_t e) {
    switch (e) {
    case platform::EdgeTop: return "top_side";
    case platform::EdgeBottom: return "bottom_side";
    case platform::EdgeLeft: return "left_side";
    case platform::EdgeRight: return "right_side";
    case platform::EdgeTopLeft: return "top_left_corner";
    case platform::EdgeTopRight: return "top_right_corner";
    case platform::EdgeBottomLeft: return "bottom_left_corner";
    case platform::EdgeBottomRight: return "bottom_right_corner";
    default: return "left_ptr";
    }
}

// -------------------------------------------------------------------- input
void App::copyText(const std::string& s) { dpy_.setClipboard(s); }
void App::pasteText(std::function<void(std::string)> done) { dpy_.readClipboard(std::move(done)); }
void App::setPointerCursor(const char* name) {
    if (surf_) surf_->setCursor(name);
}

bool App::startDrag(std::vector<std::pair<std::string, std::string>> data, uint32_t actions, float w, float h, float hotX,
                    float hotY, const std::function<void(const Rect&)>& paint, std::function<void(uint32_t)> done) {
    platform::DragImage img;
    w = std::floor(w);
    h = std::floor(h);
    if (paint && w > 0 && h > 0) {
        int pw = 0, ph = 0;
        img.argb = r_.paintPixels(w, h, [&] { paint({0, 0, w, h}); }, pw, ph);
        img.width = pw;
        img.height = ph;
        img.scale = std::max(1, surf_->scale());
        img.hotX = (int)std::lround(hotX);
        img.hotY = (int)std::lround(hotY);
        redraw();   // that used the scene target
    }
    // the compositor holds the pointer until the drop: no button release comes here
    buttonDown_ = false;
    return dpy_.startDrag(surf_, std::move(data), actions, img.argb.empty() ? nullptr : &img, std::move(done));
}

void App::input(const platform::InputEvent& e) {
    using platform::EventType;
    if ((e.type == EventType::Motion || e.type == EventType::Button || e.type == EventType::Scroll) && pointer(e)) {
        mx_ = e.x;
        my_ = e.y;
        if (e.type == EventType::Button && !e.pressed) buttonDown_ = false;
        redraw();
        return;
    }
    switch (e.type) {
    case EventType::Leave:
        mx_ = my_ = -1;
        hover_.clear();
        break;
    case EventType::Motion: {
        mx_ = e.x;
        my_ = e.y;
        if (buttonDown_) {
            drag(e.x, e.y);
            break;
        }
        surf_->setCursor(edgeCursor(edgeAt(e.x, e.y)));
        std::string h = hitAt(mx_, my_);
        if (h == hover_) return;   // nothing changed: no redraw
        hover_ = h;
        break;
    }
    case EventType::Button: {
        mx_ = e.x;
        my_ = e.y;
        if (!e.pressed) {
            if (buttonDown_) release();
            buttonDown_ = false;
            break;
        }
        clickShift_ = e.shift;
        clickCmd_ = e.ctrl || e.super;
        if (e.button != BTN_LEFT) {
            if (e.button == BTN_RIGHT) click("rclick:" + hitAt(e.x, e.y), false);
            break;
        }
        if (uint32_t edge = edgeAt(e.x, e.y)) {
            surf_->resize(edge);
            break;
        }
        std::string h = hitAt(e.x, e.y);
        float t = now();
        bool dbl = h == lastClickId_ && t - lastClickTime_ < 0.4f;
        lastClickId_ = h;
        lastClickTime_ = dbl ? -10 : t;
        if (h == "close") baseAction(ActClose);
        else if (h == "min") baseAction(ActMinimize);
        else if (h == "zoom") baseAction(ActZoom);
        else if (h == "title") {
            if (dbl) surf_->toggleMaximize();
            else surf_->move();
        } else {
            buttonDown_ = true;
            click(h, dbl);
        }
        break;
    }
    case EventType::Scroll:
        scroll(hover_, e.scroll);
        break;
    case EventType::Key: {
        if (!e.pressed) return;
        bool cmd = e.super || (e.ctrl && !wantsCtrlKeys());
        if (cmd && !e.shift) {
            if (wantsCtrlKeys() && key(e)) break;   // its own ⌘ shortcuts first (a terminal's ⌘W closes a tab)
            switch (e.keysym) {
            case XKB_KEY_q: case XKB_KEY_Q:
                if (e.alt && key(e)) break;   // ⌥⌘Q is the app's own when it wants it (Activity Monitor: Quit Process)
                baseAction(ActQuit);
                return;
            case XKB_KEY_w: case XKB_KEY_W: baseAction(ActClose); return;
            case XKB_KEY_m: case XKB_KEY_M: baseAction(ActMinimize); break;
            case XKB_KEY_h: case XKB_KEY_H: baseAction(ActHide); break;
            case XKB_KEY_comma: baseAction(ActSettings); break;
            default: if (!wantsCtrlKeys()) key(e); break;
            }
        } else {
            key(e);
        }
        break;
    }
    }
    redraw();
}

void App::loadScript(const std::string& script) {
    // let the first frames lay out the window before input arrives
    for (int i = 0; i < 2; i++) script_.push_back({platform::EventType::Key});
    size_t pos = 0;
    while (pos < script.size()) {
        size_t end = script.find(';', pos);
        if (end == std::string::npos) end = script.size();
        std::string cmd = script.substr(pos, end - pos);
        pos = end + 1;
        char verb[16] = {0};
        float x = 0, y = 0;
        char txt[256] = {0};
        if (sscanf(cmd.c_str(), " type %255[^\n]", txt) == 1) {
            for (char* c = txt; *c; c++) {
                platform::InputEvent k{platform::EventType::Key};
                k.pressed = true;
                k.utf32 = (unsigned char)*c;
                k.keysym = (unsigned char)*c;
                script_.push_back(k);
            }
            continue;
        }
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
        } else if (v == "scroll") {   // scroll x y dy (dy > 0 = down)
            float dy = 0;
            sscanf(cmd.c_str(), " %*s %*f %*f %f", &dy);
            script_.push_back({platform::EventType::Motion, x, y});
            platform::InputEvent s{platform::EventType::Scroll, x, y};
            s.scroll = dy;
            script_.push_back(s);
        } else if (v == "key") {      // key <keysym>: Escape = 65307, BackSpace = 65288
            platform::InputEvent k{platform::EventType::Key};
            k.pressed = true;
            k.keysym = (uint32_t)x;
            script_.push_back(k);
        } else if (v == "enter") {
            platform::InputEvent k{platform::EventType::Key};
            k.pressed = true;
            k.keysym = XKB_KEY_Return;
            script_.push_back(k);
        } else if (v == "wait") {
            for (int i = 0; i < (int)x; i++) script_.push_back({platform::EventType::Key});
        }
    }
}

} // namespace sphere
