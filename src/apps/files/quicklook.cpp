// Quick Look: the preview window Space opens in Finder.
//   sphere-files --quicklook [--follow] PATH...
// Pictures fill the window, text and source code are shown as text, PDFs show their first page and
// movies a frame (pdftoppm / ffmpeg, cached), anything else its big icon with name, kind, size and date.
// The title bar has the name and "Open with <App>". Space, Esc or ⌘W close it. With --follow it
// belongs to a Finder window: "show PATH" lines on stdin change what it shows, arrow keys are sent
// back as "key up|down|left|right" lines on stdout, and it closes when Finder does.
#include "common.h"
#include "ops.h"
#include "sphere/appindex.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gio/gio.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace finder {

using namespace sphere;
using namespace text;

namespace {

const float kTitleH = 38;

// a picture of a document's first page / a movie frame, made once and cached
struct Render {
    std::atomic<bool> done{false};
    std::string png;   // "" = couldn't
};

std::string cacheFor(const std::string& path, long long mtime, const char* tag) {
    std::string key = path + "@" + std::to_string(mtime) + tag;
    gchar* md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, key.c_str(), -1);
    std::string dir = std::string(g_get_user_cache_dir()) + "/sphereos/quicklook";
    g_mkdir_with_parents(dir.c_str(), 0700);
    std::string out = dir + "/" + md5 + ".png";
    g_free(md5);
    return out;
}

bool run(const std::vector<std::string>& argv) {
    std::vector<char*> a;
    for (auto& s : argv) a.push_back(const_cast<char*>(s.c_str()));
    a.push_back(nullptr);
    gint status = 1;
    GError* e = nullptr;
    bool ok = g_spawn_sync(nullptr, a.data(), nullptr, (GSpawnFlags)(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
                           nullptr, nullptr, nullptr, nullptr, &status, &e);
    if (e) g_error_free(e);
    return ok && g_spawn_check_wait_status(status, nullptr);
}

std::shared_ptr<Render> renderAsync(const FileEntry& e, bool pdf) {
    auto r = std::make_shared<Render>();
    std::string out = cacheFor(e.path, e.mtime, pdf ? "pdf" : "video");
    if (access(out.c_str(), R_OK) == 0) {
        r->png = out;
        r->done = true;
        return r;
    }
    std::string path = e.path;
    std::thread([r, out, path, pdf] {
        std::string tmp = out + ".part";
        bool ok;
        if (pdf) {   // page 1, 1400 px wide; pdftoppm adds the extension itself
            ok = run({"pdftoppm", "-png", "-f", "1", "-l", "1", "-singlefile", "-scale-to-x", "1400", "-scale-to-y", "-1", path, tmp}) &&
                 rename((tmp + ".png").c_str(), out.c_str()) == 0;
        } else {      // a frame a little way in (the first is often black)
            ok = run({"ffmpeg", "-loglevel", "error", "-y", "-ss", "1", "-i", path, "-frames:v", "1", "-vf",
                      "scale='min(1600,iw)':-2", "-f", "image2", "-c:v", "png", tmp}) &&
                 rename(tmp.c_str(), out.c_str()) == 0;
            if (!ok)   // shorter than a second
                ok = run({"ffmpeg", "-loglevel", "error", "-y", "-i", path, "-frames:v", "1", "-f", "image2", "-c:v", "png", tmp}) &&
                     rename(tmp.c_str(), out.c_str()) == 0;
        }
        if (ok) r->png = out;
        r->done = true;
    }).detach();
    return r;
}

bool isPdf(const FileEntry& e) { return e.type == "application/pdf"; }
bool isVideo(const FileEntry& e) { return e.type.rfind("video/", 0) == 0; }
bool isPicture(const FileEntry& e) { return e.type.rfind("image/", 0) == 0 && e.type != "image/svg+xml"; }

class QuickLook : public FinderApp {
public:
    QuickLook(std::vector<std::string> paths, bool follow, int w, int h)
        : FinderApp(w, h), paths_(std::move(paths)), follow_(follow) {
        setMinSize(320, 220);
    }

protected:
    bool toolbarWindow() const override { return false; }
    float titleBarH() const override { return kTitleH; }
    void languageChanged() override {
        if (!cur_.path.empty()) setTitle(placeName(cur_.path));
    }

    void started(const std::vector<std::string>&) override {
        show(paths_.empty() ? "" : paths_[0]);
        if (follow_) {
            fcntl(0, F_SETFL, O_NONBLOCK);
            watchFd(0, [this] { readFinder(); });
        }
    }

    bool key(const platform::InputEvent& e) override {
        bool cmd = e.ctrl || e.super;
        switch (e.keysym) {
        case XKB_KEY_space: case XKB_KEY_Escape: quit(); return true;
        case XKB_KEY_Up: step("up", -1); return true;
        case XKB_KEY_Down: step("down", 1); return true;
        case XKB_KEY_Left: step("left", -1); return true;
        case XKB_KEY_Right: step("right", 1); return true;
        case XKB_KEY_o: case XKB_KEY_O:
            if (cmd) openIt();
            return cmd;
        }
        return false;
    }

    void click(const std::string& part, bool) override {
        if (part == "open") openIt();
    }

    void scroll(const std::string&, float dy) override {
        scroll_ = std::clamp(scroll_ + dy * 2.5f, 0.f, maxScroll_);
        redraw();
    }

    void tick() override {
        while (g_main_context_iteration(nullptr, FALSE)) {}
        if (r().takeDecoded()) redraw();
        if (render_ && render_->done && !renderShown_) {
            renderShown_ = true;
            redraw();
        }
        if (render_ && !render_->done) animate();   // keep ticking until the page / frame is ready
    }

    void build(ui::Node& root, bool focused) override;

private:
    void show(const std::string& path) {
        cur_ = entryFor(path);
        scroll_ = 0;
        lines_.clear();
        render_.reset();
        renderShown_ = false;
        if (isText(cur_)) loadText();
        else if (isPdf(cur_) || isVideo(cur_)) render_ = renderAsync(cur_, isPdf(cur_));
        opener_.clear();
        if (!cur_.dir) {
            auto o = files::openers(cur_.path);
            if (!o.empty()) opener_ = o[0].name;
        }
        setTitle(placeName(cur_.path));
        redraw();
    }

    void loadText() {
        std::ifstream in(cur_.path, std::ios::binary);
        std::string line;
        size_t bytes = 0;
        while (std::getline(in, line) && lines_.size() < 5000 && bytes < 512 * 1024) {
            bytes += line.size() + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string out;   // tabs to 4 spaces, control characters dropped
            for (char c : line) {
                if (c == '\t') out.append(4 - out.size() % 4, ' ');
                else if ((unsigned char)c >= 0x20 || (unsigned char)c >= 0x80) out += c;
            }
            lines_.push_back(out);
        }
        for (auto& l : lines_)
            if (!g_utf8_validate(l.c_str(), (gssize)l.size(), nullptr)) {
                gchar* fixed = g_utf8_make_valid(l.c_str(), (gssize)l.size());
                l = fixed;
                g_free(fixed);
            }
    }

    void step(const char* dir, int delta) {
        if (follow_) {   // Finder moves its selection and tells us what to show
            std::string line = std::string("key ") + dir + "\n";
            if (write(1, line.data(), line.size()) < 0) quit();
            return;
        }
        if (paths_.size() < 2) return;
        idx_ = (int)((idx_ + delta + (int)paths_.size()) % (int)paths_.size());
        show(paths_[idx_]);
    }

    void readFinder() {
        char b[1024];
        ssize_t k;
        bool eof = false;
        while ((k = read(0, b, sizeof b)) > 0) in_.append(b, k);
        if (k == 0) eof = true;
        for (size_t nl; (nl = in_.find('\n')) != std::string::npos;) {
            std::string line = in_.substr(0, nl);
            in_.erase(0, nl + 1);
            if (line.rfind("show ", 0) == 0) show(line.substr(5));
        }
        if (eof) quit();   // Finder closed us (or went away)
    }

    void openIt() {
        if (cur_.dir) {
            openApp("files", cur_.path);
            return;
        }
        std::string p = cur_.path;
        withToken([p](std::string token) { files::open(p, token); });
    }

    void buildGeneric(ui::Node& area);

    std::vector<std::string> paths_;
    bool follow_ = false;
    int idx_ = 0;
    FileEntry cur_;
    std::vector<std::string> lines_;
    std::shared_ptr<Render> render_;
    bool renderShown_ = false;
    std::string opener_, in_;
    float scroll_ = 0, maxScroll_ = 0;
};

void QuickLook::build(ui::Node& root, bool focused) {
    auto& L = layout();
    auto& R = r();
    const Rect W = window();
    // macOS 26 Quick Look: no title bar. The content fills the window; the window lights, the name
    // and "Open with" float over it. Behind text and icons the window is glass (the compositor blurs
    // the desktop behind it), else a dark panel.
    bool see = seeThrough();
    root.onPaint([&R, see](const Rect& f) {
        if (see) {
            R.erase(f, kWinR);
            R.rect(f, kWinR, isDark() ? Color{0.105f, 0.105f, 0.115f, 0.62f} : Color{0.97f, 0.97f, 0.975f, 0.7f});
        } else {
            R.rect(f, kWinR, isDark() ? Color::rgb(30, 30, 31) : Color::rgb(246, 246, 247));
        }
    });

    // ---- the preview, the whole window
    std::string pic;
    if (isPicture(cur_)) pic = cur_.path;
    else if (render_ && render_->done && !render_->png.empty()) pic = render_->png;
    bool waiting = render_ && !render_->done;
    bool overPicture = !pic.empty() && !isPdf(cur_);
    // pictures, movies and the generic view move the window when dragged (there's no title bar to hold)
    ui::Node& area = L.box().grow().shrink(1).h(1).clip().hit(lines_.empty() ? "title" : "body");
    if (!pic.empty()) {
        bool video = isVideo(cur_), pdf = isPdf(cur_);
        area.onPaint([this, &R, pic, video, pdf](const Rect& f) {
            float sc = R.scale();
            Rect box = pdf ? Rect{f.x + 24, f.y + kTitleH + 6, f.w - 48, f.h - kTitleH - 24} : f;
            gfx::Texture tx = R.loadImageAsync(pic, (int)(box.w * sc), (int)(box.h * sc), true);
            if (!tx) {
                symbol({f.cx() - 12, f.cy() - 12, 24, 24}, "photo", fg(0.25f), 113);
                return;
            }
            float k = std::min(box.w / tx.w, box.h / tx.h);
            if (!pdf) k = std::min(k, 2.f / sc);   // small pictures aren't blown up past 2x
            Rect d{box.cx() - tx.w * k / 2, box.cy() - tx.h * k / 2, tx.w * k, tx.h * k};
            if (pdf) {
                R.shadow(d.offset(0, 2), 2, 10, Color::black(0.5f));
                R.rect(d, 0, Color::white());
                R.image(d, tx.id, 0);
            } else {
                // edge to edge: the window's rounded corners; letterboxed: a card
                bool edge = d.x <= f.x + 1.5f || d.y <= f.y + 1.5f;
                R.image(d, tx.id, edge ? kWinR : 8);
            }
            if (video) {   // a play badge on the frame
                Rect p{d.cx() - 32, d.cy() - 32, 64, 64};
                R.rect(p, 32, Color::black(0.45f));
                symbol(p.inset(20, 19), "play.fill", Color::white(0.95f), 0);
            }
        });
    } else if (!lines_.empty() || (isText(cur_) && cur_.size == 0)) {
        // text: wrapped to the window, in the monospaced face like Quick Look's plain-text view
        const float fs = 12, lh = 17, pad = 18;
        float cw = ts().measure(Mono, fs, "M");
        int cols = std::max(10, (int)((W.w - 2 * pad - 12) / std::max(1.f, cw)));
        ui::Node& col = L.box().column().pad(pad, 14).padEdge(YGEdgeTop, kTitleH + 8).relative(0, -scroll_);
        int drawn = 0;
        for (const auto& l : lines_) {
            // wrap by characters (UTF-8 aware), the monospaced grid
            size_t i = 0;
            do {
                size_t start = i;
                int n = 0;
                while (i < l.size() && n < cols) {
                    i++;
                    while (i < l.size() && ((unsigned char)l[i] & 0xC0) == 0x80) i++;
                    n++;
                }
                col.add(L.label(l.substr(start, i - start), Mono, fs, fg(0.88f)).h(lh));
                drawn++;
            } while (i < l.size() && drawn < 20000);
        }
        if (lines_.empty()) col.add(L.label(tr("(empty document)"), Regular, 13, fg(0.35f)).h(lh));
        area.add(col);
        area.onPaintAfter([this, &col](const Rect& f) { maxScroll_ = std::max(0.f, col.frame.h + scroll_ - f.h + 14); });
    } else if (waiting) {
        area.center();
        area.add(L.label(isPdf(cur_) ? tr("Rendering the document…") : tr("Loading the movie…"), Regular, 13, fg(0.45f)));
    } else {
        buildGeneric(area);
    }
    root.add(area);

    // ---- the controls, floating over the content
    float sideW = 84;
    std::string openLabel = cur_.dir ? tr("Open in Finder") : opener_.empty() ? "" : trf("Open with %1", opener_);
    float ow = openLabel.empty() ? 0 : ts().measure(Medium, 12, openLabel) + 26;
    float side = std::max(sideW, openLabel.empty() ? 0.f : ow + 12);
    ui::Node& top = L.box().absolute(0, 0).size(W.w, kTitleH + 6).row().align(YGAlignCenter)
                        .padEdge(YGEdgeLeft, side).padEdge(YGEdgeRight, 8).hit("title");
    bool scrolled = scroll_ > 0;
    top.onPaint([&R, overPicture, scrolled, see](const Rect& f) {
        if (overPicture) {
            // a soft shade so the name and the lights read over any picture
            R.rectGradient({f.x, f.y, f.w, f.h + 22}, kWinR, Color::black(0.42f), Color::black(0));
        } else if (scrolled) {
            // text scrolls away under the controls
            Color c = isDark() ? (see ? Color{0.105f, 0.105f, 0.115f, 0.9f} : Color::rgb(30, 30, 31))
                               : (see ? Color{0.97f, 0.97f, 0.975f, 0.92f} : Color::rgb(246, 246, 247));
            Color c0 = c;
            c0.a = 0;
            R.rectGradient({f.x, f.y, f.w, f.h + 14}, kWinR, c, c0);
        }
        R.captureBackdrop();   // the Liquid Glass button refracts what is under it
    });
    std::string title = ts().ellipsize(Semibold, 13, placeName(cur_.path), std::max(60.f, W.w - 2 * side - 16));
    ui::Node& t = L.label(title, Semibold, 13, overPicture ? Color::white(focused ? 0.95f : 0.55f) : focused ? kInk : kInk2, 1).grow().shrink(1);
    top.add(t);
    if (!openLabel.empty()) {
        bool hot = hover() == "open";
        ui::Node& b = L.box().h(28).w(ow).center().hit("open");
        bool clear = overPicture || isDark();   // over a picture: a dark lens, white text
        b.onPaint([&R, hot, clear](const Rect& f) {
            if (!clear) { capsule(R, f, hot); return; }
            bool st = R.seeThrough();
            R.setSeeThrough(false);   // a lens over the picture, not a window onto the desktop
            gfx::GlassStyle g = liquidGlass();
            g.tint = Color::black();
            g.tintAmount = hot ? 0.16f : 0.26f;
            g.frost = 0.6f;
            g.refract = 0.5f;
            g.chroma = 0.6f;
            R.glass(f, f.h / 2, g);
            R.setSeeThrough(st);
        });
        b.add(L.label(openLabel, Medium, 12, clear ? Color::white(0.95f) : kInk));
        top.add(b);
    } else {
        top.padEdge(YGEdgeRight, side);
    }
    root.add(top);
}

// Anything Quick Look can't show: its icon, big, and what it is.
void QuickLook::buildGeneric(ui::Node& area) {
    auto& L = layout();
    area.row().align(YGAlignCenter).justify(YGJustifyCenter).pad(36, 24).padEdge(YGEdgeTop, kTitleH).gap(26);
    ui::Node& ic = L.box().size(160, 160);
    ic.onPaint([this](const Rect& f) { drawIcon(cur_, f, true, false); });
    area.add(ic);
    ui::Node& col = L.box().column().shrink(1).gap(6);
    col.add(L.label(ts().ellipsize(Semibold, 22, placeName(cur_.path), 320), Semibold, 22, kInk).h(28));
    std::string kind = files::kindName(cur_.type);
    if (cur_.dir) {
        std::error_code ec;
        size_t n = 0;
        for (auto it = std::filesystem::directory_iterator(cur_.path, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) n++;
        kind += " – " + trn("%1 item", "%1 items", (long long)n);
    } else {
        kind += " – " + humanBytes(cur_.size);
    }
    col.add(L.label(kind, Regular, 13, fg(0.62f)).h(18));
    col.add(L.label(trf("Last modified %1", dateOf(cur_.mtime)), Regular, 13, fg(0.62f)).h(18));
    area.add(col);
}

// window size for the first item: pictures get their own shape
void sizeFor(const std::string& path, int& w, int& h) {
    FileEntry e = entryFor(path);
    w = 560;
    h = 340;
    if (isText(e)) {
        w = 720;
        h = 620;
    } else if (isPdf(e)) {
        w = 640;
        h = 820;
    } else if (isVideo(e)) {
        w = 960;
        h = 540;
    } else if (isPicture(e)) {
        int iw = 0, ih = 0;
        if (gdk_pixbuf_get_file_info(path.c_str(), &iw, &ih) && iw > 0 && ih > 0) {
            float k = std::min({1100.f / iw, 760.f / ih, 2.f});
            w = std::max(360, (int)(iw * k));
            h = std::max(240, (int)(ih * k));
        }
    }
}

} // namespace

int runQuickLook(int argc, char** argv) {
    std::vector<std::string> paths;
    std::vector<char*> rest = {argv[0]};
    bool follow = false;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--follow")) follow = true;
        else if (argv[i][0] == '-' && argv[i][1] == '-') {
            rest.push_back(argv[i]);   // --scale, --screenshot...: App's own options
            if (i + 1 < argc && strcmp(argv[i], "--no-icons") && strcmp(argv[i], "--bare")) rest.push_back(argv[++i]);
        } else paths.push_back(argv[i]);
    }
    if (paths.empty()) {
        fprintf(stderr, "usage: sphere-files --quicklook [--follow] PATH...\n");
        return 1;
    }
    int w, h;
    sizeFor(paths[0], w, h);
    QuickLook ql(paths, follow, w, h);
    return ql.run((int)rest.size(), rest.data());
}

} // namespace finder
