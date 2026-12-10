#pragma once
// Wayland client layer shared by the shell and the apps: one connection with
// one EGL/GLES3 context, and any number of surfaces, each an xdg toplevel
// (fullscreen, or a client-side-decorated window with see-through shadow
// margins) or a wlr-layer-shell surface (menu bar, dock, wallpaper...).
// Started by Weston as its shell client ([shell] client=), layer surfaces are
// mapped onto weston_desktop_shell instead: the background layer becomes
// Weston's background, the first top-anchored surface its panel, and the
// others subsurfaces of the panel (so they stay above windows).
#include "gfx/types.h"
#include <EGL/egl.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct wl_display; struct wl_registry; struct wl_compositor; struct wl_surface; struct wl_region;
struct wl_seat; struct wl_pointer; struct wl_keyboard; struct wl_shm; struct wl_output;
struct wl_callback; struct wl_egl_window; struct wl_cursor_theme; struct wl_buffer;
struct wl_subcompositor; struct wl_subsurface; struct weston_desktop_shell;
struct xdg_wm_base; struct xdg_surface; struct xdg_toplevel;
struct zwlr_layer_shell_v1; struct zwlr_layer_surface_v1;
struct xdg_activation_v1; struct ext_background_effect_manager_v1; struct ext_background_effect_surface_v1;
struct xkb_context; struct xkb_keymap; struct xkb_state;
struct zwlr_foreign_toplevel_manager_v1; struct zwlr_foreign_toplevel_handle_v1;
struct wl_data_device_manager; struct wl_data_device; struct wl_data_offer; struct wl_data_source;

namespace platform {

enum class EventType { Motion, Button, Scroll, Key, Leave };

struct InputEvent {
    EventType type;
    float x = 0, y = 0;          // logical px, surface-local
    uint32_t button = 0;         // linux/input-event-codes.h (BTN_LEFT = 0x110)
    bool pressed = false;
    float scroll = 0;
    uint32_t keysym = 0;
    uint32_t utf32 = 0;
    uint32_t latin = 0;          // the key's symbol in the first layout (Ctrl+C on a Thai layout is still C)
    bool ctrl = false, alt = false, shift = false, super = false;
};

enum class Role { Fullscreen, Toplevel, Layer };
enum class Layer { Background = 0, Bottom = 1, Top = 2, Overlay = 3 };
enum Anchor : uint32_t { AnchorTop = 1, AnchorBottom = 2, AnchorLeft = 4, AnchorRight = 8,
                         AnchorAll = 15 };
// xdg_toplevel resize edges
enum Edge : uint32_t { EdgeNone = 0, EdgeTop = 1, EdgeBottom = 2, EdgeLeft = 4, EdgeTopLeft = 5,
                       EdgeBottomLeft = 6, EdgeRight = 8, EdgeTopRight = 9, EdgeBottomRight = 10 };

struct SurfaceConfig {
    Role role = Role::Toplevel;
    std::string title, appId = "org.sphere.app";
    // Toplevel: content size (the window geometry, without margins).
    // Layer: requested size, 0 = stretch between opposite anchors.
    int width = 800, height = 600;
    int minW = 0, minH = 0;
    // Toplevel: transparent margins around the window for its shadow.
    float marginL = 0, marginT = 0, marginR = 0, marginB = 0;
    // Layer
    Layer layer = Layer::Top;
    uint32_t anchor = 0;
    int exclusive = 0;           // exclusive zone (-1 = ignore others' zones)
    int keyboard = 0;            // 0 none, 1 exclusive, 2 on demand
    std::string ns = "sphere";
    // Layer: on this screen (Display::outputs()); null = the compositor's choice (sphere-compositor:
    // the main display, and it follows the main display when that changes)
    wl_output* output = nullptr;
};

// A screen, as wl_output describes it (version 4: its connector name)
struct OutputInfo {
    uint32_t global = 0;
    wl_output* output = nullptr;
    std::string name, description;   // "HDMI-A-1", "Dell Inc. U2720Q"
    int width = 0, height = 0;       // current mode, physical px
    int scale = 1;
    bool ready = false;              // got its first done
};

// ---- drag and drop
enum DndAction : uint32_t { DndNone = 0, DndCopy = 1, DndMove = 2 };   // wl_data_device_manager.dnd_action
// What a drag that is over one of our surfaces carries.
struct DragOffer {
    float x = 0, y = 0;                  // surface-local, logical px
    std::vector<std::string> mimes;
    uint32_t sourceActions = 0;          // DndCopy | DndMove the source allows
    bool fromUs = false;                 // started by this process (maybe from this very surface)
};
// The answer to it at this spot: no actions (or no mime) = can't drop here.
struct DropAnswer {
    uint32_t actions = DndNone, preferred = DndNone;
    std::string mime;
};
// The picture that follows the pointer while dragging: premultiplied ARGB, physical px.
struct DragImage {
    int width = 0, height = 0, scale = 1;
    std::vector<uint32_t> argb;
    int hotX = 0, hotY = 0;              // where the pointer holds it, logical px
};

class Display;

// Another client's window, as the compositor reports it (wlr-foreign-toplevel-management:
// labwc, sway, Wayfire...): what the dock, the menu bar and Mission Control need to know
// about apps that aren't SphereOS's own.
struct ForeignToplevel {
    uint32_t id = 0;                 // ours, stable while the window lives
    std::string title, appId;
    bool activated = false, minimized = false, maximized = false, fullscreen = false;
};

class Surface {
public:
    // Whole surface (with margins), logical px.
    int width() const { return width_; }
    int height() const { return height_; }
    int scale() const { return scale_; }
    // Toplevel content rect inside the surface (the window itself).
    Rect content() const;
    bool configured() const { return configured_; }
    bool activated() const { return activated_; }
    bool maximized() const { return maximized_; }
    bool fullscreen() const { return fullscreen_ || cfg_.role == Role::Fullscreen; }
    const SurfaceConfig& config() const { return cfg_; }
    bool closed() const { return closed_; }
    // the screens it is shown on (wl_surface.enter / leave)
    bool isOn(wl_output* o) const;
    bool shownAnywhere() const { return !on_.empty(); }

    void requestRedraw() { dirty_ = true; }
    // Input only reaches the given rects (surface coords); no rects = no input.
    void setInputRegion(const std::vector<Rect>& rects);
    void setInputRegionAll();
    // Compositor-side backdrop blur behind these rects (ext-background-effect);
    // returns false when the compositor can't blur.
    bool setBlurRegion(const std::vector<Rect>& rects);

    // Layer surfaces
    void setLayerSize(int w, int h);
    void setExclusiveZone(int z);
    void setKeyboardInteractivity(int mode);

    // Toplevels (client-side decorations)
    void move();
    void resize(uint32_t edges);
    void minimize();
    void toggleMaximize();
    void setTitle(const std::string& t);
    void setCursor(const char* name);
    void activate(const std::string& token);

    std::function<void()> onRender;
    std::function<void(int w, int h)> onResize;     // logical size or scale changed
    std::function<void(const InputEvent&)> onInput;
    std::function<void()> onClose;                  // compositor asked to close
    std::function<void(bool)> onActivated;
    // Drag and drop onto this surface. onDragOver: the drag came in or moved (answer what a drop there
    // would do); onDragLeave: it went away (also right after a drop); onDrop: the data, and the action the
    // two sides settled on.
    std::function<DropAnswer(const DragOffer&)> onDragOver;
    std::function<void()> onDragLeave;
    std::function<void(float x, float y, uint32_t action, const std::string& mime, const std::string& data)> onDrop;

    // --- plumbing (public for the C listeners)
    void handleConfigure(int w, int h, const uint32_t* states, size_t n);
    void handleLayerConfigure(uint32_t serial, int w, int h);
    void handleAck(uint32_t serial);
    void handleFrameDone() { framePending_ = false; }
    void handleScale(int s);
    void handleClosed();
    void handleEnter(wl_output* o, bool in);

private:
    friend class Display;
    void applyGeometry();
    void ensureEgl();

    Display* d_ = nullptr;
    SurfaceConfig cfg_;
    wl_surface* surface_ = nullptr;
    xdg_surface* xdgSurface_ = nullptr;
    xdg_toplevel* toplevel_ = nullptr;
    zwlr_layer_surface_v1* layer_ = nullptr;
    wl_subsurface* sub_ = nullptr;   // Weston shell: surfaces riding on the panel
    int westonRole_ = 0;             // 1 background, 2 panel, 3 panel subsurface
    void placeOnPanel();
    ext_background_effect_surface_v1* blur_ = nullptr;
    wl_egl_window* eglWindow_ = nullptr;
    EGLSurface eglSurface_ = EGL_NO_SURFACE;
    int width_ = 0, height_ = 0, scale_ = 1;
    int pendingW_ = 0, pendingH_ = 0;
    bool configured_ = false, dirty_ = true, framePending_ = false, closed_ = false;
    bool activated_ = false, maximized_ = false, fullscreen_ = false;
    bool scaleFromCompositor_ = false;
    std::vector<wl_output*> on_;
};

class Display {
public:
    ~Display();
    // scale 0 = follow the compositor (preferred buffer scale / output scale).
    bool connect(int scale);
    Surface* create(const SurfaceConfig& cfg);
    void destroy(Surface* s);
    // Blocks until the surface got its first configure.
    bool waitConfigured(Surface* s);

    bool hasLayerShell() const { return layerShell_ != nullptr || westonShell_ != nullptr; }
    bool isWestonShell() const { return westonShell_ != nullptr; }
    bool canBlur() const { return blurCaps_ != 0; }
    // Lite graphics (weak GPUs): no blur of our own either; glass is drawn as flat frosted panels.
    // SPHERE_GRAPHICS=lite in the environment (sphere-compositor sets it after probing the GPU), or
    // the compositor's blur offering nothing (sphere-compositor turned it off: too slow here).
    bool lite() const;
    std::function<void()> onGraphicsChanged;        // the blur capabilities changed while running

    // ---- screens (wl_output): what the shell needs for a wallpaper on each
    const std::vector<OutputInfo>& outputs() const { return outputs_; }
    std::function<void()> onOutputsChanged;         // a screen came, went or changed (from the main loop)
    int forcedScale() const { return forcedScale_; }

    // Main loop: renders dirty surfaces when the compositor is ready, calls
    // `tick` on every wakeup (at least every `idleMs`).
    void run(const std::function<void()>& tick, int idleMs = 250);
    void quit() { running_ = false; }
    bool running() const { return running_; }
    // Extra file descriptors serviced by the loop (IPC sockets...).
    void watch(int fd, std::function<void()> onReadable);
    void unwatch(int fd);

    // xdg-activation token tied to the latest input event (for launching or
    // raising another app); `done` gets "" if unsupported.
    void activationToken(Surface* from, const std::string& appId, std::function<void(std::string)> done);
    // Ask for focus for `s` with a token (from XDG_ACTIVATION_TOKEN or IPC).
    void activate(Surface* s, const std::string& token);

    // --- plumbing
    void bindGlobal(wl_registry* reg, uint32_t name, const char* iface, uint32_t version);
    void seatCaps(uint32_t caps);
    void pointerEnter(wl_surface* s, uint32_t serial, float x, float y);
    void pointerLeave(wl_surface* s);
    void pointerMotion(float x, float y);
    void pointerButton(uint32_t serial, uint32_t button, bool pressed);
    void pointerAxis(float v);
    void keyboardEnter(wl_surface* s, uint32_t serial);
    void keyboardLeave(wl_surface* s);
    void keymap(int fd, uint32_t size);
    void key(uint32_t serial, uint32_t key, bool pressed);
    void modifiers(uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group);
    void repeatInfo(int rate, int delay) { repeatRate_ = rate; repeatDelay_ = delay; }
    void blurCapabilities(uint32_t caps);
    OutputInfo* outputInfo(wl_output* o);
    void outputDone(wl_output* o);
    void globalRemove(uint32_t name);
    void westonConfigure(wl_surface* s, int w, int h);
    void westonGrabCursor(uint32_t cursor);
    void westonLock();

    // ---- other clients' windows (only with wlr-foreign-toplevel-management)
    bool hasForeignToplevels() const { return ftMgr_ != nullptr; }
    const std::vector<ForeignToplevel>& toplevels() const { return toplevels_; }
    std::function<void()> onToplevelsChanged;       // after a window opened, closed or changed
    void toplevelActivate(uint32_t id);
    void toplevelClose(uint32_t id);
    void toplevelSetMinimized(uint32_t id, bool on);
    void toplevelSetMaximized(uint32_t id, bool on);
    void toplevelSetFullscreen(uint32_t id, bool on);
    // Where the window's taskbar / Dock icon is on `on` (surface-local), for minimise animations.
    void toplevelSetRectangle(uint32_t id, Surface* on, const Rect& r);
    // protocol callbacks (toplevels.cpp)
    void ftNew(zwlr_foreign_toplevel_handle_v1* h);
    void ftTitle(zwlr_foreign_toplevel_handle_v1* h, const char* t);
    void ftAppId(zwlr_foreign_toplevel_handle_v1* h, const char* a);
    void ftState(zwlr_foreign_toplevel_handle_v1* h, const uint32_t* st, size_t n);
    void ftDone(zwlr_foreign_toplevel_handle_v1* h);
    void ftClosed(zwlr_foreign_toplevel_handle_v1* h);

    wl_display* display() const { return display_; }
    xdg_activation_v1* activation() const { return activation_; }

    // ---- the clipboard (wl_data_device; clipboard.cpp)
    bool hasClipboard() const { return dataDevice_ != nullptr; }
    // ours from now on (needs a recent input event: the latest one's serial is used)
    void setClipboard(const std::string& text);
    // what is on it as text; `done` runs later, with "" if there is nothing
    void readClipboard(std::function<void(std::string)> done);
    // protocol callbacks
    void dataOffer(wl_data_offer* o);
    void offerMime(wl_data_offer* o, const char* mime);
    void selection(wl_data_offer* o);
    void dropOffer(wl_data_offer* o);
    void sourceSend(wl_data_source* s, const char* mime, int fd);
    void sourceCancelled(wl_data_source* s);

    // ---- drag and drop (clipboard.cpp)
    // Starts dragging `data` (mime type -> bytes) out of `from`, while a pointer button is held on it
    // (the press's serial is used). `done` runs when it is over, with the action the target performed
    // (DndCopy, DndMove), or DndNone if it was dropped nowhere or refused.
    bool startDrag(Surface* from, std::vector<std::pair<std::string, std::string>> data, uint32_t actions,
                   const DragImage* image, std::function<void(uint32_t)> done);
    bool dragging() const { return dragSource_ != nullptr; }
    // protocol callbacks
    void offerSourceActions(wl_data_offer* o, uint32_t a);
    void offerAction(wl_data_offer* o, uint32_t a);
    void dndEnter(uint32_t serial, wl_surface* s, float x, float y, wl_data_offer* o);
    void dndMotion(float x, float y);
    void dndLeave();
    void dndDrop();
    void sourceAction(wl_data_source* s, uint32_t a);
    void sourceDropped(wl_data_source* s);
    void sourceFinished(wl_data_source* s);

private:
    friend class Surface;
    Surface* find(wl_surface* s) const;
    void render(Surface& s);
    void emitKey(uint32_t key, bool pressed);
    void setCursorImage(const char* name);

    wl_display* display_ = nullptr;
    wl_registry* registry_ = nullptr;
    wl_compositor* compositor_ = nullptr;
    uint32_t compositorVersion_ = 0;
    wl_shm* shm_ = nullptr;
    wl_seat* seat_ = nullptr;
    wl_pointer* pointer_ = nullptr;
    wl_keyboard* keyboard_ = nullptr;
    xdg_wm_base* wmBase_ = nullptr;
    zwlr_layer_shell_v1* layerShell_ = nullptr;
    wl_subcompositor* subcompositor_ = nullptr;
    weston_desktop_shell* westonShell_ = nullptr;
    bool wantWestonShell_ = false, westonReady_ = false;
    wl_output* output_ = nullptr;
    Surface* westonPanel_ = nullptr;
    wl_surface* grabSurface_ = nullptr;
    const char* grabCursor_ = "left_ptr";
    int outW_ = 0, outH_ = 0;
    xdg_activation_v1* activation_ = nullptr;
    ext_background_effect_manager_v1* blurMgr_ = nullptr;
    uint32_t blurCaps_ = 0;
    bool blurCapsKnown_ = false, graphicsChanged_ = false;
    std::vector<OutputInfo> outputs_;
    bool outputsChanged_ = false;
    wl_surface* cursorSurface_ = nullptr;
    wl_cursor_theme* cursorTheme_ = nullptr;
    int cursorScale_ = 0;
    std::string cursorName_;
    xkb_context* xkbCtx_ = nullptr;
    xkb_keymap* xkbKeymap_ = nullptr;
    xkb_state* xkbState_ = nullptr;

    EGLDisplay eglDisplay_ = EGL_NO_DISPLAY;
    EGLContext eglContext_ = EGL_NO_CONTEXT;
    EGLConfig eglConfig_ = nullptr;

    zwlr_foreign_toplevel_manager_v1* ftMgr_ = nullptr;
    void bindForeignToplevels(wl_registry* r, uint32_t name, uint32_t ver);

    wl_data_device_manager* dataMgr_ = nullptr;
    wl_data_device* dataDevice_ = nullptr;
    wl_data_offer* selectionOffer_ = nullptr;
    struct Offer {
        wl_data_offer* o = nullptr;
        std::vector<std::string> mimes;
        uint32_t sourceActions = 0, action = 0;
        bool busy = false;               // a drop being read: kept until it is
    };
    std::vector<Offer> offers_;
    Offer* offerOf(wl_data_offer* o);
    wl_data_source* source_ = nullptr;
    std::string clipText_;
    void makeDataDevice();
    void readFd(int fd, std::function<void(std::string)> done);
    // drag and drop: ours (the source)...
    wl_data_source* dragSource_ = nullptr;
    std::vector<std::pair<std::string, std::string>> dragData_;
    std::function<void(uint32_t)> dragDone_;
    uint32_t dragAction_ = 0;
    wl_surface* dragIcon_ = nullptr;
    wl_buffer* dragIconBuf_ = nullptr;
    void endDrag(uint32_t action);
    // ...and one over our surfaces (the target)
    wl_data_offer* dndOffer_ = nullptr;
    Surface* dndSurface_ = nullptr;
    uint32_t dndSerial_ = 0;
    float dndX_ = 0, dndY_ = 0;
    DropAnswer dndAnswer_;
    void dndUpdate();
    uint32_t pressSerial_ = 0;           // the latest pointer button press (starts drags)
  public:
    struct FtHandle { zwlr_foreign_toplevel_handle_v1* h; ForeignToplevel t; bool fresh = true; };
  private:
    std::vector<FtHandle> ft_;
    std::vector<ForeignToplevel> toplevels_;
    uint32_t ftSeq_ = 0;
    void ftPublish();

    std::vector<std::unique_ptr<Surface>> surfaces_;
    Surface* pointerFocus_ = nullptr;
    Surface* keyboardFocus_ = nullptr;
    uint32_t pointerSerial_ = 0, inputSerial_ = 0;
    float px_ = 0, py_ = 0;
    int forcedScale_ = 0, outputScale_ = 1;
    bool running_ = true;
    // key repeat
    int repeatRate_ = 25, repeatDelay_ = 500;
    uint32_t repeatKey_ = 0;
    double repeatNext_ = 0;
    struct Watch { int fd; std::function<void()> cb; };
    std::vector<Watch> watches_;
};

} // namespace platform
