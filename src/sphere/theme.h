#pragma once
// SphereOS look: Golden Gate dark palette, glass materials, metrics and the
// small painters shared by the shell and the apps; icon-theme lookup.
#include "gfx/renderer.h"
#include <string>

namespace sphere {

// ---- palette
// Light or dark appearance: org.gnome.desktop.interface color-scheme
// ("prefer-dark" = dark, anything else light, as Control Center's Dark Mode
// switch writes it); SPHERE_APPEARANCE=light|dark overrides it. The colours
// below are set by setDark() (App does it at start and when the setting changes).
constexpr Color kAccent = Color{0.04f, 0.42f, 0.92f, 1};    // controls, selection
constexpr Color kMenuAccent = Color::rgb(0, 100, 224);       // menu highlight
inline Color kInk = Color{0.96f, 0.96f, 0.97f, 1};            // text
inline Color kInk2 = Color::white(0.50f);                     // secondary text
inline Color kLine = Color::white(0.10f);                     // separators
inline Color kHover = Color::white(0.08f);                    // hover / selection fill
inline Color kContent = Color{0.118f, 0.118f, 0.125f, 1};     // window content
inline Color kGrouped = Color{0.118f, 0.118f, 0.125f, 1};     // Settings page behind the grouped boxes
inline Color kCard = Color::white(0.045f);                    // a grouped box
inline Color kField = Color::rgb(28, 28, 30);                 // text field
inline Color kRaised = Color::rgb(46, 46, 50);                // opaque sheet / panel fallback

bool isDark();
void setDark(bool dark);
// the appearance the settings ask for (gsettings / SPHERE_APPEARANCE)
bool wantDark();
// foreground at an opacity: white over dark, black (a little lighter) over light.
// For neutral fills, lines and text; content on the accent or on coloured tiles
// stays Color::white().
Color fg(float a);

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
// Liquid Glass for controls over app content (toolbar capsules, buttons, pop-ups)
gfx::GlassStyle controlGlass(bool hot = false);

// ---- painters
// thin dark outline + inner light hairline used by popovers
void popoverBorder(gfx::Renderer& r, const Rect& f, float rad);
// Liquid Glass toolbar capsule: a lens over what was drawn before the last
// r.captureBackdrop() (call it once before the toolbar), with a floating shadow.
void capsule(gfx::Renderer& r, const Rect& f, bool hot = false);
// Menu, pop-up, alert or sheet inside a window: frosted Liquid Glass over the
// window's own content (captures the backdrop itself), shadow and border.
void popoverGlass(gfx::Renderer& r, const Rect& f, float rad);
// Liquid Glass rounded control (buttons, pop-ups, fields) of any radius
void glassControl(gfx::Renderer& r, const Rect& f, float radius, bool hot = false);
// Tahoe scroll edge: content scrolling under a floating toolbar fades into
// the window's colour. f is the toolbar band (top of the window: its top-right
// corner is the window's); `floor` is how much of `bg` stays at the bottom.
void scrollEdge(gfx::Renderer& r, const Rect& f, Color bg, float floor = 0);
// iOS-style switch
void toggleSwitch(gfx::Renderer& r, const Rect& f, bool on);
// Tahoe sidebar panel. With compositor blur (`see-through`) only a light
// tint is drawn so the blurred desktop shows; otherwise an opaque panel.
void sidebarPanel(gfx::Renderer& r, const Rect& f, bool focused, bool seeThrough);
// window outline: dark contour outside the corner, light rim inside
void windowFrame(gfx::Renderer& r, const Rect& f, bool focused);
void windowShadow(gfx::Renderer& r, const Rect& f, bool focused);

float easeOut(float t);

// ---- icon theme: SphereOS Symbols (data/symbols, our own SVGs) and the personal icons/
// (tahoe/*.png app icons, symbols-original/ (or simbolos/) + menubar/ SVG symbols)
class Icons {
public:
    Icons() : symDir_(findSymbols()) {}
    void setDir(const std::string& d) { dir_ = d; }
    const std::string& dir() const { return dir_; }
    // ./icons or <exe>/../icons, "" if none
    static std::string findDefault();
    // $SPHERE_SYMBOLS, ./data/symbols, <exe>/../data/symbols or <exe>/../share/sphereos/symbols
    static std::string findSymbols();
    const std::string& symbolDir() const { return symDir_; }

    gfx::Texture themeIcon(gfx::Renderer& r, const std::string& file) const;
    // Monochrome symbol fitted into box: SphereOS Symbols <name>.svg, else the personal set
    // (symbols-original/, simbolos/, or menubar/<name>.svg with an "mb:" prefix); else procedural glyph `fallback`.
    // --no-icons drops only the personal set: the SphereOS Symbols are part of SphereDesktop.
    void symbol(gfx::Renderer& r, const Rect& box, const std::string& name, Color c, int fallback) const;
    // App icon from the theme, else procedural tile `procId`.
    void appIcon(gfx::Renderer& r, const Rect& f, int procId, const std::string& file) const;

private:
    std::string dir_, symDir_;
};

} // namespace sphere
