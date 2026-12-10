// SphereOS Terminal: the VT emulator (xterm-compatible, TERM=xterm-256color).
//
// Bytes from the PTY go in through feed(); the screen is a grid of cells (primary screen with a
// scrollback, and the alternate screen full-screen programs use). Replies the terminal owes the
// program (device attributes, cursor position, colour queries) come out through `reply`.
//
// Supported: UTF-8, wide (East Asian, emoji) and combining characters (Thai marks), 16 / 256 /
// true colour SGR, bold/dim/italic/underline/inverse/strikethrough, scroll regions, insert /
// delete, tab stops, DEC line drawing, origin / autowrap / insert modes, the alternate screen
// (47, 1047, 1049), cursor keys / keypad modes, bracketed paste, focus events, mouse reporting
// (1000, 1002, 1003 in X10 or SGR 1006 encoding), cursor shapes (DECSCUSR), OSC 0/2 title,
// OSC 7 working directory, OSC 4/10/11/12 colour queries, OSC 52 clipboard (set only).
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace term {

struct Rgb { uint8_t r = 0, g = 0, b = 0; };

// a cell's colour: the default, one of the 256, or 24-bit
struct Color {
    enum Kind : uint8_t { Default, Indexed, True } kind = Default;
    uint8_t r = 0, g = 0, b = 0;   // Indexed: r is the index
    static Color index(int i) { Color c; c.kind = Indexed; c.r = (uint8_t)i; return c; }
    static Color rgb(int r, int g, int b) { Color c; c.kind = True; c.r = (uint8_t)r; c.g = (uint8_t)g; c.b = (uint8_t)b; return c; }
    bool operator==(const Color& o) const { return kind == o.kind && r == o.r && g == o.g && b == o.b; }
    bool operator!=(const Color& o) const { return !(*this == o); }
};

enum Attr : uint16_t {
    AttrBold = 1, AttrDim = 2, AttrItalic = 4, AttrUnderline = 8, AttrBlink = 16,
    AttrInverse = 32, AttrHidden = 64, AttrStrike = 128, AttrDoubleUnderline = 256,
};

// a codepoint with the top bit set is a cluster (a base with combining marks): Terminal::cluster()
constexpr char32_t kClusterBit = 0x80000000u;

struct Cell {
    char32_t ch = ' ';
    uint8_t width = 1;      // 2: the left half of a wide character; 0: its right half
    uint16_t attrs = 0;
    Color fg, bg;
    bool operator==(const Cell& o) const { return ch == o.ch && width == o.width && attrs == o.attrs && fg == o.fg && bg == o.bg; }
};

struct Line {
    std::vector<Cell> cells;
    bool wrapped = false;   // continues on the next line (autowrap): copied as one line
};

enum class CursorShape { Block, Underline, Beam };
enum class MouseMode { Off, Click = 1000, Drag = 1002, Motion = 1003 };

class Terminal {
public:
    Terminal(int cols, int rows, size_t scrollback = 10000);

    // what the program sent
    void feed(const char* data, size_t n);
    void resize(int cols, int rows);
    void reset();

    int cols() const { return cols_; }
    int rows() const { return rows_; }

    // ---- the screen
    // row 0..rows-1 of what is shown `offset` lines back into the scrollback (0 = the live screen)
    const Line& visible(int row, int offset) const;
    size_t historySize() const { return alt_ ? 0 : history_.size(); }
    // lines by absolute number (stable while they exist: scrolled-off lines keep theirs)
    int64_t firstLine() const { return dropped_; }
    int64_t screenTop() const { return dropped_ + (int64_t)historySize(); }
    const Line* line(int64_t abs) const;
    std::u32string cluster(char32_t ch) const;   // a cell's text (a cluster or the codepoint)
    void clearScrollback();

    int cursorX() const { return cx_; }
    int cursorY() const { return cy_; }
    bool cursorVisible() const { return cursorVisible_; }
    CursorShape cursorShape() const { return cursorShape_; }
    bool cursorBlinks() const { return cursorBlink_; }

    // ---- modes the front end acts on
    bool altScreen() const { return alt_; }
    bool appCursor() const { return appCursor_; }
    bool appKeypad() const { return appKeypad_; }
    bool bracketedPaste() const { return bracketedPaste_; }
    bool focusEvents() const { return focusEvents_; }
    bool reverseVideo() const { return reverseVideo_; }
    MouseMode mouseMode() const { return mouseMode_; }
    bool mouseSgr() const { return mouseSgr_; }

    const std::string& title() const { return title_; }
    const std::string& cwd() const { return cwd_; }   // OSC 7, "" if never sent

    // what happened since the last take: a bell, a title change...
    bool takeBell() { bool b = bell_; bell_ = false; return b; }
    uint64_t generation() const { return gen_; }   // bumps whenever anything visible changes

    // ---- input from the user, encoded for the program
    // a key (xkb keysym, its character, modifiers); "" if the terminal doesn't send it
    std::string encodeKey(uint32_t keysym, uint32_t utf32, bool ctrl, bool alt, bool shift) const;
    // a mouse event at cell (col, row) 0-based; button 0 left, 1 middle, 2 right, 64/65 wheel up/down,
    // -1 motion without a button; "" if the program didn't ask for it
    std::string encodeMouse(int button, int col, int row, bool press, bool motion, bool shift, bool alt, bool ctrl) const;
    std::string encodePaste(const std::string& text) const;
    std::string encodeFocus(bool in) const { return focusEvents_ ? (in ? "\x1b[I" : "\x1b[O") : ""; }

    // ---- hooks
    std::function<void(const std::string&)> reply;              // bytes back to the program
    std::function<void(const std::string&)> setClipboard;       // OSC 52
    // the colours, for colour queries (OSC 4/10/11/12); the front end sets them
    Rgb palette[16];
    Rgb defaultFg{229, 229, 234}, defaultBg{20, 20, 22}, cursorColor{117, 181, 255};
    static Rgb indexed(int i, const Rgb* palette16);

private:
    struct Cursor {
        int x = 0, y = 0;
        Cell pen;
        bool pendingWrap = false, origin = false;
        int charset = 0;            // GL: G0 or G1
        bool g[2] = {false, false}; // DEC special graphics in G0 / G1
    };

    // parsing
    enum class State { Ground, Escape, EscInter, Csi, Osc, OscEsc, Str, StrEsc };
    void put(char32_t cp);
    void control(char32_t c);
    void escDispatch(char final);
    void csiDispatch(char final);
    void oscDispatch();
    void sgr();
    void setMode(int mode, bool priv, bool on);
    int param(size_t i, int def) const;

    // the grid
    std::vector<Line>& grid() { return alt_ ? altGrid_ : grid_; }
    const std::vector<Line>& grid() const { return alt_ ? altGrid_ : grid_; }
    Line blankLine() const;
    Cell blank() const;   // an erased cell: the pen's background (BCE)
    void scrollUp(int top, int bot, int n);
    void scrollDown(int top, int bot, int n);
    void eraseCells(int y, int x0, int x1);   // [x0, x1)
    void fixWide(Line& l, int x);              // overwriting x: split any wide char it is half of
    void lineFeed();
    void reverseIndex();
    void moveTo(int x, int y);                 // absolute, honouring origin mode
    void clampCursor();
    void saveCursor();
    void restoreCursor();
    void enterAlt(bool clear);
    void leaveAlt();
    void touch() { gen_++; }

    int cols_, rows_;
    size_t maxHistory_;
    std::deque<Line> history_;
    int64_t dropped_ = 0;
    std::vector<Line> grid_, altGrid_;
    bool alt_ = false;
    Cursor cur_, saved_, savedAlt_;
    int& cx_ = cur_.x;
    int& cy_ = cur_.y;
    int top_ = 0, bot_ = 0;   // scroll region, inclusive
    std::vector<bool> tabs_;

    bool autowrap_ = true, insert_ = false, newlineMode_ = false;
    bool appCursor_ = false, appKeypad_ = false, bracketedPaste_ = false, focusEvents_ = false;
    bool reverseVideo_ = false, cursorVisible_ = true, cursorBlink_ = true;
    CursorShape cursorShape_ = CursorShape::Block;
    MouseMode mouseMode_ = MouseMode::Off;
    bool mouseSgr_ = false;

    std::string title_, cwd_;
    bool bell_ = false;
    uint64_t gen_ = 1;

    // clusters: base + marks, by id
    std::vector<std::u32string> clusters_;
    std::unordered_map<std::u32string, uint32_t> clusterIds_;
    char32_t addMark(char32_t base, char32_t mark);

    // parser state
    State state_ = State::Ground;
    uint32_t utf8cp_ = 0;
    int utf8left_ = 0;
    std::vector<std::vector<int>> params_;   // each with its colon sub-parameters
    std::string inter_;                      // intermediates and the private marker (? > = <)
    std::string osc_;
    char32_t lastPrinted_ = 0;
};

} // namespace term
