// sphere-compositor: screenshots, as macOS takes them.
//
//   screenshot screen   (Super-Shift-3, Print)  every screen at once, one picture each
//   screenshot area     (Super-Shift-4)         drag a rectangle (crosshair); Space: pick a window instead
//   screenshot window                            hover a window (it lights up), click it
//   screenshot          (Super-Shift-5)         a bar at the bottom: Entire Screen / Selected Window /
//                                               Selected Portion, and Capture. The portion stays on
//                                               screen with handles (move it, resize it) until captured.
// Esc leaves. Ctrl held when the picture is taken: it goes to the clipboard (image/png) instead of a file.
// Files: ~/Pictures/Screenshots/Screenshot <date> at <time>.png ($SPHERE_SCREENSHOT_DIR for tests).
//
// The picture is the scene drawn again into a buffer of our own (sceneWalk / sceneRender, as the
// blur does), up to this mode's own nodes: the bar, the dim and the outlines are never in it, and
// nothing has to be hidden first. A window is drawn alone, offscreen, with its shadow, rounded
// corners and transparency (windowPicture; Alt: without the shadow), whole even when covered. The
// PNG (libpng, straight alpha) is written on a thread; the shell then flashes the screen and shows a
// notification (sphere-shell --send screenshot <file>).
#include "server.h"
#include "../sphere/i18n.h"
#include <cairo.h>
#include <pango/pangocairo.h>
#include <png.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <cerrno>
#include <cstring>
#include <memory>
#include <thread>

extern char** environ;

namespace sc {

wlr_buffer* cairoBuffer(cairo_surface_t* surf);   // deco.cpp

namespace {

constexpr int kBarH = 52, kBtn = 44, kCapW = 86, kBarPad = 6, kSepW = 13, kBarShadow = 22;
constexpr float kDim = 0.38f;

enum class Mode { Screen, Window, Area };
enum Part { pNone = -1, pClose, pScreen, pWindow, pArea, pCapture };

bool noInput(wlr_scene_buffer*, double*, double*) { return false; }

bool inside(const wlr_box& b, double x, double y) {
    return x >= b.x && y >= b.y && x < b.x + b.width && y < b.y + b.height;
}

void roundRect(cairo_t* cr, double x, double y, double w, double h, double r) {
    r = std::min({r, w / 2, h / 2});
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
    cairo_close_path(cr);
}

PangoLayout* textLayout(cairo_t* cr, const std::string& text, double px, bool bold, double width = 0) {
    PangoLayout* lay = pango_cairo_create_layout(cr);
    const char* fam = getenv("SPHERE_UI_FONT");
    PangoFontDescription* f = pango_font_description_from_string(fam ? fam : "SF Pro Text, Inter, Cantarell, sans");
    pango_font_description_set_weight(f, bold ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_MEDIUM);
    pango_font_description_set_absolute_size(f, px * PANGO_SCALE);
    pango_layout_set_font_description(lay, f);
    pango_font_description_free(f);
    pango_layout_set_text(lay, text.c_str(), -1);
    if (width > 0) {
        pango_layout_set_width(lay, (int)(width * PANGO_SCALE));
        pango_layout_set_ellipsize(lay, PANGO_ELLIPSIZE_END);
    }
    return lay;
}

// ------------------------------------------------------------------ writing the picture
std::string picturesDir() {
    if (const char* d = getenv("SPHERE_SCREENSHOT_DIR"); d && *d) return d;
    std::string dir;
    if (FILE* p = popen("xdg-user-dir PICTURES 2>/dev/null", "r")) {
        char b[4096] = {};
        if (fgets(b, sizeof b, p)) dir = b;
        pclose(p);
        while (!dir.empty() && (dir.back() == '\n' || dir.back() == '/')) dir.pop_back();
    }
    if (dir.empty()) dir = std::string(getenv("HOME") ? getenv("HOME") : ".") + "/Pictures";
    mkdir(dir.c_str(), 0755);
    return dir + "/Screenshots";
}

// runs a command and waits for it (on the writer thread: posix_spawn, nothing forked by hand)
void run(const std::string& cmd) {
    pid_t pid;
    const char* argv[] = {"/bin/sh", "-c", cmd.c_str(), nullptr};
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    if (posix_spawn(&pid, "/bin/sh", &fa, nullptr, (char* const*)argv, environ) == 0) waitpid(pid, nullptr, 0);
    posix_spawn_file_actions_destroy(&fa);
}

std::string quote(const std::string& s) {
    std::string q = "'";
    for (char c : s) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return q + "'";
}

std::string selfDir() {
    char exe[4096];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) return "";
    exe[n] = 0;
    std::string d = exe;
    return d.substr(0, d.rfind('/'));
}

struct Picture {
    std::vector<uint32_t> px;   // ARGB, premultiplied (cairo's ARGB32)
    int w = 0, h = 0;
};

// ------------------------------------------------------------------ the clipboard
// Ctrl held: the PNG becomes the seat's selection, offered as image/png by the compositor itself
// (no wl-copy needed). Encoded on the writer thread, handed to the event loop through a pipe.
struct ImageSource {
    wlr_data_source base;
    std::shared_ptr<std::vector<unsigned char>> png;
};

void srcSend(wlr_data_source* src, const char*, int32_t fd) {
    auto data = reinterpret_cast<ImageSource*>(src)->png;
    std::thread([data, fd] {   // the reader may be slow: never on the event loop
        int fl = fcntl(fd, F_GETFL);
        if (fl >= 0) fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
        size_t off = 0;
        while (off < data->size()) {
            ssize_t n = write(fd, data->data() + off, data->size() - off);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            off += (size_t)n;
        }
        close(fd);
    }).detach();
}
void srcDestroy(wlr_data_source* src) { delete reinterpret_cast<ImageSource*>(src); }

wlr_data_source_impl makeImpl() {
    wlr_data_source_impl i{};
    i.send = srcSend;
    i.destroy = srcDestroy;
    return i;
}
const wlr_data_source_impl kSrcImpl = makeImpl();

int gClipPipe[2] = {-1, -1};

void setupClipPipe(Server* s) {
    if (gClipPipe[0] >= 0 || pipe2(gClipPipe, O_CLOEXEC) != 0) return;
    wl_event_loop_add_fd(s->loop, gClipPipe[0], WL_EVENT_READABLE, [](int fd, uint32_t, void* d) {
        auto* s = static_cast<Server*>(d);
        std::vector<unsigned char>* png = nullptr;
        if (read(fd, &png, sizeof png) != (ssize_t)sizeof png || !png) return 0;
        auto* src = new ImageSource;
        src->png.reset(png);
        wlr_data_source_init(&src->base, &kSrcImpl);
        char** mime = (char**)wl_array_add(&src->base.mime_types, sizeof(char*));
        *mime = strdup("image/png");
        wlr_seat_set_selection(s->seat, &src->base, wl_display_next_serial(s->dpy));
        return 0;
    }, s);
}

// ------------------------------------------------------------------ PNG (libpng)
// The pixels are premultiplied ARGB8888 words (what the GPU reads back); PNG wants straight RGBA:
// each colour is divided by alpha again (rounded), fully transparent pixels become 0,0,0,0.
void straightRow(const uint32_t* src, int w, unsigned char* dst) {
    for (int x = 0; x < w; x++) {
        uint32_t p = src[x];
        unsigned a = p >> 24, r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
        unsigned char* o = dst + x * 4;
        if (a == 0) {
            o[0] = o[1] = o[2] = o[3] = 0;
        } else if (a == 255) {
            o[0] = (unsigned char)r, o[1] = (unsigned char)g, o[2] = (unsigned char)b, o[3] = 255;
        } else {
            o[0] = (unsigned char)std::min(255u, (r * 255 + a / 2) / a);
            o[1] = (unsigned char)std::min(255u, (g * 255 + a / 2) / a);
            o[2] = (unsigned char)std::min(255u, (b * 255 + a / 2) / a);
            o[3] = (unsigned char)a;
        }
    }
}

void pngToVector(png_structp png, png_bytep data, png_size_t len) {
    auto* v = static_cast<std::vector<unsigned char>*>(png_get_io_ptr(png));
    v->insert(v->end(), data, data + len);
}
void pngFlush(png_structp) {}

// into `file` (opened) or `mem`; opaque pictures (the screen) are written as RGB
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wclobbered"
bool encodePng(const Picture& p, FILE* file, std::vector<unsigned char>* mem) {
    const bool alpha = std::any_of(p.px.begin(), p.px.end(), [](uint32_t v) { return (v >> 24) != 255; });
    std::vector<unsigned char> row((size_t)p.w * 4);
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png) return false;
    png_infop info = png_create_info_struct(png);
    if (!info || setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        return false;
    }
    if (file) png_init_io(png, file);
    else png_set_write_fn(png, mem, pngToVector, pngFlush);
    png_set_compression_level(png, 3);   // quick: a screenshot is written while you watch
    png_set_IHDR(png, info, (png_uint_32)p.w, (png_uint_32)p.h, 8, alpha ? PNG_COLOR_TYPE_RGBA : PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    if (!alpha) png_set_filler(png, 0, PNG_FILLER_AFTER);   // RGBX rows in, RGB out
    for (int y = 0; y < p.h; y++) {
        straightRow(p.px.data() + (size_t)y * p.w, p.w, row.data());
        png_write_row(png, row.data());
    }
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);
    return true;
}
#pragma GCC diagnostic pop

bool writePngFile(const Picture& p, const std::string& path) {
    std::string tmp = path + ".part";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = encodePng(p, f, nullptr);
    ok = fclose(f) == 0 && ok;
    if (ok && rename(tmp.c_str(), path.c_str()) == 0) return true;
    unlink(tmp.c_str());
    return false;
}

// on a thread: the PNGs (or the clipboard's), then the shell's flash and notification
void savePictures(Server* s, std::vector<Picture> pics, bool clipboard) {
    std::string shell = selfDir() + "/sphere-shell";
    if (access(shell.c_str(), X_OK) != 0) shell = "sphere-shell";
    if (clipboard) setupClipPipe(s);
    int clipFd = gClipPipe[1];
    // the file name: "Screenshot 2026-12-10 at 14.03.22" in the user's language (here: tr() isn't for threads)
    time_t now = time(nullptr);
    tm lt{};
    localtime_r(&now, &lt);
    std::string stamp = i18n::strftime(tr("Screenshot %Y-%m-%d at %H.%M.%S"), lt);
    std::thread([pics = std::move(pics), clipboard, shell, clipFd, stamp] {
        std::string first;
        if (clipboard) {   // the first screen only: the clipboard holds one picture
            if (pics.empty() || clipFd < 0) return;
            const Picture& p = pics[0];
            auto* png = new std::vector<unsigned char>;
            bool ok = encodePng(p, nullptr, png);
            if (!ok || write(clipFd, &png, sizeof png) != (ssize_t)sizeof png) {
                delete png;
                return;
            }
            fprintf(stderr, "[compositor] screenshot: %dx%d to the clipboard\n", p.w, p.h);
            run("canberra-gtk-play -i screen-capture & " + quote(shell) + " --send screenshot-copied");
            return;
        }
        std::string dir = picturesDir();
        mkdir(dir.c_str(), 0755);
        for (size_t i = 0; i < pics.size(); i++) {
            const Picture& p = pics[i];
            std::string path = dir + "/" + stamp + (i ? " (" + std::to_string(i + 1) + ")" : "") + ".png";
            if (!writePngFile(p, path)) {
                fprintf(stderr, "[compositor] screenshot: cannot write %s\n", path.c_str());
                continue;
            }
            fprintf(stderr, "[compositor] screenshot: %s\n", path.c_str());
            if (first.empty()) first = path;
        }
        if (first.empty()) return;
        run("canberra-gtk-play -i screen-capture & " + quote(shell) + " --send screenshot " + quote(first));
    }).detach();
}

} // namespace

// ================================================================== state
struct Shot {
    Mode mode = Mode::Area;
    bool bar = false;                 // Super-Shift-5: the bar picks the mode, the portion stays
    bool oneWindow = false;           // "screenshot window": Space doesn't switch to a portion
    wlr_scene_tree* tree = nullptr;
    wlr_scene_rect* dim[4]{};         // around the portion
    wlr_scene_rect* edge[4]{};        // its outline
    wlr_scene_rect* handle[8]{};      // and handles (bar mode)
    wlr_scene_rect* glow = nullptr;   // the window under the pointer
    wlr_scene_buffer* label = nullptr;   // "1280 × 720"
    std::string labelText;
    wlr_scene_buffer* barNode = nullptr;
    wlr_box barBox{};                 // the bar's panel, layout coordinates
    int hover = pNone, drawnHover = -2;
    Mode drawnMode = Mode::Area;
    Output* out = nullptr;            // the bar's screen
    // the portion
    bool hasSel = false;
    wlr_box sel{};
    enum Drag { None, New, Move, Resize } drag = None;
    uint32_t edges = 0;
    double ax = 0, ay = 0;            // where the drag began
    wlr_box selAt{};                  // the portion when it began
    View* target = nullptr;           // window mode: under the pointer
};

static wlr_box layoutBox(Server* s) {
    wlr_box b{};
    wlr_output_layout_get_box(s->layout, nullptr, &b);
    return b;
}

static void scheduleAll(Server* s) {
    for (Output* o : s->outputs) wlr_output_schedule_frame(o->out);
}

static View* viewAt(Server* s, double x, double y) {
    for (View* v : s->views)   // front first
        if (v->mapped && !v->minimized && v->tree && v->tree->node.enabled && inside(v->frameBox(), x, y)) return v;
    return nullptr;
}

// the edges of the portion near (x, y): resize handles (bar mode)
static uint32_t selEdges(const wlr_box& b, double x, double y) {
    const double g = 7;
    if (x < b.x - g || y < b.y - g || x > b.x + b.width + g || y > b.y + b.height + g) return 0;
    uint32_t e = 0;
    if (std::abs(x - b.x) <= g) e |= WLR_EDGE_LEFT;
    else if (std::abs(x - (b.x + b.width)) <= g) e |= WLR_EDGE_RIGHT;
    if (std::abs(y - b.y) <= g) e |= WLR_EDGE_TOP;
    else if (std::abs(y - (b.y + b.height)) <= g) e |= WLR_EDGE_BOTTOM;
    return e;
}

static const char* edgeCursor(uint32_t e) {
    switch (e) {
    case WLR_EDGE_TOP: return "n-resize";
    case WLR_EDGE_BOTTOM: return "s-resize";
    case WLR_EDGE_LEFT: return "w-resize";
    case WLR_EDGE_RIGHT: return "e-resize";
    case WLR_EDGE_TOP | WLR_EDGE_LEFT: return "nw-resize";
    case WLR_EDGE_TOP | WLR_EDGE_RIGHT: return "ne-resize";
    case WLR_EDGE_BOTTOM | WLR_EDGE_LEFT: return "sw-resize";
    case WLR_EDGE_BOTTOM | WLR_EDGE_RIGHT: return "se-resize";
    }
    return "crosshair";
}

// ------------------------------------------------------------------ the bar
static wlr_box partBox(const Shot* sh, int part) {
    const wlr_box& b = sh->barBox;
    int x = b.x + kBarPad, y = b.y + (kBarH - kBtn) / 2;
    if (part == pClose) return {x, y, kBtn - 4, kBtn};
    x += kBtn - 4 + kSepW;
    if (part >= pScreen && part <= pArea) return {x + (part - pScreen) * kBtn, y, kBtn, kBtn};
    x += 3 * kBtn + kSepW;
    return {x, y + 6, kCapW, kBtn - 12};
}
static int barWidth() { return kBarPad * 2 + (kBtn - 4) + kSepW + 3 * kBtn + kSepW + kCapW; }

static int partAt(const Shot* sh, double x, double y) {
    if (!sh->bar || !inside(sh->barBox, x, y)) return pNone;
    for (int p = pClose; p <= pCapture; p++)
        if (inside(partBox(sh, p), x, y)) return p;
    return pNone;
}

static void drawIcon(cairo_t* cr, int part, double cx, double cy) {
    cairo_set_line_width(cr, 1.5);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.92);
    if (part == pClose) {   // a grey disc with an x
        cairo_arc(cr, cx, cy, 9, 0, 2 * M_PI);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.22);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
        cairo_move_to(cr, cx - 3.5, cy - 3.5);
        cairo_line_to(cr, cx + 3.5, cy + 3.5);
        cairo_move_to(cr, cx + 3.5, cy - 3.5);
        cairo_line_to(cr, cx - 3.5, cy + 3.5);
        cairo_stroke(cr);
        return;
    }
    const double w = 22, h = 15, x = cx - w / 2, y = cy - h / 2 - 1;
    if (part == pScreen) {   // a display, filled
        roundRect(cr, x, y, w, h, 2.5);
        cairo_stroke_preserve(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.35);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.92);
        cairo_move_to(cr, cx - 4, y + h + 3.5);
        cairo_line_to(cr, cx + 4, y + h + 3.5);
        cairo_stroke(cr);
    } else if (part == pWindow) {   // a window with its titlebar
        roundRect(cr, x, y, w, h, 2.5);
        cairo_stroke(cr);
        cairo_rectangle(cr, x, y, w, 4.5);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.6);
        for (int i = 0; i < 3; i++) {
            cairo_arc(cr, x + 3 + i * 3, y + 2.25, 0.9, 0, 2 * M_PI);
            cairo_fill(cr);
        }
    } else if (part == pArea) {   // a dashed portion
        double d[] = {2.5, 2.0};
        cairo_set_dash(cr, d, 2, 0);
        cairo_rectangle(cr, x + 1, y + 1, w - 2, h - 2);
        cairo_stroke(cr);
        cairo_set_dash(cr, nullptr, 0, 0);
        cairo_set_line_width(cr, 2);
        for (int i = 0; i < 4; i++) {   // corner marks
            double px = i % 2 ? x + w - 1 : x + 1, py = i / 2 ? y + h - 1 : y + 1;
            double sx = i % 2 ? -1 : 1, sy = i / 2 ? -1 : 1;
            cairo_move_to(cr, px, py + sy * 4);
            cairo_line_to(cr, px, py);
            cairo_line_to(cr, px + sx * 4, py);
        }
        cairo_stroke(cr);
    }
}

static void drawBar(Server* s, Shot* sh) {
    if (!sh->bar || !sh->out) return;
    if (sh->drawnHover == sh->hover && sh->drawnMode == sh->mode && sh->barNode) return;
    sh->drawnHover = sh->hover;
    sh->drawnMode = sh->mode;
    float scale = sh->out->out->scale;
    const int W = barWidth() + 2 * kBarShadow, H = kBarH + 2 * kBarShadow;
    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)std::ceil(W * scale), (int)std::ceil(H * scale));
    cairo_t* cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);
    cairo_translate(cr, kBarShadow, kBarShadow);
    const int bw = barWidth();
    for (int i = kBarShadow; i > 0; i -= 2) {   // a soft shadow
        double a = 0.05 * (1 - (double)i / kBarShadow);
        roundRect(cr, -i, -i + 6, bw + 2 * i, kBarH + 2 * i, 14 + i);
        cairo_set_source_rgba(cr, 0, 0, 0, a);
        cairo_fill(cr);
    }
    roundRect(cr, 0, 0, bw, kBarH, 14);
    cairo_set_source_rgba(cr, 0.16, 0.16, 0.18, 0.96);
    cairo_fill_preserve(cr);
    cairo_set_line_width(cr, 1);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.14);
    cairo_stroke(cr);
    auto local = [&](int p) {
        wlr_box b = partBox(sh, p);
        return wlr_box{b.x - sh->barBox.x, b.y - sh->barBox.y, b.width, b.height};
    };
    // separators
    cairo_set_source_rgba(cr, 1, 1, 1, 0.16);
    for (int p : {pClose, pArea}) {
        wlr_box b = local(p);
        cairo_rectangle(cr, b.x + b.width + kSepW / 2.0 - 0.5, 12, 1, kBarH - 24);
        cairo_fill(cr);
    }
    for (int p = pClose; p <= pArea; p++) {
        wlr_box b = local(p);
        bool chosen = p != pClose && (int)sh->mode == p - pScreen;
        if (chosen || sh->hover == p) {
            roundRect(cr, b.x + 2, b.y + 2, b.width - 4, b.height - 4, 8);
            cairo_set_source_rgba(cr, 1, 1, 1, chosen ? 0.2 : 0.09);
            cairo_fill(cr);
        }
        drawIcon(cr, p, b.x + b.width / 2.0, b.y + b.height / 2.0);
    }
    wlr_box c = local(pCapture);
    roundRect(cr, c.x, c.y, c.width, c.height, 8);
    double k = sh->hover == pCapture ? 1.12 : 1.0;
    cairo_set_source_rgba(cr, std::min(1.0, 10 / 255.0 * k + 0.02), std::min(1.0, 132 / 255.0 * k), 1, 1);
    cairo_fill(cr);
    PangoLayout* lay = textLayout(cr, tr("Capture"), 13, true, c.width - 12);
    int tw, th;
    pango_layout_get_pixel_size(lay, &tw, &th);
    cairo_set_source_rgba(cr, 1, 1, 1, 1);
    cairo_move_to(cr, c.x + (c.width - tw) / 2.0, c.y + (c.height - th) / 2.0);
    pango_cairo_show_layout(cr, lay);
    g_object_unref(lay);
    cairo_destroy(cr);
    wlr_buffer* buf = cairoBuffer(surf);
    if (!sh->barNode) {
        sh->barNode = wlr_scene_buffer_create(sh->tree, buf);
        sh->barNode->point_accepts_input = noInput;
    } else {
        wlr_scene_buffer_set_buffer(sh->barNode, buf);
    }
    wlr_buffer_drop(buf);
    wlr_scene_buffer_set_dest_size(sh->barNode, W, H);
    wlr_scene_node_set_position(&sh->barNode->node, sh->barBox.x - kBarShadow, sh->barBox.y - kBarShadow);
    wlr_scene_node_raise_to_top(&sh->barNode->node);
}

// "1280 × 720" in a capsule, under the portion's bottom-right corner
static void drawLabel(Server* s, Shot* sh, const wlr_box& b) {
    std::string text = std::to_string(b.width) + " × " + std::to_string(b.height);
    Output* o = s->outputAt(b.x + b.width, b.y + b.height);
    float scale = o ? o->out->scale : 1;
    // measure first
    cairo_surface_t* m = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t* mc = cairo_create(m);
    PangoLayout* ml = textLayout(mc, text, 12, false);
    int tw, th;
    pango_layout_get_pixel_size(ml, &tw, &th);
    g_object_unref(ml);
    cairo_destroy(mc);
    cairo_surface_destroy(m);
    const int W = tw + 16, H = th + 8;
    if (text != sh->labelText || !sh->label) {
        sh->labelText = text;
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)std::ceil(W * scale), (int)std::ceil(H * scale));
        cairo_t* cr = cairo_create(surf);
        cairo_scale(cr, scale, scale);
        roundRect(cr, 0, 0, W, H, H / 2.0);
        cairo_set_source_rgba(cr, 0.1, 0.1, 0.11, 0.82);
        cairo_fill(cr);
        PangoLayout* lay = textLayout(cr, text, 12, false);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.95);
        cairo_move_to(cr, 8, 4);
        pango_cairo_show_layout(cr, lay);
        g_object_unref(lay);
        cairo_destroy(cr);
        wlr_buffer* buf = cairoBuffer(surf);
        if (!sh->label) {
            sh->label = wlr_scene_buffer_create(sh->tree, buf);
            sh->label->point_accepts_input = noInput;
        } else {
            wlr_scene_buffer_set_buffer(sh->label, buf);
        }
        wlr_buffer_drop(buf);
        wlr_scene_buffer_set_dest_size(sh->label, W, H);
    }
    // below-right of the corner, kept on the screen
    wlr_box full = o ? o->full : layoutBox(s);
    int x = std::min(b.x + b.width + 8, full.x + full.width - W - 4);
    int y = std::min(b.y + b.height + 8, full.y + full.height - H - 4);
    wlr_scene_node_set_position(&sh->label->node, x, y);
    wlr_scene_node_set_enabled(&sh->label->node, true);
}

// ------------------------------------------------------------------ what is shown
static void refresh(Server* s) {
    Shot* sh = s->shot;
    if (!sh) return;
    const wlr_box L = layoutBox(s);
    const bool area = sh->mode == Mode::Area && sh->hasSel && sh->sel.width > 0 && sh->sel.height > 0;
    if (area) {
        const wlr_box& b = sh->sel;
        // dim around the portion
        wlr_box d[4] = {{L.x, L.y, L.width, b.y - L.y},
                        {L.x, b.y + b.height, L.width, L.y + L.height - b.y - b.height},
                        {L.x, b.y, b.x - L.x, b.height},
                        {b.x + b.width, b.y, L.x + L.width - b.x - b.width, b.height}};
        for (int i = 0; i < 4; i++) {
            wlr_scene_rect_set_size(sh->dim[i], std::max(0, d[i].width), std::max(0, d[i].height));
            wlr_scene_node_set_position(&sh->dim[i]->node, d[i].x, d[i].y);
            wlr_scene_node_set_enabled(&sh->dim[i]->node, d[i].width > 0 && d[i].height > 0);
        }
        wlr_box e[4] = {{b.x, b.y, b.width, 1}, {b.x, b.y + b.height - 1, b.width, 1}, {b.x, b.y, 1, b.height}, {b.x + b.width - 1, b.y, 1, b.height}};
        for (int i = 0; i < 4; i++) {
            wlr_scene_rect_set_size(sh->edge[i], e[i].width, e[i].height);
            wlr_scene_node_set_position(&sh->edge[i]->node, e[i].x, e[i].y);
            wlr_scene_node_set_enabled(&sh->edge[i]->node, true);
        }
        const bool handles = sh->bar && sh->drag != Shot::New;
        const int xs[3] = {b.x, b.x + b.width / 2, b.x + b.width}, ys[3] = {b.y, b.y + b.height / 2, b.y + b.height};
        int k = 0;
        for (int iy = 0; iy < 3; iy++)
            for (int ix = 0; ix < 3; ix++) {
                if (ix == 1 && iy == 1) continue;
                wlr_scene_node_set_position(&sh->handle[k]->node, xs[ix] - 4, ys[iy] - 4);
                wlr_scene_node_set_enabled(&sh->handle[k++]->node, handles);
            }
        drawLabel(s, sh, b);
    } else {
        for (int i = 0; i < 4; i++) {
            wlr_scene_node_set_enabled(&sh->dim[i]->node, false);
            wlr_scene_node_set_enabled(&sh->edge[i]->node, false);
        }
        for (auto* h : sh->handle) wlr_scene_node_set_enabled(&h->node, false);
        if (sh->label) wlr_scene_node_set_enabled(&sh->label->node, false);
    }
    // window mode: the window under the pointer lights up
    View* t = sh->mode == Mode::Window && sh->hover == pNone ? sh->target : nullptr;
    if (t) {
        wlr_box f = t->frameBox();
        wlr_scene_rect_set_size(sh->glow, f.width, f.height);
        wlr_scene_node_set_position(&sh->glow->node, f.x, f.y);
    }
    wlr_scene_node_set_enabled(&sh->glow->node, t != nullptr);
    drawBar(s, sh);
    // the pointer
    if (sh->hover != pNone) s->setCursor("default");
    else if (sh->mode == Mode::Area) {
        uint32_t e = sh->bar && area && sh->drag == Shot::None ? selEdges(sh->sel, s->cursor->x, s->cursor->y) : 0;
        if (sh->drag == Shot::Resize) e = sh->edges;
        bool overSel = sh->bar && area && !e && inside(sh->sel, s->cursor->x, s->cursor->y);
        s->setCursor(e ? edgeCursor(e) : (overSel || sh->drag == Shot::Move) ? "grab" : "crosshair");
    } else {
        s->setCursor("default");
    }
    scheduleAll(s);
}

static void destroyShot(Server* s) {
    Shot* sh = s->shot;
    if (!sh) return;
    s->shot = nullptr;
    wlr_scene_node_destroy(&sh->tree->node);
    delete sh;
    s->cursorName.clear();
    s->pointerRefocus();
    scheduleAll(s);
}

// ------------------------------------------------------------------ taking the picture
static bool readBuffer(Server* s, wlr_buffer* buf, int w, int h, Picture& out) {
    out.w = w;
    out.h = h;
    out.px.assign((size_t)w * h, 0);
    wlr_texture* tex = wlr_texture_from_buffer(s->renderer, buf);
    if (!tex) return false;
    wlr_texture_read_pixels_options ro{};
    ro.data = out.px.data();
    ro.format = DRM_FORMAT_ARGB8888;
    ro.stride = (uint32_t)w * 4;
    bool ok = wlr_texture_read_pixels(tex, &ro);
    wlr_texture_destroy(tex);
    return ok;
}

// the scene under this mode's nodes, `box` (layout) at `scale`
static bool renderBox(Server* s, const wlr_box& box, float scale, Picture& out) {
    std::vector<SceneItem> items;
    sceneWalk(&s->scene->tree.node, 0, 0, s->shot ? &s->shot->tree->node : nullptr, items);
    const wlr_drm_format* fmt = argbFormat(s);
    int bw = std::max(1, (int)std::lround(box.width * scale)), bh = std::max(1, (int)std::lround(box.height * scale));
    wlr_buffer* buf = fmt ? wlr_allocator_create_buffer(s->allocator, bw, bh, fmt) : nullptr;
    if (!buf) return false;
    wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(s->renderer, buf, nullptr);
    if (!pass) {
        wlr_buffer_drop(buf);
        return false;
    }
    wlr_render_rect_options clear{};
    clear.box = {0, 0, bw, bh};
    clear.color = {0, 0, 0, 1};
    clear.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
    wlr_render_pass_add_rect(pass, &clear);
    sceneRender(s, pass, items, box.x, box.y, (float)bw / box.width, (float)bh / box.height);
    wlr_render_pass_submit(pass);
    dropTempTextures(s);
    bool ok = readBuffer(s, buf, bw, bh, out);
    wlr_buffer_drop(buf);
    return ok;
}

static bool ctrlHeld(Server* s) {
    wlr_keyboard* kb = wlr_seat_get_keyboard(s->seat);
    return kb && (wlr_keyboard_get_modifiers(kb) & WLR_MODIFIER_CTRL);
}

static void captureScreens(Server* s, Output* only) {
    std::vector<Picture> pics;
    for (Output* o : s->outputs) {
        if (only && o != only) continue;
        Picture p;
        if (o->full.width > 0 && renderBox(s, o->full, o->out->scale, p)) pics.push_back(std::move(p));
    }
    bool clip = ctrlHeld(s);
    destroyShot(s);
    if (!pics.empty()) savePictures(s, std::move(pics), clip);
}

static void captureBox(Server* s, wlr_box b) {
    wlr_box L = layoutBox(s);
    wlr_box c;
    if (!wlr_box_intersection(&c, &b, &L) || c.width < 2 || c.height < 2) {
        destroyShot(s);
        return;
    }
    Output* o = s->outputAt(c.x + c.width / 2.0, c.y + c.height / 2.0);
    Picture p;
    bool ok = renderBox(s, c, o ? o->out->scale : s->maxScale(), p);
    bool clip = ctrlHeld(s);
    destroyShot(s);
    if (ok) savePictures(s, {std::move(p)}, clip);
}

// ------------------------------------------------------------------ a window, offscreen
// 1. Everything the window's scene tree draws (the frame's shadow, titlebar, the app's surface and
//    its subsurfaces; a client-side frame's own shadow is in its surface), covered or not, hidden or
//    not; the visual bounds are their union, shadow included.
// 2-4. Drawn with sceneRender, the rules the screen's own drawing follows (premultiplied blending,
//    each node's opacity, source boxes, buffer transforms), into ARGB8888 buffers of our own
//    cleared to (0, 0, 0, 0): one for the shadow, one for the frame above it.
// 5. The frame is cut to the window's rounded corners (anti-aliased) and laid over its shadow.
// 6-7. Read back premultiplied; the PNG writer makes it straight alpha (encodePng).
// Alt held when picking: the frame alone, no shadow (as Option does on macOS).
constexpr double kCornerR = 10;   // deco.cpp kRadius: the frame's corners

static bool renderItems(Server* s, const std::vector<SceneItem>& items, const wlr_box& box, int bw, int bh, Picture& out) {
    const wlr_drm_format* fmt = argbFormat(s);
    wlr_buffer* buf = fmt ? wlr_allocator_create_buffer(s->allocator, bw, bh, fmt) : nullptr;
    if (!buf) return false;
    wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(s->renderer, buf, nullptr);
    if (!pass) {
        wlr_buffer_drop(buf);
        return false;
    }
    wlr_render_rect_options clear{};
    clear.box = {0, 0, bw, bh};
    clear.color = {0, 0, 0, 0};
    clear.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
    wlr_render_pass_add_rect(pass, &clear);
    sceneRender(s, pass, items, box.x, box.y, (float)bw / box.width, (float)bh / box.height);
    wlr_render_pass_submit(pass);
    dropTempTextures(s);
    bool ok = readBuffer(s, buf, bw, bh, out);
    wlr_buffer_drop(buf);
    return ok;
}

// how much of pixel (x, y) (its centre) is inside the rounded rectangle r (buffer pixels)
static float roundedCoverage(int x, int y, double rx, double ry, double rw, double rh, double rad) {
    double px = x + 0.5, py = y + 0.5;
    double cx = std::clamp(px, rx + rad, rx + rw - rad), cy = std::clamp(py, ry + rad, ry + rh - rad);
    double dx = px - cx, dy = py - cy;
    if (dx == 0 || dy == 0) {   // along a straight edge
        double in = std::min({px - rx, rx + rw - px, py - ry, ry + rh - py}) + 0.5;
        return (float)std::clamp(in, 0.0, 1.0);
    }
    return (float)std::clamp(rad - std::sqrt(dx * dx + dy * dy) + 0.5, 0.0, 1.0);
}

static bool windowPicture(Server* s, View* v, bool shadow, Picture& out) {
    if (!v || !v->mapped || !v->tree) return false;
    wlr_scene_node* root = &v->tree->node;
    int px = 0, py = 0;
    if (root->parent) wlr_scene_node_coords(&root->parent->node, &px, &py);
    std::vector<SceneItem> all, below, frame;
    sceneWalk(root, px, py, nullptr, all, true);
    for (const SceneItem& it : all) {
        bool isShadow = false;
        for (wlr_scene_buffer* sb : v->deco.shadow)
            if (sb && it.n == &sb->node) isShadow = true;
        if (isShadow && !shadow) continue;
        (isShadow ? below : frame).push_back(it);
    }
    if (frame.empty()) return false;
    const wlr_box f = v->frameBox();
    wlr_box box = f;
    if (shadow) {   // the visual bounds: the shadow (ours or the app's) reaches outside the frame
        int x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
        for (const auto* list : {&below, &frame})
            for (const SceneItem& it : *list) {
                x0 = std::min(x0, it.x);
                y0 = std::min(y0, it.y);
                x1 = std::max(x1, it.x + it.w);
                y1 = std::max(y1, it.y + it.h);
            }
        box = {x0, y0, x1 - x0, y1 - y0};
    }
    if (box.width < 2 || box.height < 2) return false;
    float scale = v->lastOutput ? v->lastOutput->out->scale : s->maxScale();
    int bw = std::min(8192, (int)std::lround(box.width * scale)), bh = std::min(8192, (int)std::lround(box.height * scale));
    double kx = (double)bw / box.width, ky = (double)bh / box.height;

    Picture top;
    if (!renderItems(s, frame, box, bw, bh, top)) return false;
    // the corners: our frame always (its titlebar is rounded, the content under it is square);
    // an app's own frame only without the shadow (it rounds itself; outside its corners is shadow)
    const bool square = v->maximized || v->fullscreen;
    const bool cut = !square && (v->ssd || !shadow);
    if (cut) {
        double rx = (f.x - box.x) * kx, ry = (f.y - box.y) * ky, rw = f.width * kx, rh = f.height * ky;
        double rad = kCornerR * kx;
        for (int y = 0; y < bh; y++) {
            bool band = y < ry + rad + 1 || y > ry + rh - rad - 1;   // rows with corners
            for (int x = 0; x < bw; x++) {
                uint32_t& p = top.px[(size_t)y * bw + x];
                if (!p) continue;
                float c = band ? roundedCoverage(x, y, rx, ry, rw, rh, rad)
                               : (x + 0.5 >= rx && x + 0.5 <= rx + rw ? 1.f : 0.f);
                if (c >= 1) continue;
                if (c <= 0) { p = 0; continue; }
                auto ch = [&](int sh) { return (uint32_t)std::lround(((p >> sh) & 255) * c) << sh; };
                p = ch(24) | ch(16) | ch(8) | ch(0);   // premultiplied: every channel scales
            }
        }
    }
    if (below.empty()) {
        out = std::move(top);
        return true;
    }
    Picture under;
    if (!renderItems(s, below, box, bw, bh, under)) return false;
    // frame over shadow, premultiplied: out = top + under * (1 - top.a)
    for (size_t i = 0; i < under.px.size(); i++) {
        uint32_t t = top.px[i], u = under.px[i];
        uint32_t ia = 255 - (t >> 24), r = 0;
        for (int sh = 0; sh < 32; sh += 8)
            r |= std::min(255u, ((t >> sh) & 255) + (((u >> sh) & 255) * ia + 127) / 255) << sh;
        under.px[i] = r;
    }
    out = std::move(under);
    return true;
}

static bool altHeld(Server* s) {
    wlr_keyboard* kb = wlr_seat_get_keyboard(s->seat);
    return kb && (wlr_keyboard_get_modifiers(kb) & WLR_MODIFIER_ALT);
}

static void captureWindow(Server* s, View* v) {
    bool clip = ctrlHeld(s), shadow = !altHeld(s);
    destroyShot(s);   // first: the light on it goes (it isn't in the picture anyway)
    Picture p;
    if (windowPicture(s, v, shadow, p)) savePictures(s, {std::move(p)}, clip);
}

static void capture(Server* s) {
    Shot* sh = s->shot;
    if (!sh) return;
    switch (sh->mode) {
    case Mode::Screen: captureScreens(s, s->outputAt(s->cursor->x, s->cursor->y)); break;
    case Mode::Window: captureWindow(s, sh->target ? sh->target : viewAt(s, s->cursor->x, s->cursor->y)); break;
    case Mode::Area:
        if (sh->hasSel && sh->sel.width >= 2 && sh->sel.height >= 2) captureBox(s, sh->sel);
        break;
    }
}

static void setMode(Server* s, Mode m) {
    Shot* sh = s->shot;
    sh->mode = m;
    sh->drag = Shot::None;
    sh->target = m == Mode::Window ? viewAt(s, s->cursor->x, s->cursor->y) : nullptr;
    refresh(s);
}

// ================================================================== Server
void Server::screenshot(const std::string& how) {
    if (shot) {   // again while it is up: the bar's Capture / leave
        if (how.empty()) destroyShot(this);
        return;
    }
    i18n::reload();   // no "settings" message here: the language as it is set now (the bar, the file names)
    if (how == "screen") {
        // nothing to pick: a picture of every screen now
        std::vector<Picture> pics;
        for (Output* o : outputs) {
            Picture p;
            if (o->full.width > 0 && renderBox(this, o->full, o->out->scale, p)) pics.push_back(std::move(p));
        }
        if (!pics.empty()) savePictures(this, std::move(pics), ctrlHeld(this));
        return;
    }
    if (mode != CursorMode::Passthrough) return;   // in the middle of a move / resize
    auto* sh = new Shot;
    shot = sh;
    sh->tree = wlr_scene_tree_create(&scene->tree);   // above everything, even drag icons
    const float dimC[4] = {0, 0, 0, kDim};
    const float edgeC[4] = {1, 1, 1, 0.9f};
    const float glowC[4] = {10 / 255.f * 0.28f, 132 / 255.f * 0.28f, 0.28f, 0.28f};   // premultiplied
    for (auto*& d : sh->dim) d = wlr_scene_rect_create(sh->tree, 1, 1, dimC);
    for (auto*& e : sh->edge) e = wlr_scene_rect_create(sh->tree, 1, 1, edgeC);
    for (auto*& h : sh->handle) h = wlr_scene_rect_create(sh->tree, 8, 8, edgeC);
    sh->glow = wlr_scene_rect_create(sh->tree, 1, 1, glowC);
    if (how == "window") {
        sh->mode = Mode::Window;
        sh->oneWindow = true;
    } else if (how == "area") {
        sh->mode = Mode::Area;
    } else {   // the bar
        sh->bar = true;
        sh->mode = Mode::Area;
        sh->out = outputAt(cursor->x, cursor->y);
        if (sh->out) {
            const wlr_box& f = sh->out->full;
            int bw = barWidth();
            sh->barBox = {f.x + (f.width - bw) / 2, f.y + f.height - kBarH - 110, bw, kBarH};
            // a portion to start from: the middle of the screen
            sh->sel = {f.x + f.width / 4, f.y + f.height / 4, f.width / 2, f.height / 2};
            sh->hasSel = true;
        }
    }
    wlr_seat_pointer_clear_focus(seat);
    if (sh->mode == Mode::Window) sh->target = viewAt(this, cursor->x, cursor->y);
    refresh(this);
}

bool Server::shotKey(uint32_t mods, xkb_keysym_t sym, bool pressed) {
    Shot* sh = shot;
    if (!sh || !pressed) return false;
    switch (sym) {
    case XKB_KEY_Escape: destroyShot(this); return true;
    case XKB_KEY_space:   // portion <-> window (macOS: Space while picking)
        if (sh->oneWindow) return true;
        if (sh->drag == Shot::None) setMode(this, sh->mode == Mode::Window ? Mode::Area : Mode::Window);
        return true;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
        if (sh->bar) capture(this);
        return true;
    case XKB_KEY_Control_L:
    case XKB_KEY_Control_R:
    case XKB_KEY_Shift_L:
    case XKB_KEY_Shift_R:
    case XKB_KEY_Super_L:
    case XKB_KEY_Super_R:
    case XKB_KEY_Alt_L:
    case XKB_KEY_Alt_R: return false;   // modifiers stay the seat's (Ctrl: to the clipboard)
    default: (void)mods; return true;   // nothing else gets through while picking
    }
}

bool Server::shotMotion() {
    Shot* sh = shot;
    if (!sh) return false;
    double x = cursor->x, y = cursor->y;
    if (sh->drag == Shot::New) {
        int x0 = (int)std::floor(std::min(sh->ax, x)), y0 = (int)std::floor(std::min(sh->ay, y));
        int x1 = (int)std::ceil(std::max(sh->ax, x)), y1 = (int)std::ceil(std::max(sh->ay, y));
        sh->sel = {x0, y0, x1 - x0, y1 - y0};
        sh->hasSel = true;
    } else if (sh->drag == Shot::Move) {
        wlr_box L = layoutBox(this);
        sh->sel.x = std::clamp((int)std::lround(sh->selAt.x + x - sh->ax), L.x, L.x + L.width - sh->sel.width);
        sh->sel.y = std::clamp((int)std::lround(sh->selAt.y + y - sh->ay), L.y, L.y + L.height - sh->sel.height);
    } else if (sh->drag == Shot::Resize) {
        const wlr_box& b = sh->selAt;
        int l = b.x, r = b.x + b.width, t = b.y, bo = b.y + b.height;
        double dx = x - sh->ax, dy = y - sh->ay;
        if (sh->edges & WLR_EDGE_LEFT) l = std::min((int)std::lround(b.x + dx), r - 8);
        if (sh->edges & WLR_EDGE_RIGHT) r = std::max((int)std::lround(b.x + b.width + dx), l + 8);
        if (sh->edges & WLR_EDGE_TOP) t = std::min((int)std::lround(b.y + dy), bo - 8);
        if (sh->edges & WLR_EDGE_BOTTOM) bo = std::max((int)std::lround(b.y + b.height + dy), t + 8);
        sh->sel = {l, t, r - l, bo - t};
    } else {
        sh->hover = partAt(sh, x, y);
        if (sh->mode == Mode::Window) sh->target = viewAt(this, x, y);
    }
    refresh(this);
    return true;
}

bool Server::shotButton(bool press) {
    Shot* sh = shot;
    if (!sh) return false;
    double x = cursor->x, y = cursor->y;
    if (press) {
        int part = partAt(sh, x, y);
        if (part != pNone) {
            if (part == pClose) destroyShot(this);
            else if (part == pCapture) capture(this);
            else setMode(this, (Mode)(part - pScreen));
            return true;
        }
        switch (sh->mode) {
        case Mode::Screen: captureScreens(this, outputAt(x, y)); return true;
        case Mode::Window: captureWindow(this, viewAt(this, x, y)); return true;
        case Mode::Area: break;
        }
        sh->ax = x;
        sh->ay = y;
        sh->selAt = sh->sel;
        uint32_t e = sh->bar && sh->hasSel ? selEdges(sh->sel, x, y) : 0;
        if (e) {
            sh->drag = Shot::Resize;
            sh->edges = e;
        } else if (sh->bar && sh->hasSel && inside(sh->sel, x, y)) {
            sh->drag = Shot::Move;
        } else {
            sh->drag = Shot::New;
            sh->hasSel = false;
            sh->sel = {(int)x, (int)y, 0, 0};
        }
        refresh(this);
        return true;
    }
    // released
    Shot::Drag was = sh->drag;
    sh->drag = Shot::None;
    if (was == Shot::New && (sh->sel.width < 4 || sh->sel.height < 4)) {   // a click, not a drag
        sh->hasSel = false;
        if (sh->bar && sh->selAt.width > 0) {
            sh->sel = sh->selAt;   // the bar keeps its portion
            sh->hasSel = true;
        }
    } else if (was == Shot::New && !sh->bar) {
        captureBox(this, sh->sel);   // Super-Shift-4: letting go takes it
        return true;
    }
    refresh(this);
    return true;
}

// a screen went away or was turned off: the bar (and a portion being chosen) may have been on it
void Server::shotScreensChanged() { destroyShot(this); }

void Server::shotForget(View* v) {
    if (shot && shot->target == v) {
        shot->target = nullptr;
        refresh(this);
    }
}

} // namespace sc
