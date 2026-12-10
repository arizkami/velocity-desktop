#include "sphere/appindex.h"
#include "sphere/i18n.h"
#include "sphere/sysinfo.h"

#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace sphere::apps {

const char* categoryName(int c) {
    // English: shown through tr()
    static const char* names[] = {N_("All"), N_("Productivity"), N_("Creativity"), N_("Utilities"), N_("Developer"),
                                  N_("Entertainment"), N_("Social"), N_("Games"), N_("Other")};
    return c >= 0 && c < CategoryCount ? names[c] : "Other";
}

static std::string lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
static bool exists(const std::string& p) { return access(p.c_str(), R_OK) == 0; }

const std::string& App::displayName() const {
    if (i18n::thai() && !nameTh.empty()) return nameTh;
    return sphere ? tr(name) : name;
}
const std::string& App::displayGeneric() const { return i18n::thai() && !genericTh.empty() ? genericTh : generic; }
const std::string& App::displayComment() const { return i18n::thai() && !commentTh.empty() ? commentTh : comment; }

// ------------------------------------------------------------------ icons
static std::vector<std::string> dataDirs() {
    std::vector<std::string> out;
    const char* xh = getenv("XDG_DATA_HOME");
    out.push_back(xh && *xh ? xh : sysinfo::homeDir() + "/.local/share");
    const char* xd = getenv("XDG_DATA_DIRS");
    std::string dirs = xd && *xd ? xd : "/usr/local/share:/usr/share";
    size_t a = 0;
    while (a <= dirs.size()) {
        size_t b = dirs.find(':', a);
        if (b == std::string::npos) b = dirs.size();
        std::string d = dirs.substr(a, b - a);
        while (d.size() > 1 && d.back() == '/') d.pop_back();
        if (!d.empty() && std::find(out.begin(), out.end(), d) == out.end()) out.push_back(d);
        a = b + 1;
    }
    for (const char* extra : {"/var/lib/flatpak/exports/share", "/var/lib/snapd/desktop"}) {
        if (std::find(out.begin(), out.end(), extra) == out.end()) out.push_back(extra);
    }
    return out;
}

static std::string currentIconTheme() {
    GSettingsSchemaSource* src = g_settings_schema_source_get_default();
    GSettingsSchema* sc = src ? g_settings_schema_source_lookup(src, "org.gnome.desktop.interface", TRUE) : nullptr;
    if (!sc) return "hicolor";
    g_settings_schema_unref(sc);
    GSettings* gs = g_settings_new("org.gnome.desktop.interface");
    gchar* v = g_settings_get_string(gs, "icon-theme");
    std::string t = v ? v : "";
    g_free(v);
    g_object_unref(gs);
    return t.empty() ? "hicolor" : t;
}

// One icon theme: its directories that hold application icons, best first.
struct ThemeDirs {
    std::vector<std::string> dirs;
    std::vector<std::string> inherits;
};

static int sizeScore(const std::string& sizeDir) {
    if (sizeDir == "scalable") return 1000;
    int n = atoi(sizeDir.c_str());
    if (sizeDir.find("@2x") != std::string::npos) n *= 2;
    if (n >= 256) return 900 - (n - 256) / 8;     // 256 best, then larger
    return n * 3;                                 // 128 → 384, 48 → 144
}

static ThemeDirs scanTheme(const std::string& name, const std::vector<std::string>& bases) {
    ThemeDirs td;
    std::vector<std::pair<int, std::string>> found;
    for (const auto& base : bases) {
        std::string root = base + "/" + name;
        std::error_code ec;
        if (!fs::is_directory(root, ec)) continue;
        if (td.inherits.empty()) {
            std::ifstream in(root + "/index.theme");
            std::string line;
            while (std::getline(in, line)) {
                if (line.rfind("Inherits=", 0) != 0) continue;
                std::string v = line.substr(9);
                size_t a = 0;
                while (a <= v.size()) {
                    size_t b = v.find(',', a);
                    if (b == std::string::npos) b = v.size();
                    if (b > a) td.inherits.push_back(v.substr(a, b - a));
                    a = b + 1;
                }
                break;
            }
        }
        // <size>/<context> (hicolor, Yaru, Adwaita) and <context>/<size> (some older themes)
        for (auto& d1 : fs::directory_iterator(root, ec)) {
            if (!d1.is_directory(ec)) continue;
            std::string n1 = d1.path().filename();
            for (auto& d2 : fs::directory_iterator(d1.path(), ec)) {
                if (!d2.is_directory(ec)) continue;
                std::string n2 = d2.path().filename();
                std::string size, ctx;
                if (n1 == "scalable" || isdigit((unsigned char)n1[0])) { size = n1; ctx = n2; }
                else if (n2 == "scalable" || isdigit((unsigned char)n2[0])) { size = n2; ctx = n1; }
                else continue;
                if (size.find("symbolic") != std::string::npos || ctx == "symbolic") continue;
                // application icons first; categories/devices/places as a fallback for
                // entries that name a generic icon (preferences-system-network)
                int ctxScore = ctx == "apps" || ctx == "applications" ? 10000
                             : ctx == "categories" || ctx == "devices" || ctx == "places" || ctx == "legacy" ? 5000 : -1;
                if (ctxScore < 0) continue;
                found.push_back({ctxScore + sizeScore(size), d2.path().string()});
            }
        }
    }
    std::stable_sort(found.begin(), found.end(), [](auto& a, auto& b) { return a.first > b.first; });
    for (auto& f : found) td.dirs.push_back(f.second);
    return td;
}

class IconResolver {
public:
    IconResolver() {
        for (const auto& d : dataDirs()) bases_.push_back(d + "/icons");
        bases_.insert(bases_.begin() + 1, sysinfo::homeDir() + "/.icons");
        std::vector<std::string> queue = {currentIconTheme()};
        std::set<std::string> seen;
        while (!queue.empty()) {
            std::string t = queue.front();
            queue.erase(queue.begin());
            if (!seen.insert(t).second) continue;
            ThemeDirs td = scanTheme(t, bases_);
            chain_.push_back(td.dirs);
            for (auto& i : td.inherits) queue.push_back(i);
        }
        if (!seen.count("hicolor")) chain_.push_back(scanTheme("hicolor", bases_).dirs);
        for (const auto& d : dataDirs()) pixmaps_.push_back(d + "/pixmaps");
    }
    std::string find(const std::string& name) const {
        if (name.empty()) return "";
        if (name[0] == '/') return exists(name) ? name : "";
        for (const auto& dirs : chain_)
            for (const auto& d : dirs)
                for (const char* ext : {".svg", ".png"}) {
                    std::string p = d + "/" + name + ext;
                    if (exists(p)) return p;
                }
        for (const auto& d : pixmaps_)
            for (const char* ext : {".svg", ".png", ".xpm", ""}) {
                std::string p = d + "/" + name + ext;
                if (exists(p) && !fs::is_directory(p)) return p;
            }
        return "";
    }

private:
    std::vector<std::string> bases_, pixmaps_;
    std::vector<std::vector<std::string>> chain_;
};

static std::string iconFor(GAppInfo* info, const IconResolver& res) {
    GIcon* ic = g_app_info_get_icon(info);
    if (!ic) return "";
    if (G_IS_FILE_ICON(ic)) {
        gchar* p = g_file_get_path(g_file_icon_get_file(G_FILE_ICON(ic)));
        std::string s = p ? p : "";
        g_free(p);
        return exists(s) ? s : "";
    }
    if (G_IS_THEMED_ICON(ic)) {
        const gchar* const* names = g_themed_icon_get_names(G_THEMED_ICON(ic));
        // full-colour icons first; the "-symbolic" names GIO adds are monochrome glyphs
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; names && names[i]; i++) {
                std::string n = names[i];
                bool sym = n.size() > 9 && n.compare(n.size() - 9, 9, "-symbolic") == 0;
                if (sym != (pass == 1)) continue;
                if (std::string p = res.find(n); !p.empty() && (pass == 1 || p.find("-symbolic") == std::string::npos))
                    return p;
            }
    }
    return "";
}

// Apps that have a hand-drawn tile in SphereOS's icon theme (icons/tahoe...).
static std::string themeFileFor(const std::string& id, const std::string& name) {
    static const std::vector<std::pair<const char*, const char*>> byId = {
        {"firefox", "Firefox"}, {"google-chrome", "Google Chrome"}, {"microsoft-edge", "Microsoft Edge"},
        {"code", "Visual Studio Code"}, {"com.visualstudio.code", "Visual Studio Code"}, {"discord", "Discord"},
        {"spotify", "Spotify"}, {"steam", "Steam"}, {"telegram", "Telegram"}, {"obs", "OBS Studio"},
        {"com.obsproject.studio", "OBS Studio"}, {"vlc", "VLC"}, {"com.anthropic.claude", "Claude"},
        {"whatsapp", "WhatsApp"}, {"org.gnome.calculator", "Calculator"}, {"gnome-calculator", "Calculator"},
        {"org.gnome.calendar", "Calendar"}, {"org.gnome.clocks", "Clock"}, {"org.gnome.contacts", "Contacts"},
        {"org.gnome.weather", "Weather"}, {"org.gnome.maps", "Maps"}, {"gnome-system-monitor", "Activity Monitor"},
        {"org.gnome.systemmonitor", "Activity Monitor"}, {"org.gnome.loupe", "Preview"}, {"org.gnome.evince", "Preview"},
        {"org.gnome.papers", "Preview"}, {"org.gnome.texteditor", "TextEdit"}, {"org.gnome.totem", "QuickTime Player"},
        {"org.gnome.showtime", "QuickTime Player"}, {"org.gnome.rhythmbox3", "Music"}, {"org.gnome.music", "Music"},
        {"snap-store", "App Store"}, {"org.gnome.software", "App Store"}, {"io.snapcraft.store", "App Store"},
        {"org.gnome.deja-dup", "Time Machine"}, {"org.gnome.snapshot", ""},
    };
    std::string base = lower(id);
    if (base.size() > 8 && base.compare(base.size() - 8, 8, ".desktop") == 0) base.resize(base.size() - 8);
    if (size_t u = base.find('_'); u != std::string::npos) base = base.substr(u + 1);   // snap: firefox_firefox
    for (auto& [k, f] : byId)
        if (base == k || base.rfind(std::string(k) + "-", 0) == 0) return f;
    std::string n = lower(name);
    for (auto& [k, f] : byId)
        if (*f && n == lower(f)) return f;
    return "";
}

static int categoryFrom(const std::string& cats, const std::string& name) {
    auto has = [&](const char* c) {
        std::string k = std::string(";") + c + ";";
        return (";" + cats).find(k) != std::string::npos;
    };
    if (has("Game")) return Games;
    if (has("Development") || has("IDE")) return Developer;
    if (has("Chat") || has("InstantMessaging") || has("IRCClient") || has("VideoConference") || has("Telephony"))
        return Social;
    if (has("Graphics") || has("Photography") || has("2DGraphics") || has("3DGraphics") || has("VectorGraphics") ||
        has("RasterGraphics") || has("AudioVideoEditing") || has("Sequencer") || has("Midi") || has("Mixer"))
        return Creativity;
    if (has("AudioVideo") || has("Audio") || has("Video") || has("Player") || has("TV")) return Entertainment;
    if (has("Office") || has("WebBrowser") || has("Email") || has("Calendar") || has("ContactManagement") ||
        has("Finance") || has("Education") || has("Science") || has("Network"))
        return Productivity;
    if (has("Utility") || has("System") || has("Settings") || has("FileManager") || has("TerminalEmulator") ||
        has("Accessibility") || has("Monitor") || has("Archiving") || has("Core"))
        return Utilities;
    std::string n = lower(name);
    if (n.find("game") != std::string::npos) return Games;
    return Other;
}

// --------------------------------------------------------------- scanning
static std::vector<App> gApps;
static bool gScanned = false;
static time_t gScanTime = 0;

static time_t newestAppDir() {
    time_t t = 0;
    for (const auto& d : dataDirs()) {
        struct stat st {};
        if (stat((d + "/applications").c_str(), &st) == 0) t = std::max(t, st.st_mtime);
    }
    return t;
}

void rescan() {
    gScanned = true;
    gScanTime = newestAppDir();
    IconResolver res;
    std::vector<App> out;

    // SphereOS's own apps first (they are separate processes started by the shell)
    // (the Thai names are po/th/common.po's, here too so Spotlight finds them in either language)
    struct Own { const char* appId; const char* name; const char* theme; const char* search; const char* thaiName; };
    for (const Own& o : {Own{"files", "Files", "Finder", "files finder file manager folders", "ไฟล์ ไฟล์ โฟลเดอร์"},
                         Own{"terminal", "Terminal", "Terminal", "terminal shell console command line", "เทอร์มินัล"},
                         Own{"settings", "System Settings", "Settings", "system settings preferences control", "การตั้งค่าระบบ"},
                         Own{"activity", "Activity Monitor", "Activity Monitor", "activity monitor task manager processes cpu memory system monitor top kill", "ตัวตรวจสอบกิจกรรม"},
                         Own{"mission-control", "Mission Control", "", "mission control windows expose overview spaces", nullptr}}) {
        App a;
        a.id = std::string("sphere:") + o.appId;
        a.name = o.name;
        a.themeFile = o.theme;
        a.search = lower(std::string(o.name) + " " + o.search + " sphere");
        if (o.thaiName) {
            a.nameTh = o.thaiName;
            a.search += " " + a.nameTh;
        }
        a.category = Utilities;
        a.sphere = true;
        a.sphereAppId = o.appId;
        if (std::string(o.appId) != "mission-control") a.exec = std::string("sphere-") + o.appId;
        out.push_back(std::move(a));
    }

    GList* list = g_app_info_get_all();
    std::set<std::string> seenNames;
    for (GList* l = list; l; l = l->next) {
        GAppInfo* info = G_APP_INFO(l->data);
        if (!g_app_info_should_show(info)) continue;
        const char* id = g_app_info_get_id(info);
        if (!id) continue;
        std::string sid = id;
        if (sid.rfind("org.sphere.", 0) == 0) continue;   // our own entries are listed above
        App a;
        a.id = sid;
        a.name = g_app_info_get_display_name(info) ? g_app_info_get_display_name(info) : g_app_info_get_name(info);
        if (a.name.empty()) continue;
        const char* desc = g_app_info_get_description(info);
        a.comment = desc ? desc : "";
        std::string cats;
        if (G_IS_DESKTOP_APP_INFO(info)) {
            GDesktopAppInfo* di = G_DESKTOP_APP_INFO(info);
            if (const char* g = g_desktop_app_info_get_generic_name(di)) a.generic = g;
            if (const char* c = g_desktop_app_info_get_categories(di)) cats = c;
            if (const char* const* kw = g_desktop_app_info_get_keywords(di))
                for (int i = 0; kw[i]; i++) a.search += std::string(" ") + kw[i];
            // both languages' names, whatever this process's locale (GLib picks one by $LANG):
            // the untranslated Name= for English, Name[th] for Thai
            auto key = [di](const char* k) {
                char* v = g_desktop_app_info_get_string(di, k);
                std::string s = v ? v : "";
                g_free(v);
                return s;
            };
            if (std::string n = key("Name"); !n.empty()) a.name = n;
            if (std::string g = key("GenericName"); !g.empty()) a.generic = g;
            if (std::string c = key("Comment"); !c.empty()) a.comment = c;
            for (const char* loc : {"th_TH", "th"}) {
                std::string sfx = std::string("[") + loc + "]";
                if (a.nameTh.empty()) a.nameTh = key(("Name" + sfx).c_str());
                if (a.genericTh.empty()) a.genericTh = key(("GenericName" + sfx).c_str());
                if (a.commentTh.empty()) a.commentTh = key(("Comment" + sfx).c_str());
                if (char* kw = g_desktop_app_info_get_string(di, ("Keywords" + sfx).c_str())) {
                    a.search += std::string(" ") + kw;
                    g_free(kw);
                }
            }
            a.search += " " + a.nameTh + " " + a.genericTh;
        }
        const char* exe = g_app_info_get_executable(info);
        if (exe) a.exec = fs::path(exe).filename().string();
        a.search = lower(a.name + " " + a.generic + " " + a.search + " " + (exe ? fs::path(exe).filename().string() : "") +
                         " " + sid);
        a.category = categoryFrom(cats, a.name);
        a.iconPath = iconFor(info, res);
        a.themeFile = themeFileFor(sid, a.name);
        out.push_back(std::move(a));
    }
    g_list_free_full(list, g_object_unref);

    // alphabetical, ours mixed in (ties: ours first)
    std::sort(out.begin(), out.end(), [](const App& x, const App& y) {
        gchar* a = g_utf8_casefold(x.name.c_str(), -1);
        gchar* b = g_utf8_casefold(y.name.c_str(), -1);
        int r = g_utf8_collate(a, b);
        g_free(a);
        g_free(b);
        return r < 0 || (r == 0 && x.sphere && !y.sphere);
    });
    gApps = std::move(out);
}

const std::vector<App>& all() {
    if (!gScanned) rescan();
    return gApps;
}

bool changedOnDisk() { return gScanned && newestAppDir() > gScanTime; }

bool launch(const App& a, const std::string& token, std::string* error) {
    if (a.sphere) return false;
    GDesktopAppInfo* info = g_desktop_app_info_new(a.id.c_str());
    if (!info) {
        if (error) *error = tr("The application is no longer installed.");
        return false;
    }
    GAppLaunchContext* ctx = g_app_launch_context_new();
    if (!token.empty()) {
        g_app_launch_context_setenv(ctx, "XDG_ACTIVATION_TOKEN", token.c_str());
        g_app_launch_context_setenv(ctx, "DESKTOP_STARTUP_ID", token.c_str());
    }
    GError* err = nullptr;
    gboolean ok = g_app_info_launch(G_APP_INFO(info), nullptr, ctx, &err);
    if (!ok && error) *error = err ? std::string(err->message) : tr("Could not start the application.");
    if (err) g_error_free(err);
    g_object_unref(ctx);
    g_object_unref(info);
    if (ok) noteLaunched(a.id);
    return ok;
}

std::string findIcon(const std::string& name) {
    static IconResolver* res = new IconResolver();
    return res->find(name);
}

bool openUri(const std::string& uri, const std::string& token) {
    GAppLaunchContext* ctx = g_app_launch_context_new();
    if (!token.empty()) {
        g_app_launch_context_setenv(ctx, "XDG_ACTIVATION_TOKEN", token.c_str());
        g_app_launch_context_setenv(ctx, "DESKTOP_STARTUP_ID", token.c_str());
    }
    gboolean ok = g_app_info_launch_default_for_uri(uri.c_str(), ctx, nullptr);
    g_object_unref(ctx);
    return ok;
}

// ----------------------------------------------------------------- recent
static std::string recentPath() {
    const char* xc = getenv("XDG_CONFIG_HOME");
    std::string dir = (xc && *xc ? std::string(xc) : sysinfo::homeDir() + "/.config") + "/sphereos";   // next to settings.conf
    return dir + "/recent-apps";
}

std::vector<std::string> recent() {
    std::vector<std::string> out;
    std::ifstream in(recentPath());
    std::string line;
    while (std::getline(in, line))
        if (!line.empty()) out.push_back(line);
    return out;
}

void noteLaunched(const std::string& id) {
    auto r = recent();
    r.erase(std::remove(r.begin(), r.end(), id), r.end());
    r.insert(r.begin(), id);
    if (r.size() > 12) r.resize(12);
    std::error_code ec;
    fs::create_directories(fs::path(recentPath()).parent_path(), ec);
    std::ofstream out(recentPath());
    for (auto& s : r) out << s << "\n";
}

} // namespace sphere::apps
