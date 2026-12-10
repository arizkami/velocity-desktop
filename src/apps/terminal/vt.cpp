// SphereOS Terminal: the VT emulator (see vt.h).
#include "vt.h"

#include <xkbcommon/xkbcommon-keysyms.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace term {

namespace {

void appendUtf8(std::string& s, char32_t c) {
    if (c < 0x80) s += (char)c;
    else if (c < 0x800) { s += (char)(0xC0 | (c >> 6)); s += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { s += (char)(0xE0 | (c >> 12)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
    else { s += (char)(0xF0 | (c >> 18)); s += (char)(0x80 | ((c >> 12) & 0x3F)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
}

// DEC special graphics (ESC ( 0): what line-drawing programs mean by 0x60..0x7e
char32_t decGraphics(char32_t c) {
    static const char32_t map[] = {
        0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0, 0x00B1,   // ` a b c d e f g
        0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C, 0x23BA,   // h i j k l m n o
        0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534, 0x252C,   // p q r s t u v w
        0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7,           // x y z { | } ~
    };
    return c >= 0x60 && c <= 0x7e ? map[c - 0x60] : c;
}

int charWidth(char32_t c) {
    if (c < 0x7f) return 1;
    // zero-width joiners and variation selectors join the previous character
    if (c == 0x200D || (c >= 0xFE00 && c <= 0xFE0F)) return 0;
    if (c >= 0x1F1E6 && c <= 0x1F1FF) return 2;   // regional indicators: a pair is one flag, two cells
    int w = wcwidth((wchar_t)c);
    if (w < 0) return 1;
    // emoji glibc doesn't know as wide (most of U+1F300..U+1FAFF are)
    if (w == 1 && c >= 0x1F300 && c <= 0x1FAFF) return 2;
    return w;
}

std::string hex4(uint8_t v) {
    char b[8];
    snprintf(b, sizeof b, "%02x%02x", v, v);
    return b;
}
std::string oscRgb(Rgb c) { return "rgb:" + hex4(c.r) + "/" + hex4(c.g) + "/" + hex4(c.b); }

std::string percentDecode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            o += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16);
            i += 2;
        } else {
            o += s[i];
        }
    }
    return o;
}

std::string base64Decode(const std::string& in) {
    static int T[256];
    static bool init = false;
    if (!init) {
        for (int& t : T) t = -1;
        const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; i++) T[(unsigned char)a[i]] = i;
        init = true;
    }
    std::string out;
    int val = 0, bits = -8;
    for (unsigned char c : in) {
        if (T[c] < 0) continue;
        val = (val << 6) + T[c];
        bits += 6;
        if (bits >= 0) {
            out += (char)((val >> bits) & 0xFF);
            bits -= 8;
        }
    }
    return out;
}

} // namespace

// ------------------------------------------------------------------ setup

Terminal::Terminal(int cols, int rows, size_t scrollback) : cols_(std::max(2, cols)), rows_(std::max(1, rows)), maxHistory_(scrollback) {
    static const Rgb basic[16] = {{58, 58, 60},   {255, 105, 97}, {48, 209, 88},  {255, 214, 10},
                                  {64, 156, 255}, {191, 90, 242}, {100, 210, 255}, {229, 229, 234},
                                  {99, 99, 102},  {255, 138, 128}, {91, 229, 132}, {255, 224, 102},
                                  {112, 181, 255}, {218, 143, 255}, {143, 227, 255}, {255, 255, 255}};
    std::copy(basic, basic + 16, palette);
    reset();
}

void Terminal::reset() {
    grid_.assign(rows_, blankLine());
    altGrid_.assign(rows_, blankLine());
    alt_ = false;
    cur_ = Cursor{};
    saved_ = savedAlt_ = Cursor{};
    top_ = 0;
    bot_ = rows_ - 1;
    tabs_.assign(cols_, false);
    for (int x = 8; x < cols_; x += 8) tabs_[x] = true;
    autowrap_ = true;
    insert_ = newlineMode_ = appCursor_ = appKeypad_ = bracketedPaste_ = focusEvents_ = reverseVideo_ = false;
    cursorVisible_ = cursorBlink_ = true;
    cursorShape_ = CursorShape::Block;
    mouseMode_ = MouseMode::Off;
    mouseSgr_ = false;
    state_ = State::Ground;
    touch();
}

Cell Terminal::blank() const {
    Cell c;
    c.bg = cur_.pen.bg;
    return c;
}

Line Terminal::blankLine() const {
    Line l;
    l.cells.assign(cols_, blank());
    return l;
}

void Terminal::resize(int cols, int rows) {
    cols = std::max(2, cols);
    rows = std::max(1, rows);
    if (cols == cols_ && rows == rows_) return;
    auto fitCols = [&](Line& l) {
        if ((int)l.cells.size() > cols) {
            l.cells.resize(cols);
            if (l.cells.back().width == 2) l.cells.back() = Cell{};   // a wide char cut in half
            l.wrapped = false;
        } else {
            l.cells.resize(cols, Cell{});
        }
    };
    cols_ = cols;
    // primary: shrinking keeps the cursor's line on screen (the lines above it go to the
    // scrollback); growing brings lines back from the scrollback
    auto fitRows = [&](std::vector<Line>& g, Cursor& c, bool keepHistory) {
        while ((int)g.size() > rows) {
            if (c.y > 0 && c.y >= rows) {
                if (keepHistory) history_.push_back(std::move(g.front()));
                g.erase(g.begin());
                c.y--;
            } else {
                g.pop_back();
            }
        }
        while ((int)g.size() < rows) {
            if (keepHistory && !history_.empty()) {
                g.insert(g.begin(), std::move(history_.back()));
                history_.pop_back();
                c.y++;
            } else {
                g.push_back(Line{});
            }
        }
    };
    Cursor& primaryCur = alt_ ? saved_ : cur_;   // while in the alternate screen, the primary's cursor is saved
    if (alt_) {
        // the primary screen's cursor was saved on entering: keep it in range
        fitRows(grid_, saved_, true);
        fitRows(altGrid_, cur_, false);
    } else {
        fitRows(grid_, cur_, true);
        fitRows(altGrid_, savedAlt_, false);
    }
    (void)primaryCur;
    for (Line& l : grid_) fitCols(l);
    for (Line& l : altGrid_) fitCols(l);
    for (Line& l : history_) fitCols(l);
    while (history_.size() > maxHistory_) {
        history_.pop_front();
        dropped_++;
    }
    rows_ = rows;
    top_ = 0;
    bot_ = rows_ - 1;
    tabs_.assign(cols_, false);
    for (int x = 8; x < cols_; x += 8) tabs_[x] = true;
    for (Cursor* c : {&cur_, &saved_, &savedAlt_}) {
        c->x = std::clamp(c->x, 0, cols_ - 1);
        c->y = std::clamp(c->y, 0, rows_ - 1);
        c->pendingWrap = false;
    }
    touch();
}

void Terminal::clearScrollback() {
    dropped_ += (int64_t)history_.size();
    history_.clear();
    touch();
}

const Line& Terminal::visible(int row, int offset) const {
    static const Line empty;
    const std::vector<Line>& g = grid();
    int hist = (int)historySize();
    offset = std::clamp(offset, 0, hist);
    int i = row - offset;   // < 0: in the scrollback
    if (i >= 0) return i < (int)g.size() ? g[i] : empty;
    int h = hist + i;
    return h >= 0 ? history_[h] : empty;
}

const Line* Terminal::line(int64_t abs) const {
    int64_t i = abs - dropped_;
    if (i < 0) return nullptr;
    if (!alt_ && i < (int64_t)history_.size()) return &history_[i];
    i -= (int64_t)historySize();
    const std::vector<Line>& g = grid();
    return i < (int64_t)g.size() ? &g[i] : nullptr;
}

std::u32string Terminal::cluster(char32_t ch) const {
    if (ch & kClusterBit) {
        uint32_t id = ch & ~kClusterBit;
        return id < clusters_.size() ? clusters_[id] : std::u32string();
    }
    return std::u32string(1, ch);
}

char32_t Terminal::addMark(char32_t base, char32_t mark) {
    std::u32string s = cluster(base);
    if (s.size() >= 12) return base;   // enough
    s += mark;
    auto it = clusterIds_.find(s);
    if (it != clusterIds_.end()) return kClusterBit | it->second;
    if (clusters_.size() >= 65536) return base;
    uint32_t id = (uint32_t)clusters_.size();
    clusters_.push_back(s);
    clusterIds_[s] = id;
    return kClusterBit | id;
}

Rgb Terminal::indexed(int i, const Rgb* p) {
    if (i < 16) return p[i];
    if (i < 232) {
        int v = i - 16;
        auto lvl = [](int k) { return (uint8_t)(k ? 55 + k * 40 : 0); };
        return {lvl(v / 36), lvl((v / 6) % 6), lvl(v % 6)};
    }
    uint8_t g = (uint8_t)(8 + (i - 232) * 10);
    return {g, g, g};
}

// ------------------------------------------------------------------ parsing

void Terminal::feed(const char* data, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char b = (unsigned char)data[i];
        char32_t cp;
        // UTF-8 (only in the ground and string states: escape sequences are ASCII)
        if (utf8left_ > 0) {
            if ((b & 0xC0) == 0x80) {
                utf8cp_ = (utf8cp_ << 6) | (b & 0x3F);
                if (--utf8left_ > 0) continue;
                cp = utf8cp_;
            } else {
                utf8left_ = 0;
                put(0xFFFD);
                cp = b;   // and handle this byte as new
                if (b >= 0x80) { i--; continue; }
            }
        } else if (b >= 0xC2 && b <= 0xF4) {
            utf8left_ = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : 1;
            utf8cp_ = b & (b >= 0xF0 ? 0x07 : b >= 0xE0 ? 0x0F : 0x1F);
            continue;
        } else if (b >= 0x80) {
            cp = b >= 0xA0 ? 0xFFFD : b;   // C1 controls (0x80..0x9f) as such
        } else {
            cp = b;
        }

        // anywhere: CAN / SUB cancel, ESC starts over (except inside strings, where it may be ST)
        if (cp == 0x18 || cp == 0x1a) { state_ = State::Ground; continue; }
        if (cp == 0x1b && state_ != State::Osc && state_ != State::Str) {
            state_ = State::Escape;
            inter_.clear();
            continue;
        }
        switch (state_) {
        case State::Ground:
            if (cp < 0x20 || cp == 0x7f) control(cp);
            else if (cp >= 0x80 && cp < 0xa0) {
                if (cp == 0x9b) { state_ = State::Csi; params_.clear(); inter_.clear(); }
                else if (cp == 0x9d) { state_ = State::Osc; osc_.clear(); }
            } else put(cp);
            break;
        case State::Escape:
            if (cp == '[') { state_ = State::Csi; params_.clear(); inter_.clear(); }
            else if (cp == ']') { state_ = State::Osc; osc_.clear(); }
            else if (cp == 'P' || cp == 'X' || cp == '^' || cp == '_') state_ = State::Str;   // DCS SOS PM APC: ignored
            else if (cp >= 0x20 && cp <= 0x2f) { inter_ += (char)cp; state_ = State::EscInter; }
            else if (cp < 0x20) control(cp);
            else { escDispatch((char)cp); if (state_ == State::Escape) state_ = State::Ground; }
            break;
        case State::EscInter:
            if (cp >= 0x20 && cp <= 0x2f) inter_ += (char)cp;
            else if (cp < 0x20) control(cp);
            else { escDispatch((char)cp); state_ = State::Ground; }
            break;
        case State::Csi:
            if (cp >= '0' && cp <= '9') {
                if (params_.empty()) params_.push_back({0});
                int& v = params_.back().back();
                v = std::min(v * 10 + (int)(cp - '0'), 99999);
            } else if (cp == ';') {
                if (params_.empty()) params_.push_back({0});
                params_.push_back({0});
            } else if (cp == ':') {
                if (params_.empty()) params_.push_back({0});
                params_.back().push_back(0);
            } else if (cp >= 0x3c && cp <= 0x3f) {
                inter_ += (char)cp;   // private marker
            } else if (cp >= 0x20 && cp <= 0x2f) {
                inter_ += (char)cp;
            } else if (cp >= 0x40 && cp <= 0x7e) {
                csiDispatch((char)cp);
                state_ = State::Ground;
            } else if (cp < 0x20) {
                control(cp);
            }
            break;
        case State::Osc:
            if (cp == 0x07 || cp == 0x9c) { oscDispatch(); state_ = State::Ground; }
            else if (cp == 0x1b) state_ = State::OscEsc;
            else if (osc_.size() < 100000) appendUtf8(osc_, cp);
            break;
        case State::OscEsc:
            if (cp == '\\') { oscDispatch(); state_ = State::Ground; }
            else { state_ = State::Escape; inter_.clear(); i--; }   // not ST: an escape sequence (re-read the byte)
            break;
        case State::Str:
            if (cp == 0x9c || cp == 0x07) state_ = State::Ground;
            else if (cp == 0x1b) state_ = State::StrEsc;
            break;
        case State::StrEsc:
            state_ = cp == '\\' ? State::Ground : State::Str;
            break;
        }
    }
}

int Terminal::param(size_t i, int def) const {
    if (i >= params_.size() || params_[i].empty()) return def;
    int v = params_[i][0];
    return v == 0 ? def : v;
}

void Terminal::control(char32_t c) {
    switch (c) {
    case 0x07: bell_ = true; touch(); break;
    case 0x08:   // BS
        if (cur_.pendingWrap) cur_.pendingWrap = false;
        else if (cx_ > 0) cx_--;
        touch();
        break;
    case 0x09: {   // HT
        int x = cx_ + 1;
        while (x < cols_ - 1 && !tabs_[x]) x++;
        cx_ = std::min(x, cols_ - 1);
        touch();
        break;
    }
    case 0x0a: case 0x0b: case 0x0c:
        lineFeed();
        if (newlineMode_) cx_ = 0;
        break;
    case 0x0d: cx_ = 0; cur_.pendingWrap = false; touch(); break;
    case 0x0e: cur_.charset = 1; break;   // SO
    case 0x0f: cur_.charset = 0; break;   // SI
    case 0x84: lineFeed(); break;                       // IND
    case 0x85: lineFeed(); cx_ = 0; break;              // NEL
    case 0x88: if (cx_ < cols_) tabs_[cx_] = true; break;   // HTS
    case 0x8d: reverseIndex(); break;                   // RI
    default: break;
    }
}

void Terminal::fixWide(Line& l, int x) {
    if (x < 0 || x >= (int)l.cells.size()) return;
    Cell& c = l.cells[x];
    if (c.width == 0 && x > 0) {   // the right half: the left one goes too
        l.cells[x - 1] = blank();
        c = blank();
    } else if (c.width == 2 && x + 1 < (int)l.cells.size()) {
        l.cells[x + 1] = blank();
        c = blank();
    }
}

void Terminal::put(char32_t cp) {
    if (cur_.g[cur_.charset]) cp = decGraphics(cp);
    int w = charWidth(cp);
    std::vector<Line>& g = grid();
    // emoji sequences are one character: what follows a ZWJ (👨‍👩‍👧), a skin tone (👍🏽), a flag's second
    // regional indicator (🇹🇭) join the emoji before them
    if (cp >= 0x80) {
        int x = cur_.pendingWrap ? cx_ : cx_ - 1;
        if (x >= 0 && x < cols_) {
            Line& l = g[cy_];
            if (l.cells[x].width == 0 && x > 0) x--;
            std::u32string prev = cluster(l.cells[x].ch);
            auto isRI = [](char32_t c) { return c >= 0x1F1E6 && c <= 0x1F1FF; };
            bool join = !prev.empty() && prev[0] >= 0x80 &&
                        (prev.back() == 0x200D || (cp >= 0x1F3FB && cp <= 0x1F3FF) ||
                         (isRI(cp) && prev.size() == 1 && isRI(prev[0])));
            if (join) {
                l.cells[x].ch = addMark(l.cells[x].ch, cp);
                touch();
                return;
            }
        }
    }
    if (w == 0) {   // a combining mark: onto the character before the cursor
        int x = cur_.pendingWrap ? cx_ : cx_ - 1;
        Line& l = g[cy_];
        if (x >= 0 && x < cols_) {
            if (l.cells[x].width == 0 && x > 0) x--;
            l.cells[x].ch = addMark(l.cells[x].ch, cp);
            touch();
        }
        return;
    }
    if (cur_.pendingWrap) {
        if (autowrap_) {
            g[cy_].wrapped = true;
            lineFeed();
            cx_ = 0;
        }
        cur_.pendingWrap = false;
    }
    if (w == 2 && cx_ == cols_ - 1) {   // no room for both halves: wrap first
        if (autowrap_) {
            g[cy_].cells[cx_] = blank();
            g[cy_].wrapped = true;
            lineFeed();
            cx_ = 0;
        } else {
            w = 1;
        }
    }
    Line& l = g[cy_];
    if (insert_) {
        for (int k = 0; k < w; k++) {
            l.cells.insert(l.cells.begin() + cx_, blank());
            l.cells.pop_back();
        }
        if (l.cells.back().width == 2) l.cells.back() = blank();
    }
    fixWide(l, cx_);
    if (w == 2) fixWide(l, cx_ + 1);
    Cell c = cur_.pen;
    c.ch = cp;
    c.width = (uint8_t)w;
    l.cells[cx_] = c;
    if (w == 2) {
        Cell r = cur_.pen;
        r.ch = ' ';
        r.width = 0;
        l.cells[cx_ + 1] = r;
    }
    lastPrinted_ = cp;
    if (cx_ + w >= cols_) {
        cx_ = cols_ - 1;
        cur_.pendingWrap = autowrap_;
        if (w == 2) cx_ = cols_ - 1;
    } else {
        cx_ += w;
    }
    touch();
}

void Terminal::scrollUp(int top, int bot, int n) {
    std::vector<Line>& g = grid();
    n = std::min(n, bot - top + 1);
    if (n <= 0) return;
    for (int k = 0; k < n; k++) {
        if (top == 0 && !alt_) {   // off the top of the screen: into the scrollback
            history_.push_back(std::move(g[top]));
            if (history_.size() > maxHistory_) {
                history_.pop_front();
                dropped_++;
            }
        }
        g.erase(g.begin() + top);
        g.insert(g.begin() + bot, blankLine());
    }
    touch();
}

void Terminal::scrollDown(int top, int bot, int n) {
    std::vector<Line>& g = grid();
    n = std::min(n, bot - top + 1);
    for (int k = 0; k < n; k++) {
        g.erase(g.begin() + bot);
        g.insert(g.begin() + top, blankLine());
    }
    touch();
}

void Terminal::lineFeed() {
    cur_.pendingWrap = false;
    if (cy_ == bot_) scrollUp(top_, bot_, 1);
    else if (cy_ < rows_ - 1) cy_++;
    touch();
}

void Terminal::reverseIndex() {
    cur_.pendingWrap = false;
    if (cy_ == top_) scrollDown(top_, bot_, 1);
    else if (cy_ > 0) cy_--;
    touch();
}

void Terminal::eraseCells(int y, int x0, int x1) {
    Line& l = grid()[y];
    x0 = std::clamp(x0, 0, cols_);
    x1 = std::clamp(x1, 0, cols_);
    if (x0 >= x1) return;
    fixWide(l, x0);
    fixWide(l, x1 - 1);
    for (int x = x0; x < x1; x++) l.cells[x] = blank();
    if (x1 == cols_) l.wrapped = false;
    touch();
}

void Terminal::moveTo(int x, int y) {
    if (cur_.origin) y += top_;
    cx_ = std::clamp(x, 0, cols_ - 1);
    cy_ = cur_.origin ? std::clamp(y, top_, bot_) : std::clamp(y, 0, rows_ - 1);
    cur_.pendingWrap = false;
    touch();
}

void Terminal::clampCursor() {
    cx_ = std::clamp(cx_, 0, cols_ - 1);
    cy_ = std::clamp(cy_, 0, rows_ - 1);
}

void Terminal::saveCursor() { (alt_ ? savedAlt_ : saved_) = cur_; }

void Terminal::restoreCursor() {
    cur_ = alt_ ? savedAlt_ : saved_;
    clampCursor();
    touch();
}

void Terminal::enterAlt(bool clear) {
    if (alt_) return;
    alt_ = true;
    if (clear) altGrid_.assign(rows_, blankLine());
    touch();
}

void Terminal::leaveAlt() {
    if (!alt_) return;
    alt_ = false;
    touch();
}

void Terminal::escDispatch(char f) {
    if (!inter_.empty()) {
        char i0 = inter_[0];
        if (i0 == '(' || i0 == ')') {   // designate G0 / G1
            cur_.g[i0 == ')'] = f == '0';
        } else if (i0 == '#' && f == '8') {   // DECALN: fill with E
            for (Line& l : grid())
                for (Cell& c : l.cells) { c = Cell{}; c.ch = 'E'; }
            touch();
        }
        return;
    }
    switch (f) {
    case '7': saveCursor(); break;
    case '8': restoreCursor(); break;
    case 'D': lineFeed(); break;
    case 'E': lineFeed(); cx_ = 0; break;
    case 'H': if (cx_ < cols_) tabs_[cx_] = true; break;
    case 'M': reverseIndex(); break;
    case 'c': reset(); break;
    case '=': appKeypad_ = true; break;
    case '>': appKeypad_ = false; break;
    case '\\': break;   // a lone ST
    default: break;
    }
}

void Terminal::csiDispatch(char f) {
    char priv = 0;
    std::string inter;
    for (char c : inter_) {
        if (c >= 0x3c && c <= 0x3f) priv = c;
        else inter += c;
    }
    int n = param(0, 1);
    std::vector<Line>& g = grid();
    if (!inter.empty()) {
        if (inter == " " && f == 'q') {   // DECSCUSR
            int s = param(0, 0);
            cursorShape_ = s <= 2 ? CursorShape::Block : s <= 4 ? CursorShape::Underline : CursorShape::Beam;
            cursorBlink_ = s == 0 || s % 2 == 1;
            touch();
        } else if (inter == "!" && f == 'p') {   // DECSTR: soft reset
            cursorVisible_ = true;
            insert_ = cur_.origin = false;
            autowrap_ = true;
            top_ = 0;
            bot_ = rows_ - 1;
            cur_.pen = Cell{};
            appCursor_ = appKeypad_ = false;
            touch();
        } else if (inter == "$" && f == 'p' && reply) {   // DECRQM: report a mode as not recognised / set / reset
            int m = param(0, 0), v = 0;
            if (priv == '?') {
                switch (m) {
                case 1: v = appCursor_ ? 1 : 2; break;
                case 7: v = autowrap_ ? 1 : 2; break;
                case 25: v = cursorVisible_ ? 1 : 2; break;
                case 1049: case 1047: case 47: v = alt_ ? 1 : 2; break;
                case 2004: v = bracketedPaste_ ? 1 : 2; break;
                case 1004: v = focusEvents_ ? 1 : 2; break;
                case 1006: v = mouseSgr_ ? 1 : 2; break;
                case 2026: v = 2; break;
                default: v = 0;
                }
            }
            reply("\x1b[" + std::string(priv == '?' ? "?" : "") + std::to_string(m) + ";" + std::to_string(v) + "$y");
        }
        return;
    }
    switch (f) {
    case '@': {   // ICH
        Line& l = g[cy_];
        n = std::min(n, cols_ - cx_);
        fixWide(l, cx_);
        for (int k = 0; k < n; k++) {
            l.cells.insert(l.cells.begin() + cx_, blank());
            l.cells.pop_back();
        }
        if (l.cells.back().width == 2) l.cells.back() = blank();
        cur_.pendingWrap = false;
        touch();
        break;
    }
    case 'A': cy_ = std::max(cy_ >= top_ ? top_ : 0, cy_ - n); cur_.pendingWrap = false; touch(); break;
    case 'B': case 'e': cy_ = std::min(cy_ <= bot_ ? bot_ : rows_ - 1, cy_ + n); cur_.pendingWrap = false; touch(); break;
    case 'C': case 'a': cx_ = std::min(cols_ - 1, cx_ + n); cur_.pendingWrap = false; touch(); break;
    case 'D': cx_ = std::max(0, cx_ - n); cur_.pendingWrap = false; touch(); break;
    case 'E': cy_ = std::min(cy_ <= bot_ ? bot_ : rows_ - 1, cy_ + n); cx_ = 0; cur_.pendingWrap = false; touch(); break;
    case 'F': cy_ = std::max(cy_ >= top_ ? top_ : 0, cy_ - n); cx_ = 0; cur_.pendingWrap = false; touch(); break;
    case 'G': case '`': cx_ = std::clamp(n - 1, 0, cols_ - 1); cur_.pendingWrap = false; touch(); break;
    case 'H': case 'f': moveTo(param(1, 1) - 1, param(0, 1) - 1); break;
    case 'I':
        for (int k = 0; k < n; k++) control(0x09);
        break;
    case 'Z':   // CBT
        for (int k = 0; k < n && cx_ > 0; k++) {
            int x = cx_ - 1;
            while (x > 0 && !tabs_[x]) x--;
            cx_ = x;
        }
        touch();
        break;
    case 'J': {
        int m = param(0, 0);
        if (m == 0) {
            eraseCells(cy_, cx_, cols_);
            for (int y = cy_ + 1; y < rows_; y++) eraseCells(y, 0, cols_);
        } else if (m == 1) {
            for (int y = 0; y < cy_; y++) eraseCells(y, 0, cols_);
            eraseCells(cy_, 0, cx_ + 1);
        } else if (m == 2) {
            for (int y = 0; y < rows_; y++) eraseCells(y, 0, cols_);
        } else if (m == 3) {
            clearScrollback();
        }
        break;
    }
    case 'K': {
        int m = param(0, 0);
        if (m == 0) eraseCells(cy_, cx_, cols_);
        else if (m == 1) eraseCells(cy_, 0, cx_ + 1);
        else if (m == 2) eraseCells(cy_, 0, cols_);
        break;
    }
    case 'L':   // IL
        if (cy_ >= top_ && cy_ <= bot_) { scrollDown(cy_, bot_, n); cx_ = 0; }
        break;
    case 'M':   // DL
        if (cy_ >= top_ && cy_ <= bot_) {
            n = std::min(n, bot_ - cy_ + 1);
            for (int k = 0; k < n; k++) {
                g.erase(g.begin() + cy_);
                g.insert(g.begin() + bot_, blankLine());
            }
            cx_ = 0;
            touch();
        }
        break;
    case 'P': {   // DCH
        Line& l = g[cy_];
        n = std::min(n, cols_ - cx_);
        fixWide(l, cx_);
        if (cx_ + n < cols_) fixWide(l, cx_ + n);
        l.cells.erase(l.cells.begin() + cx_, l.cells.begin() + cx_ + n);
        l.cells.resize(cols_, blank());
        cur_.pendingWrap = false;
        touch();
        break;
    }
    case 'S': if (!priv) scrollUp(top_, bot_, n); break;
    case 'T': if (!priv && params_.size() <= 1) scrollDown(top_, bot_, n); break;
    case 'X': eraseCells(cy_, cx_, cx_ + n); break;
    case 'b':   // REP
        if (lastPrinted_)
            for (int k = 0; k < std::min(n, 65535); k++) put(lastPrinted_);
        break;
    case 'c':
        if (!reply) break;
        if (priv == '>') reply("\x1b[>1;10;0c");      // DA2: a VT220-ish, version 10
        else if (!priv) reply("\x1b[?62;22c");        // DA1: VT220 with ANSI colour
        break;
    case 'd': cy_ = std::clamp(n - 1 + (cur_.origin ? top_ : 0), 0, rows_ - 1); cur_.pendingWrap = false; touch(); break;
    case 'g': {
        int m = param(0, 0);
        if (m == 0 && cx_ < cols_) tabs_[cx_] = false;
        else if (m == 3) std::fill(tabs_.begin(), tabs_.end(), false);
        break;
    }
    case 'h': case 'l':
        if (params_.empty()) break;
        for (auto& p : params_) setMode(p.empty() ? 0 : p[0], priv == '?', f == 'h');
        break;
    case 'm':
        if (!priv) sgr();
        break;
    case 'n':
        if (!reply) break;
        if (param(0, 0) == 5) reply("\x1b[0n");
        else if (param(0, 0) == 6) {
            int y = cy_ - (cur_.origin ? top_ : 0);
            reply("\x1b[" + std::string(priv == '?' ? "?" : "") + std::to_string(y + 1) + ";" + std::to_string(cx_ + 1) + "R");
        }
        break;
    case 'r':
        if (!priv) {
            int t = param(0, 1) - 1, b = param(1, rows_) - 1;
            if (t < b && b < rows_) {
                top_ = t;
                bot_ = b;
                moveTo(0, 0);
            }
        }
        break;
    case 's': if (!priv) saveCursor(); break;
    case 'u': if (!priv) restoreCursor(); break;
    case 't':
        if (reply && param(0, 0) == 18) reply("\x1b[8;" + std::to_string(rows_) + ";" + std::to_string(cols_) + "t");
        break;
    default: break;
    }
}

void Terminal::setMode(int m, bool priv, bool on) {
    if (!priv) {
        if (m == 4) insert_ = on;
        else if (m == 20) newlineMode_ = on;
        return;
    }
    switch (m) {
    case 1: appCursor_ = on; break;
    case 5: reverseVideo_ = on; touch(); break;
    case 6: cur_.origin = on; moveTo(0, 0); break;
    case 7: autowrap_ = on; break;
    case 12: cursorBlink_ = on; break;
    case 25: cursorVisible_ = on; touch(); break;
    case 47: case 1047:
        if (on) enterAlt(m == 1047);
        else { if (m == 1047) altGrid_.assign(rows_, blankLine()); leaveAlt(); }
        break;
    case 1048: if (on) saveCursor(); else restoreCursor(); break;
    case 1049:
        if (on) {
            saved_ = cur_;
            enterAlt(true);
        } else {
            leaveAlt();
            cur_ = saved_;
            clampCursor();
            touch();
        }
        break;
    case 1000: mouseMode_ = on ? MouseMode::Click : MouseMode::Off; break;
    case 1002: mouseMode_ = on ? MouseMode::Drag : MouseMode::Off; break;
    case 1003: mouseMode_ = on ? MouseMode::Motion : MouseMode::Off; break;
    case 1004: focusEvents_ = on; break;
    case 1006: mouseSgr_ = on; break;
    case 2004: bracketedPaste_ = on; break;
    default: break;
    }
}

void Terminal::sgr() {
    Cell& p = cur_.pen;
    if (params_.empty()) {
        p.attrs = 0;
        p.fg = p.bg = Color{};
        return;
    }
    for (size_t i = 0; i < params_.size(); i++) {
        const std::vector<int>& sp = params_[i];
        int v = sp.empty() ? 0 : sp[0];
        // extended colours: 38;5;n  38;2;r;g;b  (or with colons: 38:5:n  38:2::r:g:b  38:2:r:g:b)
        auto extColor = [&](Color& dst) {
            if (sp.size() > 1) {
                if (sp[1] == 5 && sp.size() > 2) dst = Color::index(std::clamp(sp[2], 0, 255));
                else if (sp[1] == 2 && sp.size() >= 5) {
                    size_t o = sp.size() >= 6 ? 3 : 2;
                    dst = Color::rgb(sp[o] & 255, sp[o + 1] & 255, sp[o + 2] & 255);
                }
                return;
            }
            if (i + 1 >= params_.size()) return;
            int kind = params_[i + 1].empty() ? 0 : params_[i + 1][0];
            if (kind == 5 && i + 2 < params_.size()) {
                dst = Color::index(std::clamp(params_[i + 2][0], 0, 255));
                i += 2;
            } else if (kind == 2 && i + 4 < params_.size()) {
                dst = Color::rgb(params_[i + 2][0] & 255, params_[i + 3][0] & 255, params_[i + 4][0] & 255);
                i += 4;
            } else {
                i += 1;
            }
        };
        switch (v) {
        case 0: p.attrs = 0; p.fg = p.bg = Color{}; break;
        case 1: p.attrs |= AttrBold; break;
        case 2: p.attrs |= AttrDim; break;
        case 3: p.attrs |= AttrItalic; break;
        case 4:
            p.attrs &= ~(AttrUnderline | AttrDoubleUnderline);
            if (sp.size() < 2 || sp[1] != 0) p.attrs |= (sp.size() > 1 && sp[1] == 2) ? AttrDoubleUnderline : AttrUnderline;
            break;
        case 5: case 6: p.attrs |= AttrBlink; break;
        case 7: p.attrs |= AttrInverse; break;
        case 8: p.attrs |= AttrHidden; break;
        case 9: p.attrs |= AttrStrike; break;
        case 21: p.attrs |= AttrDoubleUnderline; break;
        case 22: p.attrs &= ~(AttrBold | AttrDim); break;
        case 23: p.attrs &= ~AttrItalic; break;
        case 24: p.attrs &= ~(AttrUnderline | AttrDoubleUnderline); break;
        case 25: p.attrs &= ~AttrBlink; break;
        case 27: p.attrs &= ~AttrInverse; break;
        case 28: p.attrs &= ~AttrHidden; break;
        case 29: p.attrs &= ~AttrStrike; break;
        case 38: extColor(p.fg); break;
        case 39: p.fg = Color{}; break;
        case 48: extColor(p.bg); break;
        case 49: p.bg = Color{}; break;
        case 58: { Color ignored; extColor(ignored); break; }   // underline colour
        default:
            if (v >= 30 && v <= 37) p.fg = Color::index(v - 30);
            else if (v >= 40 && v <= 47) p.bg = Color::index(v - 40);
            else if (v >= 90 && v <= 97) p.fg = Color::index(v - 90 + 8);
            else if (v >= 100 && v <= 107) p.bg = Color::index(v - 100 + 8);
            break;
        }
    }
}

void Terminal::oscDispatch() {
    size_t semi = osc_.find(';');
    int code = atoi(osc_.substr(0, semi).c_str());
    std::string arg = semi == std::string::npos ? "" : osc_.substr(semi + 1);
    switch (code) {
    case 0: case 2:
        if (arg.size() > 512) arg.resize(512);
        title_ = arg;
        touch();
        break;
    case 7: {   // file://host/path
        std::string p = arg;
        if (p.rfind("file://", 0) == 0) {
            size_t slash = p.find('/', 7);
            p = slash == std::string::npos ? "" : p.substr(slash);
        } else if (p.rfind("kitty-shell-cwd://", 0) == 0) {
            size_t slash = p.find('/', 18);
            p = slash == std::string::npos ? "" : p.substr(slash);
        }
        cwd_ = percentDecode(p);
        break;
    }
    case 4:   // 4;index;? : a palette colour
        if (reply) {
            size_t s2 = arg.find(';');
            if (s2 != std::string::npos && arg.substr(s2 + 1) == "?") {
                int idx = std::clamp(atoi(arg.substr(0, s2).c_str()), 0, 255);
                reply("\x1b]4;" + std::to_string(idx) + ";" + oscRgb(indexed(idx, palette)) + "\x1b\\");
            }
        }
        break;
    case 10: case 11: case 12:
        if (reply && arg == "?") reply("\x1b]" + std::to_string(code) + ";" + oscRgb(code == 10 ? defaultFg : code == 11 ? defaultBg : cursorColor) + "\x1b\\");
        break;
    case 52: {   // 52;c;base64 : set the clipboard (reading it is not offered)
        size_t s2 = arg.find(';');
        std::string data = s2 == std::string::npos ? "" : arg.substr(s2 + 1);
        if (setClipboard && data != "?") setClipboard(base64Decode(data));
        break;
    }
    default: break;
    }
}

// ------------------------------------------------------------------ input

std::string Terminal::encodeKey(uint32_t ks, uint32_t utf32, bool ctrl, bool alt, bool shift) const {
    int mods = 1 + (shift ? 1 : 0) + (alt ? 2 : 0) + (ctrl ? 4 : 0);
    auto csi = [&](const char* final, const char* num = "1") {
        if (mods == 1) return std::string("\x1b[") + (strcmp(num, "1") ? num : "") + final;
        return std::string("\x1b[") + num + ";" + std::to_string(mods) + final;
    };
    auto ss3OrCsi = [&](char final) {
        if (mods == 1) return std::string(appCursor_ ? "\x1bO" : "\x1b[") + final;
        return "\x1b[1;" + std::to_string(mods) + final;
    };
    auto tilde = [&](int num) {
        if (mods == 1) return "\x1b[" + std::to_string(num) + "~";
        return "\x1b[" + std::to_string(num) + ";" + std::to_string(mods) + "~";
    };
    switch (ks) {
    case XKB_KEY_Up: return ss3OrCsi('A');
    case XKB_KEY_Down: return ss3OrCsi('B');
    case XKB_KEY_Right: return ss3OrCsi('C');
    case XKB_KEY_Left: return ss3OrCsi('D');
    case XKB_KEY_Home: case XKB_KEY_KP_Home: return ss3OrCsi('H');
    case XKB_KEY_End: case XKB_KEY_KP_End: return ss3OrCsi('F');
    case XKB_KEY_Insert: case XKB_KEY_KP_Insert: return tilde(2);
    case XKB_KEY_Delete: case XKB_KEY_KP_Delete: return tilde(3);
    case XKB_KEY_Page_Up: case XKB_KEY_KP_Page_Up: return tilde(5);
    case XKB_KEY_Page_Down: case XKB_KEY_KP_Page_Down: return tilde(6);
    case XKB_KEY_F1: return mods == 1 ? "\x1bOP" : csi("P");
    case XKB_KEY_F2: return mods == 1 ? "\x1bOQ" : csi("Q");
    case XKB_KEY_F3: return mods == 1 ? "\x1bOR" : csi("R");
    case XKB_KEY_F4: return mods == 1 ? "\x1bOS" : csi("S");
    case XKB_KEY_F5: return tilde(15);
    case XKB_KEY_F6: return tilde(17);
    case XKB_KEY_F7: return tilde(18);
    case XKB_KEY_F8: return tilde(19);
    case XKB_KEY_F9: return tilde(20);
    case XKB_KEY_F10: return tilde(21);
    case XKB_KEY_F11: return tilde(23);
    case XKB_KEY_F12: return tilde(24);
    case XKB_KEY_BackSpace: return std::string(alt ? "\x1b" : "") + (ctrl ? "\x08" : "\x7f");
    case XKB_KEY_Tab: case XKB_KEY_KP_Tab: return shift ? "\x1b[Z" : std::string(alt ? "\x1b" : "") + "\t";
    case XKB_KEY_ISO_Left_Tab: return "\x1b[Z";
    case XKB_KEY_Return: return std::string(alt ? "\x1b" : "") + (newlineMode_ ? "\r\n" : "\r");
    case XKB_KEY_KP_Enter: return appKeypad_ ? "\x1bOM" : "\r";
    case XKB_KEY_Escape: return std::string(alt ? "\x1b" : "") + "\x1b";
    default: break;
    }
    if (appKeypad_ && ks >= XKB_KEY_KP_0 && ks <= XKB_KEY_KP_9) return std::string("\x1bO") + (char)('p' + (ks - XKB_KEY_KP_0));
    std::string out;
    if (ctrl) {
        // Ctrl + a letter / @[\]^_ / space / ? : the C0 control
        uint32_t c = utf32;
        if (ks >= XKB_KEY_a && ks <= XKB_KEY_z) c = 'a' + (ks - XKB_KEY_a);
        else if (ks >= XKB_KEY_A && ks <= XKB_KEY_Z) c = 'a' + (ks - XKB_KEY_A);
        char ctl = 0;
        if (c >= 'a' && c <= 'z') ctl = (char)(c - 'a' + 1);
        else if (c >= '@' && c <= '_') ctl = (char)(c - '@');
        else if (c == ' ' || c == '2' || ks == XKB_KEY_space) ctl = 0, out = std::string(1, '\0');
        else if (c == '/' || c == '7') ctl = 0x1f;
        else if (c == '3') ctl = 0x1b;
        else if (c == '4') ctl = 0x1c;
        else if (c == '5') ctl = 0x1d;
        else if (c == '6') ctl = 0x1e;
        else if (c == '8' || c == '?') ctl = 0x7f;
        if (ctl) out = std::string(1, ctl);
        if (!out.empty()) return alt ? "\x1b" + out : out;
    }
    if (utf32 >= 0x20 && utf32 != 0x7f) {
        appendUtf8(out, utf32);
        return alt ? "\x1b" + out : out;
    }
    if (utf32 > 0 && utf32 < 0x20) {   // xkb already made a control character
        out = std::string(1, (char)utf32);
        return alt ? "\x1b" + out : out;
    }
    return "";
}

std::string Terminal::encodeMouse(int button, int col, int row, bool press, bool motion, bool shift, bool alt, bool ctrl) const {
    if (mouseMode_ == MouseMode::Off) return "";
    if (motion) {
        if (mouseMode_ == MouseMode::Click) return "";
        if (mouseMode_ == MouseMode::Drag && button < 0) return "";
    }
    int b = button < 0 ? 3 : button;
    if (motion) b += 32;
    if (shift) b += 4;
    if (alt) b += 8;
    if (ctrl) b += 16;
    col = std::clamp(col, 0, cols_ - 1) + 1;
    row = std::clamp(row, 0, rows_ - 1) + 1;
    if (mouseSgr_)
        return "\x1b[<" + std::to_string(b) + ";" + std::to_string(col) + ";" + std::to_string(row) + (press || motion ? "M" : "m");
    if (!press && !motion) b = 3 + (b & ~3 & ~64);   // X10: a release is button 3
    if (col > 223 || row > 223) return "";
    std::string s = "\x1b[M";
    s += (char)(32 + b);
    s += (char)(32 + col);
    s += (char)(32 + row);
    return s;
}

std::string Terminal::encodePaste(const std::string& text) const {
    std::string t;
    t.reserve(text.size());
    for (size_t i = 0; i < text.size(); i++) {   // newlines as Return; no smuggled end-of-paste
        if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') continue;
        t += text[i] == '\n' ? '\r' : text[i];
    }
    if (!bracketedPaste_) return t;
    size_t p;
    while ((p = t.find("\x1b[201~")) != std::string::npos) t.erase(p, 6);
    return "\x1b[200~" + t + "\x1b[201~";
}

} // namespace term
