#include "sphere/theme.h"
#include <cmath>
#include <filesystem>
#include <unistd.h>

namespace sphere {

using gfx::GlassStyle;

// WacOS's frosted glass: Gaussian sigma 16 + vibrancy 1.65, a warm charcoal
// tint, dark contour + light rim.
GlassStyle menuGlass() {
    GlassStyle g;
    g.tint = Color{0.17f, 0.165f, 0.165f, 1};
    g.tintAmount = 0.74f;
    g.saturation = 1.65f;
    g.brightness = 0.85f;
    g.frost = 1;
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
    return g;
}

void popoverBorder(gfx::Renderer& r, const Rect& f, float rad) {
    r.rectBorder(f.inset(-0.5f), rad + 0.5f, Color::black(0), 0.75f, Color::black(0.85f));
    r.rectBorder(f.inset(0.5f), rad - 0.5f, Color::black(0), 1, Color::white(0.10f));
}

void capsule(gfx::Renderer& r, const Rect& f) {
    float rad = f.h / 2;
    for (int i = 1; i <= 3; i++) r.shadow(f.offset(0, i * 1.f), rad, i * 3.f, Color::black(0.06f));
    r.rect(f, rad, Color::white(0.075f));
    r.rectBorder(f, rad, Color::black(0), 0.6f, Color::white(0.08f));
    r.pushClip({f.x, f.y, f.w, f.h * 0.5f});
    r.rectBorder(f, rad, Color::black(0), 0.6f, Color::white(0.14f));
    r.popClip();
}

void toggleSwitch(gfx::Renderer& r, const Rect& f, bool on) {
    r.rect(f, f.h / 2, on ? kAccent : Color::white(0.16f));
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
        // the compositor blurs what is behind the window; only tint it
        r.rect(f, kSideR, Color{0.115f, 0.112f, 0.118f, focused ? 0.52f : 0.68f});
    } else {
        // no compositor blur: an opaque panel of the average frosted tone
        r.rectGradient(f, kSideR, Color{0.200f, 0.192f, 0.196f, 1}, Color{0.168f, 0.162f, 0.168f, 1});
    }
    const float inner[4] = {0.34f, 0.08f, 0.05f, 0.22f};
    r.rimGradient(f, kSideR, 1, Color::white(), inner, 0.25f, 0.75f, true);
    r.rectBorder(f.inset(-1), kSideR + 1, Color::black(0), 1, Color::black(0.40f));
}

void windowShadow(gfx::Renderer& r, const Rect& f, bool focused) {
    r.shadow(f.offset(0, 22), kWinR, 50, Color::black(focused ? 0.55f : 0.35f));
    r.shadow(f.offset(0, 2), kWinR, 5, Color::black(0.35f));
}

void windowFrame(gfx::Renderer& r, const Rect& f, bool focused) {
    float px = 1.0f / r.scale();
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

void Icons::symbol(gfx::Renderer& r, const Rect& box, const std::string& name, Color c, int fallback) const {
    if (!dir_.empty() && !name.empty()) {
        // the full SF Symbols export first, the old hand-picked set second
        bool mb = name.rfind("mb:", 0) == 0;
        std::string p;
        if (mb) p = dir_ + "/menubar/" + name.substr(3) + ".svg";
        else
            for (const char* set : {"/symbols-original/", "/simbolos/"}) {
                p = dir_ + set + name + ".svg";
                if (access(p.c_str(), R_OK) == 0) break;
            }
        float sc = r.scale();
        int pw = (int)std::lround(box.w * sc), ph = (int)std::lround(box.h * sc);
        if (pw > 0 && ph > 0 && access(p.c_str(), R_OK) == 0) {
            if (gfx::Texture t = mb ? r.loadImage(p, pw, ph, true) : r.loadSymbol(p, pw, ph)) {
                // centred, snapped to physical pixels so thin strokes stay crisp
                float tw = t.w / sc, th = t.h / sc;
                float x = std::round((box.cx() - tw / 2) * sc) / sc, y = std::round((box.cy() - th / 2) * sc) / sc;
                r.mask({x, y, tw, th}, t.id, c);
                return;
            }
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
