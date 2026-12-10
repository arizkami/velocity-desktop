#pragma once
// Base class of a SphereOS app: one client-side-decorated window (squircle
// corners, shadow in transparent margins, traffic lights, Golden Gate
// frame), Yoga-built content, and the link to sphere-shell for the global
// menu bar, focus, notifications and settings.
#include "gfx/renderer.h"
#include "platform/wayland.h"
#include "sphere/i18n.h"
#include "sphere/ipc.h"
#include "sphere/settings.h"
#include "sphere/theme.h"
#include "text/text.h"
#include "ui/layout.h"

#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace sphere {

// ------------------------------------------------------------ app registry
struct AppDesc {
    const char* id;        // "files" -> binary sphere-files, app_id org.sphere.files
    const char* name;
    int procIcon;          // procedural fallback icon (icon_fs.glsl)
    const char* iconFile;  // icon theme file
};
const std::vector<AppDesc>& knownApps();
const AppDesc* findApp(const std::string& id);
// Starts sphere-<id> (next to this executable, else from $PATH), detached.
// `token` is passed as XDG_ACTIVATION_TOKEN so the new window may take focus.
bool launch(const std::string& id, const std::vector<std::string>& args = {}, const std::string& token = "");

// ------------------------------------------------------------------- menus
struct MenuEntry {
    std::string label, shortcut;
    int action = 0;             // 0 = none
    bool separator = false, disabled = false;
    bool checked = false;       // ✓ in the left gutter (also sent over IPC)
    bool header = false;        // small grey section title (shell menus)
    // shell menus only (not sent over IPC): a round symbol badge on the left
    // (Wi-Fi networks: wifi.1 / wifi.2 / wifi by strength), blue when on,
    // and a small symbol on the right (lock.fill for secured networks)
    std::string icon, trailing;
    bool iconOn = false;
};
struct Menu {
    std::string title;
    std::vector<MenuEntry> items;
};
inline MenuEntry separator() { return {"", "", 0, true}; }

// Encodes menus as IPC fields: title, then per item "label\x1fshortcut\x1faction\x1fflags".
Msg encodeMenus(const std::vector<Menu>& menus);
std::vector<Menu> decodeMenus(const Msg& m, size_t first);

// Actions handled by App itself (apps use ids below 1000).
enum BaseAction { ActAbout = 1000, ActSettings, ActHide, ActQuit, ActMinimize, ActZoom, ActClose };

// --------------------------------------------------------------------- App
class App {
public:
    explicit App(const AppDesc& desc, int width, int height);
    // smallest size the window may be resized to (before run())
    void setMinSize(int w, int h) { minW_ = w; minH_ = h; }
    virtual ~App() = default;
    int run(int argc, char** argv);

protected:
    // Builds the window content into `root` (sized to the window).
    virtual void build(ui::Node& root, bool focused) = 0;
    // Traffic lights: toolbar windows put them at (26, 26), title-bar-only
    // windows at (20, titleBarH / 2).
    virtual bool toolbarWindow() const { return true; }
    virtual float titleBarH() const { return 38; }
    virtual void started(const std::vector<std::string>& args) {}
    virtual void click(const std::string& hit, bool dbl) {}
    virtual void drag(float x, float y) {}         // pointer motion with the button held
    virtual void release() {}
    virtual bool key(const platform::InputEvent& e) { return false; }
    virtual void scroll(const std::string& hit, float dy) {}
    virtual void tick() {}
    // Menus between the app menu and Window (File, Edit, View, Go...).
    virtual std::vector<Menu> menus() { return {}; }
    virtual void action(int id) {}
    virtual void settingsChanged() {}
    // the user-interface language changed (sphere/i18n.h); settingsChanged() and a redraw follow.
    // Text built with tr() at draw time needs nothing here; text kept from before does.
    virtual void languageChanged() {}
    // Ctrl+letter goes to key() as it is (a terminal's ^W, ^H, ^Q...), not as ⌘ shortcuts:
    // only Super is ⌘ then
    virtual bool wantsCtrlKeys() const { return false; }
    // every pointer event first (window coordinates); true = handled here (the window's own
    // buttons, title bar and resize edges never see it)
    virtual bool pointer(const platform::InputEvent& e) { return false; }
    // Drag and drop onto the window. dragOver: a drag is at (o.x, o.y) (window coordinates): what would a
    // drop there do? (no actions = not here). dragLeave: it went away (also right after a drop). drop: the
    // data in the mime type dragOver asked for, and the action the two sides settled on (DndCopy / DndMove).
    virtual platform::DropAnswer dragOver(const platform::DragOffer& o) { return {}; }
    virtual void dragLeave() {}
    virtual void drop(float x, float y, uint32_t action, const std::string& mime, const std::string& data) {}

    // helpers
    gfx::Renderer& r() { return r_; }
    text::TextSystem& ts() { return ts_; }
    ui::Layout& layout() { return layout_; }
    const Icons& icons() const { return icons_; }
    Settings& settings() { return settings_; }
    // after changing settings(): save and tell the shell
    void saveSettings();
    const std::string& hover() const { return hover_; }
    bool focused() const;
    bool seeThrough() const { return seeThrough_; }
    float mouseX() const { return mx_; }
    float mouseY() const { return my_; }
    Rect window() const { return win_; }
    float now() const;
    void redraw();
    void animate() { animating_ = true; }
    void quit();
    void setTitle(const std::string& t);
    void notify(const std::string& title, const std::string& body);
    void openApp(const std::string& id, const std::string& arg = "");
    // an xdg-activation token for the latest input (so what it launches may take focus); "" if none
    void withToken(std::function<void(std::string)> done);
    // call `cb` (on the UI thread) whenever fd is readable
    void watchFd(int fd, std::function<void()> cb);
    void unwatchFd(int fd);
    // the clipboard (text)
    void copyText(const std::string& s);
    void pasteText(std::function<void(std::string)> done);
    void setPointerCursor(const char* name);   // "text", "default", "pointer"...
    // Drags `data` (mime type -> bytes) out of the window; call from drag(), while the button is held.
    // The pointer carries a w x h picture of it, held at (hotX, hotY): paint draws it into the box it gets
    // (window coordinates, on a transparent background); none if paint is empty. done gets what the
    // target did (DndCopy / DndMove), DndNone if it was dropped nowhere. No release() follows.
    bool startDrag(std::vector<std::pair<std::string, std::string>> data, uint32_t actions, float w, float h, float hotX,
                   float hotY, const std::function<void(const Rect&)>& paint, std::function<void(uint32_t)> done);
    bool dragging() const { return dpy_.dragging(); }
    std::string hitAt(float x, float y) const;   // the hit id under (x, y) in the last frame
    // modifiers of the latest pointer button press (shift-click, ⌘-click)
    bool clickShift() const { return clickShift_; }
    bool clickCmd() const { return clickCmd_; }
    void symbol(const Rect& box, const std::string& name, Color c, int fallback) { icons_.symbol(r_, box, name, c, fallback); }
    gfx::Texture themeIcon(const std::string& file) { return icons_.themeIcon(r_, file); }
    const AppDesc& desc() const { return desc_; }

private:
    void render();
    void input(const platform::InputEvent& e);
    void trafficLights(ui::Node& root, bool focused);
    uint32_t edgeAt(float x, float y) const;
    void baseAction(int id);
    void connectShell();
    void shellMessage(const Msg& m);
    void syncShell();
    void loadScript(const std::string& s);

    AppDesc desc_;
    int initW_, initH_;
    int minW_ = 420, minH_ = 260;
    platform::Display dpy_;
    platform::Surface* surf_ = nullptr;
    gfx::Renderer r_;
    text::TextSystem ts_;
    ui::Layout layout_;
    Icons icons_;
    Settings settings_;
    IpcConn shell_;
    std::string sentMenus_, title_;
    bool titleIsName_ = true;   // the title is the app's name (so it follows the language)
    bool sentFocus_ = false, helloSent_ = false;
    float lastAppearance_ = 0, lastConnectTry_ = -10;

    Rect win_;
    std::vector<ui::Hit> hits_, lastHits_;
    std::string hover_, pressHit_, lastClickId_;
    float lastClickTime_ = -10;
    float mx_ = -1, my_ = -1;
    bool buttonDown_ = false, animating_ = false, seeThrough_ = false;
    bool clickShift_ = false, clickCmd_ = false;
    std::chrono::steady_clock::time_point t0_ = std::chrono::steady_clock::now();

    // headless testing
    std::string shotPath_;
    std::string snapPath_;      // Mission Control asked for a picture of the window
    int shotFrames_ = -1, frameCount_ = 0;
    bool shotOnDesktop_ = true;
    std::vector<platform::InputEvent> script_;
};

} // namespace sphere
