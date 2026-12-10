// sphere-vt-test: unit tests for the terminal's VT emulator and PTY (no display needed).
//   build/sphere-vt-test        prints each check, exits 1 if any failed
#include "../../src/apps/terminal/pty.h"
#include "../../src/apps/terminal/vt.h"

#include <xkbcommon/xkbcommon-keysyms.h>
#include <clocale>
#include <cstdio>
#include <poll.h>
#include <string>
#include <unistd.h>

using namespace term;

static int failures = 0, checks = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        checks++;                                                                \
        if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

static std::string row(const Terminal& t, int y, int offset = 0) {
    std::string s;
    for (const Cell& c : t.visible(y, offset).cells) {
        if (c.width == 0) continue;
        for (char32_t ch : t.cluster(c.ch)) {
            if (ch < 0x80) s += (char)ch;
            else if (ch < 0x800) { s += (char)(0xC0 | (ch >> 6)); s += (char)(0x80 | (ch & 0x3F)); }
            else if (ch < 0x10000) { s += (char)(0xE0 | (ch >> 12)); s += (char)(0x80 | ((ch >> 6) & 0x3F)); s += (char)(0x80 | (ch & 0x3F)); }
            else { s += (char)(0xF0 | (ch >> 18)); s += (char)(0x80 | ((ch >> 12) & 0x3F)); s += (char)(0x80 | ((ch >> 6) & 0x3F)); s += (char)(0x80 | (ch & 0x3F)); }
        }
    }
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}
static void feed(Terminal& t, const std::string& s) { t.feed(s.data(), s.size()); }

int main() {
    setlocale(LC_CTYPE, "C.UTF-8");
    {   // printing, CR LF, wrap
        Terminal t(10, 3);
        feed(t, "hello\r\nworld");
        CHECK(row(t, 0) == "hello");
        CHECK(row(t, 1) == "world");
        CHECK(t.cursorX() == 5 && t.cursorY() == 1);
        feed(t, "\r\n0123456789AB");
        CHECK(row(t, 2) == "AB");   // wrapped and scrolled
        CHECK(row(t, 1) == "0123456789");
        CHECK(t.visible(1, 0).wrapped);
        CHECK(t.historySize() == 1);
        CHECK(row(t, 0, 1) == "hello");   // one line back
    }
    {   // pending wrap: the last column doesn't wrap until the next character
        Terminal t(5, 2);
        feed(t, "abcde");
        CHECK(t.cursorX() == 4 && t.cursorY() == 0);
        feed(t, "\rX");
        CHECK(row(t, 0) == "Xbcde" && row(t, 1) == "");
    }
    {   // cursor movement, erase
        Terminal t(10, 4);
        feed(t, "\x1b[2;3Hab\x1b[1;1Hxyz\x1b[K");
        CHECK(row(t, 0) == "xyz");
        CHECK(row(t, 1) == "  ab");
        feed(t, "\x1b[2;4H\x1b[1K");
        CHECK(row(t, 1) == "");
        feed(t, "\x1b[3;1Hline3\x1b[1;1H\x1b[J");
        CHECK(row(t, 2) == "");
        feed(t, "abc\x1b[5D\x1b[2C!");
        CHECK(row(t, 0) == "ab!");
    }
    {   // SGR colours
        Terminal t(10, 2);
        feed(t, "\x1b[1;31mR\x1b[38;5;200mI\x1b[38;2;1;2;3mT\x1b[48:2::9:8:7mC\x1b[0mN");
        const Line& l = t.visible(0, 0);
        CHECK(l.cells[0].fg == Color::index(1) && (l.cells[0].attrs & AttrBold));
        CHECK(l.cells[1].fg == Color::index(200));
        CHECK(l.cells[2].fg == Color::rgb(1, 2, 3));
        CHECK(l.cells[3].bg == Color::rgb(9, 8, 7));
        CHECK(l.cells[4].fg == Color{} && l.cells[4].attrs == 0);
    }
    {   // insert / delete characters and lines, scroll region
        Terminal t(6, 4);
        feed(t, "abcdef\x1b[1;3H\x1b[2@");
        CHECK(row(t, 0) == "ab  cd");
        feed(t, "\x1b[1;1H\x1b[3P");
        CHECK(row(t, 0) == " cd");
        feed(t, "\x1b[2;1H1\r\n2\r\n3\x1b[2;3r\x1b[3;1H\n\n");
        CHECK(row(t, 1) == "" && row(t, 2) == "" && row(t, 3) == "3");   // only rows 2..3 scrolled
        feed(t, "\x1b[r\x1b[2;1HX\x1b[L");
        CHECK(row(t, 1) == "" && row(t, 2) == "X" && row(t, 3) == "");
        feed(t, "\x1b[2;1H\x1b[M");
        CHECK(row(t, 1) == "X");
    }
    {   // alternate screen keeps the primary
        Terminal t(8, 3);
        feed(t, "shell$ ");
        feed(t, "\x1b[?1049h\x1b[2J\x1b[Hvim");
        CHECK(t.altScreen() && row(t, 0) == "vim");
        feed(t, "\x1b[?1049l");
        CHECK(!t.altScreen() && row(t, 0) == "shell$" && t.cursorX() == 7);
    }
    {   // wide and combining characters (Thai marks join their base)
        Terminal t(10, 2);
        feed(t, "a\xe4\xb8\xad" "b");   // a 中 b
        const Line& l = t.visible(0, 0);
        CHECK(l.cells[1].width == 2 && l.cells[2].width == 0 && l.cells[3].ch == 'b');
        CHECK(t.cursorX() == 4);
        feed(t, "\r\n\xe0\xb8\x97\xe0\xb8\xb5\xe0\xb9\x88x");   // ที่x
        CHECK(row(t, 1) == "\xe0\xb8\x97\xe0\xb8\xb5\xe0\xb9\x88x");
        CHECK(t.cursorX() == 2);
        Terminal w(4, 2);
        feed(w, "abc\xe4\xb8\xad");   // no room for both halves: wraps
        CHECK(row(w, 0) == "abc" && row(w, 1) == "\xe4\xb8\xad");
    }
    {   // emoji sequences are one character
        Terminal t(20, 2);
        feed(t, "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7|");   // family, ZWJ
        CHECK(t.cursorX() == 3 && t.visible(0, 0).cells[2].ch == '|');
        feed(t, "\r\n\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd|\xf0\x9f\x87\xb9\xf0\x9f\x87\xad|");   // thumbs + skin tone, flag TH
        CHECK(t.visible(1, 0).cells[2].ch == '|' && t.visible(1, 0).cells[5].ch == '|');
        CHECK(t.cluster(t.visible(1, 0).cells[3].ch).size() == 2);
    }
    {   // DEC line drawing
        Terminal t(5, 1);
        feed(t, "\x1b(0lqk\x1b(Bx");
        CHECK(row(t, 0) == "\xe2\x94\x8c\xe2\x94\x80\xe2\x94\x90x");
    }
    {   // replies: DA, DSR, colour query
        Terminal t(10, 5);
        std::string out;
        t.reply = [&](const std::string& s) { out += s; };
        feed(t, "\x1b[c");
        CHECK(out == "\x1b[?62;22c");
        out.clear();
        feed(t, "\x1b[3;4H\x1b[6n");
        CHECK(out == "\x1b[3;4R");
        out.clear();
        t.defaultBg = {0x14, 0x14, 0x16};
        feed(t, "\x1b]11;?\x07");
        CHECK(out == "\x1b]11;rgb:1414/1414/1616\x1b\\");
    }
    {   // OSC title and cwd, modes
        Terminal t(10, 2);
        feed(t, "\x1b]0;hello title\x07\x1b]7;file://host/home/me/My%20Dir\x1b\\");
        CHECK(t.title() == "hello title");
        CHECK(t.cwd() == "/home/me/My Dir");
        feed(t, "\x1b[?1h\x1b[?2004h\x1b[?1002h\x1b[?1006h\x1b[?25l\x1b[5 q");
        CHECK(t.appCursor() && t.bracketedPaste() && t.mouseMode() == MouseMode::Drag && t.mouseSgr());
        CHECK(!t.cursorVisible() && t.cursorShape() == CursorShape::Beam);
        CHECK(t.encodeKey(XKB_KEY_Up, 0, false, false, false) == "\x1bOA");
        CHECK(t.encodePaste("a\nb") == "\x1b[200~a\rb\x1b[201~");
        CHECK(t.encodeMouse(0, 4, 2, true, false, false, false, false) == "\x1b[<0;5;2M");
        CHECK(t.encodeMouse(0, 4, 2, false, false, false, false, false) == "\x1b[<0;5;2m");
        feed(t, "\x1b" "c");
        CHECK(!t.appCursor() && t.cursorVisible());
    }
    {   // key encoding
        Terminal t(10, 2);
        CHECK(t.encodeKey(XKB_KEY_c, 'c', true, false, false) == "\x03");
        CHECK(t.encodeKey(XKB_KEY_Left, 0, true, false, false) == "\x1b[1;5D");
        CHECK(t.encodeKey(XKB_KEY_BackSpace, 8, false, false, false) == "\x7f");
        CHECK(t.encodeKey(XKB_KEY_b, 'b', false, true, false) == "\x1b" "b");
        CHECK(t.encodeKey(XKB_KEY_F5, 0, false, false, false) == "\x1b[15~");
        CHECK(t.encodeKey(XKB_KEY_Tab, '\t', false, false, true) == "\x1b[Z");
        CHECK(t.encodeKey(0x0e01, 0x0e01, false, false, false) == "\xe0\xb8\x81");   // ก
    }
    {   // resize: lines above the cursor go to the scrollback and come back
        Terminal t(10, 4);
        feed(t, "1\r\n2\r\n3\r\n4");
        t.resize(10, 2);
        CHECK(row(t, 0) == "3" && row(t, 1) == "4" && t.historySize() == 2 && t.cursorY() == 1);
        t.resize(10, 4);
        CHECK(row(t, 0) == "1" && row(t, 3) == "4" && t.cursorY() == 3);
        t.resize(4, 4);
        CHECK(t.cols() == 4 && t.cursorX() <= 3);
    }
    {   // a real program on a PTY
        Pty p;
        std::string err;
        bool ok = p.spawn({"/bin/sh", "-c", "printf 'cols=%s\\n' \"$(tput cols 2>/dev/null || stty size | cut -d' ' -f2)\"; printf '\\033[31mred\\033[0m'"},
                          "", "/", 77, 11, &err);
        CHECK(ok);
        Terminal t(77, 11);
        std::string all;
        for (int i = 0; i < 100 && ok; i++) {
            pollfd pf{p.fd(), POLLIN, 0};
            poll(&pf, 1, 50);
            char buf[4096];
            ssize_t n = p.read(buf, sizeof buf);
            if (n > 0) { t.feed(buf, n); all.append(buf, n); }
            if (n < 0) break;
        }
        int st = -1;
        for (int i = 0; i < 50 && !p.reap(&st); i++) usleep(10000);
        CHECK(row(t, 0) == "cols=77");
        CHECK(row(t, 1) == "red" && t.visible(1, 0).cells[0].fg == Color::index(1));
        CHECK(st == 0);
        CHECK(!installedShells().empty());
    }
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
