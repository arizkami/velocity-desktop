// sphere-terminal: a real terminal. Tabs in the title bar (shells and coding agents from the ⌄
// menu), each a program on a PTY drawn by our own VT emulator (vt.h) on a card, FUXX Terminal's
// look: selection and copy / paste, scrollback, mouse reporting, cursor shapes, the bell.
#include "pty.h"
#include "sphere/app.h"
#include "sphere/sysinfo.h"
#include "vt.h"

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <algorithm>
#include <clocale>
#include <cstring>
#include <cmath>
#include <csignal>
#include <memory>
#include <sys/wait.h>

using namespace sphere;
using namespace text;

namespace {

constexpr float kBar = 38;          // title bar with the tabs
constexpr float kTabH = 28, kTabMin = 80, kTabMax = 220, kTabR = 7;
constexpr float kTabsX = 84;        // after the traffic lights
constexpr float kInset = 4;         // the card inside the window
constexpr float kPad = 10;          // the text inside the card
constexpr float kFont = 13, kLine = 18;   // round(13 * 1.35)

// ------------------------------------------------------------------ colours (FUXX theme.rs)
struct Pal {
    Color win, card, text, text2, hair, hoverFill, attention, cursor, selection;
    term::Rgb fg, ansi[16];
};

Pal palette(bool dark) {
    Pal p;
    const Color accent = Color::rgb(10, 132, 255);
    auto hex = [](uint32_t v) { return term::Rgb{(uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v}; };
    if (dark) {
        p.win = Color::rgb(0x23, 0x23, 0x26);
        p.card = Color::rgb(0x14, 0x14, 0x16);
        p.text = Color::rgb(0xF5, 0xF5, 0xF7);
        p.text2 = Color::rgb(0x98, 0x98, 0x9F);
        p.hair = Color::white(0.09f);
        p.hoverFill = Color::white(0.12f);
        p.cursor = {accent.r + (1 - accent.r) * 0.3f, accent.g + (1 - accent.g) * 0.3f, 1, 1};
        p.selection = accent.alpha(0.38f);
        p.fg = hex(0xE5E5EA);
        const uint32_t a[16] = {0x3A3A3C, 0xFF6961, 0x30D158, 0xFFD60A, 0x409CFF, 0xBF5AF2, 0x64D2FF, 0xE5E5EA,
                                0x636366, 0xFF8A80, 0x5BE584, 0xFFE066, 0x70B5FF, 0xDA8FFF, 0x8FE3FF, 0xFFFFFF};
        for (int i = 0; i < 16; i++) p.ansi[i] = hex(a[i]);
    } else {
        p.win = Color::rgb(0xF2, 0xF2, 0xF5);
        p.card = Color::white();
        p.text = Color::rgb(0x1D, 0x1D, 0x1F);
        p.text2 = Color::rgb(0x63, 0x63, 0x66);
        p.hair = Color::black(0.10f);
        p.hoverFill = Color::black(0.09f);
        p.cursor = accent.mul(0.72f);
        p.selection = accent.alpha(0.26f);
        p.fg = hex(0x1D1D1F);
        const uint32_t a[16] = {0x1D1D1F, 0xC4302B, 0x1E7B34, 0x8A6100, 0x0060DF, 0x8E3BB8, 0x00739E, 0xD1D1D6,
                                0x636366, 0xE0453F, 0x248A3D, 0xA37200, 0x0071E3, 0xA550D4, 0x0086B3, 0xF2F2F7};
        for (int i = 0; i < 16; i++) p.ansi[i] = hex(a[i]);
    }
    p.attention = Color::rgb(0xFF, 0x9F, 0x0A);
    return p;
}

Color toColor(term::Rgb c, float a = 1) { return Color::rgb(c.r, c.g, c.b, a); }
term::Rgb toRgb(Color c) {
    return {(uint8_t)std::lround(c.r * 255), (uint8_t)std::lround(c.g * 255), (uint8_t)std::lround(c.b * 255)};
}

void appendUtf8(std::string& s, char32_t c) {
    if (c < 0x80) s += (char)c;
    else if (c < 0x800) { s += (char)(0xC0 | (c >> 6)); s += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { s += (char)(0xE0 | (c >> 12)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
    else { s += (char)(0xF0 | (c >> 18)); s += (char)(0x80 | ((c >> 12) & 0x3F)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
}

std::string baseName(const std::string& p) { return p.substr(p.rfind('/') + 1); }
std::string shellQuote(const std::string& s) {
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}

// ------------------------------------------------------------------ box drawing, drawn (seamless)
// per side: 0 none, 1 light, 2 heavy, 3 double
struct BoxW { uint8_t u, d, l, r; bool round = false; };
bool boxLines(char32_t c, BoxW& w) {
    switch (c) {
    case 0x2500: w = {0, 0, 1, 1}; return true;  case 0x2501: w = {0, 0, 2, 2}; return true;
    case 0x2502: w = {1, 1, 0, 0}; return true;  case 0x2503: w = {2, 2, 0, 0}; return true;
    case 0x250C: w = {0, 1, 0, 1}; return true;  case 0x250F: w = {0, 2, 0, 2}; return true;
    case 0x2510: w = {0, 1, 1, 0}; return true;  case 0x2513: w = {0, 2, 2, 0}; return true;
    case 0x2514: w = {1, 0, 0, 1}; return true;  case 0x2517: w = {2, 0, 0, 2}; return true;
    case 0x2518: w = {1, 0, 1, 0}; return true;  case 0x251B: w = {2, 0, 2, 0}; return true;
    case 0x251C: w = {1, 1, 0, 1}; return true;  case 0x2523: w = {2, 2, 0, 2}; return true;
    case 0x2524: w = {1, 1, 1, 0}; return true;  case 0x252B: w = {2, 2, 2, 0}; return true;
    case 0x252C: w = {0, 1, 1, 1}; return true;  case 0x2533: w = {0, 2, 2, 2}; return true;
    case 0x2534: w = {1, 0, 1, 1}; return true;  case 0x253B: w = {2, 0, 2, 2}; return true;
    case 0x253C: w = {1, 1, 1, 1}; return true;  case 0x254B: w = {2, 2, 2, 2}; return true;
    case 0x2550: w = {0, 0, 3, 3}; return true;  case 0x2551: w = {3, 3, 0, 0}; return true;
    case 0x2554: w = {0, 3, 0, 3}; return true;  case 0x2557: w = {0, 3, 3, 0}; return true;
    case 0x255A: w = {3, 0, 0, 3}; return true;  case 0x255D: w = {3, 0, 3, 0}; return true;
    case 0x2560: w = {3, 3, 0, 3}; return true;  case 0x2563: w = {3, 3, 3, 0}; return true;
    case 0x2566: w = {0, 3, 3, 3}; return true;  case 0x2569: w = {3, 0, 3, 3}; return true;
    case 0x256C: w = {3, 3, 3, 3}; return true;
    case 0x256D: w = {0, 1, 0, 1, true}; return true;  case 0x256E: w = {0, 1, 1, 0, true}; return true;
    case 0x256F: w = {1, 0, 1, 0, true}; return true;  case 0x2570: w = {1, 0, 0, 1, true}; return true;
    case 0x2574: w = {0, 0, 1, 0}; return true;  case 0x2575: w = {1, 0, 0, 0}; return true;
    case 0x2576: w = {0, 0, 0, 1}; return true;  case 0x2577: w = {0, 1, 0, 0}; return true;
    case 0x2578: w = {0, 0, 2, 0}; return true;  case 0x2579: w = {2, 0, 0, 0}; return true;
    case 0x257A: w = {0, 0, 0, 2}; return true;  case 0x257B: w = {0, 2, 0, 0}; return true;
    default: return false;
    }
}

// draws c in the cell if it is a line or block character; false = the font draws it
bool drawBoxChar(gfx::Renderer& R, char32_t c, const Rect& cell, Color col) {
    const float x = cell.x, y = cell.y, cw = cell.w, lh = cell.h;
    if (c >= 0x2580 && c <= 0x2595) {
        Rect b = cell;
        if (c == 0x2580) b = {x, y, cw, lh / 2};
        else if (c <= 0x2588) { float h = lh * (c - 0x2580) / 8.f; b = {x, y + lh - h, cw, h}; }
        else if (c <= 0x258F) b = {x, y, cw * (0x2590 - c) / 8.f, lh};
        else if (c == 0x2590) b = {x + cw / 2, y, cw / 2, lh};
        else if (c <= 0x2593) { R.rect(cell, 0, col.alpha(col.a * 0.25f * (c - 0x2590))); return true; }
        else if (c == 0x2594) b = {x, y, cw, lh / 8};
        else b = {x + cw * 7 / 8, y, cw / 8, lh};
        R.rect(b, 0, col);
        return true;
    }
    BoxW w;
    if (!boxLines(c, w)) return false;
    const float t1 = std::max(1.f, std::round(cw / 8)), t2 = t1 * 2;
    const float cx = x + std::floor(cw / 2), cy = y + std::floor(lh / 2);
    if (w.round) {
        // a quarter of a rounded rectangle's outline, cut to the cell
        float hx = w.r ? 1 : -1, vy = w.d ? 1 : -1;
        Rect big{hx > 0 ? cx - t1 / 2 : cx + t1 / 2 - 2 * cw, vy > 0 ? cy - t1 / 2 : cy + t1 / 2 - 2 * lh, 2 * cw, 2 * lh};
        R.pushClip(cell);
        R.rectBorder(big, std::min(cw, lh) * 0.55f, Color::black(0), t1, col);
        R.popClip();
        return true;
    }
    auto seg = [&](int dir, float off, float t, float extra) {   // dir 0 up 1 down 2 left 3 right
        // on whole pixels: thin lines stay sharp (no half-covered rows)
        const float vx = std::round(cx + off - t / 2), hy = std::round(cy + off - t / 2);
        switch (dir) {
        case 0: R.rect({vx, y, t, cy - y + extra}, 0, col); break;
        case 1: R.rect({vx, cy - extra, t, y + lh - cy + extra}, 0, col); break;
        case 2: R.rect({x, hy, cx - x + extra, t}, 0, col); break;
        case 3: R.rect({cx - extra, hy, x + cw - cx + extra, t}, 0, col); break;
        }
    };
    const uint8_t ws[4] = {w.u, w.d, w.l, w.r};
    float join = 0;   // how far segments reach past the centre: the thickest crossing one
    for (int i = 0; i < 4; i++) join = std::max(join, ws[i] == 2 ? t2 / 2 : ws[i] == 3 ? t1 * 1.5f : ws[i] ? t1 / 2 : 0.f);
    for (int i = 0; i < 4; i++) {
        if (!ws[i]) continue;
        if (ws[i] == 3) {
            seg(i, -t1, t1, join);
            seg(i, t1, t1, join);
        } else {
            seg(i, 0, ws[i] == 2 ? t2 : t1, join);
        }
    }
    return true;
}

// ------------------------------------------------------------------ agents (FUXX profiles.rs)
struct Agent { const char* name; const char* cmd; };
const Agent kAgents[] = {
    {"Claude Code", "claude"}, {"Codex", "codex"}, {"Antigravity", "agy"}, {"Cursor Agent", "cursor-agent"},
    {"Grok", "grok"}, {"Gemini CLI", "gemini"}, {"OpenCode", "opencode"}, {"Aider", "aider"},
    {"GitHub Copilot CLI", "copilot"}, {"Goose", "goose"}, {"Cline CLI", "cline"}, {"Kilo Code", "kilocode"},
    {"Amp", "amp"}, {"Factory Droid", "droid"}, {"Kiro CLI", "kiro-cli"}, {"Qwen Code", "qwen"},
    {"Augment CLI", "auggie"}, {"Crush", "crush"}, {"Pi Coding Agent", "pi"}, {"Mistral Vibe", "vibe"},
};

// Pty::spawn's reasons (pty.cpp has no catalogue: sphere-vt-test builds it without libsphere), in the user's language
std::string spawnError(const std::string& e) {
    static const std::string notFound = ": command not found";
    if (e == "nothing to run") return tr("There is nothing to run.");
    if (e.size() > notFound.size() && e.compare(e.size() - notFound.size(), notFound.size(), notFound) == 0)
        return trf("%1: command not found", e.substr(0, e.size() - notFound.size()));
    return e;
}

enum Act {
    ActNewTab = 1, ActNewWindow, ActCloseTab, ActCopy, ActPaste, ActSelectAll, ActClearScroll, ActNextTab,
    ActPrevTab, ActReset, ActShell = 100, ActAgent = 200,
};

// ------------------------------------------------------------------ a tab
struct Sel {
    bool on = false;
    int mode = 0;               // 0 characters, 1 words, 2 lines
    int64_t al = 0, bl = 0;     // anchor and end: absolute line, column
    int ac = 0, bc = 0;
};

struct Tab {
    std::unique_ptr<term::Terminal> vt;
    term::Pty pty;
    std::string label;          // what was started: "zsh", "Claude Code"
    std::string proc;           // the foreground program now
    bool bell = false, dead = false;
    int scroll = 0;             // lines back into the scrollback
    float scrollAcc = 0;
    int64_t lastTop = 0;
    Sel sel;
};

struct PopItem {
    std::string label, trailing;
    int act = 0;
    bool header = false, sep = false, disabled = false;
};

class TerminalApp : public App {
public:
    TerminalApp() : App(*findApp("terminal"), 720, 460) { setMinSize(360, 200); }

protected:
    bool toolbarWindow() const override { return false; }
    float titleBarH() const override { return kBar; }
    bool wantsCtrlKeys() const override { return true; }

    void started(const std::vector<std::string>& args) override;
    void build(ui::Node& root, bool focused) override;
    void tick() override;
    bool key(const platform::InputEvent& e) override;
    bool pointer(const platform::InputEvent& e) override;
    void click(const std::string& hit, bool dbl) override;
    std::vector<Menu> menus() override;
    void action(int id) override;
    void languageChanged() override {
        pop_.open = false;   // its items were made in the other language
        updateTitle();
    }

private:
    // tabs
    Tab* active() { return cur_ >= 0 && cur_ < (int)tabs_.size() ? tabs_[cur_].get() : nullptr; }
    bool newTab(const std::vector<std::string>& argv, const std::string& argv0, const std::string& label, std::string cwd = "");
    void newShellTab(const std::string& shell, const std::string& cwd = "");
    void newAgentTab(const Agent& a);
    void closeTab(int i);
    void select(int i);
    void readPty(Tab* t);
    std::string tabTitle(const Tab& t) const;
    std::string currentCwd();
    void updateTitle();

    // the grid
    struct CellPos { int64_t line; int col; };
    CellPos cellAt(float x, float y, bool clampIn = true) const;
    bool inCard(float x, float y) const;
    void send(const std::string& s);
    void toBottom(Tab* t) { t->scroll = 0; }
    void scrollBy(Tab* t, int lines);
    bool selected(const Tab& t, int64_t line, int col) const;
    void expandSel(Tab& t);
    std::string selectionText(const Tab& t) const;
    void copySelection();
    void paste();
    void drawGrid(const Rect& grid, bool focused);
    void openPopup(std::vector<PopItem> items, float x, float y, float w);
    void buildTabs(ui::Node& root, bool focused);
    void buildPopup(ui::Node& root);

    std::vector<std::unique_ptr<Tab>> tabs_;
    int cur_ = -1;
    std::string startCwd_;
    std::vector<std::string> shells_;
    std::vector<std::pair<const Agent*, std::string>> agents_;   // found on PATH: their full path
    int cols_ = 80, rows_ = 24;
    float cw_ = 8;
    Rect card_, grid_;
    Pal pal_ = palette(true);
    bool lastFocus_ = false;
    float blinkT0_ = 0;
    int blinkPhase_ = -1;
    float lastPoll_ = -10;

    // pointer
    bool selecting_ = false, reporting_ = false;
    int heldButton_ = -1;
    int clicks_ = 0;
    float lastClickT_ = -10;
    CellPos lastClickCell_{0, 0};
    float lastMX_ = 0, lastMY_ = 0;
    float chevX_ = 0;

    struct {
        bool open = false;
        float x = 0, y = 0, w = 220;
        std::vector<PopItem> items;
    } pop_;
};

// ================================================================== tabs

void TerminalApp::started(const std::vector<std::string>& args) {
    startCwd_ = sysinfo::homeDir();
    shells_ = term::installedShells();
    for (const Agent& a : kAgents)
        if (std::string p = term::findOnPath(a.cmd); !p.empty()) agents_.push_back({&a, p});
    size_t i = 0;
    if (!args.empty() && args[0] != "-e") {
        startCwd_ = args[0];
        i = 1;
    }
    if (i < args.size() && args[i] == "-e" && i + 1 < args.size()) {   // sphere-terminal [DIR] -e CMD...
        std::string cmd;
        for (size_t k = i + 1; k < args.size(); k++) cmd += (cmd.empty() ? "" : " ") + args[k];
        std::string sh = term::userShell();
        newTab({sh, "-l", "-c", cmd}, "", baseName(args[i + 1]), startCwd_);
    } else {
        newShellTab(term::userShell(), startCwd_);
    }
    if (tabs_.empty()) quit();
}

bool TerminalApp::newTab(const std::vector<std::string>& argv, const std::string& argv0, const std::string& label, std::string cwd) {
    if (cwd.empty()) cwd = currentCwd();
    auto t = std::make_unique<Tab>();
    t->vt = std::make_unique<term::Terminal>(cols_, rows_);
    t->label = label;
    std::string err;
    if (!t->pty.spawn(argv, argv0, cwd, cols_, rows_, &err)) {
        notify(tr("Terminal"), spawnError(err));
        return false;
    }
    Tab* tp = t.get();
    t->vt->reply = [tp](const std::string& s) { tp->pty.write(s); };
    t->vt->setClipboard = [this](const std::string& s) { copyText(s); };
    for (int k = 0; k < 16; k++) t->vt->palette[k] = pal_.ansi[k];
    t->vt->defaultFg = pal_.fg;
    t->vt->defaultBg = toRgb(pal_.card);
    t->vt->cursorColor = toRgb(pal_.cursor);
    watchFd(t->pty.fd(), [this, tp] { readPty(tp); });
    tabs_.push_back(std::move(t));
    select((int)tabs_.size() - 1);
    return true;
}

void TerminalApp::newShellTab(const std::string& shell, const std::string& cwd) {
    std::string name = baseName(shell);
    newTab({shell}, "-" + name, name, cwd);   // a login shell, as on macOS
}

void TerminalApp::newAgentTab(const Agent& a) {
    std::string path;
    for (auto& [ag, p] : agents_)
        if (ag == &a) path = p;
    if (path.empty()) return;
    // through the login shell: the agent gets the user's environment (PATH, keys...)
    newTab({term::userShell(), "-l", "-c", "exec " + shellQuote(path)}, "", a.name);
}

void TerminalApp::closeTab(int i) {
    if (i < 0 || i >= (int)tabs_.size()) return;
    Tab* t = tabs_[i].get();
    if (t->pty.fd() >= 0) unwatchFd(t->pty.fd());
    t->pty.hangup();
    tabs_.erase(tabs_.begin() + i);
    if (tabs_.empty()) {
        quit();
        return;
    }
    if (cur_ >= (int)tabs_.size()) cur_ = (int)tabs_.size() - 1;
    else if (i < cur_) cur_--;
    select(cur_);
}

void TerminalApp::select(int i) {
    if (i < 0 || i >= (int)tabs_.size()) return;
    cur_ = i;
    tabs_[i]->bell = false;
    blinkT0_ = now();
    updateTitle();
    redraw();
}

void TerminalApp::readPty(Tab* t) {
    char buf[65536];
    for (int i = 0; i < 32; i++) {   // up to 2 MB a wakeup, then the screen gets drawn
        ssize_t n = t->pty.read(buf, sizeof buf);
        if (n > 0) {
            t->vt->feed(buf, (size_t)n);
            continue;
        }
        if (n < 0 && !t->dead) {   // the program is gone (and everything it started)
            t->dead = true;
            unwatchFd(t->pty.fd());
        }
        break;
    }
    // reading back in the scrollback: what is shown stays put
    int64_t top = t->vt->screenTop();
    if (t->scroll > 0) t->scroll = (int)std::min<int64_t>(t->scroll + (top - t->lastTop), (int64_t)t->vt->historySize());
    t->lastTop = top;
    if (t->vt->takeBell() && t != active()) t->bell = true;
    if (t == active()) updateTitle();
    redraw();
}

std::string TerminalApp::tabTitle(const Tab& t) const {
    if (!t.vt->title().empty()) return t.vt->title();
    if (!t.proc.empty()) return t.proc;
    return t.label;
}

std::string TerminalApp::currentCwd() {
    if (Tab* t = active()) {
        if (std::string d = t->pty.foregroundCwd(); !d.empty()) return d;
        if (!t->vt->cwd().empty()) return t->vt->cwd();
    }
    return startCwd_;
}

void TerminalApp::updateTitle() {
    if (Tab* t = active()) setTitle(trf("%1 — Terminal", tabTitle(*t)));
}

void TerminalApp::tick() {
    // tabs whose program ended close (the window with its last one)
    for (int i = 0; i < (int)tabs_.size(); i++)
        if (tabs_[i]->dead) {
            closeTab(i);
            if (tabs_.empty()) return;
            i--;
        }
    while (waitpid(-1, nullptr, WNOHANG) > 0) {}   // reap what ended
    for (auto& t : tabs_)
        if (t->pty.pending()) t->pty.flush();
    if (now() - lastPoll_ > 0.5f) {   // what runs in each tab, for the titles
        lastPoll_ = now();
        bool changed = false;
        for (auto& t : tabs_) {
            std::string p = t->pty.foregroundName();
            if (p != t->proc) {
                t->proc = p;
                changed = true;
            }
        }
        if (changed) {
            updateTitle();
            redraw();
        }
    }
    Tab* t = active();
    if (t && focused() && t->vt->cursorBlinks() && t->vt->cursorVisible()) {
        int phase = (int)((now() - blinkT0_) / 0.53f);
        if (phase != blinkPhase_) {
            blinkPhase_ = phase;
            redraw();
        }
    }
    // selecting past the top or bottom: the view scrolls along
    if (selecting_ && t && !t->vt->altScreen()) {
        int dir = mouseY() < grid_.y ? 1 : mouseY() > grid_.bottom() ? -1 : 0;
        if (dir) {
            scrollBy(t, dir);
            CellPos p = cellAt(mouseX(), mouseY());
            t->sel.bl = p.line;
            t->sel.bc = p.col;
            expandSel(*t);
            animate();
        }
    }
}

// ================================================================== input

void TerminalApp::send(const std::string& s) {
    Tab* t = active();
    if (!t || s.empty()) return;
    t->pty.write(s);
    t->sel.on = false;
    toBottom(t);
    blinkT0_ = now();
}

void TerminalApp::scrollBy(Tab* t, int lines) {
    t->scroll = std::clamp(t->scroll + lines, 0, (int)t->vt->historySize());
    redraw();
}

bool TerminalApp::key(const platform::InputEvent& e) {
    Tab* t = active();
    if (!t) return false;
    if (pop_.open) {
        if (e.keysym == XKB_KEY_Escape) pop_.open = false;
        redraw();
        return true;
    }
    // shortcuts: ⌘ (Super) as on the Mac, or Ctrl+Shift as on Linux
    uint32_t k = e.latin && e.keysym > 0xff ? e.latin : e.keysym;
    if (k >= XKB_KEY_A && k <= XKB_KEY_Z) k += XKB_KEY_a - XKB_KEY_A;
    bool sc = e.super || (e.ctrl && e.shift);
    if (sc) {
        switch (k) {
        case XKB_KEY_t: action(ActNewTab); return true;
        case XKB_KEY_n: action(ActNewWindow); return true;
        case XKB_KEY_w: action(ActCloseTab); return true;
        case XKB_KEY_c: action(ActCopy); return true;
        case XKB_KEY_v: action(ActPaste); return true;
        case XKB_KEY_k: action(ActClearScroll); return true;
        case XKB_KEY_q: if (!e.super) { quit(); return true; } return false;
        case XKB_KEY_a: if (e.super) { action(ActSelectAll); return true; } break;
        case XKB_KEY_bracketright: case XKB_KEY_braceright: action(ActNextTab); return true;
        case XKB_KEY_bracketleft: case XKB_KEY_braceleft: action(ActPrevTab); return true;
        default: break;
        }
        if (e.super && k >= XKB_KEY_1 && k <= XKB_KEY_9) {
            select(k == XKB_KEY_9 ? (int)tabs_.size() - 1 : (int)(k - XKB_KEY_1));
            return true;
        }
        if (e.super) return false;   // ⌘Q, ⌘M, ⌘H... the app's
    }
    if (e.ctrl && (e.keysym == XKB_KEY_Tab || e.keysym == XKB_KEY_ISO_Left_Tab)) {
        action(e.shift ? ActPrevTab : ActNextTab);
        return true;
    }
    // the scrollback from the keyboard
    if (e.shift && !e.ctrl && !t->vt->altScreen()) {
        switch (e.keysym) {
        case XKB_KEY_Page_Up: scrollBy(t, rows_ - 1); return true;
        case XKB_KEY_Page_Down: scrollBy(t, -(rows_ - 1)); return true;
        case XKB_KEY_Home: scrollBy(t, (int)t->vt->historySize()); return true;
        case XKB_KEY_End: toBottom(t); redraw(); return true;
        default: break;
        }
    }
    uint32_t ks = e.keysym;
    if (e.ctrl && e.keysym > 0xff && e.latin && e.latin <= 0xff) ks = e.latin;   // Ctrl+C on a Thai layout
    std::string s = t->vt->encodeKey(ks, e.utf32, e.ctrl, e.alt, e.shift);
    if (s.empty()) return false;
    send(s);
    return true;
}

bool TerminalApp::inCard(float x, float y) const {
    if (!card_.contains(x, y)) return false;
    // the window's bottom corners stay resize handles
    const Rect W = window();
    bool l = x < W.x + 12, r = x >= W.right() - 12, b = y >= W.bottom() - 12;
    return !((l || r) && b);
}

TerminalApp::CellPos TerminalApp::cellAt(float x, float y, bool clampIn) const {
    const Tab* t = tabs_.empty() || cur_ < 0 ? nullptr : tabs_[cur_].get();
    int col = (int)std::floor((x - grid_.x) / cw_);
    int row = (int)std::floor((y - grid_.y) / kLine);
    if (clampIn) {
        col = std::clamp(col, 0, cols_ - 1);
        row = std::clamp(row, 0, rows_ - 1);
    }
    int64_t top = t ? t->vt->screenTop() - t->scroll : 0;
    return {top + row, col};
}

bool TerminalApp::pointer(const platform::InputEvent& e) {
    using platform::EventType;
    Tab* t = active();
    if (!t || pop_.open) return false;
    const bool in = inCard(e.x, e.y);
    const term::Terminal& vt = *t->vt;
    auto cell = [&] {
        int col = std::clamp((int)std::floor((e.x - grid_.x) / cw_), 0, cols_ - 1);
        int row = std::clamp((int)std::floor((e.y - grid_.y) / kLine), 0, rows_ - 1);
        return std::pair{col, row};
    };
    // the program asked for the mouse (Shift keeps it for selecting)
    const bool wantsMouse = vt.mouseMode() != term::MouseMode::Off && !e.shift;
    if (e.type == EventType::Scroll) {
        if (!in) return false;
        t->scrollAcc += e.scroll / 5.f;   // about 3 lines a wheel notch
        int lines = (int)t->scrollAcc;
        if (!lines) return true;
        t->scrollAcc -= lines;
        auto [col, row] = cell();
        if (wantsMouse) {
            for (int i = 0; i < std::abs(lines); i++)
                t->pty.write(vt.encodeMouse(lines < 0 ? 64 : 65, col, row, true, false, e.shift, e.alt, e.ctrl));
        } else if (vt.altScreen()) {   // less, man, vim without the mouse: arrow keys
            std::string k = vt.encodeKey(lines < 0 ? XKB_KEY_Up : XKB_KEY_Down, 0, false, false, false);
            for (int i = 0; i < std::abs(lines); i++) t->pty.write(k);
        } else {
            scrollBy(t, -lines);
        }
        return true;
    }
    if (e.type == EventType::Motion) {
        lastMX_ = e.x;
        lastMY_ = e.y;
        if (selecting_) {
            CellPos p = cellAt(e.x, e.y);
            if (!t->sel.on && (p.line != t->sel.al || p.col != t->sel.ac)) t->sel.on = true;
            t->sel.bl = p.line;
            t->sel.bc = p.col;
            expandSel(*t);
            return true;
        }
        if (reporting_ || (wantsMouse && in && vt.mouseMode() == term::MouseMode::Motion)) {
            auto [col, row] = cell();
            t->pty.write(vt.encodeMouse(reporting_ ? heldButton_ : -1, col, row, true, true, e.shift, e.alt, e.ctrl));
            return true;
        }
        if (in) setPointerCursor(wantsMouse ? "default" : "text");
        return false;   // the app keeps its hover
    }
    if (e.type != EventType::Button) return false;
    const int button = e.button == BTN_LEFT ? 0 : e.button == BTN_MIDDLE ? 1 : e.button == BTN_RIGHT ? 2 : -1;
    if (!e.pressed) {
        if (reporting_) {
            auto [col, row] = cell();
            t->pty.write(vt.encodeMouse(heldButton_, col, row, false, false, e.shift, e.alt, e.ctrl));
            reporting_ = false;
            heldButton_ = -1;
            return true;
        }
        if (selecting_) {
            selecting_ = false;
            return true;
        }
        return false;
    }
    if (!in || button < 0) return false;
    if (wantsMouse) {
        auto [col, row] = cell();
        t->pty.write(vt.encodeMouse(button, col, row, true, false, e.shift, e.alt, e.ctrl));
        if (vt.mouseMode() != term::MouseMode::Click) {
            reporting_ = true;
            heldButton_ = button;
        } else {
            reporting_ = true;   // the release still goes
            heldButton_ = button;
        }
        return true;
    }
    if (button == 1) {   // middle: paste
        paste();
        return true;
    }
    if (button == 2) {
        bool has = t->sel.on;
        openPopup({{tr("Copy"), "Ctrl+Shift+C", ActCopy, false, false, !has},
                   {tr("Paste"), "Ctrl+Shift+V", ActPaste},
                   {"", "", 0, false, true},
                   {tr("Select All"), "", ActSelectAll},
                   {"", "", 0, false, true},
                   {tr("Clear Scrollback"), "Ctrl+Shift+K", ActClearScroll}},
                  e.x - window().x, e.y - window().y, 236);
        return true;
    }
    // left: 1 click places, 2 a word, 3 the line; Shift extends
    CellPos p = cellAt(e.x, e.y);
    float tnow = now();
    if (tnow - lastClickT_ < 0.4f && p.line == lastClickCell_.line && std::abs(p.col - lastClickCell_.col) <= 1) clicks_ = clicks_ % 3 + 1;
    else clicks_ = 1;
    lastClickT_ = tnow;
    lastClickCell_ = p;
    if (clicks_ == 1 && e.shift && t->sel.on) {
        t->sel.bl = p.line;
        t->sel.bc = p.col;
    } else {
        t->sel = {};
        t->sel.mode = clicks_ - 1;
        t->sel.al = t->sel.bl = p.line;
        t->sel.ac = t->sel.bc = p.col;
        t->sel.on = clicks_ > 1;
    }
    expandSel(*t);
    selecting_ = true;
    return true;
}

// ================================================================== selection

static bool wordChar(char32_t c) {
    if (c >= 0x80) return c != 0x3000;
    return isalnum((int)c) || strchr("_-./~:@%+#?&=$!*\\", (int)c);
}

void TerminalApp::expandSel(Tab& t) {
    // the stored anchor and end are what the pointer did; words and lines grow them when drawn
    (void)t;
    redraw();
}

// the selection in reading order, grown to words / lines
static void selRange(const term::Terminal& vt, const Sel& s, int64_t& l0, int& c0, int64_t& l1, int& c1) {
    l0 = s.al; c0 = s.ac; l1 = s.bl; c1 = s.bc;
    if (l1 < l0 || (l1 == l0 && c1 < c0)) { std::swap(l0, l1); std::swap(c0, c1); }
    if (s.mode == 2) {
        c0 = 0;
        c1 = vt.cols() - 1;
    } else if (s.mode == 1) {
        auto chAt = [&](int64_t l, int c) -> char32_t {
            const term::Line* L = vt.line(l);
            if (!L || c < 0 || c >= (int)L->cells.size()) return ' ';
            char32_t ch = L->cells[c].ch;
            if (ch & term::kClusterBit) return 0x80;
            return L->cells[c].width == 0 && c > 0 ? L->cells[c - 1].ch : ch;
        };
        bool w0 = wordChar(chAt(l0, c0)), w1 = wordChar(chAt(l1, c1));
        if (w0) while (c0 > 0 && wordChar(chAt(l0, c0 - 1))) c0--;
        if (w1) while (c1 + 1 < vt.cols() && wordChar(chAt(l1, c1 + 1))) c1++;
    }
}

bool TerminalApp::selected(const Tab& t, int64_t line, int col) const {
    if (!t.sel.on) return false;
    int64_t l0, l1;
    int c0, c1;
    selRange(*t.vt, t.sel, l0, c0, l1, c1);
    if (line < l0 || line > l1) return false;
    if (line == l0 && col < c0) return false;
    if (line == l1 && col > c1) return false;
    return true;
}

std::string TerminalApp::selectionText(const Tab& t) const {
    if (!t.sel.on) return "";
    int64_t l0, l1;
    int c0, c1;
    selRange(*t.vt, t.sel, l0, c0, l1, c1);
    std::string out;
    for (int64_t l = l0; l <= l1; l++) {
        const term::Line* L = t.vt->line(l);
        if (!L) continue;
        int a = l == l0 ? c0 : 0, b = l == l1 ? c1 : (int)L->cells.size() - 1;
        std::string row;
        for (int c = a; c <= b && c < (int)L->cells.size(); c++) {
            const term::Cell& cell = L->cells[c];
            if (cell.width == 0) continue;
            for (char32_t ch : t.vt->cluster(cell.ch)) appendUtf8(row, ch);
        }
        bool joined = L->wrapped && l != l1;
        if (!joined)
            while (!row.empty() && row.back() == ' ') row.pop_back();
        out += row;
        if (!joined && l != l1) out += '\n';
    }
    return out;
}

void TerminalApp::copySelection() {
    if (Tab* t = active(); t && t->sel.on) copyText(selectionText(*t));
}

void TerminalApp::paste() {
    Tab* want = active();
    if (!want) return;
    pasteText([this, want](std::string s) {
        for (auto& t : tabs_)
            if (t.get() == want && !s.empty()) {
                t->pty.write(t->vt->encodePaste(s));
                t->sel.on = false;
                toBottom(t.get());
                redraw();
            }
    });
}

// ================================================================== menus

std::vector<Menu> TerminalApp::menus() {
    Tab* t = active();
    bool has = t && t->sel.on;
    std::vector<MenuEntry> shell = {{tr("New Tab"), "⌘T", ActNewTab}, {tr("New Window"), "⌘N", ActNewWindow}};
    for (size_t i = 0; i < shells_.size() && i < 9; i++)
        shell.push_back({trf("New %1 Tab", baseName(shells_[i])), "", ActShell + (int)i});
    shell.push_back(separator());
    shell.push_back({tr("Close Tab"), "⌘W", ActCloseTab});
    MenuEntry copy{tr("Copy"), "⌘C", ActCopy};
    copy.disabled = !has;
    return {{tr("Shell"), shell},
            {tr("Edit"), {copy, {tr("Paste"), "⌘V", ActPaste}, {tr("Select All"), "⌘A", ActSelectAll}, separator(),
                          {tr("Clear Scrollback"), "⌘K", ActClearScroll}}},
            {trc("menu", "View"), {{tr("Show Next Tab"), "⌘]", ActNextTab}, {tr("Show Previous Tab"), "⌘[", ActPrevTab}, separator(),
                                   {tr("Reset Terminal"), "", ActReset}}}};
}

void TerminalApp::action(int id) {
    Tab* t = active();
    if (id >= ActAgent && id < ActAgent + (int)agents_.size()) newAgentTab(*agents_[id - ActAgent].first);
    else if (id >= ActShell && id < ActShell + (int)shells_.size()) newShellTab(shells_[id - ActShell]);
    switch (id) {
    case ActNewTab: newShellTab(shells_.empty() ? term::userShell() : shells_[0]); break;
    case ActNewWindow: openApp("terminal", currentCwd()); break;
    case ActCloseTab: closeTab(cur_); break;
    case ActCopy: copySelection(); break;
    case ActPaste: paste(); break;
    case ActSelectAll:
        if (t) {
            t->sel = {};
            t->sel.on = true;
            t->sel.mode = 2;
            t->sel.al = t->vt->firstLine();
            t->sel.bl = t->vt->screenTop() + rows_ - 1;
        }
        break;
    case ActClearScroll:
        if (t) {
            t->vt->clearScrollback();
            t->scroll = 0;
            t->sel.on = false;
            t->lastTop = t->vt->screenTop();
        }
        break;
    case ActNextTab: if (!tabs_.empty()) select((cur_ + 1) % (int)tabs_.size()); break;
    case ActPrevTab: if (!tabs_.empty()) select((cur_ + (int)tabs_.size() - 1) % (int)tabs_.size()); break;
    case ActReset:
        if (t) {
            t->vt->reset();
            t->pty.write("\x0c");   // ^L: the shell redraws its prompt
        }
        break;
    default: break;
    }
    redraw();
}

void TerminalApp::openPopup(std::vector<PopItem> items, float x, float y, float w) {
    pop_.open = true;
    pop_.items = std::move(items);
    pop_.x = x;
    pop_.y = y;
    pop_.w = w;
    redraw();
}

void TerminalApp::click(const std::string& hit, bool dbl) {
    if (pop_.open) {
        pop_.open = false;
        if (hit.rfind("pop:", 0) == 0) {
            size_t i = std::stoul(hit.substr(4));
            if (i < pop_.items.size() && pop_.items[i].act && !pop_.items[i].disabled) action(pop_.items[i].act);
        }
        redraw();
        if (hit.rfind("rclick:", 0) != 0) return;
    }
    if (hit.rfind("tabx:", 0) == 0) closeTab(std::stoi(hit.substr(5)));
    else if (hit.rfind("tab:", 0) == 0) select(std::stoi(hit.substr(4)));
    else if (hit == "rclick:tab" || hit.rfind("rclick:tab:", 0) == 0) {}
    else if (hit == "newtab") action(ActNewTab);
    else if (hit == "badge") {
        if (Tab* t = active()) toBottom(t);
    } else if (hit == "chev") {
        std::vector<PopItem> items;
        items.push_back({tr("Shells"), "", 0, true});
        std::string def = term::userShell();
        for (size_t i = 0; i < shells_.size(); i++)
            items.push_back({baseName(shells_[i]), shells_[i] == def ? tr("Default") : "", ActShell + (int)i});
        if (!agents_.empty()) {
            items.push_back({"", "", 0, false, true});
            items.push_back({tr("Agents"), "", 0, true});
            for (size_t i = 0; i < agents_.size(); i++) items.push_back({agents_[i].first->name, "", ActAgent + (int)i});
        }
        // under the button, inside the window
        float x = std::min(chevX_ - 4, window().w - 240 - 8);
        openPopup(std::move(items), x, kBar - 4, 240);
    }
    (void)dbl;
}

// ================================================================== drawing

void TerminalApp::build(ui::Node& root, bool focused) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    const bool dark = isDark();
    pal_ = palette(dark);
    const bool see = seeThrough();
    cw_ = ts().measure(Mono, kFont, "M");

    // the card and the grid in it; every tab follows the window's size
    card_ = {W.x + kInset, W.y + kBar, W.w - 2 * kInset, W.h - kBar - kInset};
    int cols = std::max(2, (int)((card_.w - 2 * kPad) / cw_));
    int rows = std::max(1, (int)((card_.h - 2 * kPad) / kLine));
    grid_ = {card_.x + kPad, card_.y + kPad, cols * cw_, rows * kLine};
    if (cols != cols_ || rows != rows_) {
        cols_ = cols;
        rows_ = rows;
        for (auto& t : tabs_) {
            t->vt->resize(cols, rows);
            t->pty.resize(cols, rows, (int)(cols * cw_), (int)(rows * kLine));
            t->scroll = std::min(t->scroll, (int)t->vt->historySize());
            t->lastTop = t->vt->screenTop();
        }
    }
    for (auto& t : tabs_) {   // colour queries answer with what is shown
        for (int k = 0; k < 16; k++) t->vt->palette[k] = pal_.ansi[k];
        t->vt->defaultFg = pal_.fg;
        t->vt->defaultBg = toRgb(pal_.card);
        t->vt->cursorColor = toRgb(pal_.cursor);
    }
    if (focused != lastFocus_) {
        lastFocus_ = focused;
        if (Tab* t = active()) t->pty.write(t->vt->encodeFocus(focused));
        blinkT0_ = now();
    }

    root.column().onPaint([this, &R, see](const Rect& f) {
        const Pal& P = pal_;
        if (see) {   // glass: the compositor blurs what is behind, a tint to read on
            R.erase(f, kWinR);
            R.rect(f, kWinR, P.win.alpha(0.72f));
        } else {
            R.rect(f, kWinR, P.win);
        }
        // the card: small corners under the tabs, the window's curve at the bottom
        Color c = see ? P.card.alpha(0.80f) : P.card;
        Rect k = card_;
        float split = std::floor((k.y + k.h / 2) / 2) * 2;
        R.pushClip({k.x, k.y, k.w, split - k.y});
        R.rect(k, 8, c);
        R.popClip();
        R.pushClip({k.x, split, k.w, k.bottom() - split});
        R.rect(k, kWinR - kInset, c);
        R.popClip();
    });
    root.add(L.box().absolute(0, 0).size(W.w, kBar).hit("title"));
    buildTabs(root, focused);

    // the terminal
    ui::Node& term = L.box().absolute(kInset, kBar).size(card_.w, card_.h).hit("term");
    term.onPaint([this, focused](const Rect&) { drawGrid(grid_, focused); });
    root.add(term);
    if (Tab* t = active(); t && t->scroll > 0) {
        std::string s = trn("Scrolled back %1 line", "Scrolled back %1 lines", t->scroll);
        float bw = ts().measure(Medium, 11, s) + 20;
        ui::Node& badge = L.box().absolute(card_.right() - W.x - 12 - bw, card_.y - W.y + 8).size(bw, 22).hit("badge");
        bool hot = hover() == "badge";
        badge.onPaint([this, &R, s, hot](const Rect& f) {
            R.shadow(f, 11, 8, Color::black(0.18f));
            R.rect(f, 11, pal_.win);
            R.rect(f, 11, hot ? pal_.hoverFill : pal_.hoverFill.alpha(pal_.hoverFill.a * 0.4f));
            R.rectBorder(f, 11, Color::black(0), 1, pal_.hair);
            ts().drawIn(R, Medium, 11, f, s, pal_.text, 1);
        });
        root.add(badge);
    }
    if (pop_.open) buildPopup(root);
}

void TerminalApp::buildTabs(ui::Node& root, bool focused) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    const int n = (int)tabs_.size();
    const float btns = 28 * 2 + 4;
    float avail = W.w - kTabsX - btns - 12 - 8;
    float tw = n ? std::clamp(avail / n, std::min(kTabMin, avail / n), kTabMax) : kTabMin;
    tw = std::max(36.f, std::floor(tw));
    const float y = (kBar - kTabH) / 2;
    float x = kTabsX;
    for (int i = 0; i < n; i++) {
        const Tab& t = *tabs_[i];
        bool act = i == cur_;
        std::string id = "tab:" + std::to_string(i), xid = "tabx:" + std::to_string(i);
        bool hot = hover() == id || hover() == xid;
        bool showX = act || hot;
        std::string title = tabTitle(t);
        ui::Node& tab = L.box().absolute(x, y).size(tw - 4, kTabH).hit(id);
        bool bell = t.bell;
        tab.onPaint([this, &R, act, hot, showX, bell, title, focused](const Rect& f) {
            const Pal& P = pal_;
            if (act) {
                R.rect(f, kTabR, P.card);
                R.rectBorder(f, kTabR, Color::black(0), 1, P.hair);
            } else if (hot) {
                R.rect(f, kTabR, P.hoverFill);
            }
            Color tc = act ? (focused ? P.text : P.text2) : P.text2;
            float ix = f.x + 10;
            symbol({ix, f.cy() - 6, 12, 12}, "apple.terminal", tc, 0);
            float tx = ix + 12 + 6;
            float maxW = f.right() - 8 - (showX || bell ? 22 : 0) - tx;
            if (maxW > 8) {
                std::string s = ts().ellipsize(act ? Medium : Regular, 12, title, maxW);
                float lh = ts().lineHeight(Regular, 12);
                ts().draw(R, act ? Medium : Regular, 12, tx, std::round(f.cy() - lh / 2), s, tc);
            }
            if (bell && !showX) R.rect({f.right() - 14 - 3, f.cy() - 3, 6, 6}, 3, P.attention);
        });
        root.add(tab);
        if (showX) {
            ui::Node& xb = L.box().absolute(x + tw - 4 - 4 - 20, y + (kTabH - 20) / 2).size(20, 20).hit(xid);
            bool xhot = hover() == xid;
            xb.onPaint([this, &R, xhot](const Rect& f) {
                if (xhot) R.rect(f, 5, pal_.hoverFill);
                symbol(f.inset(6, 6), "xmark", pal_.text2, 0);
            });
            root.add(xb);
        }
        x += tw;
    }
    auto button = [&](float bx, const std::string& id, const char* sym, float s) {
        ui::Node& b = L.box().absolute(bx, y).size(28, kTabH).hit(id);
        bool hot = hover() == id || (id == "chev" && pop_.open);
        b.onPaint([this, &R, hot, sym, s](const Rect& f) {
            if (hot) R.rect(f, kTabR, pal_.hoverFill);
            symbol({f.cx() - s / 2, f.cy() - s / 2, s, s}, sym, pal_.text2, 0);
        });
        root.add(b);
    };
    button(x + 2, "newtab", "plus", 12);
    chevX_ = x + 2 + 28;
    button(chevX_, "chev", "chevron.down", 10);
}

void TerminalApp::buildPopup(ui::Node& root) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    root.add(L.box().absolute(0, 0).size(W.w, W.h).hit("dismiss"));
    const float itemH = 26, headH = 24, sepH = 9, pad = 4;
    float h = 2 * pad;
    for (auto& it : pop_.items) h += it.sep ? sepH : it.header ? headH : itemH;
    float x = std::clamp(pop_.x, 6.f, W.w - pop_.w - 6);
    float y = pop_.y;
    if (y + h > W.h - 6) y = std::max(6.f, y - h);
    ui::Node& menu = L.box().absolute(x, y).size(pop_.w, h).column().pad(pad);
    menu.onPaint([this, &R](const Rect& f) {
        R.shadow(f, 10, 18, Color::black(isDark() ? 0.45f : 0.16f));
        R.rect(f, 10, isDark() ? Color::rgb(0x1C, 0x1C, 0x1E) : Color::white());
        R.rectBorder(f, 10, Color::black(0), 1, pal_.hair);
    });
    for (size_t i = 0; i < pop_.items.size(); i++) {
        const PopItem& it = pop_.items[i];
        if (it.sep) {
            ui::Node& s = L.box().h(sepH);
            s.onPaint([this, &R](const Rect& f) { R.rect({f.x + 6, f.cy(), f.w - 12, 1}, 0, pal_.hair); });
            menu.add(s);
            continue;
        }
        std::string hid = it.header || it.disabled ? "" : "pop:" + std::to_string(i);
        bool hot = !hid.empty() && hover() == hid;
        ui::Node& row = L.box().h(it.header ? headH : itemH).hit(hid.empty() ? "nothing" : hid);
        PopItem copy = it;
        row.onPaint([this, &R, hot, copy](const Rect& f) {
            const Pal& P = pal_;
            if (hot) R.rect(f, 6, P.hoverFill);
            if (copy.header) {
                float lh = ts().lineHeight(Semibold, 11);
                ts().draw(R, Semibold, 11, f.x + 10, std::round(f.cy() - lh / 2 + 2), copy.label, P.text2);
                return;
            }
            float lh = ts().lineHeight(Regular, 13);
            ts().draw(R, Regular, 13, f.x + 10, std::round(f.cy() - lh / 2), copy.label, copy.disabled ? P.text2.alpha(0.6f) : P.text);
            if (!copy.trailing.empty()) {
                float tw = ts().measure(Regular, 12, copy.trailing);
                float l2 = ts().lineHeight(Regular, 12);
                ts().draw(R, Regular, 12, f.right() - 10 - tw, std::round(f.cy() - l2 / 2), copy.trailing, P.text2);
            }
        });
        menu.add(row);
    }
    root.add(menu);
}

void TerminalApp::drawGrid(const Rect& g, bool focused) {
    Tab* t = active();
    if (!t) return;
    auto& R = r();
    const Pal& P = pal_;
    const term::Terminal& vt = *t->vt;
    const float cw = cw_, lh = kLine;
    const float yoff = std::round((lh - ts().lineHeight(Mono, kFont)) / 2);
    const bool rv = vt.reverseVideo();
    const Color defBg = P.card;

    auto resolve = [&](term::Color c, bool fgRole) -> Color {
        switch (c.kind) {
        case term::Color::Default: return fgRole ? toColor(P.fg) : defBg;
        case term::Color::Indexed: return toColor(term::Terminal::indexed(c.r, vt.palette));
        default: return Color::rgb(c.r, c.g, c.b);
        }
    };
    const int64_t top = vt.screenTop() - t->scroll;
    const bool showCursor = t->scroll == 0 && vt.cursorVisible();
    const bool blinkOn = !focused || !vt.cursorBlinks() || std::fmod(now() - blinkT0_, 1.06f) < 0.53f;
    const int cx = vt.cursorX(), cy = vt.cursorY();
    const bool blockCursor = showCursor && focused && blinkOn && vt.cursorShape() == term::CursorShape::Block;

    R.pushClip(card_);
    for (int row = 0; row < rows_; row++) {
        const term::Line& line = vt.visible(row, t->scroll);
        const int64_t abs = top + row;
        const float y = g.y + row * lh;
        const int n = std::min((int)line.cells.size(), cols_);
        // colours per cell
        struct CC { Color fg, bg; bool bgSet; };
        std::vector<CC> cc(n);
        for (int c = 0; c < n; c++) {
            const term::Cell& cell = line.cells[c];
            bool inv = ((cell.attrs & term::AttrInverse) != 0) != rv;
            Color fgc = resolve(cell.fg, true), bgc = resolve(cell.bg, false);
            bool bgSet = cell.bg.kind != term::Color::Default;
            if (inv) {
                std::swap(fgc, bgc);
                if (cell.fg.kind == term::Color::Default) bgc = toColor(P.fg);
                if (cell.bg.kind == term::Color::Default) fgc = defBg;
                bgSet = true;
            }
            if (cell.attrs & term::AttrDim) fgc = fgc.alpha(fgc.a * 0.55f);
            if (blockCursor && row == cy && (c == cx || (c == cx + 1 && line.cells[cx].width == 2))) {
                bgc = P.cursor;
                fgc = defBg;
                bgSet = true;
            }
            cc[c] = {fgc, bgc, bgSet};
        }
        // backgrounds, in runs
        for (int c = 0; c < n;) {
            if (!cc[c].bgSet) { c++; continue; }
            int e = c + 1;
            Color b = cc[c].bg;
            while (e < n && cc[e].bgSet && cc[e].bg.r == b.r && cc[e].bg.g == b.g && cc[e].bg.b == b.b && cc[e].bg.a == b.a) e++;
            R.rect({g.x + c * cw, y, (e - c) * cw, lh}, 0, b);
            c = e;
        }
        // the selection
        if (t->sel.on) {
            for (int c = 0; c < n;) {
                if (!selected(*t, abs, c)) { c++; continue; }
                int e = c + 1;
                while (e < n && selected(*t, abs, e)) e++;
                R.rect({g.x + c * cw, y, (e - c) * cw, lh}, 0, P.selection);
                c = e;
            }
        }
        // text: ASCII runs of one style as strings, everything else cell by cell
        std::string run;
        for (int c = 0; c < n;) {
            const term::Cell& cell = line.cells[c];
            if (cell.width == 0 || (cell.attrs & term::AttrHidden)) { c++; continue; }
            const Font font = cell.attrs & term::AttrBold ? MonoBold : Mono;
            const Color col = cc[c].fg;
            const float x = g.x + c * cw;
            const uint16_t deco = cell.attrs & (term::AttrUnderline | term::AttrDoubleUnderline | term::AttrStrike);
            int e = c;
            if (cell.ch > 0x20 && cell.ch < 0x7f) {
                run.clear();
                while (e < n) {
                    const term::Cell& d = line.cells[e];
                    bool same = d.ch >= 0x20 && d.ch < 0x7f && d.width == 1 && !(d.attrs & term::AttrHidden) &&
                                ((d.attrs & term::AttrBold) != 0) == (font == MonoBold) &&
                                (d.attrs & (term::AttrUnderline | term::AttrDoubleUnderline | term::AttrStrike)) == deco &&
                                cc[e].fg.r == col.r && cc[e].fg.g == col.g && cc[e].fg.b == col.b && cc[e].fg.a == col.a;
                    if (!same) break;
                    run += (char)d.ch;
                    e++;
                }
                while (!run.empty() && run.back() == ' ') run.pop_back();
                ts().draw(R, font, kFont, x, y + yoff, run, col);
            } else {
                e = c + 1;
                if (cell.ch != ' ') {
                    const float w = cell.width == 2 ? 2 * cw : cw;
                    if (!(cell.ch & term::kClusterBit) && drawBoxChar(R, cell.ch, {x, y, w, lh}, col)) {
                    } else {
                        std::string s;
                        for (char32_t ch : vt.cluster(cell.ch)) appendUtf8(s, ch);
                        ts().draw(R, font, kFont, x, y + yoff, s, col);
                    }
                }
                if (cell.width == 2) e++;
            }
            if (deco) {
                float x1 = g.x + e * cw;
                if (deco & term::AttrUnderline) R.rect({x, y + lh - 3, x1 - x, 1}, 0, col);
                if (deco & term::AttrDoubleUnderline) {
                    R.rect({x, y + lh - 4, x1 - x, 1}, 0, col);
                    R.rect({x, y + lh - 2, x1 - x, 1}, 0, col);
                }
                if (deco & term::AttrStrike) R.rect({x, y + std::round(lh / 2), x1 - x, 1}, 0, col);
            }
            c = e;
        }
    }
    // the cursor, when it isn't the filled block drawn above
    if (showCursor && !blockCursor && cy < rows_ && cx < cols_) {
        const term::Line& line = vt.visible(cy, 0);
        float w = cx < (int)line.cells.size() && line.cells[cx].width == 2 ? 2 * cw : cw;
        Rect c{g.x + cx * cw, g.y + cy * lh, w, lh};
        if (!focused) {
            R.rectBorder(c, 0, Color::black(0), 1, P.cursor);
        } else if (blinkOn) {
            if (vt.cursorShape() == term::CursorShape::Beam) R.rect({c.x, c.y, 2, lh}, 0, P.cursor);
            else if (vt.cursorShape() == term::CursorShape::Underline) R.rect({c.x, c.bottom() - 2, w, 2}, 0, P.cursor);
        }
    }
    // a thin scroll indicator while reading back
    if (t->scroll > 0) {
        float total = (float)vt.historySize() + rows_;
        float th = std::max(24.f, card_.h * rows_ / total);
        float pos = (vt.historySize() - t->scroll) / std::max(1.f, (float)vt.historySize());
        float ty = card_.y + 4 + (card_.h - 8 - th) * pos;
        R.rect({card_.right() - 7, ty, 3, th}, 1.5f, P.text2.alpha(0.5f));
    }
    R.popClip();
}

} // namespace

int main(int argc, char** argv) {
    setlocale(LC_CTYPE, "C.UTF-8");   // wcwidth() for East Asian / emoji widths
    signal(SIGPIPE, SIG_IGN);
    TerminalApp app;
    return app.run(argc, argv);
}
