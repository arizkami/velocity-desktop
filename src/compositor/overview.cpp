// sphere-compositor: Mission Control and the window switcher.
//
// Mission Control (Super-Tab, F3, Ctrl-Up, the shell's Mission Control): every window that is not
// minimised glides out of its place into a grid on its own screen, with no overlap, over a dimmed
// desktop; the menu bar and the Dock stay above and usable. The window under the pointer (or chosen
// with the arrow keys / Tab) gets an accent outline and its title in a capsule underneath. A click on
// a window, Return or Space brings it forward as they all glide back; a click on the desktop, Esc or
// Super-Tab again leaves with the focus where it was.
// The windows are pictures taken as it opens (framePicture), shown by scene buffers in lOverview
// (above the windows and their animations, below the menu bar and the Dock); the live windows are
// hidden (lViews disabled) until the way back ends.
//
// The switcher (Alt-Tab, Alt-Shift-Tab): windows in the order they were last used, the next one
// picked. A quick Alt-Tab just swaps with the last window; held ~0.1 s, a panel shows each window's
// picture and title. Tab / Shift-Tab / arrows step, the pointer picks too, letting go of Alt (or
// Return, or a click) brings the picked window forward (minimised ones come back), Esc leaves.
#include "server.h"
#include "../sphere/i18n.h"
#include "../sphere/motion.h"
#include <cairo.h>
#include <pango/pangocairo.h>

namespace sc {

namespace mo = sphere::motion;

wlr_buffer* cairoBuffer(cairo_surface_t* surf);   // deco.cpp

namespace {

constexpr mo::Bezier kGlide{0.2f, 0.85f, 0.25f, 1.0f};   // fast out, soft landing
constexpr double kOpenDur = 0.32, kCloseDur = 0.26, kRelayoutDur = 0.24;
constexpr float kDim = 0.42f;
constexpr double kAccentR = 10 / 255.0, kAccentG = 132 / 255.0, kAccentB = 1.0;

// the switcher's cells (logical px)
constexpr int kCellW = 216, kCellH = 180, kThumbH = 132, kPad = 18;
constexpr int kShowAfterMs = 110;
constexpr int kPanelShadow = 28;

bool noInput(wlr_scene_buffer*, double*, double*) { return false; }

void setOpacity(wlr_scene_buffer* b, float o) {
    if (!b) return;
    if (!(o > 0)) o = 0;
    wlr_scene_buffer_set_opacity(b, o < 1 ? o : 1);
}

void scheduleAll(Server* s) {
    for (Output* o : s->outputs) wlr_output_schedule_frame(o->out);
}

bool inside(const wlr_box& b, double x, double y) {
    return x >= b.x && y >= b.y && x < b.x + b.width && y < b.y + b.height;
}

wlr_box lerpBox(const wlr_box& a, const wlr_box& b, float t) {
    auto l = [t](int p, int q) { return (int)std::lround(p + (q - p) * (double)t); };
    return {l(a.x, b.x), l(a.y, b.y), std::max(1, l(a.width, b.width)), std::max(1, l(a.height, b.height))};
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

// a w x h (logical) cairo canvas at `scale`
struct Canvas {
    cairo_surface_t* surf = nullptr;
    cairo_t* cr = nullptr;
    Canvas(int w, int h, float scale) {
        int pw = std::max(1, (int)std::ceil(w * scale)), ph = std::max(1, (int)std::ceil(h * scale));
        surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
        cr = cairo_create(surf);
        cairo_scale(cr, scale, scale);
    }
    // the picture as a wlr_buffer (the canvas is used up)
    wlr_buffer* finish() {
        cairo_destroy(cr);
        cr = nullptr;
        wlr_buffer* b = cairoBuffer(surf);   // takes the surface
        surf = nullptr;
        return b;
    }
    ~Canvas() {
        if (cr) cairo_destroy(cr);
        if (surf) cairo_surface_destroy(surf);
    }
};

PangoLayout* textLayout(cairo_t* cr, const std::string& text, double px, bool bold, double width) {
    PangoLayout* lay = pango_cairo_create_layout(cr);
    const char* fam = getenv("SPHERE_UI_FONT");
    PangoFontDescription* f = pango_font_description_from_string(fam ? fam : "SF Pro Text, Inter, Cantarell, sans");
    pango_font_description_set_weight(f, bold ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_MEDIUM);
    pango_font_description_set_absolute_size(f, px * PANGO_SCALE);
    pango_layout_set_font_description(lay, f);
    pango_font_description_free(f);
    pango_layout_set_text(lay, text.c_str(), -1);
    pango_layout_set_single_paragraph_mode(lay, true);
    if (width > 0) {
        pango_layout_set_width(lay, (int)(width * PANGO_SCALE));
        pango_layout_set_ellipsize(lay, PANGO_ELLIPSIZE_END);
    }
    return lay;
}

std::string titleOf(View* v) {
    std::string t = v->title();
    if (t.empty()) t = v->appId();
    if (t.empty()) t = tr("Window");
    return t;
}

float outputScale(Server* s, Output* o) { return o ? o->out->scale : s->maxScale(); }

} // namespace

struct Thumb {
    View* v = nullptr;
    wlr_buffer* pic = nullptr;
    wlr_scene_buffer* node = nullptr;
    wlr_box from{}, slot{}, at{};   // glide start, end, where it is now (layout coordinates)
};

struct Overview {
    enum Mode { Mission, Switch } mode = Mission;
    wlr_scene_tree* tree = nullptr;
    std::vector<wlr_scene_rect*> dims;
    std::vector<Thumb> items;       // front (last used) first
    int sel = -1;
    View* before = nullptr;         // focused when it opened
    double t0 = 0, dur = 0;
    bool closing = false;
    bool dimmed = false;            // the dim is all the way in
    // Mission Control: outline + title of the chosen window
    wlr_scene_buffer* ring = nullptr;
    wlr_scene_buffer* label = nullptr;
    int hoverFor = -1, labelW = 0, labelH = 0;
    // switcher
    bool shown = false;
    wl_event_source* timer = nullptr;
    Output* out = nullptr;
    wlr_scene_buffer* panel = nullptr;
    wlr_box panelBox{};
    std::vector<wlr_box> cells;
};

// ================================================================== common
static void dropVisuals(Overview* o) {
    if (o->tree) wlr_scene_node_destroy(&o->tree->node);   // its buffers' nodes go with it
    o->tree = nullptr;
    o->dims.clear();
    o->ring = o->label = o->panel = nullptr;
    o->hoverFor = -1;
    for (Thumb& t : o->items) {
        t.node = nullptr;
        if (t.pic) wlr_buffer_drop(t.pic);
        t.pic = nullptr;
    }
}

static void destroyOverview(Server* s) {
    Overview* o = s->ov;
    if (!o) return;
    s->ov = nullptr;
    if (o->timer) wl_event_source_remove(o->timer);
    dropVisuals(o);
    wlr_scene_node_set_enabled(&s->lViews->node, true);
    delete o;
    s->pointerRefocus();
    scheduleAll(s);
}

// ================================================================== Mission Control
static Output* outputOf(Server* s, View* v) {
    for (Output* o : s->outputs)
        if (o == v->lastOutput && o->active()) return o;
    return s->mainOutput();
}

// the windows of each screen laid out without overlap, as large as they fit (WacOS's search:
// the row count that shows them largest), never larger than they are
static void layoutMission(Server* s, Overview* o) {
    for (Output* out : s->outputs) {
        if (!out->active()) continue;
        std::vector<Thumb*> mine;
        for (Thumb& t : o->items)
            if (outputOf(s, t.v) == out) mine.push_back(&t);
        size_t n = mine.size();
        if (!n) continue;
        wlr_box u = out->usable;
        const float gap = 36;
        float ax = u.x + 48, ay = u.y + 56, aw = u.width - 96.f, ah = u.height - 56.f - 56.f;
        if (aw < 100 || ah < 100) { ax = u.x; ay = u.y; aw = u.width; ah = u.height; }
        auto ww = [&](size_t i) { return (float)std::max(1, mine[i]->from.width); };
        auto wh = [&](size_t i) { return (float)std::max(1, mine[i]->from.height); };
        int bestRows = 1;
        float bestScore = -1;
        for (int rows = 1; rows <= (int)n; rows++) {
            int cols = (int)((n + rows - 1) / rows);
            float cw = (aw - gap * (cols - 1)) / cols, ch = (ah - gap * (rows - 1)) / rows;
            if (cw <= 0 || ch <= 0) continue;
            float score = 0;
            for (size_t i = 0; i < n; i++) {
                float k = std::min({cw / ww(i), ch / wh(i), 1.f});
                score += ww(i) * wh(i) * k * k;
            }
            if (score > bestScore * 1.02f) {
                bestScore = score;
                bestRows = rows;
            }
        }
        int rows = bestRows, cols = (int)((n + rows - 1) / rows);
        float cw = (aw - gap * (cols - 1)) / cols, ch = (ah - gap * (rows - 1)) / rows;
        float yPad = (ah - rows * ch - (rows - 1) * gap) / 2;
        for (int r = 0; r < rows; r++) {
            size_t a = (size_t)r * cols, b = std::min(n, a + cols);
            if (a >= n) break;
            std::vector<float> ks;
            float total = 0;
            for (size_t j = a; j < b; j++) {
                ks.push_back(std::min({cw / ww(j), ch / wh(j), 1.f}));
                total += ww(j) * ks.back();
            }
            total += gap * (b - a - 1);
            float x = ax + (aw - total) / 2, yc = ay + yPad + r * (ch + gap) + ch / 2;
            for (size_t j = a; j < b; j++) {
                float w2 = ww(j) * ks[j - a], h2 = wh(j) * ks[j - a];
                mine[j]->slot = {(int)std::lround(x), (int)std::lround(yc - h2 / 2), (int)std::lround(w2), (int)std::lround(h2)};
                x += w2 + gap;
            }
        }
    }
}

static void placeHover(Server* s, Overview* o) {
    if (o->hoverFor < 0 || o->hoverFor >= (int)o->items.size()) return;
    const wlr_box& b = o->items[o->hoverFor].at;
    if (o->ring) {
        wlr_scene_node_set_position(&o->ring->node, b.x - 6, b.y - 6);
        wlr_scene_buffer_set_dest_size(o->ring, b.width + 12, b.height + 12);
    }
    if (o->label) {
        int lx = b.x + (b.width - o->labelW) / 2, ly = b.y + b.height + 12;
        if (Output* out = outputOf(s, o->items[o->hoverFor].v))
            if (ly + o->labelH > out->usable.y + out->usable.height - 4) ly = b.y + b.height - o->labelH - 12;
        wlr_scene_node_set_position(&o->label->node, lx, ly);
    }
}

static void setHover(Server* s, Overview* o, int idx) {
    if (idx == o->hoverFor) return;
    if (o->ring) wlr_scene_node_destroy(&o->ring->node);
    if (o->label) wlr_scene_node_destroy(&o->label->node);
    o->ring = o->label = nullptr;
    o->hoverFor = idx;
    if (idx < 0 || idx >= (int)o->items.size() || !o->tree) return;
    Thumb& t = o->items[idx];
    float scale = outputScale(s, outputOf(s, t.v));
    // the accent outline, drawn for the size it ends at
    {
        int w = t.slot.width + 12, h = t.slot.height + 12;
        Canvas c(w, h, scale);
        roundRect(c.cr, 2.5, 2.5, w - 5, h - 5, 14);
        cairo_set_source_rgba(c.cr, kAccentR, kAccentG, kAccentB, 1);
        cairo_set_line_width(c.cr, 4);
        cairo_stroke(c.cr);
        wlr_buffer* b = c.finish();
        o->ring = wlr_scene_buffer_create(o->tree, b);
        wlr_buffer_drop(b);
        o->ring->point_accepts_input = noInput;
    }
    // the title in a capsule
    {
        std::string title = titleOf(t.v);
        Canvas probe(1, 1, 1);
        PangoLayout* lay = textLayout(probe.cr, title, 13, true, 420);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(lay, &tw, &th);
        g_object_unref(lay);
        o->labelW = tw + 32;
        o->labelH = 28;
        Canvas c(o->labelW, o->labelH, scale);
        roundRect(c.cr, 0, 0, o->labelW, o->labelH, o->labelH / 2.0);
        cairo_set_source_rgba(c.cr, 0.11, 0.11, 0.13, 0.82);
        cairo_fill_preserve(c.cr);
        cairo_set_source_rgba(c.cr, 1, 1, 1, 0.16);
        cairo_set_line_width(c.cr, 1);
        cairo_stroke(c.cr);
        lay = textLayout(c.cr, title, 13, true, 420);
        cairo_move_to(c.cr, 16, (o->labelH - th) / 2.0);
        cairo_set_source_rgba(c.cr, 1, 1, 1, 0.95);
        pango_cairo_show_layout(c.cr, lay);
        g_object_unref(lay);
        wlr_buffer* b = c.finish();
        o->label = wlr_scene_buffer_create(o->tree, b);
        wlr_buffer_drop(b);
        o->label->point_accepts_input = noInput;
    }
    placeHover(s, o);
    scheduleAll(s);
}

static void openMission(Server* s) {
    i18n::reload();   // no "settings" message here: the language as it is set now
    auto* o = new Overview;
    o->mode = Overview::Mission;
    o->before = s->focused;
    s->ov = o;
    o->tree = wlr_scene_tree_create(s->lOverview);
    for (Output* out : s->outputs) {
        float c[4] = {0, 0, 0, 0};
        wlr_scene_rect* r = wlr_scene_rect_create(o->tree, out->full.width, out->full.height, c);
        wlr_scene_node_set_position(&r->node, out->full.x, out->full.y);
        o->dims.push_back(r);
    }
    for (View* v : s->views) {
        if (!v->mapped || v->minimized) continue;
        s->endAnims(v, true);
        wlr_buffer* pic = s->framePicture(v, 0);
        if (!pic) continue;
        Thumb t;
        t.v = v;
        t.pic = pic;
        t.from = t.at = t.slot = v->frameBox();
        o->items.push_back(t);
    }
    // back to front, so the front window stays on top while they glide
    for (auto it = o->items.rbegin(); it != o->items.rend(); ++it) {
        it->node = wlr_scene_buffer_create(o->tree, it->pic);
        it->node->point_accepts_input = noInput;
        wlr_scene_buffer_set_dest_size(it->node, it->at.width, it->at.height);
        wlr_scene_node_set_position(&it->node->node, it->at.x, it->at.y);
    }
    layoutMission(s, o);
    wlr_scene_node_set_enabled(&s->lViews->node, false);
    o->t0 = mo::now();
    o->dur = kOpenDur * mo::slow();
    wlr_seat_pointer_clear_focus(s->seat);
    s->setCursor("default");
    scheduleAll(s);
}

static void closeMission(Server* s, View* target) {
    Overview* o = s->ov;
    if (!o || o->closing) return;
    setHover(s, o, -1);
    o->closing = true;
    for (Thumb& t : o->items) {
        t.from = t.at;
        t.slot = t.v->frameBox();
    }
    if (target && target->mapped) {
        for (Thumb& t : o->items)
            if (t.v == target && t.node) wlr_scene_node_raise_to_top(&t.node->node);
        s->focusView(target);
    }
    o->t0 = mo::now();
    o->dur = kCloseDur * mo::slow();
    scheduleAll(s);
}

static void tickMission(Server* s, Overview* o, double now) {
    float p = o->dur > 0 ? mo::clamp01((float)((now - o->t0) / o->dur)) : 1.f;
    float e = kGlide(p);
    for (Thumb& t : o->items) {
        t.at = lerpBox(t.from, t.slot, e);
        if (!t.node) continue;
        wlr_scene_node_set_position(&t.node->node, t.at.x, t.at.y);
        wlr_scene_buffer_set_dest_size(t.node, t.at.width, t.at.height);
    }
    // the dim follows the open / close; a re-layout (a window went) keeps it
    float dim = kDim;
    if (o->closing) dim = kDim * (1 - mo::easeInOut(p));
    else if (!o->dimmed) {
        dim = kDim * mo::easeOut(p);
        o->dimmed = p >= 1;
    }
    for (wlr_scene_rect* r : o->dims) {
        float c[4] = {0, 0, 0, dim};
        wlr_scene_rect_set_color(r, c);
    }
    placeHover(s, o);
    if (p >= 1 && o->closing) {
        destroyOverview(s);
        return;
    }
    if (p < 1) scheduleAll(s);
}

void Server::missionControl(int want) {
    if (ov && ov->mode == Overview::Switch) destroyOverview(this);
    bool open = ov && !ov->closing;
    if (want < 0) want = open ? 0 : 1;
    if (want == 1 && !open) {
        if (ov) destroyOverview(this);   // still gliding back: start over from where they are
        openMission(this);
    } else if (want == 0 && open) {
        closeMission(this, nullptr);
    }
}

// ================================================================== switcher
static void drawPanel(Server* s, Overview* o) {
    if (!o->panel) return;
    float scale = outputScale(s, o->out);
    const wlr_box& pb = o->panelBox;
    const int M = kPanelShadow;
    Canvas c(pb.width + 2 * M, pb.height + 2 * M, scale);
    cairo_t* cr = c.cr;
    bool dark = s->dark;
    // a soft shadow, so the panel stands apart from dark windows
    for (int i = M; i > 0; i -= 2) {
        roundRect(cr, M - i, M - i + 6, pb.width + 2 * i, pb.height + 2 * i, 26 + i);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.022);
        cairo_fill(cr);
    }
    cairo_translate(cr, M, M);
    roundRect(cr, 0.5, 0.5, pb.width - 1, pb.height - 1, 26);
    if (dark) cairo_set_source_rgba(cr, 0.17, 0.17, 0.19, 0.97);
    else cairo_set_source_rgba(cr, 0.96, 0.96, 0.97, 0.97);
    cairo_fill_preserve(cr);
    if (dark) cairo_set_source_rgba(cr, 1, 1, 1, 0.20);
    else cairo_set_source_rgba(cr, 0, 0, 0, 0.12);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
    for (size_t i = 0; i < o->cells.size() && i < o->items.size(); i++) {
        wlr_box cb = o->cells[i];
        double x = cb.x - pb.x, y = cb.y - pb.y;
        bool on = (int)i == o->sel;
        if (on) {
            roundRect(cr, x + 3, y + 3, cb.width - 6, cb.height - 6, 16);
            if (dark) cairo_set_source_rgba(cr, 1, 1, 1, 0.14);
            else cairo_set_source_rgba(cr, 0, 0, 0, 0.08);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, kAccentR, kAccentG, kAccentB, 0.9);
            cairo_set_line_width(cr, 2);
            cairo_stroke(cr);
        }
        if (!o->items[i].pic) {   // no picture (nothing drawn yet): a plain card
            roundRect(cr, x + 14, y + 14, cb.width - 28, kThumbH - 8, 12);
            if (dark) cairo_set_source_rgba(cr, 1, 1, 1, 0.08);
            else cairo_set_source_rgba(cr, 0, 0, 0, 0.06);
            cairo_fill(cr);
        }
        std::string title = titleOf(o->items[i].v);
        if (o->items[i].v->minimized) title = "— " + title;
        PangoLayout* lay = textLayout(cr, title, 12.5, on, cb.width - 20);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(lay, &tw, &th);
        cairo_move_to(cr, x + (cb.width - tw) / 2.0, y + 10 + kThumbH + (cb.height - 10 - kThumbH - th) / 2.0);
        double a = on ? 0.95 : 0.7;
        if (dark) cairo_set_source_rgba(cr, 1, 1, 1, a);
        else cairo_set_source_rgba(cr, 0, 0, 0, a);
        pango_cairo_show_layout(cr, lay);
        g_object_unref(lay);
    }
    wlr_buffer* b = c.finish();
    wlr_scene_buffer_set_buffer(o->panel, b);
    wlr_buffer_drop(b);
    wlr_scene_buffer_set_dest_size(o->panel, pb.width + 2 * M, pb.height + 2 * M);
    scheduleAll(s);
}

static void showSwitcher(Server* s) {
    Overview* o = s->ov;
    if (!o || o->mode != Overview::Switch) return;
    dropVisuals(o);
    o->out = s->primaryOutput();
    if (!o->out || o->items.empty()) return;
    float scale = outputScale(s, o->out);
    size_t n = o->items.size();
    wlr_box u = o->out->usable;
    int cellW = kCellW;
    int maxCols = std::max(1, (u.width - 80 - 2 * kPad) / cellW);
    int cols = (int)std::min<size_t>(n, (size_t)maxCols);
    int rows = (int)((n + cols - 1) / cols);
    int pw = cols * cellW + 2 * kPad, ph = rows * kCellH + 2 * kPad;
    o->panelBox = {u.x + (u.width - pw) / 2, u.y + std::max(0, (u.height - ph) / 2), pw, ph};
    o->cells.clear();
    for (size_t i = 0; i < n; i++) {
        int r = (int)(i / cols), c = (int)(i % cols);
        int inRow = (int)std::min<size_t>(cols, n - (size_t)r * cols);
        int x0 = o->panelBox.x + kPad + (cols - inRow) * cellW / 2;
        o->cells.push_back({x0 + c * cellW, o->panelBox.y + kPad + r * kCellH, cellW, kCellH});
    }
    o->tree = wlr_scene_tree_create(s->lOverview);
    o->panel = wlr_scene_buffer_create(o->tree, nullptr);
    o->panel->point_accepts_input = noInput;
    wlr_scene_node_set_position(&o->panel->node, o->panelBox.x - kPanelShadow, o->panelBox.y - kPanelShadow);
    int boxW = cellW - 28, boxH = kThumbH - 8;
    for (size_t i = 0; i < n; i++) {
        Thumb& t = o->items[i];
        int bw = 0, bh = 0;
        t.pic = s->framePicture(t.v, (int)std::ceil(std::max(boxW, boxH) * scale), &bw, &bh);
        if (!t.pic || bw <= 0 || bh <= 0) continue;
        double lw = bw / scale, lh = bh / scale;   // its size on the screen
        double k = std::min({boxW / lw, boxH / lh, 1.0});
        int dw = std::max(1, (int)std::lround(lw * k)), dh = std::max(1, (int)std::lround(lh * k));
        const wlr_box& cb = o->cells[i];
        t.at = {cb.x + (cb.width - dw) / 2, cb.y + 14 + (boxH - dh) / 2, dw, dh};
        t.node = wlr_scene_buffer_create(o->tree, t.pic);
        t.node->point_accepts_input = noInput;
        wlr_scene_buffer_set_dest_size(t.node, dw, dh);
        wlr_scene_node_set_position(&t.node->node, t.at.x, t.at.y);
    }
    drawPanel(s, o);
    o->shown = true;
    o->t0 = mo::now();
    o->dur = 0.12 * mo::slow();
    setOpacity(o->panel, 0);
    for (Thumb& t : o->items) setOpacity(t.node, 0);
    scheduleAll(s);
}

static void commitSwitcher(Server* s, bool apply) {
    Overview* o = s->ov;
    if (!o || o->mode != Overview::Switch) return;
    View* v = apply && o->sel >= 0 && o->sel < (int)o->items.size() ? o->items[o->sel].v : nullptr;
    destroyOverview(s);
    if (v && v->mapped) s->focusView(v);   // brings a minimised one back too
}

static void stepSwitcher(Server* s, int d) {
    Overview* o = s->ov;
    int n = (int)o->items.size();
    if (n == 0) return;
    o->sel = ((o->sel + d) % n + n) % n;
    if (o->shown) drawPanel(s, o);
}

void Server::switcher(bool backward) {
    if (ov && ov->mode == Overview::Mission) return;
    if (ov) {
        stepSwitcher(this, backward ? -1 : 1);
        return;
    }
    std::vector<View*> list;
    for (View* v : views)
        if (v->mapped) list.push_back(v);
    if (list.empty()) return;
    i18n::reload();
    auto* o = new Overview;
    o->mode = Overview::Switch;
    o->before = focused;
    for (View* v : list) {
        Thumb t;
        t.v = v;
        o->items.push_back(t);
    }
    int n = (int)list.size();
    // the front window is first; a minimised one in front doesn't count as "here"
    o->sel = n == 1 ? 0 : (backward ? n - 1 : 1);
    if (n > 1 && list[0]->minimized && !backward) o->sel = 0;
    ov = o;
    o->timer = wl_event_loop_add_timer(loop, [](void* d) {
        auto* s = static_cast<Server*>(d);
        if (!s->ov || s->ov->mode != Overview::Switch) return 0;
        // Alt already up (a scripted Alt-Tab): just switch
        wlr_keyboard* kb = wlr_seat_get_keyboard(s->seat);
        if (kb && !(wlr_keyboard_get_modifiers(kb) & WLR_MODIFIER_ALT)) {
            commitSwitcher(s, true);
            return 0;
        }
        showSwitcher(s);
        return 0;
    }, this);
    wl_event_source_timer_update(o->timer, kShowAfterMs);
}

// ================================================================== input + frames
static bool isModifierKey(xkb_keysym_t k) {
    switch (k) {
    case XKB_KEY_Shift_L: case XKB_KEY_Shift_R: case XKB_KEY_Control_L: case XKB_KEY_Control_R:
    case XKB_KEY_Alt_L: case XKB_KEY_Alt_R: case XKB_KEY_Super_L: case XKB_KEY_Super_R:
    case XKB_KEY_Meta_L: case XKB_KEY_Meta_R: case XKB_KEY_ISO_Level3_Shift: case XKB_KEY_Caps_Lock:
        return true;
    default:
        return false;
    }
}

// the window next to the chosen one in a direction (Mission Control's arrow keys)
static int neighbour(Overview* o, int from, int dx, int dy) {
    int n = (int)o->items.size();
    if (n == 0) return -1;
    if (from < 0 || from >= n) return 0;
    const wlr_box& a = o->items[from].slot;
    double ax = a.x + a.width / 2.0, ay = a.y + a.height / 2.0;
    int best = -1;
    double bestD = 1e18;
    for (int i = 0; i < n; i++) {
        if (i == from) continue;
        const wlr_box& b = o->items[i].slot;
        double bx = b.x + b.width / 2.0 - ax, by = b.y + b.height / 2.0 - ay;
        double along = bx * dx + by * dy, across = std::fabs(bx * dy) + std::fabs(by * dx);
        if (along <= 1) continue;
        double d = along + across * 2;
        if (d < bestD) {
            bestD = d;
            best = i;
        }
    }
    return best < 0 ? from : best;
}

bool Server::overviewKey(uint32_t mods, xkb_keysym_t sym, bool pressed) {
    Overview* o = ov;
    if (!o) return false;
    if (o->mode == Overview::Switch) {
        if (!pressed) {
            if (sym == XKB_KEY_Alt_L || sym == XKB_KEY_Alt_R || sym == XKB_KEY_Meta_L || sym == XKB_KEY_Meta_R)
                commitSwitcher(this, true);
            return false;
        }
        if (isModifierKey(sym)) return false;
        switch (sym) {
        case XKB_KEY_Tab: stepSwitcher(this, (mods & WLR_MODIFIER_SHIFT) ? -1 : 1); break;
        case XKB_KEY_ISO_Left_Tab: case XKB_KEY_Left: case XKB_KEY_Up: case XKB_KEY_grave: stepSwitcher(this, -1); break;
        case XKB_KEY_Right: case XKB_KEY_Down: stepSwitcher(this, 1); break;
        case XKB_KEY_Escape: commitSwitcher(this, false); break;
        case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_space: commitSwitcher(this, true); break;
        default: break;
        }
        return true;
    }
    // Mission Control
    if (!pressed || isModifierKey(sym)) return false;
    if (o->closing) return true;
    int n = (int)o->items.size();
    switch (sym) {
    case XKB_KEY_Escape: case XKB_KEY_F3:
        closeMission(this, nullptr);
        break;
    case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_space:
        closeMission(this, o->hoverFor >= 0 && o->hoverFor < n ? o->items[o->hoverFor].v : nullptr);
        break;
    case XKB_KEY_Tab: case XKB_KEY_ISO_Left_Tab:
        if (mods & WLR_MODIFIER_LOGO) closeMission(this, nullptr);
        else if (n) setHover(this, o, o->hoverFor < 0 ? 0 : ((o->hoverFor + ((mods & WLR_MODIFIER_SHIFT) || sym == XKB_KEY_ISO_Left_Tab ? -1 : 1)) % n + n) % n);
        break;
    case XKB_KEY_Up:
        if (mods & WLR_MODIFIER_CTRL) closeMission(this, nullptr);
        else setHover(this, o, neighbour(o, o->hoverFor, 0, -1));
        break;
    case XKB_KEY_Down: setHover(this, o, neighbour(o, o->hoverFor, 0, 1)); break;
    case XKB_KEY_Left: setHover(this, o, neighbour(o, o->hoverFor, -1, 0)); break;
    case XKB_KEY_Right: setHover(this, o, neighbour(o, o->hoverFor, 1, 0)); break;
    default: break;
    }
    return true;
}

void Server::overviewModifiers(uint32_t mods) {
    if (ov && ov->mode == Overview::Switch && !(mods & WLR_MODIFIER_ALT)) commitSwitcher(this, true);
}

static int thumbAt(Overview* o, double x, double y) {
    for (size_t i = 0; i < o->items.size(); i++)   // front first: the topmost
        if (o->items[i].node && inside(o->items[i].at, x, y)) return (int)i;
    return -1;
}

static bool overLayer(Server* s) {
    wlr_surface* surf;
    double sx, sy;
    Tagged* hit = tagAt(s, s->cursor->x, s->cursor->y, &surf, &sx, &sy, nullptr);
    return hit && hit->kind == Kind::Layer;
}

bool Server::overviewMotion() {
    Overview* o = ov;
    if (!o) return false;
    if (o->mode == Overview::Switch) {
        if (!o->shown) return false;
        for (size_t i = 0; i < o->cells.size(); i++)
            if (inside(o->cells[i], cursor->x, cursor->y) && (int)i != o->sel) {
                o->sel = (int)i;
                drawPanel(this, o);
            }
        return false;   // the pointer still reaches the windows below
    }
    if (overLayer(this)) {   // the menu bar and the Dock stay usable
        setHover(this, o, -1);
        return false;
    }
    wlr_seat_pointer_clear_focus(seat);
    setCursor("default");
    if (!o->closing) setHover(this, o, thumbAt(o, cursor->x, cursor->y));
    return true;
}

bool Server::overviewButton(bool press) {
    Overview* o = ov;
    if (!o) return false;
    if (o->mode == Overview::Switch) {
        if (!o->shown || !inside(o->panelBox, cursor->x, cursor->y)) return false;
        if (press)
            for (size_t i = 0; i < o->cells.size(); i++)
                if (inside(o->cells[i], cursor->x, cursor->y)) {
                    o->sel = (int)i;
                    commitSwitcher(this, true);
                    return true;
                }
        return true;
    }
    if (overLayer(this)) {   // a click in the Dock or the menu bar: it does its thing, Mission Control goes
        if (press) closeMission(this, nullptr);
        return false;
    }
    if (press && !o->closing) {
        int i = thumbAt(o, cursor->x, cursor->y);
        closeMission(this, i >= 0 ? o->items[i].v : nullptr);
    }
    return true;
}

void Server::tickOverview() {
    Overview* o = ov;
    if (!o) return;
    double now = mo::now();
    if (o->mode == Overview::Mission) {
        tickMission(this, o, now);
        return;
    }
    if (!o->shown) return;
    float p = o->dur > 0 ? mo::clamp01((float)((now - o->t0) / o->dur)) : 1.f;
    float e = mo::easeOut(p);
    setOpacity(o->panel, e);
    for (Thumb& t : o->items) setOpacity(t.node, e);
    if (p < 1) scheduleAll(this);
}

// the screens changed: the grid (or the switcher's panel) was laid out for the old ones
void Server::overviewScreensChanged() { destroyOverview(this); }

void Server::overviewForget(View* v) {
    Overview* o = ov;
    if (!o) return;
    if (o->before == v) o->before = nullptr;
    int idx = -1;
    for (size_t i = 0; i < o->items.size(); i++)
        if (o->items[i].v == v) idx = (int)i;
    if (idx < 0) return;
    if (o->mode == Overview::Switch) {
        bool wasShown = o->shown;
        if (o->items[idx].node) wlr_scene_node_destroy(&o->items[idx].node->node);
        if (o->items[idx].pic) wlr_buffer_drop(o->items[idx].pic);
        o->items.erase(o->items.begin() + idx);
        if (o->items.empty()) {
            destroyOverview(this);
            return;
        }
        if (o->sel > idx || o->sel >= (int)o->items.size()) o->sel = std::max(0, o->sel - 1);
        if (wasShown) showSwitcher(this);
        return;
    }
    setHover(this, o, -1);
    if (o->items[idx].node) wlr_scene_node_destroy(&o->items[idx].node->node);
    if (o->items[idx].pic) wlr_buffer_drop(o->items[idx].pic);
    o->items.erase(o->items.begin() + idx);
    if (o->closing) return;
    // the others close ranks
    for (Thumb& t : o->items) t.from = t.at;
    layoutMission(this, o);
    o->dimmed = true;
    o->t0 = mo::now();
    o->dur = kRelayoutDur * mo::slow();
    scheduleAll(this);
}

void Server::overviewMapped(View* v) {
    (void)v;
    if (ov && ov->mode == Overview::Mission) closeMission(this, nullptr);
}

} // namespace sc
