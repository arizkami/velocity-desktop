// sphere-activity: Activity Monitor.
// Every process with its CPU, memory, disk and network use (tabs, as macOS has them), sortable by any
// column, searchable, as a list or as a tree; the system's CPU load, memory pressure, disk and network
// graphs below; Inspect (⌘I) a process, and Quit / Force Quit it (⌥⌘Q), through polkit when it is
// another user's.
#include "procs.h"
#include "sphere/app.h"
#include "sphere/appindex.h"

#include <glib.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <set>
#include <unistd.h>

using namespace sphere;
using namespace text;

namespace {

enum Tab { TCpu, TMemory, TDisk, TNetwork, TabCount };
// English (N_): shown through tr()
const char* const kTabNames[] = {"CPU", N_("Memory"), N_("Disk"), N_("Network")};

enum Col { CName, CCpu, CCpuTime, CThreads, CPid, CUser, CMem, CPrivate, CSwap, CWritten, CRead, CSockets };
struct Column {
    Col id;
    const char* title;
    float w;     // 0: the name column, whatever is left
    int align;   // 0 left, 2 right
};
std::vector<Column> columnsFor(int tab) {
    // titles in English (N_), shown through tr()
    const Column name{CName, N_("Process Name"), 0, 0}, pid{CPid, "PID", 64, 2}, user{CUser, N_("User"), 104, 0},
        thr{CThreads, N_("Threads"), 64, 2};
    switch (tab) {
    case TMemory:
        return {name, {CMem, N_("Memory"), 88, 2}, {CPrivate, N_("Private Memory"), 112, 2}, {CSwap, N_("Swap"), 80, 2}, thr, pid, user};
    case TDisk: return {name, {CWritten, N_("Bytes Written"), 112, 2}, {CRead, N_("Bytes Read"), 112, 2}, pid, user};
    case TNetwork: return {name, {CSockets, N_("Sockets"), 72, 2}, thr, pid, user};
    default: return {name, {CCpu, "% CPU", 70, 2}, {CCpuTime, N_("CPU Time"), 92, 2}, thr, pid, user};
    }
}
Col defaultSort(int tab) { return tab == TMemory ? CMem : tab == TDisk ? CWritten : tab == TNetwork ? CSockets : CCpu; }

enum View { VAll, VTree, VMine, VSystem, VOthers, VActive, ViewCount };
// English (N_): shown through tr()
const char* const kViewNames[] = {N_("All Processes"), N_("All Processes, Hierarchically"), N_("My Processes"),
                                  N_("System Processes"), N_("Other User Processes"), N_("Active Processes")};
const int kEvery[] = {1, 2, 5};
const char* const kEveryNames[] = {N_("Update Very Often (1 sec)"), N_("Update Often (2 sec)"), N_("Update Normally (5 sec)")};

enum Act {
    ActQuitProcess = 1, ActInspect, ActFind,
    ActQuitNow, ActForceNow, ActAdminQuit, ActAdminForce, ActCloseInfo,
    ActTab = 20,      // + tab
    ActView = 40,     // + view
    ActEvery = 60,    // + index into kEvery
};

const Color kRed = Color::rgb(255, 69, 58), kBlue = Color::rgb(10, 132, 255), kGreen = Color::rgb(48, 209, 88),
            kYellow = Color::rgb(255, 214, 10);

std::string lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

std::string utf8(uint32_t c) {
    std::string s;
    if (c < 0x80) s += (char)c;
    else if (c < 0x800) { s += (char)(0xC0 | (c >> 6)); s += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { s += (char)(0xE0 | (c >> 12)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
    else { s += (char)(0xF0 | (c >> 18)); s += (char)(0x80 | ((c >> 12) & 0x3F)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
    return s;
}

const std::string& stateName(char s) {
    switch (s) {
    case 'R': return tr("Running");
    case 'S': return tr("Sleeping");
    case 'D': return tr("Waiting for the disk");
    case 'Z': return tr("Zombie (ended, not yet collected)");
    case 'T': case 't': return tr("Stopped");
    case 'I': return tr("Idle");
    default: return tr("Unknown");
    }
}

bool thaiMark(uint32_t c) { return c == 0x0E31 || (c >= 0x0E34 && c <= 0x0E3A) || (c >= 0x0E47 && c <= 0x0E4E); }

long long bootTime() {
    static long long bt = -1;
    if (bt >= 0) return bt;
    bt = 0;
    if (FILE* f = fopen("/proc/stat", "r")) {
        char line[256];
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, "btime ", 6)) bt = atoll(line + 6);
        fclose(f);
    }
    return bt;
}

class ActivityMonitor : public App {
public:
    ActivityMonitor() : App(*findApp("activity"), 960, 640) { setMinSize(640, 420); }

protected:
    void started(const std::vector<std::string>&) override {
        for (int t = 0; t < TabCount; t++) {
            sortCol_[t] = defaultSort(t);
            sortDesc_[t] = true;
        }
        if (const char* e = getenv("SPHERE_ACTIVITY_TAB")) tab_ = std::clamp(atoi(e), 0, TabCount - 1);
        mon_.sample(tab_ == TDisk, tab_ == TNetwork);
        nextSample_ = now() + 0.5f;   // the first real numbers (CPU needs two samples)
        rebuild();
        setTitle(tr("Activity Monitor"));
    }
    void tick() override {
        if (now() >= nextSample_) {
            mon_.sample(tab_ == TDisk, tab_ == TNetwork);
            nextSample_ = now() + (float)kEvery[every_];
            rebuild();
            redraw();
        }
        if (searching_) {   // caret blink
            static bool phase = true;
            bool p = std::fmod(now() - caretT0_, 1.f) < 0.55f;
            if (p != phase) {
                phase = p;
                redraw();
            }
        }
    }
    void build(ui::Node& root, bool focused) override;
    void click(const std::string& hit, bool dbl) override;
    bool key(const platform::InputEvent& e) override;
    void scroll(const std::string&, float dy) override {
        if (alert_.open || menu_.open) return;
        scroll_ = std::clamp(scroll_ + dy * 2.5f, 0.f, maxScroll_);
    }
    std::vector<Menu> menus() override;
    void action(int id) override;

private:
    am::Monitor mon_;
    float nextSample_ = 0;
    int every_ = 1;
    int tab_ = TCpu, view_ = VAll;
    Col sortCol_[TabCount];
    bool sortDesc_[TabCount];

    // the list as shown: indexes into mon_.procs(), with their depth in the tree view
    struct Row { int proc; int depth; };
    std::vector<Row> rows_;
    int selPid_ = -1;
    void rebuild();
    bool shown(const am::Proc& p) const;
    bool less(const am::Proc& a, const am::Proc& b) const;
    int selectedRow() const;
    void select(int row);
    void ensureVisible(int row);
    const am::Proc* selected() const { return selPid_ >= 0 ? mon_.find(selPid_) : nullptr; }

    float scroll_ = 0, maxScroll_ = 0, topPad_ = 0;
    Rect table_;   // the list's area (window coordinates), from the last frame
    static constexpr float kRowH = 24, kPadX = 10, kGap = 8;

    // search
    bool searching_ = false;
    std::string query_;
    float caretT0_ = 0;

    // doing things
    void quitProcess();
    void signalProcess(int pid, int sig, bool admin);
    int pendingPid_ = -1;
    std::string pendingName_;
    int infoPid_ = -1;

    struct CItem { std::string label; int act = 0; bool disabled = false, sep = false, checked = false; };
    struct { bool open = false; float x = 0, y = 0; std::vector<CItem> items; } menu_;
    struct { bool open = false; std::string title, msg; std::vector<std::pair<std::string, int>> buttons; } alert_;
    void alert(const std::string& title, const std::string& msg, std::vector<std::pair<std::string, int>> buttons = {}) {
        if (buttons.empty()) buttons = {{tr("OK"), 0}};
        alert_ = {true, title, msg, std::move(buttons)};
        menu_.open = false;
        redraw();
    }
    void openMenu(float x, float y, std::vector<CItem> items) {
        menu_ = {true, x, y, std::move(items)};
        redraw();
    }

    // drawing
    std::vector<std::pair<float, float>> columnGeometry(float width) const;   // x, w of each column (from 0)
    void paintTable(const Rect& f, bool focused);
    void drawProcIcon(const am::Proc& p, const Rect& f);
    void buildPanel(ui::Node& content);
    void graph(const Rect& f, int kind);
    void buildInfo(ui::Node& root);
    void buildMenu(ui::Node& root);
    void buildAlert(ui::Node& root);
    std::vector<std::string> wrap(const std::string& s, Font f, float size, float maxW);
};

// ======================================================================= the list

bool ActivityMonitor::shown(const am::Proc& p) const {
    uid_t me = getuid();
    switch (view_) {
    case VMine: if (p.uid != me || p.kernel) return false; break;
    case VSystem: if (p.uid >= 1000 && !p.kernel) return false; break;
    case VOthers: if (p.uid < 1000 || p.uid == me || p.kernel) return false; break;
    case VActive: if (p.cpu < 0.05 && p.state != 'R') return false; break;
    default: break;
    }
    if (query_.empty()) return true;
    std::string q = lower(query_);
    return lower(p.name).find(q) != std::string::npos || lower(p.comm).find(q) != std::string::npos ||
           std::to_string(p.pid) == q || lower(p.user) == q;
}

bool ActivityMonitor::less(const am::Proc& a, const am::Proc& b) const {
    Col c = sortCol_[tab_];
    bool desc = sortDesc_[tab_];
    // ties (and the name column) go by name, A first (Z first when the name column is sorted backwards)
    auto byName = [&] {
        const am::Proc &x = c == CName && desc ? b : a, &y = c == CName && desc ? a : b;
        std::string nx = lower(x.name), ny = lower(y.name);
        return nx != ny ? nx < ny : x.pid < y.pid;
    };
    auto num = [&](double x, double y) {
        if (x == y) return byName();
        return desc ? x > y : x < y;
    };
    switch (c) {
    case CCpu: return num(a.cpu, b.cpu);
    case CCpuTime: return num((double)a.ticks, (double)b.ticks);
    case CThreads: return num(a.threads, b.threads);
    case CPid: return num(a.pid, b.pid);
    case CMem: return num((double)a.rss, (double)b.rss);
    case CPrivate: return num((double)a.anon, (double)b.anon);
    case CSwap: return num((double)a.swap, (double)b.swap);
    case CWritten: return num((double)a.writtenBytes, (double)b.writtenBytes);
    case CRead: return num((double)a.readBytes, (double)b.readBytes);
    case CSockets: return num(a.sockets, b.sockets);
    case CUser: {
        std::string x = lower(a.user), y = lower(b.user);
        if (x == y) return byName();
        return desc ? x > y : x < y;
    }
    default: return byName();
    }
}

void ActivityMonitor::rebuild() {
    const auto& ps = mon_.procs();
    rows_.clear();
    std::vector<int> keep;
    for (int i = 0; i < (int)ps.size(); i++)
        if (shown(ps[i])) keep.push_back(i);
    auto cmp = [&](int x, int y) { return less(ps[x], ps[y]); };
    if (view_ == VTree && query_.empty()) {
        // children under their parents (the kernel's row holds init)
        std::map<int, std::vector<int>> kids;
        std::set<int> present;
        for (int i : keep) present.insert(ps[i].pid);
        std::vector<int> roots;
        for (int i : keep) {
            const auto& p = ps[i];
            if (p.ppid != p.pid && present.count(p.ppid)) kids[p.ppid].push_back(i);
            else roots.push_back(i);
        }
        std::set<int> seen;
        std::function<void(int, int)> walk = [&](int i, int depth) {
            if (!seen.insert(ps[i].pid).second) return;
            rows_.push_back({i, depth});
            auto it = kids.find(ps[i].pid);
            if (it == kids.end()) return;
            auto v = it->second;
            std::sort(v.begin(), v.end(), cmp);
            for (int k : v) walk(k, depth + 1);
        };
        std::sort(roots.begin(), roots.end(), cmp);
        for (int r : roots) walk(r, 0);
    } else {
        std::sort(keep.begin(), keep.end(), cmp);
        for (int i : keep) rows_.push_back({i, 0});
    }
    if (selPid_ >= 0 && selectedRow() < 0) selPid_ = -1;   // ended, or filtered out
}

int ActivityMonitor::selectedRow() const {
    if (selPid_ < 0) return -1;
    const auto& ps = mon_.procs();
    for (size_t r = 0; r < rows_.size(); r++)
        if (ps[rows_[r].proc].pid == selPid_) return (int)r;
    return -1;
}

void ActivityMonitor::select(int row) {
    selPid_ = row >= 0 && row < (int)rows_.size() ? mon_.procs()[rows_[row].proc].pid : -1;
    if (row >= 0) ensureVisible(row);
    redraw();
}

void ActivityMonitor::ensureVisible(int row) {
    float visible = table_.h - topPad_ - 8;
    if (visible <= 0) return;
    float top = row * kRowH, bottom = top + kRowH;
    if (top < scroll_) scroll_ = top;
    else if (bottom > scroll_ + visible) scroll_ = bottom - visible;
    scroll_ = std::clamp(scroll_, 0.f, std::max(0.f, maxScroll_));
}

// ======================================================================= doing things

void ActivityMonitor::quitProcess() {
    const am::Proc* p = selected();
    if (!p) return;
    if (p->kernel || p->pid == 1) {
        alert(trf("“%1” can't be quit.", p->name), tr("It is part of the system: quitting it would stop the computer."));
        return;
    }
    pendingPid_ = p->pid;
    pendingName_ = p->name;
    std::string msg = trf("Do you really want to quit “%1”?", p->name);
    if (p->pid == getpid()) msg += " " + tr("(That is Activity Monitor itself.)");
    else if (p->comm == "sphere-shell" || p->comm == "sphere-composit")
        msg += " " + tr("The desktop needs it: the screen may go blank until it starts again.");
    alert(tr("Are you sure you want to quit this process?"), msg,
          {{tr("Cancel"), 0}, {tr("Force Quit"), ActForceNow}, {tr("Quit"), ActQuitNow}});
}

void ActivityMonitor::signalProcess(int pid, int sig, bool admin) {
    if (pid <= 1) return;
    if (admin) {
        // another user's: pkexec asks for an administrator's password (sphere-shell's polkit agent)
        std::string spid = std::to_string(pid);
        const char* argv[] = {"pkexec", "kill", "-s", sig == SIGKILL ? "KILL" : "TERM", spid.c_str(), nullptr};
        GError* err = nullptr;
        if (!g_spawn_async(nullptr, (gchar**)argv, nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, &err)) {
            alert(tr("The process couldn't be quit."), err && err->message ? std::string(err->message) : trf("%1 could not be started.", "pkexec"));
            if (err) g_error_free(err);
            return;
        }
        nextSample_ = now() + 1.5f;
        return;
    }
    if (kill(pid, sig) == 0 || errno == ESRCH) {
        nextSample_ = now() + 0.3f;   // show it gone
        return;
    }
    if (errno == EPERM) {
        const am::Proc* p = mon_.find(pid);
        std::string owner = p ? p->user : tr("another user");
        alert(trf("“%1” belongs to %2.", pendingName_, owner),
              tr("Quitting another user's process needs an administrator's password."),
              {{tr("Cancel"), 0}, {sig == SIGKILL ? tr("Force Quit as Administrator") : tr("Quit as Administrator"),
                                   sig == SIGKILL ? ActAdminForce : ActAdminQuit}});
        return;
    }
    alert(tr("The process couldn't be quit."), strerror(errno));
}

// ======================================================================= input

void ActivityMonitor::click(const std::string& part, bool dbl) {
    if (alert_.open) {
        if (part.rfind("alert:", 0) == 0) {
            size_t i = std::stoul(part.substr(6));
            int act = i < alert_.buttons.size() ? alert_.buttons[i].second : 0;
            alert_.open = false;
            if (act) action(act);
        }
        redraw();
        return;
    }
    if (menu_.open) {
        menu_.open = false;
        if (part.rfind("cm:", 0) == 0) {
            size_t i = std::stoul(part.substr(3));
            if (i < menu_.items.size() && !menu_.items[i].disabled && menu_.items[i].act) action(menu_.items[i].act);
        }
        redraw();
        if (part.rfind("rclick:", 0) != 0) return;
    }
    if (infoPid_ >= 0) {
        if (part == "info:quit") {
            int pid = infoPid_;
            infoPid_ = -1;
            selPid_ = pid;
            quitProcess();
        } else if (part == "info:close" || part == "dismiss-info") {
            infoPid_ = -1;
        }
        redraw();
        return;
    }
    if (part != "search" && searching_ && query_.empty()) searching_ = false;
    auto rowAt = [&](float y) {
        float top = table_.y + topPad_ + 4 - scroll_;
        int r = (int)std::floor((y - top) / kRowH);
        return y >= table_.y + topPad_ && r >= 0 && r < (int)rows_.size() ? r : -1;
    };
    if (part.rfind("rclick:", 0) == 0) {
        if (part == "rclick:table") {
            int r = rowAt(mouseY());
            select(r);
            if (r >= 0) {
                const am::Proc* p = selected();
                openMenu(mouseX(), mouseY(), {{tr("Inspect"), ActInspect}, {"", 0, false, true},
                                              {tr("Quit Process…"), ActQuitProcess, !p || p->kernel}});
            }
        }
        return;
    }
    if (part == "table") {
        int r = rowAt(mouseY());
        select(r);
        if (dbl && r >= 0) action(ActInspect);
    } else if (part.rfind("tab:", 0) == 0) {
        action(ActTab + std::stoi(part.substr(4)));
    } else if (part.rfind("sort:", 0) == 0) {
        auto cols = columnsFor(tab_);
        size_t i = std::stoul(part.substr(5));
        if (i < cols.size()) {
            if (sortCol_[tab_] == cols[i].id) sortDesc_[tab_] = !sortDesc_[tab_];
            else {
                sortCol_[tab_] = cols[i].id;
                // numbers biggest first, words from A
                sortDesc_[tab_] = !(cols[i].id == CName || cols[i].id == CUser || cols[i].id == CPid);
            }
            rebuild();
        }
    } else if (part == "stop") {
        quitProcess();
    } else if (part == "info") {
        action(ActInspect);
    } else if (part == "view") {
        std::vector<CItem> items;
        for (int v = 0; v < ViewCount; v++) items.push_back({tr(kViewNames[v]), ActView + v, false, false, view_ == v});
        items.push_back({"", 0, false, true});
        for (int k = 0; k < 3; k++) items.push_back({tr(kEveryNames[k]), ActEvery + k, false, false, every_ == k});
        openMenu(mouseX() - 60, mouseY() + 18, items);
    } else if (part == "search") {
        if (!searching_) action(ActFind);
    }
    redraw();
}

bool ActivityMonitor::key(const platform::InputEvent& e) {
    bool cmd = e.ctrl || e.super;
    if (alert_.open) {
        if (e.keysym == XKB_KEY_Escape) alert_.open = false;
        else if (e.keysym == XKB_KEY_Return || e.keysym == XKB_KEY_KP_Enter) {
            int act = alert_.buttons.empty() ? 0 : alert_.buttons.back().second;
            alert_.open = false;
            if (act) action(act);
        }
        redraw();
        return true;
    }
    if (menu_.open && e.keysym == XKB_KEY_Escape) {
        menu_.open = false;
        redraw();
        return true;
    }
    if (infoPid_ >= 0 && (e.keysym == XKB_KEY_Escape || (cmd && (e.keysym == XKB_KEY_i || e.keysym == XKB_KEY_I)))) {
        infoPid_ = -1;
        redraw();
        return true;
    }
    if (cmd && e.alt && (e.keysym == XKB_KEY_q || e.keysym == XKB_KEY_Q || e.latin == 'q')) {
        quitProcess();
        return true;
    }
    if (cmd) {
        uint32_t k = e.latin ? e.latin : e.keysym;
        if (k >= '1' && k <= '0' + TabCount) {
            action(ActTab + (int)(k - '1'));
            return true;
        }
        if (k == 'f' || k == 'F') { action(ActFind); return true; }
        if (k == 'i' || k == 'I') { action(ActInspect); return true; }
        return false;
    }
    if (searching_) {
        if (e.keysym == XKB_KEY_Escape) {
            searching_ = false;
            query_.clear();
        } else if (e.keysym == XKB_KEY_BackSpace) {
            while (!query_.empty() && ((unsigned char)query_.back() & 0xC0) == 0x80) query_.pop_back();
            if (!query_.empty()) query_.pop_back();
        } else if (e.keysym == XKB_KEY_Return || e.keysym == XKB_KEY_KP_Enter || e.keysym == XKB_KEY_Down) {
            searching_ = false;   // to the list
            if (selectedRow() < 0 && !rows_.empty()) select(0);
        } else if (e.utf32 >= 0x20 && e.utf32 != 0x7F) {
            query_ += utf8(e.utf32);
        } else {
            return false;
        }
        caretT0_ = now();
        scroll_ = 0;
        rebuild();
        redraw();
        return true;
    }
    int r = selectedRow();
    switch (e.keysym) {
    case XKB_KEY_Up: select(r < 0 ? (int)rows_.size() - 1 : std::max(0, r - 1)); return true;
    case XKB_KEY_Down: select(r < 0 ? 0 : std::min((int)rows_.size() - 1, r + 1)); return true;
    case XKB_KEY_Home: select(rows_.empty() ? -1 : 0); return true;
    case XKB_KEY_End: select((int)rows_.size() - 1); return true;
    case XKB_KEY_Page_Up: select(std::max(0, r - (int)((table_.h - topPad_) / kRowH))); return true;
    case XKB_KEY_Page_Down: select(std::min((int)rows_.size() - 1, r + (int)((table_.h - topPad_) / kRowH))); return true;
    case XKB_KEY_Return: case XKB_KEY_KP_Enter: action(ActInspect); return true;
    case XKB_KEY_Escape: selPid_ = -1; redraw(); return true;
    }
    if (e.utf32 > 0x20 && e.utf32 != 0x7F) {   // typing searches
        searching_ = true;
        query_ = utf8(e.utf32);
        caretT0_ = now();
        scroll_ = 0;
        rebuild();
        redraw();
        return true;
    }
    return false;
}

std::vector<Menu> ActivityMonitor::menus() {
    auto sep = separator();
    const am::Proc* p = selected();
    auto item = [](std::string l, std::string k, int a, bool disabled = false, bool checked = false) {
        MenuEntry m{l, k, a, false, disabled};
        m.checked = checked;
        return m;
    };
    std::vector<MenuEntry> view;
    view.push_back(item(tr("Quit Process"), "⌥⌘Q", ActQuitProcess, !p || p->kernel));
    view.push_back(item(tr("Inspect Process"), "⌘I", ActInspect, !p));
    view.push_back(sep);
    for (int t = 0; t < TabCount; t++) view.push_back(item(tr(kTabNames[t]), "⌘" + std::to_string(t + 1), ActTab + t, false, tab_ == t));
    view.push_back(sep);
    for (int v = 0; v < ViewCount; v++) view.push_back(item(tr(kViewNames[v]), "", ActView + v, false, view_ == v));
    view.push_back(sep);
    for (int k = 0; k < 3; k++) view.push_back(item(tr(kEveryNames[k]), "", ActEvery + k, false, every_ == k));
    return {{tr("Edit"), {item(tr("Find"), "⌘F", ActFind)}}, {trc("menu", "View"), view}};
}

void ActivityMonitor::action(int id) {
    menu_.open = false;
    if (id >= ActTab && id < ActTab + (int)TabCount) {
        int was = tab_;
        tab_ = id - ActTab;
        // the disk and network columns are only read while they show
        if ((tab_ == TDisk || tab_ == TNetwork) && was != tab_) nextSample_ = now();
        rebuild();
    } else if (id >= ActView && id < ActView + (int)ViewCount) {
        view_ = id - ActView;
        scroll_ = 0;
        rebuild();
    } else if (id >= ActEvery && id < ActEvery + 3) {
        every_ = id - ActEvery;
        nextSample_ = std::min(nextSample_, now() + (float)kEvery[every_]);
    } else {
        switch (id) {
        case ActQuitProcess: quitProcess(); break;
        case ActInspect:
            if (selPid_ >= 0) infoPid_ = selPid_;
            break;
        case ActFind:
            searching_ = true;
            caretT0_ = now();
            break;
        case ActQuitNow: signalProcess(pendingPid_, SIGTERM, false); break;
        case ActForceNow: signalProcess(pendingPid_, SIGKILL, false); break;
        case ActAdminQuit: signalProcess(pendingPid_, SIGTERM, true); break;
        case ActAdminForce: signalProcess(pendingPid_, SIGKILL, true); break;
        case ActCloseInfo: infoPid_ = -1; break;
        default: break;
        }
    }
    redraw();
}

// ======================================================================= drawing

std::vector<std::pair<float, float>> ActivityMonitor::columnGeometry(float width) const {
    auto cols = columnsFor(tab_);
    float fixed = 0;
    for (auto& c : cols) fixed += c.w;
    fixed += kGap * (float)(cols.size() - 1);
    float nameW = std::max(150.f, width - 2 * kPadX - fixed);
    std::vector<std::pair<float, float>> out;
    float x = kPadX;
    for (auto& c : cols) {
        float w = c.w > 0 ? c.w : nameW;
        out.push_back({x, w});
        x += w + kGap;
    }
    return out;
}

void ActivityMonitor::drawProcIcon(const am::Proc& p, const Rect& f) {
    auto& R = r();
    if (p.kernel) {
        R.icon(f.inset(1), 100, fg(0.65f));   // the sphere: the system itself
        return;
    }
    const auto& all = apps::all();
    if (p.app < 0 || p.app >= (int)all.size()) return;   // a program without an app: no icon, as macOS
    const auto& a = all[p.app];
    if (a.sphere)
        if (const AppDesc* d = findApp(a.sphereAppId)) {
            icons().appIcon(R, f, d->procIcon, d->iconFile);
            return;
        }
    if (!a.themeFile.empty())
        if (gfx::Texture t = themeIcon(a.themeFile)) {
            R.image(f.inset(-f.w * 0.06f), t.id, 0);
            return;
        }
    if (!a.iconPath.empty()) {
        int px = (int)std::ceil(f.w * R.scale());
        if (gfx::Texture t = R.loadImage(a.iconPath, px, px, true)) {
            float k = std::min(f.w / t.w, f.h / t.h);
            R.image({f.cx() - t.w * k / 2, f.cy() - t.h * k / 2, t.w * k, t.h * k}, t.id, 0);
        }
    }
}

void ActivityMonitor::paintTable(const Rect& f, bool focused) {
    auto& R = r();
    const auto& ps = mon_.procs();
    auto cols = columnsFor(tab_);
    auto geo = columnGeometry(f.w);
    float y0 = f.y + topPad_ + 4 - scroll_;
    int first = std::max(0, (int)std::floor((f.y - y0) / kRowH));
    int last = std::min((int)rows_.size(), (int)std::ceil((f.bottom() - y0) / kRowH) + 1);
    long hz = sysconf(_SC_CLK_TCK);
    for (int i = first; i < last; i++) {
        const am::Proc& p = ps[rows_[i].proc];
        Rect row{f.x + 8, y0 + i * kRowH, f.w - 16, kRowH};
        bool sel = p.pid == selPid_;
        if (sel) R.rect(row, 6, focused ? kAccent : fg(0.16f));
        else if (i % 2) R.rect(row, 6, fg(0.035f));
        Color ink = sel && focused ? Color::white() : kInk, ink2 = sel && focused ? Color::white(0.85f) : kInk;
        for (size_t c = 0; c < cols.size(); c++) {
            Rect cell{f.x + geo[c].first, row.y, geo[c].second, kRowH};
            std::string s;
            switch (cols[c].id) {
            case CName: {
                float indent = rows_[i].depth * 16.f;
                drawProcIcon(p, {cell.x + indent, cell.cy() - 8, 16, 16});
                Rect t{cell.x + indent + 22, cell.y, cell.w - indent - 22, cell.h};
                ts().drawIn(R, Regular, 13, t, ts().ellipsize(Regular, 13, p.name, t.w), ink, 0);
                continue;
            }
            case CCpu: s = am::percent(p.cpu); break;
            case CCpuTime: s = am::cpuTime(p.ticks, hz); break;
            case CThreads: s = std::to_string(p.threads); break;
            case CPid: s = std::to_string(p.pid); break;
            case CUser: s = p.user; break;
            case CMem: s = am::bytes(p.rss); break;
            case CPrivate: s = am::bytes(p.anon); break;
            case CSwap: s = am::bytes(p.swap); break;
            case CWritten: s = am::bytes(p.writtenBytes); break;
            case CRead: s = am::bytes(p.readBytes); break;
            case CSockets: s = p.sockets < 0 ? "—" : std::to_string(p.sockets); break;
            }
            ts().drawIn(R, Regular, 12.5f, cell, ts().ellipsize(Regular, 12.5f, s, cell.w), ink2, cols[c].align);
        }
    }
}

void ActivityMonitor::graph(const Rect& f, int kind) {
    auto& R = r();
    R.rect(f, 8, fg(0.05f));
    R.rectBorder(f, 8, Color::black(0), 1, fg(0.08f));
    const auto& h = mon_.history;
    Rect in = f.inset(3);
    float bw = in.w / (float)am::Monitor::kHistory;
    R.pushClip(in);
    auto colAt = [&](size_t k) { return in.right() - (float)(h.size() - k) * bw; };
    if (kind == TCpu || kind == TMemory) {
        for (float g = 0.25f; g < 1; g += 0.25f) R.rect({in.x, in.bottom() - in.h * g, in.w, 1}, 0, fg(0.05f));
        for (size_t k = 0; k < h.size(); k++) {
            float x = colAt(k);
            if (kind == TCpu) {
                float sh = h[k].system * in.h, uh = h[k].user * in.h;
                R.rect({x, in.bottom() - sh, bw + 0.3f, sh}, 0, kRed);
                R.rect({x, in.bottom() - sh - uh, bw + 0.3f, uh}, 0, kBlue);
            } else {
                float mh = h[k].mem * in.h;
                Color c = h[k].memLevel == 2 ? kRed : h[k].memLevel == 1 ? kYellow : kGreen;
                R.rect({x, in.bottom() - mh, bw + 0.3f, mh}, 0, Color{c.r, c.g, c.b, 0.85f});
            }
        }
    } else {
        // mirrored: read / received up (blue), written / sent down (red), each scaled to its busiest moment
        float top = 1024, bottom = 1024;
        for (auto& p : h) {
            top = std::max(top, kind == TDisk ? p.diskRead : p.netIn);
            bottom = std::max(bottom, kind == TDisk ? p.diskWrite : p.netOut);
        }
        float mid = in.cy();
        R.rect({in.x, mid, in.w, 1}, 0, fg(0.12f));
        for (size_t k = 0; k < h.size(); k++) {
            float x = colAt(k);
            float u = (kind == TDisk ? h[k].diskRead : h[k].netIn) / top * (in.h / 2 - 2);
            float d = (kind == TDisk ? h[k].diskWrite : h[k].netOut) / bottom * (in.h / 2 - 2);
            if (u > 0) R.rect({x, mid - u, bw + 0.3f, u}, 0, kBlue);
            if (d > 0) R.rect({x, mid + 1, bw + 0.3f, d}, 0, kRed);
        }
        ts().drawIn(R, Regular, 10, {in.x + 4, in.y, in.w - 8, 14}, am::rate(top), fg(0.4f), 0);
        ts().drawIn(R, Regular, 10, {in.x + 4, in.bottom() - 14, in.w - 8, 14}, am::rate(bottom), fg(0.4f), 0);
    }
    R.popClip();
}

void ActivityMonitor::buildPanel(ui::Node& content) {
    auto& L = layout();
    auto& R = r();
    ui::Node& panel = L.box().row().h(132).pad(16, 12).gap(18);
    panel.onPaint([&R](const Rect& f) { R.rect({f.x, f.y, f.w, 1}, 0, kLine); });
    struct Stat { std::string label, value; Color c; };
    auto stats = [&](std::vector<Stat> v) {
        ui::Node& col = L.box().column().w(210).justify(YGJustifyCenter).gap(3);
        for (auto& s : v) {
            ui::Node& line = L.box().row().h(17).align(YGAlignCenter);
            line.add(L.label(s.label, Regular, 12, kInk2).grow().shrink(1));
            line.add(L.label(s.value, Medium, 12, s.c, 2));
            col.add(line);
        }
        panel.add(col);
    };
    auto graphBox = [&](const std::string& title, int kind) {
        ui::Node& g = L.box().column().grow().shrink(1).gap(4);
        g.add(L.label(title, Semibold, 10.5f, fg(0.45f), 1).h(13));
        ui::Node& box = L.box().grow();
        box.onPaint([this, kind](const Rect& f) { graph(f, kind); });
        g.add(box);
        panel.add(g);
    };
    const auto& m = mon_;
    switch (tab_) {
    case TCpu:
        stats({{tr("System:"), am::percent(m.system, 2), kRed}, {tr("User:"), am::percent(m.user, 2), kBlue},
               {tr("Idle:"), am::percent(m.idle, 2), kInk}});
        graphBox(tr("CPU LOAD"), TCpu);
        stats({{tr("Threads:"), am::count((unsigned long long)m.threads), kInk},
               {tr("Processes:"), am::count((unsigned long long)m.processes), kInk},
               {tr("Cores:"), std::to_string(m.cores()), kInk}});
        break;
    case TMemory: {
        const am::Memory& me = m.mem;
        Color lc = me.level() == 2 ? kRed : me.level() == 1 ? kYellow : kGreen;
        stats({{tr("Physical Memory:"), am::bytes(me.total), kInk}, {tr("Memory Used:"), am::bytes(me.used), kInk},
               {tr("Cached Files:"), am::bytes(me.cached), kInk}, {tr("Swap Used:"), am::bytes(me.swapUsed), kInk}});
        graphBox(me.pressure >= 0 ? trf("MEMORY PRESSURE  %1", am::percent(me.pressure)) : tr("MEMORY PRESSURE"), TMemory);
        stats({{tr("App Memory:"), am::bytes(me.app), kInk}, {tr("Wired Memory:"), am::bytes(me.wired), kInk},
               {tr("Compressed:"), am::bytes(me.compressed), kInk},
               {tr("Pressure:"), me.level() == 2 ? tr("Critical") : me.level() == 1 ? tr("Warning") : tr("Normal"), lc}});
        break;
    }
    case TDisk:
        stats({{tr("Reads in:"), am::count(m.disk.a), kInk}, {tr("Writes out:"), am::count(m.disk.b), kInk},
               {tr("Reads in/sec:"), am::count(m.diskRate.a), kBlue}, {tr("Writes out/sec:"), am::count(m.diskRate.b), kRed}});
        graphBox(tr("DATA READ / WRITTEN"), TDisk);
        stats({{tr("Data read:"), am::bytes((long long)m.disk.bytesA), kInk},
               {tr("Data written:"), am::bytes((long long)m.disk.bytesB), kInk},
               {tr("Data read/sec:"), am::rate((double)m.diskRate.bytesA), kBlue},
               {tr("Data written/sec:"), am::rate((double)m.diskRate.bytesB), kRed}});
        break;
    default:
        stats({{tr("Packets in:"), am::count(m.net.a), kInk}, {tr("Packets out:"), am::count(m.net.b), kInk},
               {tr("Packets in/sec:"), am::count(m.netRate.a), kBlue}, {tr("Packets out/sec:"), am::count(m.netRate.b), kRed}});
        graphBox(tr("DATA RECEIVED / SENT"), TNetwork);
        stats({{tr("Data received:"), am::bytes((long long)m.net.bytesA), kInk},
               {tr("Data sent:"), am::bytes((long long)m.net.bytesB), kInk},
               {tr("Data received/sec:"), am::rate((double)m.netRate.bytesA), kBlue},
               {tr("Data sent/sec:"), am::rate((double)m.netRate.bytesB), kRed}});
        break;
    }
    content.add(panel);
}

void ActivityMonitor::build(ui::Node& root, bool focused) {
    auto& L = layout();
    auto& R = r();
    const float toolbarH = 52, headH = 28;
    const Rect W = window();
    root.column().onPaint([&R](const Rect& f) { R.rect(f, kWinR, kContent); });
    root.add(L.box().absolute(0, 0).size(W.w, toolbarH).hit("title"));

    // ---- the list fills the window to the top and scrolls under the floating toolbar and its header
    topPad_ = toolbarH + headH;
    ui::Node& stack = L.box().grow().shrink(1);
    ui::Node& area = L.box().absolute(0, 0).wPct(100).hPct(100).clip().hit("table");
    area.onPaint([this, focused](const Rect& f) {
        table_ = f;
        maxScroll_ = std::max(0.f, rows_.size() * kRowH + 8 - (f.h - topPad_));
        scroll_ = std::clamp(scroll_, 0.f, maxScroll_);
        paintTable(f, focused);
    });
    if (rows_.empty()) {
        ui::Node& empty = L.box().absolute(0, 0).wPct(100).hPct(100).padEdge(YGEdgeTop, topPad_).center();
        empty.add(L.label(query_.empty() ? tr("No Processes") : tr("No Results"), Medium, 13, fg(0.35f)));
        area.add(empty);
    }
    stack.add(area);

    ui::Node& overlay = L.box().absolute(0, 0).wPct(100).h(topPad_).column();
    overlay.onPaint([&R](const Rect& f) {
        scrollEdge(R, f, kContent, 0.9f);
        R.rect({f.x + 8, f.bottom() - 1, f.w - 16, 1}, 0, kLine);
        R.captureBackdrop();   // the capsules refract the rows under them
    });
    ui::Node& tb = L.box().row().h(toolbarH).padEdge(YGEdgeLeft, 84).padEdge(YGEdgeRight, 12).gap(10).align(YGAlignCenter).hit("title");
    {
        // fixed widths left and right of the tabs: they stay put whatever the view or the search
        ui::Node& t = L.box().column().w(150).justify(YGJustifyCenter);
        t.add(L.label(tr("Activity Monitor"), Bold, 14, kInk));   // labels ellipsize to the 150
        t.add(L.label(tr(kViewNames[view_]), Regular, 11, kInk2));
        tb.add(t);
    }
    // stop / inspect / view options
    {
        const am::Proc* p = selected();
        struct Btn { const char* hit; const char* sym; int glyph; bool en; };
        Btn btns[] = {{"stop", "xmark", 118, p && !p->kernel}, {"info", "info.circle", 106, p != nullptr},
                      {"view", "ellipsis.circle", 129, true}};
        ui::Node& c = L.box().row().h(36).pad(3, 0).align(YGAlignCenter);
        c.onPaint([&R](const Rect& f) { capsule(R, f); });
        for (auto& b : btns) {
            std::string hid = b.hit, sym = b.sym;
            int glyph = b.glyph;
            bool en = b.en, hot = hover() == hid && en;
            ui::Node& n = L.box().size(38, 30).center().hit(en ? hid : "");
            n.onPaint([this, &R, sym, glyph, en, hot](const Rect& f) {
                if (hot) R.rect(f, 15, fg(0.09f));
                symbol(f.inset(11, 8), sym, fg(en ? 0.92f : 0.30f), glyph);
            });
            c.add(n);
        }
        tb.add(c);
    }
    tb.add(L.spacer());
    // the tabs
    {
        ui::Node& seg = L.box().row().h(36).pad(3, 0).align(YGAlignCenter);
        seg.onPaint([&R](const Rect& f) { capsule(R, f); });
        for (int t = 0; t < TabCount; t++) {
            std::string hid = "tab:" + std::to_string(t);
            bool on = tab_ == t, hot = hover() == hid;
            const std::string& name = tr(kTabNames[t]);
            float w = ts().measure(Medium, 12.5f, name) + 26;
            ui::Node& b = L.box().size(w, 30).center().hit(hid);
            b.onPaint([&R, on, hot](const Rect& f) {
                if (on) R.rect(f, 15, fg(0.16f));
                else if (hot) R.rect(f, 15, fg(0.08f));
            });
            b.add(L.label(name, on ? Semibold : Medium, 12.5f, on ? kInk : fg(0.75f)));
            seg.add(b);
        }
        tb.add(seg);
    }
    tb.add(L.spacer());
    ui::Node& right = L.box().row().w(190).justify(YGJustifyFlexEnd);
    if (searching_ || !query_.empty()) {
        ui::Node& sf = L.box().row().size(190, 36).pad(10, 0).gap(6).align(YGAlignCenter).hit("search");
        bool active = searching_;
        sf.onPaint([this, &R, active](const Rect& f) {
            capsule(R, f);
            if (active) R.rectBorder(f.inset(-1.5f), 19.5f, Color::black(0), 2.f, Color{kAccent.r, kAccent.g, kAccent.b, 0.7f});
            symbol({f.x + 10, f.cy() - 6.5f, 13, 13}, "magnifyingglass", fg(0.6f), 103);
        });
        sf.add(L.box().w(16));
        ui::Node& q = L.label(query_.empty() ? tr("Search") : query_, Regular, 13, query_.empty() ? fg(0.35f) : kInk).grow().shrink(1);
        if (active)
            q.onPaintAfter([this, &R](const Rect& f) {
                float xc = f.x + (query_.empty() ? 0 : ts().measure(Regular, 13, query_));
                if (std::fmod(now() - caretT0_, 1.f) < 0.55f) R.rect({xc, f.cy() - 8, 1.5f, 16}, 0, kInk);
            });
        sf.add(q);
        right.add(sf);
    } else {
        bool hot = hover() == "search";
        ui::Node& search = L.box().size(36, 36).center().hit("search");
        search.onPaint([this, &R, hot](const Rect& f) {
            capsule(R, f, hot);
            symbol(f.inset(10.5f), "magnifyingglass", fg(0.92f), 103);
        });
        right.add(search);
    }
    tb.add(right);
    overlay.add(tb);

    // the column titles (click: sort by it; again: the other way)
    {
        ui::Node& head = L.box().h(headH).wPct(100);
        auto cols = columnsFor(tab_);
        auto geo = columnGeometry(W.w);
        Col sc = sortCol_[tab_];
        bool desc = sortDesc_[tab_];
        for (size_t c = 0; c < cols.size(); c++) {
            bool on = cols[c].id == sc;
            ui::Node& h = L.box().absolute(geo[c].first, 0).size(geo[c].second, headH).row().align(YGAlignCenter).gap(4)
                              .hit("sort:" + std::to_string(c));
            if (cols[c].align == 2) h.justify(YGJustifyFlexEnd);
            if (cols[c].id == CName) h.padEdge(YGEdgeLeft, 22);
            h.add(L.label(tr(cols[c].title), on ? Semibold : Medium, 11.5f, on ? kInk : kInk2).shrink(1));
            if (on) {
                ui::Node& ch = L.box().size(9, 9);
                ch.onPaint([this, desc](const Rect& f) { symbol(f, desc ? "chevron.down" : "chevron.up", kInk2, desc ? 102 : 104); });
                h.add(ch);
            }
            head.add(h);
        }
        overlay.add(head);
    }
    stack.add(overlay);
    root.add(stack);
    buildPanel(root);

    if (infoPid_ >= 0) buildInfo(root);
    if (menu_.open) buildMenu(root);
    if (alert_.open) buildAlert(root);
}

std::vector<std::string> ActivityMonitor::wrap(const std::string& s, Font f, float size, float maxW) {
    std::vector<std::string> lines;
    std::string cur;
    size_t q = 0;
    while (q <= s.size()) {
        size_t sp = s.find(' ', q);
        std::string word = s.substr(q, sp == std::string::npos ? std::string::npos : sp - q);
        // a word wider than a line (a long path, Thai, which has no spaces between words) goes in pieces,
        // cut between whole characters, a Thai vowel or tone mark staying with its letter
        auto prevCut = [&word](size_t cut) {
            while (cut > 0) {
                cut--;
                while (cut > 0 && ((unsigned char)word[cut] & 0xC0) == 0x80) cut--;
                size_t k = cut;
                if (!thaiMark(text::nextCodepoint(word, k))) break;
            }
            return cut;
        };
        while (ts().measure(f, size, word) > maxW && word.size() > 1) {
            size_t cut = prevCut(word.size());
            while (cut > 0 && ts().measure(f, size, word.substr(0, cut)) > maxW) cut = prevCut(cut);
            if (cut == 0) {   // not even one letter fits: one anyway
                size_t k = 0;
                text::nextCodepoint(word, k);
                for (size_t j = k; k < word.size() && thaiMark(text::nextCodepoint(word, j)); j = k) k = j;
                cut = k;
            }
            if (cut >= word.size()) break;
            if (!cur.empty()) {
                lines.push_back(cur);
                cur.clear();
            }
            lines.push_back(word.substr(0, cut));
            word = word.substr(cut);
        }
        std::string trial = cur.empty() ? word : cur + " " + word;
        if (!cur.empty() && ts().measure(f, size, trial) > maxW) {
            lines.push_back(cur);
            cur = word;
        } else cur = trial;
        if (sp == std::string::npos) break;
        q = sp + 1;
    }
    if (!cur.empty() || lines.empty()) lines.push_back(cur);
    return lines;
}

// Inspect: everything about one process, kept up to date while it is open.
void ActivityMonitor::buildInfo(ui::Node& root) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    ui::Node& dim = L.box().absolute(0, 0).size(W.w, W.h).center().hit("dismiss-info");
    dim.onPaint([&R](const Rect& f) { R.rect(f, kWinR, Color::black(0.25f)); });
    const float cardW = 440;
    ui::Node& card = L.box().column().w(cardW).pad(20, 18).gap(4).hit("info:card");
    card.onPaint([&R](const Rect& f) { popoverGlass(R, f, 22); });
    const am::Proc* p = mon_.find(infoPid_);
    am::Proc copy;
    if (p) copy = *p;
    {
        ui::Node& head = L.box().row().h(40).gap(12).align(YGAlignCenter).margin(YGEdgeBottom, 6);
        ui::Node& ic = L.box().size(36, 36);
        ic.onPaint([this, copy](const Rect& f) {
            if (copy.app >= 0 || copy.kernel) drawProcIcon(copy, f);
            else symbol(f.inset(4), "gearshape", fg(0.6f), 106);
        });
        head.add(ic);
        ui::Node& t = L.box().column().shrink(1);
        t.add(L.label(p ? copy.name : trf("Process %1", infoPid_), Bold, 15, kInk));
        t.add(L.label(p ? trf("Process ID %1", copy.pid) : tr("This process has ended."), Regular, 11.5f, kInk2));
        head.add(t);
        card.add(head);
    }
    if (p) {
        const float keyW = 118;
        auto line = [&](const std::string& k, const std::string& v) {
            auto vs = wrap(v.empty() ? "—" : v, Regular, 12, cardW - 40 - keyW - 10);
            for (size_t i = 0; i < vs.size() && i < 6; i++) {
                ui::Node& row = L.box().row().h(17).align(YGAlignCenter).gap(10);
                row.add(L.label(i ? "" : k, Regular, 12, kInk2, 2).w(keyW));
                row.add(L.label(vs[i], Regular, 12, kInk).grow().shrink(1));
                card.add(row);
            }
        };
        std::string parent = "—";
        if (const am::Proc* pp = mon_.find(copy.ppid); pp && copy.ppid != copy.pid) parent = pp->name + " (" + std::to_string(pp->pid) + ")";
        long hz = sysconf(_SC_CLK_TCK);
        std::string started = "—";
        if (!copy.kernel) {
            time_t t = (time_t)(bootTime() + (long long)(copy.start / (unsigned long long)std::max(1L, hz)));
            std::tm tm{};
            localtime_r(&t, &tm);
            started = i18n::strftime(tr("%b %e, %Y at %H:%M:%S"), tm);
        }
        line(tr("Parent Process:"), parent);
        line(tr("User:"), copy.user + " (" + std::to_string(copy.uid) + ")");
        line(tr("State:"), stateName(copy.state));
        line(tr("Started:"), started);
        card.add(L.box().h(6));
        line("% CPU:", am::percent(copy.cpu));
        line(tr("CPU Time:"), am::cpuTime(copy.ticks, hz));
        line(tr("Threads:"), std::to_string(copy.threads));
        if (!copy.kernel) {
            line(tr("Memory:"), am::bytes(copy.rss));
            line(tr("Private Memory:"), am::bytes(copy.anon));
            line(tr("Swap:"), am::bytes(copy.swap));
            card.add(L.box().h(6));
            line(tr("Executable:"), copy.exe.empty() ? tr("(not readable: another user's)") : copy.exe);
            line(tr("Command:"), copy.cmdline);
        }
    }
    ui::Node& btns = L.box().row().gap(8).justify(YGJustifyFlexEnd).margin(YGEdgeTop, 14);
    auto button = [&](const std::string& label, const std::string& hid, bool def, bool en) {
        bool hot = hover() == hid && en;
        ui::Node& b = L.box().h(26).pad(16, 0).center().hit(en ? hid : "");
        b.onPaint([&R, def, hot, en](const Rect& f) {
            R.rect(f, 8, !en ? fg(0.06f) : def ? (hot ? Color::rgb(30, 120, 255) : kAccent) : fg(hot ? 0.22f : 0.14f));
        });
        b.add(L.label(label, Medium, 13, !en ? fg(0.35f) : def ? Color::white() : kInk));
        btns.add(b);
    };
    button(tr("Quit Process…"), "info:quit", false, p && !p->kernel && p->pid != 1);
    button(tr("Close"), "info:close", true, true);
    card.add(btns);
    dim.add(card);
    root.add(dim);
}

void ActivityMonitor::buildMenu(ui::Node& root) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    root.add(L.box().absolute(0, 0).size(W.w, W.h).hit("dismiss"));
    const float itemH = 22, sepH = 11;
    float w = 0, h = 12;
    for (auto& c : menu_.items) {
        if (!c.sep) w = std::max(w, ts().measure(Regular, 13, c.label));
        h += c.sep ? sepH : itemH;
    }
    w = std::max(w + 52, 180.f);
    float x = std::clamp(menu_.x - W.x, 8.f, W.w - w - 8);
    float y = menu_.y - W.y;
    if (y + h > W.h - 8) y = std::max(8.f, y - h);
    ui::Node& menu = L.box().absolute(x, y).size(w, h).column().pad(6);
    menu.onPaint([&R](const Rect& f) { popoverGlass(R, f, kMenuR); });
    for (size_t i = 0; i < menu_.items.size(); i++) {
        const CItem& c = menu_.items[i];
        if (c.sep) {
            ui::Node& s = L.box().h(sepH);
            s.onPaint([&R](const Rect& f) { R.rect({f.x + 10, f.cy(), f.w - 20, 1}, 0, fg(0.12f)); });
            menu.add(s);
            continue;
        }
        std::string hid = c.disabled ? "" : "cm:" + std::to_string(i);
        bool hot = !hid.empty() && hover() == hid, checked = c.checked;
        ui::Node& it = L.box().row().h(itemH).align(YGAlignCenter).hit(hid.empty() ? "dismiss" : hid);
        it.onPaint([this, &R, hot, checked](const Rect& f) {
            if (hot) R.rect(f, kMenuHiR, kMenuAccent);
            if (checked) symbol({f.x + 7, f.cy() - 5.5f, 12, 11}, "checkmark", hot ? Color::white() : kInk, 0);
        });
        it.add(L.box().w(24));
        it.add(L.label(c.label, Regular, 13, c.disabled ? fg(0.3f) : hot ? Color::white() : kInk));
        menu.add(it);
    }
    root.add(menu);
}

void ActivityMonitor::buildAlert(ui::Node& root) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    ui::Node& dim = L.box().absolute(0, 0).size(W.w, W.h).center().hit("dismiss-alert");
    dim.onPaint([&R](const Rect& f) { R.rect(f, kWinR, Color::black(0.25f)); });
    ui::Node& card = L.box().column().w(360).pad(20, 18).gap(6);
    card.onPaint([&R](const Rect& f) { popoverGlass(R, f, 22); });
    for (auto& l : wrap(alert_.title, Bold, 13.5f, 320)) card.add(L.label(l, Bold, 13.5f, kInk).h(18));
    card.add(L.box().h(2));
    if (!alert_.msg.empty())
        for (auto& l : wrap(alert_.msg, Regular, 12, 320)) card.add(L.label(l, Regular, 12, fg(0.75f)).h(16));
    ui::Node& btns = L.box().row().gap(8).justify(YGJustifyFlexEnd).margin(YGEdgeTop, 12);
    for (size_t i = 0; i < alert_.buttons.size(); i++) {
        std::string hid = "alert:" + std::to_string(i);
        bool def = i + 1 == alert_.buttons.size(), hot = hover() == hid;
        ui::Node& b = L.box().h(26).pad(14, 0).center().hit(hid);
        b.onPaint([&R, def, hot](const Rect& f) {
            R.rect(f, 8, def ? (hot ? Color::rgb(30, 120, 255) : kAccent) : fg(hot ? 0.22f : 0.14f));
        });
        b.add(L.label(alert_.buttons[i].first, Medium, 13, def ? Color::white() : kInk));
        btns.add(b);
    }
    card.add(btns);
    dim.add(card);
    root.add(dim);
}

} // namespace

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    ActivityMonitor app;
    return app.run(argc, argv);
}
