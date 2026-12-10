#pragma once
// sphere-shell: wallpaper, menu bar (global app menus), dock, Control
// Center and notifications. On compositors with wlr-layer-shell each part is
// its own layer surface (background / top / overlay); elsewhere the shell is
// one fullscreen window (testing under Weston kiosk, GNOME...).
// Apps are separate processes (sphere-files, -terminal, -settings) talking to
// the shell over IPC (sphere/ipc.h).
#include "gfx/renderer.h"
#include "platform/wayland.h"
#include "shell/appmenus.h"
#include "shell/tray.h"
#include "sphere/app.h"
#include "sphere/appindex.h"
#include "sphere/ipc.h"
#include "sphere/motion.h"
#include "sphere/system.h"
#include "sphere/settings.h"
#include "sphere/theme.h"
#include "text/text.h"
#include "ui/layout.h"

#include <chrono>
#include <deque>
#include <ctime>
#include <functional>
#include <map>
#include <atomic>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

// GLib types (no gio include here)
struct _GDBusConnection;
struct _GVariant;
struct _GDBusMethodInvocation;

namespace shell {

// a detached child (reparented to init), like sphere::launch (spotlight.cpp)
void spawnDetached(const std::vector<std::string>& argv);
// why apps can't share the screen (no xdg-desktop-portal-wlr), "" when they can (screenshare.cpp)
std::string screenCastProblem();

using sphere::Menu;
using sphere::MenuEntry;

struct DockItem {
    std::string appId;      // "" = not part of SphereOS yet
    const char* name;
    int icon;               // procedural fallback (icon_fs.glsl id)
    const char* file;       // icon theme file
};

// shell-handled menu actions (the Sphere menu, and the menus shown when no app is focused)
enum ShellAction {
    SAbout = 1, SSettings, SUnavailable, SLogOut, SNewFiles, SNewTerminal,
    SGoHome, SGoDesktop, SGoDocuments, SGoDownloads, SGoApps,
    SSoftwareUpdate, SForceQuit, SSleep, SRestart, SShutDown, SLock, SEmptyTrash, SQuitShell, SHelp,
    SMissionControl, SLaunchpad,
    SRecent0 = 100,
};

struct Note {
    std::string title, body, file;
    int icon = 0;
    time_t when = 0;
    uint64_t id = 0;
    std::string app;   // the sending app's name ("" for the shell's own)
    // Notification Center stacks notes with the same key (one app's) into a group
    std::string groupKey() const { return !app.empty() ? "app:" + app : "own:" + std::to_string(icon) + ":" + file; }
};

// text wrapped to maxW (words; a word longer than a line, or text without spaces such as Thai, by characters)
std::vector<std::string> wrapLines(text::TextSystem& ts, text::Font f, float size, const std::string& s, float maxW);
inline constexpr float kNoteLife = 4.0f;   // a banner's time on screen (seconds), unless hovered or opened up
struct Alert {
    bool open = false;
    std::string title, message, ok;
    bool destructive = false;
    std::function<void()> fn;
};

// A password prompt (polkit "authentication required", sudo's askpass)
struct AuthPrompt {
    bool open = false;
    std::string title, message, user, password, error, icon;
    bool busy = false;        // checking the password
    float shake = -1;         // seconds since a wrong password, <0 = still
    std::function<void(const std::string&)> submit;
    std::function<void()> cancel;
    int ownerFd = -1;         // askpass: the asking connection (it going away closes the prompt)
};

// "Choose what to share": xdg-desktop-portal-wlr's chooser (sphere-shell --pick-screen) asks which
// screen (or window) an app may record (screenshare.cpp; drawn there too)
struct SharePicker {
    struct Source {
        std::string line;            // the chooser's line, printed back when picked ("Monitor: eDP-1 ...")
        std::string name, caption;   // "eDP-1", "Built-in Display"
        bool window = false;
    };
    bool open = false;
    std::vector<Source> sources;
    int sel = 0;
    std::string app, icon;           // who asks (the active app when the request came)
    int ownerFd = -1;                // the waiting --pick-screen connection
    std::string thumb;               // a capture of the screens, for the tiles
    bool thumbReady = false;
};

// "Allow … ?" (access.cpp): an app asking for the camera, microphone, location... (xdg-desktop-portal's
// Access dialog through sphere-shell --ask-access) or a disk that was plugged in
struct AccessAsk {
    std::string kind;                    // camera | microphone | location | screen | background | speaker |
                                         // notification | disk | "" (something else)
    std::string app, icon;               // who asks (a disk: its name) and its icon file
    std::string title, message, fine;    // the question, what for, the small print
    std::string allow = "Allow", deny = "Don't Allow";
    int ownerFd = -1;                    // --ask-access: the connection waiting for the answer
    void* volume = nullptr;              // a disk: its GVolume (a reference held)
    float shownAt = -1;                  // when it came up (Allow doesn't take clicks right away)
};

// what is being shared, for the menu bar's indicator
struct Sharing {
    bool active = false;
    std::string app, icon, what;     // "Google Chrome", its icon, "Built-in Display"
    float checked = 0;
};

struct DockAnim {
    float scale = 1;        // animated magnification
    float bounce = -1;      // seconds since launch bounce started, <0 = idle
};

// A connected app process.
struct Client {
    int fd = -1;
    std::unique_ptr<sphere::IpcConn> conn;
    std::string appId, name, title;
    int pid = 0;
    bool focused = false;
    uint64_t focusSeq = 0;
    std::vector<Menu> menus;
    std::string snapPath;   // Mission Control: the window's last picture
    float snapW = 0, snapH = 0;
    bool snapPending = false;
};

class Shell {
public:
    int run(int argc, char** argv);

private:
    enum Part { PWall, PBar, PDock, POverlay, PCount };
    struct View {
        platform::Surface* surf = nullptr;
        std::unique_ptr<gfx::Renderer> r;
        Rect rect;                         // on the screen
        std::vector<ui::Hit> hits;
        float lastFrame = 0;
        bool dumped = false;               // SPHERE_DUMP_DIR
        std::vector<Rect> glass;           // blur region last sent (compositor blur)
        bool glassSent = false;
        bool animated = false;             // the last frame asked for another
    };
    Rect hitRect(const std::string& id) const;

    // surfaces
    bool setupLayers();
    bool setupSingle(int fw, int fh);
    void attach(Part p, platform::Surface* s);
    void layoutViews();
    void renderPart(Part p);
    void redrawAll();
    void updateOverlay();
    bool overlayNeeded() const;
    float dockSurfaceH() const;
    int dockExclusive() const;
    gfx::Renderer& R() { return *cur_->r; }
    bool wantSeeThrough(Part p) const;       // compositor blur behind this part's glass
    void graphicsChanged();                  // the compositor's blur came or went (lite graphics)

    // Several screens: the menu bar, the Dock, the popups and the main wallpaper are on the main
    // display (layer surfaces that name no screen: sphere-compositor keeps them on its main display);
    // every other screen gets a wallpaper of its own, keyed by its wl_output global.
    struct ScreenWall {
        uint32_t global = 0;
        std::string name;
        platform::Surface* surf = nullptr;
        std::unique_ptr<gfx::Renderer> r;
    };
    std::vector<std::unique_ptr<ScreenWall>> screenWalls_;
    void syncScreens();
    void renderScreenWall(ScreenWall& w);

    // drawing
    void drawMenuBar();
    void drawDock();
    void drawTooltip();
    void drawMenu();
    void drawNotification();
    void drawControlCenter();
    void drawLaunchpad();
    void drawPadIcon(const Rect& f, const sphere::apps::App& a);
    float menuWidth(const std::vector<MenuEntry>& entries, float minW);
    void drawPopupMenu(const std::vector<MenuEntry>& entries, float x, float y, const std::string& prefix, float minW);
    void symbol(const Rect& box, const std::string& name, Color c, int fallback) { icons_.symbol(R(), box, name, c, fallback); }
    void appIcon(const Rect& f, int procId, const std::string& file);
    gfx::Texture themeIcon(const std::string& file) { return icons_.themeIcon(R(), file); }

    // menus
    Client* activeClient();
    std::vector<Menu> menus();
    void menuAction(int menu, const MenuEntry& e);

    // apps
    void dockClick(const std::string& hit);
    void openDockMenu(const std::string& hit);
    void startApp(const std::string& appId, const std::string& arg = "", const std::string& bounceId = "");
    void activateApp(const std::string& appId);
    std::vector<Client*> clientsOf(const std::string& appId);
    void notify(const std::string& title, const std::string& body, int icon, const std::string& file,
                const std::string& app = "");
    bool noteShowing() const;
    void noteClick(const std::string& hit);   // the banner's and Notification Center's buttons
    void settingsChanged(Client* from);

    // top bar (topbar.cpp)
    std::vector<MenuEntry> sphereMenu() const;
    std::vector<Menu> desktopMenus() const;
    void shellAction(int action);
    void statusClick(const std::string& hit);
    void openStatusMenu(const std::string& hit);
    void drawNotificationCenter();
    void showAlert(const std::string& title, const std::string& message, const std::string& ok, bool destructive,
                   std::function<void()> fn);
    void alertClick(const std::string& hit);
    void drawAlert();
    // password prompts (auth.cpp; drawn in topbar.cpp)
    void showAuth(AuthPrompt p);
    void closeAuth();
    void authKey(const platform::InputEvent& e);
    void authClick(const std::string& hit);
    void authFailed(const std::string& error);
    void drawAuth();
    void startPolkitAgent();
    void askpass(Client& c, const std::string& prompt);
    static int askpassClient(const std::string& prompt);   // sphere-shell --askpass
    // screen sharing (screenshare.cpp)
    static int pickScreenClient();                         // sphere-shell --pick-screen (stdin: the sources)
    void pickScreen(Client& c, const std::vector<std::string>& lines);
    void closeSharePicker(bool share);
    void shareClick(const std::string& hit);
    void shareKey(const platform::InputEvent& e);
    void drawSharePicker();
    void sharingState(const std::string& state);           // sphere-shell --send sharing start|stop
    void stopSharing();
    void checkSharing();
    SharePicker share_;
    // permission dialogs (access.cpp)
    static int askAccessClient(int argc, char** argv, int i);   // sphere-shell --ask-access ...
    void askAccess(Client& c, const sphere::Msg& m);
    void pushAsk(AccessAsk a);
    void answerAsk(bool allow);
    void dropAsks(int fd);
    void accessClick(const std::string& hit);
    void accessKey(const platform::InputEvent& e);
    void drawAccess();
    void startDiskWatch();
    void diskAdded(void* volume);
    void diskRemoved(void* volume);
    void mountDisk(void* volume);
    static AccessAsk diskAsk(const std::string& name, const std::string& drive);
    std::deque<AccessAsk> asks_;
    std::unique_ptr<AccessAsk> askLast_;   // what the dialog showed, while it fades out
    float askAppear_ = 0;
    sphere::motion::Tween askTw_;
    Sharing sharing_;
    std::string sharePending_[3];                          // app, icon, what: picked, not started yet
    float shareAppear_ = 0;
    sphere::motion::Tween shareTw_;
    std::shared_ptr<std::atomic<bool>> shareThumbDone_;

    // other apps' windows (wlr-foreign-toplevel) and their menus (appmenus.cpp)
    AppMenus appMenus_;
    Tray tray_;                                     // other apps' tray icons (tray.cpp)
    void openTrayMenu(const std::string& hit);
    std::vector<std::function<void()>> foreignFns_;   // actions of the open foreign menu
    uint32_t foreignActive_ = 0;                        // the active non-SphereOS window, 0 = none
    std::string foreignApp_;
    void toplevelsChanged();
    const platform::ForeignToplevel* activeForeign() const;
    std::vector<std::string> foreignApps() const;       // app ids with windows, first seen first
    void activateForeignApp(const std::string& appId);

    // org.freedesktop.Notifications (notifyd.cpp)
    void startNotificationServer();
    void notificationCall(::_GDBusConnection* bus, const char* method, ::_GVariant* p, ::_GDBusMethodInvocation* inv);
    ::_GDBusConnection* notifyBus_ = nullptr;
    uint32_t noteSeq_ = 0, noteId_ = 0;

    // mission control (missioncontrol.cpp)
    void openMissionControl();
    void closeMissionControl(int activateFd = -1);
    void drawMissionControl();
    void missionClick(const std::string& hit);
    void snapshotReady(Client& c, const sphere::Msg& m);

public:
    // Spotlight (spotlight.cpp)
    struct SpResult {
        enum Kind { App, File, Folder, Setting, Action, Calc, Clip };
        int kind;
        std::string title, sub, icon, arg;
        int app = -1;
    };
private:
    void drawSpotlight();
    void openSpotlight();
    void closeSpotlight();
    void indexFiles();
    std::vector<SpResult> spotlightResults() const;
    void spotlightOpen(const SpResult& r);
    void spotlightMode(int m);
    void spotlightClick(const std::string& hit);
    void spotlightScroll(float dy);
    void spotlightKey(const platform::InputEvent& e);
    bool spOpen_ = false, spCaretOn_ = false;
    std::string spQuery_, spClip_;
    int spSel_ = 0, spMode_ = -1;
    float spScroll_ = 0, spMaxScroll_ = 0, spClipH_ = 0, spCaretT0_ = 0, spIndexed_ = -1;
    sphere::motion::Tween spAppear_, spDrop_[4], spDropHot_[4], spPanelH_, spPanelGap_;
    std::map<int, float> spRowTop_;
    std::vector<std::string> spFiles_;
    std::vector<SpResult> spShown_;

    // launchpad (launchpad.cpp)
    void launchApp(const sphere::apps::App& a);
    void openLaunchpad();
    void closeLaunchpad();
    std::vector<std::pair<std::string, std::vector<int>>> launchpadSections() const;
    std::vector<int> launchpadVisible() const;
    void launchFromPad(int idx);
    void launchpadClick(const std::string& hit);
    void launchpadScroll(float dy);
    void launchpadKey(const platform::InputEvent& e);

    // ipc
    void acceptClients();
    void clientMessage(Client& c, const sphere::Msg& m);
    void dropClient(int fd);

    // input
    void onInput(const platform::InputEvent& e);
    void surfaceInput(Part p, platform::InputEvent e);
    void setSlider(int idx, float x);
    std::string hitAt(float x, float y) const;
    void tick();
    float now() const;
    void loadScript(const std::string& s);

    platform::Display dpy_;
    text::TextSystem ts_;
    std::unique_ptr<ui::Layout> layout_;
    sphere::Icons icons_;
    sphere::Settings settings_;
    sphere::IpcServer server_;
    std::vector<Client> clients_;
    uint64_t focusSeq_ = 0;

    View views_[PCount];
    View* cur_ = nullptr;
    bool single_ = false;
    float W_ = 0, H_ = 0;
    int scale_ = 1;
    std::string wallpaper_;
    bool wallpaperFixed_ = false;
    bool barDark_ = false;          // a bright wallpaper under the menu bar: dark text, as macOS 26 does
    void measureBarBackdrop();   // --wallpaper given: don't follow the desktop config
    float wallpaperChecked_ = 0;
    void refreshWallpaper(bool startup);
    bool doNotDisturb() const;
    void ccToggle(const std::string& what);
    float statusChecked_ = -10;
    float blur_ = 1;

    std::vector<DockItem> dock_;
    std::string hover_;
    float mx_ = -1, my_ = -1;
    Part pointerPart_ = PWall;
    int menuOpen_ = -1;
    std::vector<Menu> openMenus_;          // snapshot while a menu is open
    int menuClientFd_ = -1;                // whose menus they are (-1 = shell)
    std::vector<Rect> menuBarRects_;
    Rect dockRect_;
    std::unordered_map<std::string, DockAnim> dockAnim_;
    std::unordered_map<std::string, std::string> dockLabels_;
    std::unordered_map<std::string, Rect> dockIcons_;         // app id -> icon rect on the dock surface
    std::unordered_map<uint32_t, Rect> iconRectsSent_;        // toplevel id -> what the compositor knows
    void sendDockIconRects();
    // minimised windows (macOS): a tile each between Downloads and the Trash, in the order they went,
    // showing the picture the compositor saved as they went (unless dock.minimizeToApp)
    struct MinWin { uint32_t id = 0; std::string app, pic; };
    std::vector<MinWin> minWins_;
    std::unordered_map<uint32_t, Rect> minTiles_;   // toplevel id -> its tile on the dock surface
    Rect nextMinTile_;                              // where the next one's tile appears (the genie's target)
    void syncMinimized();
    std::string claimMinPicture(const std::string& app);
    void dropMinPicture(const std::string& path);
    bool trashFull_ = false;
    float trashChecked_ = -10;
    std::string dockMenuFor_;
    std::vector<MenuEntry> dockMenu_;
    std::vector<std::function<void()>> dockMenuFns_;
    bool mouseInDock_ = false;
    float dockHoverX_ = 0;

    bool ccOpen_ = false;
    float ccAppear_ = 0;
    struct Media { bool have = false, playing = false; std::string title, artist; float checkAt = -1; } ccMedia_;
    void refreshMedia();
    int ccDrag_ = -1;
    Rect ccSlider_[2];
    // Control Center's detail view ("sound": the outputs, from ALSA), "" = the grid
    std::string ccDetail_;
    std::vector<std::function<void()>> ccOutFns_, ccInFns_;   // the output / input rows' picks
    void pickAlsaOutput(const sphere::sys::AlsaOutput& o);
    void pickAlsaInput(const sphere::sys::AlsaInput& i);
    bool audioRestored_ = false;
    bool screenCastChecked_ = false;

    bool ncOpen_ = false;
    float ncAppear_ = 0;
    std::vector<Note> history_;
    uint64_t noteUid_ = 0;
    std::set<uint64_t> ncMore_;          // Notification Center: notes opened up to their whole text
    std::set<std::string> ncGroupsOpen_; // groups shown one card each (the rest are stacked)
    Alert alert_;
    float alertAppear_ = 0;
    AuthPrompt auth_;
    float authAppear_ = 0;
    struct PolkitAgent;
    std::shared_ptr<PolkitAgent> polkit_;

    bool mcOpen_ = false;
    float mcAppear_ = 0;
    uint64_t snapSeq_ = 0;

    // panels appear / go on wall-clock tweens (motion.h): easeInOut in, easeIn out
    // keyboard layouts (sphere-compositor publishes them): code ("us", "th") and name
    std::vector<std::pair<std::string, std::string>> inputLayouts_;
    int inputLayout_ = -1;
    float layoutChecked_ = -10;
    long long layoutStamp_ = -1;
    void refreshInputLayouts();
    void setInputLayout(int index);
    std::string layoutBadge(int index) const;
    std::string noteOpen_;     // the notification opens this file when clicked
    float flashTime_ = -10;   // screenshot flash
    sphere::motion::Tween ccTw_, lpTw_, mcTw_, ncTw_, alertTw_, authTw_;
    float tweenTo(sphere::motion::Tween& tw, bool open, float durIn, float durOut) {
        tw.go(open ? 1.f : 0.f, durIn, durOut);
        if (tw.running()) animating_ = true;
        return tw.value();
    }
    // blurs a panel's pixels by `amount` when it goes out of scope (set r once the panel is laid out)
    struct BlurFx {
        Shell* s;
        float amount;
        Rect r{};
        float rad = 0;
        ~BlurFx() {
            if (amount > 0.01f && r.w > 0) s->R().blurShape(r, rad, amount * 0.85f);
        }
    };
    bool lpOpen_ = false;
    float lpAppear_ = 0, lpScroll_ = 0, lpMaxScroll_ = 0, lpCaretT0_ = 0;
    bool lpCaretOn_ = false;
    std::string lpQuery_;
    std::set<int> lpMore_;
    int lpSel_ = 0;
    Rect lpPanel_;

    std::string noteTitle_, noteBody_, noteFile_;
    int noteIcon_ = 0;
    float noteTime_ = -100;
    Rect noteRect_;
    bool noteExpanded_ = false, noteClosing_ = false;   // the banner opened up / going after its ✕
    sphere::motion::Tween noteExpTw_;

    std::string clockText_, lastClickId_;
    float lastClickTime_ = -10, lastFrame_ = 0, frameDt_ = 0.016f;
    bool animating_ = false;
    std::chrono::steady_clock::time_point t0_ = std::chrono::steady_clock::now();

    // headless testing
    std::string shotPath_;
    int shotFrames_ = -1, frameCount_ = 0;
    bool wallpaperOnly_ = false;
    std::vector<platform::InputEvent> script_;
};

} // namespace shell
