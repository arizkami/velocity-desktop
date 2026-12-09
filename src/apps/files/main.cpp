// sphere-files: the Finder-like file browser, as its own process/window.
//   sphere-files [PATH | downloads | trash]
#include "sphere/app.h"
#include "sphere/sysinfo.h"

#include <xkbcommon/xkbcommon-keysyms.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>

namespace fs = std::filesystem;
using namespace sphere;
using namespace text;

namespace {

struct FileEntry {
    std::string name;
    bool dir = false;
    uintmax_t size = 0;
    long long mtime = 0;
};

struct Place { const char* name; int icon; std::string path; bool header = false; const char* sym = ""; };

std::vector<Place> places() {
    std::string home = sysinfo::homeDir();
    return {
        // outline symbols in the accent colour, in WacOS's (Finder's) order
        {"Favorites", 0, "", true},
        {"Applications", 115, "/usr/share/applications", false, "list.bullet"},
        {"Desktop", 112, home + "/Desktop", false, "desktopcomputer"},
        {"Documents", 113, home + "/Documents", false, "document"},
        {"Downloads", 114, home + "/Downloads", false, "arrow.down.circle"},
        {"Pictures", 113, home + "/Pictures", false, "photo"},
        {"Music", 113, home + "/Music", false, "music.note"},
        {"Videos", 113, home + "/Videos", false, "film"},
        {"Home", 111, home, false, "house"},
        {"Locations", 0, "", true},
        {"Sphere HD", 116, "/", false, "internaldrive"},
        {"Network", 117, "/run/user", false, "network"},
    };
}

std::string kindOf(const FileEntry& e) {
    if (e.dir) return "Folder";
    auto dot = e.name.find_last_of('.');
    std::string ext = dot == std::string::npos ? "" : e.name.substr(dot + 1);
    for (auto& c : ext) c = (char)tolower(c);
    static const std::pair<const char*, const char*> kinds[] = {
        {"png", "PNG image"}, {"jpg", "JPEG image"}, {"jpeg", "JPEG image"}, {"gif", "GIF image"},
        {"svg", "SVG image"}, {"pdf", "PDF Document"}, {"txt", "Plain Text"}, {"md", "Markdown"},
        {"sh", "Shell Script"}, {"py", "Python Script"}, {"c", "C Source"}, {"cpp", "C++ Source"},
        {"h", "C Header"}, {"rs", "Rust Source"}, {"js", "JavaScript"}, {"json", "JSON"},
        {"html", "HTML text"}, {"zip", "ZIP archive"}, {"gz", "GZip archive"}, {"xz", "XZ archive"},
        {"tar", "Tar archive"}, {"deb", "Debian Package"}, {"desktop", "Desktop Entry"},
        {"mp3", "MP3 audio"}, {"mp4", "MPEG-4 movie"}, {"log", "Log File"}, {"iso", "Disk Image"},
    };
    for (auto& [k, v] : kinds)
        if (ext == k) return v;
    return "Document";
}

std::string dateOf(long long t) {
    if (t <= 0) return "--";
    time_t tt = (time_t)t, nowt = time(nullptr);
    tm a{}, b{};
    localtime_r(&tt, &a);
    localtime_r(&nowt, &b);
    char buf[64], hm[16];
    strftime(hm, sizeof hm, "%H:%M", &a);
    long days = (long)(b.tm_year - a.tm_year) * 366 + (b.tm_yday - a.tm_yday);
    if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) snprintf(buf, sizeof buf, "Today at %s", hm);
    else if (days == 1) snprintf(buf, sizeof buf, "Yesterday at %s", hm);
    else strftime(buf, sizeof buf, "%b %-d, %Y at %H:%M", &a);
    return buf;
}

std::string humanBytes(uintmax_t b) {
    char buf[32];
    double v = (double)b;
    const char* units[] = {"bytes", "KB", "MB", "GB", "TB"};
    int u = 0;
    while (v >= 1000 && u < 4) { v /= 1000; u++; }
    snprintf(buf, sizeof buf, u == 0 ? "%.0f %s" : "%.1f %s", v, units[u]);
    return buf;
}

enum Act { ActNewWindow = 1, ActNewTerminal, ActIcons, ActList, ActBack, ActForward, ActUp,
           ActHome, ActDesktop, ActDocuments, ActDownloads, ActApps };

class Files : public App {
public:
    Files() : App(*findApp("files"), 940, 560) {}

protected:
    void started(const std::vector<std::string>& args) override {
        std::string home = sysinfo::homeDir();
        std::string p = args.empty() ? home : args[0];
        if (p == "downloads") p = home + "/Downloads";
        else if (p == "trash") p = home + "/.local/share/Trash/files";
        navigate(p, false);
    }

    std::vector<Menu> menus() override {
        auto sep = separator();
        return {
            {"File", {{"New Files Window", "⌘N", ActNewWindow}, {"New Terminal", "⌘T", ActNewTerminal},
                      {"New Folder", "⇧⌘N", 0, false, true}, sep, {"Open", "⌘O", 0, false, true},
                      {"Close Window", "⌘W", ActClose}}},
            {"Edit", {{"Undo", "⌘Z", 0, false, true}, {"Redo", "⇧⌘Z", 0, false, true}, sep,
                      {"Cut", "⌘X", 0, false, true}, {"Copy", "⌘C", 0, false, true},
                      {"Paste", "⌘V", 0, false, true}, {"Select All", "⌘A", 0, false, true}}},
            {"View", {{"as Icons", "⌘1", ActIcons}, {"as List", "⌘2", ActList}, sep,
                      {"Show Sidebar", "⌃⌘S", 0, false, true}, {"Show Status Bar", "⌘/", 0, false, true}}},
            {"Go", {{"Back", "⌘[", ActBack, false, back_.empty()}, {"Forward", "⌘]", ActForward, false, fwd_.empty()},
                    {"Enclosing Folder", "⌘↑", ActUp, false, cwd_ == "/"}, sep,
                    {"Home", "⇧⌘H", ActHome}, {"Desktop", "⇧⌘D", ActDesktop},
                    {"Documents", "⇧⌘O", ActDocuments}, {"Downloads", "⌥⌘L", ActDownloads},
                    {"Applications", "⇧⌘A", ActApps}}},
        };
    }

    void action(int id) override {
        std::string home = sysinfo::homeDir();
        switch (id) {
        case ActNewWindow: openApp("files", cwd_); break;
        case ActNewTerminal: openApp("terminal"); break;
        case ActIcons: listView_ = false; break;
        case ActList: listView_ = true; break;
        case ActBack: goBack(); break;
        case ActForward: goForward(); break;
        case ActUp:
            if (cwd_ != "/") {
                auto pos = cwd_.find_last_of('/');
                navigate(pos == 0 ? "/" : cwd_.substr(0, pos));
            }
            break;
        case ActHome: navigate(home); break;
        case ActDesktop: navigate(home + "/Desktop"); break;
        case ActDocuments: navigate(home + "/Documents"); break;
        case ActDownloads: navigate(home + "/Downloads"); break;
        case ActApps: navigate("/usr/share/applications"); break;
        }
    }

    bool key(const platform::InputEvent& e) override {
        if (!(e.ctrl || e.super)) return false;
        switch (e.keysym) {
        case XKB_KEY_n: case XKB_KEY_N: action(ActNewWindow); return true;
        case XKB_KEY_t: case XKB_KEY_T: action(ActNewTerminal); return true;
        case XKB_KEY_1: action(ActIcons); return true;
        case XKB_KEY_2: action(ActList); return true;
        case XKB_KEY_bracketleft: action(ActBack); return true;
        case XKB_KEY_bracketright: action(ActForward); return true;
        case XKB_KEY_Up: action(ActUp); return true;
        }
        return false;
    }

    void scroll(const std::string&, float dy) override {
        scroll_ = std::clamp(scroll_ + dy * 2.5f, 0.f, maxScroll_);
    }

    void click(const std::string& part, bool dbl) override {
        if (part.rfind("side:", 0) == 0) {
            auto pl = places();
            int i = std::stoi(part.substr(5));
            if (i >= 0 && i < (int)pl.size()) navigate(pl[i].path);
        } else if (part.rfind("item:", 0) == 0) {
            int i = std::stoi(part.substr(5));
            selected_ = i;
            if (dbl && i < (int)entries_.size()) {
                if (entries_[i].dir) navigate((cwd_ == "/" ? "" : cwd_) + "/" + entries_[i].name);
                else notify(entries_[i].name, "Opening files is not supported in this preview.");
            }
        } else if (part == "back") goBack();
        else if (part == "fwd") goForward();
        else if (part == "viewicons") listView_ = false;
        else if (part == "viewlist") listView_ = true;
        else if (part == "grid") selected_ = -1;
    }

    void build(ui::Node& root, bool focused) override;

private:
    void navigate(const std::string& path, bool pushHistory = true);
    void goBack() {
        if (back_.empty()) return;
        fwd_.push_back(cwd_);
        std::string p = back_.back();
        back_.pop_back();
        navigate(p, false);
    }
    void goForward() {
        if (fwd_.empty()) return;
        back_.push_back(cwd_);
        std::string p = fwd_.back();
        fwd_.pop_back();
        navigate(p, false);
    }

    std::string cwd_;
    std::vector<std::string> back_, fwd_;
    std::vector<FileEntry> entries_;
    int side_ = -1, selected_ = -1;
    float scroll_ = 0, maxScroll_ = 0;
    bool listView_ = true;
    std::string freeSpace_;
};

void Files::navigate(const std::string& path, bool pushHistory) {
    if (pushHistory && !cwd_.empty() && cwd_ != path) {
        back_.push_back(cwd_);
        fwd_.clear();
    }
    cwd_ = path;
    entries_.clear();
    selected_ = -1;
    scroll_ = 0;
    std::error_code ec;
    for (auto it = fs::directory_iterator(path, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::string name = it->path().filename().string();
        if (name.empty() || name[0] == '.') continue;
        std::error_code ec2;
        FileEntry fe{name, it->is_directory(ec2)};
        if (!fe.dir) fe.size = it->file_size(ec2);
        auto ft = it->last_write_time(ec2);
        if (!ec2)
            fe.mtime = std::chrono::duration_cast<std::chrono::seconds>(
                           std::chrono::clock_cast<std::chrono::system_clock>(ft).time_since_epoch()).count();
        entries_.push_back(fe);
        if (entries_.size() >= 600) break;
    }
    std::sort(entries_.begin(), entries_.end(), [](const FileEntry& a, const FileEntry& b) {
        if (a.dir != b.dir) return a.dir;
        return std::lexicographical_compare(a.name.begin(), a.name.end(), b.name.begin(), b.name.end(),
                                            [](char x, char y) { return tolower(x) < tolower(y); });
    });
    auto sp = fs::space(path, ec);
    freeSpace_ = ec ? "" : humanBytes(sp.available) + " available";
    auto pl = places();
    side_ = -1;
    for (size_t i = 0; i < pl.size(); i++)
        if (!pl[i].header && pl[i].path == path) side_ = (int)i;
    std::string title = cwd_ == "/" ? "Sphere HD" : fs::path(cwd_).filename().string();
    setTitle(title.empty() ? cwd_ : title);
    redraw();
}

void Files::build(ui::Node& root, bool focused) {
    auto& L = layout();
    auto& R = r();
    const float toolbarH = 52, sideW = 214;
    const Rect W = window();
    root.row().onPaint([&R](const Rect& f) { R.rect(f, kWinR, kContent); });
    // drag strip across the whole top edge (below the buttons)
    root.add(L.box().absolute(0, 0).size(W.w, toolbarH).hit("title"));

    // ---- sidebar: floating panel inset from the window edge
    ui::Node& sideOuter = L.box().w(sideW).pad(kSideInset);
    ui::Node& side = L.box().column().grow().padEdge(YGEdgeTop, toolbarH - kSideInset);
    side.padEdge(YGEdgeLeft, 6).padEdge(YGEdgeRight, 6);
    bool see = seeThrough();
    side.onPaint([&R, focused, see](const Rect& f) { sidebarPanel(R, f, focused, see); });
    auto pl = places();
    for (size_t i = 0; i < pl.size(); i++) {
        const Place& p = pl[i];
        if (p.header) {
            ui::Node& hd = L.box().h(19).padEdge(YGEdgeLeft, 8).justify(YGJustifyCenter).margin(YGEdgeTop, i ? 13 : 2);
            hd.add(L.label(p.name, Semibold, 11, Color::white(0.38f)));
            side.add(hd);
            continue;
        }
        std::string hid = "side:" + std::to_string(i);
        bool sel = side_ == (int)i, hot = hover() == hid;
        ui::Node& row = L.box().row().h(32).pad(6, 0).gap(8).align(YGAlignCenter).hit(hid);
        row.onPaint([&R, sel, hot](const Rect& f) {
            Rect r = f.inset(0, 2);
            if (sel) R.rect(r, 8, Color::white(0.09f));
            else if (hot) R.rect(r, 8, kHover);
        });
        ui::Node& ic = L.box().size(18, 18);
        int icon = p.icon;
        std::string sym = p.sym;
        ic.onPaint([this, icon, sym](const Rect& f) { symbol(f.inset(1.5f, 2), sym, Color::rgb(56, 151, 255), icon); });
        row.add(ic);
        row.add(L.label(p.name, Regular, 13, sel ? Color::rgb(56, 151, 255) : kInk).shrink(1));  // WacOS Tahoe: current place in accent
        side.add(row);
    }
    sideOuter.add(side);
    root.add(sideOuter);

    // ---- content pane
    ui::Node& content = L.box().column().grow().shrink(1);
    std::string title = cwd_ == "/" ? "Sphere HD" : fs::path(cwd_).filename().string();
    if (title.empty()) title = cwd_;
    ui::Node& tb = L.box().row().h(toolbarH).padEdge(YGEdgeLeft, 6).padEdge(YGEdgeRight, 12).gap(10).align(YGAlignCenter);
    struct Btn { std::string part; int glyph; std::string sym; };
    auto capsuleOf = [&](std::vector<Btn> btns, std::vector<bool> enabled, int on = -1) {
        ui::Node& c = L.box().row().h(32).pad(3, 0).align(YGAlignCenter);
        c.onPaint([&R](const Rect& f) { capsule(R, f); });
        for (size_t i = 0; i < btns.size(); i++) {
            std::string hid = btns[i].part;
            int glyph = btns[i].glyph;
            std::string sym = btns[i].sym;
            bool en = enabled[i], sel = (int)i == on;
            bool hot = hover() == hid && en;
            ui::Node& b = L.box().size(36, 28).center().hit(hid);
            b.onPaint([this, &R, glyph, sym, en, hot, sel](const Rect& f) {
                if (sel) R.rect(f.inset(1, 1), 13, Color::white(0.14f));
                else if (hot) R.rect(f.inset(1, 1), 13, kHover);
                symbol(f.inset(11, 8), sym, Color::white(en ? 0.85f : 0.28f), glyph);
            });
            c.add(b);
        }
        tb.add(c);
    };
    capsuleOf({{"back", 107, "chevron.left"}, {"fwd", 108, "chevron.right"}}, {!back_.empty(), !fwd_.empty()});
    tb.add(L.label(title, Bold, 15, kInk).shrink(1).margin(YGEdgeLeft, 2));
    tb.add(L.spacer());
    capsuleOf({{"viewicons", 109, "square.grid.2x2"}, {"viewlist", 110, "list.bullet"}}, {true, true}, listView_ ? 1 : 0);
    capsuleOf({{"share", 128, "square.and.arrow.up"}, {"tag", 127, ""}, {"more", 129, "ellipsis.circle"}}, {true, true, true});
    ui::Node& search = L.box().size(32, 32).center().hit("search");
    search.onPaint([this, &R](const Rect& f) {
        capsule(R, f);
        symbol(f.inset(9), "magnifyingglass", Color::white(0.85f), 103);
    });
    tb.add(search);
    content.add(tb);

    // ---- file area (scrolls)
    ui::Node& area = L.box().grow().shrink(1).clip().hit("grid");
    ui::Node* inner;
    const float colDate = 170, colSize = 78, colKind = 110;
    if (!listView_) {
        inner = &L.box().row().wrap().pad(14, 10).gap(4, 6).align(YGAlignFlexStart).alignContent(YGAlignFlexStart);
        for (size_t i = 0; i < entries_.size(); i++) {
            const FileEntry& fe = entries_[i];
            bool sel = selected_ == (int)i;
            ui::Node& cell = L.box().column().size(98, 100).align(YGAlignCenter).hit("item:" + std::to_string(i));
            ui::Node& ic = L.box().size(64, 64);
            bool dir = fe.dir;
            ic.onPaint([this, &R, sel, dir](const Rect& f) {
                if (sel) R.rect(f.inset(-3), 9, Color::white(0.12f));
                if (gfx::Texture t = dir ? themeIcon("folder default") : gfx::Texture{}) R.image(f, t.id, 0);
                else symbol(f.inset(dir ? 6 : 12), dir ? "folder.fill" : "text.document",
                            dir ? Color::rgb(100, 178, 255) : Color::white(0.8f), dir ? 105 : 106);
            });
            cell.add(ic);
            std::string name = ts().ellipsize(Regular, 12, fe.name, 92);
            float tw = ts().measure(Regular, 12, name);
            ui::Node& lbl = L.label(name, Regular, 12, kInk, 1).w(tw + 10).h(18).margin(YGEdgeTop, 5);
            lbl.onPaint([&R, sel](const Rect& f) { if (sel) R.rect(f, 5, kAccent); });
            cell.add(lbl);
            inner->add(cell);
        }
    } else {
        inner = &L.box().column().pad(8, 0);
        for (size_t i = 0; i < entries_.size(); i++) {
            const FileEntry& fe = entries_[i];
            bool sel = selected_ == (int)i;
            ui::Node& row = L.box().row().h(24).pad(10, 0).gap(8).align(YGAlignCenter).hit("item:" + std::to_string(i));
            bool odd = i % 2;
            row.onPaint([&R, sel, odd](const Rect& f) {
                if (sel) R.rect(f, 6, kAccent);
                else if (odd) R.rect(f, 6, Color::white(0.035f));
            });
            ui::Node& ic = L.box().size(17, 17);
            bool dir = fe.dir;
            ic.onPaint([this, &R, dir](const Rect& f) {
                if (gfx::Texture t = dir ? themeIcon("folder default") : gfx::Texture{}) R.image(f.inset(-1.5f), t.id, 0);
                else symbol(f.inset(dir ? 0 : 1), dir ? "folder.fill" : "text.document",
                            dir ? Color::rgb(100, 178, 255) : Color::white(0.7f), dir ? 105 : 106);
            });
            row.add(ic);
            Color c2 = sel ? Color::white(0.85f) : kInk2;
            row.add(L.label(fe.name, Regular, 13, sel ? Color::white() : kInk).grow().shrink(1));
            row.add(L.label(dateOf(fe.mtime), Regular, 12, c2).w(colDate));
            row.add(L.label(fe.dir ? "--" : humanBytes(fe.size), Regular, 12, c2, 2).w(colSize));
            row.add(L.label(kindOf(fe), Regular, 12, c2).w(colKind).margin(YGEdgeLeft, 14));
            inner->add(row);
        }
    }
    inner->relative(0, -scroll_);
    area.add(*inner);
    if (entries_.empty()) {
        ui::Node& empty = L.box().absolute(0, 0).wPct(100).hPct(100).center();
        empty.add(L.label("This folder is empty", Medium, 13, Color::white(0.35f)));
        area.add(empty);
    }
    area.onPaintAfter([this, inner](const Rect& f) {
        maxScroll_ = std::max(0.f, inner->frame.h - f.h);
        scroll_ = std::clamp(scroll_, 0.f, maxScroll_);
    });
    if (listView_) {
        ui::Node& head = L.box().row().h(28).padEdge(YGEdgeLeft, 18).padEdge(YGEdgeRight, 18).gap(8).align(YGAlignCenter);
        head.onPaint([&R](const Rect& f) { R.rect({f.x + 8, f.bottom() - 1, f.w - 16, 1}, 0, kLine); });
        head.add(L.box().w(17));
        head.add(L.label("Name", Medium, 11.5f, kInk2).grow());
        head.add(L.label("Date Modified", Medium, 11.5f, kInk2).w(colDate));
        head.add(L.label("Size", Medium, 11.5f, kInk2, 2).w(colSize));
        head.add(L.label("Kind", Medium, 11.5f, kInk2).w(colKind).margin(YGEdgeLeft, 14));
        content.add(head);
    }
    content.add(area);

    ui::Node& status = L.box().row().h(26).center();
    status.onPaint([&R](const Rect& f) { R.rect({f.x, f.y, f.w, 1}, 0, kLine); });
    std::string st = std::to_string(entries_.size()) + (entries_.size() == 1 ? " item" : " items");
    if (!freeSpace_.empty()) st += ", " + freeSpace_;
    status.add(L.label(st, Regular, 11.5f, kInk2));
    content.add(status);
    root.add(content);
}

} // namespace

int main(int argc, char** argv) {
    Files app;
    return app.run(argc, argv);
}
