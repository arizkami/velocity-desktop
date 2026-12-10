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
#include "sphere/app.h"
#include "sphere/appindex.h"
#include "sphere/ipc.h"
#include "sphere/settings.h"
#include "sphere/theme.h"
#include "text/text.h"
#include "ui/layout.h"

#include <chrono>
#include <ctime>
#include <functional>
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
    SAppStore, SSoftwareUpdate, SForceQuit, SSleep, SRestart, SShutDown, SLock, SEmptyTrash, SQuitShell, SHelp,
    SMissionControl, SLaunchpad,
    SRecent0 = 100,
};

struct Note { std::string title, body, file; int icon = 0; time_t when = 0; };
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
    void notify(const std::string& title, const std::string& body, int icon, const std::string& file);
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

    // other apps' windows (wlr-foreign-toplevel) and their menus (appmenus.cpp)
    AppMenus appMenus_;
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
    bool trashFull_ = false;
    float trashChecked_ = -10;
    std::string dockMenuFor_;
    std::vector<MenuEntry> dockMenu_;
    std::vector<std::function<void()>> dockMenuFns_;
    bool mouseInDock_ = false;
    float dockHoverX_ = 0;

    bool ccOpen_ = false;
    float ccAppear_ = 0;
    int ccDrag_ = -1;
    Rect ccSlider_[2];

    bool ncOpen_ = false;
    float ncAppear_ = 0;
    std::vector<Note> history_;
    Alert alert_;
    float alertAppear_ = 0;
    AuthPrompt auth_;
    float authAppear_ = 0;
    struct PolkitAgent;
    std::shared_ptr<PolkitAgent> polkit_;

    bool mcOpen_ = false;
    float mcAppear_ = 0;
    uint64_t snapSeq_ = 0;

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
