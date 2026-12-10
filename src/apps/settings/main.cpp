// sphere-settings: System Settings. Every pane reads and changes the real
// machine through sphere/system.h (NetworkManager, BlueZ, UPower, logind,
// PulseAudio/PipeWire, systemd, AccountsService, GSettings...); the shell's
// own options (dock, menu bar) live in ~/.config/sphereos/settings.conf.
// Layout follows the WacOS "ajustes" model: a page is a list of groups of
// rows (value, switch, pop-up menu, slider, link, button), and links push
// sub-pages with a back button.
//   sphere-settings [wifi | bluetooth | network | battery | general | about | storage | datetime | login | language |
//                    accessibility | appearance | controlcenter | dock | displays | wallpaper | notifications |
//                    sound | focus | lock | privacy | users | keyboard | mouse | trackpad | printers |
//                    softwareupdate | mirrors]
//   sphere-settings privacy camera | microphone | location | screenshot | background | speakers |
//                   notification | disks     (what was allowed in the "Allow … ?" dialogs)
#include "sphere/app.h"
#include "sphere/sysinfo.h"
#include "sphere/system.h"

#include <gio/gio.h>
#include <gio/gdesktopappinfo.h>
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>
#include <functional>
#include <sys/wait.h>
#include <unistd.h>
#include <map>
#include <tuple>
#include "updates.h"
#include "mirrors.h"
#include "appaccess.h"
#include "sphere/appindex.h"
#include "sphere/permissions.h"

using namespace sphere;
using namespace text;
namespace S = sphere::sys;

namespace {

// ================================================================ model
enum class Kind { Value, Toggle, Popup, Slider, Link, Button, Check, Custom };

struct Row {
    Kind kind = Kind::Value;
    std::string label, detail, value;
    std::string icon;                     // leading tile symbol ("" = none)
    Color tile = Color::rgb(142, 142, 147);
    std::string image;                    // leading picture instead of a tile (avatar)
    std::vector<std::string> trail;       // small symbols before the control (lock, signal)
    bool on = false;
    std::function<void(bool)> toggle;
    std::vector<std::string> options;
    int sel = -1;
    std::function<void(int)> choose;
    float f = 0;                          // slider 0..1
    std::function<void(float)> slide;
    std::string symL, symR;
    std::function<void()> act;            // Link, Button, Check
    std::string button;                   // Button caption ("…" on a Link: a "more" button)
    bool enabled = true, danger = false;
    bool primary = false;                 // Button: the accent-coloured default button
    float height = 0;                     // Custom
    std::function<void(ui::Node&)> custom;
};
struct Group {
    std::string title, subtitle;
    std::vector<Row> rows;
};
struct Page {
    std::vector<Group> groups;
    std::string heroTitle, heroText, heroIcon;   // big icon + text above the groups
    Color heroTile;
};
using Builder = std::function<Page()>;

Row value(std::string l, std::string v) { Row r; r.label = std::move(l); r.value = std::move(v); return r; }
Row toggle(std::string l, bool on, std::function<void(bool)> f, std::string detail = "") {
    Row r; r.kind = Kind::Toggle; r.label = std::move(l); r.on = on; r.toggle = std::move(f); r.detail = std::move(detail);
    return r;
}
Row popup(std::string l, std::vector<std::string> opts, int sel, std::function<void(int)> f) {
    Row r; r.kind = Kind::Popup; r.label = std::move(l); r.options = std::move(opts); r.sel = sel; r.choose = std::move(f);
    return r;
}
Row slider(std::string l, float v, std::function<void(float)> f, std::string symL = "", std::string symR = "") {
    Row r; r.kind = Kind::Slider; r.label = std::move(l); r.f = std::clamp(v, 0.f, 1.f); r.slide = std::move(f);
    r.symL = std::move(symL); r.symR = std::move(symR);
    return r;
}
Row link(std::string l, std::function<void()> f, std::string v = "") {
    Row r; r.kind = Kind::Link; r.label = std::move(l); r.act = std::move(f); r.value = std::move(v);
    return r;
}
Row button(std::string l, std::string caption, std::function<void()> f) {
    Row r; r.kind = Kind::Button; r.label = std::move(l); r.button = std::move(caption); r.act = std::move(f);
    return r;
}
Row check(std::string l, bool on, std::function<void()> f) {
    Row r; r.kind = Kind::Check; r.label = std::move(l); r.on = on; r.act = std::move(f);
    return r;
}
Row withIcon(Row r, std::string sym, Color c) { r.icon = std::move(sym); r.tile = c; return r; }
Row withDetail(Row r, std::string d) { r.detail = std::move(d); return r; }

const Color cBlue = Color::rgb(10, 122, 255), cGray = Color::rgb(142, 142, 147), cGreen = Color::rgb(52, 199, 89),
            cRed = Color::rgb(255, 59, 48), cPink = Color::rgb(255, 55, 95), cIndigo = Color::rgb(94, 92, 230),
            cTeal = Color::rgb(48, 176, 199), cOrange = Color::rgb(255, 149, 0), cPurple = Color::rgb(175, 82, 222),
            cBlack = Color::rgb(28, 28, 30);
// Privacy & Security ▸ Allowed Access: each kind's colour (as on the shell's "Allow … ?" dialog)
Color accessTint(const std::string& id) {
    if (id == "camera") return cGreen;
    if (id == "microphone") return cOrange;
    if (id == "screenshot") return cPurple;
    if (id == "background") return cIndigo;
    if (id == "speakers") return cPink;
    if (id == "notification") return cRed;
    return cBlue;
}

Color lighter(Color c) {
    return Color{std::min(1.f, c.r * 1.15f + 0.04f), std::min(1.f, c.g * 1.15f + 0.04f), std::min(1.f, c.b * 1.15f + 0.04f), c.a};
}

// ---------------------------------------------------------- formatting
std::string bytes(uint64_t b) {
    char s[32];
    double g = b / 1e9;
    if (g >= 1000) snprintf(s, sizeof s, "%.2f TB", g / 1000);
    else if (g >= 10) snprintf(s, sizeof s, "%.0f GB", g);
    else snprintf(s, sizeof s, "%.1f GB", g);
    return s;
}
std::string duration(int64_t sec) {
    if (sec <= 0) return "";
    char s[32];
    snprintf(s, sizeof s, "%lld:%02lld", (long long)(sec / 3600), (long long)(sec % 3600 / 60));
    return s;
}
std::string pct(float v) { return std::to_string((int)std::lround(v)) + "%"; }
std::string cap(std::string s) {
    if (!s.empty()) s[0] = (char)toupper((unsigned char)s[0]);
    for (auto& c : s) if (c == '-' || c == '_') c = ' ';
    return s;
}
// durations in pop-up menus
std::string seconds(int n) { return trn("%1 second", "%1 seconds", n); }
std::string minutes(int n) { return trn("%1 minute", "%1 minutes", n); }
std::string hours(int n) { return trn("%1 hour", "%1 hours", n); }
std::string days(int n) { return trn("%1 day", "%1 days", n); }
// hostnamectl's chassis ("laptop") in words
std::string chassisName(const std::string& c) {
    static const std::map<std::string, const char*> names = {
        {"desktop", N_("Desktop Computer")}, {"laptop", N_("Laptop")}, {"convertible", N_("Convertible")},
        {"server", N_("Server")}, {"tablet", N_("Tablet")}, {"handset", N_("Handset")}, {"watch", N_("Watch")},
        {"embedded", N_("Embedded")}, {"vm", N_("Virtual Machine")}, {"container", N_("Container")}};
    auto it = names.find(c);
    return it != names.end() ? tr(it->second) : cap(c);
}
bool serviceActive(const char* unit) {
    std::string r = sysinfo::runCommand("/", std::string("systemctl is-active ") + unit + " 2>/dev/null");
    return r.rfind("active", 0) == 0;
}

// GSettings shorthands
constexpr const char* IFACE = "org.gnome.desktop.interface";
constexpr const char* POWER = "org.gnome.settings-daemon.plugins.power";
constexpr const char* COLOR = "org.gnome.settings-daemon.plugins.color";
constexpr const char* PRIV = "org.gnome.desktop.privacy";
constexpr const char* MOUSE = "org.gnome.desktop.peripherals.mouse";
constexpr const char* TOUCH = "org.gnome.desktop.peripherals.touchpad";
constexpr const char* KBD = "org.gnome.desktop.peripherals.keyboard";
constexpr const char* A11Y = "org.gnome.desktop.a11y.applications";
constexpr const char* A11YK = "org.gnome.desktop.a11y.keyboard";
constexpr const char* NOTIF = "org.gnome.desktop.notifications";
constexpr const char* BG = "org.gnome.desktop.background";
constexpr const char* WM = "org.gnome.desktop.wm.preferences";
constexpr const char* LOCK = "org.gnome.desktop.lockdown";
constexpr const char* SAVER = "org.gnome.desktop.screensaver";
constexpr const char* SOUND = "org.gnome.desktop.sound";
// the time of day as the clock shows it (12- or 24-hour, the "clock-format" setting)
bool clock12() { return S::gsString(IFACE, "clock-format") == "12h"; }
std::string clockTime(const std::tm& t) { return i18n::strftime(clock12() ? "%-I:%M %p" : "%H:%M", t); }

// a GSettings switch row (dimmed when the key doesn't exist here)
Row gsToggle(const std::string& l, const char* schema, const char* key, bool invert = false, std::string detail = "") {
    Row r = toggle(l, S::gsBool(schema, key) != invert, [schema, key, invert](bool v) { S::gsSetBool(schema, key, v != invert); },
                   std::move(detail));
    r.enabled = S::gsHas(schema, key);
    return r;
}
// pop-up over an enum/string key, with display names
Row gsEnum(const std::string& l, const char* schema, const char* key, std::vector<std::pair<std::string, std::string>> vals) {
    std::string cur = S::gsString(schema, key);
    std::vector<std::string> names;
    int sel = -1;
    for (size_t i = 0; i < vals.size(); i++) {
        names.push_back(vals[i].second);
        if (vals[i].first == cur) sel = (int)i;
    }
    Row r = popup(l, names, sel, [schema, key, vals](int i) { S::gsSetString(schema, key, vals[i].first); });
    r.enabled = S::gsHas(schema, key);
    return r;
}
// pop-up over an integer key (seconds, pixels...)
Row gsIntChoice(const std::string& l, const char* schema, const char* key, std::vector<std::pair<int, std::string>> vals) {
    const int none = -123456;
    int cur = S::gsInt(schema, key, none);
    std::vector<std::string> names;
    int sel = -1;
    for (size_t i = 0; i < vals.size(); i++) {
        names.push_back(vals[i].second);
        if (vals[i].first == cur) sel = (int)i;
    }
    if (sel < 0 && cur != none) {   // a value set elsewhere
        names.push_back(std::to_string(cur));
        vals.push_back({cur, names.back()});
        sel = (int)names.size() - 1;
    }
    Row r = popup(l, names, sel, [schema, key, vals](int i) { S::gsSetInt(schema, key, vals[i].first); });
    r.enabled = S::gsHas(schema, key);
    return r;
}

// =============================================================== panes
// name: English, translated where it is shown; key: the id for `sphere-settings <key>`
struct Pane { const char* name; const char* key; const char* sym; Color tile; int group; };
const std::vector<Pane>& panes() {
    static const std::vector<Pane> p = {
        {N_("Wi-Fi"), "wifi", "wifi", cBlue, 0},
        {N_("Bluetooth"), "bluetooth", "mb:bluetooth", cBlue, 0},
        {N_("Network"), "network", "network", cBlue, 0},
        {N_("Battery"), "battery", "battery.100percent", cGreen, 0},
        {N_("General"), "general", "gearshape.fill", cGray, 1},
        {N_("Accessibility"), "accessibility", "accessibility", cBlue, 1},
        {N_("Appearance"), "appearance", "circle.lefthalf.filled", cBlack, 1},
        {N_("Control Center"), "controlcenter", "switch.2", cGray, 1},
        {N_("Desktop & Dock"), "dock", "dock.rectangle", cBlack, 1},
        {N_("Displays"), "displays", "sun.max.fill", cBlue, 1},
        {N_("Wallpaper"), "wallpaper", "camera.macro", cTeal, 1},
        {N_("Notifications"), "notifications", "bell.badge.fill", cRed, 2},
        {N_("Sound"), "sound", "speaker.wave.3.fill", cPink, 2},
        {N_("Focus"), "focus", "moon.fill", cIndigo, 2},
        {N_("Lock Screen"), "lock", "lock.fill", cBlack, 3},
        {N_("Privacy & Security"), "privacy", "hand.raised.fill", cBlue, 3},
        {N_("Users & Groups"), "users", "person.2.fill", cBlue, 3},
        {N_("Keyboard"), "keyboard", "keyboard.fill", cGray, 4},
        {N_("Mouse"), "mouse", "computermouse.fill", cGray, 4},
        {N_("Trackpad"), "trackpad", "rectangle.and.hand.point.up.left.fill", cGray, 4},
        {N_("Printers & Scanners"), "printers", "printer.fill", cGray, 4},
    };
    return p;
}
int paneIndex(const std::string& key) {
    for (size_t i = 0; i < panes().size(); i++)
        if (key == panes()[i].key) return (int)i;
    return -1;
}

// rescanned each time the Wallpaper pane opens, so pictures saved meanwhile show up
std::vector<std::string>& wallpapers() {
    static std::vector<std::string> w = S::wallpaperChoices();
    return w;
}
void rescanWallpapers() { wallpapers() = S::wallpaperChoices(); }

// =============================================================== the app
class SystemSettings : public App {
public:
    SystemSettings() : App(*findApp("settings"), 801, 625) {}

protected:
    void started(const std::vector<std::string>& args) override;
    std::vector<Menu> menus() override {
        std::vector<MenuEntry> view;
        for (size_t i = 0; i < panes().size(); i++) {
            if (i && panes()[i].group != panes()[i - 1].group) view.push_back(separator());
            view.push_back({tr(panes()[i].name), "", 100 + (int)i});
        }
        return {{tr("Edit"), {{tr("Undo"), "⌘Z", 0, false, true}, {tr("Copy"), "⌘C", 0, false, true}, {tr("Paste"), "⌘V", 0, false, true}}},
                {trc("menu", "View"), view}};
    }
    void action(int id) override {
        if (id >= 100 && id < 100 + (int)panes().size()) openPane(id - 100);
    }
    void click(const std::string& part, bool) override;
    void drag(float x, float) override;
    void release() override {
        if (!drag_.empty()) { drag_.clear(); refreshArea(); }
    }
    void scroll(const std::string& hit, float dy) override {
        if (popup_.open) {   // long menus scroll
            popupScroll_ = std::clamp(popupScroll_ + dy * 2.5f, 0.f, popupMax_);
            redraw();
            return;
        }
        if (sheet_.open) return;
        if (hit == "side" || hit.rfind("set:", 0) == 0) sideScroll_ = std::clamp(sideScroll_ + dy * 2.5f, 0.f, sideMax_);
        else scroll_ = std::clamp(scroll_ + dy * 2.5f, 0.f, contentMax_);
        redraw();
    }
    bool key(const platform::InputEvent& e) override;
    void tick() override;
    void settingsChanged() override { redraw(); }
    // the page titles are kept in English (stack_): the window's title again in the new language
    void languageChanged() override {
        if (!stack_.empty()) setTitle(shown(stack_.back()));
    }
    void build(ui::Node& root, bool focused) override;

private:
    // ---- navigation
    // title: English, translated when shown; raw: a name as it is (a network's, a device's)
    struct Level { std::string title; Builder build; float scroll = 0; bool raw = false; };
    static std::string shown(const Level& l) { return l.raw ? l.title : tr(l.title); }
    void openPane(int i);
    void push(const std::string& title, Builder b, bool raw = false);
    void back();
    void fwd();
    Page current() { return stack_.empty() ? Page{} : stack_.back().build(); }
    Row* findRow(const std::string& id);
    void refreshArea();

    // ---- sheets (text entry) and alerts
    struct Sheet {
        bool open = false, password = false, field = true, selected = false;
        std::string title, message, text, ok;
        std::function<void(const std::string&)> done;
    };
    void ask(std::string title, std::string msg, std::string ok, bool password, std::function<void(const std::string&)> done,
             std::string prefill = "") {
        bool sel = !prefill.empty();   // macOS: the current value starts selected
        sheet_ = Sheet{true, password, true, sel, std::move(title), std::move(msg), std::move(prefill), std::move(ok), std::move(done)};
        redraw();
    }
    std::string pickResult_;   // zenity fallback: the file its answer lands in
    std::function<void(std::vector<std::string>)> pickTake_;
    void alert(std::string title, std::string msg) {
        sheet_ = Sheet{true, false, false, false, std::move(title), std::move(msg), "", tr("OK"), nullptr};
        redraw();
    }
    void rename();

    // ---- pop-up menus
    struct Popup { bool open = false; std::string row; std::vector<std::string> options; int sel = -1; Rect anchor; };

    // ---- page builders
    Builder paneBuilder(int i);
    Page wifiPage();
    Page wifiDetail(const std::string& ssid);
    void joinWifi(const S::WifiNet& n);
    Page bluetoothPage();
    Page networkPage();
    Page batteryPage();
    Page generalPage();
    Page about();
    Page softwareUpdate();
    bool installWhenListed_ = false;
    Page updateLog();
    Page allUpdates();
    Row updateRow(const upd::Pkg& k);
    Page downloadServer();
    void openDownloadServer();
    Page storage();
    Page loginItems();
    Page language();
    void setLanguage(const std::string& code);
    Page dateTime();
    Page timezonePicker();
    Page sharing();
    Page accessibility();
    Page appearance();
    Page controlCenter();
    Page dock();
    Page displays();
    void changeDisplay(const S::DisplayChange& c);
    Page wallpaper();
    void chooseWallpaper();
    void useWallpaper(const std::string& path);
    Page notifications();
    Page sound();
    Page focus();
    Page lockScreen();
    Page privacy();
    Page accessPage(const appaccess::Kind& k);
    Page disksPage();
    Page usersPage();
    Page keyboard();
    Page mouse();
    Page trackpad();
    Page printersPage();

    // ---- drawing
    void drawRow(ui::Node& box, const Row& r, const std::string& id, bool last, float width);
    void tile(const Rect& f, float rad, Color c, const std::string& sym, float margin);
    void tahoeSwitch(const Rect& f, bool on, bool enabled);
    void buildPopup(ui::Node& root);
    void buildSheet(ui::Node& root);

    int pane_ = 0;
    std::vector<Level> stack_, forward_;
    Page cached_;
    float scroll_ = 0, contentMax_ = 0, sideScroll_ = 0, sideMax_ = 0, lastRefresh_ = 0, lastScan_ = -100;
    std::string drag_;
    std::map<std::string, Rect> sliderRects_, controlRects_;
    Popup popup_;
    Sheet sheet_;
    bool caretPhase_ = false;
    float popupScroll_ = 0, popupMax_ = 0;
};

// =========================================================== navigation
void SystemSettings::started(const std::vector<std::string>& args) {
    S::refresh();
    int p = paneIndex("general");
    std::string sub;
    if (!args.empty()) {
        static const char* subs[] = {"about", "storage", "datetime", "login", "language", "sharing", "softwareupdate", "mirrors"};
        for (const char* s : subs)
            if (args[0] == s) sub = s;
        if (int i = paneIndex(args[0]); sub.empty() && i >= 0) p = i;
    }
    openPane(p);
    if (sub == "about") push(N_("About"), [this] { return about(); });
    else if (sub == "storage") push(N_("Storage"), [this] { return storage(); });
    else if (sub == "datetime") push(N_("Date & Time"), [this] { return dateTime(); });
    else if (sub == "login") push(N_("Login Items"), [this] { return loginItems(); });
    else if (sub == "language") push(N_("Language & Region"), [this] { return language(); });
    else if (sub == "sharing") push(N_("Sharing"), [this] { return sharing(); });
    else if (sub == "softwareupdate") {
        push(N_("Software Update"), [this] { return softwareUpdate(); });
        upd::check(false);
        installWhenListed_ = args.size() > 1 && args[1] == "install";   // softwareupdate install: start installing (tests, faked)
    } else if (sub == "mirrors") {
        push(N_("Software Update"), [this] { return softwareUpdate(); });
        upd::check(false);
        openDownloadServer();
    } else if (args.size() > 1 && args[0] == "privacy") {   // privacy camera | microphone | ... | disks
        if (args[1] == "disks") push(N_("Disks"), [this] { return disksPage(); });
        for (const auto& k : appaccess::kinds())
            if (args[1] == k.id) push(k.label, [this, k] { return accessPage(k); });
    }
}

void SystemSettings::openPane(int i) {
    int bt = paneIndex("bluetooth");
    if (pane_ == bt && i != bt) S::setBluetoothDiscovering(false);
    pane_ = std::clamp(i, 0, (int)panes().size() - 1);
    stack_.clear();
    stack_.push_back({panes()[pane_].name, paneBuilder(pane_)});   // English: shown()
    forward_.clear();
    scroll_ = 0;
    popup_.open = false;
    refreshArea();
    std::string k = panes()[pane_].key;
    if (k == "wifi") { S::wifiScan(); lastScan_ = now(); }
    if (k == "wallpaper") rescanWallpapers();
    if (k == "bluetooth" && S::bluetooth().powered) S::setBluetoothDiscovering(true);
    setTitle(tr(panes()[pane_].name));
    redraw();
}
void SystemSettings::push(const std::string& title, Builder b, bool raw) {
    stack_.back().scroll = scroll_;
    stack_.push_back({title, std::move(b), 0, raw});
    forward_.clear();
    scroll_ = 0;
    setTitle(shown(stack_.back()));
    redraw();
}
void SystemSettings::back() {
    if (stack_.size() < 2) return;
    forward_.push_back(stack_.back());
    stack_.pop_back();
    scroll_ = stack_.back().scroll;
    setTitle(shown(stack_.back()));
    redraw();
}
void SystemSettings::fwd() {
    if (forward_.empty()) return;
    stack_.back().scroll = scroll_;
    stack_.push_back(forward_.back());
    forward_.pop_back();
    scroll_ = 0;
    setTitle(shown(stack_.back()));
    redraw();
}
Row* SystemSettings::findRow(const std::string& id) {
    int g = -1, r = -1;
    if (sscanf(id.c_str(), "%d:%d", &g, &r) != 2) return nullptr;
    cached_ = current();
    if (g < 0 || g >= (int)cached_.groups.size() || r < 0 || r >= (int)cached_.groups[g].rows.size()) return nullptr;
    return &cached_.groups[g].rows[r];
}
void SystemSettings::refreshArea() {
    std::string k = panes()[pane_].key;
    if (k == "wifi" || k == "network") S::refreshNetwork();
    else if (k == "bluetooth") S::refreshBluetooth();
    else if (k == "battery") S::refreshPower();
    else if (k == "sound") S::refreshAudio();
    else if (k == "general") S::refreshMachine();
    else if (k == "displays") S::refreshMonitors();
    lastRefresh_ = now();
}

// =============================================================== builders
Builder SystemSettings::paneBuilder(int i) {
    using F = Page (SystemSettings::*)();
    static const std::map<std::string, F> m = {
        {"wifi", &SystemSettings::wifiPage}, {"bluetooth", &SystemSettings::bluetoothPage},
        {"network", &SystemSettings::networkPage}, {"battery", &SystemSettings::batteryPage},
        {"general", &SystemSettings::generalPage}, {"accessibility", &SystemSettings::accessibility},
        {"appearance", &SystemSettings::appearance}, {"controlcenter", &SystemSettings::controlCenter},
        {"dock", &SystemSettings::dock}, {"displays", &SystemSettings::displays},
        {"wallpaper", &SystemSettings::wallpaper}, {"notifications", &SystemSettings::notifications},
        {"sound", &SystemSettings::sound}, {"focus", &SystemSettings::focus}, {"lock", &SystemSettings::lockScreen},
        {"privacy", &SystemSettings::privacy}, {"users", &SystemSettings::usersPage},
        {"keyboard", &SystemSettings::keyboard}, {"mouse", &SystemSettings::mouse},
        {"trackpad", &SystemSettings::trackpad}, {"printers", &SystemSettings::printersPage}};
    F f = m.at(panes()[i].key);
    return [this, f] { return (this->*f)(); };
}

// ---------------------------------------------------------------- Wi-Fi
void SystemSettings::joinWifi(const S::WifiNet& n) {
    std::string ssid = n.ssid;
    auto done = [this, ssid](bool ok, const std::string& err) {
        if (!ok) alert(trf("Could not join “%1”", ssid), err.empty() ? tr("The network didn't accept the connection.") : err);
        redraw();
    };
    if (n.known || !n.secure) {
        S::wifiConnect(ssid, "", done);
        return;
    }
    ask(trf("The Wi-Fi network “%1” requires a password.", ssid), tr("Enter the password to join the network."), tr("Join"), true,
        [ssid, done](const std::string& pw) { S::wifiConnect(ssid, pw, done); });
}

Page SystemSettings::wifiPage() {
    const S::Wifi& w = S::wifi();
    Page p;
    p.heroTitle = tr("Wi-Fi");
    p.heroText = tr("Set up Wi-Fi to wirelessly connect this computer to the internet. Turn on Wi-Fi, then choose a network to join.");
    p.heroIcon = "wifi";
    p.heroTile = cBlue;
    if (!w.present) {
        p.groups.push_back({"", "", {value(tr("Wi-Fi"), tr("No Wi-Fi hardware installed"))}});
        return p;
    }
    Group g;
    g.rows.push_back(withIcon(toggle(tr("Wi-Fi"), w.enabled, [](bool v) { S::setWifiEnabled(v); }), "wifi", cBlue));
    if (w.enabled) {
        for (auto& n : w.nets)
            if (n.active) {
                Row r = link(n.ssid, [this, s = n.ssid] { push(s, [this, s] { return wifiDetail(s); }, true); });
                r.detail = tr("Connected");
                if (n.secure) r.trail.push_back("lock.fill");
                r.trail.push_back(sys::wifiSymbol(n.strength));
                g.rows.push_back(r);
            }
        if (w.connecting && w.current.empty()) g.rows.push_back(value(tr("Connecting…"), ""));
    }
    p.groups.push_back(g);
    if (!w.enabled) return p;

    Group known{tr("Known Networks")}, other{tr("Other Networks")};
    for (auto& n : w.nets) {
        if (n.active) continue;
        Row r = link(n.ssid, [this, n] { joinWifi(n); });
        if (n.secure) r.trail.push_back("lock.fill");
        r.trail.push_back(sys::wifiSymbol(n.strength));
        r.value = n.strength >= 70 ? "" : n.strength >= 40 ? tr("Fair") : tr("Weak");
        (n.known ? known : other).rows.push_back(r);
    }
    if (!known.rows.empty()) p.groups.push_back(known);
    if (other.rows.empty()) other.rows.push_back(value(tr("No other networks found"), ""));
    other.rows.push_back(button(tr("Join a hidden network"), tr("Other…"), [this] {
        ask(tr("Find and join a Wi-Fi network."), tr("Enter the name of the network you want to join."), tr("Next"), false,
            [this](const std::string& ssid) {
                if (ssid.empty()) return;
                S::WifiNet n;
                n.ssid = ssid;
                n.secure = true;
                joinWifi(n);
            });
    }));
    p.groups.push_back(other);
    return p;
}

Page SystemSettings::wifiDetail(const std::string& ssid) {
    Page p;
    const S::NetDev* dev = nullptr;
    for (auto& d : S::netDevices())
        if (d.iface == S::wifi().device) dev = &d;
    bool active = S::wifi().current == ssid;
    Group g;
    g.rows.push_back(withIcon(value(ssid, active ? tr("Connected") : tr("Not Connected")), "wifi", cBlue));
    if (active && dev) {
        g.rows.push_back(value(tr("IP address"), dev->ip4.empty() ? "—" : dev->ip4));
        g.rows.push_back(value(tr("Wi-Fi address"), dev->mac));
        g.rows.push_back(value(tr("Interface"), dev->iface));
    }
    p.groups.push_back(g);
    Group a;
    if (active) a.rows.push_back(button(tr("Disconnect from this network"), tr("Disconnect"), [this] { S::wifiDisconnect(); back(); }));
    Row forget = button(tr("Remove the saved password and settings"), tr("Forget This Network…"), [this, ssid] {
        S::wifiForget(ssid);
        back();
    });
    forget.danger = true;
    a.rows.push_back(forget);
    p.groups.push_back(a);
    return p;
}

// ------------------------------------------------------------ Bluetooth
std::string btSym(const std::string& icon) {
    if (icon.find("audio") != std::string::npos || icon.find("headset") != std::string::npos) return "headphones";
    if (icon.find("mouse") != std::string::npos) return "computermouse.fill";
    if (icon.find("keyboard") != std::string::npos) return "keyboard.fill";
    if (icon.find("phone") != std::string::npos) return "iphone";
    if (icon.find("computer") != std::string::npos) return "desktopcomputer";
    if (icon.find("game") != std::string::npos) return "gamecontroller.fill";
    return "mb:bluetooth";
}

Page SystemSettings::bluetoothPage() {
    const S::Bluetooth& b = S::bluetooth();
    Page p;
    p.heroTitle = tr("Bluetooth");
    p.heroText = tr("Connect to accessories you can use for activities such as streaming music, typing, and gaming.");
    p.heroIcon = "mb:bluetooth";
    p.heroTile = cBlue;
    if (!b.present) {
        p.groups.push_back({"", "", {value(tr("Bluetooth"), tr("No Bluetooth adapter found"))}});
        return p;
    }
    Group g;
    g.rows.push_back(withIcon(toggle(tr("Bluetooth"), b.powered, [](bool v) {
        S::setBluetoothPowered(v);
        if (v) S::setBluetoothDiscovering(true);
    }, b.powered ? trf("Discoverable as “%1” while Bluetooth settings are open", b.alias) : ""), "mb:bluetooth", cBlue));
    p.groups.push_back(g);
    if (!b.powered) return p;
    Group mine{tr("My Devices")}, near{tr("Nearby Devices")};
    auto failed = [this](const char* what) {   // what: English
        return [this, what](bool ok, const std::string& e) {
            if (!ok) alert(tr(what), e);
            redraw();
        };
    };
    for (auto& d : b.devices) {
        Row r;
        r.kind = Kind::Button;
        r.label = d.name;
        r.icon = btSym(d.icon);
        r.tile = d.connected ? cBlue : cGray;
        r.enabled = !d.busy;
        std::string path = d.path;
        if (d.paired) {
            r.detail = d.busy ? tr("Connecting…") : d.connected ? (d.battery >= 0 ? trf("Connected · %1%%", d.battery) : tr("Connected"))
                                                               : tr("Not Connected");
            r.button = d.connected ? tr("Disconnect") : tr("Connect");
            bool c = d.connected;
            r.act = [this, path, c, failed] {
                S::btConnect(path, !c, failed(c ? N_("Could not disconnect") : N_("Connection failed")));
                redraw();
            };
            mine.rows.push_back(r);
        } else {
            r.button = d.busy ? tr("Connecting…") : tr("Connect");
            r.act = [this, path, failed] {
                S::btPair(path, failed(N_("Pairing failed")));
                redraw();
            };
            near.rows.push_back(r);
        }
    }
    if (!mine.rows.empty()) p.groups.push_back(mine);
    if (near.rows.empty()) near.rows.push_back(value(b.discovering ? tr("Searching…") : tr("No devices found"), ""));
    p.groups.push_back(near);
    return p;
}

// ------------------------------------------------------------- Network
Page SystemSettings::networkPage() {
    Page p;
    Group g;
    for (auto& d : S::netDevices()) {
        std::string sym = d.kind == "Wi-Fi" ? "wifi" : d.kind == "Bluetooth" ? "mb:bluetooth" : d.kind == "Ethernet" ? "network" : "globe";
        Row r = link(d.kind == "Wi-Fi" || d.kind == "Ethernet" ? tr(d.kind) : trf("%1 (%2)", tr(d.kind), d.iface), [this, d] {
            push(d.kind, [d] {   // d.kind: English (sphere/system.h), translated when shown
                Page q;
                Group g;
                g.rows.push_back(value(tr("Status"), tr(d.state)));
                if (!d.connection.empty()) g.rows.push_back(value(tr("Connection"), d.connection));
                g.rows.push_back(value(tr("Interface"), d.iface));
                if (!d.ip4.empty()) g.rows.push_back(value(tr("IP address"), d.ip4));
                if (!d.mac.empty()) g.rows.push_back(value(tr("Hardware address"), d.mac));
                q.groups.push_back(g);
                return q;
            });
        });
        r.detail = d.connected ? (d.connection.empty() ? tr("Connected") : trf("Connected · %1", d.connection)) : tr(d.state);
        r.icon = sym;
        r.tile = d.connected ? (d.kind == "Wi-Fi" ? cBlue : cGreen) : cGray;
        g.rows.push_back(r);
    }
    if (g.rows.empty()) g.rows.push_back(value(tr("No network interfaces"), ""));
    p.groups.push_back(g);
    Group f;
    static const bool fw = serviceActive("ufw") || serviceActive("firewalld");
    f.rows.push_back(withIcon(value(tr("Firewall"), fw ? tr("Active") : tr("Inactive")), "shield.lefthalf.filled", cGray));
    f.rows.push_back(withIcon(value(tr("Local hostname"), S::machine().hostname + ".local"), "desktopcomputer", cGray));
    p.groups.push_back(f);
    return p;
}

// ------------------------------------------------------------- Battery
Page SystemSettings::batteryPage() {
    const S::Power& pw = S::power();
    Page p;
    Group g;
    if (pw.hasBattery) {
        Row lvl = value(tr("Battery Level"), pct(pw.percent));
        lvl.icon = pw.percent > 80 ? "battery.100percent" : "battery.75percent";
        lvl.tile = pw.charging || pw.onAC ? cGreen : cGray;
        lvl.detail = pw.charging ? tr("Charging") : pw.onAC ? tr("Power Adapter") : tr("Battery");
        g.rows.push_back(lvl);
        std::string left = duration(pw.secondsLeft);
        if (!left.empty() && (pw.charging || !pw.onAC)) g.rows.push_back(value(pw.charging ? tr("Until full") : tr("Remaining"), left));
        if (pw.health >= 0) {
            g.rows.push_back(value(tr("Battery Health"), pw.health >= 80 ? tr("Normal") : tr("Service Recommended")));
            g.rows.push_back(value(tr("Maximum Capacity"), pct(pw.health)));
        }
        if (pw.cycles > 0) g.rows.push_back(value(tr("Cycle Count"), std::to_string(pw.cycles)));
    } else {
        g.rows.push_back(value(tr("Power Source"), tr("Power Adapter")));
    }
    p.groups.push_back(g);
    if (!pw.profiles.empty()) {
        static const std::map<std::string, std::string> names = {
            {"power-saver", N_("Low Power")}, {"balanced", N_("Automatic")}, {"performance", N_("High Power")}};
        std::vector<std::string> opts;
        int sel = -1;
        for (size_t i = 0; i < pw.profiles.size(); i++) {
            auto it = names.find(pw.profiles[i]);
            opts.push_back(it != names.end() ? tr(it->second) : cap(pw.profiles[i]));
            if (pw.profiles[i] == pw.profile) sel = (int)i;
        }
        auto profs = pw.profiles;
        Group e;
        e.rows.push_back(withDetail(popup(tr("Energy Mode"), opts, sel, [profs](int i) { S::setPowerProfile(profs[i]); }),
                                    tr("Low Power saves energy; High Power may run the fans louder")));
        p.groups.push_back(e);
    }
    Group o{tr("Options")};
    o.rows.push_back(gsToggle(tr("Show battery percentage in the menu bar"), IFACE, "show-battery-percentage"));
    o.rows.push_back(gsToggle(tr("Slightly dim the display when idle"), POWER, "idle-dim"));
    const std::vector<std::pair<std::string, std::string>> idle = {
        {"suspend", tr("Sleep")}, {"hibernate", tr("Hibernate")}, {"blank", tr("Turn Display Off")}, {"nothing", tr("Do Nothing")}};
    o.rows.push_back(gsEnum(tr("When idle on battery"), POWER, "sleep-inactive-battery-type", idle));
    o.rows.push_back(gsIntChoice(tr("Sleep on battery after"), POWER, "sleep-inactive-battery-timeout",
                                 {{300, minutes(5)}, {600, minutes(10)}, {900, minutes(15)}, {1200, minutes(20)},
                                  {1800, minutes(30)}, {3600, hours(1)}}));
    o.rows.push_back(gsEnum(tr("When idle on power adapter"), POWER, "sleep-inactive-ac-type", idle));
    o.rows.push_back(gsEnum(tr("Power button"), POWER, "power-button-action",
                            {{"suspend", tr("Sleep")}, {"hibernate", tr("Hibernate")}, {"interactive", tr("Ask")}, {"nothing", tr("Do Nothing")}}));
    p.groups.push_back(o);
    return p;
}

// ------------------------------------------------------------- General
Page SystemSettings::generalPage() {
    Page p;
    p.heroTitle = tr("General");
    p.heroText = tr("Manage your overall setup and preferences for this computer, such as storage, login items and the date.");
    p.heroIcon = "gearshape.fill";
    p.heroTile = cGray;
    Group a, b, c;
    a.rows.push_back(withIcon(link(tr("About"), [this] { push(N_("About"), [this] { return about(); }); }), "desktopcomputer", cGray));
    {
        const upd::Status& u = upd::status();
        std::string v = u.state == upd::State::Ready && !u.pkgs.empty() ? trf("%1 available", u.pkgs.size())
                      : u.state == upd::State::Installing ? tr("Installing…") : "";
        if (upd::detect() != upd::Pm::None)
            a.rows.push_back(withIcon(link(tr("Software Update"), [this] {
                push(N_("Software Update"), [this] { return softwareUpdate(); });
                if (upd::status().state == upd::State::Idle) upd::check(false);
            }, v), "gearshape.fill", cGray));
    }
    a.rows.push_back(withIcon(link(tr("Storage"), [this] { push(N_("Storage"), [this] { return storage(); }); }), "internaldrive.fill", cGray));
    b.rows.push_back(withIcon(link(tr("Login Items"), [this] { push(N_("Login Items"), [this] { return loginItems(); }); }), "list.bullet", cGray));
    b.rows.push_back(withIcon(link(tr("Language & Region"), [this] { push(N_("Language & Region"), [this] { return language(); }); }), "globe", cBlue));
    b.rows.push_back(withIcon(link(tr("Date & Time"), [this] { push(N_("Date & Time"), [this] { return dateTime(); }); }), "calendar.badge.clock", cBlue));
    c.rows.push_back(withIcon(link(tr("Sharing"), [this] { push(N_("Sharing"), [this] { return sharing(); }); }), "square.and.arrow.up.fill", cGray));
    p.groups = {a, b, c};
    return p;
}

void SystemSettings::rename() {
    const S::Machine& m = S::machine();
    ask(tr("Computer name"), tr("Other computers on your local network see this computer by this name."), tr("Rename"), false,
        [this](const std::string& s) {
            if (s.empty()) return;
            S::setHostname(s, [this](bool ok, const std::string& e) {
                if (!ok) alert(tr("Could not rename this computer"), e);
                redraw();
            });
        },
        m.prettyName.empty() ? m.hostname : m.prettyName);
}

// ------------------------------------------------------- Software Update
static std::string whenText(time_t t) {
    if (!t) return trc("last checked", "never");
    time_t now = time(nullptr);
    tm a{}, b{};
    localtime_r(&t, &a);
    localtime_r(&now, &b);
    std::string hm = clockTime(a);
    if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) return trf("Today at %1", hm);
    if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday - 1) return trf("Yesterday at %1", hm);
    return i18n::strftime(tr("%b %-d, %Y"), a);
}

Page SystemSettings::softwareUpdate() {
    using upd::State;
    const upd::Status& u = upd::status();
    const S::Machine& m = S::machine();
    Page p;
    int security = 0;
    for (auto& k : u.pkgs) security += k.security;
    const int n = (int)u.pkgs.size();
    std::string title, sub;
    switch (u.state) {
    case State::Idle:
    case State::Checking: title = tr("Checking for updates…"); break;
    case State::Ready:
        title = n ? trn("%1 update is available", "%1 updates are available", n) : tr("Your system is up to date");
        break;
    case State::Installing: title = tr("Installing updates…"); break;
    case State::Done:
        title = u.rebootRequired ? tr("Restart to finish installing updates")
                                 : trn("%1 update installed", "%1 updates installed", u.installed);
        break;
    case State::Failed: title = tr("Couldn't update the system"); break;
    }
    std::string os = m.os.empty() ? "SphereOS" : m.os;
    sub = os + " · " + upd::pmName(u.pm);
    if (u.state == State::Installing) sub = u.stage.empty() ? tr("Preparing…") : u.stage.str();
    else if (u.state == State::Failed) sub = u.error.str();
    else if (u.state == State::Ready && n && security) sub = trn("%1 security update", "%1 security updates", security) + " · " + sub;

    Group g;
    Row hero;
    hero.kind = Kind::Custom;
    hero.height = u.state == State::Installing ? 104 : 84;
    const bool spin = u.state == State::Checking || u.state == State::Idle || (u.state == State::Installing && u.progress < 0);
    const bool bar = u.state == State::Installing;
    const float prog = u.progress;
    const State st = u.state;
    hero.custom = [this, title, sub, spin, bar, prog, st](ui::Node& n) {
        auto& L = layout();
        auto& R = r();
        n.row().align(YGAlignCenter).pad(14, 12).gap(14);
        ui::Node& ic = L.box().size(52, 52).shrink(0);
        ic.onPaint([this, &R, st](const Rect& f) {
            Color c = st == State::Failed ? cRed : st == State::Done ? cGreen : cGray;
            tile(f, 12, c, st == State::Failed ? "exclamationmark.triangle.fill" : st == State::Done ? "checkmark" : "gearshape.fill", 0.2f);
        });
        n.add(ic);
        ui::Node& col = L.box().column().grow().shrink(1).gap(4);
        col.add(L.label(title, Semibold, 15, kInk));
        col.add(L.label(ts().ellipsize(Regular, 12, sub, 460), Regular, 12, kInk2));
        if (bar) {
            ui::Node& b = L.box().h(6).margin(YGEdgeTop, 8);
            float t = now();
            b.onPaint([&R, prog, t](const Rect& f) {
                R.rect(f, 3, fg(0.12f));
                if (prog >= 0) {
                    R.rect({f.x, f.y, std::max(6.f, f.w * std::clamp(prog, 0.f, 1.f)), f.h}, 3, kAccent);
                } else {   // not known yet: a segment sweeping across
                    float w = f.w * 0.25f, x = f.x + std::fmod(t * 0.6f, 1.25f) * f.w - w;
                    R.pushClip(f);
                    R.rect({x, f.y, w, f.h}, 3, kAccent);
                    R.popClip();
                }
            });
            col.add(b);
        }
        n.add(col);
        if (spin) {
            ui::Node& sp = L.box().size(20, 20).shrink(0);
            float t = now();
            sp.onPaint([&R, t](const Rect& f) {
                // eight dots, the bright one going round
                for (int i = 0; i < 8; i++) {
                    float a = i * 0.785398f;
                    float k = std::fmod(8 + i - std::floor(t * 10), 8.f) / 8.f;
                    float cx = f.cx() + std::cos(a) * 7, cy = f.cy() + std::sin(a) * 7;
                    R.rect({cx - 1.5f, cy - 1.5f, 3, 3}, 1.5f, fg(0.15f + 0.7f * (1 - k)));
                }
            });
            n.add(sp);
        }
    };
    g.rows.push_back(hero);
    if (st == State::Ready && n) {
        Row b = button(tr("Install all updates now"), tr("Update Now"), [] { upd::install(); });
        b.primary = true;
        b.detail = tr("You'll be asked for your password.");
        g.rows.push_back(b);
    }
    if (st == State::Done && u.rebootRequired) {
        Row b = button(tr("Some updates need a restart"), tr("Restart Now"), [this] {
            sheet_ = Sheet{true, false, false, false, tr("Restart now?"), tr("Open apps will be closed."), "", tr("Restart"),
                           [](const std::string&) { S::sessionAction(S::SessionAction::Restart); }};
            redraw();
        });
        b.primary = true;
        g.rows.push_back(b);
    }
    if (st == State::Failed) g.rows.push_back(button(tr("Try again"), tr("Try Again"), [] { upd::check(false); }));
    if (st == State::Ready || st == State::Done || st == State::Failed) {
        Row c = button(trf("Last checked: %1", whenText(u.lastCheck)), tr("Check Now"), [] { upd::check(true); });
        c.enabled = u.refreshable;
        if (!u.refreshable) c.detail = tr("Install pacman-contrib to check for new updates.");
        g.rows.push_back(c);
    }
    p.groups.push_back(g);

    if (st != State::Installing) {
        const mir::State& ms = mir::state();
        std::string where;
        if (ms.pm == upd::Pm::Apt) where = mir::host(ms.primary);
        else if (ms.pm == upd::Pm::Pacman) {
            auto use = mir::pacInUse();
            if (!use.empty()) where = mir::host(ms.pac[(size_t)use[0]].url) + (use.size() > 1 ? " +" + std::to_string(use.size() - 1) : "");
        }
        Group sv;
        sv.rows.push_back(withIcon(link(tr("Download Server"), [this] { openDownloadServer(); }, where), "globe", cBlue));
        p.groups.push_back(sv);
    }

    if (!u.pkgs.empty()) {
        // the first five (security first); the rest on their own page
        constexpr int kShown = 5;
        Group l{trn("%1 Update", "%1 Updates", n)};
        for (int i = 0; i < std::min(n, kShown); i++) l.rows.push_back(updateRow(u.pkgs[(size_t)i]));
        if (n > kShown)
            l.rows.push_back(link(tr("See More"), [this] { push(N_("All Updates"), [this] { return allUpdates(); }); },
                                  trf("%1 more", n - kShown)));
        p.groups.push_back(l);
    }
    if (!u.log.empty() && st != State::Checking) {
        Group d;
        d.rows.push_back(link(tr("Show Details"), [this] { push(N_("Details"), [this] { return updateLog(); }); }));
        p.groups.push_back(d);
    }
    return p;
}

// ------------------------------------------------------- Download Server (mirrors)
void SystemSettings::openDownloadServer() {
    if (!mir::busy()) mir::load();
    push(N_("Download Server"), [this] { return downloadServer(); });
}

// a country of the mirror list as shown: its English name, but the two made-up groups in words
static std::string countryName(const std::string& c) {
    if (c == "Other") return trc("mirror country", "Other");
    if (c == "Added") return trc("mirror country", "Added");
    return c;
}

static std::string msText(int ms) {
    return ms == -2 ? "" : ms < 0 ? tr("No answer") : std::to_string(ms) + " ms";
}

Page SystemSettings::downloadServer() {
    const mir::State& m = mir::state();
    const bool busy = mir::busy();
    Page p;
    auto ordinal = [](int i) {
        int n = i + 1;
        if (n == 1) return tr("First");
        if (i18n::thai()) return trf("No. %1", n);   // ลำดับที่ 2
        static const char* sfx[] = {"th", "st", "nd", "rd"};
        int k = n % 100 >= 11 && n % 100 <= 13 ? 0 : n % 10 <= 3 ? n % 10 : 0;
        return std::to_string(n) + sfx[k];
    };

    if (m.pm == upd::Pm::Apt) {
        // ---- where the distribution's own software comes from
        auto presets = mir::aptPresets();
        std::vector<std::string> opts;
        int sel = -1;
        for (size_t i = 0; i < presets.size(); i++) {
            opts.push_back(presets[i].label);
            std::string a = presets[i].uri, b = m.primary;
            while (!a.empty() && a.back() == '/') a.pop_back();
            if (a == b) sel = (int)i;
        }
        opts.push_back(tr("Other…"));
        std::string distro = m.distro == "ubuntu" ? "Ubuntu" : m.distro == "debian" ? "Debian" : m.distro;
        Group g{tr("Download From"), trf("Where %1's software and updates are downloaded from.", distro)};
        Row srv = popup(tr("Server"), opts, sel, [this, presets](int i) {
            if (i < (int)presets.size()) { mir::setPrimary(presets[(size_t)i].uri); return; }
            ask(tr("Use a Different Server"), trf("Enter the address of a mirror, for example %1", "https://mirror.example.org/ubuntu"),
                tr("Use"), false, [](const std::string& s) { mir::setPrimary(s); }, mir::state().primary);
        });
        srv.detail = m.primary.empty() ? tr("No server found in the software sources") : m.primary;
        srv.enabled = !busy;
        g.rows.push_back(withIcon(srv, "globe", cBlue));

        // ---- speed test
        Row t = button(m.running == mir::Op::Probe ? tr("Testing servers…") : tr("Find the fastest server"), tr("Test Speed"),
                       [] { mir::probe(); });
        t.enabled = !busy;
        t.detail = tr("Times the servers near you; this takes a few seconds.");
        g.rows.push_back(t);
        int shown = 0;
        for (auto& pr : m.probes) {
            if (shown++ >= 10) break;
            std::string url = pr.url;
            Row c = check(mir::host(url), url == m.primary, [url] { mir::setPrimary(url); });
            c.detail = msText(pr.ms) + (pr.ms >= 0 ? " · " + url : "");
            c.enabled = !busy && pr.ms >= 0;
            g.rows.push_back(c);
        }
        p.groups.push_back(g);

        // ---- components
        const std::map<std::string, const char*> what = {
            {"main", m.distro == "ubuntu" ? N_("Free software supported by Canonical") : N_("Free software")},
            {"restricted", N_("Proprietary drivers for devices")},
            {"universe", N_("Free software maintained by the community")},
            {"multiverse", N_("Software restricted by copyright or legal issues")},
            {"contrib", N_("Free software that depends on non-free software")},
            {"non-free", N_("Software with restrictive licences")},
            {"non-free-firmware", N_("Firmware for devices")}};
        Group c{trf("Software from %1", distro)};
        for (auto& comp : mir::aptComponents()) {
            auto it = what.find(comp);
            Row r = toggle(comp, mir::compOn(comp), [comp](bool on) { mir::setComp(comp, on); },
                           it == what.end() ? "" : tr(it->second));
            r.enabled = !busy && !(comp == "main");
            c.rows.push_back(r);
        }
        p.groups.push_back(c);

        // ---- everything else: PPAs, vendors
        Group o{tr("Other Software")};
        for (int i = 0; i < (int)m.entries.size(); i++) {
            const mir::AptEntry& e = m.entries[(size_t)i];
            if (mir::isPrimary(e) || e.uris.empty()) continue;
            std::string file = m.files[(size_t)e.file].path;
            file = file.substr(file.rfind('/') + 1);
            std::string suite = e.suites.empty() ? "" : e.suites[0];
            Row r = toggle(mir::host(e.uris[0]) + (suite.empty() || suite == "/" || suite == "./" ? "" : "  " + suite), e.enabled,
                           [i](bool on) { mir::setEntryEnabled(i, on); });
            std::string types;
            bool binaryOnly = true;
            for (auto& ty : e.types) {
                types += (types.empty() ? "" : ", ") + (ty == "deb-src" ? tr("Source") : tr("Binary"));
                binaryOnly = binaryOnly && ty != "deb-src";
            }
            std::string comps;
            for (auto& x : e.comps) comps += (comps.empty() ? "" : " ") + x;
            r.detail = file + (comps.empty() ? "" : " · " + comps) + (binaryOnly && e.types.size() == 1 ? "" : " · " + types);
            r.enabled = !busy;
            o.rows.push_back(r);
        }
        if (o.rows.empty()) o.rows.push_back(value(tr("No other software sources"), ""));
        p.groups.push_back(o);
    } else if (m.pm == upd::Pm::Pacman) {
        // ---- in use, in order
        auto use = mir::pacInUse();
        Group g{tr("Mirrors in Use"), tr("pacman tries them in this order and moves on when one fails.")};
        std::vector<std::string> order;
        for (size_t i = 0; i < use.size(); i++) order.push_back(ordinal((int)i));
        order.push_back(tr("Don't Use"));
        for (size_t i = 0; i < use.size(); i++) {
            const mir::PacMirror& pm = m.pac[(size_t)use[i]];
            std::string url = pm.url;
            int n = (int)use.size();
            Row r = popup(mir::host(url), order, (int)i, [url, n](int k) {
                if (k >= n) mir::setMirrorEnabled(url, false);
                else mir::moveTo(url, k);
            });
            std::string ms = msText(mir::probeMs(url));
            r.detail = countryName(pm.country) + (ms.empty() ? "" : " · " + ms);
            r.enabled = !busy && !(n == 1);
            g.rows.push_back(r);
        }
        if (use.empty()) g.rows.push_back(value(tr("No mirror is in use"), tr("pacman can't download anything")));
        Row add = button(tr("Add a mirror by its address"), tr("Add…"), [this] {
            ask(tr("Add a Mirror"), trf("Enter the mirror's address, for example %1", "https://mirror.example.org/archlinux"), tr("Add"), false,
                [](const std::string& s) { mir::addMirror(s); });
        });
        add.enabled = !busy;
        g.rows.push_back(add);
        p.groups.push_back(g);

        // ---- the others, by country
        Group c{tr("More Mirrors")};
        int sel = -1;
        std::vector<std::string> countries;
        for (size_t i = 0; i < m.countries.size(); i++) {
            countries.push_back(countryName(m.countries[i]));
            if (m.countries[i] == m.country) sel = (int)i;
        }
        Row cr = popup(tr("Country"), countries, sel, [](int i) {
            const auto& cs = mir::state().countries;
            if (i >= 0 && i < (int)cs.size()) mir::setCountry(cs[(size_t)i]);
        });
        cr.enabled = !busy;
        c.rows.push_back(withIcon(cr, "globe", cBlue));
        Row f = button(m.running == mir::Op::Fetch ? tr("Downloading the mirror list…") : tr("Latest mirrors from archlinux.org"),
                       tr("Update List"), [] { mir::fetchCountry(); });
        f.enabled = !busy;
        c.rows.push_back(f);
        Row t = button(m.running == mir::Op::Probe ? tr("Testing mirrors…") : trf("Test the mirrors in use and in %1", countryName(m.country)),
                       tr("Test Speed"), [] { mir::probe(); });
        t.enabled = !busy;
        c.rows.push_back(t);
        int ok = 0;
        for (auto& pr : m.probes) ok += pr.ms >= 0;
        if (ok) {
            Row u = button(trf("Use the %1 fastest, in order", std::min(ok, 3)), tr("Use Fastest"), [] { mir::useFastest(3); });
            u.enabled = !busy;
            c.rows.push_back(u);
        }
        std::vector<const mir::PacMirror*> rest;
        for (auto& pm : m.pac)
            if (!pm.enabled && pm.country == m.country) rest.push_back(&pm);
        // tested ones first, fastest first
        std::stable_sort(rest.begin(), rest.end(), [](auto* a, auto* b) {
            int x = mir::probeMs(a->url), y = mir::probeMs(b->url);
            auto key = [](int v) { return v >= 0 ? v : v == -2 ? 1000000 : 2000000; };
            return key(x) < key(y);
        });
        for (auto* pm : rest) {
            std::string url = pm->url;
            Row r = toggle(mir::host(url), false, [url](bool on) { if (on) mir::setMirrorEnabled(url, true); });
            std::string ms = msText(mir::probeMs(url));
            r.detail = url.rfind("https", 0) == 0 ? "HTTPS" : "HTTP";
            if (!ms.empty()) r.detail += " · " + ms;
            r.enabled = !busy;
            c.rows.push_back(r);
        }
        if (rest.empty())
            c.rows.push_back(value(m.country.empty() ? tr("No other mirrors in this list") : trf("No other mirrors in %1", countryName(m.country)), ""));
        p.groups.push_back(c);
    } else {
        Group g;
        g.rows.push_back(value(tr("No supported package manager"), tr("apt or pacman")));
        p.groups.push_back(g);
        return p;
    }

    // ---- saving
    Group s;
    if (!m.error.empty()) s.rows.push_back(withIcon(value(m.error.str(), ""), "exclamationmark.triangle.fill", cOrange));
    else if (!m.info.empty() && !busy) s.rows.push_back(withIcon(value(m.info.str(), ""), "checkmark", cGreen));
    const bool dirty = mir::dirty();
    if (m.running == mir::Op::Apply) {
        s.rows.push_back(value(tr("Saving and reloading the package lists…"), ""));
    } else {
        Row rv = button(dirty ? tr("You have changes that aren't saved yet") : tr("No changes"), tr("Revert"), [] { mir::load(); });
        rv.enabled = dirty && !busy;
        s.rows.push_back(rv);
        Row ap = button(tr("Save the changes and reload the package lists"), tr("Apply"), [] { mir::apply(); });
        ap.primary = true;
        ap.enabled = dirty && !busy;
        ap.detail = trf("You'll be asked for your password. A copy of each file is kept as %1.", ".sphere-bak");
        s.rows.push_back(ap);
    }
    p.groups.push_back(s);
    return p;
}

Row SystemSettings::updateRow(const upd::Pkg& k) {
    Row r = value(k.name, k.from.empty() ? k.to : k.from + "  →  " + k.to);
    if (k.security) r.detail = trf("Security · %1", k.repo);
    else if (!k.repo.empty()) r.detail = k.repo;
    if (k.security) r.trail = {"lock.fill"};
    return r;
}

Page SystemSettings::allUpdates() {
    const auto& pkgs = upd::status().pkgs;
    const int n = (int)pkgs.size();
    Page p;
    Group sec{tr("Security Updates")}, other{tr("Other Updates")};
    for (auto& k : pkgs) (k.security ? sec : other).rows.push_back(updateRow(k));
    if (sec.rows.empty()) other.title = trn("%1 Update", "%1 Updates", n);
    if (!sec.rows.empty()) p.groups.push_back(sec);
    if (!other.rows.empty()) p.groups.push_back(other);
    if (n == 0) {   // installed meanwhile
        Group g;
        g.rows.push_back(value(tr("No updates"), ""));
        p.groups.push_back(g);
    }
    return p;
}

Page SystemSettings::updateLog() {
    const auto& log = upd::status().log;
    Page p;
    Group g{tr("Package manager output")};
    Row out;
    out.kind = Kind::Custom;
    size_t first = log.size() > 200 ? log.size() - 200 : 0;
    std::vector<std::string> lines(log.begin() + (long)first, log.end());
    out.height = 20 + 15 * (float)lines.size();
    out.custom = [this, lines](ui::Node& n) {
        auto& R = r();
        ui::Node& b = layout().box().grow().h(15 * (float)lines.size());
        b.onPaint([this, &R, lines](const Rect& f) {
            float y = f.y;
            for (auto& l : lines) {
                ts().draw(R, Mono, 11, f.x, y, ts().ellipsize(Mono, 11, l, f.w), kInk2);
                y += 15;
            }
        });
        n.pad(12, 10).add(b);
    };
    g.rows.push_back(out);
    p.groups.push_back(g);
    return p;
}

Page SystemSettings::about() {
    const S::Machine& m = S::machine();
    Page p;
    p.heroIcon = "sphere";
    p.heroTitle = !m.model.empty() ? m.model : "SphereOS";
    p.heroText = trf("SphereOS %1 · Version %2", "Golden Gate", "0.2");
    // read once per language (the CPU line is translated: "(8 threads)")
    static i18n::Lang cachedFor = (i18n::Lang)-1;
    static std::string cpu, mem;
    if (cachedFor != i18n::lang()) cachedFor = i18n::lang(), cpu = sysinfo::cpuModel(), mem = sysinfo::memoryTotal();
    static const std::string gpu = r().glRendererName();
    Group g;
    g.rows.push_back(link(tr("Name"), [this] { rename(); }, m.prettyName.empty() ? m.hostname : m.prettyName));
    if (!m.vendor.empty()) g.rows.push_back(value(tr("Manufacturer"), m.vendor));
    if (!m.chassis.empty()) g.rows.push_back(value(tr("Chassis"), chassisName(m.chassis)));
    g.rows.push_back(value(tr("Processor"), cpu));
    g.rows.push_back(value(tr("Memory"), mem));
    g.rows.push_back(value(tr("Graphics"), gpu));
    p.groups.push_back(g);
    Group os{tr("Operating System")};
    os.rows.push_back(value("SphereOS", "Golden Gate 0.2"));
    if (!m.os.empty()) os.rows.push_back(value(tr("Distribution"), m.os));
    os.rows.push_back(value(tr("Kernel"), m.kernel));
    const char* wd = getenv("WAYLAND_DISPLAY");
    const char* cur = getenv("XDG_CURRENT_DESKTOP");
    os.rows.push_back(value(tr("Session"), std::string(cur && *cur ? cur : "Wayland").substr(0, std::string(cur && *cur ? cur : "Wayland").find(':')) + " · " + (wd ? wd : "wayland-0")));
    p.groups.push_back(os);
    Group d{tr("Displays")};
    for (auto& mo : S::monitors()) {
        char s[96];
        snprintf(s, sizeof s, "%d × %d · %.0f Hz", mo.width, mo.height, mo.refresh);
        d.rows.push_back(withIcon(value(mo.builtin ? tr("Built-in Display") : mo.product, s), "display", cBlue));
    }
    if (!d.rows.empty()) p.groups.push_back(d);
    Group st{tr("Storage")};
    for (auto& v : S::volumes())
        st.rows.push_back(withIcon(value(v.mount == "/" ? "Sphere HD" : v.mount.substr(v.mount.rfind('/') + 1),
                                         trf("%1 available of %2", bytes(v.free), bytes(v.total))), "internaldrive.fill", cGray));
    st.rows.push_back(link(tr("Storage Settings…"), [this] { push(N_("Storage"), [this] { return storage(); }); }));
    p.groups.push_back(st);
    return p;
}

Page SystemSettings::storage() {
    Page p;
    for (auto& v : S::volumes()) {
        Group g;
        g.title = v.mount == "/" ? "Sphere HD" : v.mount.substr(v.mount.rfind('/') + 1);
        Row bar;
        bar.kind = Kind::Custom;
        bar.height = 70;
        uint64_t used = v.total - v.free;
        float frac = v.total ? (float)used / v.total : 0;
        std::string txt = trf("%1 of %2 used", bytes(used), bytes(v.total));
        bar.custom = [this, frac, txt](ui::Node& n) {
            auto& L = layout();
            auto& R = r();
            n.column().align(YGAlignStretch).justify(YGJustifyCenter).pad(14, 0).gap(9);
            n.add(L.label(txt, Semibold, 13, kInk));
            ui::Node& b = L.box().h(16);
            b.onPaint([&R, frac](const Rect& f) {
                R.rect(f, 5, fg(0.10f));
                R.pushClip({f.x, f.y, std::max(10.f, f.w * frac), f.h});
                R.rectGradient(f, 5, frac > 0.9f ? cRed : Color::rgb(80, 160, 255), frac > 0.9f ? cRed : cBlue);
                R.popClip();
            });
            n.add(b);
        };
        g.rows.push_back(bar);
        g.rows.push_back(value(tr("Device"), v.device));
        g.rows.push_back(value(tr("Format"), v.fs));
        g.rows.push_back(value(tr("Available"), bytes(v.free)));
        p.groups.push_back(g);
    }
    Group t{tr("Recommendations")};
    t.rows.push_back(gsToggle(tr("Empty Trash automatically"), PRIV, "remove-old-trash-files", false,
                              tr("Delete items that have been in the Trash for a while")));
    t.rows.push_back(gsToggle(tr("Remove old temporary files"), PRIV, "remove-old-temp-files"));
    p.groups.push_back(t);
    return p;
}

Page SystemSettings::loginItems() {
    Page p;
    Group g{tr("Open at Login"), tr("These items open automatically when you log in.")};
    for (auto& li : S::loginItems()) {
        std::string id = li.id;
        Row r = toggle(li.name, li.enabled, [id](bool v) { S::setLoginItemEnabled(id, v); });
        r.detail = li.exec.size() > 60 ? li.exec.substr(0, 57) + "…" : li.exec;
        g.rows.push_back(r);
    }
    if (g.rows.empty()) g.rows.push_back(value(tr("No login items"), ""));
    p.groups.push_back(g);
    return p;
}

void SystemSettings::setLanguage(const std::string& code) {
    settings().setStr("language", code);   // "" (follow the system), "en", "th"
    saveSettings();                        // the shell tells the other apps; not this one
    if (i18n::reload()) languageChanged();
    redraw();
}

Page SystemSettings::language() {
    const S::Machine& m = S::machine();
    Page p;
    Group g{tr("Preferred Languages"), tr("The language of menus, dialogs and apps.")};
    // each language by its own name, whatever the language of the moment
    static const char* codes[] = {"", "en", "th"};
    std::string cur = i18n::setting();
    int sel = cur == "en" ? 1 : cur == "th" ? 2 : 0;
    Row lr = withIcon(popup(tr("Language"), {tr("Automatic"), "English", "ไทย"}, sel,
                            [this](int i) { setLanguage(codes[std::clamp(i, 0, 2)]); }),
                      "globe", cBlue);
    lr.detail = sel == 0 ? trf("Automatic: the system's language (%1)", i18n::thai() ? "ไทย" : "English") : "";
    g.rows.push_back(lr);
    const char* lang = getenv("LANG");
    g.rows.push_back(value(tr("System language"), m.locale.empty() ? (lang ? lang : "C") : m.locale));
    p.groups.push_back(g);
    Group r{tr("Region")};
    std::string region = S::gsString("org.gnome.system.locale", "region");
    r.rows.push_back(value(tr("Region formats"), region.empty() ? (m.locale.empty() ? tr("Default") : m.locale) : region));
    r.rows.push_back(link(tr("Time zone"), [this] { push(N_("Time Zone"), [this] { return timezonePicker(); }); }, m.timezone));
    r.rows.push_back(gsEnum(tr("Time format"), IFACE, "clock-format", {{"24h", tr("24-Hour")}, {"12h", tr("12-Hour")}}));
    time_t t = time(nullptr);
    tm now{};
    localtime_r(&t, &now);
    Row df = value(tr("Date format"), i18n::strftime(tr("%A, %B %-d, %Y"), now));
    df.detail = i18n::strftime(tr("%b %-d, %Y"), now) + "  " + clockTime(now);
    r.rows.push_back(df);
    p.groups.push_back(r);
    Group k{tr("Input Sources")};
    for (auto& [type, id] : S::inputSources())
        k.rows.push_back(withIcon(value(id, type == "xkb" ? tr("Keyboard layout") : cap(type)), "keyboard.fill", cGray));
    if (k.rows.empty() && !m.keymap.empty()) k.rows.push_back(value(tr("Keyboard layout"), m.keymap));
    if (!k.rows.empty()) p.groups.push_back(k);
    return p;
}

Page SystemSettings::dateTime() {
    const S::Machine& m = S::machine();
    Page p;
    Group g;
    time_t t = time(nullptr);
    tm now{};
    localtime_r(&t, &now);
    std::string when = i18n::strftime(clock12() ? tr("%b %-d, %Y at %-I:%M %p") : tr("%b %-d, %Y at %H:%M"), now);
    Row ntp = toggle(tr("Set time and date automatically"), m.ntp, [](bool v) { S::setNtp(v); }, tr("Synchronized with network time (NTP)"));
    ntp.enabled = m.canNtp;
    g.rows.push_back(ntp);
    g.rows.push_back(value(tr("Date and time"), when));
    p.groups.push_back(g);
    Group z;
    z.rows.push_back(gsToggle(tr("Set time zone automatically"), "org.gnome.desktop.datetime", "automatic-timezone", false,
                              tr("Uses your current location")));
    z.rows.push_back(link(tr("Time zone"), [this] { push(N_("Time Zone"), [this] { return timezonePicker(); }); }, m.timezone));
    p.groups.push_back(z);
    Group c{tr("Clock")};
    c.rows.push_back(gsEnum(tr("Time format"), IFACE, "clock-format", {{"24h", tr("24-Hour")}, {"12h", tr("12-Hour")}}));
    c.rows.push_back(gsToggle(tr("Show the day of the week"), IFACE, "clock-show-weekday"));
    c.rows.push_back(gsToggle(tr("Show the date"), IFACE, "clock-show-date"));
    c.rows.push_back(gsToggle(tr("Display the time with seconds"), IFACE, "clock-show-seconds"));
    p.groups.push_back(c);
    return p;
}

Page SystemSettings::timezonePicker() {
    static const std::vector<std::string> all = S::timezones();
    Page p;
    std::string cur = S::machine().timezone;
    std::map<std::string, Group> regions;
    for (auto& tz : all) {
        auto slash = tz.find('/');
        std::string region = slash == std::string::npos ? "" : tz.substr(0, slash);   // "": UTC, GMT... last
        std::string city = slash == std::string::npos ? tz : tz.substr(slash + 1);
        for (auto& ch : city) if (ch == '_') ch = ' ';
        Group& g = regions[region];
        g.title = region.empty() ? trc("time zones", "Other") : region;
        g.rows.push_back(check(city, tz == cur, [this, tz] {
            S::setTimezone(tz);
            back();
        }));
    }
    std::string curRegion = cur.substr(0, cur.find('/'));
    if (regions.count(curRegion)) p.groups.push_back(regions[curRegion]);   // current region first
    for (auto& [k, g] : regions)
        if (k != curRegion && !k.empty()) p.groups.push_back(g);
    if (regions.count("") && !curRegion.empty()) p.groups.push_back(regions[""]);
    return p;
}

Page SystemSettings::sharing() {
    Page p;
    Group g;
    g.rows.push_back(withIcon(link(tr("Local hostname"), [this] { rename(); }, S::machine().hostname + ".local"), "desktopcomputer", cGray));
    p.groups.push_back(g);
    Group s{tr("Services"), tr("Running system services (systemd). Start or stop them with administrator rights.")};
    static const std::tuple<const char*, const char*, const char*> svcs[] = {
        {N_("Remote Login (SSH)"), "ssh", "terminal.fill"}, {N_("File Sharing (Samba)"), "smbd", "folder.fill"},
        {N_("Printer Sharing (CUPS)"), "cups", "printer.fill"}, {N_("Local Network Discovery (Avahi)"), "avahi-daemon", "network"},
        {N_("Remote Desktop"), "gnome-remote-desktop", "display"}};
    for (auto& [label, unit, sym] : svcs)
        s.rows.push_back(withIcon(value(tr(label), serviceActive(unit) ? tr("On") : tr("Off")), sym, cGray));
    p.groups.push_back(s);
    return p;
}

// ------------------------------------------------------- Accessibility
Page SystemSettings::accessibility() {
    Page p;
    p.heroTitle = tr("Accessibility");
    p.heroText = tr("Personalize this computer in ways that work best for you with accessibility features.");
    p.heroIcon = "accessibility";
    p.heroTile = cBlue;
    Group v{tr("Vision")};
    v.rows.push_back(withIcon(gsToggle(tr("Screen Reader"), A11Y, "screen-reader-enabled", false, tr("Describes items on the screen aloud")),
                              "person.wave.2.fill", cBlue));
    v.rows.push_back(withIcon(gsToggle(tr("Zoom"), A11Y, "screen-magnifier-enabled", false, tr("Magnify the screen")), "plus.magnifyingglass", cBlue));
    v.rows.push_back(withIcon(gsToggle(tr("Increase contrast"), "org.gnome.desktop.a11y.interface", "high-contrast"), "circle.lefthalf.filled", cBlue));
    v.rows.push_back(withIcon(gsToggle(tr("Reduce motion"), IFACE, "enable-animations", true), "display", cBlue));
    {
        double f = S::gsDouble(IFACE, "text-scaling-factor", 1);
        std::vector<double> vals = {0.9, 1.0, 1.15, 1.25, 1.5, 1.75, 2.0};
        std::vector<std::string> names = {tr("Small"), tr("Default"), tr("Medium"), tr("Large"), tr("Larger"), tr("Extra Large"), tr("Largest")};
        int sel = -1;
        for (size_t i = 0; i < vals.size(); i++)
            if (std::fabs(vals[i] - f) < 0.01) sel = (int)i;
        Row r = withIcon(popup(tr("Text size"), names, sel, [vals](int i) { S::gsSetDouble(IFACE, "text-scaling-factor", vals[i]); }),
                         "textformat.size", cBlue);
        r.enabled = S::gsHas(IFACE, "text-scaling-factor");
        v.rows.push_back(r);
    }
    v.rows.push_back(withIcon(gsIntChoice(tr("Pointer size"), IFACE, "cursor-size",
                                          {{24, tr("Default")}, {32, tr("Medium")}, {48, tr("Large")}, {64, tr("Larger")}, {96, tr("Largest")}}),
                              "cursorarrow", cBlue));
    p.groups.push_back(v);
    Group h{tr("Hearing")};
    h.rows.push_back(withIcon(gsToggle(tr("Flash the screen"), WM, "visual-bell", false, tr("Flash the screen when an alert sound occurs")),
                              "ear", cBlue));
    p.groups.push_back(h);
    Group m{tr("Motor")};
    m.rows.push_back(withIcon(gsToggle(tr("On-screen keyboard"), A11Y, "screen-keyboard-enabled"), "keyboard.fill", cBlue));
    m.rows.push_back(withIcon(gsToggle(tr("Sticky keys"), A11YK, "stickykeys-enable", false, tr("Press modifier keys one at a time")),
                              "keyboard.fill", cBlue));
    m.rows.push_back(withIcon(gsToggle(tr("Slow keys"), A11YK, "slowkeys-enable", false, tr("Delay between a key press and its acceptance")),
                              "keyboard.fill", cBlue));
    m.rows.push_back(withIcon(gsToggle(tr("Mouse keys"), A11YK, "mousekeys-enable", false, tr("Move the pointer with the numeric keypad")),
                              "computermouse.fill", cBlue));
    p.groups.push_back(m);
    return p;
}

// ---------------------------------------------------------- Appearance
Page SystemSettings::appearance() {
    Page p;
    Group g;
    Row themes;
    themes.kind = Kind::Custom;
    themes.height = 104;
    std::string scheme = S::gsString(IFACE, "color-scheme", "default");
    int cur = scheme == "prefer-light" ? 0 : scheme == "prefer-dark" ? 1 : 2;
    themes.custom = [this, cur](ui::Node& n) {
        auto& L = layout();
        auto& R = r();
        n.row().align(YGAlignCenter).pad(14, 0).gap(6);
        n.add(L.label(tr("Appearance"), Regular, 13, kInk).grow());
        const char* names[3] = {N_("Light"), N_("Dark"), N_("Auto")};
        const char* vals[3] = {"prefer-light", "prefer-dark", "default"};
        for (int k = 0; k < 3; k++) {
            bool sel = k == cur;
            ui::Node& opt = L.box().column().align(YGAlignCenter).gap(7).w(84).hit(std::string("scheme:") + vals[k]);
            ui::Node& th = L.box().size(68, 46);
            th.onPaint([&R, k, sel](const Rect& f) {
                Color light = Color::rgb(222, 226, 234), dark = Color::rgb(36, 38, 44);
                R.rect(f, 7, k == 0 ? light : dark);
                if (k == 2) { R.pushClip({f.x, f.y, f.w / 2, f.h}); R.rect(f, 7, light); R.popClip(); }
                Rect win{f.x + 10, f.y + 9, f.w - 20, f.h - 18};
                for (int half = 0; half < (k == 2 ? 2 : 1); half++) {
                    bool lt = k == 0 || (k == 2 && half == 0);
                    if (k == 2) R.pushClip(half == 0 ? Rect{f.x, f.y, f.w / 2, f.h} : Rect{f.cx(), f.y, f.w / 2, f.h});
                    R.rect(win, 4, lt ? Color::white() : Color::rgb(64, 66, 72));
                    R.rect({win.x + 4, win.y + 4, win.w * 0.45f, 4}, 2, kAccent);
                    R.rect({win.x + 4, win.y + 11, win.w * 0.7f, 3}, 1.5f, lt ? Color::black(0.12f) : Color::white(0.18f));
                    if (k == 2) R.popClip();
                }
                if (sel) R.rectBorder(f.inset(-3), 10, Color::black(0), 2.5f, kAccent);
                else R.rectBorder(f, 7, Color::black(0), 0.5f, fg(0.15f));
            });
            opt.add(th);
            opt.add(L.label(tr(names[k]), sel ? Semibold : Regular, 11.5f, sel ? kInk : kInk2));
            n.add(opt);
        }
    };
    g.rows.push_back(themes);
    if (S::gsHas(IFACE, "accent-color")) {   // GNOME 47+
        Row acc;
        acc.kind = Kind::Custom;
        acc.height = 44;
        std::string a = S::gsString(IFACE, "accent-color");
        acc.custom = [this, a](ui::Node& n) {
            auto& L = layout();
            auto& R = r();
            n.row().align(YGAlignCenter).pad(14, 0).gap(9);
            n.add(L.label(tr("Accent color"), Regular, 13, kInk).grow());
            static const std::pair<const char*, Color> cols[] = {
                {"blue", cBlue}, {"purple", cPurple}, {"pink", cPink}, {"red", cRed}, {"orange", cOrange},
                {"yellow", Color::rgb(255, 204, 0)}, {"green", cGreen}, {"teal", cTeal}, {"slate", cGray}};
            for (auto& [name, c] : cols) {
                bool sel = a == name;
                ui::Node& dot = L.box().size(18, 18).hit(std::string("accent:") + name);
                Color cc = c;
                dot.onPaint([&R, cc, sel](const Rect& f) {
                    R.rectGradient(f, f.w / 2, lighter(cc), cc);
                    R.rectBorder(f, f.w / 2, Color::black(0), 0.5f, Color::black(0.3f));
                    if (sel) R.rect(Rect{f.cx() - 3, f.cy() - 3, 6, 6}, 3, Color::white());
                });
                n.add(dot);
            }
        };
        g.rows.push_back(acc);
    }
    p.groups.push_back(g);
    Group s;
    s.rows.push_back(gsToggle(tr("Always show scroll bars"), IFACE, "overlay-scrolling", true));
    s.rows.push_back(gsEnum(tr("Font smoothing"), IFACE, "font-antialiasing",
                            {{"grayscale", tr("Standard")}, {"rgba", tr("Subpixel (LCD)")}, {"none", tr("Off")}}));
    s.rows.push_back(gsEnum(tr("Font hinting"), IFACE, "font-hinting",
                            {{"none", tr("None")}, {"slight", tr("Slight")}, {"medium", tr("Medium")}, {"full", tr("Full")}}));
    s.rows.push_back(value(tr("Interface font"), S::gsString(IFACE, "font-name", "—")));
    s.rows.push_back(value(tr("Icon theme"), S::gsString(IFACE, "icon-theme", "—")));
    p.groups.push_back(s);
    return p;
}

// ------------------------------------------------------ Control Center
Page SystemSettings::controlCenter() {
    Page p;
    Group cc{tr("Control Center Modules"), tr("These modules always appear in Control Center.")};
    for (auto [label, sym, col] : {std::tuple{N_("Wi-Fi"), "wifi", cBlue}, {N_("Bluetooth"), "mb:bluetooth", cBlue},
                                   {N_("Focus"), "moon.fill", cIndigo}, {N_("Display"), "sun.max.fill", cBlue},
                                   {N_("Sound"), "speaker.wave.3.fill", cPink}, {N_("Now Playing"), "play.fill", cPink}})
        cc.rows.push_back(withIcon(value(tr(label), tr("Show in Control Center")), sym, col));
    p.groups.push_back(cc);
    Group mb{tr("Menu Bar")};
    mb.rows.push_back(withIcon(gsToggle(tr("Battery percentage"), IFACE, "show-battery-percentage"), "battery.100percent", cGreen));
    mb.rows.push_back(withIcon(toggle(tr("Spotlight"), settings().flag("menubar.spotlight"), [this](bool v) {
        settings().set("menubar.spotlight", v ? 1 : 0);
        saveSettings();
    }), "magnifyingglass", cGray));
    p.groups.push_back(mb);
    Group clk{tr("Clock")};
    clk.rows.push_back(gsEnum(tr("Time format"), IFACE, "clock-format", {{"24h", tr("24-Hour")}, {"12h", tr("12-Hour")}}));
    clk.rows.push_back(gsToggle(tr("Show the day of the week"), IFACE, "clock-show-weekday"));
    clk.rows.push_back(gsToggle(tr("Show the date"), IFACE, "clock-show-date"));
    clk.rows.push_back(gsToggle(tr("Display the time with seconds"), IFACE, "clock-show-seconds"));
    p.groups.push_back(clk);
    return p;
}

// ------------------------------------------------------ Desktop & Dock
Page SystemSettings::dock() {
    Page p;
    Group g{tr("Dock")};
    float sz = settings().num("dock.size");
    if (sz <= 0) sz = 56;
    g.rows.push_back(slider(tr("Size"), (sz - 32) / 40, [this](float v) {
        settings().set("dock.size", std::round(32 + v * 40));
        saveSettings();
    }, "dock.rectangle", "dock.rectangle"));
    g.rows.push_back(toggle(tr("Magnification"), settings().flag("dock.magnify"), [this](bool v) {
        settings().set("dock.magnify", v ? 1 : 0);
        saveSettings();
    }, tr("Enlarge icons under the pointer")));
    g.rows.push_back(toggle(tr("Show indicators for open applications"), settings().flag("dock.indicators"), [this](bool v) {
        settings().set("dock.indicators", v ? 1 : 0);
        saveSettings();
    }));
    g.rows.push_back(toggle(tr("Minimize windows into application icon"), settings().flag("dock.minimizeToApp"), [this](bool v) {
        settings().set("dock.minimizeToApp", v ? 1 : 0);
        saveSettings();
    }, tr("Off: each minimized window gets its own tile next to the Trash")));
    p.groups.push_back(g);
    Group w{tr("Windows")};
    w.rows.push_back(gsEnum(tr("Double-click a window's title bar to"), WM, "action-double-click-titlebar",
                            {{"toggle-maximize", tr("Zoom")}, {"minimize", tr("Minimize")}, {"none", tr("Do Nothing")}}));
    w.rows.push_back(gsToggle(tr("Drag windows to screen edges to tile"), "org.gnome.mutter", "edge-tiling"));
    Row ff = toggle(tr("Focus follows the pointer"), S::gsString(WM, "focus-mode", "click") != "click",
                    [](bool v) { S::gsSetString(WM, "focus-mode", v ? "sloppy" : "click"); });
    ff.enabled = S::gsHas(WM, "focus-mode");
    w.rows.push_back(ff);
    w.rows.push_back(gsToggle(tr("Hot corner shows all windows"), IFACE, "enable-hot-corners"));
    p.groups.push_back(w);
    return p;
}

// ----------------------------------------------------------- Displays
void SystemSettings::changeDisplay(const S::DisplayChange& c) {
    std::string err;
    if (!S::applyDisplay(c, true, &err)) {   // ask Mutter first; nothing changes yet
        alert(tr("This display setting isn't supported"), err);
        return;
    }
    if (!S::applyDisplay(c, false, &err)) alert(tr("Could not change the display"), err);
    else if (S::displaysApplyAtLogin())
        alert(tr("Log out to use the new setting"), tr("SphereOS sets up displays when you log in. The change is saved and "
                                                       "takes effect the next time you log in."));
    redraw();
}

Page SystemSettings::displays() {
    Page p;
    bool brightnessShown = false, canSet = S::canConfigureDisplays();
    int active = 0;
    for (auto& mo : S::monitors()) active += mo.active;
    for (auto& mo : S::monitors()) {
        if (!mo.active) continue;
        Group g;
        if (active > 1) g.title = mo.builtin ? tr("Built-in Display") : mo.product;
        std::string con = mo.connector;
        g.rows.push_back(withIcon(withDetail(value(mo.builtin ? tr("Built-in Display") : mo.product, mo.connector),
                                             mo.primary && active > 1 ? trf("%1 · Main display", mo.vendor) : mo.vendor), "display", cBlue));
        if (mo.builtin && S::hasBacklight() && !brightnessShown) {
            brightnessShown = true;
            g.rows.push_back(slider(tr("Brightness"), S::brightness(), [](float v) { S::setBrightness(v); }, "sun.min", "sun.max.fill"));
            if (!S::displaysApplyAtLogin() && !S::displaysLive())   // (GNOME's settings daemon; not in the SphereOS session)
                g.rows.push_back(gsToggle(tr("Automatically adjust brightness"), POWER, "ambient-enabled"));
        }
        if (!canSet) {
            char res[64], hz[32], sc[32];
            snprintf(res, sizeof res, "%d × %d", mo.width, mo.height);
            snprintf(hz, sizeof hz, "%.0f Hz", mo.refresh);
            snprintf(sc, sizeof sc, "%.0f%%", mo.scale * 100);
            g.rows.push_back(value(tr("Resolution"), res));
            g.rows.push_back(value(tr("Refresh rate"), hz));
            g.rows.push_back(value(tr("Scale"), sc));
            p.groups.push_back(g);
            continue;
        }
        if (active > 1)
            g.rows.push_back(popup(tr("Use as"), {tr("Main display"), tr("Extended display")}, mo.primary ? 0 : 1, [this, con](int i) {
                if (i == 0) changeDisplay({con, "", 0, -1, true});
            }));
        // resolutions: unique sizes, largest first
        const S::DisplayMode* cur = nullptr;
        for (auto& m : mo.modes)
            if (m.current) cur = &m;
        std::vector<std::pair<int, int>> sizes;
        std::pair<int, int> prefSize{0, 0};
        for (auto& m : mo.modes) {
            if (m.preferred) prefSize = {m.width, m.height};
            if (std::find(sizes.begin(), sizes.end(), std::pair{m.width, m.height}) == sizes.end()) sizes.push_back({m.width, m.height});
        }
        std::sort(sizes.begin(), sizes.end(), [](auto a, auto b) { return a.first * a.second > b.first * b.second; });
        std::vector<std::string> resNames;
        int resSel = -1;
        for (size_t i = 0; i < sizes.size(); i++) {
            char b[64];
            snprintf(b, sizeof b, "%d × %d", sizes[i].first, sizes[i].second);
            resNames.push_back(sizes[i] == prefSize ? trf("%1 (Default)", b) : std::string(b));
            if (sizes[i] == std::pair{mo.width, mo.height}) resSel = (int)i;
        }
        auto modes = mo.modes;
        double curRate = mo.refresh;
        bool curVar = cur && cur->variable;
        g.rows.push_back(popup(tr("Resolution"), resNames, resSel, [this, con, sizes, modes, curRate, curVar](int i) {
            // keep the refresh rate (and VRR) as close as the new size allows
            const S::DisplayMode* best = nullptr;
            for (auto& m : modes) {
                if (std::pair{m.width, m.height} != sizes[i]) continue;
                auto cost = [&](const S::DisplayMode& x) { return std::fabs(x.refresh - curRate) + (x.variable != curVar ? 1000 : 0); };
                if (!best || cost(m) < cost(*best)) best = &m;
            }
            if (best) changeDisplay({con, best->id});
        }));
        // refresh rates of the current size; "+vrr" modes become "Variable"
        std::vector<std::string> rateNames, rateIds;
        int rateSel = -1;
        for (auto& m : mo.modes) {
            if (m.width != mo.width || m.height != mo.height) continue;
            char hz[32];
            snprintf(hz, sizeof hz, "%.0f Hz", m.refresh);
            std::string b = m.variable ? trf("Variable (up to %1)", hz) : std::string(hz);
            auto it = std::find(rateNames.begin(), rateNames.end(), b);
            if (it == rateNames.end()) {
                rateNames.push_back(b);
                rateIds.push_back(m.id);
                if (m.current) rateSel = (int)rateNames.size() - 1;
            } else if (m.current) {   // several modes round to the same label: keep the current one
                rateSel = (int)(it - rateNames.begin());
                rateIds[rateSel] = m.id;
            }
        }
        if (rateNames.size() > 1)
            g.rows.push_back(popup(tr("Refresh rate"), rateNames, rateSel, [this, con, rateIds](int i) { changeDisplay({con, rateIds[i]}); }));
        else if (!rateNames.empty())
            g.rows.push_back(value(tr("Refresh rate"), rateNames[0]));
        // scales the current mode supports, with the size the desktop then looks like
        if (cur && !cur->scales.empty()) {
            std::vector<std::string> scNames;
            std::vector<double> scales = cur->scales;
            int scSel = -1;
            bool rot = mo.transform % 2 == 1;
            int w = rot ? mo.height : mo.width, h = rot ? mo.width : mo.height;
            for (size_t i = 0; i < scales.size(); i++) {
                char pc[16], sz[48];
                snprintf(pc, sizeof pc, "%.0f%%", scales[i] * 100);
                snprintf(sz, sizeof sz, "%d × %d", (int)std::lround(w / scales[i]), (int)std::lround(h / scales[i]));
                std::string b = trf("%1  ·  looks like %2", pc, sz);
                scNames.push_back(std::fabs(scales[i] - cur->preferredScale) < 0.01 ? trf("%1 (Default)", b) : b);
                if (std::fabs(scales[i] - mo.scale) < 0.01) scSel = (int)i;
            }
            Row sr = popup(tr("Scale"), scNames, scSel, [this, con, scales](int i) { changeDisplay({con, "", scales[i]}); });
            g.rows.push_back(sr);
        }
        g.rows.push_back(popup(tr("Rotation"), {tr("Standard"), "90°", "180°", "270°"}, (int)(mo.transform & 3),
                               [this, con](int i) { changeDisplay({con, "", 0, i}); }));
        p.groups.push_back(g);
    }
    if (!brightnessShown && S::hasBacklight()) {
        Group g;
        g.rows.push_back(slider(tr("Brightness"), S::brightness(), [](float v) { S::setBrightness(v); }, "sun.min", "sun.max.fill"));
        p.groups.insert(p.groups.begin(), g);
    }
    if (canSet)
        for (auto& g : p.groups)
            if (!g.rows.empty() && g.rows[0].icon == "display") {
                g.subtitle = S::displaysApplyAtLogin() ? tr("Changes take effect the next time you log in.")
                             : S::displaysLive()          ? ""
                                                          : tr("You'll be asked to keep a new setting; otherwise it reverts after 20 seconds.");
                break;
            }
    if (S::displaysApplyAtLogin() || S::displaysLive()) return p;   // Night Shift is GNOME's settings daemon: not here
    Group n{tr("Night Shift"), tr("Shifts the colors of the display to the warmer end of the spectrum after dark.")};
    n.rows.push_back(gsToggle(tr("Night Shift"), COLOR, "night-light-enabled"));
    Row sch = toggle(tr("Sunset to sunrise"), S::gsBool(COLOR, "night-light-schedule-automatic", true),
                     [](bool v) { S::gsSetBool(COLOR, "night-light-schedule-automatic", v); }, tr("Follows your location's sunset"));
    sch.enabled = S::gsHas(COLOR, "night-light-schedule-automatic");
    n.rows.push_back(sch);
    if (S::gsHas(COLOR, "night-light-temperature")) {
        int t = S::gsInt(COLOR, "night-light-temperature", 2700);   // 1700 K (more warm) .. 4700 K (less warm)
        n.rows.push_back(slider(tr("Color temperature"), 1 - (t - 1700) / 3000.f,
                                [](float v) { S::gsSetInt(COLOR, "night-light-temperature", (int)std::lround(4700 - v * 3000)); },
                                "sun.min", "sun.max.fill"));
    }
    p.groups.push_back(n);
    return p;
}

// ----------------------------------------------------------- Wallpaper
Page SystemSettings::wallpaper() {
    Page p;
    std::string uri = S::gsString(BG, S::gsString(IFACE, "color-scheme") == "prefer-dark" ? "picture-uri-dark" : "picture-uri");
    std::string desktop;
    if (!uri.empty())
        if (gchar* f = g_filename_from_uri(uri.c_str(), nullptr, nullptr)) { desktop = f; g_free(f); }
    std::string own = settings().str("wallpaper");
    bool procedural = own == "procedural";
    std::string shown = procedural ? "" : !own.empty() ? own : desktop;
    {   // a picture chosen from anywhere is offered first
        auto& ws = wallpapers();
        if (!shown.empty() && S::isPicture(shown) && std::find(ws.begin(), ws.end(), shown) == ws.end())
            ws.insert(ws.begin(), shown);
    }
    Group g;
    Row hero;
    hero.kind = Kind::Custom;
    hero.height = 112;
    hero.custom = [this, shown](ui::Node& n) {
        auto& L = layout();
        auto& R = r();
        n.row().align(YGAlignCenter).pad(12, 12).gap(14);
        ui::Node& th = L.box().size(136, 86);
        th.onPaint([&R, shown](const Rect& f) {
            gfx::Texture t = shown.empty() ? gfx::Texture{} : R.loadImageAsync(shown, 272, 172);
            if (t.id) R.image(f, t.id, 8);
            else {
                R.rectGradient(f, 8, Color::rgb(255, 160, 90), Color::rgb(120, 40, 90));
                R.icon(f.inset(26), 100, Color::white(0.9f));
            }
            R.rectBorder(f, 8, Color::black(0), 0.5f, fg(0.15f));
        });
        n.add(th);
        ui::Node& col = L.box().column().grow().shrink(1).gap(4);
        std::string name = shown.empty() ? "Golden Gate" : shown.substr(shown.rfind('/') + 1);
        col.add(L.label(name, Semibold, 13, kInk));
        col.add(L.label(shown.empty() ? tr("SphereOS built-in scene") : shown.substr(0, shown.rfind('/')), Regular, 11, kInk2));
        n.add(col);
    };
    g.rows.push_back(hero);
    g.rows.push_back(gsEnum(tr("Fit"), BG, "picture-options",
                            {{"zoom", tr("Fill Screen")}, {"scaled", tr("Fit to Screen")}, {"stretched", tr("Stretch to Fill Screen")},
                             {"centered", tr("Center")}, {"wallpaper", tr("Tile")}, {"spanned", tr("Span Displays")}}));
    g.rows.push_back(button(tr("Use a picture of your own"), tr("Choose…"), [this] { chooseWallpaper(); }));
    if (!own.empty())
        g.rows.push_back(button(tr("SphereOS shows its own wallpaper"), tr("Use Desktop Wallpaper"), [this] {
            settings().setStr("wallpaper", "");
            saveSettings();
        }));
    p.groups.push_back(g);
    Group pics{tr("Pictures")};
    Row grid;
    grid.kind = Kind::Custom;
    size_t n = wallpapers().size() + 1;
    grid.height = (float)((n + 3) / 4) * 76.f + 20;
    std::string sel = procedural ? "" : shown;
    grid.custom = [this, sel, procedural](ui::Node& nd) {
        auto& L = layout();
        auto& R = r();
        nd.row().wrap().pad(12, 10).gap(12, 10).alignContent(YGAlignFlexStart).align(YGAlignFlexStart);
        const auto& ws = wallpapers();
        for (size_t i = 0; i <= ws.size(); i++) {
            bool builtin = i == ws.size();
            std::string path = builtin ? "" : ws[i];
            bool on = builtin ? procedural : path == sel;
            std::string hid = "wall:" + std::to_string(i);
            bool hot = hover() == hid;
            ui::Node& th = L.box().size(108, 66).hit(hid);
            th.onPaint([&R, path, on, hot, builtin](const Rect& f) {
                if (builtin) {
                    R.rectGradient(f, 7, Color::rgb(255, 160, 90), Color::rgb(120, 40, 90));
                    R.icon(f.inset(18, 14), 100, Color::white(0.9f));
                } else {
                    gfx::Texture t = R.loadImageAsync(path, 216, 132);
                    if (t.id) R.image(f, t.id, 7);
                    else R.rect(f, 7, Color::rgb(60, 60, 64));
                }
                if (on) R.rectBorder(f.inset(-3), 9, Color::black(0), 2.5f, kAccent);
                else if (hot) R.rectBorder(f.inset(-2), 8, Color::black(0), 1.5f, fg(0.35f));
            });
            nd.add(th);
        }
    };
    pics.rows.push_back(grid);
    p.groups.push_back(pics);
    return p;
}

void SystemSettings::useWallpaper(const std::string& path) {
    // the desktop setting (GNOME's, which the shell follows); SphereOS's own override is cleared so it shows
    S::setWallpaper(path);
    settings().setStr("wallpaper", "");
    saveSettings();
    auto& ws = wallpapers();
    if (std::find(ws.begin(), ws.end(), path) == ws.end()) ws.insert(ws.begin(), path);
    refreshArea();
    redraw();
}

void SystemSettings::chooseWallpaper() {
    std::string pics = sysinfo::homeDir() + "/Pictures";
    auto take = [this](std::vector<std::string> paths) {
        if (paths.empty()) return;   // cancelled
        if (!S::isPicture(paths[0])) {
            alert(tr("This file isn't a picture"), tr("Choose a JPEG, PNG, WebP, HEIC or similar image."));
            return;
        }
        useWallpaper(paths[0]);
    };
    if (S::pickFiles(tr("Choose a Wallpaper"), {"image/*"}, pics, false, take)) return;
    // no desktop portal: zenity, without blocking the window
    if (system("command -v zenity >/dev/null 2>&1") == 0) {
        std::string out = "/tmp/sphere-settings-pick-" + std::to_string(getpid());
        std::string cmd = "zenity --file-selection --title='Choose a Wallpaper' --file-filter='Pictures | *.jpg *.jpeg *.png "
                          "*.webp *.bmp *.gif *.tif *.tiff *.avif *.heic *.JPG *.JPEG *.PNG' --filename='" + pics + "/' > '" +
                          out + ".part' 2>/dev/null; mv '" + out + ".part' '" + out + "'";
        if (pid_t pid = fork(); pid == 0) {   // double fork: no zombie left behind
            setsid();
            if (fork() == 0) execl("/bin/sh", "sh", "-c", cmd.c_str(), (char*)nullptr);
            _exit(0);
        } else if (pid > 0) waitpid(pid, nullptr, 0);
        pickResult_ = out;
        pickTake_ = take;
        return;
    }
    alert(tr("No file chooser"), tr("Install xdg-desktop-portal-gtk (or zenity), or put pictures in ~/Pictures/Wallpapers."));
}

// -------------------------------------------------------- Notifications
Page SystemSettings::notifications() {
    Page p;
    Group g{tr("Notification Center")};
    g.rows.push_back(gsToggle(tr("Show notification banners"), NOTIF, "show-banners"));
    g.rows.push_back(gsToggle(tr("Show previews on the lock screen"), NOTIF, "show-in-lock-screen"));
    p.groups.push_back(g);
    Group a{tr("Application Notifications")};
    for (auto& id : S::notificationApps()) {
        std::string i = id;
        a.rows.push_back(toggle(S::appDisplayName(id), S::notificationsEnabled(id), [i](bool v) { S::setNotificationsEnabled(i, v); }));
    }
    if (a.rows.empty()) a.rows.push_back(value(tr("No applications have sent notifications"), ""));
    p.groups.push_back(a);
    return p;
}

// --------------------------------------------------------------- Sound
Page SystemSettings::sound() {
    const S::Audio& a = S::audio();
    Page p;
    static std::string outputError, inputError;   // the last pick that failed (a device in use...)

    // Audio Output: what the hardware has (ALSA), whether or not the sound server opened it
    Group o{tr("Audio Output")};
    o.subtitle = outputError;
    if (a.ok) {
        o.rows.push_back(slider(tr("Output volume"), a.volume, [](float v) { S::setVolume(v); }, "speaker.fill", "speaker.wave.3.fill"));
        o.rows.push_back(toggle(tr("Mute"), a.muted, [](bool v) { S::setMuted(v); }));
    }
    for (auto& d : a.alsa) {
        S::AlsaOutput copy = d;
        Row r = check(tr(d.name), d.active, [this, copy] {
            std::string err;
            if (S::setAlsaOutput(copy, &err)) {
                outputError.clear();
                settings().setStr("sound.output", copy.pcm);   // the shell reopens it after a restart
                saveSettings();
            } else {
                outputError = err;
            }
        });
        r.detail = !d.plugged ? tr("Not connected") : !d.detail.empty() ? d.detail : d.sink.empty() ? d.pcm : "";
        r.enabled = d.plugged && a.ok;
        r.icon = d.kind == S::AlsaOutput::Headphones ? "headphones" : d.kind == S::AlsaOutput::Hdmi ? "tv"
               : d.kind == S::AlsaOutput::Usb ? "hifispeaker.fill" : "speaker.wave.3.fill";
        r.tile = d.active ? cPink : cGray;
        o.rows.push_back(r);
    }
    // the server's other outputs: Bluetooth, network, virtual
    for (auto& d : a.outputs) {
        if (d.name == "auto_null" || d.alsaCard >= 0 || !d.alsaPath.empty()) continue;
        bool alsaKnown = false;
        for (auto& x : a.alsa) alsaKnown = alsaKnown || x.sink == d.name;
        if (alsaKnown) continue;
        std::string n = d.name;
        Row r = check(d.description, d.isDefault, [this, n] {
            S::setDefaultOutput(n);
            outputError.clear();
            settings().setStr("sound.output", "");
            saveSettings();
        });
        r.icon = n.find("bluez") != std::string::npos ? "airpods" : "hifispeaker.fill";
        r.tile = d.isDefault ? cPink : cGray;
        o.rows.push_back(r);
    }
    if (a.alsa.empty() && o.rows.size() <= 2) o.rows.push_back(value(tr("Output"), tr("No sound cards found (ALSA)")));
    if (!a.ok) o.rows.push_back(value(tr("Sound server"), tr("Not running (PipeWire or PulseAudio): outputs can't be switched")));
    p.groups.push_back(o);

    // Audio Input: the microphones ALSA has (built-in, the mic / headset jack, USB), then the server's others
    Group i{tr("Audio Input")};
    i.subtitle = inputError;
    if (a.ok) {
        i.rows.push_back(slider(tr("Input volume"), a.inputVolume, [](float v) { S::setInputVolume(v); }, "microphone.fill", "microphone.fill"));
        i.rows.push_back(toggle(tr("Mute input"), a.inputMuted, [](bool v) { S::setInputMuted(v); }));
    }
    for (auto& d : a.alsaIn) {
        S::AlsaInput copy = d;
        Row r = check(tr(d.name), d.active, [this, copy] {
            std::string err;
            if (S::setAlsaInput(copy, &err)) {
                inputError.clear();
                settings().setStr("sound.input", copy.pcm);   // the shell reopens it after a restart
                saveSettings();
            } else {
                inputError = err;
            }
        });
        r.detail = !d.plugged ? tr("Not connected") : !d.detail.empty() ? d.detail : d.sink.empty() ? d.pcm : "";
        r.enabled = d.plugged && a.ok;
        r.icon = d.kind == S::AlsaOutput::MicJack ? "headset" : "microphone.fill";
        r.tile = d.active ? cOrange : cGray;
        i.rows.push_back(r);
    }
    for (auto& d : a.inputs) {   // Bluetooth headsets, network and virtual sources
        if (d.alsaCard >= 0 || !d.alsaPath.empty()) continue;
        bool alsaKnown = false;
        for (auto& x : a.alsaIn) alsaKnown = alsaKnown || x.sink == d.name;
        if (alsaKnown) continue;
        std::string n = d.name;
        Row r = check(d.description, d.isDefault, [this, n] {
            S::setDefaultInput(n);
            inputError.clear();
            settings().setStr("sound.input", "");
            saveSettings();
        });
        r.icon = n.find("bluez") != std::string::npos ? "airpods" : "microphone.fill";
        r.tile = d.isDefault ? cOrange : cGray;
        i.rows.push_back(r);
    }
    if (a.alsaIn.empty() && i.rows.size() <= 2) i.rows.push_back(value(tr("Input"), tr("No microphones found (ALSA)")));
    p.groups.push_back(i);
    if (!a.ok) return p;

    Group s{tr("Sound Effects")};
    s.rows.push_back(gsToggle(tr("Play user interface sound effects"), SOUND, "event-sounds"));
    s.rows.push_back(gsToggle(tr("Play feedback when volume is changed"), SOUND, "input-feedback-sounds"));
    s.rows.push_back(gsToggle(tr("Allow volume above 100%"), SOUND, "allow-volume-above-100-percent"));
    p.groups.push_back(s);
    return p;
}

// --------------------------------------------------------------- Focus
Page SystemSettings::focus() {
    Page p;
    p.heroTitle = tr("Focus");
    p.heroText = tr("Focus lets you silence notifications. Turn it on when you need to concentrate or step away.");
    p.heroIcon = "moon.fill";
    p.heroTile = cIndigo;
    bool dnd = !S::gsBool(NOTIF, "show-banners", true);
    Group g;
    g.rows.push_back(withIcon(toggle(tr("Do Not Disturb"), dnd, [this](bool v) {
        S::gsSetBool(NOTIF, "show-banners", !v);
        settings().set("focus", v ? 1 : 0);   // the shell's Control Center
        saveSettings();
    }, tr("Silences notification banners on this computer")), "moon.fill", cIndigo));
    p.groups.push_back(g);
    Group o;
    o.rows.push_back(gsToggle(tr("Show notifications on the lock screen"), NOTIF, "show-in-lock-screen"));
    p.groups.push_back(o);
    return p;
}

// --------------------------------------------------------- Lock Screen
Page SystemSettings::lockScreen() {
    Page p;
    Group g;
    g.rows.push_back(gsIntChoice(tr("Turn display off when inactive"), "org.gnome.desktop.session", "idle-delay",
                                 {{60, minutes(1)}, {120, minutes(2)}, {300, minutes(5)}, {600, minutes(10)},
                                  {900, minutes(15)}, {1800, minutes(30)}, {3600, hours(1)}, {0, tr("Never")}}));
    g.rows.push_back(gsIntChoice(tr("Sleep on power adapter when inactive"), POWER, "sleep-inactive-ac-timeout",
                                 {{900, minutes(15)}, {1200, minutes(20)}, {1800, minutes(30)}, {3600, hours(1)},
                                  {7200, hours(2)}, {0, tr("Never")}}));
    p.groups.push_back(g);
    Group l;
    l.rows.push_back(gsToggle(tr("Lock the screen when the display turns off"), SAVER, "lock-enabled"));
    l.rows.push_back(gsIntChoice(tr("Require password after the display turns off"), SAVER, "lock-delay",
                                 {{0, tr("Immediately")}, {30, seconds(30)}, {60, minutes(1)}, {300, minutes(5)},
                                  {900, minutes(15)}, {3600, hours(1)}}));
    l.rows.push_back(gsToggle(tr("Show notifications on the lock screen"), NOTIF, "show-in-lock-screen"));
    p.groups.push_back(l);
    Group u{tr("Login Window")};
    u.rows.push_back(gsToggle(tr("Allow switching users"), LOCK, "disable-user-switching", true));
    u.rows.push_back(gsToggle(tr("Allow logging out"), LOCK, "disable-log-out", true));
    u.rows.push_back(gsToggle(tr("Allow locking the screen"), LOCK, "disable-lock-screen", true));
    p.groups.push_back(u);
    return p;
}

// ---------------------------------------------------- Privacy & Security
Page SystemSettings::privacy() {
    Page p;
    Group g{tr("Privacy")};
    g.rows.push_back(withIcon(gsToggle(tr("Location Services"), "org.gnome.system.location", "enabled", false,
                                       tr("Apps may use your approximate location")), "location.fill", cBlue));
    g.rows.push_back(withIcon(gsToggle(tr("Camera"), PRIV, "disable-camera", true, tr("Allow apps to use the camera")), "camera.fill", cGray));
    g.rows.push_back(withIcon(gsToggle(tr("Microphone"), PRIV, "disable-microphone", true, tr("Allow apps to use the microphone")),
                              "microphone.fill", cOrange));
    g.rows.push_back(withIcon(gsToggle(tr("Recent files"), PRIV, "remember-recent-files", false, tr("Remember recently used files")),
                              "clock.fill", cBlue));
    g.rows.push_back(withIcon(gsToggle(tr("Report technical problems"), PRIV, "report-technical-problems"),
                              "exclamationmark.bubble.fill", cGray));
    p.groups.push_back(g);

    // what was allowed in the "Allow … ?" dialogs
    Group a{tr("Allowed Access"), tr("Apps ask before they use these. Change your answers here.")};
    for (const auto& k : appaccess::kinds()) {
        auto gs = appaccess::grantsFor(k);
        int on = 0;
        for (auto& x : gs) on += x.allowed();
        std::string v = gs.empty() ? tr("None") : trf("%1 of %2", on, gs.size());
        a.rows.push_back(withIcon(link(tr(k.label), [this, k] { push(k.label, [this, k] { return accessPage(k); }); }, v), k.symbol, accessTint(k.id)));
    }
    int disks = 0;
    for (auto& e : sphere::perms::load()) disks += e.kind == "disk" && e.allow;
    a.rows.push_back(withIcon(link(tr("Disks"), [this] { push(N_("Disks"), [this] { return disksPage(); }); },
                                   settings().flag("disks.allowAll") ? tr("Always allowed") : disks ? trf("%1 allowed", disks) : tr("Ask")),
                              "externaldrive", cGray));
    p.groups.push_back(a);
    Group s{tr("Security")};
    s.rows.push_back(gsToggle(tr("Protect against unknown USB devices"), PRIV, "usb-protection", false,
                              tr("Block new USB devices while the screen is locked")));
    s.rows.push_back(gsToggle(tr("Hide identity on the lock screen"), PRIV, "hide-identity"));
    static const std::string sb = sysinfo::runCommand("/", "mokutil --sb-state 2>/dev/null");
    s.rows.push_back(value(tr("Secure Boot"), sb.find("enabled") != std::string::npos ? tr("On")
                                            : sb.find("disabled") != std::string::npos ? tr("Off") : tr("Unknown")));
    static const bool fw = serviceActive("ufw") || serviceActive("firewalld");
    s.rows.push_back(value(tr("Firewall"), fw ? tr("Active") : tr("Inactive")));
    p.groups.push_back(s);
    Group t{tr("Trash and Temporary Files")};
    t.rows.push_back(gsToggle(tr("Empty Trash automatically"), PRIV, "remove-old-trash-files"));
    t.rows.push_back(gsToggle(tr("Remove old temporary files"), PRIV, "remove-old-temp-files"));
    t.rows.push_back(gsIntChoice(tr("Remove files older than"), PRIV, "old-files-age", {{1, days(1)}, {7, days(7)}, {14, days(14)}, {30, days(30)}}));
    p.groups.push_back(t);
    return p;
}

// an app by its id ("com.google.Chrome"): its name and icon file, from its desktop entry (even one
// Launchpad doesn't show)
static std::pair<std::string, std::string> appLook(const std::string& id) {
    for (auto& app : sphere::apps::all())
        if (app.id == id + ".desktop") return {app.name, app.iconPath};
    std::string name = id, icon;
    if (GDesktopAppInfo* d = g_desktop_app_info_new((id + ".desktop").c_str())) {
        name = g_app_info_get_name(G_APP_INFO(d));
        if (GIcon* gi = g_app_info_get_icon(G_APP_INFO(d))) {
            if (G_IS_THEMED_ICON(gi)) {
                const gchar* const* names = g_themed_icon_get_names(G_THEMED_ICON(gi));
                if (names && names[0]) icon = sphere::apps::findIcon(names[0]);
            } else if (G_IS_FILE_ICON(gi)) {
                if (gchar* p = g_file_get_path(g_file_icon_get_file(G_FILE_ICON(gi)))) { icon = p; g_free(p); }
            }
        }
        g_object_unref(d);
    }
    return {name, icon};
}

// one kind of access: every app that asked, on or off
Page SystemSettings::accessPage(const appaccess::Kind& k) {
    Page p;
    p.heroTitle = tr(k.label);
    p.heroIcon = k.symbol;
    p.heroTile = accessTint(k.id);
    p.heroText = tr("Apps that asked to use this. An app that is switched off is told no without asking again.");
    Group g;
    auto gs = appaccess::grantsFor(k);
    std::string err = appaccess::error();
    for (auto& x : gs) {
        auto [name, icon] = appLook(x.app);
        Row r = toggle(name, x.allowed(), [x](bool v) { appaccess::set(x, v); });
        if (name != x.app) r.detail = x.app;
        r.image = icon;
        r.icon = "@app";
        g.rows.push_back(r);
    }
    if (gs.empty()) g.rows.push_back(value(err.empty() ? tr("No apps have asked yet") : err, ""));
    p.groups.push_back(g);
    if (!gs.empty()) {
        Group r;
        r.rows.push_back(button(tr("Ask again"), tr("Reset"), [k] {
            for (auto& x : appaccess::grantsFor(k)) appaccess::remove(x);
        }));
        r.rows.back().detail = tr("Forget every answer: apps ask the next time they need it");
        p.groups.push_back(r);
    }
    return p;
}

// disks (USB sticks, SD cards) open only once allowed (sphere-shell asks)
Page SystemSettings::disksPage() {
    Page p;
    Group g;
    g.rows.push_back(toggle(tr("Ask before opening new disks"), !settings().flag("disks.allowAll"), [this](bool v) {
        settings().set("disks.allowAll", v ? 0 : 1);
        saveSettings();
    }, tr("A disk you plug in opens only after you allow it")));
    p.groups.push_back(g);
    Group d{tr("Allowed Disks")};
    for (auto& e : sphere::perms::load()) {
        if (e.kind != "disk" || !e.allow) continue;
        std::string id = e.id;
        Row r = button(e.label.empty() ? id : e.label, tr("Forget"), [id] { sphere::perms::forget("disk", id); });
        r.detail = id;
        r.icon = "externaldrive";
        r.tile = cGray;
        d.rows.push_back(r);
    }
    if (d.rows.empty()) d.rows.push_back(value(tr("No disks yet"), ""));
    p.groups.push_back(d);
    return p;
}

// ----------------------------------------------------- Users & Groups
Page SystemSettings::usersPage() {
    Page p;
    Group g;
    for (auto& u : S::users()) {
        Row r = value(u.name.empty() ? u.login : u.name, u.admin ? tr("Admin") : trc("account", "Standard"));
        r.detail = u.current ? trf("%1 · Current user", u.login) : u.login;
        r.image = u.icon.empty() ? "@person" : u.icon;
        g.rows.push_back(r);
    }
    if (g.rows.empty()) g.rows.push_back(value(sysinfo::username(), ""));
    p.groups.push_back(g);
    Group o;
    o.rows.push_back(gsToggle(tr("Show the user list at login"), "org.gnome.login-screen", "disable-user-list", true));
    p.groups.push_back(o);
    return p;
}

// ------------------------------------------------ Keyboard, mouse, pad
Page SystemSettings::keyboard() {
    Page p;
    Group g;
    g.rows.push_back(gsToggle(tr("Key repeat"), KBD, "repeat"));
    int iv = S::gsInt(KBD, "repeat-interval", 30), dl = S::gsInt(KBD, "delay", 500);
    // macOS: "Key repeat rate" slow..fast, "Delay until repeat" long..short
    Row rate = slider(tr("Key repeat rate"), 1 - std::clamp((iv - 10) / 140.f, 0.f, 1.f),
                      [](float v) { S::gsSetInt(KBD, "repeat-interval", (int)std::lround(150 - v * 140)); }, "tortoise.fill", "hare.fill");
    rate.enabled = S::gsHas(KBD, "repeat-interval");
    g.rows.push_back(rate);
    Row delay = slider(tr("Delay until repeat"), 1 - std::clamp((dl - 150) / 1850.f, 0.f, 1.f),
                       [](float v) { S::gsSetInt(KBD, "delay", (int)std::lround(2000 - v * 1850)); }, "tortoise.fill", "hare.fill");
    delay.enabled = S::gsHas(KBD, "delay");
    g.rows.push_back(delay);
    p.groups.push_back(g);
    Group k{tr("Text Input")};
    for (auto& [type, id] : S::inputSources())
        k.rows.push_back(withIcon(value(id, type == "xkb" ? tr("Keyboard layout") : cap(type)), "keyboard.fill", cGray));
    k.rows.push_back(gsToggle(tr("Use a different input source for each window"), "org.gnome.desktop.input-sources", "per-window"));
    p.groups.push_back(k);
    return p;
}

Page SystemSettings::mouse() {
    Page p;
    Group g;
    Row speed = slider(tr("Tracking speed"), (float)(S::gsDouble(MOUSE, "speed", 0) + 1) / 2,
                       [](float v) { S::gsSetDouble(MOUSE, "speed", v * 2 - 1); }, "tortoise.fill", "hare.fill");
    speed.enabled = S::gsHas(MOUSE, "speed");
    g.rows.push_back(speed);
    g.rows.push_back(gsToggle(tr("Natural scrolling"), MOUSE, "natural-scroll", false, tr("Content tracks finger movement")));
    Row prim = popup(tr("Primary mouse button"), {tr("Left"), tr("Right")}, S::gsBool(MOUSE, "left-handed") ? 1 : 0,
                     [](int i) { S::gsSetBool(MOUSE, "left-handed", i == 1); });
    prim.enabled = S::gsHas(MOUSE, "left-handed");
    g.rows.push_back(prim);
    g.rows.push_back(gsEnum(tr("Pointer acceleration"), MOUSE, "accel-profile", {{"default", tr("Default")}, {"adaptive", tr("On")}, {"flat", tr("Off")}}));
    p.groups.push_back(g);
    if (S::gsHas(MOUSE, "double-click")) {
        int dc = S::gsInt(MOUSE, "double-click", 400);
        Group d;
        d.rows.push_back(slider(tr("Double-click speed"), 1 - std::clamp((dc - 100) / 900.f, 0.f, 1.f),
                                [](float v) { S::gsSetInt(MOUSE, "double-click", (int)std::lround(1000 - v * 900)); },
                                "tortoise.fill", "hare.fill"));
        p.groups.push_back(d);
    }
    return p;
}

Page SystemSettings::trackpad() {
    Page p;
    if (!S::gsHas(TOUCH, "speed")) {
        p.groups.push_back({"", "", {value(tr("Trackpad"), tr("No trackpad settings on this system"))}});
        return p;
    }
    Group g{tr("Point & Click")};
    g.rows.push_back(slider(tr("Tracking speed"), (float)(S::gsDouble(TOUCH, "speed", 0) + 1) / 2,
                            [](float v) { S::gsSetDouble(TOUCH, "speed", v * 2 - 1); }, "tortoise.fill", "hare.fill"));
    g.rows.push_back(gsToggle(tr("Tap to click"), TOUCH, "tap-to-click", false, tr("Tap with one finger")));
    g.rows.push_back(gsEnum(tr("Secondary click"), TOUCH, "click-method",
                            {{"fingers", tr("Click with Two Fingers")}, {"areas", tr("Click in Bottom Right Corner")}, {"default", tr("Default")}}));
    g.rows.push_back(gsToggle(tr("Disable while typing"), TOUCH, "disable-while-typing"));
    p.groups.push_back(g);
    Group s{tr("Scroll & Zoom")};
    s.rows.push_back(gsToggle(tr("Natural scrolling"), TOUCH, "natural-scroll", false, tr("Content tracks finger movement")));
    s.rows.push_back(gsToggle(tr("Two-finger scrolling"), TOUCH, "two-finger-scrolling-enabled"));
    s.rows.push_back(gsToggle(tr("Edge scrolling"), TOUCH, "edge-scrolling-enabled"));
    p.groups.push_back(s);
    Group o;
    o.rows.push_back(gsEnum(tr("Trackpad"), TOUCH, "send-events",
                            {{"enabled", tr("On")}, {"disabled-on-external-mouse", tr("Off with an External Mouse")}, {"disabled", tr("Off")}}));
    p.groups.push_back(o);
    return p;
}

Page SystemSettings::printersPage() {
    Page p;
    Group g;
    for (auto& pr : S::printers()) {
        std::string n = pr.name;
        Row r = check(pr.name, pr.isDefault, [n] { S::setDefaultPrinter(n); });
        r.detail = pr.isDefault ? trf("%1 · Default", tr(pr.state)) : tr(pr.state);
        r.icon = "printer.fill";
        r.tile = cGray;
        g.rows.push_back(r);
    }
    if (g.rows.empty()) g.rows.push_back(withIcon(value(tr("No printers"), trf("Add one in CUPS: %1", "localhost:631")), "printer.fill", cGray));
    p.groups.push_back(g);
    return p;
}

// ================================================================ input
void SystemSettings::click(const std::string& part, bool) {
    if (sheet_.open) {
        if (part == "sheet:ok") {
            auto done = sheet_.done;
            std::string t = sheet_.text;
            sheet_.open = false;
            if (done) done(t);
        } else if (part == "sheet:cancel") {
            sheet_.open = false;
        }
        redraw();
        return;
    }
    if (popup_.open) {
        if (part.rfind("opt:", 0) == 0) {
            int i = std::stoi(part.substr(4));
            if (Row* r = findRow(popup_.row); r && r->choose) r->choose(i);
            refreshArea();
        }
        popup_.open = false;
        redraw();
        return;
    }
    if (part.rfind("set:", 0) == 0) {
        openPane(std::stoi(part.substr(4)));
    } else if (part == "nav:back") {
        back();
    } else if (part == "nav:fwd") {
        fwd();
    } else if (part.rfind("tog:", 0) == 0) {
        if (Row* r = findRow(part.substr(4)); r && r->toggle && r->enabled) {
            auto f = r->toggle;
            f(!r->on);
            refreshArea();
        }
    } else if (part.rfind("pop:", 0) == 0) {
        std::string id = part.substr(4);
        if (Row* r = findRow(id); r && r->enabled) {
            popup_ = {true, id, r->options, r->sel, controlRects_[id]};
            popupScroll_ = -1;   // placed on first build
        }
    } else if (part.rfind("sld:", 0) == 0) {
        if (Row* r = findRow(part.substr(4)); r && r->enabled) {
            drag_ = part.substr(4);
            drag(mouseX(), mouseY());
        }
    } else if (part.rfind("act:", 0) == 0) {
        if (Row* r = findRow(part.substr(4)); r && r->act && r->enabled) {
            auto f = r->act;
            f();
            if (!stack_.empty()) refreshArea();
        }
    } else if (part.rfind("scheme:", 0) == 0) {
        S::gsSetString(IFACE, "color-scheme", part.substr(7));
    } else if (part.rfind("accent:", 0) == 0) {
        S::gsSetString(IFACE, "accent-color", part.substr(7));
    } else if (part.rfind("wall:", 0) == 0) {
        size_t i = std::stoul(part.substr(5));
        if (i < wallpapers().size()) {
            useWallpaper(wallpapers()[i]);
        } else {
            settings().setStr("wallpaper", "procedural");
        }
        saveSettings();
    }
    redraw();
}

void SystemSettings::drag(float x, float) {
    if (drag_.empty()) return;
    auto it = sliderRects_.find(drag_);
    if (it == sliderRects_.end() || it->second.w <= 0) return;
    float v = std::clamp((x - it->second.x - 11) / std::max(1.f, it->second.w - 22), 0.f, 1.f);
    if (Row* r = findRow(drag_); r && r->slide) r->slide(v);
    if (panes()[pane_].key == std::string("sound")) S::refreshAudio();
    redraw();
}

std::string utf8(uint32_t c) {
    std::string s;
    if (c < 0x80) s += (char)c;
    else if (c < 0x800) { s += (char)(0xC0 | (c >> 6)); s += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { s += (char)(0xE0 | (c >> 12)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
    else { s += (char)(0xF0 | (c >> 18)); s += (char)(0x80 | ((c >> 12) & 0x3F)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
    return s;
}

bool SystemSettings::key(const platform::InputEvent& e) {
    if (sheet_.open) {
        if (e.keysym == XKB_KEY_Escape) sheet_.open = false;
        else if (e.keysym == XKB_KEY_Return || e.keysym == XKB_KEY_KP_Enter) click("sheet:ok", false);
        else if (sheet_.field && e.keysym == XKB_KEY_BackSpace && sheet_.selected) {
            sheet_.text.clear();
            sheet_.selected = false;
        } else if (sheet_.field && (e.keysym == XKB_KEY_Left || e.keysym == XKB_KEY_Right)) {
            sheet_.selected = false;
        } else if (sheet_.field && e.keysym == XKB_KEY_BackSpace) {
            while (!sheet_.text.empty() && ((unsigned char)sheet_.text.back() & 0xC0) == 0x80) sheet_.text.pop_back();
            if (!sheet_.text.empty()) sheet_.text.pop_back();
        } else if (sheet_.field && e.utf32 >= 0x20 && e.utf32 != 0x7F && !e.ctrl) {
            if (sheet_.selected) sheet_.text.clear();
            sheet_.selected = false;
            sheet_.text += utf8(e.utf32);
        }
        redraw();
        return true;
    }
    if (popup_.open && e.keysym == XKB_KEY_Escape) { popup_.open = false; redraw(); return true; }
    bool cmd = e.ctrl || e.super;
    if ((cmd && e.keysym == XKB_KEY_bracketleft) || (e.alt && e.keysym == XKB_KEY_Left)) { back(); return true; }
    if ((cmd && e.keysym == XKB_KEY_bracketright) || (e.alt && e.keysym == XKB_KEY_Right)) { fwd(); return true; }
    if (!cmd && (e.keysym == XKB_KEY_Up || e.keysym == XKB_KEY_Down)) {
        int n = (int)panes().size();
        openPane((pane_ + (e.keysym == XKB_KEY_Down ? 1 : n - 1)) % n);
        return true;
    }
    return false;
}

void SystemSettings::tick() {
    S::pump();
    if (r().takeDecoded()) redraw();   // wallpaper thumbnails
    if (upd::poll()) redraw();
    if (installWhenListed_ && upd::status().state == upd::State::Ready) {
        installWhenListed_ = false;
        upd::install();
    }
    if (mir::poll()) redraw();
    if (upd::busy() || mir::busy()) animate();        // the spinner
    if (!pickResult_.empty() && access(pickResult_.c_str(), F_OK) == 0) {
        std::ifstream f(pickResult_);
        std::string line;
        std::getline(f, line);
        unlink(pickResult_.c_str());
        pickResult_.clear();
        auto take = std::move(pickTake_);
        if (take) take(line.empty() ? std::vector<std::string>{} : std::vector<std::string>{line});
    }
    float t = now();
    if (sheet_.open && sheet_.field) {   // caret blink
        bool phase = std::fmod(t, 1.f) < 0.55f;
        if (phase != caretPhase_) { caretPhase_ = phase; redraw(); }
    }
    std::string k = panes()[pane_].key;
    float every = k == "sound" ? 1.f : k == "wifi" || k == "bluetooth" ? 2.5f : 5.f;
    if (drag_.empty() && !popup_.open && t - lastRefresh_ > every) {
        refreshArea();
        redraw();
    }
    if (k == "wifi" && t - lastScan_ > 20) {
        S::wifiScan();
        lastScan_ = t;
    }
}

// ============================================================== drawing
void SystemSettings::tile(const Rect& f, float rad, Color c, const std::string& sym, float margin) {
    auto& R = r();
    R.rectGradient(f, rad, lighter(c), c);
    R.rectBorder(f, rad, Color::black(0), 0.5f, fg(0.12f));
    symbol(f.inset(f.w * margin), sym, Color::white(), 0);
}

void SystemSettings::tahoeSwitch(const Rect& f, bool on, bool enabled) {
    // macOS 26 small switch: 36 x 16 track, 20 x 12 white pill knob
    auto& R = r();
    const float TW = 36, TH = 16;
    Rect t{f.right() - TW, f.cy() - TH / 2, TW, TH};
    Color c = on ? kAccent : fg(0.18f);
    if (!enabled) c.a *= 0.5f;
    R.rect(t, TH / 2, c);
    float kw = 20, kx = t.x + 2 + (on ? TW - 4 - kw : 0);
    Rect k{kx, t.y + 2, kw, TH - 4};
    R.rect(k.offset(0, 0.6f), k.h / 2, Color::black(0.16f));
    R.rect(k, k.h / 2, Color::white(enabled ? 1 : 0.7f));
}

void SystemSettings::drawRow(ui::Node& box, const Row& rw, const std::string& id, bool last, float width) {
    auto& L = layout();
    auto& R = r();
    bool hasIcon = !rw.icon.empty() || !rw.image.empty();
    float h = rw.kind == Kind::Custom ? rw.height : hasIcon ? 44 : 40;
    if (!rw.detail.empty()) h = std::max(h, 50.f);
    ui::Node& row = L.box().row().h(h).align(YGAlignCenter).pad(12, 0).gap(10).shrink(0);
    std::string hid = (rw.kind == Kind::Link || rw.kind == Kind::Check) && rw.enabled ? "act:" + id : "";
    bool hot = !hid.empty() && hover() == hid;
    float sepX = hasIcon ? 12 + 26 + 10 : 12;
    row.onPaint([&R, last, hot, sepX](const Rect& f) {
        if (hot) R.rect(f.inset(5, 3), 7, kHover);
        if (!last) R.rect({f.x + sepX, f.bottom() - 0.5f, f.w - sepX - 12, 0.5f}, 0, fg(0.08f));
    });
    if (!hid.empty()) row.hit(hid);
    if (rw.kind == Kind::Custom) {
        row.pad(0, 0);
        if (rw.custom) rw.custom(row);
        box.add(row);
        return;
    }
    float alpha = rw.enabled ? 1 : 0.4f;
    if (hasIcon) {
        ui::Node& ic = L.box().size(26, 26);
        std::string sym = rw.icon, img = rw.image;
        Color c = rw.tile;
        ic.onPaint([this, &R, sym, img, c](const Rect& f) {
            if (sym == "@app") {   // an app's own icon, as it is ("app" in a tile if it has none)
                gfx::Texture t = img.empty() ? gfx::Texture{} : R.loadImage(img, 52, 52);
                if (t.id) R.image(f, t.id, 0);
                else tile(f, 6.5f, c, "app", 0.19f);
                return;
            }
            if (img.empty()) { tile(f, 6.5f, c, sym, 0.19f); return; }
            gfx::Texture t = img == "@person" ? gfx::Texture{} : R.loadImage(img, 52, 52);
            if (t.id) { R.image(f, t.id, f.w / 2); return; }
            R.rectGradient(f, f.w / 2, Color::rgb(160, 160, 168), Color::rgb(98, 98, 106));
            symbol(f.inset(6), "person.fill", Color::white(0.92f), 132);
        });
        row.add(ic);
    }
    ui::Node& col = L.box().column().grow().shrink(1).gap(2);
    Color ink = kInk.alpha(alpha), ink2 = fg(0.5f * alpha);
    col.add(L.label(rw.label, Regular, 13, ink));
    if (!rw.detail.empty()) col.add(L.label(rw.detail, Regular, 11, ink2));
    if (rw.kind == Kind::Slider) col.w(150).grow(0);
    row.add(col);

    for (auto& t : rw.trail) {
        ui::Node& s = L.box().size(15, 13);
        s.onPaint([this, t](const Rect& f) { symbol(f, t, fg(0.6f), 0); });
        row.add(s);
    }
    switch (rw.kind) {
    case Kind::Value:
        if (!rw.value.empty()) row.add(L.label(rw.value, Regular, 13, ink2, 2).shrink(1).maxW(width * 0.62f));
        break;
    case Kind::Toggle: {
        ui::Node& sw = L.box().size(40, 22).hit("tog:" + id);
        bool on = rw.on, en = rw.enabled;
        sw.onPaint([this, on, en](const Rect& f) { tahoeSwitch(f, on, en); });
        row.add(sw);
        break;
    }
    case Kind::Popup: {
        std::string cur = rw.sel >= 0 && rw.sel < (int)rw.options.size() ? rw.options[rw.sel] : "—";
        float tw = ts().measure(Regular, 13, cur);
        ui::Node& b = L.box().row().h(24).w(tw + 36).align(YGAlignCenter).padEdge(YGEdgeLeft, 10).hit("pop:" + id);
        bool hotb = hover() == "pop:" + id;
        float a = alpha;
        b.onPaint([this, &R, id, hotb, a](const Rect& f) {
            controlRects_[id] = f;
            R.rect(f, 6, fg(hotb ? 0.16f : 0.10f));
            symbol({f.right() - 17, f.cy() - 6, 8, 12}, "chevron.up.chevron.down", fg(0.75f * a), 0);
        });
        b.add(L.label(cur, Regular, 13, ink));
        row.add(b);
        break;
    }
    case Kind::Slider: {
        if (!rw.symL.empty()) {
            ui::Node& il = L.box().size(14, 14);
            std::string s = rw.symL;
            il.onPaint([this, s, alpha](const Rect& f) { symbol(f.inset(1), s, fg(0.55f * alpha), 0); });
            row.add(il);
        }
        ui::Node& track = L.box().h(22).grow().hit(rw.enabled ? "sld:" + id : "");
        float v = rw.f;
        track.onPaint([this, &R, id, v, alpha](const Rect& f) {
            sliderRects_[id] = f;
            Rect t{f.x, f.cy() - 2.5f, f.w, 5};
            R.rect(t, 2.5f, fg(0.15f));
            Rect knob{f.x + (f.w - 22) * v, f.cy() - 8, 22, 16};
            R.rect({t.x, t.y, knob.cx() - t.x, t.h}, 2.5f, kAccent.alpha(alpha));
            R.shadow(knob.offset(0, 1), 8, 4, Color::black(0.35f));
            R.rect(knob, 8, Color::white(alpha));
        });
        row.add(track);
        if (!rw.symR.empty()) {
            ui::Node& ir = L.box().size(16, 16);
            std::string s = rw.symR;
            ir.onPaint([this, s, alpha](const Rect& f) { symbol(f, s, fg(0.55f * alpha), 0); });
            row.add(ir);
        }
        break;
    }
    case Kind::Link: {
        if (!rw.value.empty()) row.add(L.label(rw.value, Regular, 13, ink2, 2).shrink(1).maxW(width * 0.5f));
        ui::Node& ch = L.box().size(7, 12);
        ch.onPaint([this](const Rect& f) { symbol(f, "chevron.right", fg(0.35f), 0); });
        row.add(ch);
        break;
    }
    case Kind::Button: {
        float tw = ts().measure(Regular, 13, rw.button);
        ui::Node& b = L.box().h(24).w(tw + 24).center().shrink(0);
        if (rw.enabled) b.hit("act:" + id);
        bool hotb = hover() == "act:" + id;
        bool prim = rw.primary && rw.enabled;
        b.onPaint([&R, hotb, prim](const Rect& f) {
            if (prim) {
                R.rect(f, 6, hotb ? lighter(kAccent) : kAccent);
                return;
            }
            R.rect(f, 6, fg(hotb ? 0.18f : 0.11f));
            R.rectBorder(f, 6, Color::black(0), 0.5f, fg(0.08f));
        });
        b.add(L.label(rw.button, prim ? Medium : Regular, 13, prim ? Color::white() : rw.danger ? cRed : ink));
        row.add(b);
        break;
    }
    case Kind::Check:
        if (rw.on) {
            ui::Node& c = L.box().size(14, 12);
            c.onPaint([this](const Rect& f) { symbol(f, "checkmark", kAccent, 0); });
            row.add(c);
        }
        break;
    default:
        break;
    }
    box.add(row);
}

void SystemSettings::build(ui::Node& root, bool focused) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    const float toolbarH = 52, sideW = 239;
    root.row().onPaint([&R](const Rect& f) { R.rect(f, kWinR, kGrouped); });
    root.add(L.box().absolute(0, 0).size(W.w, toolbarH).hit("title"));
    const auto& P = panes();

    // ---------------------------------------------------------- sidebar
    ui::Node& sideOuter = L.box().w(sideW).pad(kSideInset);
    ui::Node& side = L.box().column().grow().shrink(1).padEdge(YGEdgeTop, toolbarH - kSideInset).hit("side");
    bool see = seeThrough();
    side.onPaint([&R, focused, see](const Rect& f) { sidebarPanel(R, f, focused, see); });
    // the list scrolls below the traffic lights, clipped to the panel's lower corners
    ui::Node& area = L.box().column().grow().shrink(1).clip();
    ui::Node& list = L.box().column().shrink(0).margin(YGEdgeTop, -sideScroll_).padEdge(YGEdgeLeft, 9).padEdge(YGEdgeRight, 9);
    ui::Node& search = L.box().row().h(28).pad(9, 0).gap(6).align(YGAlignCenter).margin(YGEdgeBottom, 10).shrink(0);
    search.onPaint([&R](const Rect& f) {
        R.rect(f, f.h / 2, fg(0.08f));
        R.rectBorder(f, f.h / 2, Color::black(0), 0.5f, fg(0.08f));
    });
    ui::Node& mag = L.box().size(12, 12);
    mag.onPaint([this](const Rect& f) { symbol(f, "magnifyingglass", fg(0.45f), 103); });
    search.add(mag);
    search.add(L.label(tr("Search"), Regular, 13, fg(0.35f)));
    list.add(search);

    const S::User* me = nullptr;
    for (auto& u : S::users())
        if (u.current) me = &u;
    std::string fullName = me && !me->name.empty() ? me->name : sysinfo::username();
    std::string avatar = me ? me->icon : "";
    std::string acctHit = "set:" + std::to_string(paneIndex("users"));
    ui::Node& acct = L.box().row().h(50).pad(6, 0).gap(10).align(YGAlignCenter).margin(YGEdgeBottom, 8).hit(acctHit).shrink(0);
    bool acctHot = hover() == acctHit;
    acct.onPaint([&R, acctHot](const Rect& f) { if (acctHot) R.rect(f, 8, kHover); });
    ui::Node& av = L.box().size(38, 38);
    av.onPaint([this, &R, avatar](const Rect& f) {
        gfx::Texture t = avatar.empty() ? gfx::Texture{} : R.loadImage(avatar, 76, 76);
        if (t.id) { R.image(f, t.id, f.w / 2); return; }
        R.rectGradient(f, f.w / 2, Color::rgb(160, 160, 168), Color::rgb(98, 98, 106));
        symbol(f.inset(9), "person.fill", Color::white(0.92f), 132);
    });
    acct.add(av);
    ui::Node& who = L.box().column().shrink(1);
    who.add(L.label(fullName, Semibold, 13, kInk));
    who.add(L.label(tr("Sphere Account"), Regular, 11, kInk2));
    acct.add(who);
    list.add(acct);

    for (size_t i = 0; i < P.size(); i++) {
        const Pane& p = P[i];
        if (i && p.group != P[i - 1].group) list.add(L.box().h(10).shrink(0));
        std::string hid = "set:" + std::to_string(i);
        bool sel = pane_ == (int)i, hot = hover() == hid;
        ui::Node& row = L.box().row().h(32).pad(6, 0).gap(9).align(YGAlignCenter).hit(hid).shrink(0);
        row.onPaint([&R, sel, hot](const Rect& f) {
            Rect r = f.inset(0, 2);
            if (sel) R.rect(r, 8, kAccent);
            else if (hot) R.rect(r, 8, kHover);
        });
        ui::Node& ic = L.box().size(22, 22);
        Pane pp = p;
        ic.onPaint([this, pp](const Rect& f) { tile(f, 5.5f, pp.tile, pp.sym, 0.19f); });   // WacOS: 19 % margin
        row.add(ic);
        row.add(L.label(ts().ellipsize(Regular, 13, tr(p.name), sideW - 2 * kSideInset - 18 - 12 - 22 - 9), Regular, 13, sel ? Color::white() : kInk).shrink(1));
        list.add(row);
    }
    list.add(L.box().h(12).shrink(0));
    area.add(list);
    area.onPaintAfter([this, &list](const Rect& f) {
        sideMax_ = std::max(0.f, list.frame.h - f.h);
        sideScroll_ = std::min(sideScroll_, sideMax_);
    });
    side.add(area);
    sideOuter.add(side);
    root.add(sideOuter);

    // ---------------------------------------------------------- content
    Page page = current();
    float contentW = W.w - sideW;
    // the page fills the pane to the top and scrolls under a floating
    // Liquid Glass toolbar (Tahoe)
    ui::Node& content = L.box().grow().shrink(1);
    ui::Node& tb = L.box().absolute(0, 0).wPct(100).row().h(toolbarH).padEdge(YGEdgeLeft, 6).gap(10).align(YGAlignCenter).hit("title");
    tb.onPaint([&R](const Rect& f) {
        scrollEdge(R, {f.x, f.y, f.w, f.h + 8}, kGrouped);
        R.captureBackdrop();   // the capsule refracts the page under it
    });
    ui::Node& nav = L.box().row().h(36).pad(3, 0).align(YGAlignCenter);
    nav.onPaint([&R](const Rect& f) { capsule(R, f); });
    bool canBack = stack_.size() > 1, canFwd = !forward_.empty();
    for (int k = 0; k < 2; k++) {
        bool en = k == 0 ? canBack : canFwd;
        std::string hid = en ? (k == 0 ? "nav:back" : "nav:fwd") : "";
        bool hot = en && hover() == hid;
        ui::Node& b = L.box().size(38, 30).hit(hid);
        b.onPaint([this, &R, k, en, hot](const Rect& f) {
            if (hot) R.rect(f, 15, fg(0.09f));
            symbol(f.inset(11, 8), k == 0 ? "chevron.left" : "chevron.right", fg(en ? 0.92f : 0.30f), 107 + k);
        });
        nav.add(b);
    }
    tb.add(nav);
    tb.add(L.label(stack_.empty() ? "" : shown(stack_.back()), Bold, 15, kInk).shrink(1));

    ui::Node& view = L.box().absolute(0, 0).wPct(100).hPct(100).column().clip().hit("content");
    ui::Node& col = L.box().column().shrink(0).pad(20, 0).padEdge(YGEdgeTop, toolbarH).padEdge(YGEdgeBottom, 24).gap(18).margin(YGEdgeTop, -scroll_);
    float groupW = contentW - 40;

    if (!page.heroTitle.empty() || !page.heroIcon.empty()) {
        ui::Node& hero = L.box().column().align(YGAlignCenter).gap(5).pad(30, 4).shrink(0);
        bool sphere = page.heroIcon == "sphere";
        ui::Node& logo = L.box().size(sphere ? 88.f : 60.f, sphere ? 88.f : 60.f).margin(YGEdgeBottom, 6);
        std::string hs = page.heroIcon;
        Color ht = page.heroTile;
        logo.onPaint([this, &R, hs, ht, sphere](const Rect& f) {
            if (sphere) {
                R.shadow(f.offset(0, 6), f.w / 2, 18, Color::rgb(200, 70, 20, 0.45f));
                R.rectGradient(f, f.w / 2, Color::rgb(255, 176, 104), Color::rgb(200, 58, 28));
                R.rectBorder(f, f.w / 2, Color::black(0), 1, Color::white(0.25f));
                R.icon(f.inset(16), 100, Color::white(0.94f));
                return;
            }
            R.shadow(f.offset(0, 3), 14, 10, Color::black(0.3f));
            tile(f, 14, ht, hs, 0.2f);
        });
        hero.add(logo);
        if (!page.heroTitle.empty()) hero.add(L.label(page.heroTitle, Bold, 17, kInk));
        if (!page.heroText.empty()) {   // at most two lines, split near the middle
            std::string t = page.heroText;
            if (ts().measure(Regular, 12, t) > groupW - 60) {
                size_t mid = t.size() / 2, a = t.rfind(' ', mid), b = t.find(' ', mid);
                size_t sp = a == std::string::npos ? b : b == std::string::npos ? a : (mid - a < b - mid ? a : b);
                hero.add(L.label(t.substr(0, sp), Regular, 12, kInk2));
                if (sp != std::string::npos) hero.add(L.label(t.substr(sp + 1), Regular, 12, kInk2));
            } else {
                hero.add(L.label(t, Regular, 12, kInk2));
            }
        }
        col.add(hero);
    }

    for (size_t g = 0; g < page.groups.size(); g++) {
        const Group& grp = page.groups[g];
        ui::Node& gn = L.box().column().gap(7).shrink(0);
        if (!grp.title.empty() || !grp.subtitle.empty()) {
            ui::Node& hd = L.box().column().pad(4, 0).gap(2);
            if (!grp.title.empty()) hd.add(L.label(grp.title, Semibold, 13, kInk));
            if (!grp.subtitle.empty()) hd.add(L.label(grp.subtitle, Regular, 11, kInk2));
            gn.add(hd);
        }
        ui::Node& boxn = L.box().column().shrink(0);
        boxn.onPaint([&R](const Rect& f) {
            R.rect(f, 11, kCard);
            R.rectBorder(f, 11, Color::black(0), 0.5f, fg(0.07f));
        });
        for (size_t i = 0; i < grp.rows.size(); i++)
            drawRow(boxn, grp.rows[i], std::to_string(g) + ":" + std::to_string(i), i + 1 == grp.rows.size(), groupW);
        gn.add(boxn);
        col.add(gn);
    }
    view.add(col);
    view.onPaintAfter([this, &col, &R](const Rect& f) {
        float mx = std::max(0.f, col.frame.h - f.h);
        if (mx != contentMax_) contentMax_ = mx;
        if (scroll_ > contentMax_) { scroll_ = contentMax_; redraw(); }
        if (contentMax_ > 0) {   // thin overlay scroll indicator
            float top = 52, track = f.h - top;   // below the toolbar
            float h = std::max(30.f, track * f.h / col.frame.h);
            float y = f.y + top + (track - h) * (scroll_ / contentMax_);
            R.rect({f.right() - 7, y + 2, 4, h - 4}, 2, fg(0.22f));
        }
    });
    content.add(view);
    content.add(tb);
    root.add(content);

    if (popup_.open) buildPopup(root);
    if (sheet_.open) buildSheet(root);
}

void SystemSettings::buildPopup(ui::Node& root) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    root.add(L.box().absolute(0, 0).size(W.w, W.h).hit("dismiss"));
    const float itemH = 24;
    float w = 0;
    for (auto& o : popup_.options) w = std::max(w, ts().measure(Regular, 13, o));
    w = std::max(w + 48, popup_.anchor.w + 14);
    float full = popup_.options.size() * itemH + 12;
    float h = std::min(full, W.h - 16);
    popupMax_ = full - h;
    // macOS: the menu opens with the chosen item over the button
    float want = popup_.anchor.y - 6 - std::max(0, popup_.sel) * itemH;
    float y = std::clamp(want, W.y + 8, W.bottom() - h - 8);
    if (popupScroll_ < 0) popupScroll_ = std::clamp(y - want, 0.f, popupMax_);   // keep the chosen item over the button
    float x = std::clamp(popup_.anchor.x - 24, W.x + 8, W.right() - w - 8);
    ui::Node& menu = L.box().absolute(x - W.x, y - W.y).size(w, h).column().pad(6).clip();
    ui::Node& items = L.box().column().shrink(0).margin(YGEdgeTop, -popupScroll_);
    menu.onPaint([&R](const Rect& f) {
        popoverGlass(R, f, kMenuR);
    });
    for (size_t i = 0; i < popup_.options.size(); i++) {
        std::string hid = "opt:" + std::to_string(i);
        bool hot = hover() == hid, sel = (int)i == popup_.sel;
        ui::Node& it = L.box().row().h(itemH).align(YGAlignCenter).hit(hid);
        it.onPaint([this, &R, hot, sel](const Rect& f) {
            if (hot) R.rect(f, kMenuHiR, kMenuAccent);
            if (sel) symbol({f.x + 7, f.cy() - 5.5f, 12, 11}, "checkmark", hot ? Color::white() : kInk, 0);
        });
        it.add(L.box().w(24));
        it.add(L.label(popup_.options[i], Regular, 13, hot ? Color::white() : kInk));
        items.add(it);
    }
    menu.add(items);
    root.add(menu);
}

void SystemSettings::buildSheet(ui::Node& root) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    ui::Node& dim = L.box().absolute(0, 0).size(W.w, W.h).hit("modal");
    dim.onPaint([&R](const Rect& f) { R.rect(f, kWinR, Color::black(0.35f)); });
    root.add(dim);
    const float sw = 400;
    ui::Node& sh = L.box().absolute((W.w - sw) / 2, 64).w(sw).column().pad(20).gap(8);
    sh.onPaint([&R](const Rect& f) {
        popoverGlass(R, f, 22);
    });
    // long titles and messages: two lines
    auto lines = [&](const std::string& s, Font f, float size, Color c) {
        if (ts().measure(f, size, s) <= sw - 40) { sh.add(L.label(s, f, size, c)); return; }
        size_t mid = s.size() / 2, a = s.rfind(' ', mid), b = s.find(' ', mid);
        size_t sp = a == std::string::npos ? b : b == std::string::npos ? a : (mid - a < b - mid ? a : b);
        sh.add(L.label(s.substr(0, sp), f, size, c));
        if (sp != std::string::npos) sh.add(L.label(s.substr(sp + 1), f, size, c));
    };
    lines(sheet_.title, Bold, 13, kInk);
    if (!sheet_.message.empty()) lines(sheet_.message, Regular, 11.5f, kInk2);
    if (sheet_.field) {
        std::string shown = sheet_.password ? std::string(sheet_.text.size(), '*') : sheet_.text;
        ui::Node& fld = L.box().h(28).row().align(YGAlignCenter).pad(8, 0).margin(YGEdgeTop, 6);
        fld.onPaint([&R](const Rect& f) {
            R.rect(f, 6, isDark() ? Color::black(0.25f) : Color::white());
            R.rectBorder(f.inset(-2), 8, Color::black(0), 2.5f, kAccent.alpha(0.75f));
        });
        ui::Node& lbl = L.label(shown, Regular, 13, kInk);
        fld.add(lbl);
        bool blink = std::fmod(now(), 1.f) < 0.55f, sel = sheet_.selected;
        lbl.onPaint([&R, sel](const Rect& f) {
            if (sel) R.rect({f.x - 1, f.y - 1, f.w + 2, f.h + 2}, 3, kAccent.alpha(0.55f));
        });
        fld.onPaintAfter([&R, &lbl, blink, sel](const Rect& f) {
            if (blink && !sel) R.rect({lbl.frame.right() + 1, f.y + 6, 1.5f, f.h - 12}, 0, fg(0.9f));
        });
        sh.add(fld);
    }
    ui::Node& btns = L.box().row().justify(YGJustifyFlexEnd).gap(10).margin(YGEdgeTop, 10);
    auto btn = [&](const std::string& label, const std::string& hid, bool primary) {
        float tw = ts().measure(Regular, 13, label);
        ui::Node& b = L.box().h(26).w(std::max(76.f, tw + 28)).center().hit(hid);
        bool hot = hover() == hid;
        b.onPaint([&R, primary, hot](const Rect& f) {
            if (primary) R.rect(f, f.h / 2, kAccent.alpha(hot ? 0.85f : 1));
            else R.rect(f, f.h / 2, fg(hot ? 0.2f : 0.13f));
        });
        b.add(L.label(label, primary ? Semibold : Regular, 13, primary ? Color::white() : kInk));
        btns.add(b);
    };
    if (sheet_.field) btn(tr("Cancel"), "sheet:cancel", false);
    btn(sheet_.ok, "sheet:ok", true);
    sh.add(btns);
    root.add(sh);
}

} // namespace

int main(int argc, char** argv) {
    SystemSettings app;
    return app.run(argc, argv);
}
