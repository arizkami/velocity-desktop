#include "common.h"
#include "ops.h"
#include "sphere/appindex.h"
#include "sphere/sysinfo.h"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <cmath>
#include <ctime>
#include <sys/stat.h>

namespace finder {

using namespace sphere;

FileEntry entryFor(const std::string& path) {
    FileEntry e;
    e.path = path;
    e.name = files::baseName(path);
    struct stat st;
    if (stat(path.c_str(), &st) == 0) {
        e.dir = S_ISDIR(st.st_mode);
        e.size = e.dir ? 0 : (uintmax_t)st.st_size;
        e.mtime = st.st_mtime;
    }
    e.type = files::contentType(path, e.dir);
    return e;
}

std::string dateOf(long long t) {
    if (t <= 0) return "--";
    time_t tt = (time_t)t, nowt = time(nullptr);
    tm a{}, b{};
    localtime_r(&tt, &a);
    localtime_r(&nowt, &b);
    std::string hm = i18n::strftime("%H:%M", a);
    long days = (long)(b.tm_year - a.tm_year) * 366 + (b.tm_yday - a.tm_yday);
    if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) return trf("Today at %1", hm);
    if (days == 1) return trf("Yesterday at %1", hm);
    return i18n::strftime(tr("%b %-d, %Y at %H:%M"), a);
}

std::string longDate(long long t) {
    if (t <= 0) return "--";
    time_t tt = (time_t)t;
    tm a{};
    localtime_r(&tt, &a);
    return i18n::strftime(tr("%A, %B %-d, %Y at %H:%M"), a);
}

std::string humanBytes(uintmax_t b) {
    if (b == 0) return tr("Zero bytes");
    if (b < 1000) return trn("%1 byte", "%1 bytes", (long long)b);
    char buf[32];
    double v = (double)b;
    const char* units[] = {"bytes", "KB", "MB", "GB", "TB"};
    int u = 0;
    while (v >= 1000 && u < 4) { v /= 1000; u++; }
    snprintf(buf, sizeof buf, "%.1f %s", v, units[u]);
    return buf;
}

std::string placeName(const std::string& path) {
    static const std::string home = sysinfo::homeDir();
    if (path == kAppsPlace) return tr("Applications");
    if (path == files::trashFiles()) return tr("Trash");
    if (path == "/") return "Sphere HD";   // the disk's name, as "Macintosh HD"
    if (files::parentOf(path) == home) {
        // the folders on disk keep their English names; the sidebar and titles say them in the user's language
        static const char* const known[] = {N_("Desktop"), N_("Documents"), N_("Downloads"), N_("Music"),
                                            N_("Pictures"), N_("Videos")};
        std::string n = files::baseName(path);
        for (const char* k : known)
            if (n == k) return tr(k);
    }
    std::string n = files::baseName(path);
    return n.empty() ? path : n;
}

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

std::string tilde(const std::string& p) {
    static const std::string home = sysinfo::homeDir();
    return p.rfind(home, 0) == 0 ? "~" + p.substr(home.size()) : p;
}

bool isText(const FileEntry& e) {
    if (e.dir || e.app >= 0 || e.size > 4 * 1024 * 1024) return false;
    const std::string& t = e.type;
    if (t.rfind("text/", 0) == 0) return true;
    for (const char* k : {"application/json", "application/xml", "application/javascript", "application/x-shellscript",
                          "application/x-desktop", "application/toml", "application/x-yaml", "application/sql",
                          "application/x-perl", "application/x-ruby", "application/x-php", "application/x-python"})
        if (t == k) return true;
    return false;
}

// ---------------------------------------------------------------- TextEdit
void TextEdit::set(const std::string& t, size_t selFrom, size_t selTo) {
    text = t;
    anchor = std::min(selFrom, t.size());
    caret = std::min(selTo, t.size());
}

size_t TextEdit::prev(size_t i) const {
    if (i == 0) return 0;
    do i--; while (i > 0 && ((unsigned char)text[i] & 0xC0) == 0x80);
    return i;
}

size_t TextEdit::next(size_t i) const {
    if (i >= text.size()) return text.size();
    do i++; while (i < text.size() && ((unsigned char)text[i] & 0xC0) == 0x80);
    return i;
}

void TextEdit::replace(const std::string& s) {
    size_t x = a();
    text.replace(x, b() - x, s);
    caret = anchor = x + s.size();
}

bool TextEdit::key(const platform::InputEvent& e) {
    bool cmd = e.ctrl || e.super;
    auto moveTo = [&](size_t i) {
        caret = i;
        if (!e.shift) anchor = i;
    };
    switch (e.keysym) {
    case XKB_KEY_BackSpace:
        if (caret == anchor) anchor = cmd ? 0 : prev(caret);
        replace("");
        return true;
    case XKB_KEY_Delete:
        if (caret == anchor) anchor = cmd ? text.size() : next(caret);
        replace("");
        return true;
    case XKB_KEY_Left:
        if (cmd) moveTo(0);
        else if (caret != anchor && !e.shift) caret = anchor = a();
        else moveTo(prev(caret));
        return true;
    case XKB_KEY_Right:
        if (cmd) moveTo(text.size());
        else if (caret != anchor && !e.shift) caret = anchor = b();
        else moveTo(next(caret));
        return true;
    case XKB_KEY_Home: moveTo(0); return true;
    case XKB_KEY_End: moveTo(text.size()); return true;
    case XKB_KEY_a: case XKB_KEY_A:
        if (cmd) {
            anchor = 0;
            caret = text.size();
            return true;
        }
        break;
    }
    if (e.utf32 >= 0x20 && e.utf32 != 0x7F && !cmd) {
        replace(utf8(e.utf32));
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- FinderApp
FinderApp::FinderApp(int w, int h) : App(*findApp("files"), w, h) {}

void FinderApp::drawIcon(const FileEntry& e, const Rect& f, bool big, bool thumbs) {
    auto& R = r();
    float sc = R.scale();
    auto contain = [&](const gfx::Texture& t, const Rect& box) {
        float k = std::min(box.w / t.w, box.h / t.h);
        return Rect{box.cx() - t.w * k / 2, box.cy() - t.h * k / 2, t.w * k, t.h * k};
    };
    if (e.app >= 0) {
        const auto& all = apps::all();
        if (e.app < (int)all.size()) {
            const auto& a = all[e.app];
            if (!a.themeFile.empty())
                if (gfx::Texture t = themeIcon(a.themeFile)) {
                    R.image(f.inset(-f.w * 0.06f), t.id, 0);
                    return;
                }
            if (!a.iconPath.empty()) {
                int px = (int)std::ceil(f.w * sc);
                if (gfx::Texture t = R.loadImage(a.iconPath, px, px, true)) {
                    R.image(contain(t, f.inset(f.w * 0.06f)), t.id, 0);
                    return;
                }
            }
        }
        symbol(f.inset(f.w * 0.15f), "app", Color::white(0.7f), 115);
        return;
    }
    if (e.dir) {
        static const std::string home = sysinfo::homeDir();
        std::string file = "folder default";
        if (e.path == home) file = "folder home";
        else if (files::parentOf(e.path) == home) {
            static const std::pair<const char*, const char*> special[] = {
                {"Desktop", "folder desktop"}, {"Documents", "folder docs"}, {"Downloads", "folder downloads"},
                {"Music", "folder music"}, {"Pictures", "folder pictures"}, {"Videos", "folder videos"}, {"Games", "folder games"}};
            for (auto& [n, fl] : special)
                if (e.name == n) file = fl;
        }
        if (gfx::Texture t = themeIcon(file)) R.image(big ? f : f.inset(-1.5f), t.id, 0);
        else symbol(f.inset(big ? f.w * 0.1f : 0), "folder.fill", Color::rgb(100, 178, 255), 105);
        return;
    }
    // pictures show themselves
    if (thumbs && e.type.rfind("image/", 0) == 0 && e.type != "image/svg+xml") {
        int px = big ? (f.w * sc > 200 ? 512 : 256) : 64;
        if (gfx::Texture t = R.loadImageAsync(e.path, px, px, true)) {
            Rect box = contain(t, big ? f.inset(f.w * 0.06f) : f);
            if (big) R.shadow(box.offset(0, 1), 2, 4, Color::black(0.35f));
            R.image(box, t.id, big ? 2 : 1);
            if (big) R.rectBorder(box, 2, Color::black(0), 1.f, Color::white(0.25f));
            return;
        }
    }
    std::string icon = files::iconFile(e.type);
    if (!icon.empty()) {
        int px = (int)std::ceil(f.w * sc);
        if (gfx::Texture t = R.loadImage(icon, px, px, true)) {
            R.image(contain(t, f), t.id, 0);
            return;
        }
    }
    symbol(f.inset(big ? f.w * 0.18f : 1), "text.document", fg(0.8f), 106);
}

void FinderApp::drawField(const TextEdit& t, const Rect& f, float size, int align, float t0, bool active) {
    auto& R = r();
    using text::Regular;
    R.rect(f, 5, kField);
    R.rectBorder(f, 5, Color::black(0), active ? 2.f : 1.f, active ? kAccent : fg(0.14f));
    float tw = ts().measure(Regular, size, t.text);
    float x = align == 1 ? f.cx() - tw / 2 : f.x + 6;
    R.pushClip(f.inset(2));
    if (active) {
        float x0 = x + ts().measure(Regular, size, t.text.substr(0, t.a()));
        float x1 = x + ts().measure(Regular, size, t.text.substr(0, t.b()));
        if (x1 > x0) R.rect({x0, f.y + 3, x1 - x0, f.h - 6}, 2, Color{kAccent.r, kAccent.g, kAccent.b, 0.55f});
    }
    ts().drawIn(R, Regular, size, {x, f.y, tw + 4, f.h}, t.text, kInk, 0);
    if (active) {
        float xc = x + ts().measure(Regular, size, t.text.substr(0, t.caret));
        if (std::fmod(now() - t0, 1.f) < 0.55f) R.rect({xc, f.y + 3, 1.5f, f.h - 6}, 0, kInk);
    }
    R.popClip();
}

namespace {

uint32_t decode(const std::string& s, size_t i, size_t* next) {
    unsigned char c = (unsigned char)s[i];
    int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    if (i + n > s.size()) n = 1;
    uint32_t cp = n == 1 ? c : n == 2 ? (c & 0x1F) : n == 3 ? (c & 0x0F) : (c & 0x07);
    for (int k = 1; k < n; k++) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3F);
    *next = i + n;
    return cp;
}

bool isThai(uint32_t c) { return c >= 0x0E00 && c <= 0x0E7F; }

// may a line end between a and b?
bool canBreak(uint32_t a, uint32_t b) {
    if (!isThai(a) && !isThai(b)) return false;   // other scripts break at spaces
    // vowels, tone marks and ๆ belong to the letter before them
    if (b == 0x0E30 || b == 0x0E31 || (b >= 0x0E32 && b <= 0x0E3A) || (b >= 0x0E45 && b <= 0x0E4E)) return false;
    if (a >= 0x0E40 && a <= 0x0E44) return false;   // เ แ โ ใ ไ come before their letter
    if (a == 0x201C || a == '(' || a == '"') return false;   // opening quotes stay with what they open
    if (b == 0x201D || b == ')' || b == '"' || b == '.' || b == ',' || b == ':' || b == ';' || b == '?' || b == '!' ||
        b == 0x2026)
        return false;
    return true;
}

} // namespace

std::vector<std::string> FinderApp::wrapText(text::Font f, float size, const std::string& s, float maxW) {
    std::vector<std::string> lines;
    for (size_t p = 0; p <= s.size();) {
        size_t nl = s.find('\n', p);
        std::string rest = s.substr(p, nl == std::string::npos ? std::string::npos : nl - p);
        if (rest.empty()) lines.push_back("");
        while (!rest.empty()) {
            if (ts().measure(f, size, rest) <= maxW) {
                lines.push_back(rest);
                break;
            }
            // the longest start that fits, and the last places in it where a line may end
            size_t fit = 0, atSpace = 0, atSlash = 0, atLetter = 0;
            uint32_t prev = 0;
            for (size_t i = 0; i < rest.size();) {
                size_t j;
                uint32_t c = decode(rest, i, &j);
                if (i > 0 && c == ' ') atSpace = i;
                else if (i > 0 && prev == '/') atSlash = i;
                else if (i > 0 && canBreak(prev, c)) atLetter = i;
                if (ts().measure(f, size, std::string_view(rest).substr(0, j)) > maxW) break;
                fit = j;
                prev = c;
                i = j;
            }
            size_t cut = fit, word = std::max(atSpace, atSlash);
            if (word && (word * 2 > fit || !atLetter)) cut = word;   // a word boundary, unless it is too early
            else if (atLetter) cut = atLetter;
            if (cut == 0) decode(rest, 0, &cut);   // not even one letter fits: one anyway
            std::string line = rest.substr(0, cut);
            while (!line.empty() && line.back() == ' ') line.pop_back();
            lines.push_back(line);
            rest = rest.substr(cut);
            while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
        }
        if (nl == std::string::npos) break;
        p = nl + 1;
    }
    return lines;
}

} // namespace finder
