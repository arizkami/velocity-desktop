// sphere-terminal: a small command-running terminal (one command per line,
// run with sh; no PTY yet), as its own process/window.
#include "sphere/app.h"
#include "sphere/sysinfo.h"

#include <xkbcommon/xkbcommon-keysyms.h>
#include <cmath>
#include <ctime>
#include <filesystem>

namespace fs = std::filesystem;
using namespace sphere;
using namespace text;

namespace {

constexpr float kTermBar = 38;   // tall enough that the corner curve (1.6 R) clears it

std::string stripAnsi(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == 0x1b && i + 1 < s.size() && s[i + 1] == '[') {
            i += 2;
            while (i < s.size() && !(s[i] >= '@' && s[i] <= '~')) i++;
            continue;
        }
        if (s[i] == '\t') { o += "    "; continue; }
        if (s[i] == '\r') continue;
        o += s[i];
    }
    return o;
}

void appendUtf8(std::string& s, uint32_t c) {
    char buf[5] = {0};
    if (c < 0x80) buf[0] = (char)c;
    else if (c < 0x800) { buf[0] = (char)(0xC0 | (c >> 6)); buf[1] = (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { buf[0] = (char)(0xE0 | (c >> 12)); buf[1] = (char)(0x80 | ((c >> 6) & 0x3F)); buf[2] = (char)(0x80 | (c & 0x3F)); }
    else { buf[0] = (char)(0xF0 | (c >> 18)); buf[1] = (char)(0x80 | ((c >> 12) & 0x3F)); buf[2] = (char)(0x80 | ((c >> 6) & 0x3F)); buf[3] = (char)(0x80 | (c & 0x3F)); }
    s += buf;
}

enum Act { ActNewWindow = 1, ActClear };

class Terminal : public App {
public:
    Terminal() : App(*findApp("terminal"), 672, 420) {}

protected:
    bool toolbarWindow() const override { return false; }
    float titleBarH() const override { return kTermBar; }

    void started(const std::vector<std::string>& args) override {
        cwd_ = args.empty() ? sysinfo::homeDir() : args[0];
        time_t t = time(nullptr);
        char buf[64];
        strftime(buf, sizeof buf, "%a %b %e %H:%M:%S", localtime(&t));
        lines_.push_back(std::string("Last login: ") + buf + " on wayland");
        input_ = "uname -srm";
        submit();
        updateTitle();
    }

    std::vector<Menu> menus() override {
        return {{"Shell", {{"New Window", "⌘N", ActNewWindow}, separator(), {"Close Window", "⌘W", ActClose}}},
                {"Edit", {{"Copy", "⌘C", 0, false, true}, {"Paste", "⌘V", 0, false, true}, separator(),
                          {"Clear to Start", "⌘L", ActClear}}}};
    }

    void action(int id) override {
        if (id == ActNewWindow) openApp("terminal", cwd_);
        else if (id == ActClear) lines_.clear();
    }

    void tick() override {
        // caret blink
        int phase = (int)(now() * 2.0f);
        if (phase != phase_) {
            phase_ = phase;
            redraw();
        }
    }

    bool key(const platform::InputEvent& e) override {
        if (e.ctrl || e.super) {
            if (e.keysym == XKB_KEY_n || e.keysym == XKB_KEY_N) { action(ActNewWindow); return true; }
            if (e.keysym == XKB_KEY_l || e.keysym == XKB_KEY_L) { action(ActClear); return true; }
            return false;
        }
        if (e.keysym == XKB_KEY_Return || e.keysym == XKB_KEY_KP_Enter) {
            submit();
        } else if (e.keysym == XKB_KEY_BackSpace) {
            while (!input_.empty() && (input_.back() & 0xC0) == 0x80) input_.pop_back();
            if (!input_.empty()) input_.pop_back();
        } else if (e.utf32 >= 0x20 && e.utf32 != 0x7f) {
            appendUtf8(input_, e.utf32);
        } else {
            return false;
        }
        return true;
    }

    void build(ui::Node& root, bool focused) override;

private:
    std::string prompt() const {
        std::string home = sysinfo::homeDir();
        std::string shortCwd = cwd_.rfind(home, 0) == 0 ? "~" + cwd_.substr(home.size()) : cwd_;
        return sysinfo::username() + "@" + sysinfo::hostname() + " " + shortCwd + " % ";
    }
    void updateTitle() {
        std::string base = cwd_ == sysinfo::homeDir() ? sysinfo::username() : fs::path(cwd_).filename().string();
        setTitle((base.empty() ? "/" : base) + " — sh");
    }
    void submit();

    std::string cwd_, input_;
    std::vector<std::string> lines_;
    int phase_ = -1;
};

void Terminal::submit() {
    std::string cmd = input_;
    input_.clear();
    lines_.push_back("\x01" + prompt() + "\x02" + cmd);
    size_t b = cmd.find_first_not_of(' ');
    if (b == std::string::npos) return;
    cmd = cmd.substr(b);
    if (cmd == "clear") { lines_.clear(); return; }
    if (cmd == "exit") { quit(); return; }
    if (cmd == "cd" || cmd.rfind("cd ", 0) == 0) {
        std::string home = sysinfo::homeDir();
        std::string arg = cmd.size() > 3 ? cmd.substr(3) : "";
        while (!arg.empty() && arg.back() == ' ') arg.pop_back();
        if (arg.empty() || arg == "~") arg = home;
        else if (arg[0] == '~') arg = home + arg.substr(1);
        fs::path p = arg[0] == '/' ? fs::path(arg) : fs::path(cwd_) / arg;
        std::error_code ec;
        p = fs::weakly_canonical(p, ec);
        if (!ec && fs::is_directory(p, ec)) cwd_ = p.string();
        else lines_.push_back("cd: no such file or directory: " + arg);
        updateTitle();
        return;
    }
    std::string out = stripAnsi(sysinfo::runCommand(cwd_, cmd));
    size_t pos = 0;
    while (pos < out.size()) {
        size_t nl = out.find('\n', pos);
        if (nl == std::string::npos) nl = out.size();
        lines_.push_back(out.substr(pos, nl - pos));
        pos = nl + 1;
    }
    if (lines_.size() > 2000) lines_.erase(lines_.begin(), lines_.end() - 2000);
}

void Terminal::build(ui::Node& root, bool focused) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    const float size = 12.5f;
    const float lh = std::round(ts().lineHeight(Mono, size) * 1.05f);
    const float cw = ts().measure(Mono, size, "M");
    int cols = std::max(10, (int)((W.w - 28) / cw));
    int rowsN = std::max(1, (int)((W.h - kTermBar - 16) / lh));
    bool see = seeThrough();
    root.column().onPaint([&R, see](const Rect& f) {
        if (see) {
            // macOS 26 "Clear Dark": the window is glass (the compositor blurs
            // the desktop behind it) with a dark tint the text reads on; the
            // title bar is the same glass, a hairline under it
            R.erase(f, kWinR);
            // ("Clear Light" in the light appearance: a white tint, dark text)
            R.rect(f, kWinR, isDark() ? Color{0.075f, 0.075f, 0.085f, 0.74f} : Color{0.98f, 0.98f, 0.985f, 0.72f});
            R.rect({f.x, f.y + kTermBar, f.w, 1}, 0, fg(0.07f));
            return;
        }
        bool d = isDark();   // light: macOS's "Basic", black on white
        R.rect(f, kWinR, d ? Color::rgb(30, 30, 30) : Color::white());
        R.pushClip({f.x, f.y, f.w, kTermBar});
        R.rect(f, kWinR, d ? Color::rgb(43, 42, 42) : Color::rgb(236, 236, 236));
        R.popClip();
        R.rect({f.x, f.y + kTermBar, f.w, 1}, 0, Color::black(d ? 0.6f : 0.12f));
    });
    std::string base = cwd_ == sysinfo::homeDir() ? sysinfo::username() : fs::path(cwd_).filename().string();
    if (base.empty()) base = "/";
    ui::Node& bar = L.box().row().h(kTermBar).center().gap(6).hit("title");
    ui::Node& fold = L.box().size(14, 12);
    fold.onPaint([this, &R](const Rect& f) {
        if (gfx::Texture t = themeIcon("folder default")) R.image({f.x - 1, f.y - 2, 16, 16}, t.id, 0);
        else symbol(f, "folder.fill", Color::rgb(100, 178, 255), 105);
    });
    bar.add(fold);
    bar.add(L.label(base + " — sh — " + std::to_string(cols) + "×" + std::to_string(rowsN), Semibold, 13,
                    fg(focused ? 0.78f : 0.45f)));
    root.add(bar);

    ui::Node& body = L.box().grow().clip().hit("text");
    bool caret = focused && std::fmod(now(), 1.0f) < 0.6f;
    std::string pr = prompt();
    body.onPaint([this, &R, caret, focused, pr, size, lh, cw](const Rect& f0) {
        Rect f = f0.inset(14, 6);
        int cols = std::max(10, (int)(f.w / cw));
        struct DL { std::string text, prompt; };
        std::vector<DL> dl;
        auto push = [&](const std::string& p, const std::string& s) {
            size_t i = 0;
            bool first = true;
            int avail = cols - (int)p.size();
            if (s.empty()) { dl.push_back({"", p}); return; }
            while (i < s.size()) {
                size_t start = i;
                int n = 0;
                while (i < s.size() && n < (first ? avail : cols)) { text::nextCodepoint(s, i); n++; }
                dl.push_back({s.substr(start, i - start), first ? p : ""});
                first = false;
            }
        };
        for (auto& l : lines_) {
            if (!l.empty() && l[0] == '\x01') {
                size_t e = l.find('\x02');
                push(l.substr(1, e - 1), l.substr(e + 1));
            } else {
                push("", l);
            }
        }
        push(pr, input_);
        int rows = std::max(1, (int)(f.h / lh));
        size_t start = dl.size() > (size_t)rows ? dl.size() - rows : 0;
        float y = f.y;
        const Color textCol = isDark() ? Color::rgb(242, 242, 242) : Color::rgb(28, 28, 30);
        for (size_t i = start; i < dl.size(); i++) {
            float x = f.x;
            if (!dl[i].prompt.empty()) x += ts().draw(R, Mono, size, x, y, dl[i].prompt, textCol);
            x += ts().draw(R, Mono, size, x, y, dl[i].text, textCol);
            if (i + 1 == dl.size()) {
                if (caret) R.rect({x, y, cw, lh}, 0, fg(0.55f));
                else if (!focused) R.rectBorder({x, y, cw, lh}, 0, Color::black(0), 1, fg(0.45f));
            }
            y += lh;
        }
    });
    root.add(body);
}

} // namespace

int main(int argc, char** argv) {
    Terminal app;
    return app.run(argc, argv);
}
