// Spotlight, macOS 26 Tahoe style: a Liquid Glass search capsule floating in
// the upper middle of the screen, four round mode buttons (Applications,
// Files, Actions, Clipboard) and a results panel below it.
//
// The pieces are one liquid shape. Renderer::glassBlobs draws the smooth
// union of the capsule, the drops and the panel, and every position and size
// comes from an underdamped spring. So:
//   * on open, the drops bud off the capsule's right end one after another,
//     stretch a neck of glass and snap free;
//   * once you type, they slide back and are swallowed;
//   * the results panel drips out of the capsule's underside and tears away;
//   * everything wobbles a little as it settles, like water.
// SPHERE_ANIM_SLOW=10 plays it ten times slower.
#include "shell/appmenus.h"
#include "shell/shell.h"
#include "sphere/appindex.h"
#include "sphere/motion.h"
#include "sphere/sysinfo.h"

#include <xkbcommon/xkbcommon-keysyms.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <sys/wait.h>
#include <unistd.h>

namespace shell {

using namespace text;
using namespace sphere;
namespace fs = std::filesystem;
namespace mo = sphere::motion;
using gfx::GlassStyle;

namespace {
constexpr float kBarW = 620, kBarH = 54, kDrop = 54, kDropGap = 12, kRowH = 42, kHeadH = 28, kPanelGap = 14;
constexpr float kNeck = 26;   // how far the drops reach for each other (smooth-union width)
constexpr int kMaxRows = 9;

// names in English (N_), shown with tr(); a query matches the English and the translation
struct Mode { const char* name; const char* sym; };
constexpr Mode kModes[4] = {
    {N_("Applications"), "square.grid.2x2"}, {N_("Files"), "folder"}, {N_("Actions"), "bolt.fill"},
    {N_("Clipboard"), "list.clipboard"}};

// kw: more words that find the pane, English and Thai (matched as they are, never shown)
struct Pane { const char* name; const char* key; const char* sym; const char* kw; };
constexpr Pane kPanes[] = {
    {N_("Wi-Fi"), "wifi", "wifi", "wireless wlan internet ไวไฟ อินเทอร์เน็ต ไร้สาย"},
    {N_("Bluetooth"), "bluetooth", "mb:bluetooth", "บลูทูธ หูฟัง"},
    {N_("Network"), "network", "network", "ethernet vpn proxy internet เครือข่าย อินเทอร์เน็ต พร็อกซี"},
    {N_("Battery"), "battery", "battery.100percent", "power energy แบตเตอรี่ พลังงาน"},
    {N_("General"), "general", "gearshape.fill", "about language region date time ทั่วไป ภาษา วันที่ เวลา เกี่ยวกับ"},
    {N_("Accessibility"), "accessibility", "accessibility", "zoom contrast การช่วยการเข้าถึง"},
    {N_("Appearance"), "appearance", "circle.lefthalf.filled", "dark light theme accent ลักษณะ โหมดมืด ธีม สี"},
    {N_("Control Center"), "controlcenter", "switch.2", "menu bar ศูนย์ควบคุม แถบเมนู"},
    {N_("Desktop & Dock"), "dock", "dock.rectangle", "dock desktop เดสก์ท็อป ด็อก"},
    {N_("Displays"), "displays", "sun.max.fill", "monitor screen resolution brightness night จอ หน้าจอ ความละเอียด ความสว่าง"},
    {N_("Wallpaper"), "wallpaper", "camera.macro", "background desktop picture ภาพพื้นหลัง วอลเปเปอร์"},
    {N_("Notifications"), "notifications", "bell.badge.fill", "alerts banners การแจ้งเตือน"},
    {N_("Sound"), "sound", "speaker.wave.3.fill", "volume audio output input microphone เสียง ระดับเสียง ลำโพง ไมโครโฟน"},
    {N_("Focus"), "focus", "moon.fill", "do not disturb โฟกัส ห้ามรบกวน"},
    {N_("Lock Screen"), "lock", "lock.fill", "screen saver sleep password ล็อก หน้าจอ รหัสผ่าน"},
    {N_("Privacy & Security"), "privacy", "hand.raised.fill", "permissions camera location ความเป็นส่วนตัว ความปลอดภัย สิทธิ์"},
    {N_("Users & Groups"), "users", "person.2.fill", "account login ผู้ใช้ กลุ่ม บัญชี"},
    {N_("Keyboard"), "keyboard", "keyboard.fill", "shortcuts input sources layout แป้นพิมพ์ คีย์บอร์ด ทางลัด"},
    {N_("Mouse"), "mouse", "computermouse.fill", "pointer เมาส์ ตัวชี้"},
    {N_("Trackpad"), "trackpad", "rectangle.and.hand.point.up.left.fill", "gestures touchpad แทร็คแพด ทัชแพด"},
    {N_("Printers & Scanners"), "printers", "printer.fill", "print scan เครื่องพิมพ์ สแกนเนอร์ พิมพ์"},
};

struct Action { const char* name; const char* id; const char* sym; };
constexpr Action kActions[] = {
    {N_("Mission Control"), "mission-control", "rectangle.3.group"},
    {N_("Apps (Launchpad)"), "launchpad", "square.grid.3x3.fill"},
    {N_("Notification Center"), "notifications", "bell.badge.fill"},
    {N_("Control Center"), "control-center", "switch.2"},
    {N_("New Finder Window"), "finder", "folder"},
    {N_("New Terminal Window"), "terminal", "apple.terminal"},
    {N_("Take Screenshot"), "screenshot", "camera.viewfinder"},
};

std::string utf8(uint32_t cp) {
    std::string s;
    if (cp < 0x80) s += (char)cp;
    else if (cp < 0x800) { s += (char)(0xC0 | (cp >> 6)); s += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        s += (char)(0xE0 | (cp >> 12)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F));
    } else {
        s += (char)(0xF0 | (cp >> 18)); s += (char)(0x80 | ((cp >> 12) & 0x3F));
        s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F));
    }
    return s;
}

void popUtf8(std::string& s) {
    while (!s.empty()) {
        unsigned char c = (unsigned char)s.back();
        s.pop_back();
        if ((c & 0xC0) != 0x80) break;
    }
}

std::string lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// 0 name starts with q, 1 a word does, 2 contains it (3+ chars), -1 no match
int rankOf(const std::string& hay, const std::string& q) {
    std::string h = lower(hay);
    if (h.rfind(q, 0) == 0) return 0;
    for (size_t p = h.find(q); p != std::string::npos; p = h.find(q, p + 1))
        if (p == 0 || !isalnum((unsigned char)h[p - 1]) || (unsigned char)h[p - 1] >= 0x80) return 1;
    if (q.size() >= 3 && h.find(q) != std::string::npos) return 2;
    return -1;
}

// the better of the English name's rank and its translation's
int rankOfName(const char* en, const std::string& q) {
    int a = rankOf(en, q), b = rankOf(tr(en), q);
    return a < 0 ? b : b < 0 ? a : std::min(a, b);
}

// ---- calculator: + - * / % ^ and parentheses, recursive descent
struct Calc {
    const char* p;
    bool ok = true;
    void ws() { while (*p == ' ') p++; }
    double prim() {
        ws();
        if (*p == '(') { p++; double v = expr(); ws(); if (*p == ')') p++; else ok = false; return v; }
        if (*p == '-') { p++; return -prim(); }
        if (*p == '+') { p++; return prim(); }
        char* e;
        double v = strtod(p, &e);
        if (e == p) ok = false;
        p = e;
        return v;
    }
    double power() {
        double b = prim();
        ws();
        if (*p == '^') { p++; return std::pow(b, power()); }
        return b;
    }
    double term() {
        double v = power();
        for (;;) {
            ws();
            if (*p == '*' || *p == 'x') { p++; v *= power(); }
            else if (*p == '/') { p++; v /= power(); }
            else if (*p == '%') { p++; v = std::fmod(v, power()); }
            else return v;
        }
    }
    double expr() {
        double v = term();
        for (;;) {
            ws();
            if (*p == '+') { p++; v += term(); }
            else if (*p == '-') { p++; v -= term(); }
            else return v;
        }
    }
};

bool calculate(const std::string& q, std::string& out) {
    bool op = false, digit = false;
    for (char c : q) {
        if (isdigit((unsigned char)c)) digit = true;
        else if (strchr("+-*/%^x", c)) op = true;
        else if (!strchr(" .()", c)) return false;
    }
    if (!digit || !op) return false;
    Calc c{q.c_str()};
    double v = c.expr();
    c.ws();
    if (!c.ok || *c.p || !std::isfinite(v)) return false;
    char buf[64];
    snprintf(buf, sizeof buf, "%.10g", v);
    out = buf;
    return true;
}

} // namespace

// a detached child (reparented to init), like sphere::launch
void spawnDetached(const std::vector<std::string>& argv) {
    pid_t pid = fork();
    if (pid != 0) {
        if (pid > 0) waitpid(pid, nullptr, 0);
        return;
    }
    setsid();
    if (fork() != 0) _exit(0);
    std::vector<char*> a;
    for (auto& s : argv) a.push_back(const_cast<char*>(s.c_str()));
    a.push_back(nullptr);
    execvp(a[0], a.data());
    _exit(127);
}

namespace {
std::string tildePath(const std::string& p) {
    std::string home = sysinfo::homeDir();
    return p.rfind(home, 0) == 0 ? "~" + p.substr(home.size()) : p;
}

float lerp(float a, float b, float t) { return a + (b - a) * t; }
} // namespace

// ------------------------------------------------------------- open / close
void Shell::openSpotlight() {
    if (lpOpen_) closeLaunchpad();
    spOpen_ = true;
    spQuery_.clear();
    spSel_ = 0;
    spMode_ = -1;
    spScroll_ = 0;
    spCaretT0_ = now();
    menuOpen_ = -1;
    dockMenuFor_.clear();
    ccOpen_ = false;
    ncOpen_ = false;
    if (apps::changedOnDisk()) apps::rescan();
    (void)apps::all();
    if (spIndexed_ < 0 || now() - spIndexed_ > 60) indexFiles();
    updateOverlay();
    if (View& o = views_[POverlay]; o.surf) o.surf->setKeyboardInteractivity(1);
    redrawAll();
}

void Shell::closeSpotlight() {
    if (!spOpen_) return;
    spOpen_ = false;
    if (View& o = views_[POverlay]; o.surf && !lpOpen_) o.surf->setKeyboardInteractivity(0);
    redrawAll();
}

// The files Spotlight finds: names under the home folder, 5 levels deep at
// most, hidden folders skipped, capped in count and time so opening stays instant.
void Shell::indexFiles() {
    spFiles_.clear();
    spIndexed_ = now();
    std::error_code ec;
    auto t0 = std::chrono::steady_clock::now();
    fs::recursive_directory_iterator it(sysinfo::homeDir(), fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        std::string name = it->path().filename().string();
        if (name.empty() || name[0] == '.' || name == "snap" || name == "node_modules") {
            if (it->is_directory(ec)) it.disable_recursion_pending();
            continue;
        }
        if (it.depth() >= 4) it.disable_recursion_pending();
        spFiles_.push_back(it->path().string());
        if (spFiles_.size() >= 6000 || std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(120)) break;
    }
}

// ------------------------------------------------------------------ results
std::vector<Shell::SpResult> Shell::spotlightResults() const {
    std::vector<SpResult> out;
    std::string q = lower(spQuery_);
    while (!q.empty() && q.back() == ' ') q.pop_back();
    bool all = spMode_ < 0;
    if (q.empty() && all) return out;
    int perKind = all ? 5 : 60;

    if (spMode_ == 3) {   // the clipboard's text
        if (!spClip_.empty() && (q.empty() || lower(spClip_).find(q) != std::string::npos))
            out.push_back({SpResult::Clip, spClip_, tr("Clipboard"), "list.clipboard"});
        return out;
    }
    std::string val;
    if (all && calculate(spQuery_, val)) out.push_back({SpResult::Calc, "= " + val, tr("Calculator · Return to copy"), "plus.forwardslash.minus", val});

    if (all || spMode_ == 0) {
        const auto& apps = apps::all();
        std::vector<std::pair<int, int>> hits;
        bool thaiQ = std::any_of(q.begin(), q.end(), [](char c) { return (unsigned char)c >= 0x80; });
        for (int i = 0; i < (int)apps.size(); i++) {
            const auto& a = apps[i];
            int r = q.empty() ? 0 : rankOf(a.name, q);
            if (r < 0 && !q.empty() && !a.nameTh.empty()) r = rankOf(a.nameTh, q);
            // `search` (lower case): the English name first, then generic names, keywords, the Thai names
            if (r < 0 && !q.empty() && (rankOf(a.search, q) == 0 || (thaiQ && a.search.find(q) != std::string::npos))) r = 3;
            if (r >= 0) hits.push_back({r, i});
        }
        std::stable_sort(hits.begin(), hits.end(), [](auto& a, auto& b) { return a.first < b.first; });
        for (int k = 0; k < (int)hits.size() && k < perKind; k++) {
            SpResult r{SpResult::App, apps[hits[k].second].displayName(), tr("Application")};
            r.app = hits[k].second;
            out.push_back(r);
        }
    }
    if (all || spMode_ == 1) {
        std::vector<std::pair<int, const std::string*>> hits;
        if (!q.empty())
            for (const auto& p : spFiles_) {
                size_t sl = p.rfind('/');
                int r = rankOf(p.substr(sl + 1), q);
                if (r >= 0) hits.push_back({r, &p});
                if (hits.size() > 400) break;
            }
        std::stable_sort(hits.begin(), hits.end(), [](auto& a, auto& b) { return a.first < b.first; });
        for (int k = 0; k < (int)hits.size() && k < perKind; k++) {
            const std::string& p = *hits[k].second;
            std::error_code ec;
            bool dir = fs::is_directory(p, ec);
            out.push_back({dir ? SpResult::Folder : SpResult::File, p.substr(p.rfind('/') + 1),
                           tildePath(p.substr(0, p.rfind('/'))), dir ? "folder.fill" : "text.document", p});
        }
    }
    if (all || spMode_ == 2) {
        int n = 0;
        for (const auto& a : kActions)
            if ((q.empty() || rankOfName(a.name, q) >= 0) && n++ < perKind)
                out.push_back({SpResult::Action, tr(a.name), tr("Action"), a.sym, a.id});
        n = 0;
        for (const auto& p : kPanes)
            if ((q.empty() || rankOfName(p.name, q) >= 0 || (q.size() >= 2 && rankOf(p.kw, q) >= 0)) && n++ < perKind)
                out.push_back({SpResult::Setting, tr(p.name), tr("System Settings"), p.sym, p.key});
    }
    return out;
}

static const std::string& kindTitle(int k) {
    switch (k) {
    case Shell::SpResult::Calc: return tr("Calculator");
    case Shell::SpResult::App: return tr("Applications");
    case Shell::SpResult::File: case Shell::SpResult::Folder: return tr("Files");
    case Shell::SpResult::Action: return tr("Actions");
    case Shell::SpResult::Setting: return tr("System Settings");
    default: return tr("Clipboard");
    }
}
static int kindGroup(int k) { return k == Shell::SpResult::Folder ? Shell::SpResult::File : k; }

void Shell::spotlightOpen(const SpResult& r) {
    closeSpotlight();
    switch (r.kind) {
    case SpResult::App:
        if (r.app >= 0 && r.app < (int)apps::all().size()) launchApp(apps::all()[r.app]);
        break;
    case SpResult::Folder: startApp("files", r.arg); break;
    case SpResult::File: spawnDetached({"gio", "open", r.arg}); break;
    case SpResult::Setting: startApp("settings", r.arg); break;
    case SpResult::Calc:
        spawnDetached({"wl-copy", "--", r.arg});
        notify(tr("Copied"), r.arg, 0, "");
        break;
    case SpResult::Action:
        if (r.arg == "mission-control") openMissionControl();
        else if (r.arg == "launchpad") openLaunchpad();
        else if (r.arg == "notifications") ncOpen_ = true;
        else if (r.arg == "control-center") ccOpen_ = true;
        else if (r.arg == "finder") startApp("files", "");
        else if (r.arg == "terminal") startApp("terminal", "");
        else if (r.arg == "screenshot") {
            // sphere-compositor: its screenshot bar (screen / window / portion); elsewhere the whole screen
            if (compositorCtl("screenshot")) break;
            std::error_code ec;
            auto dir = fs::read_symlink("/proc/self/exe", ec).parent_path();
            spawnDetached({(dir / "sphere-screenshot").string()});
        }
        break;
    default: break;
    }
    redrawAll();
}

void Shell::spotlightMode(int m) {
    spMode_ = spMode_ == m ? -1 : m;
    spSel_ = 0;
    spScroll_ = 0;
    if (spMode_ == 3) {   // what is on the clipboard now (wl-clipboard), first line
        spClip_ = sysinfo::runCommand(sysinfo::homeDir(), "timeout 0.4 wl-paste -n -t text 2>/dev/null", 1);
        if (size_t nl = spClip_.find('\n'); nl != std::string::npos) spClip_ = spClip_.substr(0, nl) + " …";
        if (spClip_.size() > 200) spClip_ = spClip_.substr(0, 200) + "…";
    }
}

// ------------------------------------------------------------------- input
void Shell::spotlightClick(const std::string& h) {
    spCaretT0_ = now();
    if (h == "sp:bg") closeSpotlight();
    else if (h.rfind("sp:mode:", 0) == 0) spotlightMode(std::stoi(h.substr(8)));
    else if (h.rfind("sp:row:", 0) == 0) {
        auto res = spotlightResults();
        int i = std::stoi(h.substr(7));
        if (i >= 0 && i < (int)res.size()) spotlightOpen(res[i]);
    }
    redrawAll();
}

void Shell::spotlightScroll(float dy) { spScroll_ = std::clamp(spScroll_ + dy * 2.5f, 0.f, spMaxScroll_); }

void Shell::spotlightKey(const platform::InputEvent& e) {
    spCaretT0_ = now();
    auto keepVisible = [this] {
        float top = spRowTop_.count(spSel_) ? spRowTop_[spSel_] : 0;
        if (top < spScroll_) spScroll_ = top;
        else if (top + kRowH > spScroll_ + spClipH_) spScroll_ = top + kRowH - spClipH_;
        spScroll_ = std::clamp(spScroll_, 0.f, spMaxScroll_);
    };
    if ((e.super || e.ctrl) && e.keysym >= XKB_KEY_1 && e.keysym <= XKB_KEY_4) {   // ⌘1..⌘4: the modes
        spotlightMode((int)(e.keysym - XKB_KEY_1));
        redrawAll();
        return;
    }
    switch (e.keysym) {
    case XKB_KEY_Escape:
        if (!spQuery_.empty()) spQuery_.clear();
        else if (spMode_ >= 0) spMode_ = -1;
        else closeSpotlight();
        spSel_ = 0;
        spScroll_ = 0;
        break;
    case XKB_KEY_BackSpace:
        if (spQuery_.empty()) spMode_ = -1;
        else if (e.ctrl || e.alt) spQuery_.clear();
        else popUtf8(spQuery_);
        spSel_ = 0;
        spScroll_ = 0;
        break;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter: {
        auto res = spotlightResults();
        if (spSel_ >= 0 && spSel_ < (int)res.size()) spotlightOpen(res[spSel_]);
        return;
    }
    case XKB_KEY_Up:
    case XKB_KEY_Down: {
        int n = (int)spotlightResults().size();
        if (n) spSel_ = std::clamp(spSel_ + (e.keysym == XKB_KEY_Up ? -1 : 1), 0, n - 1);
        keepVisible();
        break;
    }
    case XKB_KEY_Tab:
    case XKB_KEY_ISO_Left_Tab:   // cycle the modes
        spotlightMode(((spMode_ + 2 + (e.shift || e.keysym == XKB_KEY_ISO_Left_Tab ? -1 : 1)) % 5 + 5) % 5 - 1);
        break;
    default:
        if (e.utf32 >= 0x20 && e.utf32 != 0x7F && !e.ctrl && !e.super) {
            spQuery_ += utf8(e.utf32);
            spSel_ = 0;
            spScroll_ = 0;
        }
        break;
    }
    redrawAll();
}

// ------------------------------------------------------------------ drawing
void Shell::drawSpotlight() {
    float dt = frameDt_;
    bool open = spOpen_;
    auto res = open ? spotlightResults() : std::vector<SpResult>{};
    bool panel = open && (!spQuery_.empty() || spMode_ >= 0);
    // while the panel drains away it keeps showing what it showed
    if (panel) spShown_ = res;
    const auto& rows = panel ? res : spShown_;
    bool drops = open && spQuery_.empty();

    // ---- tweens (wall clock, motion.h): easeInOut on the way in, easeIn on the way out
    (void)dt;
    spAppear_.go(open ? 1.f : 0.f, 0.22f, mo::kFast);
    for (int i = 0; i < 4; i++) {
        // out: one after another while the capsule lands; back in: the outermost first
        float delay = drops ? (spAppear_.to > 0 && spAppear_.running() ? 0.07f : 0.f) + i * 0.035f
                            : (3 - i) * 0.025f;
        spDrop_[i].go(drops ? 1.f : 0.f, mo::kMove, mo::kFast + 0.04f, delay);
        bool hot = hover_ == "sp:mode:" + std::to_string(i) || spMode_ == i;
        spDropHot_[i].go(hot ? 1.f : 0.f, mo::kFast, mo::kFast);
    }
    // rows and section headers: the panel follows its content
    float contentH = 0;
    spRowTop_.clear();
    {
        int lastGroup = -1;
        for (size_t i = 0; i < rows.size(); i++) {
            int g = kindGroup(rows[i].kind);
            if (g != lastGroup) { contentH += kHeadH; lastGroup = g; }
            spRowTop_[(int)i] = contentH;
            contentH += kRowH;
        }
        if (res.empty() && panel) contentH = kHeadH + kRowH;
    }
    // at most kMaxRows rows, and clear of the Dock
    float room = (dockRect_.w > 0 ? dockRect_.y : H_) - (std::round(H_ * 0.2f) + kBarH + kPanelGap) - 24;
    float panelTarget = panel ? std::min({contentH, kMaxRows * kRowH + 2 * kHeadH, std::max(room - 16, 2 * kRowH)}) + 16 : 0;
    spPanelH_.go(panelTarget, mo::kMove, mo::kQuick);
    spPanelGap_.go(panel ? kPanelGap : -kBarH * 0.6f, mo::kMove, mo::kQuick);

    bool moving = spAppear_.running() || spPanelH_.running() || spPanelGap_.running();
    for (int i = 0; i < 4; i++) moving = moving || spDrop_[i].running() || spDropHot_[i].running();
    // a drop waiting out its delay is not "running" yet
    for (int i = 0; i < 4; i++) moving = moving || spDrop_[i].value() != spDrop_[i].to;
    if (moving) animating_ = true;
    if (!open && spAppear_.value() < 0.01f && !moving) {
        spAppear_.snap(0);
        for (auto& d : spDrop_) d.snap(0);
        spPanelH_.snap(0);
        spPanelGap_.snap(-kBarH * 0.6f);
        return;
    }

    // ---- geometry: the group (capsule + drops out) is centred
    float out = 0;
    for (int i = 0; i < 4; i++) out += std::clamp(spDrop_[i].value(), 0.f, 1.f) * (kDrop + kDropGap);
    float groupW = kBarW + out;
    float a = spAppear_.value(), alpha = std::clamp(a * 1.6f, 0.f, 1.f);
    float scale = 0.9f + 0.1f * a;
    float cx = W_ / 2, cy = std::round(H_ * 0.2f) + kBarH / 2;
    auto S = [&](Rect r) {   // scale about the bar's centre
        return Rect{cx + (r.x - cx) * scale, cy + (r.y - cy) * scale, r.w * scale, r.h * scale};
    };
    Rect bar{cx - groupW / 2, cy - kBarH / 2, kBarW, kBarH};
    std::vector<gfx::Renderer::Blob> blobs;
    blobs.push_back({S(bar), kBarH / 2 * scale});
    Rect dropR[4];
    for (int i = 0; i < 4; i++) {
        float o = spDrop_[i].value();
        float d = kDrop * (0.45f + 0.55f * std::clamp(o, 0.f, 1.f)) * (1 + 0.07f * spDropHot_[i].value());
        float x0 = bar.right() - kDrop * 0.9f, x1 = bar.right() + kDropGap + i * (kDrop + kDropGap) + kDrop / 2;
        float x = lerp(x0, x1, o);
        // a drop being pulled out is stretched along its path, then rounds up
        float stretch = 1 + 0.22f * std::clamp(std::fabs(spDrop_[i].velocity()) / 7.f, 0.f, 1.f);
        Rect r{x - d * stretch / 2, cy - d / stretch / 2, d * stretch, d / stretch};
        dropR[i] = S(r);
        if (o > 0.02f) blobs.push_back({dropR[i], std::min(dropR[i].w, dropR[i].h) / 2});
    }
    float ph = std::max(0.f, spPanelH_.value());
    Rect P{bar.x, bar.bottom() + spPanelGap_.value(), kBarW, ph};
    // narrower while it drips out, full width once it has torn free
    float grow = std::clamp(ph / std::max(panelTarget, 1.f), 0.f, 1.f);
    float pw = kBarW * (0.55f + 0.45f * std::min(1.f, grow * 1.4f));
    P.x = bar.x + (kBarW - pw) / 2;
    P.w = pw;
    P = S(P);
    if (ph > 4) blobs.push_back({P, std::min(26.f * scale, P.h / 2)});

    // ---- material
    R().setOpacity(alpha);
    for (auto& b : blobs) R().shadow(b.r.offset(0, 10), b.radius, 26, Color::black(isDark() ? 0.30f : 0.16f));
    GlassStyle g = liquidGlass();
    g.frost = 0.85f;
    g.refract = 0.7f;
    g.chroma = 0.7f;
    if (isDark()) {
        g.tint = Color{0.09f, 0.09f, 0.1f, 1};
        g.tintAmount = 0.5f;
        g.seeAmount = 0.48f;
    } else {
        g.tint = Color::white();
        g.tintAmount = 0.55f;
        g.seeAmount = 0.55f;
    }
    R().glassBlobs(blobs, kNeck * scale, g);

    auto& hits = cur_->hits;
    hits.push_back({"sp:bg", {0, 0, W_, H_}});

    // ---- the capsule: magnifier, mode token, query / placeholder, caret
    Rect B = S(bar);
    hits.push_back({"sp:bar", B});
    float x = B.x + 20 * scale;
    symbol({x, B.cy() - 10, 20, 20}, "magnifyingglass", fg(0.62f), 103);
    x += 34;
    if (spMode_ >= 0) {   // the chosen mode, as a token
        const std::string& nm = tr(kModes[spMode_].name);
        float tw = ts_.measure(Semibold, 13, nm) + 34;
        Rect tok{x, B.cy() - 14, tw, 28};
        R().rect(tok, 14, kMenuAccent.alpha(0.9f));
        symbol({tok.x + 9, tok.cy() - 7, 14, 14}, kModes[spMode_].sym, Color::white(), 0);
        ts_.drawIn(R(), Semibold, 13, {tok.x + 27, tok.y, tw - 30, tok.h}, nm, Color::white(), 0);
        x += tw + 8;
    }
    float tx = x;
    if (spQuery_.empty()) {
        const std::string& ph0 = spMode_ < 0 ? tr("Spotlight Search") : spMode_ == 3 ? tr("Search Clipboard") : tr("Search");
        ts_.drawIn(R(), Regular, 21, {x, B.y, B.right() - x - 16, B.h}, ph0, fg(0.4f), 0);
    } else {
        std::string shown = ts_.ellipsize(Regular, 21, spQuery_, B.right() - x - 20);
        ts_.drawIn(R(), Regular, 21, {x, B.y, B.right() - x - 16, B.h}, shown, kInk, 0);
        tx += ts_.measure(Regular, 21, shown);
    }
    if (open && spCaretOn_) R().rect({tx + 1, B.cy() - 12, 2, 24}, 1, kAccent);

    // ---- the drops: a symbol each, fading in as they come free
    for (int i = 0; i < 4; i++) {
        float o = std::clamp(spDrop_[i].value(), 0.f, 1.f);
        if (o < 0.05f) continue;
        Rect d = dropR[i];
        bool on = spMode_ == i;
        if (on) R().rect(d.inset(4), (d.h - 8) / 2, kMenuAccent.alpha(0.9f * o));
        else if (spDropHot_[i].value() > 0.02f) R().rect(d.inset(4), (d.h - 8) / 2, fg(0.10f * spDropHot_[i].value()));
        float s = 20 * scale;
        Color c = on ? Color::white() : fg(0.85f);
        c.a *= std::clamp((o - 0.6f) / 0.3f, 0.f, 1.f);   // once it is out of the capsule
        symbol({d.cx() - s / 2, d.cy() - s / 2, s, s}, kModes[i].sym, c, 0);
        if (o > 0.8f) hits.push_back({"sp:mode:" + std::to_string(i), d});
    }

    // ---- results
    if (ph > 30 && P.h > 30) {
        float k = std::clamp((grow - 0.55f) / 0.45f, 0.f, 1.f);   // contents once it is nearly full size
        R().setOpacity(alpha * k);
        Rect clip{P.x, P.y + 8, P.w, P.h - 16};
        spClipH_ = clip.h;
        spMaxScroll_ = std::max(0.f, contentH - clip.h);
        spScroll_ = std::clamp(spScroll_, 0.f, spMaxScroll_);
        R().pushClip(clip);
        if (rows.empty() && panel) {
            const std::string& msg = spMode_ == 3 ? tr("The clipboard is empty") : tr("No Results");
            ts_.drawIn(R(), Medium, 14, {clip.x, clip.y + kHeadH, clip.w, kRowH}, msg, fg(0.45f), 1);
        }
        int lastGroup = -1;
        for (size_t i = 0; i < rows.size(); i++) {
            const SpResult& r = rows[i];
            float top = clip.y + spRowTop_[(int)i] - spScroll_;
            int gk = kindGroup(r.kind);
            if (gk != lastGroup) {
                lastGroup = gk;
                ts_.drawIn(R(), Semibold, 11.5f, {clip.x + 22, top - kHeadH + 6, 300, kHeadH - 6}, kindTitle(r.kind), fg(0.45f), 0);
            }
            if (top > clip.bottom() || top + kRowH < clip.y) continue;
            Rect row{clip.x + 8, top, clip.w - 16, kRowH};
            bool sel = (int)i == spSel_;
            if (sel) R().rect(row, 12, kMenuAccent);
            else if (hover_ == "sp:row:" + std::to_string(i)) R().rect(row, 12, fg(0.07f));
            if (panel) hits.push_back({"sp:row:" + std::to_string(i), row});
            Rect ic{row.x + 10, row.cy() - 14, 28, 28};
            if (r.kind == SpResult::App) {
                drawPadIcon(ic, apps::all()[r.app]);
            } else if (r.kind == SpResult::Folder || r.kind == SpResult::File) {
                gfx::Texture t = r.kind == SpResult::Folder ? themeIcon("folder default") : gfx::Texture{};
                if (t) R().image(ic.inset(-2), t.id, 0);
                else symbol(ic.inset(3), r.icon, r.kind == SpResult::Folder ? Color::rgb(100, 178, 255) : fg(0.75f), 105);
            } else {
                // settings, actions, calculator, clipboard: a symbol on a tile
                Color tile = r.kind == SpResult::Calc ? Color::rgb(255, 149, 0)
                           : r.kind == SpResult::Setting ? Color::rgb(142, 142, 147) : Color::rgb(10, 122, 255);
                R().rectGradient(ic, 7, Color{std::min(1.f, tile.r * 1.15f + 0.04f), std::min(1.f, tile.g * 1.15f + 0.04f),
                                              std::min(1.f, tile.b * 1.15f + 0.04f), 1}, tile);
                symbol(ic.inset(6), r.icon, Color::white(), 0);
            }
            Color t1 = sel ? Color::white() : kInk, t2 = sel ? Color::white(0.75f) : fg(0.5f);
            float subW = std::min(260.f, ts_.measure(Regular, 12.5f, r.sub));
            float nameW = row.w - 60 - subW - 26;
            ts_.drawIn(R(), r.kind == SpResult::Calc ? Semibold : Regular, r.kind == SpResult::Calc ? 17 : 14.5f,
                       {ic.right() + 12, row.y, nameW, row.h}, ts_.ellipsize(Regular, 14.5f, r.title, nameW), t1, 0);
            ts_.drawIn(R(), Regular, 12.5f, {row.right() - subW - 14, row.y, subW, row.h},
                       ts_.ellipsize(Regular, 12.5f, r.sub, 260), t2, 0);
        }
        R().popClip();
    }
    // blur in as it appears, out as it goes; the panel also blurs while it drips
    R().blurBlobs(blobs, kNeck * scale, (1 - a) * 0.9f);
    if (ph > 4 && a > 0.99f && spPanelH_.running()) {
        float drip = std::max(spPanelH_.to > 0 ? 1 - std::clamp(ph / std::max(spPanelH_.to, 1.f), 0.f, 1.f)
                                               : 1 - std::clamp(ph / std::max(spPanelH_.from, 1.f), 0.f, 1.f), 0.f);
        R().blurShape(P, std::min(26.f * scale, P.h / 2), drip * 0.7f);
    }
    R().setOpacity(1);
}

} // namespace shell
