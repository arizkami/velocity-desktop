// sphere-compositor: Golden Gate window frames for apps that let the compositor draw them
// (xdg-decoration server-side, KDE server-decoration, X11 windows with WM decorations):
// a titlebar with the traffic lights and the title, and a soft shadow (9-slice of one blurred image).
// Drawn with cairo + pango at the screen's scale.
#include "server.h"
#include <map>
#include <cairo.h>
#include <pango/pangocairo.h>

namespace sc {

constexpr int kTitleH = 28;
constexpr double kRadius = 10;     // window corner radius (top corners of the frame)
constexpr double kLightD = 14;     // traffic light diameter, as in the SphereOS GTK theme
constexpr double kLight0 = 19;     // first light's centre
constexpr double kLightPitch = 22;

// ---- a cairo image as a wlr_buffer
struct CairoBuffer {
    wlr_buffer base;
    cairo_surface_t* surf;
};
static void cbDestroy(wlr_buffer* b) {
    auto* cb = reinterpret_cast<CairoBuffer*>(b);
    cairo_surface_destroy(cb->surf);
    delete cb;
}
static bool cbBegin(wlr_buffer* b, uint32_t flags, void** data, uint32_t* format, size_t* stride) {
    auto* cb = reinterpret_cast<CairoBuffer*>(b);
    if (flags & WLR_BUFFER_DATA_PTR_ACCESS_WRITE) return false;
    *data = cairo_image_surface_get_data(cb->surf);
    *format = DRM_FORMAT_ARGB8888;   // cairo ARGB32: premultiplied, native-endian = little-endian ARGB8888
    *stride = cairo_image_surface_get_stride(cb->surf);
    return true;
}
static void cbEnd(wlr_buffer*) {}
static const wlr_buffer_impl kCairoImpl = {cbDestroy, nullptr, nullptr, cbBegin, cbEnd};

static wlr_buffer* toBuffer(cairo_surface_t* surf) {
    cairo_surface_flush(surf);
    auto* cb = new CairoBuffer();
    cb->surf = surf;
    wlr_buffer_init(&cb->base, &kCairoImpl, cairo_image_surface_get_width(surf), cairo_image_surface_get_height(surf));
    return &cb->base;
}

static bool noInput(wlr_scene_buffer*, double*, double*) { return false; }

// for overview.cpp: its pictures are cairo-drawn too
wlr_buffer* cairoBuffer(cairo_surface_t* surf) { return toBuffer(surf); }

static void rgb(cairo_t* cr, uint32_t c, double a = 1) {
    cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, a);
}

static void roundedTop(cairo_t* cr, double w, double h, double r) {
    cairo_new_path(cr);
    cairo_move_to(cr, 0, h);
    cairo_line_to(cr, 0, r);
    cairo_arc(cr, r, r, r, M_PI, 1.5 * M_PI);
    cairo_line_to(cr, w - r, 0);
    cairo_arc(cr, w - r, r, r, 1.5 * M_PI, 2 * M_PI);
    cairo_line_to(cr, w, h);
    cairo_close_path(cr);
}

// ---- the shadow: one blurred rounded rectangle, cut into 8 pieces around the frame
struct ShadowImage {
    wlr_buffer* buf = nullptr;
    int q = 0, a = 0, dy = 0;     // image half-size, the rectangle's half-size, its downward offset (pixels)
};

static void boxBlur(std::vector<float>& img, int n, int r) {
    std::vector<float> tmp(img.size());
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < n; y++) {   // rows
            float acc = 0;
            for (int x = -r; x <= r; x++) acc += img[y * n + std::clamp(x, 0, n - 1)];
            for (int x = 0; x < n; x++) {
                tmp[y * n + x] = acc / (2 * r + 1);
                acc += img[y * n + std::min(x + r + 1, n - 1)] - img[y * n + std::max(x - r, 0)];
            }
        }
        for (int x = 0; x < n; x++) {   // columns
            float acc = 0;
            for (int y = -r; y <= r; y++) acc += tmp[std::clamp(y, 0, n - 1) * n + x];
            for (int y = 0; y < n; y++) {
                img[y * n + x] = acc / (2 * r + 1);
                acc += tmp[std::min(y + r + 1, n - 1) * n + x] - tmp[std::max(y - r, 0) * n + x];
            }
        }
    }
}

static const ShadowImage& shadowImage(float scale, bool active) {
    static std::map<std::pair<int, bool>, ShadowImage> cache;
    auto key = std::make_pair((int)std::lround(scale * 100), active);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    ShadowImage si;
    double blur = (active ? 40 : 22) * scale, alpha = active ? 0.55 : 0.3;
    si.dy = (int)std::lround((active ? 16 : 6) * scale);
    int r = (int)std::lround(kRadius * scale), p = (int)std::ceil(blur);
    si.a = r + p;                        // long enough that the middle row / column is a straight edge's profile
    si.q = si.a + p + si.dy;
    int n = 2 * si.q + 1;
    // the rectangle, as alpha, drawn with cairo for its rounded corners
    cairo_surface_t* mask = cairo_image_surface_create(CAIRO_FORMAT_A8, n, n);
    cairo_t* cr = cairo_create(mask);
    double x0 = si.q - si.a, y0 = si.q - si.a + si.dy, side = 2 * si.a + 1;
    cairo_new_path(cr);
    cairo_arc(cr, x0 + r, y0 + r, r, M_PI, 1.5 * M_PI);
    cairo_arc(cr, x0 + side - r, y0 + r, r, 1.5 * M_PI, 2 * M_PI);
    cairo_arc(cr, x0 + side - r, y0 + side - r, r, 0, 0.5 * M_PI);
    cairo_arc(cr, x0 + r, y0 + side - r, r, 0.5 * M_PI, M_PI);
    cairo_close_path(cr);
    cairo_set_source_rgba(cr, 0, 0, 0, 1);
    cairo_fill(cr);
    cairo_destroy(cr);
    cairo_surface_flush(mask);
    std::vector<float> img(n * n);
    unsigned char* m = cairo_image_surface_get_data(mask);
    int ms = cairo_image_surface_get_stride(mask);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) img[y * n + x] = m[y * ms + x] / 255.f;
    cairo_surface_destroy(mask);
    boxBlur(img, n, std::max(1, p / 3));
    cairo_surface_t* out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, n, n);
    cairo_surface_flush(out);
    unsigned char* o = cairo_image_surface_get_data(out);
    int os = cairo_image_surface_get_stride(out);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            auto* px = reinterpret_cast<uint32_t*>(o + y * os) + x;
            uint32_t av = (uint32_t)std::lround(std::clamp(img[y * n + x] * alpha, 0.0, 1.0) * 255);
            *px = av << 24;   // premultiplied black
        }
    cairo_surface_mark_dirty(out);
    si.buf = toBuffer(out);   // kept for the compositor's lifetime
    return cache[key] = si;
}

// the three lights, first centre at (x0, cy)
static void drawLights(cairo_t* cr, const Deco* d, double x0, double cy, bool dark) {
    const uint32_t colors[3] = {0xff5f57, 0xfebc2e, 0x28c840};
    double r = kLightD / 2;
    bool on = d->active;
    bool glyphs = d->hover >= 0 || d->pressed >= 0;
    for (int i = 0; i < 3; i++) {
        double cx = x0 + i * kLightPitch;
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy, r - 0.25, 0, 2 * M_PI);
        if (on || glyphs) {
            rgb(cr, colors[i]);
            cairo_fill_preserve(cr);
            if (d->pressed == i) {
                cairo_set_source_rgba(cr, 0, 0, 0, 0.25);
                cairo_fill_preserve(cr);
            }
            cairo_set_source_rgba(cr, 0, 0, 0, 0.14);
        } else {
            rgb(cr, dark ? 0x4a4a4d : 0xd0d0d2);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 0, 0, 0, dark ? 0.2 : 0.08);
        }
        cairo_set_line_width(cr, 0.5);
        cairo_stroke(cr);
        if (!glyphs) continue;
        cairo_set_source_rgba(cr, 0, 0, 0, 0.6);
        cairo_set_line_width(cr, 1.25);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        double g = 3.2;
        if (i == 0) {   // ×
            cairo_move_to(cr, cx - g, cy - g); cairo_line_to(cr, cx + g, cy + g);
            cairo_move_to(cr, cx + g, cy - g); cairo_line_to(cr, cx - g, cy + g);
            cairo_stroke(cr);
        } else if (i == 1) {   // −
            cairo_move_to(cr, cx - 3.8, cy); cairo_line_to(cr, cx + 3.8, cy);
            cairo_stroke(cr);
        } else {   // full screen: two triangles pointing apart
            double t = 3.6;
            cairo_move_to(cr, cx - t, cy + 1.0); cairo_line_to(cr, cx - t, cy - t); cairo_line_to(cr, cx + 1.0, cy - t);
            cairo_close_path(cr);
            cairo_move_to(cr, cx + t, cy - 1.0); cairo_line_to(cr, cx + t, cy + t); cairo_line_to(cr, cx - 1.0, cy + t);
            cairo_close_path(cr);
            cairo_fill(cr);
        }
    }
}

// ================================================================== Deco
void Deco::create(View* view) {
    kind = Kind::Deco;
    v = view;
    tree = wlr_scene_tree_create(v->tree);
    tree->node.data = static_cast<Tagged*>(this);
    for (auto& sh : shadow) {
        sh = wlr_scene_buffer_create(tree, nullptr);
        sh->point_accepts_input = noInput;
    }
    bar = wlr_scene_buffer_create(tree, nullptr);
    wlr_scene_node_set_enabled(&tree->node, false);
    overTree = wlr_scene_tree_create(v->tree);
    overTree->node.data = static_cast<Tagged*>(this);
    over = wlr_scene_buffer_create(overTree, nullptr);
    wlr_scene_node_set_enabled(&overTree->node, false);
}

void Deco::raiseOver() {
    if (overTree) wlr_scene_node_raise_to_top(&overTree->node);
}

// one pixel of the app's own drawing (window-local, logical), to match its titlebar colour
static bool samplePixel(View* v, int x, int y, uint32_t* out) {
    wlr_surface* s = v->surface();
    if (!s || s->current.width <= 0 || s->current.height <= 0) return false;
    wlr_texture* tex = wlr_surface_get_texture(s);
    if (!tex) return false;
    wlr_box g = v->geo();
    double fx = (double)tex->width / s->current.width, fy = (double)tex->height / s->current.height;
    int px = (int)((x + (v->xdg ? g.x : 0)) * fx), py = (int)((y + (v->xdg ? g.y : 0)) * fy);
    if (px < 0 || py < 0 || px >= (int)tex->width || py >= (int)tex->height) return false;
    uint32_t pixel = 0;
    wlr_texture_read_pixels_options o = {&pixel, DRM_FORMAT_ARGB8888, 4, 0, 0, {px, py, 1, 1}};
    if (!wlr_texture_read_pixels(tex, &o)) return false;
    *out = pixel & 0xffffff;
    return true;
}

static void updateOverlay(Deco* d) {
    View* v = d->v;
    const CsdRule* r = d->rule;
    bool show = r && !v->ssd && !v->fullscreen && v->mapped && !r->covers.empty();
    wlr_scene_node_set_enabled(&d->overTree->node, show);
    if (!show) return;
    auto now = std::chrono::steady_clock::now();
    if (r->sampleX >= 0 && now - d->lastSample > std::chrono::milliseconds(400)) {
        d->lastSample = now;
        uint32_t px;
        if (samplePixel(v, r->sampleX, r->sampleY, &px)) d->overBg = px;
        else if (r->hasBg) d->overBg = r->bg;
    } else if (r->sampleX < 0 && r->hasBg) d->overBg = r->bg;
    float sc = v->lastOutput ? v->lastOutput->out->scale : v->s->maxScale();
    wlr_box g = v->geo();
    // the covered areas; a negative x counts from the right edge
    std::vector<wlr_box> boxes;
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
    for (wlr_box b : r->covers) {
        if (b.x < 0) b.x += g.width;
        boxes.push_back(b);
        x0 = std::min(x0, b.x);
        y0 = std::min(y0, b.y);
        x1 = std::max(x1, b.x + b.width);
        y1 = std::max(y1, b.y + b.height);
    }
    if (x1 <= x0 || y1 <= y0) return;
    if (d->overBg == d->overDrawnBg && d->active == d->overDrawnActive && d->hover == d->overHover &&
        d->pressed == d->overPressed && sc == d->overScale)
        return;
    d->overDrawnBg = d->overBg;
    d->overDrawnActive = d->active;
    d->overHover = d->hover;
    d->overPressed = d->pressed;
    d->overScale = sc;
    int w = x1 - x0, h = y1 - y0;
    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)std::ceil(w * sc), (int)std::ceil(h * sc));
    cairo_t* cr = cairo_create(surf);
    cairo_scale(cr, sc, sc);
    cairo_translate(cr, -x0, -y0);
    uint32_t bg = d->overBg;
    for (const wlr_box& b : boxes) cairo_rectangle(cr, b.x, b.y, b.width, b.height);
    rgb(cr, bg);
    cairo_fill(cr);
    double lum = 0.299 * ((bg >> 16) & 255) + 0.587 * ((bg >> 8) & 255) + 0.114 * (bg & 255);
    drawLights(cr, d, r->lightX, r->lightY, lum < 128);
    cairo_destroy(cr);
    wlr_buffer* buf = toBuffer(surf);
    wlr_scene_buffer_set_buffer(d->over, buf);
    wlr_buffer_drop(buf);
    wlr_scene_buffer_set_dest_size(d->over, w, h);
    wlr_scene_node_set_position(&d->overTree->node, x0, y0);
}

void Deco::destroy() {
    // the nodes go with the view's tree
    tree = nullptr;
    bar = nullptr;
}

int Deco::buttonAt(double lx, double ly) const {
    if (!v || v->fullscreen) return -1;
    double x0, cy;
    if (rule && !v->ssd) {
        x0 = rule->lightX;
        cy = rule->lightY;
    } else if (v->ssd) {
        x0 = kLight0;
        cy = kTitleH / 2.0;
    } else return -1;
    for (int i = 0; i < 3; i++) {
        double cx = x0 + i * kLightPitch;
        if (std::hypot(lx - cx, ly - cy) <= kLightD / 2 + 2) return i;
    }
    return -1;
}

static void drawBar(Deco* d, int w, float scale) {
    Server* s = d->v->s;
    int pw = (int)std::ceil(w * scale), ph = (int)std::ceil(kTitleH * scale);
    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    cairo_t* cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);
    bool dark = s->dark, on = d->active;
    // the bar
    roundedTop(cr, w, kTitleH, kRadius);
    rgb(cr, dark ? (on ? 0x2c2c2e : 0x252527) : (on ? 0xe8e8e8 : 0xf4f4f4));
    cairo_fill_preserve(cr);
    // a hairline highlight along the top edge, a separator along the bottom
    cairo_set_line_width(cr, 1);
    cairo_save(cr);
    cairo_clip(cr);
    roundedTop(cr, w, kTitleH + 2, kRadius);
    cairo_translate(cr, 0, 0.5);
    cairo_set_source_rgba(cr, 1, 1, 1, dark ? 0.10 : 0.6);
    cairo_stroke(cr);
    cairo_restore(cr);
    cairo_rectangle(cr, 0, kTitleH - 1, w, 1);
    cairo_set_source_rgba(cr, 0, 0, 0, dark ? 0.55 : 0.12);
    cairo_fill(cr);
    drawLights(cr, d, kLight0, kTitleH / 2.0, dark);
    // the title: centred, moved right of the lights when the window is narrow, cut short with …
    const double lightsEnd = kLight0 + 2 * kLightPitch + kLightD / 2 + 10;
    double room = w - lightsEnd - 10;
    if (room > 16 && !d->title.empty()) {
        PangoLayout* lay = pango_cairo_create_layout(cr);
        static PangoFontDescription* font = [] {
            const char* fam = getenv("SPHERE_UI_FONT");
            PangoFontDescription* f = pango_font_description_from_string(fam ? fam : "SF Pro Text, Inter, Cantarell, sans");
            pango_font_description_set_weight(f, PANGO_WEIGHT_SEMIBOLD);
            pango_font_description_set_absolute_size(f, 13 * PANGO_SCALE);
            return f;
        }();
        pango_layout_set_font_description(lay, font);
        pango_layout_set_text(lay, d->title.c_str(), -1);
        pango_layout_set_ellipsize(lay, PANGO_ELLIPSIZE_END);
        pango_layout_set_width(lay, (int)(room * PANGO_SCALE));
        pango_layout_set_single_paragraph_mode(lay, true);
        int tw, th;
        pango_layout_get_pixel_size(lay, &tw, &th);
        double tx = std::max((w - tw) / 2.0, lightsEnd);
        cairo_move_to(cr, tx, (kTitleH - th) / 2.0);
        rgb(cr, dark ? (on ? 0xe2e2e4 : 0x8a8a8e) : (on ? 0x3a3a3c : 0xa2a2a4));
        pango_cairo_show_layout(cr, lay);
        g_object_unref(lay);
    }
    cairo_destroy(cr);
    wlr_buffer* buf = toBuffer(surf);
    wlr_scene_buffer_set_buffer(d->bar, buf);
    wlr_buffer_drop(buf);
    wlr_scene_buffer_set_dest_size(d->bar, w, kTitleH);
}

static void placeShadow(Deco* d, int w, int h, float scale) {
    const ShadowImage& si = shadowImage(scale, d->active);
    double S = scale;
    double q = si.q, a = si.a, dy = si.dy, n = 2 * si.q + 1;
    // in frame coordinates (logical): where the straight edges begin, how far the shadow reaches
    double A = a / S, L = (q - a) / S, T = (q - a + dy) / S, B = (q - dy) / S - A;
    // small windows: the corners meet in the middle instead of overlapping
    double wA = std::min(A, w / 2.0), hA = std::min(A, h / 2.0);
    double cw = (A - wA) * S, ch = (A - hA) * S;   // source pixels cut off the inner side of the corners
    double midW = w - 2 * wA, midH = h - 2 * hA;
    double top = q + dy - ch, botY = q + dy + 1 + ch, left = q - cw, rightX = q + 1 + cw;
    struct P { double sx, sy, sw, sh, dx, dy, dw, dh; };
    const P pieces[8] = {
        {0, 0, left, top, -L, -T, L + wA, T + hA},                                       // top left
        {q, 0, 1, top, wA, -T, midW, T + hA},                                            // top
        {rightX, 0, n - rightX, top, w - wA, -T, wA + L, T + hA},                        // top right
        {0, q + dy, left, 1, -L, hA, L + wA, midH},                                      // left
        {rightX, q + dy, n - rightX, 1, w - wA, hA, wA + L, midH},                       // right
        {0, botY, left, n - botY, -L, h - hA, L + wA, hA + B},                           // bottom left
        {q, botY, 1, n - botY, wA, h - hA, midW, hA + B},                                // bottom
        {rightX, botY, n - rightX, n - botY, w - wA, h - hA, wA + L, hA + B},            // bottom right
    };
    for (int i = 0; i < 8; i++) {
        const P& p = pieces[i];
        wlr_scene_buffer* sb = d->shadow[i];
        // whole logical pixels, edges rounded the same way on both sides so pieces neither overlap nor gap
        int x0 = (int)std::lround(p.dx), y0 = (int)std::lround(p.dy);
        int dw = (int)std::lround(p.dx + p.dw) - x0, dh = (int)std::lround(p.dy + p.dh) - y0;
        if (dw <= 0 || dh <= 0 || p.sw <= 0 || p.sh <= 0) {
            wlr_scene_node_set_enabled(&sb->node, false);
            continue;
        }
        if (sb->buffer != si.buf) wlr_scene_buffer_set_buffer(sb, si.buf);
        wlr_fbox src = {p.sx, p.sy, p.sw, p.sh};
        wlr_scene_buffer_set_source_box(sb, &src);
        wlr_scene_buffer_set_dest_size(sb, dw, dh);
        wlr_scene_node_set_position(&sb->node, x0, y0);
        wlr_scene_node_set_enabled(&sb->node, true);
    }
}

void Deco::update() {
    if (!tree || !v) return;
    updateOverlay(this);
    bool show = v->ssd && !v->fullscreen && v->mapped;
    wlr_scene_node_set_enabled(&tree->node, show);
    if (!show) return;
    wlr_box g = v->geo();
    if (g.width <= 0 || g.height <= 0) return;
    float sc = v->lastOutput ? v->lastOutput->out->scale : v->s->maxScale();
    std::string t = v->title();
    int h = g.height + kTitleH;
    bool barDirty = g.width != w || sc != scale || t != title || barActive != active || barHover != hover || barPressed != pressed;
    bool shadowDirty = g.width != w || h != fh || sc != scale || shadowActive != active || shadowMax != v->maximized;
    w = g.width;
    fh = h;
    scale = sc;
    title = t;
    if (barDirty) {
        barActive = active;
        barHover = hover;
        barPressed = pressed;
        drawBar(this, w, scale);
    }
    if (shadowDirty) {
        shadowActive = active;
        shadowMax = v->maximized;
        if (v->maximized) for (auto* sh : shadow) wlr_scene_node_set_enabled(&sh->node, false);
        else placeShadow(this, w, h, scale);
    }
}

// ================================================================== window rules
// window-rules: one app per line, e.g.
//   com.anthropic.Claude  cover=8,8,103,27  lights=21.5,21.5  sample=4,4  bg=#191919
// cover=x,y,w,h   an area of the app's own buttons to paint over (window-local; x < 0: from the right edge)
// lights=x,y      centre of the first traffic light; sample=x,y  where to read the titlebar colour;
// bg=#rrggbb      the colour when it cannot be read
void Server::loadRules() {
    std::vector<std::string> files;
    if (const char* f = getenv("SPHERE_WINDOW_RULES")) files.push_back(f);
    const char* home = getenv("HOME");
    const char* xch = getenv("XDG_CONFIG_HOME");
    files.push_back(std::string(xch ? xch : std::string(home ? home : "") + "/.config") + "/sphereos/window-rules");
    char exe[4096];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n > 0) {
        exe[n] = 0;
        std::string dir = exe;
        dir = dir.substr(0, dir.rfind('/'));
        files.push_back(dir + "/../share/sphereos/window-rules");
        files.push_back(dir + "/../session/window-rules");   // the build tree
    }
    for (const std::string& f : files) {
        FILE* fp = fopen(f.c_str(), "r");
        if (!fp) continue;
        char line[1024];
        while (fgets(line, sizeof line, fp)) {
            char* save = nullptr;
            char* tok = strtok_r(line, " \t\r\n", &save);
            if (!tok || tok[0] == '#') continue;
            CsdRule r;
            r.appId = tok;
            while ((tok = strtok_r(nullptr, " \t\r\n", &save))) {
                double a, b, c, e;
                if (sscanf(tok, "cover=%lf,%lf,%lf,%lf", &a, &b, &c, &e) == 4) r.covers.push_back({(int)a, (int)b, (int)c, (int)e});
                else if (sscanf(tok, "lights=%lf,%lf", &a, &b) == 2) { r.lightX = a; r.lightY = b; }
                else if (sscanf(tok, "sample=%lf,%lf", &a, &b) == 2) { r.sampleX = (int)a; r.sampleY = (int)b; }
                else if (!strncmp(tok, "bg=#", 4)) { r.bg = (uint32_t)strtoul(tok + 4, nullptr, 16); r.hasBg = true; }
            }
            csdRules.push_back(r);
        }
        fclose(fp);
        fprintf(stderr, "[compositor] window rules: %s\n", f.c_str());
    }
}

const CsdRule* Server::ruleFor(const std::string& appId) const {
    for (const CsdRule& r : csdRules)
        if (!strcasecmp(r.appId.c_str(), appId.c_str())) return &r;
    return nullptr;
}

} // namespace sc
