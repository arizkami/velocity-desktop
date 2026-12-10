#include "sphere/theme.h"
#include "sphere/system.h"
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <unistd.h>

namespace sphere {

using gfx::GlassStyle;

static bool gDark = true;

bool isDark() { return gDark; }

bool wantDark() {
    if (const char* e = getenv("SPHERE_APPEARANCE")) {
        if (!strcmp(e, "light")) return false;
        if (!strcmp(e, "dark")) return true;
    }
    return sys::gsString("org.gnome.desktop.interface", "color-scheme", "prefer-dark") == "prefer-dark";
}

Color fg(float a) { return gDark ? Color::white(a) : Color::black(a * 0.85f); }

void setDark(bool dark) {
    gDark = dark;
    if (dark) {
        kInk = Color{0.96f, 0.96f, 0.97f, 1};
        kInk2 = Color::white(0.50f);
        kLine = Color::white(0.10f);
        kHover = Color::white(0.08f);
        kContent = Color{0.118f, 0.118f, 0.125f, 1};
        kGrouped = kContent;
        kCard = Color::white(0.045f);
        kField = Color::rgb(28, 28, 30);
        kRaised = Color::rgb(46, 46, 50);
    } else {
        // macOS light: near-black text, white content, Settings' grey page with white boxes
        kInk = Color{0.11f, 0.11f, 0.12f, 1};
        kInk2 = Color::black(0.48f);
        kLine = Color::black(0.09f);
        kHover = Color::black(0.055f);
        kContent = Color::white();
        kGrouped = Color::rgb(242, 242, 245);
        kCard = Color::white();
        kField = Color::white();
        kRaised = Color::rgb(246, 246, 248);
    }
}

// WacOS's frosted glass: Gaussian sigma 16 + vibrancy 1.65, a warm charcoal
// tint, dark contour + light rim.
GlassStyle menuGlass() {
    GlassStyle g;
    g.tint = Color{0.17f, 0.165f, 0.165f, 1};
    g.tintAmount = 0.74f;
    g.seeAmount = 0.52f;   // over the compositor's live blur: windows show through
    g.saturation = 1.65f;
    g.brightness = 0.85f;
    g.frost = 1;
    if (!gDark) {   // light: a milky white pane
        g.tint = Color{0.965f, 0.965f, 0.97f, 1};
        g.tintAmount = 0.66f;
        g.seeAmount = 0.58f;
        g.saturation = 1.5f;
        g.brightness = 1.04f;
        g.dark = false;
    }
    return g;
}

// Liquid Glass (WacOS "vidro real"): light blur (sigma ~6), saturate(180%),
// Snell lens at the rim with chromatic aberration, 5 % veil, specular edge.
GlassStyle liquidGlass() {
    GlassStyle g;
    g.tint = Color::white();
    g.tintAmount = 0.07f;
    g.saturation = 1.8f;
    g.brightness = 1.0f;
    g.frost = 0.38f;
    g.refract = 0.6f;
    g.chroma = 1.0f;
    if (!gDark) {
        g.tintAmount = 0.22f;
        g.dark = false;
    }
    return g;
}

void popoverBorder(gfx::Renderer& r, const Rect& f, float rad) {
    r.rectBorder(f.inset(-0.5f), rad + 0.5f, Color::black(0), 0.75f, Color::black(gDark ? 0.85f : 0.16f));
    r.rectBorder(f.inset(0.5f), rad - 0.5f, Color::black(0), 1, Color::white(gDark ? 0.10f : 0.55f));
}

// Tahoe controls: a clearer lens than the Dock's (less frost, no white veil)
// so the content under a toolbar stays readable through it, a faint light
// tint that grows on hover.
GlassStyle controlGlass(bool hot) {
    GlassStyle g;
    g.tint = Color::white();
    g.tintAmount = hot ? 0.15f : 0.085f;
    g.saturation = 1.6f;
    g.brightness = 1.0f;
    g.frost = 0.5f;
    g.refract = 0.55f;
    g.chroma = 0.55f;
    g.veil = 0.02f;
    if (!gDark) {   // light: whitish capsules over the white page
        g.tintAmount = hot ? 0.62f : 0.48f;
        g.brightness = 1.03f;
        g.dark = false;
    }
    return g;
}

void glassControl(gfx::Renderer& r, const Rect& f, float radius, bool hot) {
    r.shadow(f.offset(0, 1.5f), radius, 7, Color::black(gDark ? 0.22f : 0.13f));
    // a lens over this window's own content, not a hole onto the desktop
    bool see = r.seeThrough();
    r.setSeeThrough(false);
    r.glass(f, radius, controlGlass(hot));
    r.setSeeThrough(see);
}

void popoverGlass(gfx::Renderer& r, const Rect& f, float rad) {
    r.captureBackdrop();
    r.shadow(f.offset(0, 8), rad, 24, Color::black(gDark ? 0.42f : 0.2f));
    GlassStyle g = menuGlass();
    g.tintAmount = gDark ? 0.6f : 0.7f;    // Tahoe: clearer than Sequoia's menus
    g.refract = 0.25f;      // a soft lens at the rim
    g.chroma = 0.3f;
    bool see = r.seeThrough();
    r.setSeeThrough(false);
    r.glass(f, rad, g);
    r.setSeeThrough(see);
    popoverBorder(r, f, rad);
}

void capsule(gfx::Renderer& r, const Rect& f, bool hot) { glassControl(r, f, f.h / 2, hot); }

void scrollEdge(gfx::Renderer& r, const Rect& f, Color bg, float floor) {
    // solid through the window's corner curve (content must not show outside
    // it), then a fade; drawn wider and taller under a clip so only the
    // top-right corner is rounded
    float solid = std::min(std::max(kWinR, f.h * 0.5f), f.h);
    r.pushClip({f.x, f.y, f.w, solid});
    r.rect({f.x - kWinR, f.y, f.w + kWinR, solid + kWinR}, kWinR, bg);
    r.popClip();
    if (f.h > solid) r.rectGradient({f.x, f.y + solid, f.w, f.h - solid}, 0, bg, Color{bg.r, bg.g, bg.b, bg.a * floor});
}

void toggleSwitch(gfx::Renderer& r, const Rect& f, bool on) {
    r.rect(f, f.h / 2, on ? kAccent : fg(0.16f));
    float d = f.h - 4;
    float x = on ? f.right() - d - 2 : f.x + 2;
    r.shadow({x, f.y + 2.5f, d, d}, d / 2, 3, Color::black(0.25f));
    r.rect({x, f.y + 2, d, d}, d / 2, Color::white());
}

// The Tahoe sidebar (WacOS tahoe::panel): see-through, frosted, light dark
// tint, a 1 px light rim fading from the top-left to the bottom-right and a
// 1 px dark line just outside.
void sidebarPanel(gfx::Renderer& r, const Rect& f, bool focused, bool seeThrough) {
    if (seeThrough) {
        // the compositor blurs what is behind the window: cut through the
        // window body under the panel, then only tint it
        r.erase(f, kSideR);
        if (gDark) r.rect(f, kSideR, Color{0.115f, 0.112f, 0.118f, focused ? 0.52f : 0.68f});
        else r.rect(f, kSideR, Color{0.955f, 0.955f, 0.965f, focused ? 0.6f : 0.76f});
    } else if (gDark) {
        // no compositor blur: an opaque panel of the average frosted tone
        r.rectGradient(f, kSideR, Color{0.200f, 0.192f, 0.196f, 1}, Color{0.168f, 0.162f, 0.168f, 1});
    } else {
        r.rectGradient(f, kSideR, Color::rgb(238, 238, 242), Color::rgb(228, 228, 233));
    }
    const float inner[4] = {0.34f, 0.08f, 0.05f, 0.22f};
    const float innerLight[4] = {0.9f, 0.45f, 0.3f, 0.7f};
    r.rimGradient(f, kSideR, 1, Color::white(), gDark ? inner : innerLight, 0.25f, 0.75f, true);
    r.rectBorder(f.inset(-1), kSideR + 1, Color::black(0), 1, Color::black(gDark ? 0.40f : 0.10f));
}

void windowShadow(gfx::Renderer& r, const Rect& f, bool focused) {
    float k = gDark ? 1 : 0.6f;   // lighter on a light window
    r.shadow(f.offset(0, 22), kWinR, 50, Color::black((focused ? 0.55f : 0.35f) * k));
    r.shadow(f.offset(0, 2), kWinR, 5, Color::black(0.35f * k));
}

void windowFrame(gfx::Renderer& r, const Rect& f, bool focused) {
    float px = 1.0f / r.scale();
    if (!gDark) {   // light: a soft grey contour, no inner rim
        r.rectBorder(f.inset(-px), kWinR + px, Color::black(0), px, Color::black(focused ? 0.22f : 0.16f));
        return;
    }
    r.rectBorder(f.inset(-px), kWinR + px, Color::black(0), px, Color::black(focused ? 0.85f : 0.6f));
    r.rim(f, kWinR, px, Color::white(), focused ? 0.26f : 0.16f, 0.06f);
}

float easeOut(float t) {
    t = std::clamp(t, 0.f, 1.f);
    return 1 - (1 - t) * (1 - t) * (1 - t);
}

std::string Icons::findDefault() {
    std::error_code ec;
    auto exeDir = std::filesystem::read_symlink("/proc/self/exe", ec).parent_path();
    for (auto cand : {std::filesystem::path("icons"), exeDir / ".." / "icons", exeDir / ".." / "share" / "sphereos" / "icons"})
        if (std::filesystem::is_directory(cand, ec)) return std::filesystem::absolute(cand, ec).lexically_normal().string();
    return {};
}

gfx::Texture Icons::themeIcon(gfx::Renderer& r, const std::string& file) const {
    if (dir_.empty() || file.empty()) return {};
    for (const char* set : {"tahoe", "tahoe-macosicons", "sequoia"}) {
        std::string p = dir_ + "/" + set + "/" + file + ".png";
        if (access(p.c_str(), R_OK) == 0) return r.loadImage(p);
    }
    return {};
}

std::string Icons::findSymbols() {
    std::error_code ec;
    if (const char* e = getenv("SPHERE_SYMBOLS"); e && *e) return e;
    auto exeDir = std::filesystem::read_symlink("/proc/self/exe", ec).parent_path();
    for (auto cand : {std::filesystem::path("data/symbols"), exeDir / ".." / "data" / "symbols",
                      exeDir / ".." / "share" / "sphereos" / "symbols"})
        if (std::filesystem::is_directory(cand, ec)) return std::filesystem::absolute(cand, ec).lexically_normal().string();
    return {};
}

void Icons::symbol(gfx::Renderer& r, const Rect& box, const std::string& name, Color c, int fallback) const {
    if (name.empty()) {
        if (fallback >= 0) r.icon(box, fallback, c);
        return;
    }
    float sc = r.scale();
    int pw = (int)std::lround(box.w * sc), ph = (int)std::lround(box.h * sc);
    auto draw = [&](const gfx::Texture& t) {
        // centred, snapped to physical pixels so thin strokes stay crisp
        float tw = t.w / sc, th = t.h / sc;
        float x = std::round((box.cx() - tw / 2) * sc) / sc, y = std::round((box.cy() - th / 2) * sc) / sc;
        r.mask({x, y, tw, th}, t.id, c);
    };
    bool mb = name.rfind("mb:", 0) == 0;
    if (pw > 0 && ph > 0) {
        // SphereOS Symbols (data/symbols, our own: tight viewBox, drawn to fit the box) first
        if (!mb && !symDir_.empty()) {
            std::string p = symDir_ + "/" + name + ".svg";
            if (access(p.c_str(), R_OK) == 0)
                if (gfx::Texture t = r.loadImage(p, pw, ph, true)) return draw(t);
        }
        // then the personal icons/: the SF Symbols export, the old hand-picked set, the menu bar set
        if (!dir_.empty()) {
            std::string p;
            if (mb) p = dir_ + "/menubar/" + name.substr(3) + ".svg";
            else
                for (const char* set : {"/symbols-original/", "/simbolos/"}) {
                    p = dir_ + set + name + ".svg";
                    if (access(p.c_str(), R_OK) == 0) break;
                }
            if (access(p.c_str(), R_OK) == 0)
                if (gfx::Texture t = mb ? r.loadImage(p, pw, ph, true) : r.loadSymbol(p, pw, ph)) return draw(t);
        }
    }
    if (fallback >= 0) r.icon(box, fallback, c);
}

void Icons::appIcon(gfx::Renderer& r, const Rect& f, int procId, const std::string& file) const {
    if (gfx::Texture t = themeIcon(r, file)) {
        // theme PNGs follow the macOS grid (squircle ~78.5 % of the canvas):
        // scale so the squircle matches the procedural tiles
        r.image(f.inset(-f.w * 0.06f), t.id, 0);
        return;
    }
    r.icon(f, procId);
}

} // namespace sphere
