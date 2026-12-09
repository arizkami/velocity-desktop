#pragma once
// SphereOS look: Golden Gate dark palette, glass materials, metrics and the
// small painters shared by the shell and the apps; icon-theme lookup.
#include "gfx/renderer.h"
#include <string>

namespace sphere {

// ---- palette (dark appearance)
constexpr Color kAccent = Color{0.04f, 0.42f, 0.92f, 1};    // controls, selection
constexpr Color kMenuAccent = Color::rgb(0, 100, 224);       // menu highlight
constexpr Color kInk = Color{0.96f, 0.96f, 0.97f, 1};
constexpr Color kInk2 = Color::white(0.50f);
constexpr Color kLine = Color::white(0.10f);
constexpr Color kHover = Color::white(0.08f);
constexpr Color kContent = Color{0.118f, 0.118f, 0.125f, 1};

// ---- metrics
// Window corner: 24 px continuous (squircle) curve, about macOS 26's
// toolbar-window radius.
constexpr float kWinR = 24;
// Tahoe sidebar: a glass panel floating 8 px inside the window.
constexpr float kSideInset = 8, kSideR = 18;
// Menus: 16 px corners, highlight 6 px in and concentric (16 - 6 = 10).
constexpr float kMenuR = 16, kMenuPad = 6, kMenuHiR = kMenuR - kMenuPad;
constexpr float kMenuBarH = 24;

// ---- materials
gfx::GlassStyle menuGlass();     // dark frosted popover
gfx::GlassStyle liquidGlass();   // Liquid Glass lens (dock, capsules)

// ---- painters
// thin dark outline + inner light hairline used by popovers
void popoverBorder(gfx::Renderer& r, const Rect& f, float rad);
// Liquid Glass toolbar capsule
void capsule(gfx::Renderer& r, const Rect& f);
// iOS-style switch
void toggleSwitch(gfx::Renderer& r, const Rect& f, bool on);
// Tahoe sidebar panel. With compositor blur (`see-through`) only a light
// tint is drawn so the blurred desktop shows; otherwise an opaque panel.
void sidebarPanel(gfx::Renderer& r, const Rect& f, bool focused, bool seeThrough);
// window outline: dark contour outside the corner, light rim inside
void windowFrame(gfx::Renderer& r, const Rect& f, bool focused);
void windowShadow(gfx::Renderer& r, const Rect& f, bool focused);

float easeOut(float t);

// ---- icon theme (icons/: tahoe/*.png app icons, symbols-original/ (or simbolos/) + menubar/ SVG symbols)
class Icons {
public:
    void setDir(const std::string& d) { dir_ = d; }
    const std::string& dir() const { return dir_; }
    // ./icons or <exe>/../icons, "" if none
    static std::string findDefault();

    gfx::Texture themeIcon(gfx::Renderer& r, const std::string& file) const;
    // Monochrome symbol (symbols-original/<name>.svg, else simbolos/<name>.svg, or menubar/<name>.svg with an
    // "mb:" prefix) fitted into box; else procedural glyph `fallback`.
    void symbol(gfx::Renderer& r, const Rect& box, const std::string& name, Color c, int fallback) const;
    // App icon from the theme, else procedural tile `procId`.
    void appIcon(gfx::Renderer& r, const Rect& f, int procId, const std::string& file) const;

private:
    std::string dir_;
};

} // namespace sphere
