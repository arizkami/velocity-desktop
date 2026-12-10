// sphere-files: Finder, as its own process/window.
//   sphere-files [PATH | downloads | trash | applications]
// Opens files in their default apps (and Open With), launches applications, keeps up with the folder
// on disk (GFileMonitor), and does what Finder does to files: new folder, rename in place, duplicate,
// copy / cut / paste (between Finder windows), Move to Trash, Put Back, Empty Trash, Get Info, and drag and
// drop (Wayland's text/uri-list): items out to other Finder windows and apps, and files dropped onto a
// folder, a sidebar place, the Trash or the window's own folder.
#include "common.h"
#include "ops.h"
#include "sphere/app.h"
#include "sphere/appindex.h"
#include "sphere/sysinfo.h"

#include <gio/gio.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <set>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace sphere;
using namespace text;
using namespace finder;

namespace {

struct Place {
    std::string name, path;   // name: English (translated where it is drawn), unless raw
    const char* sym = "";
    int icon = 0;
    bool header = false;
    bool raw = false;         // a disk's own name: shown as it is
    std::string label() const { return raw ? name : tr(name); }
};

std::vector<Place> places() {
    std::string home = sysinfo::homeDir();
    std::vector<Place> p = {
        {N_("Favorites"), "", "", 0, true},
        {N_("Applications"), kAppsPlace, "list.bullet", 115},
        {N_("Desktop"), home + "/Desktop", "desktopcomputer", 112},
        {N_("Documents"), home + "/Documents", "document", 113},
        {N_("Downloads"), home + "/Downloads", "arrow.down.circle", 114},
        {N_("Pictures"), home + "/Pictures", "photo", 113},
        {N_("Music"), home + "/Music", "music.note", 113},
        {N_("Videos"), home + "/Videos", "film", 113},
        {N_("Home"), home, "house", 111},
        {N_("Locations"), "", "", 0, true},
        {"Sphere HD", "/", "internaldrive", 116, false, true},
    };
    // USB sticks, other partitions, phones...
    static GVolumeMonitor* vm = g_volume_monitor_get();
    GList* mounts = g_volume_monitor_get_mounts(vm);
    for (GList* l = mounts; l; l = l->next) {
        GMount* m = G_MOUNT(l->data);
        if (g_mount_is_shadowed(m)) continue;
        GFile* root = g_mount_get_root(m);
        gchar* path = g_file_get_path(root);
        gchar* name = g_mount_get_name(m);
        if (path && std::string(path) != "/") p.push_back({name ? name : path, path, "externaldrive", 116, false, true});
        g_free(path);
        g_free(name);
        g_object_unref(root);
    }
    g_list_free_full(mounts, g_object_unref);
    p.push_back({N_("Trash"), files::trashFiles(), "trash", 117});
    return p;
}

// ---- the open / save panel (sphere-files --choose ..., run by the file chooser portal)
struct Filter {
    std::string name;
    std::vector<std::pair<int, std::string>> pats;   // 0 = glob ("*.png"), 1 = MIME type ("image/png", "image/*")
};
struct Chooser {
    bool on = false, save = false, multiple = false, directory = false, answered = false;
    bool saveFiles = false;   // the portal's SaveFiles: a folder to save the app's files in
    std::string title, accept, folder, name;
    std::vector<Filter> filters;
    int filter = 0;
};
Chooser gChooser;

enum Act {
    ActNewWindow = 1, ActNewTerminal, ActIcons, ActList, ActBack, ActForward, ActUp, ActHome, ActDesktop,
    ActDocuments, ActDownloads, ActApps, ActPictures, ActGoTrash, ActNewFolder, ActOpen, ActRename, ActDuplicate,
    ActTrash, ActPutBack, ActEmptyTrash, ActEmptyTrashNow, ActInfo, ActCut, ActCopy, ActPaste, ActSelectAll,
    ActHidden, ActSortName, ActSortDate, ActSortSize, ActSortKind, ActFind, ActTerminalHere, ActDismiss,
    ActQuickLook,
    ActChooseReplace,
    ActFilter = 150,     // + index into the panel's filters
    ActOpenWith = 200,   // + index into openers_
};

class Files : public FinderApp {
public:
    Files() : FinderApp(940, 560) {}

protected:
    void started(const std::vector<std::string>& args) override {
        std::string home = sysinfo::homeDir();
        std::string p = args.empty() ? home : args[0];
        if (gChooser.on) {
            std::error_code ec;
            p = !gChooser.folder.empty() && fs::is_directory(gChooser.folder, ec) ? gChooser.folder : home;
            nameEdit_.set(gChooser.name, 0, gChooser.name.size());
            {   // "photo.jpg": the name is selected without its extension
                size_t dot = gChooser.name.find_last_of('.');
                if (dot != std::string::npos && dot > 0) nameEdit_.set(gChooser.name, 0, dot);
            }
            navigate(p, false);
            return;
        }
        if (p == "downloads") p = home + "/Downloads";
        else if (p == "trash") p = files::trashFiles();
        else if (p == "applications") p = kAppsPlace;
        else if (p.rfind("file://", 0) == 0) {
            gchar* f = g_filename_from_uri(p.c_str(), nullptr, nullptr);
            p = f ? f : home;
            g_free(f);
        }
        std::error_code ec;
        if (p != kAppsPlace && !fs::is_directory(p, ec)) {
            // a file: show it selected in its folder
            std::string sel = files::baseName(p);
            navigate(files::parentOf(p), false);
            selectNames({sel});
            return;
        }
        navigate(p, false);
    }

    std::vector<Menu> menus() override;
    void action(int id) override;
    void languageChanged() override {
        menu_.open = false;   // its items were made in the other language
        updateTitle();
    }
    bool key(const platform::InputEvent& e) override;
    void click(const std::string& part, bool dbl) override;
    void scroll(const std::string&, float dy) override { scroll_ = std::clamp(scroll_ + dy * 2.5f, 0.f, maxScroll_); }
    void tick() override;
    void build(ui::Node& root, bool focused) override;
    void drag(float x, float y) override;
    void release() override;
    platform::DropAnswer dragOver(const platform::DragOffer& o) override;
    void dragLeave() override;
    void drop(float x, float y, uint32_t action, const std::string& mime, const std::string& data) override;

private:
    // ---- folder
    void navigate(const std::string& path, bool pushHistory = true);
    void reload();   // read the folder again, keeping the selection
    void watch();
    void updateTitle();
    void goBack();
    void goForward();
    bool isApps() const { return cwd_ == kAppsPlace; }
    bool isTrash() const { return cwd_ == files::trashFiles(); }

    // ---- selection
    std::vector<int> selection() const { return {sel_.begin(), sel_.end()}; }
    std::vector<std::string> selectedPaths() const;
    void selectOnly(int i);
    void selectNames(const std::vector<std::string>& names);
    void moveSelection(int dx, int dy, bool extend);
    void ensureVisible(int i);

    // ---- doing things
    void openEntry(int i);
    void openSelection();
    void startRename(int i);
    void commitRename();
    void newFolder();
    void trashSelection();
    void putBack();
    void copySelection(bool cut);
    void paste();
    void duplicate();
    void getInfo();
    // buttons: English (N_), translated where they are drawn
    void alert(const std::string& title, const std::string& msg, std::vector<std::pair<std::string, int>> buttons = {{N_("OK"), 0}});
    void contextMenu(int item, float x, float y);
    void setSort(int k);

    // ---- Quick Look (its own window: sphere-files --quicklook, fed the selection through a pipe)
    void quickLook();
    void quickLookFollow();
    void quickLookClose();
    pid_t qlPid_ = 0;
    int qlPipe_ = -1;
    std::string qlShown_;
    void spawnInfo(const std::vector<std::string>& paths);

    // ---- drag and drop
    struct { bool armed = false, deferSelect = false; float x = 0, y = 0; int item = -1; } press_;   // may become a drag
    std::vector<std::string> dragging_;   // what we are dragging out (until it lands)
    void beginDrag();
    void paintDragImage(const Rect& f, const std::vector<FileEntry>& shown, size_t n, bool thumbs);
    struct DropTarget {
        std::string dest;                 // "" = can't drop here
        bool trash = false;               // moves them to the Trash
        int item = -1, side = -1;         // the folder / sidebar place it goes into
        bool here = false;                // into this window's folder
    };
    DropTarget dropTarget(float x, float y);
    int dropItem_ = -1, dropSide_ = -1;   // highlighted while a drag is over them
    bool dropHere_ = false, dropFromUs_ = false;

    // ---- drawing
    void buildMenu(ui::Node& root);
    void buildAlert(ui::Node& root);

    std::string cwd_;
    std::vector<std::string> back_, fwd_;
    std::vector<FileEntry> entries_;
    std::set<int> sel_;
    int anchor_ = -1, lead_ = -1;
    int side_ = -1;
    float scroll_ = 0, maxScroll_ = 0, areaH_ = 0, topPad_ = 0;
    int cols_ = 1;
    bool listView_ = true, showHidden_ = false;
    // open / save panel
    TextEdit nameEdit_;
    bool enabled(const FileEntry& e) const;   // the panel can choose it (filters, folders only...)
    void choose();                            // Open / Save pressed
    void answer(const std::vector<std::string>& paths);   // print the result and close
    void buildPanelBar(ui::Node& content);
    void buildSaveBar(ui::Node& content);
    int sortKey_ = 0;   // name, date, size, kind
    bool sortDesc_ = false;
    uintmax_t freeBytes_ = 0;
    bool hasFree_ = false;

    int renaming_ = -1;
    TextEdit edit_;
    bool searching_ = false;
    TextEdit query_;
    std::string typeAhead_;
    float typeAheadAt_ = -10;
    float caretT0_ = 0;

    struct CItem { std::string label; int act = 0; bool disabled = false, sep = false, header = false, checked = false; };
    struct { bool open = false; float x = 0, y = 0; std::vector<CItem> items; } menu_;
    struct { bool open = false; std::string title, msg; std::vector<std::pair<std::string, int>> buttons; } alert_;
    std::vector<files::Opener> openers_;
    std::string openersFor_;

    std::vector<std::shared_ptr<files::Transfer>> transfers_;   // copies / moves going on
    GFileMonitor* monitor_ = nullptr;
    bool dirty_ = false;
    float lastReload_ = 0;
};

// ======================================================================= folder

void Files::navigate(const std::string& path, bool pushHistory) {
    if (renaming_ >= 0) commitRename();
    if (pushHistory && !cwd_.empty() && cwd_ != path) {
        back_.push_back(cwd_);
        fwd_.clear();
    }
    cwd_ = path;
    sel_.clear();
    anchor_ = lead_ = -1;
    scroll_ = 0;
    searching_ = false;
    query_ = {};
    menu_.open = false;
    reload();
    watch();
    auto pl = places();
    side_ = -1;
    for (size_t i = 0; i < pl.size(); i++)
        if (!pl[i].header && pl[i].path == path) side_ = (int)i;
    updateTitle();
    redraw();
}

void Files::updateTitle() {
    if (gChooser.on) setTitle(!gChooser.title.empty() ? gChooser.title
                              : gChooser.saveFiles   ? tr("Choose a Folder")
                              : gChooser.save        ? tr("Save")
                                                     : tr("Open"));
    else setTitle(placeName(cwd_));
}

void Files::reload() {
    std::set<std::string> keep;
    for (int i : sel_)
        if (i < (int)entries_.size()) keep.insert(entries_[i].name);
    std::string leadName = lead_ >= 0 && lead_ < (int)entries_.size() ? entries_[lead_].name : "";
    entries_.clear();
    std::string q = lower(query_.text);
    if (isApps()) {
        const auto& all = apps::all();
        for (size_t i = 0; i < all.size(); i++) {
            FileEntry fe;
            fe.name = all[i].name;
            fe.app = (int)i;
            fe.type = "application/x-desktop";
            if (q.empty() || all[i].search.find(q) != std::string::npos) entries_.push_back(fe);
        }
        hasFree_ = false;
    } else {
        std::error_code ec;
        for (auto it = fs::directory_iterator(cwd_, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::directory_iterator(); it.increment(ec)) {
            std::string name = it->path().filename().string();
            if (name.empty() || (name[0] == '.' && !showHidden_)) continue;
            if (!q.empty() && lower(name).find(q) == std::string::npos) continue;
            std::error_code ec2;
            FileEntry fe;
            fe.name = name;
            fe.path = it->path().string();
            fe.dir = it->is_directory(ec2);
            if (!fe.dir) fe.size = it->file_size(ec2);
            struct stat st;
            if (stat(fe.path.c_str(), &st) == 0) fe.mtime = st.st_mtime;
            fe.type = files::contentType(fe.path, fe.dir);
            entries_.push_back(std::move(fe));
            if (entries_.size() >= 5000) break;
        }
        auto sp = fs::space(cwd_, ec);
        hasFree_ = !ec;
        freeBytes_ = ec ? 0 : sp.available;
    }
    auto byName = [](const FileEntry& a, const FileEntry& b) {
        return std::lexicographical_compare(a.name.begin(), a.name.end(), b.name.begin(), b.name.end(),
                                            [](char x, char y) { return tolower((unsigned char)x) < tolower((unsigned char)y); });
    };
    int key = sortKey_;
    auto less = [&](const FileEntry& a, const FileEntry& b) {
        if (key == 0 && a.dir != b.dir) return a.dir;   // folders on top when sorted by name
        switch (key) {
        case 1: if (a.mtime != b.mtime) return a.mtime > b.mtime; break;   // newest first
        case 2: if (a.size != b.size) return a.size > b.size; break;       // largest first
        case 3: {
            std::string ka = a.dir ? " " : files::kindName(a.type), kb = b.dir ? " " : files::kindName(b.type);
            if (ka != kb) return ka < kb;
            break;
        }
        }
        return byName(a, b);
    };
    if (sortDesc_) std::stable_sort(entries_.begin(), entries_.end(), [&](const FileEntry& a, const FileEntry& b) { return less(b, a); });
    else std::stable_sort(entries_.begin(), entries_.end(), less);
    sel_.clear();
    lead_ = -1;
    for (size_t i = 0; i < entries_.size(); i++) {
        if (keep.count(entries_[i].name)) sel_.insert((int)i);
        if (entries_[i].name == leadName) lead_ = (int)i;
    }
    if (renaming_ >= (int)entries_.size()) renaming_ = -1;
    lastReload_ = now();
    dirty_ = false;
    redraw();
}

void Files::watch() {
    if (monitor_) {
        g_file_monitor_cancel(monitor_);
        g_object_unref(monitor_);
        monitor_ = nullptr;
    }
    if (isApps()) return;
    GFile* f = g_file_new_for_path(cwd_.c_str());
    monitor_ = g_file_monitor_directory(f, G_FILE_MONITOR_WATCH_MOVES, nullptr, nullptr);
    g_object_unref(f);
    if (monitor_)
        g_signal_connect(monitor_, "changed",
                         G_CALLBACK(+[](GFileMonitor*, GFile*, GFile*, GFileMonitorEvent, gpointer self) {
                             static_cast<Files*>(self)->dirty_ = true;
                         }),
                         this);
}

void Files::goBack() {
    if (back_.empty()) return;
    fwd_.push_back(cwd_);
    std::string p = back_.back();
    back_.pop_back();
    navigate(p, false);
}

void Files::goForward() {
    if (fwd_.empty()) return;
    back_.push_back(cwd_);
    std::string p = fwd_.back();
    fwd_.pop_back();
    navigate(p, false);
}

// ---- open / save panel ----------------------------------------------------------------------
bool Files::enabled(const FileEntry& e) const {
    if (!gChooser.on || e.dir) return true;   // folders can always be opened (to look inside)
    if (gChooser.directory || e.app >= 0) return false;
    if (gChooser.filters.empty() || gChooser.filter >= (int)gChooser.filters.size()) return true;
    for (auto& [kind, pat] : gChooser.filters[gChooser.filter].pats) {
        if (kind == 0) {
            if (pat == "*" || g_pattern_match_simple(lower(pat).c_str(), lower(e.name).c_str())) return true;
        } else {
            if (pat.size() > 2 && pat.compare(pat.size() - 2, 2, "/*") == 0) {
                if (e.type.rfind(pat.substr(0, pat.size() - 1), 0) == 0) return true;
            } else if (g_content_type_is_a(e.type.c_str(), pat.c_str()) || g_content_type_is_mime_type(e.type.c_str(), pat.c_str())) {
                return true;
            }
        }
    }
    return false;
}

void Files::answer(const std::vector<std::string>& paths) {
    gChooser.answered = true;
    if (paths.empty()) printf("cancel\n");
    else {
        printf("ok\n");
        if (!gChooser.filters.empty()) printf("filter %d\n", gChooser.filter);
        for (auto& p : paths) {
            gchar* uri = g_filename_to_uri(p.c_str(), nullptr, nullptr);
            if (uri) printf("%s\n", uri);
            g_free(uri);
        }
    }
    fflush(stdout);
    quit();
}

void Files::choose() {
    if (isApps() || (isTrash() && !gChooser.save)) return;
    if (gChooser.save) {
        std::string n = nameEdit_.text;
        if (std::string bad = files::checkName(n); !bad.empty()) {
            alert(trf("The name “%1” can't be used.", n), bad);
            return;
        }
        std::string to = files::join(cwd_, n);
        std::error_code ec;
        if (fs::is_directory(to, ec)) {   // typed a folder's name: go in
            navigate(to);
            return;
        }
        if (fs::exists(to, ec)) {
            alert(trf("“%1” already exists. Do you want to replace it?", n),
                  trf("A file with the same name already exists in “%1”. Replacing it will overwrite its current contents.", placeName(cwd_)),
                  {{N_("Cancel"), 0}, {N_("Replace"), ActChooseReplace}});
            return;
        }
        answer({to});
        return;
    }
    std::vector<std::string> picked;
    for (int i : sel_)
        if (i < (int)entries_.size() && enabled(entries_[i])) picked.push_back(entries_[i].path);
    if (gChooser.directory) {
        // a selected folder, else the one we're in
        std::vector<std::string> dirs;
        for (int i : sel_)
            if (i < (int)entries_.size() && entries_[i].dir) dirs.push_back(entries_[i].path);
        answer(dirs.empty() ? std::vector<std::string>{cwd_} : dirs);
        return;
    }
    if (picked.size() == 1 && entries_[*sel_.begin()].dir) {   // Open on a folder goes into it
        navigate(picked[0]);
        return;
    }
    std::vector<std::string> files;
    for (auto& p : picked) {
        std::error_code ec;
        if (!fs::is_directory(p, ec)) files.push_back(p);
    }
    if (files.empty()) return;
    if (!gChooser.multiple) files.resize(1);
    answer(files);
}

void Files::buildSaveBar(ui::Node& content) {
    auto& L = layout();
    auto& R = r();
    ui::Node& bar = L.box().row().h(44).align(YGAlignCenter).justify(YGJustifyCenter).gap(8);
    bar.onPaint([&R](const Rect& f) { R.rect({f.x + 8, f.bottom() - 1, f.w - 16, 1}, 0, kLine); });
    bar.add(L.label(tr("Save As:"), Medium, 13, kInk2));
    ui::Node& field = L.box().size(280, 24).hit("pk:name");
    bool active = !searching_ && renaming_ < 0;
    field.onPaint([this, active](const Rect& f) { drawField(nameEdit_, f, 13, 0, caretT0_, active); });
    bar.add(field);
    content.add(bar);
}

void Files::buildPanelBar(ui::Node& content) {
    auto& L = layout();
    auto& R = r();
    ui::Node& bar = L.box().row().h(52).padEdge(YGEdgeLeft, 14).padEdge(YGEdgeRight, 14).gap(10).align(YGAlignCenter);
    bar.onPaint([&R](const Rect& f) { R.rect({f.x, f.y, f.w, 1}, 0, kLine); });
    if (gChooser.filters.size() > 1) {   // which kind of file: a pop-up of the app's filters
        std::string nm = gChooser.filters[gChooser.filter].name;
        bool hot = hover() == "pk:filter";
        ui::Node& pop = L.box().row().h(24).pad(10, 0).gap(8).align(YGAlignCenter).hit("pk:filter");
        pop.onPaint([&R, hot](const Rect& f) { R.rect(f, 7, fg(hot ? 0.18f : 0.11f)); });
        pop.add(L.label(ts().ellipsize(Regular, 12.5f, nm, 220), Regular, 12.5f, kInk));
        ui::Node& ud = L.box().size(8, 12);
        ud.onPaint([this](const Rect& f) { symbol(f, "chevron.up.chevron.down", fg(0.7f), 104); });
        pop.add(ud);
        bar.add(pop);
    }
    bar.add(L.spacer());
    bool can;
    if (gChooser.save) can = !nameEdit_.text.empty() && !isApps() && !isTrash();
    else if (gChooser.directory) can = !isApps() && !isTrash();
    else {
        can = false;
        for (int i : sel_)
            if (i < (int)entries_.size() && enabled(entries_[i])) can = true;
    }
    auto button = [&](const std::string& label, const std::string& hid, bool primary, bool en) {
        bool hot = hover() == hid && en;
        float w = std::max(84.f, ts().measure(Medium, 13, label) + 30);
        ui::Node& b = L.box().size(w, 28).center().hit(en ? hid : "");
        b.onPaint([&R, primary, hot, en](const Rect& f) {
            Color c = primary && en ? (hot ? Color::rgb(30, 120, 255) : kAccent) : fg(!en ? 0.06f : hot ? 0.2f : 0.13f);
            R.rect(f, 14, c);
        });
        b.add(L.label(label, Medium, 13, !en ? fg(0.35f) : primary ? Color::white() : kInk));
        bar.add(b);
    };
    std::string ok = gChooser.saveFiles         ? tr("Save")
                     : !gChooser.accept.empty() ? gChooser.accept
                     : gChooser.save            ? tr("Save")
                     : gChooser.directory ? tr("Choose")
                                          : tr("Open");
    // strip GTK mnemonics ("_Open")
    ok.erase(std::remove(ok.begin(), ok.end(), '_'), ok.end());
    button(tr("Cancel"), "pk:cancel", false, true);
    button(ok, "pk:ok", true, can);
    content.add(bar);
}

// ---- Quick Look --------------------------------------------------------------------------
// Space opens the preview window; while it is open it follows the selection (Finder writes
// "show PATH" lines to it) and its arrow keys move the selection here (it writes "key up|down|left|right").
void Files::quickLook() {
    if (qlPid_ > 0) {
        quickLookClose();
        return;
    }
    auto paths = selectedPaths();
    if (paths.empty()) return;
    int toQl[2], fromQl[2];
    if (pipe2(toQl, O_CLOEXEC) != 0) return;
    if (pipe2(fromQl, O_CLOEXEC) != 0) {
        close(toQl[0]);
        close(toQl[1]);
        return;
    }
    std::string path = paths[0];
    withToken([this, path, toQl, fromQl](std::string token) {
        char exe[4096];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
        if (n <= 0) return;
        exe[n] = 0;
        pid_t pid = fork();
        if (pid == 0) {
            dup2(toQl[0], 0);
            dup2(fromQl[1], 1);
            if (!token.empty()) setenv("XDG_ACTIVATION_TOKEN", token.c_str(), 1);
            execl(exe, exe, "--quicklook", "--follow", path.c_str(), (char*)nullptr);
            _exit(127);
        }
        close(toQl[0]);
        close(fromQl[1]);
        if (pid < 0) {
            close(toQl[1]);
            close(fromQl[0]);
            return;
        }
        qlPid_ = pid;
        qlPipe_ = toQl[1];
        qlShown_ = path;
        int rd = fromQl[0];
        fcntl(rd, F_SETFL, O_NONBLOCK);
        watchFd(rd, [this, rd] {
            static std::string buf;
            char b[512];
            ssize_t k;
            bool eof = false;
            while ((k = read(rd, b, sizeof b)) > 0) buf.append(b, k);
            if (k == 0) eof = true;
            for (size_t nl; (nl = buf.find('\n')) != std::string::npos;) {
                std::string line = buf.substr(0, nl);
                buf.erase(0, nl + 1);
                if (line == "key up") moveSelection(0, -1, false);
                else if (line == "key down") moveSelection(0, 1, false);
                else if (line == "key left") moveSelection(listView_ ? 0 : -1, listView_ ? -1 : 0, false);
                else if (line == "key right") moveSelection(listView_ ? 0 : 1, listView_ ? 1 : 0, false);
                quickLookFollow();
                redraw();
            }
            if (eof) {   // the preview closed
                unwatchFd(rd);
                close(rd);
                buf.clear();
                quickLookClose();
            }
        });
    });
}

void Files::quickLookFollow() {
    if (qlPid_ <= 0 || qlPipe_ < 0) return;
    auto paths = selectedPaths();
    if (paths.empty() || paths[0] == qlShown_) return;
    qlShown_ = paths[0];
    std::string line = "show " + qlShown_ + "\n";
    if (write(qlPipe_, line.data(), line.size()) < 0) quickLookClose();
}

void Files::quickLookClose() {
    if (qlPipe_ >= 0) close(qlPipe_);   // the preview sees EOF and closes itself
    qlPipe_ = -1;
    if (qlPid_ > 0) {
        kill(qlPid_, SIGTERM);
        waitpid(qlPid_, nullptr, 0);
    }
    qlPid_ = 0;
    qlShown_.clear();
}

void Files::tick() {
    quickLookFollow();
    while (g_main_context_iteration(nullptr, FALSE)) {}   // file monitor, volume monitor
    if (r().takeDecoded()) redraw();                        // thumbnails
    if (dirty_ && renaming_ < 0 && now() - lastReload_ > 0.25f) reload();
    for (size_t k = 0; k < transfers_.size();) {
        auto t = transfers_[k];
        if (!t->done) {
            k++;
            continue;
        }
        transfers_.erase(transfers_.begin() + (long)k);
        if (t->dest == cwd_) {
            reload();
            std::vector<std::string> names;
            for (auto& p : t->created) names.push_back(files::baseName(p));
            selectNames(names);
        } else if (t->move) {
            dirty_ = true;   // moved out of here (the file monitor says so too, a little later)
        }
        if (!t->error.empty()) alert(t->move ? tr("The items couldn't be moved.") : tr("The items couldn't be copied."), t->error);
        redraw();
    }
    if (renaming_ >= 0 || searching_) {   // caret blink
        static bool phase = true;
        bool p = std::fmod(now() - caretT0_, 1.f) < 0.55f;
        if (p != phase) {
            phase = p;
            redraw();
        }
    }
}

// ======================================================================= selection

std::vector<std::string> Files::selectedPaths() const {
    std::vector<std::string> out;
    for (int i : sel_)
        if (i < (int)entries_.size() && !entries_[i].path.empty()) out.push_back(entries_[i].path);
    return out;
}

void Files::selectOnly(int i) {
    sel_.clear();
    if (i >= 0 && i < (int)entries_.size()) sel_.insert(i);
    anchor_ = lead_ = i;
}

void Files::selectNames(const std::vector<std::string>& names) {
    sel_.clear();
    lead_ = -1;
    for (size_t i = 0; i < entries_.size(); i++)
        if (std::find(names.begin(), names.end(), entries_[i].name) != names.end()) {
            sel_.insert((int)i);
            if (lead_ < 0) lead_ = (int)i;
        }
    anchor_ = lead_;
    if (lead_ >= 0) ensureVisible(lead_);
    redraw();
}

void Files::moveSelection(int dx, int dy, bool extend) {
    int n = (int)entries_.size();
    if (!n) return;
    int step = listView_ ? dy : dy * std::max(1, cols_) + dx;
    if (listView_ && dx) return;
    int i = lead_ < 0 ? (step > 0 ? 0 : n - 1) : std::clamp(lead_ + step, 0, n - 1);
    if (extend && anchor_ >= 0) {
        sel_.clear();
        for (int k = std::min(anchor_, i); k <= std::max(anchor_, i); k++) sel_.insert(k);
        lead_ = i;
    } else {
        selectOnly(i);
    }
    ensureVisible(i);
}

void Files::ensureVisible(int i) {
    if (areaH_ <= 0) return;
    float top, h;
    if (listView_) {
        top = 4 + i * 24.f;
        h = 24;
    } else {
        top = 10 + (i / std::max(1, cols_)) * 106.f;
        h = 100;
    }
    if (top < scroll_) scroll_ = top - 4;
    else if (top + h > scroll_ + areaH_) scroll_ = top + h - areaH_ + 4;
    scroll_ = std::max(0.f, scroll_);
}

// ======================================================================= doing things

void Files::openEntry(int i) {
    if (i < 0 || i >= (int)entries_.size()) return;
    FileEntry e = entries_[i];
    if (e.dir) {
        navigate(e.path);
        return;
    }
    if (e.app >= 0) {
        const auto& all = apps::all();
        if (e.app < (int)all.size()) {
            apps::App a = all[e.app];
            withToken([this, a](std::string token) {
                std::string err;
                if (!apps::launch(a, token, &err)) alert(trf("“%1” can't be opened.", a.name), err);
                else apps::noteLaunched(a.id);
            });
        }
        return;
    }
    if (isTrash()) {
        alert(trf("“%1” is in the Trash.", e.name), tr("To use this item, first drag it out of the Trash (or use Put Back)."));
        return;
    }
    std::string path = e.path;
    withToken([this, path](std::string token) {
        std::string err = files::open(path, token);
        if (!err.empty()) alert(trf("The document “%1” couldn't be opened.", files::baseName(path)), err);
    });
}

void Files::openSelection() {
    auto s = selection();
    if (s.size() == 1) {
        openEntry(s[0]);
        return;
    }
    for (int i : s)   // several: files open, folders get their own windows
        if (entries_[i].dir) openApp("files", entries_[i].path);
        else openEntry(i);
}

void Files::startRename(int i) {
    if (i < 0 || i >= (int)entries_.size() || isApps() || isTrash()) return;
    selectOnly(i);
    renaming_ = i;
    const std::string& n = entries_[i].name;
    // the name without its extension is selected, as on a Mac
    size_t dot = n.find_last_of('.');
    size_t end = !entries_[i].dir && dot != std::string::npos && dot > 0 ? dot : n.size();
    edit_.set(n, 0, end);
    caretT0_ = now();
    ensureVisible(i);
    redraw();
}

void Files::commitRename() {
    int i = renaming_;
    renaming_ = -1;
    if (i < 0 || i >= (int)entries_.size()) return;
    std::string to = edit_.text;
    if (to == entries_[i].name) return;
    std::string newPath;
    std::string err = files::renameTo(entries_[i].path, to, &newPath);
    if (!err.empty()) {
        alert(trf("“%1” can't be renamed.", entries_[i].name), err);
        return;
    }
    reload();
    selectNames({to});
}

void Files::newFolder() {
    if (isApps() || isTrash()) return;
    std::string made;
    std::string err = files::makeFolder(cwd_, &made);
    if (!err.empty()) {
        alert(tr("The folder couldn't be created."), err);
        return;
    }
    reload();
    for (size_t i = 0; i < entries_.size(); i++)
        if (entries_[i].path == made) startRename((int)i);
}

void Files::trashSelection() {
    auto paths = selectedPaths();
    if (paths.empty() || isApps()) return;
    if (isTrash()) return;
    std::string err = files::trash(paths);
    if (!err.empty()) alert(tr("The items couldn't be moved to the Trash."), err);
    sel_.clear();
    reload();
}

void Files::putBack() {
    std::string err;
    for (auto& p : selectedPaths())
        if (std::string e = files::putBack(p); !e.empty() && err.empty()) err = e;
    if (!err.empty()) alert(tr("The item couldn't be put back."), err);
    reload();
}

void Files::copySelection(bool cut) {
    auto paths = selectedPaths();
    if (paths.empty()) return;
    files::clipSet(paths, cut);
    redraw();
}

void Files::paste() {
    std::vector<std::string> paths;
    bool cut = false;
    if (isApps() || isTrash() || !files::clipGet(paths, cut)) return;
    transfers_.push_back(files::transfer(paths, cwd_, cut));
    if (cut) files::clipClear();   // moved: nothing left to paste
    redraw();
}

void Files::duplicate() {
    auto paths = selectedPaths();
    if (paths.empty() || isApps() || isTrash()) return;
    transfers_.push_back(files::transfer(paths, cwd_, false));
}

void Files::spawnInfo(const std::vector<std::string>& paths) {
    // one Info window per item, as Finder does (each its own process)
    for (auto& p : paths) {
        std::string path = p;
        withToken([path](std::string token) { launch("files", {"--info", path}, token); });
    }
}

void Files::getInfo() {
    auto s = selection();
    {
        std::vector<std::string> paths = selectedPaths();
        if (s.empty() && !isApps()) paths = {cwd_};
        if (!paths.empty()) {
            spawnInfo(paths);
            return;
        }
    }
    const FileEntry* e = s.empty() ? nullptr : &entries_[s[0]];
    std::string name;
    std::vector<std::string> lines;
    if (!e) {   // the folder itself
        name = placeName(cwd_);
        lines.push_back(trf("Kind: %1", tr("Folder")));
        lines.push_back(trf("Contains: %1", trn("%1 item", "%1 items", (long long)entries_.size())));
        lines.push_back(trf("Where: %1", tilde(cwd_)));
        if (hasFree_) lines.push_back(trf("Available: %1", humanBytes(freeBytes_)));
    } else if (e->app >= 0) {
        const auto& a = apps::all()[e->app];
        name = a.name;
        lines.push_back(trf("Kind: %1", tr("Application")));
        lines.push_back(trf("ID: %1", a.id));
        if (!a.comment.empty()) lines.push_back(a.comment);
    } else {
        name = e->name;
        lines.push_back(trf("Kind: %1", files::kindName(e->type)));
        if (e->dir) {
            std::error_code ec;
            size_t n = 0;
            for (auto it = fs::directory_iterator(e->path, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) n++;
            lines.push_back(trf("Contains: %1", trn("%1 item", "%1 items", (long long)n)));
        } else {
            lines.push_back(trf("Size: %1", humanBytes(e->size) + " (" + trn("%1 byte", "%1 bytes", (long long)e->size) + ")"));
        }
        lines.push_back(trf("Where: %1", tilde(files::parentOf(e->path))));
        if (isTrash()) {
            std::string o = files::trashOrigin(e->path);
            if (!o.empty()) lines.push_back(trf("Originally in: %1", tilde(files::parentOf(o))));
        }
        lines.push_back(trf("Modified: %1", dateOf(e->mtime)));
        if (s.size() > 1) lines.push_back(trf("(and %1 more selected)", s.size() - 1));
    }
    std::string msg;
    for (auto& l : lines) msg += (msg.empty() ? "" : "\n") + l;
    alert(name, msg);
}

void Files::alert(const std::string& title, const std::string& msg, std::vector<std::pair<std::string, int>> buttons) {
    alert_ = {true, title, msg, std::move(buttons)};
    menu_.open = false;
    redraw();
}

void Files::setSort(int k) {
    if (sortKey_ == k) sortDesc_ = !sortDesc_;
    else {
        sortKey_ = k;
        sortDesc_ = false;
    }
    reload();
}

void Files::contextMenu(int item, float x, float y) {
    if (renaming_ >= 0) commitRename();
    menu_ = {};
    menu_.open = true;
    menu_.x = x;
    menu_.y = y;
    auto& it = menu_.items;
    auto sep = [&] { it.push_back({"", 0, false, true}); };
    std::vector<std::string> clip;
    bool cut = false;
    bool canPaste = files::clipGet(clip, cut) && !isApps() && !isTrash();
    std::string pasteLabel = clip.size() == 1 ? tr("Paste Item") : trf("Paste %1 Items", clip.size());
    if (item >= 0) {
        if (!sel_.count(item)) selectOnly(item);
        const FileEntry& e = entries_[item];
        size_t n = sel_.size();
        std::string shortName = ts().ellipsize(Regular, 13, e.name, 220);   // long names
        it.push_back({tr("Open"), ActOpen, isTrash()});
        openers_.clear();
        if (n == 1 && !e.dir && e.app < 0 && !isTrash()) {
            openers_ = files::openers(e.path);
            if (!openers_.empty()) {
                it.push_back({tr("Open With"), 0, false, false, true});
                for (size_t k = 0; k < openers_.size(); k++)
                    it.push_back({"   " + (openers_[k].isDefault ? trf("%1 (default)", openers_[k].name) : openers_[k].name),
                                  ActOpenWith + (int)k});
            }
        }
        sep();
        if (isTrash()) it.push_back({tr("Put Back"), ActPutBack});
        else if (e.app < 0) it.push_back({tr("Move to Trash"), ActTrash});
        sep();
        it.push_back({tr("Get Info"), ActInfo});
        if (e.app < 0) it.push_back({n == 1 ? trf("Quick Look “%1”", shortName) : trf("Quick Look %1 Items", n), ActQuickLook});
        if (e.app < 0 && !isTrash()) {
            it.push_back({tr("Rename"), ActRename, n != 1});
            it.push_back({tr("Duplicate"), ActDuplicate});
            sep();
            it.push_back({n == 1 ? trf("Copy “%1”", shortName) : trf("Copy %1 Items", n), ActCopy});
            it.push_back({n == 1 ? trf("Cut “%1”", shortName) : trf("Cut %1 Items", n), ActCut});
        }
        if (e.dir && n == 1) {
            sep();
            it.push_back({tr("New Terminal at Folder"), ActTerminalHere});
        }
    } else {
        sel_.clear();
        if (!isApps() && !isTrash()) it.push_back({tr("New Folder"), ActNewFolder});
        if (isTrash()) it.push_back({tr("Empty Trash"), ActEmptyTrash, entries_.empty()});
        sep();
        it.push_back({tr("Get Info"), ActInfo});
        sep();
        it.push_back({canPaste ? pasteLabel : tr("Paste"), ActPaste, !canPaste});
        sep();
        it.push_back({tr("as Icons"), ActIcons, false, false, false, !listView_});
        it.push_back({tr("as List"), ActList, false, false, false, listView_});
        it.push_back({tr("Sort By"), 0, false, false, true});
        it.push_back({"   " + tr("Name"), ActSortName, false, false, false, sortKey_ == 0});
        it.push_back({"   " + tr("Date Modified"), ActSortDate, false, false, false, sortKey_ == 1});
        it.push_back({"   " + tr("Size"), ActSortSize, false, false, false, sortKey_ == 2});
        it.push_back({"   " + tr("Kind"), ActSortKind, false, false, false, sortKey_ == 3});
        sep();
        it.push_back({tr("Show Hidden Files"), ActHidden, isApps(), false, false, showHidden_});
        if (!isApps()) it.push_back({tr("New Terminal at Folder"), ActTerminalHere});
    }
    // no separators at the ends or twice in a row
    std::vector<CItem> clean;
    for (auto& c : it) {
        if (c.sep && (clean.empty() || clean.back().sep)) continue;
        clean.push_back(c);
    }
    while (!clean.empty() && clean.back().sep) clean.pop_back();
    it = clean;
    redraw();
}

// ======================================================================= menus, keys, clicks

std::vector<Menu> Files::menus() {
    auto sep = separator();
    size_t n = sel_.size();
    bool canFile = !isApps() && !isTrash();
    std::vector<std::string> clip;
    bool cut = false;
    bool canPaste = canFile && files::clipGet(clip, cut);
    auto item = [](std::string l, std::string k, int a, bool disabled = false, bool checked = false) {
        MenuEntry m{l, k, a, false, disabled};
        m.checked = checked;
        return m;
    };
    std::string pasteLabel = !canPaste ? tr("Paste") : clip.size() == 1 ? tr("Paste Item") : trf("Paste %1 Items", clip.size());
    return {
        {tr("File"), {item(tr("New Finder Window"), "⌘N", ActNewWindow), item(tr("New Folder"), "⇧⌘N", ActNewFolder, !canFile),
                  item(tr("Open"), "⌘O", ActOpen, n == 0), item(tr("New Terminal at Folder"), "", ActTerminalHere, isApps()), sep,
                  item(tr("Get Info"), "⌘I", ActInfo), item(tr("Quick Look"), "Space", ActQuickLook, n == 0),
                  item(tr("Rename"), "↩", ActRename, n != 1 || !canFile),
                  item(tr("Duplicate"), "⌘D", ActDuplicate, n == 0 || !canFile), sep,
                  isTrash() ? item(tr("Put Back"), "", ActPutBack, n == 0) : item(tr("Move to Trash"), "⌘⌫", ActTrash, n == 0 || !canFile),
                  item(tr("Empty Trash…"), "⇧⌘⌫", ActEmptyTrash, files::trashCount() == 0), sep,
                  item(tr("Close Window"), "⌘W", ActClose)}},
        {tr("Edit"), {item(tr("Undo"), "⌘Z", 0, true), item(tr("Redo"), "⇧⌘Z", 0, true), sep,
                  item(tr("Cut"), "⌘X", ActCut, n == 0 || !canFile), item(tr("Copy"), "⌘C", ActCopy, n == 0 || isApps()),
                  item(pasteLabel, "⌘V", ActPaste, !canPaste),
                  item(tr("Select All"), "⌘A", ActSelectAll), sep, item(tr("Find"), "⌘F", ActFind)}},
        {trc("menu", "View"), {item(tr("as Icons"), "⌘1", ActIcons, false, !listView_), item(tr("as List"), "⌘2", ActList, false, listView_), sep,
                  item(tr("Sort by Name"), "", ActSortName, false, sortKey_ == 0),
                  item(tr("Sort by Date Modified"), "", ActSortDate, false, sortKey_ == 1),
                  item(tr("Sort by Size"), "", ActSortSize, false, sortKey_ == 2),
                  item(tr("Sort by Kind"), "", ActSortKind, false, sortKey_ == 3), sep,
                  item(tr("Show Hidden Files"), "⇧⌘.", ActHidden, isApps(), showHidden_)}},
        {tr("Go"), {item(tr("Back"), "⌘[", ActBack, back_.empty()), item(tr("Forward"), "⌘]", ActForward, fwd_.empty()),
                item(tr("Enclosing Folder"), "⌘↑", ActUp, cwd_ == "/" || isApps()), sep,
                item(tr("Applications"), "⇧⌘A", ActApps), item(tr("Desktop"), "⇧⌘D", ActDesktop),
                item(tr("Documents"), "⇧⌘O", ActDocuments), item(tr("Downloads"), "⌥⌘L", ActDownloads),
                item(tr("Home"), "⇧⌘H", ActHome), item(tr("Pictures"), "", ActPictures), item(tr("Trash"), "", ActGoTrash)}},
    };
}

void Files::action(int id) {
    std::string home = sysinfo::homeDir();
    menu_.open = false;
    if (id >= ActFilter && id < ActFilter + (int)gChooser.filters.size()) {
        gChooser.filter = id - ActFilter;
        redraw();
        return;
    }
    if (id == ActChooseReplace) {
        answer({files::join(cwd_, nameEdit_.text)});
        return;
    }
    if (id >= ActOpenWith && id < ActOpenWith + (int)openers_.size()) {
        auto s = selectedPaths();
        if (s.size() == 1) {
            std::string path = s[0], app = openers_[id - ActOpenWith].id;
            withToken([this, path, app](std::string token) {
                std::string err = files::openWith(path, app, token);
                if (!err.empty()) alert(tr("The document couldn't be opened."), err);
            });
        }
        return;
    }
    switch (id) {
    case ActNewWindow: openApp("files", isApps() ? "applications" : cwd_); break;
    case ActNewTerminal: openApp("terminal"); break;
    case ActTerminalHere: {
        auto s = selection();
        std::string dir = s.size() == 1 && entries_[s[0]].dir ? entries_[s[0]].path : isApps() ? home : cwd_;
        openApp("terminal", dir);
        break;
    }
    case ActIcons: listView_ = false; break;
    case ActList: listView_ = true; break;
    case ActBack: goBack(); break;
    case ActForward: goForward(); break;
    case ActUp:
        if (cwd_ != "/" && !isApps()) {
            std::string from = files::baseName(cwd_);
            navigate(files::parentOf(cwd_));
            selectNames({from});
        }
        break;
    case ActHome: navigate(home); break;
    case ActDesktop: navigate(home + "/Desktop"); break;
    case ActDocuments: navigate(home + "/Documents"); break;
    case ActDownloads: navigate(home + "/Downloads"); break;
    case ActPictures: navigate(home + "/Pictures"); break;
    case ActApps: navigate(kAppsPlace); break;
    case ActGoTrash: navigate(files::trashFiles()); break;
    case ActNewFolder: newFolder(); break;
    case ActOpen: openSelection(); break;
    case ActRename:
        if (sel_.size() == 1) startRename(*sel_.begin());
        break;
    case ActDuplicate: duplicate(); break;
    case ActTrash: trashSelection(); break;
    case ActPutBack: putBack(); break;
    case ActEmptyTrash:
        if (size_t n = files::trashCount())
            alert(trn("Are you sure you want to permanently erase the item in the Trash?",
                      "Are you sure you want to permanently erase the %1 items in the Trash?", (long long)n),
                  tr("You can't undo this action."), {{N_("Cancel"), 0}, {N_("Empty Trash"), ActEmptyTrashNow}});
        break;
    case ActEmptyTrashNow:
        if (std::string err = files::emptyTrash(); !err.empty()) alert(tr("Some items couldn't be erased."), err);
        reload();
        break;
    case ActInfo: getInfo(); break;
    case ActQuickLook: quickLook(); break;
    case ActCut: copySelection(true); break;
    case ActCopy: copySelection(false); break;
    case ActPaste: paste(); break;
    case ActSelectAll:
        sel_.clear();
        for (size_t i = 0; i < entries_.size(); i++) sel_.insert((int)i);
        break;
    case ActHidden:
        showHidden_ = !showHidden_;
        reload();
        break;
    case ActSortName: setSort(0); break;
    case ActSortDate: setSort(1); break;
    case ActSortSize: setSort(2); break;
    case ActSortKind: setSort(3); break;
    case ActFind:
        searching_ = true;
        query_.set(query_.text, 0, query_.text.size());
        caretT0_ = now();
        break;
    }
    redraw();
}

bool Files::key(const platform::InputEvent& e) {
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
    menu_.open = false;
    if (renaming_ >= 0) {
        if (e.keysym == XKB_KEY_Return || e.keysym == XKB_KEY_KP_Enter || e.keysym == XKB_KEY_Tab) commitRename();
        else if (e.keysym == XKB_KEY_Escape) renaming_ = -1;
        else edit_.key(e);
        caretT0_ = now();
        redraw();
        return true;
    }
    bool fieldKey = !cmd || e.keysym == XKB_KEY_a || e.keysym == XKB_KEY_BackSpace || e.keysym == XKB_KEY_Left ||
                    e.keysym == XKB_KEY_Right;
    if (searching_ && fieldKey) {
        if (e.keysym == XKB_KEY_Escape) {
            searching_ = false;
            query_ = {};
            reload();
            return true;
        }
        if (e.keysym == XKB_KEY_Return || e.keysym == XKB_KEY_KP_Enter || e.keysym == XKB_KEY_Down) {
            searching_ = false;   // to the results, the query stays
            if (!entries_.empty() && sel_.empty()) selectOnly(0);
            redraw();
            return true;
        }
        std::string before = query_.text;
        if (query_.key(e)) {
            caretT0_ = now();
            if (query_.text != before) reload();
            redraw();
            return true;
        }
    }
    if (gChooser.on) {
        if (e.keysym == XKB_KEY_Escape) {
            answer({});
            return true;
        }
        if (e.keysym == XKB_KEY_Return || e.keysym == XKB_KEY_KP_Enter) {
            choose();
            redraw();
            return true;
        }
        // the Save As field has the keyboard (arrows still move in the list)
        if (gChooser.save && e.keysym != XKB_KEY_Up && e.keysym != XKB_KEY_Down &&
            !(cmd && e.keysym != XKB_KEY_a && e.keysym != XKB_KEY_A && e.keysym != XKB_KEY_BackSpace) && nameEdit_.key(e)) {
            caretT0_ = now();
            redraw();
            return true;
        }
    }
    if (cmd) {
        switch (e.keysym) {
        case XKB_KEY_n: if (gChooser.on) return true; action(ActNewWindow); return true;
        case XKB_KEY_N: action(ActNewFolder); return true;   // with shift
        case XKB_KEY_t: case XKB_KEY_T: action(ActNewTerminal); return true;
        case XKB_KEY_o: action(ActOpen); return true;
        case XKB_KEY_O: action(ActDocuments); return true;
        case XKB_KEY_Down: action(ActOpen); return true;
        case XKB_KEY_Up: action(ActUp); return true;
        case XKB_KEY_BackSpace: case XKB_KEY_Delete: action(e.shift ? ActEmptyTrash : ActTrash); return true;
        case XKB_KEY_d: action(ActDuplicate); return true;
        case XKB_KEY_D: action(ActDesktop); return true;
        case XKB_KEY_c: case XKB_KEY_C: action(ActCopy); return true;
        case XKB_KEY_x: case XKB_KEY_X: action(ActCut); return true;
        case XKB_KEY_v: case XKB_KEY_V: action(ActPaste); return true;
        case XKB_KEY_a: action(ActSelectAll); return true;
        case XKB_KEY_A: action(ActApps); return true;
        case XKB_KEY_H: action(ActHome); return true;
        case XKB_KEY_i: case XKB_KEY_I: action(ActInfo); return true;
        case XKB_KEY_f: case XKB_KEY_F: action(ActFind); return true;
        case XKB_KEY_1: action(ActIcons); return true;
        case XKB_KEY_2: action(ActList); return true;
        case XKB_KEY_bracketleft: action(ActBack); return true;
        case XKB_KEY_bracketright: action(ActForward); return true;
        case XKB_KEY_period: case XKB_KEY_greater:
            if (e.shift) action(ActHidden);
            return true;
        case XKB_KEY_l: case XKB_KEY_L:
            if (e.alt) action(ActDownloads);
            return true;
        }
        return false;
    }
    switch (e.keysym) {
    case XKB_KEY_Return: case XKB_KEY_KP_Enter:
        if (sel_.size() == 1) startRename(*sel_.begin());
        return true;
    case XKB_KEY_Up: moveSelection(0, -1, e.shift); redraw(); return true;
    case XKB_KEY_Down: moveSelection(0, 1, e.shift); redraw(); return true;
    case XKB_KEY_Left: moveSelection(-1, 0, e.shift); redraw(); return true;
    case XKB_KEY_Right: moveSelection(1, 0, e.shift); redraw(); return true;
    case XKB_KEY_Home: if (!entries_.empty()) { selectOnly(0); ensureVisible(0); } redraw(); return true;
    case XKB_KEY_End:
        if (!entries_.empty()) {
            selectOnly((int)entries_.size() - 1);
            ensureVisible(lead_);
        }
        redraw();
        return true;
    case XKB_KEY_Escape:
        if (qlPid_ > 0) quickLookClose();
        else sel_.clear();
        redraw();
        return true;
    case XKB_KEY_space:
        if (typeAhead_.empty() || now() - typeAheadAt_ > 1.0f) {   // a space inside a typed name selects
            quickLook();
            return true;
        }
        break;
    case XKB_KEY_BackSpace: if (e.alt || e.shift) {} return true;
    }
    // type to select: the first name starting with what was typed in the last second
    if (e.utf32 >= 0x20 && e.utf32 != 0x7F) {
        if (now() - typeAheadAt_ > 1.0f) typeAhead_.clear();
        typeAheadAt_ = now();
        typeAhead_ += lower(utf8(e.utf32));
        for (size_t i = 0; i < entries_.size(); i++)
            if (lower(entries_[i].name).rfind(typeAhead_, 0) == 0) {
                selectOnly((int)i);
                ensureVisible((int)i);
                break;
            }
        redraw();
        return true;
    }
    return false;
}

void Files::click(const std::string& part, bool dbl) {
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
    if (part == "rename") return;   // clicks inside the name field keep editing
    if (renaming_ >= 0) commitRename();
    if (part.rfind("rclick:", 0) == 0) {
        std::string what = part.substr(7);
        if (what.rfind("item:", 0) == 0) contextMenu(std::stoi(what.substr(5)), mouseX(), mouseY());
        else if (what == "grid" || what.rfind("sort:", 0) == 0 || what.empty()) contextMenu(-1, mouseX(), mouseY());
        return;
    }
    if (part != "search" && searching_ && query_.text.empty()) searching_ = false;
    if (part.rfind("side:", 0) == 0) {
        auto pl = places();
        int i = std::stoi(part.substr(5));
        if (i >= 0 && i < (int)pl.size()) navigate(pl[i].path);
    } else if (part.rfind("item:", 0) == 0) {
        int i = std::stoi(part.substr(5));
        if (i >= (int)entries_.size()) return;
        // a press that moves far enough drags the selection (release() otherwise)
        press_ = {!dbl && !gChooser.on, false, mouseX(), mouseY(), i};
        if (clickCmd()) {   // ⌘-click: add or remove one
            if (sel_.count(i)) sel_.erase(i);
            else sel_.insert(i);
            anchor_ = lead_ = i;
        } else if (clickShift() && anchor_ >= 0) {   // shift-click: a range
            sel_.clear();
            for (int k = std::min(anchor_, i); k <= std::max(anchor_, i); k++) sel_.insert(k);
            lead_ = i;
        } else if (dbl) {
            if (!sel_.count(i)) selectOnly(i);
            if (!gChooser.on) openSelection();
            else if (entries_[i].dir) navigate(entries_[i].path);
            else if (enabled(entries_[i])) {
                if (gChooser.save) nameEdit_.set(entries_[i].name, 0, entries_[i].name.size());
                choose();
            }
        } else if (sel_.count(i) && sel_.size() > 1 && !gChooser.on) {
            // a press on a selection: it stays whole, to be dragged; a plain click picks this one (on release)
            press_.deferSelect = true;
            anchor_ = lead_ = i;
        } else {
            if (gChooser.on && !enabled(entries_[i])) return;
            selectOnly(i);
            if (gChooser.save && !entries_[i].dir) {   // picking a file fills in its name
                nameEdit_.set(entries_[i].name, 0, entries_[i].name.size());
                caretT0_ = now();
            }
        }
    } else if (part.rfind("sort:", 0) == 0) {
        setSort(std::stoi(part.substr(5)));
    } else if (part == "back") goBack();
    else if (part == "fwd") goForward();
    else if (part == "viewicons") listView_ = false;
    else if (part == "viewlist") listView_ = true;
    else if (part == "more") contextMenu(-1, mouseX() - 180, mouseY() + 18);
    else if (part == "newfolder") newFolder();
    else if (part == "pk:cancel") answer({});
    else if (part == "pk:ok") choose();
    else if (part == "pk:name") caretT0_ = now();
    else if (part == "pk:filter") {
        menu_ = {};
        menu_.open = true;
        menu_.x = mouseX();
        menu_.y = mouseY() - 8;
        for (size_t k = 0; k < gChooser.filters.size(); k++)
            menu_.items.push_back({gChooser.filters[k].name, ActFilter + (int)k, false, false, false, (int)k == gChooser.filter});
    }
    else if (part == "trashsel") trashSelection();
    else if (part == "empty") action(ActEmptyTrash);
    else if (part == "search") {
        if (!searching_) action(ActFind);
    } else if (part == "grid") {
        sel_.clear();
        anchor_ = lead_ = -1;
    }
    redraw();
}

// ======================================================================= drag and drop
// Out: a press on an item that moves 5 px drags the selection, as text/uri-list (and the GNOME
// and plain-text forms other apps look for). In: a drag carrying file URIs lands on the folder under it,
// a sidebar place (the Trash: moved there), or else this window's folder. On the same disk it is a move,
// across disks a copy; Option (or Ctrl) held copies, Shift (or ⌘) moves (sphere-compositor tells us).

namespace {

bool sameDisk(const std::string& a, const std::string& b) {
    struct stat sa, sb;
    return stat(a.c_str(), &sa) == 0 && stat(b.c_str(), &sb) == 0 && sa.st_dev == sb.st_dev;
}

bool offers(const platform::DragOffer& o, const char* mime) {
    return std::find(o.mimes.begin(), o.mimes.end(), mime) != o.mimes.end();
}

// text/uri-list ("file:///a\r\nfile:///b\r\n", # comments) or x-special/gnome-copied-files
// ("copy\nfile:///a\nfile:///b"): the local paths in it
std::vector<std::string> pathsOf(const std::string& data) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < data.size()) {
        size_t end = data.find('\n', pos);
        if (end == std::string::npos) end = data.size();
        std::string line = data.substr(pos, end - pos);
        pos = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\0')) line.pop_back();
        if (line.empty() || line[0] == '#' || line.rfind("file:", 0) != 0) continue;
        if (gchar* f = g_filename_from_uri(line.c_str(), nullptr, nullptr)) {
            std::string p = f;
            g_free(f);
            while (p.size() > 1 && p.back() == '/') p.pop_back();
            if (std::find(out.begin(), out.end(), p) == out.end()) out.push_back(p);
        }
    }
    return out;
}

} // namespace

void Files::drag(float x, float y) {
    if (!press_.armed || std::hypot(x - press_.x, y - press_.y) < 5) return;
    press_.armed = false;
    if (renaming_ >= 0 || menu_.open || alert_.open || !sel_.count(press_.item)) return;
    beginDrag();
}

void Files::release() {
    if (press_.armed && press_.deferSelect && press_.item < (int)entries_.size()) selectOnly(press_.item);
    press_.armed = false;
    redraw();
}

void Files::beginDrag() {
    auto paths = selectedPaths();
    if (paths.empty()) return;
    std::string uris, gnome = "copy", plain;
    for (auto& p : paths) {
        if (gchar* u = g_filename_to_uri(p.c_str(), nullptr, nullptr)) {
            uris += std::string(u) + "\r\n";
            gnome += "\n" + std::string(u);
            g_free(u);
        }
        plain += (plain.empty() ? "" : "\n") + p;
    }
    if (uris.empty()) return;
    // the item under the pointer on top, then (a few of) the others
    std::vector<FileEntry> shown;
    if (press_.item >= 0 && press_.item < (int)entries_.size()) shown.push_back(entries_[press_.item]);
    for (int i : sel_)
        if (i != press_.item && i < (int)entries_.size() && shown.size() < 3) shown.push_back(entries_[i]);
    size_t n = paths.size();
    bool thumbs = !isTrash();
    // out of the Trash things move (copies of trashed things aren't wanted)
    uint32_t actions = isTrash() ? platform::DndMove : platform::DndCopy | platform::DndMove;
    dragging_ = paths;
    bool ok = startDrag({{"text/uri-list", uris}, {"x-special/gnome-copied-files", gnome},
                         {"text/plain;charset=utf-8", plain}, {"text/plain", plain}},
                        actions, 132, 112, 66, 44,
                        [this, shown, n, thumbs](const Rect& f) { paintDragImage(f, shown, n, thumbs); },
                        [this](uint32_t action) {
                            dragging_.clear();
                            if (action == platform::DndMove) dirty_ = true;   // they left this folder
                            redraw();
                        });
    if (!ok) dragging_.clear();
}

// What follows the pointer: the icons (a small fanned stack for several), the name, and a count badge.
void Files::paintDragImage(const Rect& f, const std::vector<FileEntry>& shown, size_t n, bool thumbs) {
    auto& R = r();
    Rect ic{f.cx() - 32, f.y + 12, 64, 64};
    for (int k = (int)std::min<size_t>(shown.size(), 3) - 1; k >= 0; k--) {
        R.setOpacity(k ? 0.55f : 0.9f);
        drawIcon(shown[k], {ic.x + k * 7.f, ic.y - k * 4.f, 64, 64}, true, thumbs);
    }
    R.setOpacity(0.9f);
    if (!shown.empty()) {
        std::string name = ts().ellipsize(Regular, 12, shown[0].name, f.w - 14);
        float tw = ts().measure(Regular, 12, name);
        Rect lb{f.cx() - tw / 2 - 5, ic.bottom() + 6, tw + 10, 18};
        R.rect(lb, 5, kAccent);
        ts().drawIn(R, Regular, 12, lb, name, Color::white(), 1);
    }
    if (n > 1) {
        std::string c = std::to_string(n);
        float bw = std::max(20.f, ts().measure(Semibold, 11.5f, c) + 12);
        Rect b{std::min(ic.right() - 6, f.right() - bw - 1), f.y + 1, bw, 20};
        R.setOpacity(1);
        R.rect(b, 10, Color::rgb(255, 59, 48));
        ts().drawIn(R, Semibold, 11.5f, b, c, Color::white(), 1);
    }
    R.setOpacity(1);
}

Files::DropTarget Files::dropTarget(float x, float y) {
    DropTarget t;
    if (gChooser.on || alert_.open || menu_.open) return t;
    std::string h = hitAt(x, y);
    auto dragged = [&](const std::string& p) { return std::find(dragging_.begin(), dragging_.end(), p) != dragging_.end(); };
    if (h.rfind("side:", 0) == 0) {
        auto pl = places();
        int i = std::stoi(h.substr(5));
        if (i < 0 || i >= (int)pl.size() || pl[i].header || pl[i].path == kAppsPlace || dragged(pl[i].path)) return t;
        t.side = i;
        t.dest = pl[i].path;
        t.trash = pl[i].path == files::trashFiles();
        return t;
    }
    if (h.rfind("item:", 0) == 0) {
        int i = std::stoi(h.substr(5));
        if (i >= 0 && i < (int)entries_.size() && entries_[i].dir && !entries_[i].path.empty() && !isTrash()) {
            if (dragged(entries_[i].path)) return t;   // not into itself
            t.item = i;
            t.dest = entries_[i].path;
            return t;
        }
    }
    // anywhere else in the window: this folder
    if (isApps() || cwd_.empty()) return t;
    t.dest = cwd_;
    t.trash = isTrash();
    t.here = true;
    return t;
}

platform::DropAnswer Files::dragOver(const platform::DragOffer& o) {
    bool uris = offers(o, "text/uri-list"), gnome = offers(o, "x-special/gnome-copied-files");
    DropTarget t = (uris || gnome) ? dropTarget(o.x, o.y) : DropTarget{};
    // ours, into the folder they are already in: nothing to do
    if (!t.dest.empty() && o.fromUs && !dragging_.empty() &&
        std::all_of(dragging_.begin(), dragging_.end(), [&](const std::string& p) { return files::parentOf(p) == t.dest; }))
        t = {};
    // things only the source may copy don't go to the Trash
    if (t.trash && !(o.sourceActions & platform::DndMove)) t = {};
    dropItem_ = t.item;
    dropSide_ = t.side;
    dropHere_ = t.here && !t.dest.empty();
    dropFromUs_ = o.fromUs;
    if (t.dest.empty()) return {};
    platform::DropAnswer a;
    a.mime = uris ? "text/uri-list" : "x-special/gnome-copied-files";
    if (t.trash) {
        a.actions = a.preferred = platform::DndMove;
    } else {
        a.actions = platform::DndCopy | platform::DndMove;
        // Finder's rule: a move on the same disk, a copy onto another (known now only for our own drags;
        // other sources' items are checked at the drop)
        a.preferred = o.fromUs && !dragging_.empty() && !sameDisk(dragging_[0], t.dest) ? platform::DndCopy : platform::DndMove;
    }
    return a;
}

void Files::dragLeave() {
    dropItem_ = dropSide_ = -1;
    dropHere_ = false;
}

void Files::drop(float x, float y, uint32_t action, const std::string&, const std::string& data) {
    DropTarget t = dropTarget(x, y);
    dragLeave();
    std::vector<std::string> paths = pathsOf(data);
    if (t.dest.empty() || paths.empty()) return;
    if (t.trash) {
        std::vector<std::string> go;
        for (auto& p : paths)
            if (!files::inTrash(p)) go.push_back(p);
        if (go.empty()) return;
        if (std::string e = files::trash(go); !e.empty()) alert(tr("The items couldn't be moved to the Trash."), e);
        dirty_ = true;
        return;
    }
    bool move = action == platform::DndMove;
    // another app's items, from another disk: copied, as Finder does (ours were settled while dragging)
    if (move && !dropFromUs_ && !sameDisk(paths[0], t.dest)) move = false;
    // a folder can't go into itself (transfer() says so too, but only after starting)
    for (auto& p : paths)
        if (t.dest == p || t.dest.rfind(p + "/", 0) == 0) {
            alert(move ? trf("“%1” can't be moved into itself.", files::baseName(p))
                       : trf("“%1” can't be copied into itself.", files::baseName(p)), "");
            return;
        }
    transfers_.push_back(files::transfer(paths, t.dest, move));
    redraw();
}

// ======================================================================= drawing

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
            hd.add(L.label(p.label(), Semibold, 11, fg(0.38f)));
            side.add(hd);
            continue;
        }
        std::string hid = "side:" + std::to_string(i);
        bool sel = side_ == (int)i, hot = hover() == hid, target = dropSide_ == (int)i;
        ui::Node& row = L.box().row().h(32).pad(6, 0).gap(8).align(YGAlignCenter).hit(hid);
        row.onPaint([&R, sel, hot, target](const Rect& f) {
            Rect r = f.inset(0, 2);
            if (target) R.rectBorder(r, 8, Color{kAccent.r, kAccent.g, kAccent.b, 0.2f}, 2.f, kAccent);
            else if (sel) R.rect(r, 8, fg(0.09f));
            else if (hot) R.rect(r, 8, kHover);
        });
        ui::Node& ic = L.box().size(18, 18);
        int icon = p.icon;
        std::string sym = p.sym;
        ic.onPaint([this, icon, sym](const Rect& f) { symbol(f.inset(1.5f, 2), sym, Color::rgb(56, 151, 255), icon); });
        row.add(ic);
        row.add(L.label(ts().ellipsize(Regular, 13, p.label(), sideW - 2 * kSideInset - 12 - 12 - 18 - 8), Regular, 13,
                        sel ? Color::rgb(56, 151, 255) : kInk).shrink(1));
        side.add(row);
    }
    sideOuter.add(side);
    root.add(sideOuter);

    // ---- content pane: the files fill it to the top and scroll under a
    // floating Liquid Glass toolbar (Tahoe); the bars under the toolbar
    // (Save As, Trash, list columns) float with it
    ui::Node& content = L.box().column().grow().shrink(1);
    const float headH = 28;
    bool saveBar = gChooser.on && gChooser.save;
    topPad_ = toolbarH + (saveBar ? 44 : 0) + (isTrash() ? 34 : 0) + (listView_ ? headH : 0);
    ui::Node& stack = L.box().grow().shrink(1);
    ui::Node& overlay = L.box().absolute(0, 0).wPct(100).h(topPad_).column();
    // the fade runs a little past the toolbar (over the margin above the first row)
    const float fadeTail = 8;
    {
        float band = topPad_;
        bool bars = band > toolbarH;
        overlay.onPaint([&R, bars, fadeTail](const Rect& f) {
            // content under the toolbar fades into the window; under the bars
            // it stays faint so their labels read
            scrollEdge(R, {f.x, f.y, f.w, f.h + (bars ? 0 : fadeTail)}, kContent, bars ? 0.9f : 0);
            if (bars) R.rect({f.x + 8, f.bottom() - 1, f.w - 16, 1}, 0, kLine);
            R.captureBackdrop();   // the capsules refract the files under them
        });
    }
    std::string title = placeName(cwd_);
    ui::Node& tb = L.box().row().h(toolbarH).padEdge(YGEdgeLeft, 6).padEdge(YGEdgeRight, 12).gap(10).align(YGAlignCenter).hit("title");
    struct Btn { std::string part; int glyph; std::string sym; };
    auto capsuleOf = [&](std::vector<Btn> btns, std::vector<bool> enabled, int on = -1) {
        ui::Node& c = L.box().row().h(36).pad(3, 0).align(YGAlignCenter);
        c.onPaint([&R](const Rect& f) { capsule(R, f); });
        for (size_t i = 0; i < btns.size(); i++) {
            std::string hid = btns[i].part;
            int glyph = btns[i].glyph;
            std::string sym = btns[i].sym;
            bool en = enabled[i], sel = (int)i == on;
            bool hot = hover() == hid && en;
            ui::Node& b = L.box().size(38, 30).center().hit(en ? hid : "");
            b.onPaint([this, &R, glyph, sym, en, hot, sel](const Rect& f) {
                if (sel) R.rect(f, 15, fg(0.16f));
                else if (hot) R.rect(f, 15, fg(0.09f));
                symbol(f.inset(11, 8), sym, fg(en ? 0.92f : 0.30f), glyph);
            });
            c.add(b);
        }
        tb.add(c);
    };
    bool canFile = !isApps() && !isTrash();
    capsuleOf({{"back", 107, "chevron.left"}, {"fwd", 108, "chevron.right"}}, {!back_.empty(), !fwd_.empty()});
    tb.add(L.label(title, Bold, 15, kInk).shrink(1).margin(YGEdgeLeft, 2));
    tb.add(L.spacer());
    capsuleOf({{"viewicons", 109, "square.grid.2x2"}, {"viewlist", 110, "list.bullet"}}, {true, true}, listView_ ? 1 : 0);
    capsuleOf({{"newfolder", 105, "folder.badge.plus"}, {"trashsel", 127, "trash"}, {"more", 129, "ellipsis.circle"}},
              {canFile, canFile && !sel_.empty(), true});
    if (searching_ || !query_.text.empty()) {
        // the search field: filters this folder as you type
        ui::Node& sf = L.box().row().size(200, 36).pad(10, 0).gap(6).align(YGAlignCenter).hit("search");
        bool active = searching_;
        sf.onPaint([this, &R, active](const Rect& f) {
            capsule(R, f);
            if (active) R.rectBorder(f.inset(-1.5f), 19.5f, Color::black(0), 2.f, Color{kAccent.r, kAccent.g, kAccent.b, 0.7f});
            symbol({f.x + 10, f.cy() - 6.5f, 13, 13}, "magnifyingglass", fg(0.6f), 103);
        });
        sf.add(L.box().w(16));
        std::string shown = query_.text.empty() ? tr("Search") : query_.text;
        ui::Node& q = L.label(shown, Regular, 13, query_.text.empty() ? fg(0.35f) : kInk).grow().shrink(1);
        if (active)
            q.onPaintAfter([this, &R](const Rect& f) {
                float x0 = f.x + ts().measure(Regular, 13, query_.text.substr(0, query_.a()));
                float x1 = f.x + ts().measure(Regular, 13, query_.text.substr(0, query_.b()));
                if (x1 > x0) R.rect({x0, f.cy() - 8, x1 - x0, 16}, 2, Color{kAccent.r, kAccent.g, kAccent.b, 0.45f});
                float xc = f.x + ts().measure(Regular, 13, query_.text.substr(0, query_.caret));
                if (std::fmod(now() - caretT0_, 1.f) < 0.55f) R.rect({xc, f.cy() - 8, 1.5f, 16}, 0, kInk);
            });
        sf.add(q);
        tb.add(sf);
    } else {
        bool hot = hover() == "search";
        ui::Node& search = L.box().size(36, 36).center().hit("search");
        search.onPaint([this, &R, hot](const Rect& f) {
            capsule(R, f, hot);
            symbol(f.inset(10.5f), "magnifyingglass", fg(0.92f), 103);
        });
        tb.add(search);
    }
    overlay.add(tb);
    if (saveBar) buildSaveBar(overlay);

    // ---- Trash: Empty, like Finder's bar
    if (isTrash()) {
        ui::Node& bar = L.box().row().h(34).pad(14, 0).align(YGAlignCenter);
        bar.add(L.label(tr("Trash"), Semibold, 12.5f, kInk2).grow());
        bool any = !entries_.empty(), hot = hover() == "empty";
        ui::Node& b = L.box().row().h(26).pad(14, 0).center().hit(any ? "empty" : "");
        b.onPaint([&R, hot, any](const Rect& f) {
            if (any) glassControl(R, f, f.h / 2, hot);
            else R.rect(f, f.h / 2, fg(0.05f));
        });
        b.add(L.label(tr("Empty"), Medium, 12.5f, any ? kInk : fg(0.3f)));
        bar.add(b);
        overlay.add(bar);
    }

    // ---- file area (scrolls)
    ui::Node& area = L.box().absolute(0, 0).wPct(100).hPct(100).clip().hit("grid");
    ui::Node* inner;
    const float colDate = 170, colSize = 78, colKind = 130;
    auto nameField = [&](int i, float fontSize, float w, int align) -> ui::Node& {
        // the rename field, in place of the name
        ui::Node& box = L.box().w(w).h(fontSize + 8).hit("rename");
        box.onPaint([this, &R, fontSize, align](const Rect& f) {
            R.rect(f.inset(-2, 0), 4, kField);
            R.rectBorder(f.inset(-2, 0), 4, Color::black(0), 2.f, kAccent);
            float tw = ts().measure(Regular, fontSize, edit_.text);
            float x = align == 1 ? f.cx() - tw / 2 : f.x + 3;
            float x0 = x + ts().measure(Regular, fontSize, edit_.text.substr(0, edit_.a()));
            float x1 = x + ts().measure(Regular, fontSize, edit_.text.substr(0, edit_.b()));
            if (x1 > x0) R.rect({x0, f.y + 3, x1 - x0, f.h - 6}, 2, Color{kAccent.r, kAccent.g, kAccent.b, 0.55f});
            ts().drawIn(R, Regular, fontSize, {x, f.y, tw + 4, f.h}, edit_.text, kInk, 0);
            float xc = x + ts().measure(Regular, fontSize, edit_.text.substr(0, edit_.caret));
            if (std::fmod(now() - caretT0_, 1.f) < 0.55f) R.rect({xc, f.y + 3, 1.5f, f.h - 6}, 0, kInk);
        });
        (void)i;
        return box;
    };
    if (!listView_) {
        inner = &L.box().row().wrap().pad(14, 10).padEdge(YGEdgeTop, topPad_ + 10).gap(4, 6).align(YGAlignFlexStart).alignContent(YGAlignFlexStart);
        for (size_t i = 0; i < entries_.size(); i++) {
            const FileEntry& fe = entries_[i];
            bool sel = sel_.count((int)i) > 0;
            ui::Node& cell = L.box().column().size(98, 100).align(YGAlignCenter).hit("item:" + std::to_string(i));
            ui::Node& ic = L.box().size(64, 64);
            bool target = dropItem_ == (int)i;
            ic.onPaint([this, &R, sel, target, i](const Rect& f) {
                if (target) R.rectBorder(f.inset(-4), 10, Color{kAccent.r, kAccent.g, kAccent.b, 0.22f}, 2.f, kAccent);
                else if (sel) R.rect(f.inset(-3), 9, fg(0.12f));
                drawIcon(entries_[i], f, true, !isTrash());
            });
            cell.add(ic);
            if ((int)i == renaming_) {
                cell.add(nameField((int)i, 12, 96, 1).margin(YGEdgeTop, 4));
            } else {
                std::string name = ts().ellipsize(Regular, 12, fe.name, 92);
                float tw = ts().measure(Regular, 12, name);
                ui::Node& lbl = L.label(name, Regular, 12, sel ? Color::white() : enabled(fe) ? kInk : fg(0.3f), 1).w(tw + 10).h(18).margin(YGEdgeTop, 5);
                lbl.onPaint([&R, sel](const Rect& f) { if (sel) R.rect(f, 5, kAccent); });
                cell.add(lbl);
            }
            inner->add(cell);
        }
    } else {
        inner = &L.box().column().pad(8, 0).padEdge(YGEdgeTop, topPad_ + 4).padEdge(YGEdgeBottom, 4);
        for (size_t i = 0; i < entries_.size(); i++) {
            const FileEntry& fe = entries_[i];
            bool sel = sel_.count((int)i) > 0;
            ui::Node& row = L.box().row().h(24).pad(10, 0).gap(8).align(YGAlignCenter).hit("item:" + std::to_string(i));
            bool odd = i % 2;
            bool on = focused;
            bool target = dropItem_ == (int)i;
            row.onPaint([&R, sel, odd, on, target](const Rect& f) {
                if (sel) R.rect(f, 6, on ? kAccent : fg(0.16f));
                else if (odd) R.rect(f, 6, fg(0.035f));
                if (target) R.rectBorder(f, 6, Color{kAccent.r, kAccent.g, kAccent.b, sel ? 0.f : 0.18f}, 2.f, sel ? Color::white(0.9f) : kAccent);
            });
            ui::Node& ic = L.box().size(17, 17);
            ic.onPaint([this, i](const Rect& f) { drawIcon(entries_[i], f, false, !isTrash()); });
            row.add(ic);
            Color c2 = sel && on ? Color::white(0.85f) : kInk2;
            if ((int)i == renaming_) row.add(nameField((int)i, 13, 0, 0).grow().shrink(1));
            else row.add(L.label(fe.name, Regular, 13, sel && on ? Color::white() : enabled(fe) ? kInk : fg(0.3f)).grow().shrink(1));
            std::string kind = fe.app >= 0 ? tr("Application") : files::kindName(fe.type);
            std::string date = fe.app >= 0 ? "--" : dateOf(fe.mtime);
            std::string size = fe.dir || fe.app >= 0 ? "--" : humanBytes(fe.size);
            row.add(L.label(ts().ellipsize(Regular, 12, date, colDate), Regular, 12, c2).w(colDate));
            row.add(L.label(ts().ellipsize(Regular, 12, size, colSize), Regular, 12, c2, 2).w(colSize));
            row.add(L.label(ts().ellipsize(Regular, 12, kind, colKind), Regular, 12, c2).w(colKind).margin(YGEdgeLeft, 14));
            inner->add(row);
        }
    }
    inner->relative(0, -scroll_);
    area.add(*inner);
    if (entries_.empty()) {
        ui::Node& empty = L.box().absolute(0, 0).wPct(100).hPct(100).padEdge(YGEdgeTop, topPad_).center();
        std::string msg = !query_.text.empty() ? tr("No Results") : isTrash() ? tr("The Trash is empty") : tr("This folder is empty");
        empty.add(L.label(msg, Medium, 13, fg(0.35f)));
        area.add(empty);
    }
    area.onPaintAfter([this, inner](const Rect& f) {
        maxScroll_ = std::max(0.f, inner->frame.h - f.h);
        scroll_ = std::clamp(scroll_, 0.f, maxScroll_);
        areaH_ = f.h - topPad_;   // what is not under the toolbar
        cols_ = std::max(1, (int)((f.w - 28 + 4) / 102));
        if (dropHere_)   // a drag from elsewhere would land in this folder
            r().rectBorder({f.x + 4, f.y + topPad_ + 2, f.w - 8, f.h - topPad_ - 6}, 10, Color::black(0), 3.f,
                           Color{kAccent.r, kAccent.g, kAccent.b, 0.8f});
    });
    if (listView_) {
        ui::Node& head = L.box().row().h(headH).padEdge(YGEdgeLeft, 18).padEdge(YGEdgeRight, 18).gap(8).align(YGAlignCenter);
        head.add(L.box().w(17));
        auto col = [&](const std::string& name, int k, float w, int align) {
            bool on = sortKey_ == k;
            ui::Node& c = L.box().row().h(28).align(YGAlignCenter).gap(4).hit("sort:" + std::to_string(k));
            if (w > 0) c.w(w);
            else c.grow().shrink(1);
            if (align == 2) c.justify(YGJustifyFlexEnd);
            c.add(L.label(w > 0 ? ts().ellipsize(on ? Semibold : Medium, 11.5f, name, w - (on ? 13 : 0)) : name,
                          on ? Semibold : Medium, 11.5f, on ? kInk : kInk2));
            if (on) {
                ui::Node& ch = L.box().size(9, 9);
                bool desc = sortDesc_;
                ch.onPaint([this, desc](const Rect& f) { symbol(f, desc ? "chevron.up" : "chevron.down", kInk2, desc ? 104 : 102); });
                c.add(ch);
            }
            return &c;
        };
        head.add(*col(tr("Name"), 0, 0, 0));
        head.add(*col(tr("Date Modified"), 1, colDate, 0));
        head.add(*col(tr("Size"), 2, colSize, 2));
        head.add(col(tr("Kind"), 3, colKind, 0)->margin(YGEdgeLeft, 14));
        overlay.add(head);
    }
    stack.add(area);
    stack.add(overlay);
    content.add(stack);

    ui::Node& status = L.box().row().h(26).center();
    status.onPaint([&R](const Rect& f) { R.rect({f.x, f.y, f.w, 1}, 0, kLine); });
    std::string st;
    if (!transfers_.empty()) {
        int n = 0;
        bool move = true;
        for (auto& t : transfers_) {
            n += t->count;
            move = move && t->move;
        }
        st = move ? trn("Moving %1 item…", "Moving %1 items…", n) : trn("Copying %1 item…", "Copying %1 items…", n);
    } else {
        long long n = (long long)entries_.size();
        std::string avail = humanBytes(freeBytes_);
        if (sel_.empty()) st = hasFree_ ? trnf(N_("%1 item, %2 available"), N_("%1 items, %2 available"), n, avail)
                                        : trn("%1 item", "%1 items", n);
        else st = hasFree_ ? trf("%1 of %2 selected, %3 available", sel_.size(), n, avail) : trf("%1 of %2 selected", sel_.size(), n);
    }
    status.add(L.label(st, Regular, 11.5f, kInk2));
    if (gChooser.on) buildPanelBar(content);
    else content.add(status);
    root.add(content);

    if (menu_.open) buildMenu(root);
    if (alert_.open) buildAlert(root);
}

void Files::buildMenu(ui::Node& root) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    root.add(L.box().absolute(0, 0).size(W.w, W.h).hit("dismiss"));
    const float itemH = 22, sepH = 11;
    float w = 0, h = 12;
    for (auto& c : menu_.items) {
        if (!c.sep) w = std::max(w, ts().measure(c.header ? Semibold : Regular, c.header ? 11 : 13, c.label));
        h += c.sep ? sepH : itemH;
    }
    w = std::max(w + 52, 180.f);
    float x = std::clamp(menu_.x - W.x, 8.f, W.w - w - 8);
    float y = menu_.y - W.y;
    if (y + h > W.h - 8) y = std::max(8.f, y - h);   // opens upwards near the bottom
    ui::Node& menu = L.box().absolute(x, y).size(w, h).column().pad(6);
    menu.onPaint([&R](const Rect& f) {
        popoverGlass(R, f, kMenuR);
    });
    for (size_t i = 0; i < menu_.items.size(); i++) {
        const CItem& c = menu_.items[i];
        if (c.sep) {
            ui::Node& s = L.box().h(sepH);
            s.onPaint([&R](const Rect& f) { R.rect({f.x + 10, f.cy(), f.w - 20, 1}, 0, fg(0.12f)); });
            menu.add(s);
            continue;
        }
        std::string hid = c.header || c.disabled ? "" : "cm:" + std::to_string(i);
        bool hot = !hid.empty() && hover() == hid;
        bool checked = c.checked;
        ui::Node& it = L.box().row().h(itemH).align(YGAlignCenter).hit(hid.empty() ? "dismiss" : hid);
        it.onPaint([this, &R, hot, checked](const Rect& f) {
            if (hot) R.rect(f, kMenuHiR, kMenuAccent);
            if (checked) symbol({f.x + 7, f.cy() - 5.5f, 12, 11}, "checkmark", hot ? Color::white() : kInk, 0);
        });
        it.add(L.box().w(24));
        Color col = c.header ? fg(0.45f) : c.disabled ? fg(0.3f) : hot ? Color::white() : kInk;
        it.add(L.label(c.label, c.header ? Semibold : Regular, c.header ? 11 : 13, col));
        menu.add(it);
    }
    root.add(menu);
}

void Files::buildAlert(ui::Node& root) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    ui::Node& dim = L.box().absolute(0, 0).size(W.w, W.h).center().hit("dismiss-alert");
    dim.onPaint([&R](const Rect& f) { R.rect(f, kWinR, Color::black(0.25f)); });
    ui::Node& card = L.box().column().w(340).pad(20, 18).gap(6);
    card.onPaint([&R](const Rect& f) {
        popoverGlass(R, f, 22);
    });
    // wrap the text by hand: labels are one line
    auto wrap = [&](const std::string& t, Font f, float size, float maxW) { return wrapText(f, size, t, maxW); };
    for (auto& l : wrap(alert_.title, Bold, 13.5f, 300)) card.add(L.label(l, Bold, 13.5f, kInk).h(18));
    card.add(L.box().h(2));
    for (auto& l : wrap(alert_.msg, Regular, 12, 300)) card.add(L.label(l, Regular, 12, fg(0.75f)).h(16));
    ui::Node& btns = L.box().row().gap(8).justify(YGJustifyFlexEnd).margin(YGEdgeTop, 12);
    for (size_t i = 0; i < alert_.buttons.size(); i++) {
        std::string hid = "alert:" + std::to_string(i);
        bool def = i + 1 == alert_.buttons.size(), hot = hover() == hid;
        ui::Node& b = L.box().h(26).pad(16, 0).center().hit(hid);
        b.onPaint([&R, def, hot](const Rect& f) {
            R.rect(f, 8, def ? (hot ? Color::rgb(30, 120, 255) : kAccent) : fg(hot ? 0.22f : 0.14f));
        });
        b.add(L.label(tr(alert_.buttons[i].first), Medium, 13, def ? Color::white() : kInk));
        btns.add(b);
    }
    card.add(btns);
    dim.add(card);
    root.add(dim);
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && !strcmp(argv[1], "--quicklook")) return finder::runQuickLook(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "--info")) return finder::runInfo(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "--portal")) return finder::runPortal(argc, argv);
    std::vector<char*> rest = {argv[0]};
    if (argc > 2 && !strcmp(argv[1], "--choose")) {
        // sphere-files --choose open|save [--multiple] [--directory] [--save-files] [--title T] [--accept L] [--folder DIR]
        //              [--name N] [--filter "Name<TAB>0<TAB>*.png<TAB>1<TAB>image/png"]... [--current-filter I]
        gChooser.on = true;
        gChooser.save = !strcmp(argv[2], "save");
        for (int i = 3; i < argc; i++) {
            auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
            std::string a = argv[i];
            if (a == "--multiple") gChooser.multiple = true;
            else if (a == "--directory") gChooser.directory = true;
            else if (a == "--save-files") gChooser.saveFiles = true;
            else if (a == "--title") gChooser.title = next();
            else if (a == "--accept") gChooser.accept = next();
            else if (a == "--folder") gChooser.folder = next();
            else if (a == "--name") gChooser.name = next();
            else if (a == "--current-filter") gChooser.filter = atoi(next().c_str());
            else if (a == "--filter") {
                std::string spec = next();
                std::vector<std::string> parts;
                for (size_t p = 0;;) {
                    size_t t = spec.find('\t', p);
                    parts.push_back(spec.substr(p, t == std::string::npos ? std::string::npos : t - p));
                    if (t == std::string::npos) break;
                    p = t + 1;
                }
                Filter f;
                f.name = parts.empty() ? "" : parts[0];
                for (size_t k = 1; k + 1 < parts.size(); k += 2) f.pats.push_back({atoi(parts[k].c_str()), parts[k + 1]});
                gChooser.filters.push_back(f);
            } else rest.push_back(argv[i]);
        }
        if (gChooser.filter >= (int)gChooser.filters.size()) gChooser.filter = 0;
        argv = rest.data();
        argc = (int)rest.size();
    }
    signal(SIGPIPE, SIG_IGN);   // the Quick Look window may close while we write to it
    Files app;
    int rc = app.run(argc, argv);
    if (gChooser.on && !gChooser.answered) {   // closed with the red button: cancelled
        printf("cancel\n");
        fflush(stdout);
    }
    return rc;
}
