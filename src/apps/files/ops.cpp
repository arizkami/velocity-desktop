#include "ops.h"
#include "sphere/appindex.h"
#include "sphere/i18n.h"

#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

namespace files {

static std::string takeError(GError* e, const std::string& fallback) {
    std::string s = e && e->message ? e->message : fallback;
    if (e) g_error_free(e);
    return s;
}

// ------------------------------------------------------------------ names
std::string baseName(const std::string& path) {
    if (path == "/") return "/";
    size_t p = path.find_last_of('/');
    return p == std::string::npos ? path : path.substr(p + 1);
}

std::string parentOf(const std::string& path) {
    size_t p = path.find_last_of('/');
    if (p == std::string::npos) return ".";
    return p == 0 ? "/" : path.substr(0, p);
}

std::string join(const std::string& dir, const std::string& name) { return (dir == "/" ? "" : dir) + "/" + name; }

static bool exists(const std::string& p) {
    std::error_code ec;
    return fs::symlink_status(p, ec).type() != fs::file_type::not_found && !ec;
}

std::string freeName(const std::string& dir, const std::string& name, bool copy) {
    // the extension stays at the end ("photo copy.jpg"); folders and dot-files have none
    std::string stem = name, ext;
    size_t dot = name.find_last_of('.');
    bool isDir = fs::is_directory(join(dir, name));
    if (!isDir && dot != std::string::npos && dot > 0 && name.size() - dot <= 8) {
        stem = name.substr(0, dot);
        ext = name.substr(dot);
    }
    if (copy) {
        // the new name is in the user's language, as a Mac names copies ("x copy", Thai "x สำเนา")
        const std::string word = " " + tr("copy");
        // copying a copy: "x copy" -> "x copy 2", not "x copy copy"
        size_t c = stem.rfind(word);
        if (c != std::string::npos) {
            std::string tail = stem.substr(c + word.size());
            bool num = tail.empty() || (tail[0] == ' ' && tail.find_first_not_of("0123456789", 1) == std::string::npos);
            if (num) stem = stem.substr(0, c);
        }
        std::string n = stem + word + ext;
        for (int i = 2; exists(join(dir, n)); i++) n = stem + word + " " + std::to_string(i) + ext;
        return n;
    }
    std::string n = name;
    for (int i = 2; exists(join(dir, n)); i++) n = stem + " " + std::to_string(i) + ext;
    return n;
}

std::string checkName(const std::string& name) {
    if (name.empty()) return tr("A name can't be empty.");
    if (name == "." || name == "..") return trf("The name “%1” is reserved by the system.", name);
    if (name.find('/') != std::string::npos) return tr("A name can't contain “/”.");
    if (name.size() > 255) return tr("The name is too long.");
    return "";
}

// ------------------------------------------------------------------ simple operations
std::string makeFolder(const std::string& dir, std::string* made) {
    // a new folder's name is in the user's language, as on a Mac; it is only a name on disk after that
    std::string n = freeName(dir, tr("untitled folder"), false);
    std::error_code ec;
    if (!fs::create_directory(join(dir, n), ec)) return ec ? ec.message() : tr("The folder couldn't be created.");
    if (made) *made = join(dir, n);
    return "";
}

std::string renameTo(const std::string& path, const std::string& newName, std::string* newPath) {
    if (std::string bad = checkName(newName); !bad.empty()) return bad;
    std::string to = join(parentOf(path), newName);
    if (newPath) *newPath = to;
    if (to == path) return "";
    // only the case changes: rename() is fine; anything else must not overwrite
    bool sameFile = false;
    std::error_code ec;
    if (exists(to)) sameFile = fs::equivalent(path, to, ec);
    if (exists(to) && !sameFile) return trf("The name “%1” is already taken. Please choose a different name.", newName);
    if (rename(path.c_str(), to.c_str()) != 0) return strerror(errno);
    return "";
}

std::string trashFiles() { return std::string(g_get_user_data_dir()) + "/Trash/files"; }
static std::string trashInfo(const std::string& trashed) {
    return std::string(g_get_user_data_dir()) + "/Trash/info/" + baseName(trashed) + ".trashinfo";
}

bool inTrash(const std::string& path) {
    std::string t = trashFiles();
    return path == t || path.rfind(t + "/", 0) == 0;
}

std::string trash(const std::vector<std::string>& paths) {
    for (auto& p : paths) {
        GFile* f = g_file_new_for_path(p.c_str());
        GError* e = nullptr;
        bool ok = g_file_trash(f, nullptr, &e);
        g_object_unref(f);
        if (!ok) return trf("“%1” can't be moved to the Trash: %2", baseName(p), takeError(e, tr("unknown error")));
    }
    return "";
}

std::string trashOrigin(const std::string& trashed) {
    std::ifstream in(trashInfo(trashed));
    std::string line;
    while (std::getline(in, line))
        if (line.rfind("Path=", 0) == 0) {
            gchar* u = g_uri_unescape_string(line.c_str() + 5, nullptr);
            std::string r = u ? u : "";
            g_free(u);
            if (!r.empty() && r[0] != '/') r = std::string(g_get_user_data_dir()) + "/" + r;   // relative to the trash's drive
            return r;
        }
    return "";
}

std::string putBack(const std::string& trashed) {
    std::string to = trashOrigin(trashed);
    if (to.empty()) return trf("SphereOS doesn't know where “%1” came from.", baseName(trashed));
    if (exists(to)) return trf("An item named “%1” already exists in “%2”.", baseName(to), baseName(parentOf(to)));
    std::error_code ec;
    fs::create_directories(parentOf(to), ec);
    if (rename(trashed.c_str(), to.c_str()) != 0) {
        if (errno != EXDEV) return strerror(errno);
        fs::copy(trashed, to, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
        if (ec) return ec.message();
        fs::remove_all(trashed, ec);
    }
    unlink(trashInfo(trashed).c_str());
    return "";
}

std::string emptyTrash() {
    std::string err;
    for (const char* sub : {"/Trash/files", "/Trash/info", "/Trash/expunged"}) {
        std::string d = std::string(g_get_user_data_dir()) + sub;
        std::error_code ec;
        for (auto it = fs::directory_iterator(d, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            std::error_code e2;
            fs::remove_all(it->path(), e2);
            if (e2 && err.empty()) err = it->path().filename().string() + ": " + e2.message();
        }
    }
    return err;
}

size_t trashCount() {
    std::error_code ec;
    size_t n = 0;
    for (auto it = fs::directory_iterator(trashFiles(), ec); !ec && it != fs::directory_iterator(); it.increment(ec)) n++;
    return n;
}

// ------------------------------------------------------------------ opening
std::string contentType(const std::string& path, bool dir) {
    if (dir) return "inode/directory";
    gboolean uncertain = FALSE;
    gchar* ct = g_content_type_guess(path.c_str(), nullptr, 0, &uncertain);
    std::string r = ct ? ct : "application/octet-stream";
    g_free(ct);
    return r;
}

std::string kindName(const std::string& ct) {
    if (ct == "inode/directory") return tr("Folder");
    // shared-mime-info's descriptions ("PNG image"), in GLib's language (the process locale)
    static std::map<std::string, std::string> cache;
    if (auto it = cache.find(ct); it != cache.end()) return it->second.empty() ? tr("Document") : it->second;
    gchar* d = g_content_type_get_description(ct.c_str());
    std::string r = d ? d : "";
    g_free(d);
    if (!r.empty()) r[0] = (char)toupper((unsigned char)r[0]);
    cache[ct] = r;
    return r.empty() ? tr("Document") : r;
}

static GAppLaunchContext* launchContext(const std::string& token) {
    GAppLaunchContext* ctx = g_app_launch_context_new();
    if (!token.empty()) {
        g_app_launch_context_setenv(ctx, "XDG_ACTIVATION_TOKEN", token.c_str());
        g_app_launch_context_setenv(ctx, "DESKTOP_STARTUP_ID", token.c_str());
    }
    return ctx;
}

static std::string launchWith(GAppInfo* app, const std::string& path, const std::string& token) {
    GList* list = nullptr;
    GFile* f = nullptr;
    if (!path.empty()) {
        f = g_file_new_for_path(path.c_str());
        list = g_list_append(nullptr, f);
    }
    GAppLaunchContext* ctx = launchContext(token);
    GError* e = nullptr;
    bool ok = g_app_info_launch(app, list, ctx, &e);
    g_object_unref(ctx);
    g_list_free(list);
    if (f) g_object_unref(f);
    return ok ? "" : takeError(e, tr("The application couldn't be opened."));
}

std::string open(const std::string& path, const std::string& token) {
    if (path.size() > 8 && path.compare(path.size() - 8, 8, ".desktop") == 0) {   // an application
        if (GDesktopAppInfo* a = g_desktop_app_info_new_from_filename(path.c_str())) {
            std::string err = launchWith(G_APP_INFO(a), "", token);
            g_object_unref(a);
            return err;
        }
    }
    std::string ct = contentType(path, false);
    GAppInfo* app = g_app_info_get_default_for_type(ct.c_str(), FALSE);
    if (!app) return trf("There is no application set to open the document “%1”.", baseName(path));
    std::string err = launchWith(app, path, token);
    g_object_unref(app);
    return err;
}

std::vector<Opener> openers(const std::string& path) {
    std::vector<Opener> out;
    std::string ct = contentType(path, false);
    std::string def;
    if (GAppInfo* d = g_app_info_get_default_for_type(ct.c_str(), FALSE)) {
        if (const char* id = g_app_info_get_id(d)) {
            def = id;
            out.push_back({id, g_app_info_get_name(d), true});
        }
        g_object_unref(d);
    }
    GList* all = g_app_info_get_all_for_type(ct.c_str());
    for (GList* l = all; l; l = l->next) {
        GAppInfo* a = G_APP_INFO(l->data);
        const char* id = g_app_info_get_id(a);
        if (id && def != id && g_app_info_should_show(a)) out.push_back({id, g_app_info_get_name(a), false});
    }
    g_list_free_full(all, g_object_unref);
    if (out.size() > 12) out.resize(12);
    return out;
}

std::string openWith(const std::string& path, const std::string& appId, const std::string& token) {
    GDesktopAppInfo* a = g_desktop_app_info_new(appId.c_str());
    if (!a) return tr("The application isn't installed any more.");
    std::string err = launchWith(G_APP_INFO(a), path, token);
    g_object_unref(a);
    return err;
}

std::string iconFile(const std::string& ct) {
    static std::map<std::string, std::string> cache;
    if (auto it = cache.find(ct); it != cache.end()) return it->second;
    std::string found;
    if (GIcon* ic = g_content_type_get_icon(ct.c_str())) {
        if (G_IS_THEMED_ICON(ic))
            for (const gchar* const* n = g_themed_icon_get_names(G_THEMED_ICON(ic)); n && *n && found.empty(); n++)
                found = sphere::apps::findIcon(*n);
        g_object_unref(ic);
    }
    return cache[ct] = found;
}

// ------------------------------------------------------------------ copy / move
static void runTransfer(std::shared_ptr<Transfer> t, std::vector<std::string> paths) {
    auto fail = [&](const std::string& e) {
        std::lock_guard<std::mutex> l(t->m);
        if (t->error.empty()) t->error = e;
    };
    for (auto& src : paths) {
        std::string name = baseName(src), from = parentOf(src), dir = t->dest;
        if (t->move && from == dir) {   // already there
            t->finished++;
            continue;
        }
        if (dir == src || dir.rfind(src + "/", 0) == 0) {
            fail(t->move ? trf("“%1” can't be moved into itself.", name) : trf("“%1” can't be copied into itself.", name));
            t->finished++;
            continue;
        }
        std::string to = join(dir, name);
        if (exists(to)) to = join(dir, freeName(dir, name, !t->move && from == dir));   // Keep Both
        std::error_code ec;
        if (t->move) {
            if (rename(src.c_str(), to.c_str()) != 0) {
                if (errno != EXDEV) {
                    fail(trf("“%1” couldn't be moved: %2", name, strerror(errno)));
                    t->finished++;
                    continue;
                }
                fs::copy(src, to, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
                if (!ec) fs::remove_all(src, ec);
            }
            // dragged out of the Trash: it no longer needs its "where from" note
            if (!ec && from == trashFiles()) unlink(trashInfo(src).c_str());
        } else {
            fs::copy(src, to, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
        }
        if (ec) fail(t->move ? trf("“%1” couldn't be moved: %2", name, ec.message()) : trf("“%1” couldn't be copied: %2", name, ec.message()));
        else {
            std::lock_guard<std::mutex> l(t->m);
            t->created.push_back(to);
        }
        t->finished++;
    }
    t->done = true;
}

std::shared_ptr<Transfer> transfer(const std::vector<std::string>& paths, const std::string& dir, bool move) {
    auto t = std::make_shared<Transfer>();
    t->move = move;
    t->count = (int)paths.size();
    t->dest = dir;
    std::thread(runTransfer, t, paths).detach();
    return t;
}

// ------------------------------------------------------------------ clipboard
static std::string clipPath() {
    const char* r = getenv("XDG_RUNTIME_DIR");
    return std::string(r && *r ? r : "/tmp") + "/sphere-files-clipboard";
}

void clipSet(const std::vector<std::string>& paths, bool cut) {
    std::string tmp = clipPath() + ".part";
    {
        std::ofstream o(tmp);
        o << (cut ? "cut" : "copy") << "\n";
        for (auto& p : paths) o << p << "\n";
    }
    rename(tmp.c_str(), clipPath().c_str());
}

bool clipGet(std::vector<std::string>& paths, bool& cut) {
    std::ifstream in(clipPath());
    std::string line;
    if (!std::getline(in, line)) return false;
    cut = line == "cut";
    paths.clear();
    while (std::getline(in, line))
        if (!line.empty() && exists(line)) paths.push_back(line);
    return !paths.empty();
}

void clipClear() { unlink(clipPath().c_str()); }

} // namespace files
