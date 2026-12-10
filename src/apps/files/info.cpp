// Get Info: one small window per item, as in Finder.
//   sphere-files --info PATH
// Header (icon, name, size, modified), then the disclosure sections: General (kind, size and size on
// disk, where, created, modified, Locked), More Info (last opened, picture dimensions), Name &
// Extension (renames on Return), Comments (kept in the freedesktop xattr user.xdg.comment), Open with
// (+ Change All… sets the default app for the type), Preview, Sharing & Permissions.
#include "common.h"
#include "ops.h"
#include "sphere/sysinfo.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <grp.h>
#include <memory>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

namespace finder {

using namespace sphere;
using namespace text;

namespace {

const float kW = 300;
enum Sec { General, More, Name, Comments, OpenWith, Preview, Sharing, SecCount };
const char* kSecNames[SecCount] = {N_("General:"), N_("More Info:"), N_("Name & Extension:"), N_("Comments:"),
                                   N_("Open with:"), N_("Preview:"), N_("Sharing & Permissions:")};

struct FolderSize {
    std::atomic<bool> done{false};
    std::atomic<uintmax_t> bytes{0}, items{0};
};

std::string privilege(mode_t m, int shift) {
    bool rd = m & (S_IROTH << shift), wr = m & (S_IWOTH << shift);
    return rd && wr ? tr("Read & Write") : rd ? tr("Read only") : wr ? tr("Write only (Drop Box)") : tr("No Access");
}

class Info : public FinderApp {
public:
    explicit Info(const std::string& path) : FinderApp((int)kW, 640), path_(path) { setMinSize((int)kW, 300); }

protected:
    bool toolbarWindow() const override { return false; }
    float titleBarH() const override { return 28; }
    void languageChanged() override { setTitle(title()); }

    void started(const std::vector<std::string>&) override {
        open_[General] = open_[More] = open_[Name] = open_[OpenWith] = open_[Preview] = open_[Sharing] = true;
        load();
    }

    void tick() override {
        while (g_main_context_iteration(nullptr, FALSE)) {}
        if (r().takeDecoded()) redraw();
        if (folder_ && !folderShown_) {
            if (folder_->done) folderShown_ = true;
            redraw();
            if (!folder_->done) animate();
        }
        if (editing_ >= 0) {
            static bool phase = true;
            bool p = std::fmod(now() - t0_, 1.f) < 0.55f;
            if (p != phase) {
                phase = p;
                redraw();
            }
        }
    }

    void scroll(const std::string&, float dy) override {
        scroll_ = std::clamp(scroll_ + dy * 2.5f, 0.f, maxScroll_);
        redraw();
    }

    bool key(const platform::InputEvent& e) override;
    void click(const std::string& part, bool dbl) override;
    void build(ui::Node& root, bool focused) override;

private:
    void load();
    void commit();
    void row(ui::Node& col, const std::string& k, const std::string& v);
    void check(ui::Node& col, const std::string& label, bool on, const std::string& hit);
    std::string title() const { return trf("%1 Info", placeName(path_)); }

    std::string path_;
    FileEntry e_;
    struct stat st_{};
    long long created_ = 0;
    int imgW_ = 0, imgH_ = 0;
    std::string comment_;
    std::vector<files::Opener> openers_;
    int opener_ = 0;
    bool popup_ = false;
    std::string note_;
    std::shared_ptr<FolderSize> folder_;
    bool folderShown_ = false;
    bool open_[SecCount] = {};
    int editing_ = -1;   // 0 = name, 1 = comment
    TextEdit name_, commentEdit_;
    float t0_ = 0, scroll_ = 0, maxScroll_ = 0;
    float keyW_ = 72;   // the keys' column ("Kind:"), as wide as the widest in this language
};

void Info::load() {
    e_ = entryFor(path_);
    if (path_ == "/") e_.name = "Sphere HD";
    stat(path_.c_str(), &st_);
    struct statx sx;
    created_ = 0;
    if (statx(AT_FDCWD, path_.c_str(), 0, STATX_BTIME, &sx) == 0 && (sx.stx_mask & STATX_BTIME)) created_ = sx.stx_btime.tv_sec;
    if (e_.type.rfind("image/", 0) == 0) gdk_pixbuf_get_file_info(path_.c_str(), &imgW_, &imgH_);
    char buf[2048];
    ssize_t n = getxattr(path_.c_str(), "user.xdg.comment", buf, sizeof buf - 1);
    comment_ = n > 0 ? std::string(buf, n) : "";
    openers_ = e_.dir ? std::vector<files::Opener>{} : files::openers(path_);
    opener_ = 0;
    name_.set(e_.name, 0, e_.name.size());
    commentEdit_.set(comment_, comment_.size(), comment_.size());
    setTitle(title());
    if (e_.dir && !folder_) {   // a folder's size is everything inside it: count in the background
        auto f = folder_ = std::make_shared<FolderSize>();
        std::string p = path_;
        std::thread([f, p] {
            std::error_code ec;
            for (auto it = fs::recursive_directory_iterator(p, fs::directory_options::skip_permission_denied, ec);
                 !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                std::error_code e2;
                if (it->is_symlink(e2)) continue;
                if (it->is_regular_file(e2)) f->bytes += it->file_size(e2);
                f->items++;
                if (f->items > 2000000) break;
            }
            f->done = true;
        }).detach();
    }
    redraw();
}

void Info::commit() {
    int which = editing_;
    editing_ = -1;
    if (which == 0 && name_.text != e_.name && path_ != "/") {
        std::string np;
        std::string err = files::renameTo(path_, name_.text, &np);
        if (!err.empty()) {
            note_ = err;
            name_.set(e_.name, 0, e_.name.size());
        } else {
            path_ = np;
            note_.clear();
            load();
        }
    } else if (which == 1 && commentEdit_.text != comment_) {
        if (commentEdit_.text.empty()) removexattr(path_.c_str(), "user.xdg.comment");
        else if (setxattr(path_.c_str(), "user.xdg.comment", commentEdit_.text.data(), commentEdit_.text.size(), 0) != 0)
            note_ = trf("Comments can't be saved here (%1).", strerror(errno));
        comment_ = commentEdit_.text;
    }
    redraw();
}

bool Info::key(const platform::InputEvent& e) {
    if (popup_ && e.keysym == XKB_KEY_Escape) {
        popup_ = false;
        redraw();
        return true;
    }
    if (editing_ >= 0) {
        TextEdit& t = editing_ == 0 ? name_ : commentEdit_;
        if (e.keysym == XKB_KEY_Return || e.keysym == XKB_KEY_KP_Enter || e.keysym == XKB_KEY_Tab) commit();
        else if (e.keysym == XKB_KEY_Escape) {
            if (editing_ == 0) name_.set(e_.name, 0, e_.name.size());
            else commentEdit_.set(comment_, comment_.size(), comment_.size());
            editing_ = -1;
        } else t.key(e);
        t0_ = now();
        redraw();
        return true;
    }
    if ((e.ctrl || e.super) && (e.keysym == XKB_KEY_i || e.keysym == XKB_KEY_I)) {
        quit();
        return true;
    }
    return false;
}

void Info::click(const std::string& part, bool) {
    if (popup_) {
        popup_ = false;
        if (part.rfind("opt:", 0) == 0) {
            opener_ = std::stoi(part.substr(4));
            note_.clear();
        }
        redraw();
        return;
    }
    if (part == "name" || part == "comment") {
        int which = part == "name" ? 0 : 1;
        if (editing_ != which) {
            if (editing_ >= 0) commit();
            if (which == 0 && path_ == "/") return;
            editing_ = which;
            TextEdit& t = which == 0 ? name_ : commentEdit_;
            if (which == 0) {   // the name without its extension, as Finder selects it
                size_t dot = e_.dir ? std::string::npos : t.text.find_last_of('.');
                t.set(t.text, 0, dot != std::string::npos && dot > 0 ? dot : t.text.size());
            } else t.set(t.text, t.text.size(), t.text.size());
            t0_ = now();
        }
        redraw();
        return;
    }
    if (editing_ >= 0) commit();
    if (part.rfind("sec:", 0) == 0) {
        int s = std::stoi(part.substr(4));
        if (s >= 0 && s < SecCount) open_[s] = !open_[s];
    } else if (part == "locked") {
        // Locked: nobody may write it (Finder's uchg flag; here the write bits)
        mode_t m = st_.st_mode & 07777;
        bool locked = !(m & S_IWUSR);
        mode_t nm = locked ? (m | S_IWUSR) : (m & ~(mode_t)(S_IWUSR | S_IWGRP | S_IWOTH));
        if (chmod(path_.c_str(), nm) != 0) note_ = trf("The item couldn't be changed: %1", strerror(errno));
        stat(path_.c_str(), &st_);
    } else if (part == "openwith" && !openers_.empty()) {
        popup_ = true;
    } else if (part == "changeall" && opener_ < (int)openers_.size()) {
        GDesktopAppInfo* a = g_desktop_app_info_new(openers_[opener_].id.c_str());
        GError* err = nullptr;
        if (a && g_app_info_set_as_default_for_type(G_APP_INFO(a), e_.type.c_str(), &err)) {
            note_ = trf("All documents of the kind “%1” now open with %2.", files::kindName(e_.type), openers_[opener_].name);
            openers_ = files::openers(path_);
            opener_ = 0;
        } else note_ = err ? std::string(err->message) : tr("The default couldn't be changed.");
        if (err) g_error_free(err);
        if (a) g_object_unref(a);
    }
    redraw();
}

// "Kind:   Plain Text Document": the key right-aligned in a fixed column, as Finder's Info does
void Info::row(ui::Node& col, const std::string& k, const std::string& v) {
    auto& L = layout();
    ui::Node& r = L.box().row().padEdge(YGEdgeLeft, 4).gap(6).align(YGAlignFlexStart);
    r.add(L.label(k, Medium, 11, fg(0.55f), 2).w(keyW_).h(15));
    // values wrap by hand (labels are one line)
    ui::Node& vc = L.box().column().grow().shrink(1);
    float maxW = kW - 24 - keyW_ - 6 - 22;
    for (auto& line : wrapText(Regular, 11, v, maxW)) vc.add(L.label(line, Regular, 11, kInk).h(15));
    r.add(vc);
    col.add(r);
}

void Info::check(ui::Node& col, const std::string& label, bool on, const std::string& hit) {
    auto& L = layout();
    auto& R = r();
    ui::Node& r = L.box().row().h(20).gap(6).align(YGAlignCenter).hit(hit);
    ui::Node& box = L.box().size(14, 14);
    bool enabled = !hit.empty();
    box.onPaint([this, &R, on, enabled](const Rect& f) {
        if (on) R.rect(f, 4, enabled ? kAccent : fg(0.25f));
        else R.rectBorder(f, 4, fg(0.06f), 1.f, fg(0.28f));
        if (on) symbol(f.inset(3, 3.5f), "checkmark", Color::white(), 0);
    });
    r.add(box);
    r.add(L.label(label, Regular, 11.5f, enabled ? kInk : fg(0.4f)));
    col.add(r);
}

void Info::build(ui::Node& root, bool focused) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    root.column().onPaint([&R](const Rect& f) { R.rect(f, 14, isDark() ? Color::rgb(38, 38, 40) : kRaised); });
    // title bar
    ui::Node& bar = L.box().h(28).padEdge(YGEdgeLeft, 76).padEdge(YGEdgeRight, 12).center().hit("title");
    bar.add(L.label(ts().ellipsize(Semibold, 12.5f, title(), W.w - 100), Semibold, 12.5f,
                    focused ? kInk : fg(0.45f), 1).grow());
    root.add(bar);

    ui::Node& area = L.box().grow().shrink(1).clip().hit("body");
    ui::Node& col = L.box().column().padEdge(YGEdgeLeft, 12).padEdge(YGEdgeRight, 12).padEdge(YGEdgeBottom, 16).relative(0, -scroll_);

    // ---- header: icon, name, size; modified below
    uintmax_t size = e_.size;
    bool sizing = e_.dir && folder_ && !folder_->done;
    if (e_.dir && folder_) size = folder_->bytes;
    std::string sizeText = sizing ? tr("Calculating…") : humanBytes(size);
    // the keys' column fits the widest key in this language
    keyW_ = 72;
    for (const char* k : {N_("Kind:"), N_("Size:"), N_("Where:"), N_("Created:"), N_("Modified:"), N_("Dimensions:"), N_("Last opened:")})
        keyW_ = std::max(keyW_, std::min(110.f, std::ceil(ts().measure(Medium, 11, tr(k)))));
    ui::Node& head = L.box().row().h(48).gap(8).align(YGAlignCenter).margin(YGEdgeTop, 2);
    ui::Node& ic = L.box().size(36, 36);
    ic.onPaint([this](const Rect& f) { drawIcon(e_, f, true, true); });
    head.add(ic);
    ui::Node& hc = L.box().column().grow().shrink(1).gap(1);
    ui::Node& line1 = L.box().row().align(YGAlignCenter).gap(6);
    line1.add(L.label(placeName(path_), Semibold, 13, kInk).grow().shrink(1).h(17));
    line1.add(L.label(sizeText, Regular, 12, fg(0.6f)).h(17));
    hc.add(line1);
    hc.add(L.label(trf("Modified: %1", dateOf(e_.mtime)), Regular, 11, fg(0.5f)).h(14));
    head.add(hc);
    col.add(head);
    // tags field (not kept yet)
    ui::Node& tags = L.box().h(22).margin(YGEdgeTop, 4).margin(YGEdgeBottom, 4).padEdge(YGEdgeLeft, 7).justify(YGJustifyCenter);
    tags.onPaint([&R](const Rect& f) { R.rectBorder(f, 5, fg(0.04f), 1.f, fg(0.12f)); });
    tags.add(L.label(tr("Add Tags…"), Regular, 11.5f, fg(0.3f)));
    col.add(tags);

    auto section = [&](int s) -> ui::Node* {
        if ((s == OpenWith && (e_.dir || openers_.empty())) || (s == More && e_.dir && !imgW_)) return nullptr;
        ui::Node& sep = L.box().h(1).margin(YGEdgeTop, 4);
        sep.onPaint([&R](const Rect& f) { R.rect(f, 0, fg(0.08f)); });
        col.add(sep);
        bool open = open_[s];
        std::string hid = "sec:" + std::to_string(s);
        bool hot = hover() == hid;
        ui::Node& h = L.box().row().h(24).gap(5).align(YGAlignCenter).hit(hid);
        ui::Node& chev = L.box().size(9, 9);
        chev.onPaint([this, open, hot](const Rect& f) {
            symbol(f, open ? "chevron.down" : "chevron.right", fg(hot ? 0.9f : 0.6f), open ? 102 : 108);
        });
        h.add(chev);
        h.add(L.label(tr(kSecNames[s]), Semibold, 11.5f, kInk));
        col.add(h);
        if (!open) return nullptr;
        ui::Node& body = L.box().column().gap(3).padEdge(YGEdgeLeft, 4).padEdge(YGEdgeBottom, 8);
        col.add(body);
        return &body;
    };

    if (ui::Node* b = section(General)) {
        std::string kind = path_ == "/" ? tr("Volume") : files::kindName(e_.type);
        row(*b, tr("Kind:"), kind);
        if (e_.dir) {
            std::string s = sizing ? tr("Calculating…")
                                   : trnf(N_("%2 on disk for %1 item"), N_("%2 on disk for %1 items"),
                                          (long long)folder_->items, humanBytes(size));
            row(*b, tr("Size:"), s);
        } else {
            char bytes[64];
            snprintf(bytes, sizeof bytes, "%'ju", (uintmax_t)e_.size);
            std::string onDisk = humanBytes((uintmax_t)st_.st_blocks * 512);
            row(*b, tr("Size:"), e_.size == 1 ? trf("%1 byte (%2 on disk)", bytes, onDisk) : trf("%1 bytes (%2 on disk)", bytes, onDisk));
        }
        row(*b, tr("Where:"), path_ == "/" ? "/" : tilde(files::parentOf(path_)));
        row(*b, tr("Created:"), created_ ? longDate(created_) : "--");
        row(*b, tr("Modified:"), longDate(e_.mtime));
        ui::Node& checks = L.box().row().gap(16).padEdge(YGEdgeLeft, keyW_ + 10).margin(YGEdgeTop, 4);
        check(checks, tr("Stationery pad"), false, "");
        bool owner = st_.st_uid == getuid();
        check(checks, tr("Locked"), !(st_.st_mode & S_IWUSR), owner ? "locked" : "");
        b->add(checks);
    }
    if (ui::Node* b = section(More)) {
        if (imgW_ > 0) row(*b, tr("Dimensions:"), std::to_string(imgW_) + " × " + std::to_string(imgH_));
        row(*b, tr("Last opened:"), longDate(st_.st_atime));
    }
    if (ui::Node* b = section(Name)) {
        ui::Node& f = L.box().h(22).hit("name");
        bool active = editing_ == 0;
        f.onPaint([this, active](const Rect& r) { drawField(name_, r, 12, 0, t0_, active); });
        b->add(f);
        check(*b, tr("Hide extension"), false, "");
    }
    if (ui::Node* b = section(Comments)) {
        ui::Node& f = L.box().h(22).hit("comment");
        bool active = editing_ == 1;
        f.onPaint([this, active](const Rect& r) { drawField(commentEdit_, r, 12, 0, t0_, active); });
        b->add(f);
    }
    if (ui::Node* b = section(OpenWith)) {
        bool hot = hover() == "openwith";
        ui::Node& pop = L.box().row().h(24).pad(8, 0).gap(6).align(YGAlignCenter).hit("openwith");
        pop.onPaint([&R, hot](const Rect& f) { R.rect(f, 6, fg(hot ? 0.18f : 0.12f)); });
        std::string nm = opener_ >= (int)openers_.size() ? ""
                         : openers_[opener_].isDefault ? trf("%1 (default)", openers_[opener_].name)
                                                       : openers_[opener_].name;
        pop.add(L.label(nm, Regular, 12, kInk).grow().shrink(1));
        ui::Node& ud = L.box().size(8, 12);
        ud.onPaint([this](const Rect& f) { symbol(f, "chevron.up.chevron.down", fg(0.7f), 104); });
        pop.add(ud);
        b->add(pop);
        ui::Node& hint = L.box().column().margin(YGEdgeTop, 3);
        for (auto& line : wrapText(Regular, 11, tr("Use this application to open all documents like this one."), kW - 24 - 8))
            hint.add(L.label(line, Regular, 11, fg(0.55f)).h(14));
        b->add(hint);
        bool chot = hover() == "changeall";
        bool can = opener_ < (int)openers_.size() && !openers_[opener_].isDefault;
        ui::Node& ch = L.box().row().h(22).pad(12, 0).center().hit(can ? "changeall" : "").alignSelf(YGAlignFlexStart);
        ch.onPaint([&R, chot, can](const Rect& f) { R.rect(f, 6, fg(!can ? 0.05f : chot ? 0.2f : 0.12f)); });
        ch.add(L.label(tr("Change All…"), Regular, 12, can ? kInk : fg(0.35f)));
        b->add(ch.margin(YGEdgeTop, 4));
    }
    if (ui::Node* b = section(Preview)) {
        ui::Node& pv = L.box().h(150).center();
        ui::Node& img = L.box().size(140, 140);
        img.onPaint([this](const Rect& f) { drawIcon(e_, f, true, true); });
        pv.add(img);
        b->add(pv);
    }
    if (ui::Node* b = section(Sharing)) {
        bool rd = access(path_.c_str(), R_OK) == 0, wr = access(path_.c_str(), W_OK) == 0;
        b->add(L.label(rd && wr ? tr("You can read and write") : rd ? tr("You can only read") : tr("You have no access"),
                       Regular, 11.5f, fg(0.7f)).h(16));
        // the table: Name | Privilege
        ui::Node& table = L.box().column().margin(YGEdgeTop, 4);
        table.onPaint([&R](const Rect& f) { R.rectBorder(f, 6, fg(0.035f), 1.f, fg(0.12f)); });
        ui::Node& th = L.box().row().h(20).pad(8, 0).align(YGAlignCenter);
        th.onPaint([&R](const Rect& f) { R.rect({f.x, f.bottom() - 1, f.w, 1}, 0, fg(0.1f)); });
        th.add(L.label(tr("Name"), Medium, 11, fg(0.55f)).grow());
        th.add(L.label(tr("Privilege"), Medium, 11, fg(0.55f)).w(110));
        table.add(th);
        passwd* pw = getpwuid(st_.st_uid);
        group* gr = getgrgid(st_.st_gid);
        std::string owner = pw ? pw->pw_name : std::to_string(st_.st_uid);
        if (st_.st_uid == getuid()) owner = trf("%1 (Me)", owner);
        std::pair<std::string, std::string> rows[] = {
            {owner, privilege(st_.st_mode, 6)},
            {gr ? gr->gr_name : std::to_string(st_.st_gid), privilege(st_.st_mode, 3)},
            {tr("everyone"), privilege(st_.st_mode, 0)}};
        int i = 0;
        for (auto& [n, p] : rows) {
            ui::Node& tr = L.box().row().h(21).pad(8, 0).align(YGAlignCenter);
            bool odd = i++ % 2;
            tr.onPaint([&R, odd](const Rect& f) { if (odd) R.rect(f.inset(1, 0), 0, fg(0.03f)); });
            ui::Node& who = L.box().row().grow().shrink(1).gap(5).align(YGAlignCenter);
            ui::Node& person = L.box().size(12, 12);
            bool grp = i > 1;
            person.onPaint([this, grp](const Rect& f) { symbol(f, grp ? "person.2.fill" : "person.fill", fg(0.55f), 0); });
            who.add(person);
            who.add(L.label(n, Regular, 11.5f, kInk).shrink(1));
            tr.add(who);
            tr.add(L.label(ts().ellipsize(Regular, 11.5f, p, 110), Regular, 11.5f, kInk).w(110));
            table.add(tr);
        }
        b->add(table);
    }
    if (!note_.empty()) {
        ui::Node& n = L.box().margin(YGEdgeTop, 8);
        n.add(L.label(ts().ellipsize(Regular, 11, note_, kW - 30), Regular, 11, Color::rgb(255, 170, 80)).h(14));
        col.add(n);
    }
    area.add(col);
    area.onPaintAfter([this, &col](const Rect& f) {
        maxScroll_ = std::max(0.f, col.frame.h - f.h);
        scroll_ = std::clamp(scroll_, 0.f, maxScroll_);
    });
    root.add(area);

    // ---- Open with: the pop-up menu
    if (popup_) {
        root.add(L.box().absolute(0, 0).size(W.w, W.h).hit("dismiss"));
        float h = openers_.size() * 22.f + 12;
        ui::Node& menu = L.box().absolute(16, std::max(30.f, W.h * 0.3f)).size(W.w - 32, h).column().pad(6);
        menu.onPaint([&R](const Rect& f) {
            popoverGlass(R, f, kMenuR);
        });
        for (size_t i = 0; i < openers_.size(); i++) {
            std::string hid = "opt:" + std::to_string(i);
            bool hot = hover() == hid, sel = (int)i == opener_;
            ui::Node& it = L.box().row().h(22).align(YGAlignCenter).hit(hid);
            it.onPaint([this, &R, hot, sel](const Rect& f) {
                if (hot) R.rect(f, kMenuHiR, kMenuAccent);
                if (sel) symbol({f.x + 7, f.cy() - 5.5f, 12, 11}, "checkmark", hot ? Color::white() : kInk, 0);
            });
            it.add(L.box().w(24));
            it.add(L.label(openers_[i].isDefault ? trf("%1 (default)", openers_[i].name) : openers_[i].name, Regular, 13,
                           hot ? Color::white() : kInk).shrink(1));
            menu.add(it);
        }
        root.add(menu);
    }
}

} // namespace

int runInfo(int argc, char** argv) {
    std::string path;
    std::vector<char*> rest = {argv[0]};
    for (int i = 2; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] == '-') {
            rest.push_back(argv[i]);
            if (i + 1 < argc && strcmp(argv[i], "--no-icons") && strcmp(argv[i], "--bare")) rest.push_back(argv[++i]);
        } else if (path.empty()) path = argv[i];
    }
    if (path.empty()) {
        fprintf(stderr, "usage: sphere-files --info PATH\n");
        return 1;
    }
    std::error_code ec;
    path = fs::absolute(path, ec).lexically_normal().string();
    if (path.size() > 1 && path.back() == '/') path.pop_back();
    Info w(path);
    return w.run((int)rest.size(), rest.data());
}

} // namespace finder
