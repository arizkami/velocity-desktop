// sphere-compositor: the SphereOS Wayland compositor (wlroots 0.19, scene graph).
// Milestone 1/2 of docs/compositor-plan.md: windows, layer-shell for sphere-shell, input,
// the protocols the shell and tools use, and Golden Gate frames (traffic lights) for apps that
// let the compositor draw their titlebar.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <chrono>
#include <functional>
#include <list>
#include <map>
#include <string>
#include <vector>
#include <unistd.h>
#include "wlr.h"

namespace sc {

// A wl_listener that runs a lambda; removed when it goes out of scope.
struct Hook {
    wl_listener l{};
    std::function<void(void*)> fn;
    Hook() {
        wl_list_init(&l.link);
        l.notify = [](wl_listener* l, void* d) { reinterpret_cast<Hook*>(l)->fn(d); };
    }
    Hook(const Hook&) = delete;
    Hook& operator=(const Hook&) = delete;
    ~Hook() { off(); }
    void on(wl_signal* s, std::function<void(void*)> f) {
        off();
        fn = std::move(f);
        wl_signal_add(s, &l);
    }
    // runs before the listeners already there (e.g. before wlr_scene hides a surface on unmap)
    void onFirst(wl_signal* s, std::function<void(void*)> f) {
        off();
        fn = std::move(f);
        wl_list_insert(&s->listener_list, &l.link);
    }
    void off() {
        wl_list_remove(&l.link);
        wl_list_init(&l.link);
    }
};

struct Server;
struct View;
struct BlurSurf;
struct BlurGL;
struct Anim;
struct Overview;
struct Shot;

// scene nodes point back at what they belong to (node->data)
enum class Kind { View, Layer, Deco, Unmanaged };
struct Tagged { Kind kind; };

struct Output {
    Server* s;
    wlr_output* out;
    wlr_scene_output* so = nullptr;
    wlr_box full{}, usable{};                // layout coordinates, as of the last arrangeLayers
    bool builtin = false;                    // a laptop panel (eDP / LVDS / DSI)
    Hook frame, requestState, destroy, soDestroy;
    bool active() const;                     // enabled and in the layout
    void place(bool hasPos, int x, int y);   // into the layout (and a scene output for it)
    Output(Server* s, wlr_output* o);
    ~Output();
};

struct LayerSurf : Tagged {
    Server* s;
    wlr_layer_surface_v1* ls;
    wlr_scene_layer_surface_v1* scene = nullptr;   // null: refused in the constructor (no screen for it)
    wlr_scene_tree* popups = nullptr;               // its popups, above every layer
    bool mapped = false;
    bool autoOutput = false;    // the client named no screen: it lives on the main display (and follows it)
    Hook map, unmap, commit, destroy, newPopup;
    LayerSurf(Server* s, wlr_layer_surface_v1* ls);
    ~LayerSurf();
};

// ~/.config/sphereos/displays.conf (System Settings > Displays, sphere-displays): one line per connector,
//   HDMI-A-1 mode=2560x1440@144 scale=1.25 transform=normal pos=1440,0 main=yes enabled=yes
struct DisplayPrefs {
    int w = 0, h = 0, hz = 0;
    double scale = 0;
    int transform = -1;
    bool hasPos = false;
    int x = 0, y = 0;
    bool enabled = true, main = false;
};

// ---- window frame (deco.cpp)
// Apps that draw their own titlebar buttons (Electron: Claude, ...) get the traffic lights drawn over
// theirs, from a rule: window-rules in ~/.config/sphereos or $PREFIX/share/sphereos.
struct CsdRule {
    std::string appId;
    std::vector<wlr_box> covers;             // window-local areas of the app's own buttons, painted over
    double lightX = 20, lightY = 14;         // first light's centre
    int sampleX = -1, sampleY = -1;          // the titlebar colour is read from the app's pixels here
    uint32_t bg = 0;
    bool hasBg = false;
};

struct Deco : Tagged {
    View* v = nullptr;
    wlr_scene_tree* tree = nullptr;          // shadow + titlebar, below the content
    wlr_scene_buffer* bar = nullptr;
    wlr_scene_buffer* shadow[8] = {};
    int w = 0, fh = 0;                       // drawn for this frame size / state
    bool active = false;
    bool barActive = false, shadowActive = false, shadowMax = false;
    int barHover = -2, barPressed = -2;
    int hover = -1, pressed = -1;            // traffic light under the pointer / held: 0 close 1 min 2 zoom
    float scale = 0;
    std::string title;
    // over an app's own buttons (rule set): drawn above the content
    const CsdRule* rule = nullptr;
    wlr_scene_tree* overTree = nullptr;
    wlr_scene_buffer* over = nullptr;
    uint32_t overBg = 0, overDrawnBg = 1;
    bool overDrawnActive = false;
    int overHover = -2, overPressed = -2;
    float overScale = 0;
    std::chrono::steady_clock::time_point lastSample{};
    void create(View* view);
    void raiseOver();                        // keep the overlay above the app's surface
    void update();                           // redraw if size / state / title changed
    void destroy();
    int buttonAt(double lx, double ly) const; // -1 or the light at that frame-local point
};

struct View : Tagged {
    Server* s;
    wlr_xdg_toplevel* xdg = nullptr;
    wlr_xwayland_surface* xw = nullptr;
    wlr_scene_tree* tree = nullptr;          // at the frame's top-left (titlebar included)
    wlr_scene_tree* content = nullptr;
    Deco deco;
    bool ssd = false;                        // the compositor draws the titlebar
    wlr_xdg_toplevel_decoration_v1* xdgDeco = nullptr;
    int x = 0, y = 0;                        // frame top-left, layout coordinates
    bool mapped = false, maximized = false, fullscreen = false, minimized = false, placed = false;
    wlr_box restore{};                       // content box before zoom / full screen
    wlr_foreign_toplevel_handle_v1* ftl = nullptr;
    Output* lastOutput = nullptr;
    Hook map, unmap, commit, destroy, reqMove, reqResize, reqMax, reqFull, reqMin, setTitle, setAppId,
        newPopup, decoMode, decoDestroy;
    Hook xAssociate, xDissociate, xConfigure, xActivate, xClose, xSetClass, xSetDecorations, xSetGeometry;
    Hook fActivate, fClose, fMin, fMax, fFull, fDestroy, fRect;
    // anim.cpp
    bool pendingOpen = false;                // mapped, hidden until its open animation starts
    double mappedAt = 0;
    wlr_box requested{};                     // last content box asked for (setContent)
    wlr_box icon{};                          // its Dock icon (foreign-toplevel set_rectangle), layout coords
    wlr_box outBox{};                        // the work area of the screen it was last on (rescue after unplug)

    wlr_surface* surface() const;
    std::string title() const;
    std::string appId() const;
    int titleH() const;                      // titlebar height (0 without one)
    wlr_box geo() const;                     // the content's own size (xdg window geometry)
    wlr_box contentBox() const;              // content in layout coordinates
    wlr_box frameBox() const;                // titlebar + content
    void moveTo(int nx, int ny);             // frame top-left
    void setContent(const wlr_box& b);       // ask for this content box (layout coordinates)
    void setActivated(bool on);
    void setMaximized(bool on);
    void setFullscreen(bool on);
    void setMinimized(bool on);
    void close();
    void updateForeign();
    void updateOutput();
    void place();
    void sync();                             // content position + frame after a commit
    void onMap();
    void onUnmap();
};

struct Unmanaged : Tagged {                  // X11 override-redirect windows (menus, tooltips)
    Server* s;
    wlr_xwayland_surface* xw;
    wlr_scene_tree* tree = nullptr;
    Hook associate, dissociate, map, unmap, configure, setGeometry, destroy;
    Unmanaged(Server* s, wlr_xwayland_surface* xw);
    ~Unmanaged();
};

struct Keyboard {
    Server* s;
    wlr_keyboard* kb;
    Hook modifiers, key, destroy;
    bool own = false;   // a real keyboard with the session's layouts (not a virtual one)
};

struct Binding {
    uint32_t mods = 0;
    xkb_keysym_t sym = 0;
    bool onRelease = false;
    std::string action, arg;
};

enum class CursorMode { Passthrough, Move, Resize, DecoButton };

struct Server {
    wl_display* dpy;
    wl_event_loop* loop;
    wlr_backend* backend;
    wlr_session* session = nullptr;
    wlr_renderer* renderer = nullptr;
    wlr_allocator* allocator;
    wlr_compositor* compositor;
    wlr_scene* scene;
    wlr_scene_output_layout* sceneLayout;
    wlr_output_layout* layout;
    // stacking, bottom to top
    wlr_scene_tree *lBackground, *lBottom, *lViews, *lAnim, *lOverview, *lTop, *lFull, *lOverlay, *lPopups, *lUnmanaged, *lDrag;
    std::list<Output*> outputs;
    std::list<View*> views;                  // front = top
    std::list<LayerSurf*> layers;

    wlr_xdg_shell* xdgShell;
    wlr_layer_shell_v1* layerShell;
    wlr_xdg_decoration_manager_v1* xdgDecoMgr;
    wlr_server_decoration_manager* kdeDecoMgr;
    wlr_foreign_toplevel_manager_v1* ftlMgr;
    wlr_xdg_activation_v1* activation;
    wlr_output_manager_v1* outputMgr;
    wlr_idle_notifier_v1* idle;
    wlr_idle_inhibit_manager_v1* idleInhibit;
    wlr_cursor_shape_manager_v1* cursorShape;
    wlr_gamma_control_manager_v1* gamma;
    wlr_relative_pointer_manager_v1* relPointer;
    wlr_xwayland* xwayland = nullptr;

    wlr_seat* seat;
    wlr_cursor* cursor;
    wlr_xcursor_manager* xcursor;
    std::list<Keyboard*> keyboards;
    CursorMode mode = CursorMode::Passthrough;
    View* grabView = nullptr;
    double grabX = 0, grabY = 0;
    wlr_box grabBox{};
    uint32_t resizeEdges = 0;
    std::string cursorName;
    LayerSurf* layerFocus = nullptr;          // a layer surface that holds the keyboard
    View* focused = nullptr;
    bool superAlone = false;
    uint32_t lastClickMs = 0;
    View* lastClickView = nullptr;
    std::vector<Binding> bindings;
    bool dark = true;
    std::vector<CsdRule> csdRules;
    void loadRules();
    const CsdRule* ruleFor(const std::string& appId) const;

    Hook newOutput, newXdgToplevel, newXdgPopup, newLayer, newInput, newXdgDeco, outApply, outTest, layoutChange,
        reqActivate, reqCursor, reqSetSel, reqSetPrimary, reqStartDrag, startDrag, dragIconGone, cursorMotion, cursorMotionAbs,
        cursorButton, cursorAxis, cursorFrame, reqShape, newVKeyboard, newVPointer, setGamma, newInhibitor, xReady, xNewSurface, newKdeDeco;
    int inhibitors = 0;

    // blur.cpp: ext-background-effect-v1, a blurred copy of what is behind a surface
    std::list<BlurSurf*> blurs;
    std::vector<wl_resource*> blurManagers;   // bound managers: told when blur goes away (lite)
    bool blurForced = false;                  // SPHERE_GRAPHICS=full: never turned off for speed
    float blurBudgetMs = 8;                   // SPHERE_BLUR_BUDGET_MS: a frame's blur may cost this
    std::vector<float> blurCost;              // recent measured frames (ms)
    int blurFrames = 0;
    std::string gpuName;
    std::vector<wlr_texture*> tempTextures;
    BlurGL* blurGL = nullptr;
    float blurSigma = 14;                     // logical px
    float blurSaturation = 1.6f;
    void setupBlur();
    void updateBlur();

    // anim.cpp: window animations on snapshots (wlr_scene cannot scale a live tree)
    std::list<Anim*> anims;
    void tickAnims();
    void animOpen(View* v);                  // from onMap: shown on the next frame, growing in
    void animClose(View* v);                 // from onUnmap, before the tree goes
    void animZoom(View* v, const wlr_box& fromFrame, const wlr_box& toFrame);
    void animMinimize(View* v, bool on);     // genie into / out of its Dock icon
    // the window as the Dock shows it while minimised: <minimizedDir>/<seq>-<app id>.png
    std::string minimizedDir;
    void saveMinimizedPicture(View* v);
    void endAnims(View* v, bool reveal);     // stop v's animations now
    bool animating(View* v) const;

    // the window's frame (titlebar + content, no shadow) as a new buffer at the screen's scale,
    // at most maxSide pixels a side (0: full size); null if it has nothing drawn
    wlr_buffer* framePicture(View* v, int maxSide, int* bw = nullptr, int* bh = nullptr);

    // overview.cpp: Mission Control (every window side by side) and the window switcher (Alt-Tab)
    Overview* ov = nullptr;
    void missionControl(int want);           // -1 toggle, 0 leave, 1 enter
    void switcher(bool backward);            // Alt-Tab: show it, or step to the next / previous window
    bool overviewKey(uint32_t mods, xkb_keysym_t sym, bool pressed);   // true: the key is used up
    void overviewModifiers(uint32_t mods);   // the switcher picks its window when Alt goes up
    bool overviewMotion();                   // true: the pointer is the overview's
    bool overviewButton(bool press);
    void tickOverview();
    void overviewForget(View* v);            // v unmapped or went away
    void overviewMapped(View* v);            // a new window: Mission Control steps aside
    void overviewScreensChanged();           // a screen came, went or moved: leave it

    // screenshot.cpp: Super-Shift-3 / 4 / 5 (screen, a portion or a window; the bar)
    Shot* shot = nullptr;
    void screenshot(const std::string& how);   // "screen", "area", "window", "" (the bar)
    bool shotKey(uint32_t mods, xkb_keysym_t sym, bool pressed);   // true: the key is used up
    bool shotMotion();                       // true: the pointer is the screenshot's
    bool shotButton(bool press);
    void shotForget(View* v);
    void shotScreensChanged();

    // main.cpp
    void spawn(const std::string& cmd);
    // graphics: "full" (GLES2 + blur) or "lite" (GLES2 over EGL, or whatever wlroots could start,
    // no backdrop blur, no motion blur), for GPUs that can't keep up. SPHERE_GRAPHICS=auto|full|lite;
    // auto probes the GPU at start and watches what blur costs (blur.cpp). Clients learn it from
    // SPHERE_GRAPHICS in their environment (started after the probe) and, when it changes while they run,
    // from ext-background-effect's capabilities going to none.
    bool lite = false;
    std::string liteWhy;
    void chooseGraphics();
    void goLite(const std::string& why);     // at run time too: blur off, clients told
    // output.cpp: several screens. The main display holds the menu bar and the Dock (layer surfaces
    // that name no screen); windows of a screen that goes away or is turned off move to it.
    void setupOutputs();
    void arrangeLayers(Output* o);
    void arrangeAll();
    void updateOutputConfig();
    void outputsChanged();                   // after the layout changed: windows follow / are rescued
    Output* outputAt(double lx, double ly);
    Output* primaryOutput();                 // the screen under the pointer (new windows open there)
    Output* mainOutput();                    // the main display (displays.conf main=yes, else built-in, else first)
    Output* outputNear(Output* from, int dir);   // dir 0 left, 1 right, 2 up, 3 down, 4 next (cycles)
    void moveToOutput(View* v, Output* to);
    std::map<std::string, DisplayPrefs> displayPrefs;
    std::string mainName;                    // connector of the main display ("" = automatic)
    void loadDisplayPrefs();
    float maxScale();
    // view.cpp
    void setupShell();
    void focusView(View* v, bool raise = true);
    void focusTop();
    void focusLayer(LayerSurf* l);
    View* viewFor(wlr_surface* surface);
    void cycle(bool backward);
    // input.cpp
    void setupInput();
    void loadBindings(const std::string& path);
    bool runBinding(uint32_t mods, xkb_keysym_t sym, bool release);
    // keyboard layouts: $XDG_RUNTIME_DIR/sphere-compositor-<socket>.layout says which is active
    // (first line its index, then one "code<TAB>name" line per layout); writing "layout N" or
    // "layout next" to the .ctl FIFO next to it switches (the menu bar's input menu)
    std::string layoutFile, ctlPath;
    int ctlFd = -1, layoutShown = -1;
    void setupControl(const char* socket);   // also sets minimizedDir (emptied)
    void layoutChanged(wlr_keyboard* from);
    void publishLayout(int group);
    void setLayout(int index);   // -1: the next one
    // "key ctrl+shift+z" on the FIFO: that shortcut, typed into the focused window (the menu bar's
    // Edit / View menus for apps that do not export their own)
    void sendShortcut(const std::string& combo);
    // org_kde_kwin_appmenu (appmenu.cpp): apps' dbusmenu addresses, for the shell
    std::string appmenuFile;
    void setupAppmenu();
    void runAction(const std::string& action, const std::string& arg);
    void processMotion(uint32_t timeMs);
    void beginMove(View* v);
    void beginResize(View* v, uint32_t edges);
    void setCursor(const char* name);
    void pointerRefocus();
    void dragModifiers(uint32_t mods);   // Option / Shift during a drag: copy or move
    wlr_scene_tree* dragIcon = nullptr;  // the drag icon on lDrag, while there is one
};

// lite graphics (no motion blur either); set by Server::goLite
extern bool gLiteGraphics;

// scene helpers
struct SceneItem {
    wlr_scene_node* n;
    int x, y, w, h;                          // layout coordinates
};
// blur.cpp: what the scene draws, bottom to top, up to `stop` (rootEvenIfHidden: walk a disabled root)
bool sceneWalk(wlr_scene_node* n, int ox, int oy, wlr_scene_node* stop, std::vector<SceneItem>& out,
               bool rootEvenIfHidden = false);
void sceneRender(Server* s, wlr_render_pass* pass, const std::vector<SceneItem>& items, int ox, int oy, float kx, float ky);
void dropTempTextures(Server* s);           // after the pass that used sceneRender was submitted
const wlr_drm_format* argbFormat(Server* s);
Tagged* tagAt(Server* s, double lx, double ly, wlr_surface** surface, double* sx, double* sy, wlr_scene_node** node);

} // namespace sc
