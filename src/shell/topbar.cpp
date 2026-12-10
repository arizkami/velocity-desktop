// The menu bar made real: the Sphere menu (Sleep / Restart / Shut Down / Lock /
// Log Out through GNOME's session manager or logind, Recent Items, Force Quit,
// Software Update in System Settings), the desktop's menus (Empty Trash...), the
// status-item menus (Wi-Fi networks, Bluetooth devices, battery and energy
// mode, Focus), Notification Center under the clock (calendar + the
// notifications received) and the alerts that confirm destructive commands.
#include "shell/shell.h"
#include "sphere/appindex.h"
#include "sphere/sysinfo.h"
#include "sphere/system.h"

#include <xkbcommon/xkbcommon-keysyms.h>
#include <algorithm>
#include <cmath>
#include <csignal>
#include <ctime>
#include <unistd.h>

namespace shell {

using namespace text;
using namespace sphere;

namespace {
// panel text (calendar, notifications, alerts): follows the appearance
Color panelInk() { return isDark() ? Color::white(0.92f) : Color::black(0.85f); }

const apps::App* findApp(std::initializer_list<const char*> ids) {
    for (const char* id : ids)
        for (const auto& a : apps::all())
            if (a.id == id) return &a;
    return nullptr;
}
const apps::App* activityMonitor() {
    return findApp({"sphere:activity", "net.nokyan.Resources.desktop", "org.gnome.SystemMonitor.desktop", "gnome-system-monitor.desktop",
                    "org.kde.plasma-systemmonitor.desktop"});
}

} // namespace

// a codepoint that sticks to the one before it (Thai vowel / tone marks, other combining marks)
static bool attached(uint32_t c) {
    return (c >= 0x0300 && c <= 0x036F) || c == 0x0E31 || (c >= 0x0E34 && c <= 0x0E3A) || (c >= 0x0E47 && c <= 0x0E4E) ||
           c == 0x200D || (c >= 0xFE00 && c <= 0xFE0F);
}

std::vector<std::string> wrapLines(TextSystem& ts, Font f, float size, const std::string& s, float maxW) {
    std::vector<std::string> out;
    std::string line, word;
    // a word wider than a line goes by characters (Thai and CJK have no spaces between words)
    auto breakWord = [&] {
        size_t i = 0;
        std::string chunk;
        while (i < word.size()) {
            // one cluster: a codepoint and the marks attached to it
            size_t j = i;
            do {
                unsigned char c0 = (unsigned char)word[j];
                size_t len = c0 < 0x80 ? 1 : c0 < 0xE0 ? 2 : c0 < 0xF0 ? 3 : 4;
                j = std::min(word.size(), j + len);
                if (j >= word.size()) break;
                unsigned char n0 = (unsigned char)word[j];
                uint32_t cp = n0 < 0x80 ? n0 : n0 < 0xE0 ? ((n0 & 0x1F) << 6) | (word[j + 1] & 0x3F)
                            : n0 < 0xF0 && j + 2 < word.size() ? ((n0 & 0x0F) << 12) | ((word[j + 1] & 0x3F) << 6) | (word[j + 2] & 0x3F)
                            : 0;
                if (!attached(cp)) break;
            } while (true);
            std::string cl = word.substr(i, j - i);
            std::string t = line.empty() ? chunk + cl : line + chunk + cl;
            if (!(line.empty() && chunk.empty()) && ts.measure(f, size, t) > maxW) {
                std::string done = line + chunk;
                while (!done.empty() && done.back() == ' ') done.pop_back();
                out.push_back(done);
                line.clear();
                chunk = cl;
            } else chunk += cl;
            i = j;
        }
        line += chunk;
        word.clear();
    };
    auto flushWord = [&] {
        if (word.empty()) return;
        std::string t = line.empty() ? word : line + " " + word;
        if (ts.measure(f, size, t) <= maxW) line = t;
        else if (ts.measure(f, size, word) <= maxW) { out.push_back(line); line = word; }
        else {
            if (!line.empty()) line += " ";
            breakWord();
            return;
        }
        word.clear();
    };
    for (char c : s) {
        if (c == ' ') flushWord();
        else if (c == '\n') { flushWord(); out.push_back(line); line.clear(); }
        else word += c;
    }
    flushWord();
    if (!line.empty()) out.push_back(line);
    return out;
}

// ================================================================== menus
std::vector<MenuEntry> Shell::sphereMenu() const {
    auto sep = separator();
    // made each time the menu is drawn: follows the language
    std::vector<MenuEntry> m = {{tr("About This Sphere"), "", SAbout}, sep, {tr("System Settings…"), "", SSettings}};
    m.push_back({tr("Software Update…"), "", SSoftwareUpdate});   // System Settings ▸ General ▸ Software Update
    m.push_back(sep);
    // Recent Items: the apps opened last (Launchpad / Dock)
    auto rec = apps::recent();
    MenuEntry hdr{tr("Recent Items")};
    hdr.header = true;
    m.push_back(hdr);
    int n = 0;
    for (const auto& id : rec) {
        if (n >= 5) break;
        for (const auto& a : apps::all())
            if (a.id == id) { m.push_back({a.displayName(), "", SRecent0 + n}); n++; break; }
    }
    if (n == 0) m.push_back({tr("No Recent Items"), "", 0, false, true});
    m.push_back(sep);
    m.push_back({tr("Force Quit…"), "⌥⌘⎋", SForceQuit});
    m.push_back(sep);
    m.push_back({tr("Sleep"), "", SSleep});
    m.push_back({tr("Restart…"), "", SRestart});
    m.push_back({tr("Shut Down…"), "", SShutDown});
    m.push_back(sep);
    m.push_back({tr("Lock Screen"), "⌃⌘Q", SLock});
    const char* user = getenv("USER");
    m.push_back({trf("Log Out %1…", user ? user : ""), "⇧⌘Q", SLogOut});
    return m;
}

// What the menu bar shows when no app is focused (the desktop "is" Files).
std::vector<Menu> Shell::desktopMenus() const {
    auto sep = separator();
    MenuEntry empty{tr("Empty Trash…"), "⇧⌘⌫", SEmptyTrash};
    empty.disabled = !trashFull_;
    // made again whenever the bar is drawn or a menu opens (nothing compares these labels): follows the language
    return {
        {tr("Files"), {{trf("About %1", "SphereOS"), "", SAbout}, sep, {tr("Settings…"), "⌘,", SSettings}, sep, empty, sep,
                       {trf("Quit %1", "Sphere Shell"), "⌘Q", SQuitShell}}},
        {tr("File"), {{tr("New Files Window"), "⌘N", SNewFiles}, {tr("New Terminal"), "⌘T", SNewTerminal}}},
        {tr("Edit"), {{tr("Undo"), "⌘Z", 0, false, true}, {tr("Copy"), "⌘C", 0, false, true}, {tr("Paste"), "⌘V", 0, false, true}}},
        {trc("menu", "View"), {{tr("as Icons"), "⌘1", 0, false, true}, {tr("as List"), "⌘2", 0, false, true}}},
        {tr("Go"), {{tr("Home"), "⇧⌘H", SGoHome}, {tr("Desktop"), "⇧⌘D", SGoDesktop}, {tr("Documents"), "⇧⌘O", SGoDocuments},
                    {tr("Downloads"), "⌥⌘L", SGoDownloads}, {tr("Applications"), "⇧⌘A", SLaunchpad}}},
        {tr("Window"), {{tr("Minimize"), "⌘M", 0, false, true}, {tr("Zoom"), "", 0, false, true}, sep,
                        {"Mission Control", "F3", SMissionControl}}},
        {tr("Help"), {{trf("%1 Help", "Sphere"), "", SHelp}}},
    };
}

void Shell::shellAction(int action) {
    std::string home = sysinfo::homeDir();
    auto failed = [this](const std::string& what) {
        return [this, what](bool ok, const std::string& err) {
            if (!ok && err.find("NotAuthorized") == std::string::npos && err.find("Cancel") == std::string::npos)
                notify(what, err.empty() ? tr("The request failed.") : err, 8, "Settings");
        };
    };
    if (action >= SRecent0 && action < SRecent0 + 5) {
        auto rec = apps::recent();
        int k = action - SRecent0, n = 0;
        for (const auto& id : rec)
            for (const auto& a : apps::all())
                if (a.id == id) {
                    if (n++ == k) { launchApp(a); return; }
                    break;
                }
        return;
    }
    switch (action) {
    case SAbout: startApp("settings", "about"); break;
    case SSettings: startApp("settings"); break;
    case SNewFiles: startApp("files"); break;
    case SNewTerminal: startApp("terminal"); break;
    case SGoHome: startApp("files", home); break;
    case SGoDesktop: startApp("files", home + "/Desktop"); break;
    case SGoDocuments: startApp("files", home + "/Documents"); break;
    case SGoDownloads: startApp("files", home + "/Downloads"); break;
    case SGoApps: startApp("files", "/usr/share/applications"); break;
    case SLaunchpad: openLaunchpad(); break;
    case SMissionControl: openMissionControl(); break;
    case SSoftwareUpdate: startApp("settings", "softwareupdate"); break;
    case SForceQuit: openStatusMenu("status:forcequit"); break;
    case SSleep: sys::sessionAction(sys::SessionAction::Sleep, failed(tr("Sleep"))); break;
    case SLock: sys::sessionAction(sys::SessionAction::Lock, failed(tr("Lock Screen"))); break;
    case SRestart:
    case SShutDown:
    case SLogOut: {
        auto act = action == SRestart ? sys::SessionAction::Restart
                 : action == SShutDown ? sys::SessionAction::ShutDown : sys::SessionAction::LogOut;
        const std::string& what = action == SRestart ? tr("Restart") : action == SShutDown ? tr("Shut Down") : tr("Log Out");
        if (sys::hasSessionManager()) {   // GNOME shows its own confirmation (and a 60 s countdown)
            sys::sessionAction(act, failed(what));
        } else {
            const std::string& q = action == SRestart ? tr("Are you sure you want to restart your computer now?")
                                 : action == SShutDown ? tr("Are you sure you want to shut down your computer now?")
                                 : tr("Are you sure you want to quit all applications and log out now?");
            showAlert(q, tr("Applications that are open will be closed."), what, true,
                      [act, f = failed(what)] { sys::sessionAction(act, f); });
        }
        break;
    }
    case SEmptyTrash: {
        size_t n = sys::trashCount();
        if (!n) break;
        showAlert(trn("Are you sure you want to permanently erase the %1 item in the Trash?",
                      "Are you sure you want to permanently erase the %1 items in the Trash?", (long long)n),
                  tr("You can’t undo this action."), tr("Empty Trash"), true, [this] {
                      sys::emptyTrash();
                      trashChecked_ = -10;   // the Dock icon follows on the next tick
                  });
        break;
    }
    case SQuitShell: dpy_.quit(); break;
    case SHelp: {
        char exe[4096];
        ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
        std::string dir = k > 0 ? std::string(exe, (size_t)k) : "";
        dir = dir.substr(0, dir.rfind('/'));
        for (std::string p : {dir + "/../README.md", dir + "/README.md", dir + "/../share/doc/sphere/README.md"})
            if (access(p.c_str(), R_OK) == 0) {
                char* real = realpath(p.c_str(), nullptr);
                std::string uri = "file://" + std::string(real ? real : p.c_str());
                free(real);
                platform::Surface* from = views_[single_ ? PWall : PBar].surf;
                dpy_.activationToken(from, "org.sphere.help", [uri](std::string token) { apps::openUri(uri, token); });
                return;
            }
        notify(trf("%1 Help", "Sphere"), tr("The README wasn't found next to sphere-shell."), 8, "Settings");
        break;
    }
    case SUnavailable: notify(tr("Not in this preview"), tr("That command isn't implemented yet."), 8, "Settings"); break;
    }
}

// --------------------------------------------------------- status menus
void Shell::statusClick(const std::string& h) {
    if (h == "status:control") {
        ccOpen_ = !ccOpen_;
        ccDetail_.clear();   // opens on the grid
        if (ccOpen_) {   // what Control Center shows: fresh
            sys::refreshPower();
            refreshMedia();
        }
    }
    else if (h == "status:clock") ncOpen_ = !ncOpen_;
    else if (h == "status:search") openSpotlight();
    else if (h.rfind("status:tray:", 0) == 0) openTrayMenu(h);
    else openStatusMenu(h);
}

// A tray icon: its menu, as macOS's menu bar extras open theirs on a click; one without a menu is activated
// (shows its window). The menu comes over D-Bus, so it opens when the answer is back.
void Shell::openTrayMenu(const std::string& h) {
    std::string key = h.substr(12);
    menuOpen_ = -1;
    ccOpen_ = false;
    ncOpen_ = false;
    Rect at = hitRect(h);
    auto activate = [this, key, at] { tray_.activate(key, (int)at.cx(), (int)at.bottom()); };
    tray_.menu(key, [this, h, key, activate](std::vector<TrayEntry> es) {
        if (es.empty()) {
            activate();
            return;
        }
        if (menuOpen_ >= 0 || !dockMenuFor_.empty() || ccOpen_ || ncOpen_) return;   // something else opened meanwhile
        dockMenu_.clear();
        dockMenuFns_.clear();
        for (const auto& e : es) {
            if (e.separator) {
                dockMenu_.push_back(separator());
                dockMenuFns_.push_back(nullptr);
                continue;
            }
            MenuEntry m{e.label, "", e.enabled ? 1 : 0, false, !e.enabled};
            m.header = e.header;
            m.checked = e.checked;
            dockMenu_.push_back(m);
            int id = e.id;
            dockMenuFns_.push_back(e.header || !e.enabled ? std::function<void()>() : [this, key, id] { tray_.menuEvent(key, id); });
        }
        dockMenuFor_ = h;
        redrawAll();
    });
}

void Shell::openStatusMenu(const std::string& h) {
    dockMenu_.clear();
    dockMenuFns_.clear();
    menuOpen_ = -1;
    ccOpen_ = false;
    ncOpen_ = false;
    auto add = [&](const std::string& label, std::function<void()> fn, bool checked = false, const std::string& right = "") {
        MenuEntry e{label, right, fn ? 1 : 0, false, !fn};
        e.checked = checked;
        dockMenu_.push_back(e);
        dockMenuFns_.push_back(std::move(fn));
    };
    // a Wi-Fi network row: round badge with the signal, lock when secured
    auto addNet = [&](const sys::WifiNet& n, std::function<void()> fn) {
        MenuEntry e{n.ssid, "", 1};
        e.icon = sys::wifiSymbol(n.strength);   // the symbol dims its own empty tiers
        e.iconOn = n.active;
        if (n.secure) e.trailing = "lock.fill";
        dockMenu_.push_back(e);
        dockMenuFns_.push_back(std::move(fn));
    };
    auto info = [&](const std::string& label) {   // grey, not clickable
        add(label, nullptr);
    };
    auto header = [&](const std::string& label, const std::string& right = "") {
        MenuEntry e{label, right};
        e.header = true;
        dockMenu_.push_back(e);
        dockMenuFns_.push_back(nullptr);
    };
    auto sep = [&] { dockMenu_.push_back(separator()); dockMenuFns_.push_back(nullptr); };
    auto settingsPane = [this](const char* pane) { return [this, pane] { startApp("settings", pane); }; };
    auto report = [this](const std::string& what) {
        return [this, what](bool ok, const std::string& err) {
            if (!ok) notify(what, err.empty() ? tr("The request failed.") : err, 101, "");
            redrawAll();
        };
    };

    if (h == "status:wifi") {
        sys::refreshNetwork();
        sys::wifiScan();
        const sys::Wifi& w = sys::wifi();
        if (!w.present) {
            header("Wi-Fi");
            info(tr("No Wi-Fi hardware found"));
        } else {
            header("Wi-Fi", w.enabled ? tr("On") : tr("Off"));
            add(w.enabled ? tr("Turn Wi-Fi Off") : tr("Turn Wi-Fi On"), [this, on = !w.enabled] {
                sys::setWifiEnabled(on);
                statusChecked_ = -10;
            });
            if (w.enabled) {
                std::vector<sys::WifiNet> known, other;
                for (const auto& n : w.nets) (n.known || n.active ? known : other).push_back(n);
                auto net = [&](const sys::WifiNet& n) {
                    if (n.active) {
                        addNet(n, settingsPane("wifi"));
                    } else if (n.known || !n.secure) {
                        std::string ssid = n.ssid;
                        addNet(n, [this, ssid, report] {
                            sys::wifiConnect(ssid, "", report("Wi-Fi"));
                            statusChecked_ = -10;
                        });
                    } else {   // needs a password: System Settings asks for it
                        addNet(n, settingsPane("wifi"));
                    }
                };
                if (!known.empty()) {
                    sep();
                    header(tr("Known Networks"));
                    for (size_t i = 0; i < known.size() && i < 6; i++) net(known[i]);
                }
                if (!other.empty()) {
                    sep();
                    header(tr("Other Networks"));
                    for (size_t i = 0; i < other.size() && i < 6; i++) net(other[i]);
                }
                if (known.empty() && other.empty()) info(tr("Looking for networks…"));
                if (!w.current.empty()) {
                    sep();
                    add(trf("Disconnect from %1", w.current), [] { sys::wifiDisconnect(); });
                }
            }
        }
        sep();
        add(tr("Wi-Fi Settings…"), settingsPane("wifi"));
    } else if (h == "status:bt") {
        sys::refreshBluetooth();
        const sys::Bluetooth& b = sys::bluetooth();
        header(tr("Bluetooth"), b.present ? (b.powered ? tr("On") : tr("Off")) : "");
        if (!b.present) {
            info(tr("No Bluetooth hardware found"));
        } else {
            add(b.powered ? tr("Turn Bluetooth Off") : tr("Turn Bluetooth On"), [this, on = !b.powered] {
                sys::setBluetoothPowered(on);
                statusChecked_ = -10;
            });
            std::vector<sys::BtDev> paired;
            for (const auto& d : b.devices)
                if (d.paired) paired.push_back(d);
            if (b.powered && !paired.empty()) {
                sep();
                header(tr("Devices"));
                for (const auto& d : paired) {
                    std::string right = d.battery >= 0 ? std::to_string(d.battery) + "%" : d.connected ? tr("Connected") : "";
                    std::string path = d.path, name = d.name;
                    bool conn = d.connected;
                    add(d.name, [this, path, conn, report, name] { sys::btConnect(path, !conn, report(name)); }, conn, right);
                }
            }
        }
        sep();
        add(tr("Bluetooth Settings…"), settingsPane("bluetooth"));
    } else if (h == "status:battery") {
        sys::refreshPower();
        const sys::Power& p = sys::power();
        header(tr("Battery"), p.hasBattery ? std::to_string((int)std::lround(p.percent)) + "%" : "");
        if (p.hasBattery) {
            std::string state;
            if (p.full) state = tr("Fully Charged");
            else if (p.secondsLeft > 0) {
                int64_t m = p.secondsLeft / 60;
                char mm[8];
                snprintf(mm, sizeof mm, "%02lld", (long long)(m % 60));
                // %1:%2 is hours:minutes
                state = p.charging ? trf("%1:%2 until full", (long long)(m / 60), mm) : trf("%1:%2 remaining", (long long)(m / 60), mm);
            } else state = p.charging ? tr("Charging") : tr("Calculating…");
            info(state);
            info(trf("Power Source: %1", p.onAC ? tr("Power Adapter") : tr("Battery")));
        }
        if (!p.profiles.empty()) {
            sep();
            header(tr("Energy Mode"));
            auto mode = [&](const char* id, const std::string& label) {
                if (std::find(p.profiles.begin(), p.profiles.end(), id) == p.profiles.end()) return;
                std::string pid = id;
                add(label, [this, pid] { sys::setPowerProfile(pid); redrawAll(); }, p.profile == id);
            };
            mode("power-saver", tr("Low Power"));
            mode("balanced", tr("Automatic"));
            mode("performance", tr("High Power"));
        }
        sep();
        add(tr("Battery Settings…"), settingsPane("battery"));
    } else if (h == "status:share") {
        header(tr("Screen Sharing"));
        // screenshare.cpp keeps "An app" / "Your screen" (English) for what it doesn't know: translated here
        std::string app = tr(sharing_.app);
        bool whole = sharing_.what.empty() || sharing_.what == "Your screen";
        info(whole ? trf("%1 is sharing your screen", app) : trf("%1 is sharing “%2”", app, tr(sharing_.what)));
        sep();
        add(tr("Stop Sharing"), [this] { stopSharing(); });
    } else if (h == "status:input") {
        header(tr("Input Sources"));
        for (int i = 0; i < (int)inputLayouts_.size(); i++) {
            const auto& l = inputLayouts_[i];
            add(l.second.empty() ? l.first : l.second, [this, i] { setInputLayout(i); }, i == inputLayout_,
                layoutBadge(i));
        }
        sep();
        add(tr("Next Input Source"), [this] { setInputLayout((inputLayout_ + 1) % std::max<int>(1, (int)inputLayouts_.size())); },
            false, "\u2318Space");
        add(tr("Keyboard Settings…"), settingsPane("keyboard"));
    } else if (h == "status:focus") {
        header(tr("Focus"));
        add(tr("Do Not Disturb"), [this] { ccToggle("focus"); }, doNotDisturb());
        sep();
        add(tr("Focus Settings…"), settingsPane("focus"));
    } else if (h == "status:forcequit") {
        header(tr("Force Quit Applications"));
        int n = 0;
        for (auto& c : clients_) {
            if (c.appId.empty() || c.pid <= 0) continue;
            int pid = c.pid;
            std::string name = c.name.empty() ? c.appId : tr(c.name);
            add(c.title.empty() || c.title == name ? name : name + " — " + c.title, [this, pid, name] {
                showAlert(trf("Do you want to force “%1” to quit?", name), tr("You will lose any unsaved changes."),
                          tr("Force Quit"), true, [pid] { kill(pid, SIGKILL); });
            });
            n++;
        }
        if (!n) info(tr("No SphereOS apps are open"));
        if (const apps::App* am = activityMonitor()) {
            sep();
            apps::App a = *am;
            add(trf("Open %1…", a.displayName()), [this, a] { launchApp(a); });
        }
    } else {
        return;
    }
    dockMenuFor_ = h;
    redrawAll();
}

// ==================================================== notification center
void Shell::drawNotificationCenter() {
    ncAppear_ = tweenTo(ncTw_, ncOpen_, motion::kMove, motion::kQuick);
    if (ncAppear_ <= 0) return;
    float e = ncAppear_;
    BlurFx fx{this, 1 - e};   // blurs in as it appears, out as it goes
    const float PW = 344, x0 = W_ - PW - 10 + (1 - e) * 40, y0 = kMenuBarH + 8;
    R().setOpacity(e);
    auto& hits = cur_->hits;
    float y = y0;

    // ---- calendar widget
    time_t now = time(nullptr);
    tm lt{};
    localtime_r(&now, &lt);
    tm first = lt;
    first.tm_mday = 1;
    mktime(&first);
    int lead = first.tm_wday;   // Sunday first, as macOS in en_US
    tm nextm = first;
    nextm.tm_mon += 1;
    mktime(&nextm);
    int days = (int)std::lround(difftime(mktime(&nextm), mktime(&first)) / 86400.0);
    int rows = (lead + days + 6) / 7;
    const float cell = (PW - 32) / 7, rowH = 24;
    float ch = 16 + 20 + 20 + rows * rowH + 12;
    Rect card{x0, y, PW, ch};
    fx.r = {x0 - 4, y0 - 4, PW + 8, H_ - y0};
    R().shadow(card.offset(0, 10), 24, 26, Color::black(isDark() ? 0.35f : 0.18f));
    R().glass(card, 24, menuGlass());
    popoverBorder(R(), card, 24);
    hits.push_back({"nc:card", card});
    // month and year in the language (Thai: the Buddhist-era year)
    std::string month = i18n::monthName(lt.tm_mon), year = std::to_string(i18n::year(lt.tm_year + 1900));
    float mw = ts_.measure(Bold, 15, month);
    ts_.drawIn(R(), Bold, 15, {x0 + 16, y + 14, mw + 2, 20}, month, Color::rgb(255, 69, 58), 0);
    ts_.drawIn(R(), Bold, 15, {x0 + 16 + mw + 6, y + 14, 120, 20}, year, panelInk(), 0);
    float gy = y + 16 + 22;
    for (int i = 0; i < 7; i++)
        ts_.drawIn(R(), Semibold, 10.5f, {x0 + 16 + i * cell, gy, cell, 16}, i18n::weekdayInitial(i), fg(0.45f), 1);
    gy += 20;
    for (int d = 1; d <= days; d++) {
        int k = lead + d - 1;
        Rect c{x0 + 16 + (k % 7) * cell, gy + (k / 7) * rowH, cell, rowH};
        bool today = d == lt.tm_mday;
        if (today) R().rect({c.cx() - 11, c.cy() - 11, 22, 22}, 11, Color::rgb(255, 69, 58));
        bool weekend = k % 7 == 0 || k % 7 == 6;
        ts_.drawIn(R(), today ? Bold : Medium, 12, c, std::to_string(d),
                   today ? Color::white() : weekend ? fg(0.55f) : panelInk(), 1);
    }
    y += ch + 10;

    // ---- notifications
    ts_.drawIn(R(), Bold, 13, {x0 + 6, y, 200, 22}, tr("Notifications"), fg(0.95f), 0);
    if (!history_.empty()) {
        const std::string& clear = tr("Clear");
        float cw = std::max(64.f, ts_.measure(Semibold, 11.5f, clear) + 24);
        Rect clr{x0 + PW - cw, y, cw, 22};
        bool hot = hover_ == "nc:clear";
        R().rect(clr, 11, fg(hot ? 0.22f : 0.12f));
        ts_.drawIn(R(), Semibold, 11.5f, clr, clear, panelInk(), 1);
        hits.push_back({"nc:clear", clr});
    }
    y += 30;
    if (history_.empty()) {
        Rect empty{x0, y, PW, 56};
        R().glass(empty, 20, menuGlass());
        popoverBorder(R(), empty, 20);
        ts_.drawIn(R(), Medium, 12.5f, empty, tr("No Notifications"), fg(0.50f), 1);
        hits.push_back({"nc:card", empty});
    }
    float maxY = H_ - dockRect_.h - 30;
    // groups (one app's notifications), the most recent first; their notes newest first
    std::vector<std::pair<std::string, std::vector<const Note*>>> groups;
    for (auto it = history_.rbegin(); it != history_.rend(); ++it) {
        std::string key = it->groupKey();
        auto g = std::find_if(groups.begin(), groups.end(), [&](auto& x) { return x.first == key; });
        if (g == groups.end()) groups.push_back({key, {&*it}});
        else g->second.push_back(&*it);
    }
    const float textX = 56, textW = PW - textX - 14;
    auto bodyLines = [&](const Note& n, bool all) {
        auto lines = wrapLines(ts_, Regular, 12, n.body, textW - 26);
        size_t cap = all ? 14 : 2;
        if (lines.size() > cap) {
            lines.resize(cap);
            lines[cap - 1] = ts_.ellipsize(Regular, 12, lines[cap - 1] + "…", textW - 26);
        }
        return lines;
    };
    auto cardH = [&](const Note& n, bool all) { return 14 + 17 + bodyLines(n, all).size() * 16 + 12.f; };
    // hovered: the card itself or one of its buttons (ids end in ":<note id>")
    auto hotFor = [&](const std::string& suffix) {
        return hover_.rfind("nc:", 0) == 0 && hover_.size() > suffix.size() &&
               hover_.compare(hover_.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    auto xButton = [&](const Rect& card, const std::string& id) {
        Rect xr{card.x - 7, card.y - 7, 22, 22};
        R().shadow(xr.offset(0, 2), 11, 6, Color::black(0.25f));
        R().glass(xr, 11, menuGlass());
        popoverBorder(R(), xr, 11);
        symbol(xr.inset(6.5f), "xmark", hover_ == id ? panelInk() : fg(0.7f), -1);
        hits.push_back({id, xr});
    };
    // one card; `stackKey` set: the top of a closed stack (a click opens it, ✕ clears the group)
    auto drawCard = [&](const Note& n, float cy, const std::string& stackKey, size_t stackCount) {
        bool all = stackKey.empty() && ncMore_.count(n.id);
        auto lines = bodyLines(n, all);
        bool longer = stackKey.empty() && bodyLines(n, true).size() > 2;
        float h = 14 + 17 + lines.size() * 16 + 12;
        Rect f{x0, cy, PW, h};
        std::string sfx = stackKey.empty() ? ":" + std::to_string(n.id) : ":" + stackKey;
        bool hot = stackKey.empty() ? hotFor(sfx) : (hover_ == "nc:grp:" + stackKey || hover_ == "nc:gx:" + stackKey);
        R().shadow(f.offset(0, 6), 20, 16, Color::black(0.25f));
        R().glass(f, 20, menuGlass());
        popoverBorder(R(), f, 20);
        appIcon({f.x + 12, f.y + 12, 34, 34}, n.icon, n.file);
        char tm_[16];
        tm when{};
        localtime_r(&n.when, &when);
        strftime(tm_, sizeof tm_, "%H:%M", &when);
        float right = 70;
        if (stackCount > 1) {   // how many are in the stack
            std::string c = std::to_string(stackCount);
            float cw = std::max(20.f, ts_.measure(Semibold, 11, c) + 12);
            Rect badge{f.x + f.w - 14 - cw, f.y + 11, cw, 18};
            R().rect(badge, 9, fg(0.16f));
            ts_.drawIn(R(), Semibold, 11, badge, c, panelInk(), 1);
            ts_.drawIn(R(), Regular, 11, {badge.x - 60, f.y + 12, 54, 16}, tm_, fg(0.45f), 2);
            right = 14 + cw + 60;
        } else {
            ts_.drawIn(R(), Regular, 11, {f.x + f.w - 70, f.y + 12, 56, 16}, tm_, fg(0.45f), 2);
        }
        ts_.drawIn(R(), Semibold, 13, {f.x + textX, f.y + 12, f.w - textX - right, 17},
                   ts_.ellipsize(Semibold, 13, n.title, f.w - textX - right), panelInk(), 0);
        float ly = f.y + 12 + 18;
        for (auto& l : lines) {
            ts_.drawIn(R(), Regular, 12, {f.x + textX, ly, textW, 16}, l, fg(0.78f), 0);
            ly += 16;
        }
        if (stackKey.empty()) {
            hits.push_back({"nc:card" + sfx, f});
            if (longer && hot) {   // open up to the whole text / back to two lines
                Rect cr{f.x + f.w - 34, f.y + f.h - 30, 22, 22};
                R().rect(cr, 11, fg(hover_ == "nc:more" + sfx ? 0.24f : 0.13f));
                symbol(cr.inset(6.5f), all ? "chevron.up" : "chevron.down", panelInk(), -1);
                hits.push_back({"nc:more" + sfx, cr});
            }
            if (hot) xButton(f, "nc:x" + sfx);
        } else {
            hits.push_back({"nc:grp:" + stackKey, f});
            if (hot) xButton(f, "nc:gx:" + stackKey);
        }
        return h;
    };
    for (auto& [key, notes] : groups) {
        if (y + 66 >= maxY) break;
        bool open = notes.size() > 1 && ncGroupsOpen_.count(key);
        if (notes.size() == 1) {
            y += drawCard(*notes[0], y, "", 1) + 8;
            continue;
        }
        if (!open) {   // a stack: the newest on top, the edges of two more under it
            float h = cardH(*notes[0], false);
            int under = (int)std::min<size_t>(2, notes.size() - 1);
            for (int k = under; k >= 1; k--) {
                Rect e{x0 + 10.f * k, y + h - 20 + 8.f * k, PW - 20.f * k, 20};
                R().glass(e, 14, menuGlass());
                popoverBorder(R(), e, 14);
                R().rect(e, 14, Color::black(isDark() ? 0.12f * k : 0.04f * k));
                hits.push_back({"nc:grp:" + key, e});
            }
            drawCard(*notes[0], y, key, notes.size());
            y += h + 8 * under + 8;
            continue;
        }
        // an open group: its name, Show Less and ✕, then every card
        std::string name = notes[0]->app.empty() ? notes[0]->title : notes[0]->app;
        Rect hdr{x0, y, PW, 24};
        ts_.drawIn(R(), Semibold, 12.5f, {hdr.x + 6, hdr.y, PW - 150, 24}, ts_.ellipsize(Semibold, 12.5f, name, PW - 150),
                   fg(0.9f), 0);
        Rect gx{hdr.x + PW - 24, hdr.y + 1, 22, 22};
        R().rect(gx, 11, fg(hover_ == "nc:gx:" + key ? 0.24f : 0.12f));
        symbol(gx.inset(6.5f), "xmark", panelInk(), -1);
        hits.push_back({"nc:gx:" + key, gx});
        const std::string& showLess = tr("Show Less");
        float lw = ts_.measure(Semibold, 11.5f, showLess) + 22;
        Rect less{gx.x - 6 - lw, hdr.y + 1, lw, 22};
        R().rect(less, 11, fg(hover_ == "nc:less:" + key ? 0.24f : 0.12f));
        ts_.drawIn(R(), Semibold, 11.5f, less, showLess, panelInk(), 1);
        hits.push_back({"nc:less:" + key, less});
        hits.push_back({"nc:card", {hdr.x, hdr.y, less.x - hdr.x, hdr.h}});
        y += 30;
        for (const Note* n : notes) {
            if (y + 66 >= maxY) break;
            y += drawCard(*n, y, "", 1) + 8;
        }
    }
    R().setOpacity(1);
}

// ================================================================ alerts
void Shell::showAlert(const std::string& title, const std::string& message, const std::string& ok, bool destructive,
                      std::function<void()> fn) {
    alert_ = {true, title, message, ok, destructive, std::move(fn)};
    menuOpen_ = -1;
    dockMenuFor_.clear();
    ccOpen_ = false;
    ncOpen_ = false;
    redrawAll();
}

void Shell::alertClick(const std::string& h) {
    if (h == "alert:ok") {
        auto fn = alert_.fn;
        alert_.open = false;
        if (fn) fn();
    } else if (h == "alert:cancel") {
        alert_.open = false;
    }
    redrawAll();
}

// macOS 26 alert: a glass card with the icon on top, bold title, the
// message, and two capsule buttons side by side.
void Shell::drawAlert() {
    alertAppear_ = tweenTo(alertTw_, alert_.open, motion::kQuick, motion::kFast);
    if (alertAppear_ <= 0) return;
    float e = alertAppear_;
    BlurFx fx{this, 1 - e};   // blurs in as it appears, out as it goes
    const float AW = 272, pad = 18;
    auto title = wrapLines(ts_, Bold, 13, alert_.title, AW - 2 * pad);
    auto msg = wrapLines(ts_, Regular, 11.5f, alert_.message, AW - 2 * pad);
    float h = pad + 60 + 10 + title.size() * 17 + 6 + msg.size() * 15 + 16 + 30 + pad;
    Rect P{std::round((W_ - AW) / 2), std::round(H_ * 0.30f - (1 - e) * 8), AW, h};
    auto& hits = cur_->hits;
    hits.push_back({"alert:bg", {0, 0, W_, H_}});
    fx.r = P;
    fx.rad = 26;
    R().setOpacity(e);
    R().rect({0, 0, W_, H_}, 0, Color::black(0.18f));
    R().shadow(P.offset(0, 18), 26, 40, Color::black(0.45f));
    R().glass(P, 26, menuGlass());
    popoverBorder(R(), P, 26);
    hits.push_back({"alert:panel", P});
    appIcon({P.cx() - 30, P.y + pad, 60, 60}, 8, "Settings");
    float y = P.y + pad + 70;
    for (auto& l : title) { ts_.drawIn(R(), Bold, 13, {P.x + pad, y, AW - 2 * pad, 17}, l, panelInk(), 1); y += 17; }
    y += 6;
    for (auto& l : msg) { ts_.drawIn(R(), Regular, 11.5f, {P.x + pad, y, AW - 2 * pad, 15}, l, fg(0.80f), 1); y += 15; }
    y += 16;
    float bw = (AW - 2 * pad - 10) / 2;
    Rect cancel{P.x + pad, y, bw, 30}, ok{P.x + pad + bw + 10, y, bw, 30};
    R().rect(cancel, 15, fg(hover_ == "alert:cancel" ? 0.22f : 0.14f));
    ts_.drawIn(R(), Medium, 13, cancel, tr("Cancel"), panelInk(), 1);
    R().rect(ok, 15, alert_.destructive ? Color::rgb(235, 64, 52) : kMenuAccent);
    if (hover_ == "alert:ok") R().rect(ok, 15, Color::white(0.10f));
    ts_.drawIn(R(), Semibold, 13, ok, alert_.ok, Color::white(), 1);
    hits.push_back({"alert:cancel", cancel});
    hits.push_back({"alert:ok", ok});
    R().setOpacity(1);
}

// ============================================================ password prompt
void Shell::drawAuth() {
    authAppear_ = tweenTo(authTw_, auth_.open, motion::kQuick, motion::kFast);
    if (authAppear_ <= 0) return;
    float e = authAppear_;
    BlurFx fx{this, 1 - e};   // blurs in as it appears, out as it goes
    const float AW = 300, pad = 20, fieldH = 28;
    auto title = wrapLines(ts_, Bold, 13, auth_.title, AW - 2 * pad);
    auto msg = wrapLines(ts_, Regular, 11.5f, auth_.message, AW - 2 * pad);
    auto err = wrapLines(ts_, Regular, 11.5f, auth_.error, AW - 2 * pad);
    float h = pad + 56 + 12 + title.size() * 17 + 4 + msg.size() * 15 + 14 + fieldH * 2 + 8 +
              (err.empty() ? 0 : 8 + err.size() * 15) + 16 + 30 + pad;
    float dx = 0;
    if (auth_.shake >= 0) {   // wrong password: the panel shakes its head
        auth_.shake += frameDt_;
        dx = std::sin(auth_.shake * 45) * 9 * std::max(0.f, 1 - auth_.shake / 0.45f);
        if (auth_.shake > 0.45f) auth_.shake = -1;
        animating_ = true;
    }
    Rect P{std::round((W_ - AW) / 2 + dx), std::round(H_ * 0.26f - (1 - e) * 8), AW, h};
    auto& hits = cur_->hits;
    hits.push_back({"auth:bg", {0, 0, W_, H_}});
    fx.r = P;
    fx.rad = 26;
    gfx::Renderer& r = R();
    r.setOpacity(e);
    r.rect({0, 0, W_, H_}, 0, Color::black(0.25f));
    r.shadow(P.offset(0, 18), 26, 40, Color::black(0.45f));
    r.glass(P, 26, menuGlass());
    popoverBorder(r, P, 26);
    hits.push_back({"auth:panel", P});

    // the asking app's icon (or Settings) with a lock badge
    Rect ic{P.cx() - 28, P.y + pad, 56, 56};
    appIcon(ic, 8, auth_.icon.empty() ? "Settings" : auth_.icon);
    Rect badge{ic.right() - 22, ic.bottom() - 22, 26, 26};
    r.rect(badge, 13, Color{0.98f, 0.80f, 0.20f, 1});
    symbol(badge.inset(6), "lock.fill", Color::black(0.75f), 0);
    float y = ic.bottom() + 12;
    for (auto& l : title) { ts_.drawIn(r, Bold, 13, {P.x + pad, y, AW - 2 * pad, 17}, l, panelInk(), 1); y += 17; }
    y += 4;
    for (auto& l : msg) { ts_.drawIn(r, Regular, 11.5f, {P.x + pad, y, AW - 2 * pad, 15}, l, fg(0.78f), 1); y += 15; }
    y += 14;

    // User Name (fixed) and Password
    Rect uf{P.x + pad, y, AW - 2 * pad, fieldH}, pf{P.x + pad, y + fieldH + 8, AW - 2 * pad, fieldH};
    r.rect(uf, 8, fg(0.06f));
    ts_.drawIn(r, Regular, 13, uf.inset(10, 0), auth_.user, fg(0.55f), 0);
    r.rect(pf, 8, fg(0.10f));
    r.rect(pf.inset(-2), 10, Color{0.04f, 0.52f, 1.f, 0.55f * (auth_.busy ? 0.4f : 1.f)});   // focus ring
    r.rect(pf, 8, isDark() ? Color{0.17f, 0.17f, 0.18f, 1} : Color::white());
    Rect text = pf.inset(10, 0);
    if (auth_.password.empty()) {
        ts_.drawIn(r, Regular, 13, text, tr("Password"), fg(0.35f), 0);
    } else {   // one dot per character
        size_t n = 0;
        for (unsigned char c : auth_.password) n += (c & 0xC0) != 0x80;
        float x = text.x + 4;
        for (size_t i = 0; i < n && x < text.right() - 6; i++, x += 10) r.rect({x - 3.5f, text.cy() - 3.5f, 7, 7}, 3.5f, fg(0.9f));
        text.x = x - 6;
    }
    if (!auth_.busy && std::fmod(now(), 1.0f) < 0.55f)   // caret
        r.rect({auth_.password.empty() ? text.x : text.x + 2, pf.cy() - 8, 1.5f, 16}, 0, fg(0.9f));
    animating_ = animating_ || auth_.open;   // caret blink
    y = pf.bottom() + 8;
    if (!err.empty()) {
        y += 8;
        for (auto& l : err) { ts_.drawIn(r, Regular, 11.5f, {P.x + pad, y, AW - 2 * pad, 15}, l, Color::rgb(255, 105, 97), 1); y += 15; }
    }
    y += 16;
    float bw = (AW - 2 * pad - 10) / 2;
    Rect cancel{P.x + pad, y, bw, 30}, ok{P.x + pad + bw + 10, y, bw, 30};
    r.rect(cancel, 15, fg(hover_ == "auth:cancel" ? 0.22f : 0.14f));
    ts_.drawIn(r, Medium, 13, cancel, tr("Cancel"), panelInk(), 1);
    bool canOk = !auth_.password.empty() && !auth_.busy;
    r.rect(ok, 15, canOk ? kMenuAccent : fg(0.10f));
    if (canOk && hover_ == "auth:ok") r.rect(ok, 15, Color::white(0.10f));
    ts_.drawIn(r, Semibold, 13, ok, auth_.busy ? tr("Checking…") : tr("OK"), canOk ? Color::white() : fg(0.40f), 1);
    hits.push_back({"auth:cancel", cancel});
    hits.push_back({"auth:ok", ok});
    r.setOpacity(1);
}

// ============================================================ screen sharing
// "Choose what to share": the asking app, the screens as tiles, windows as rows (screenshare.cpp)
void Shell::drawSharePicker() {
    shareAppear_ = tweenTo(shareTw_, share_.open, motion::kQuick, motion::kFast);
    if (shareAppear_ <= 0) return;
    float e = shareAppear_;
    BlurFx fx{this, 1 - e};
    gfx::Renderer& r = R();
    const float AW = 520, pad = 22, iconS = 48;
    std::vector<int> screens, windows;
    for (int i = 0; i < (int)share_.sources.size(); i++) (share_.sources[i].window ? windows : screens).push_back(i);

    std::string app = share_.app.empty() ? tr("An app") : share_.app;
    float textW = AW - 2 * pad - iconS - 14;
    auto title = wrapLines(ts_, Bold, 13, trf("“%1” wants to share your screen", app), textW);
    auto msg = wrapLines(ts_, Regular, 11.5f,
                         trf("Choose what %1 can see. It sees everything shown there until you stop sharing.", app), textW);
    float headH = std::max(iconS, title.size() * 17.f + 4 + msg.size() * 15.f);

    // the screen picture: one tile per screen (several screens: the picture is all of them side by side)
    gfx::Texture shot;
    if (share_.thumbReady && !share_.thumb.empty()) shot = r.loadImage(share_.thumb, 640, 400, true);
    int cols = screens.size() <= 1 ? 1 : 2;
    float tileW = cols == 1 ? 300 : (AW - 2 * pad - 18) / 2;
    float aspect = shot ? (float)shot.h / std::max(1, shot.w) : 0.625f;
    if (screens.size() > 1 && shot) aspect = (float)shot.h / std::max(1.f, shot.w / (float)screens.size());
    float tileH = std::round(tileW * aspect);
    int rows = ((int)screens.size() + cols - 1) / cols;
    float screensH = screens.empty() ? 0 : 22 + rows * (tileH + 8 + 30);
    float windowsH = windows.empty() ? 0 : 26 + std::min<size_t>(windows.size(), 6) * 30;
    float h = pad + headH + 18 + screensH + windowsH + 14 + 30 + pad;

    Rect P{std::round((W_ - AW) / 2), std::round(std::max(40.f, H_ * 0.22f - (1 - e) * 8)), AW, h};
    auto& hits = cur_->hits;
    hits.push_back({"share:bg", {0, 0, W_, H_}});
    fx.r = P;
    fx.rad = 26;
    r.setOpacity(e);
    r.rect({0, 0, W_, H_}, 0, Color::black(0.25f));
    r.shadow(P.offset(0, 18), 26, 40, Color::black(0.45f));
    r.glass(P, 26, menuGlass());
    popoverBorder(r, P, 26);
    hits.push_back({"share:panel", P});

    // who asks, with a screen badge
    Rect ic{P.x + pad, P.y + pad, iconS, iconS};
    appIcon(ic, 8, share_.icon);
    Rect badge{ic.right() - 20, ic.bottom() - 20, 24, 24};
    r.rect(badge, 12, Color::rgb(142, 68, 230));
    symbol(badge.inset(5.5f), "rectangle.on.rectangle", Color::white(), 0);
    float tx = ic.right() + 14, y = P.y + pad + std::max(0.f, (iconS - (title.size() * 17.f + 4 + msg.size() * 15.f)) / 2);
    for (auto& l : title) { ts_.drawIn(r, Bold, 13, {tx, y, textW, 17}, l, panelInk(), 0); y += 17; }
    y += 4;
    for (auto& l : msg) { ts_.drawIn(r, Regular, 11.5f, {tx, y, textW, 15}, l, fg(0.70f), 0); y += 15; }
    y = P.y + pad + headH + 18;

    Color accent = kMenuAccent;
    if (!screens.empty()) {
        ts_.drawIn(r, Semibold, 11.5f, {P.x + pad, y, AW - 2 * pad, 16}, screens.size() == 1 ? tr("Entire Screen") : tr("Entire Screens"),
                   fg(0.55f), 0);
        y += 22;
        float gridW = cols * tileW + (cols - 1) * 18;
        float gx = P.x + (AW - gridW) / 2;
        for (int k = 0; k < (int)screens.size(); k++) {
            int i = screens[k];
            const auto& src = share_.sources[i];
            Rect t{gx + (k % cols) * (tileW + 18), y + (k / cols) * (tileH + 38), tileW, tileH};
            bool sel = i == share_.sel, hov = hover_ == "share:src:" + std::to_string(i);
            if (sel) r.rect(t.inset(-4), 12, accent);
            else if (hov) r.rect(t.inset(-4), 12, fg(0.18f));
            r.rect(t, 8, Color::black(0.35f));
            if (shot) {
                if (screens.size() == 1) r.image(t, shot.id, 8);
                else {   // no cropping in the renderer: the whole picture, contained
                    float k2 = std::min(t.w / shot.w, t.h / shot.h);
                    r.image({t.cx() - shot.w * k2 / 2, t.cy() - shot.h * k2 / 2, shot.w * k2, shot.h * k2}, shot.id, 0);
                }
            } else {
                symbol(Rect{t.cx() - 22, t.cy() - 18, 44, 36}, "display", fg(0.45f), 0);
                animating_ = true;   // the picture is on its way
            }
            Rect cap{t.x - 10, t.bottom() + 8, t.w + 20, 22};
            const std::string& caption = tr(src.caption);   // a screen: "Built-in Display" (screenshare.cpp)
            float cw = std::min(cap.w, ts_.measure(Medium, 12, caption) + 18);
            Rect pill{cap.cx() - cw / 2, cap.y, cw, cap.h};
            if (sel) r.rect(pill, 11, accent);
            ts_.drawIn(r, Medium, 12, pill, ts_.ellipsize(Medium, 12, caption, cw - 12), sel ? Color::white() : panelInk(), 1);
            hits.push_back({"share:src:" + std::to_string(i), {t.x - 4, t.y - 4, t.w + 8, t.h + 38}});
        }
        y += screensH - 22;
    }
    if (!windows.empty()) {
        ts_.drawIn(r, Semibold, 11.5f, {P.x + pad, y + 4, AW - 2 * pad, 16}, tr("Window"), fg(0.55f), 0);
        y += 26;
        for (size_t k = 0; k < windows.size() && k < 6; k++) {
            int i = windows[k];
            Rect row{P.x + pad - 6, y, AW - 2 * pad + 12, 28};
            bool sel = i == share_.sel, hov = hover_ == "share:src:" + std::to_string(i);
            if (sel) r.rect(row, 7, accent);
            else if (hov) r.rect(row, 7, fg(0.10f));
            Color ink = sel ? Color::white() : panelInk();
            symbol({row.x + 10, row.cy() - 7, 18, 14}, "macwindow", ink, 0);
            ts_.drawIn(r, Regular, 13, {row.x + 36, row.y, row.w - 46, row.h}, share_.sources[i].caption, ink, 0);
            hits.push_back({"share:src:" + std::to_string(i), row});
            y += 30;
        }
    }

    float by = P.bottom() - pad - 30;
    Rect ok{P.right() - pad - 96, by, 96, 30}, cancel{ok.x - 10 - 96, by, 96, 30};
    r.rect(cancel, 15, fg(hover_ == "share:cancel" ? 0.22f : 0.14f));
    ts_.drawIn(r, Medium, 13, cancel, tr("Cancel"), panelInk(), 1);
    r.rect(ok, 15, accent);
    if (hover_ == "share:ok") r.rect(ok, 15, Color::white(0.10f));
    ts_.drawIn(r, Semibold, 13, ok, tr("Share"), Color::white(), 1);
    hits.push_back({"share:cancel", cancel});
    hits.push_back({"share:ok", ok});
    r.setOpacity(1);
}

} // namespace shell
