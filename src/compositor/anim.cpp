// sphere-compositor: window animations (WacOS / macOS timings, src/sphere/motion.h).
//
// wlr_scene cannot scale or warp a live tree, so an animation works on a snapshot: the window's
// whole tree (shadow, titlebar, content) is drawn once into a buffer, the real tree is hidden, and
// scene buffers showing the snapshot are moved / scaled / faded each frame in lAnim (above the
// windows, below the Dock). At the end the real tree comes back.
//   open      grows .94 -> 1, fades in and comes into focus, 140 ms ease-in-out
//   close     shrinks to .94, goes out of focus and fades, 120 ms ease-in
//   zoom      glides from the old frame to the new, 180 ms ease-in-out,
//             cross-fading into the live window at the end
//   genie     minimise into the Dock icon through a funnel, 360 ms ease-in-out;
//             the snapshot is cut into horizontal strips, the bottom ones
//             leave first; restore plays it backwards                        (genio.rs)
// Motion blur: behind the snapshot, kGhosts copies of it posed a few ms earlier and later (sharing
// its buffer), faint where the window moves fast and gone where it hardly moves: a smear along the
// path like a camera shutter's. SPHERE_MOTION_BLUR=0 turns it off.
#include "server.h"
#include "../sphere/motion.h"

namespace sc {

namespace mo = sphere::motion;

struct Snap {
    wlr_buffer* buf = nullptr;
    int bw = 0, bh = 0;          // buffer pixels
    wlr_box box{};               // layout coordinates it covers
};

struct Anim {
    enum Kind { Open, Close, Zoom, Genie } kind;
    View* v = nullptr;           // null once the window is gone (close)
    bool reverse = false;        // genie: restoring from the Dock
    wlr_scene_tree* tree = nullptr;
    std::vector<wlr_scene_buffer*> nodes;
    std::vector<std::vector<wlr_scene_buffer*>> ghosts;   // motion blur, under nodes
    const double* ghostDt = nullptr;                      // kGhostDt / kGenieDt
    const float* ghostAlpha = nullptr;
    wlr_scene_buffer* soft = nullptr;   // open / close: the snapshot out of focus, on top
    Snap snap;
    wlr_box from{}, to{};        // open / close / zoom: frame boxes; genie: -, icon box
    wlr_box ref{};               // the window frame when the snapshot was taken
    double t0 = 0, dur = 0;
    bool revealed = false;
};

// wlroots asserts 0 <= opacity <= 1; float rounding at the end of a fade lands just below 0
static void setOpacity(wlr_scene_buffer* b, float o) {
    if (!(o > 0)) o = 0;   // also NaN
    wlr_scene_buffer_set_opacity(b, o < 1 ? o : 1);
}

static bool noInput(wlr_scene_buffer*, double*, double*) { return false; }

static float viewScale(Server* s, View* v) {
    if (v && v->lastOutput) return v->lastOutput->out->scale;
    return s->maxScale();
}

// The window as it looks now (or as it looked when it was hidden), shadow included.
static bool snapshot(Server* s, View* v, Snap& out) {
    wlr_scene_node* root = &v->tree->node;
    int px = 0, py = 0;
    if (root->parent) wlr_scene_node_coords(&root->parent->node, &px, &py);
    std::vector<SceneItem> items;
    sceneWalk(root, px, py, nullptr, items, true);
    if (items.empty()) return false;
    int x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
    bool content = false;
    for (const SceneItem& it : items) {
        x0 = std::min(x0, it.x);
        y0 = std::min(y0, it.y);
        x1 = std::max(x1, it.x + it.w);
        y1 = std::max(y1, it.y + it.h);
        if (it.n->type == WLR_SCENE_NODE_BUFFER && wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(it.n)))
            content = true;
    }
    if (!content || x1 <= x0 || y1 <= y0) return false;
    float scale = viewScale(s, v);
    out.box = {x0, y0, x1 - x0, y1 - y0};
    out.bw = std::min(8192, (int)std::ceil(out.box.width * scale));
    out.bh = std::min(8192, (int)std::ceil(out.box.height * scale));
    const wlr_drm_format* fmt = argbFormat(s);
    if (!fmt) return false;
    out.buf = wlr_allocator_create_buffer(s->allocator, out.bw, out.bh, fmt);
    if (!out.buf) return false;
    wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(s->renderer, out.buf, nullptr);
    if (!pass) {
        wlr_buffer_drop(out.buf);
        out.buf = nullptr;
        return false;
    }
    wlr_render_rect_options clear{};
    clear.box = {0, 0, out.bw, out.bh};
    clear.color = {0, 0, 0, 0};
    clear.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
    wlr_render_pass_add_rect(pass, &clear);
    sceneRender(s, pass, items, out.box.x, out.box.y, (float)out.bw / out.box.width, (float)out.bh / out.box.height);
    wlr_render_pass_submit(pass);
    dropTempTextures(s);
    return true;
}

// the snapshot out of focus: halved three times (each halving a 2x2 average with bilinear
// sampling), shown at full size it is a ~8 px blur
static wlr_buffer* softSnapshot(Server* s, const Snap& snap) {
    const wlr_drm_format* fmt = argbFormat(s);
    if (!fmt || !snap.buf) return nullptr;
    wlr_buffer* src = snap.buf;
    int sw = snap.bw, sh = snap.bh;
    for (int i = 0; i < 3; i++) {
        int dw = std::max(1, sw / 2), dh = std::max(1, sh / 2);
        wlr_buffer* dst = wlr_allocator_create_buffer(s->allocator, dw, dh, fmt);
        wlr_texture* tex = dst ? wlr_texture_from_buffer(s->renderer, src) : nullptr;
        wlr_render_pass* pass = tex ? wlr_renderer_begin_buffer_pass(s->renderer, dst, nullptr) : nullptr;
        if (!pass) {
            if (tex) wlr_texture_destroy(tex);
            if (dst) wlr_buffer_drop(dst);
            if (src != snap.buf) wlr_buffer_drop(src);
            return nullptr;
        }
        wlr_render_texture_options to{};
        to.texture = tex;
        to.src_box = {0, 0, (double)sw, (double)sh};
        to.dst_box = {0, 0, dw, dh};
        to.filter_mode = WLR_SCALE_FILTER_BILINEAR;
        to.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
        wlr_render_pass_add_texture(pass, &to);
        wlr_render_pass_submit(pass);
        wlr_texture_destroy(tex);
        if (src != snap.buf) wlr_buffer_drop(src);
        src = dst;
        sw = dw;
        sh = dh;
    }
    return src;
}

static void scheduleAll(Server* s) {
    for (Output* o : s->outputs) wlr_output_schedule_frame(o->out);
}

// motion blur: a shutter open around the frame's time, ~22 ms wide: ghosts posed that much later
// (the leading edge: growing or moving away, the window's past is hidden under it) and earlier
// (the trail), each as strong as the window is fast at that moment
// (eight thin samples: fewer, stronger ones show as separate edges instead of a smear)
static const double kGhostDt[] = {0.00275, -0.00275, 0.0055, -0.0055, 0.00825, -0.00825, 0.011, -0.011};
static const float kGhostAlpha[] = {0.30f, 0.30f, 0.22f, 0.22f, 0.14f, 0.14f, 0.07f, 0.07f};
static constexpr int kGhosts = 8;
// the genie has a node per strip (up to 120) in every layer: four wider-spaced, stronger samples
static const double kGenieDt[] = {0.0055, -0.0055, 0.011, -0.011};
static const float kGenieAlpha[] = {0.36f, 0.36f, 0.18f, 0.18f};
static constexpr int kGenieGhosts = 4;

static bool motionBlur() {
    static bool on = [] {
        const char* e = getenv("SPHERE_MOTION_BLUR");
        return !(e && *e == '0');
    }();
    return on;
}

static std::vector<wlr_scene_buffer*> makeLayer(wlr_scene_tree* parent, wlr_buffer* buf, int strips) {
    std::vector<wlr_scene_buffer*> out;
    for (int i = 0; i < strips; i++) {
        wlr_scene_buffer* n = wlr_scene_buffer_create(parent, buf);
        n->point_accepts_input = noInput;
        out.push_back(n);
    }
    return out;
}

static Anim* start(Server* s, Anim::Kind kind, View* v, Snap snap, double dur, int strips = 1) {
    auto* a = new Anim;
    a->kind = kind;
    a->v = v;
    a->snap = snap;
    a->t0 = mo::now();
    a->dur = dur * mo::slow();
    a->tree = wlr_scene_tree_create(s->lAnim);
    // scene order = creation order: the oldest ghost at the bottom, the snapshot itself on top
    if (motionBlur()) {
        bool genie = strips > 1;
        a->ghostDt = genie ? kGenieDt : kGhostDt;
        a->ghostAlpha = genie ? kGenieAlpha : kGhostAlpha;
        int count = genie ? kGenieGhosts : kGhosts;
        a->ghosts.resize(count);
        for (int g = count - 1; g >= 0; g--) {
            a->ghosts[g] = makeLayer(a->tree, snap.buf, strips);
            for (wlr_scene_buffer* n : a->ghosts[g]) wlr_scene_node_set_enabled(&n->node, false);
        }
    }
    a->nodes = makeLayer(a->tree, snap.buf, strips);
    if ((kind == Anim::Open || kind == Anim::Close) && !mo::reduceMotion())
        if (wlr_buffer* soft = softSnapshot(s, snap)) {
            a->soft = wlr_scene_buffer_create(a->tree, soft);   // the scene keeps it locked
            if (a->soft) a->soft->point_accepts_input = noInput;
            wlr_buffer_drop(soft);
        }
    s->anims.push_back(a);
    scheduleAll(s);
    if (getenv("SPHERE_ANIM_DEBUG"))
        fprintf(stderr, "[anim] %.3f start %s %.2fs box %d,%d %dx%d\n", a->t0, (const char*[]){"open", "close", "zoom", "genie"}[kind],
                a->dur, snap.box.x, snap.box.y, snap.box.width, snap.box.height);
    return a;
}

static void reveal(View* v) {
    if (v && v->mapped && !v->minimized) wlr_scene_node_set_enabled(&v->tree->node, true);
}

static void finish(Server* s, Anim* a, bool showView) {
    if (getenv("SPHERE_ANIM_DEBUG")) fprintf(stderr, "[anim] %.3f end\n", mo::now());
    if (showView && !a->revealed) reveal(a->v);
    wlr_scene_node_destroy(&a->tree->node);
    if (a->snap.buf) wlr_buffer_drop(a->snap.buf);
    s->anims.remove(a);
    delete a;
}

void Server::endAnims(View* v, bool show) {
    for (auto it = anims.begin(); it != anims.end();) {
        Anim* a = *it++;
        if (a->v == v) finish(this, a, show);
    }
}

bool Server::animating(View* v) const {
    for (Anim* a : anims)
        if (a->v == v) return true;
    return false;
}

// Puts the snapshot so that frame box `f` (where the window frame was when it was taken) lands on `to`.
static void placeScaled(Anim* a, wlr_scene_buffer* n, const wlr_box& f, double tx, double ty, double tw, double th) {
    double sx = tw / std::max(1, f.width), sy = th / std::max(1, f.height);
    const wlr_box& b = a->snap.box;
    double x = tx + (b.x - f.x) * sx, y = ty + (b.y - f.y) * sy;
    int ix = (int)std::lround(x), iy = (int)std::lround(y);
    int w = std::max(1, (int)std::lround(x + b.width * sx) - ix), h = std::max(1, (int)std::lround(y + b.height * sy) - iy);
    wlr_scene_node_set_position(&n->node, ix, iy);
    wlr_scene_buffer_set_dest_size(n, w, h);
}

static void scaleAbout(Anim* a, wlr_scene_buffer* n, const wlr_box& f, double k) {
    double cx = f.x + f.width / 2.0, cy = f.y + f.height / 2.0;
    placeScaled(a, n, f, cx - f.width * k / 2, cy - f.height * k / 2, f.width * k, f.height * k);
}

// ------------------------------------------------------------------------------- genie

static void genieFrame(Anim* a, const std::vector<wlr_scene_buffer*>& nodes, float p, float alpha) {
    const wlr_box& W = a->snap.box;
    const wlr_box& I = a->to;
    int n = (int)nodes.size();
    float A = mo::easeInOut(mo::clamp01(p / 0.4f));         // the funnel forms
    float B = mo::clamp01((p - 0.22f) / 0.78f);              // the window pours through it
    const float stagger = 0.35f;
    auto rowY = [&](float v) {
        float q = mo::clamp01((B - (1 - v) * stagger) / (1 - stagger));
        q = mo::easeInOut(q);
        return mo::lerp(W.y + v * W.height, I.y + v * I.height, q);
    };
    float span = std::max(1.f, (float)(I.y - W.y));
    float fade = 1 - mo::clamp01((p - 0.88f) / 0.12f);
    float prevY = rowY(0);
    for (int i = 0; i < n; i++) {
        float v1 = (i + 1) / (float)n;
        float ya = prevY, yb = rowY(v1);
        prevY = yb;
        float ym = (ya + yb) / 2;
        float t = mo::clamp01((ym - W.y) / span);
        float bend = A * t * t * (3 - 2 * t);
        float xl = mo::lerp((float)W.x, (float)I.x, bend), xr = mo::lerp((float)(W.x + W.width), (float)(I.x + I.width), bend);
        int iy0 = (int)std::lround(ya), iy1 = (int)std::lround(yb);
        int ix0 = (int)std::lround(xl), ix1 = (int)std::lround(xr);
        wlr_scene_buffer* node = nodes[i];
        if (iy1 <= iy0 || ix1 <= ix0) {
            wlr_scene_node_set_enabled(&node->node, false);
            continue;
        }
        wlr_scene_node_set_enabled(&node->node, true);
        wlr_scene_node_set_position(&node->node, ix0, iy0);
        wlr_scene_buffer_set_dest_size(node, ix1 - ix0, iy1 - iy0);
        setOpacity(node, fade * alpha);
    }
}

// ------------------------------------------------------------------------------- per frame

// Poses one layer (the snapshot or a ghost) at progress p (0..1, linear time), opacity times alpha.
static void pose(Anim* a, const std::vector<wlr_scene_buffer*>& nodes, float p, float alpha) {
    wlr_scene_buffer* n = nodes[0];
    switch (a->kind) {
    case Anim::Open: {
        float k = mo::easeInOut(p);
        scaleAbout(a, n, a->from, mo::lerp(0.94f, 1.f, k));
        setOpacity(n, mo::clamp01(p * 1.8f) * alpha);
        break;
    }
    case Anim::Close:
        scaleAbout(a, n, a->from, mo::lerp(1.f, 0.94f, mo::easeIn(p)));
        setOpacity(n, (1 - mo::easeIn(p)) * alpha);
        break;
    case Anim::Zoom: {
        float k = mo::easeInOut(p);
        double x = mo::lerp(a->from.x, a->to.x, k), y = mo::lerp(a->from.y, a->to.y, k);
        double w = mo::lerp(a->from.width, a->to.width, k), h = mo::lerp(a->from.height, a->to.height, k);
        placeScaled(a, n, a->ref, x, y, w, h);
        // the live window takes over for the last 30 %
        setOpacity(n, (p < 0.7f ? 1.f : 1 - (p - 0.7f) / 0.3f) * alpha);
        break;
    }
    case Anim::Genie:
        genieFrame(a, nodes, a->reverse ? 1 - mo::easeInOut(p) : mo::easeInOut(p), alpha);
        break;
    }
}

// where a layer is: the box around its visible nodes
static bool layerBox(const std::vector<wlr_scene_buffer*>& nodes, double& x0, double& y0, double& x1, double& y1) {
    bool any = false;
    for (wlr_scene_buffer* n : nodes) {
        if (!n->node.enabled) continue;
        double ax = n->node.x, ay = n->node.y, bx = ax + n->dst_width, by = ay + n->dst_height;
        if (!any) x0 = ax, y0 = ay, x1 = bx, y1 = by;
        else x0 = std::min(x0, ax), y0 = std::min(y0, ay), x1 = std::max(x1, bx), y1 = std::max(y1, by);
        any = true;
    }
    return any;
}

static void hideLayer(const std::vector<wlr_scene_buffer*>& nodes) {
    for (wlr_scene_buffer* n : nodes) wlr_scene_node_set_enabled(&n->node, false);
}

void Server::tickAnims() {
    double now = mo::now();
    // windows mapped since the last frame: their first buffer is in the scene now
    for (View* v : views) {
        if (!v->pendingOpen) continue;
        Snap snap;
        if (snapshot(this, v, snap)) {
            v->pendingOpen = false;
            Anim* a = start(this, Anim::Open, v, snap, 0.14);
            a->from = a->ref = v->frameBox();
        } else if (now - v->mappedAt > 0.3) {
            v->pendingOpen = false;
            reveal(v);
        }
    }
    for (auto it = anims.begin(); it != anims.end();) {
        Anim* a = *it++;
        auto progress = [a](double t) { return a->dur > 0 ? (float)mo::clamp01((float)((t - a->t0) / a->dur)) : 1.f; };
        float p = progress(now);
        pose(a, a->nodes, p, 1);
        if (a->soft) {   // cross-fade with the out-of-focus copy, keeping the total opacity
            wlr_scene_buffer* n = a->nodes[0];
            float op = n->opacity;
            float b = a->kind == Anim::Open ? 1 - mo::easeInOut(mo::clamp01(p / 0.9f)) : mo::easeInOut(mo::clamp01(p * 1.25f));
            setOpacity(n, op * (1 - b));
            setOpacity(a->soft, op * b / std::max(1e-3f, 1 - op * (1 - b)));
            wlr_scene_node_set_position(&a->soft->node, n->node.x, n->node.y);
            int dw = n->dst_width > 0 ? n->dst_width : a->snap.box.width;
            int dh = n->dst_height > 0 ? n->dst_height : a->snap.box.height;
            wlr_scene_buffer_set_dest_size(a->soft, dw, dh);
        }
        if (a->kind == Anim::Zoom && p >= 0.7f && !a->revealed) {
            reveal(a->v);
            a->revealed = true;
        }
        // motion blur: each ghost where the window was a moment ago, as strong as the window is fast
        double mx0, my0, mx1, my1;
        bool mainShown = layerBox(a->nodes, mx0, my0, mx1, my1);
        for (size_t g = 0; g < a->ghosts.size(); g++) {
            auto& layer = a->ghosts[g];
            float pg = progress(now + a->ghostDt[g] * mo::slow());   // (slowed down for a look: the same smear)
            if (!mainShown || p >= 1 || pg == p) {
                hideLayer(layer);
                continue;
            }
            for (wlr_scene_buffer* n : layer) wlr_scene_node_set_enabled(&n->node, true);   // (genie hides empty strips again)
            pose(a, layer, pg, 1);
            double gx0, gy0, gx1, gy1;
            if (!layerBox(layer, gx0, gy0, gx1, gy1)) continue;
            // how far its edges are from the window's: a few px is no motion worth smearing
            double d = std::max({std::fabs(gx0 - mx0), std::fabs(gy0 - my0), std::fabs(gx1 - mx1), std::fabs(gy1 - my1)});
            float w = a->ghostAlpha[g] * mo::clamp01((float)((d - 1.5) / 10.0));
            static bool dbg = getenv("SPHERE_ANIM_DEBUG") != nullptr;
            if (dbg && g == 0) fprintf(stderr, "[anim] p %.3f ghost at %.3f, %.1f px, alpha %.2f\n", p, pg, d, w);
            if (w < 0.01f) hideLayer(layer);
            else pose(a, layer, pg, w);
        }
        if (p >= 1) finish(this, a, a->kind != Anim::Genie || a->reverse);
    }
    if (!anims.empty()) scheduleAll(this);
    else
        for (View* v : views)
            if (v->pendingOpen) {
                scheduleAll(this);
                break;
            }
}

// ------------------------------------------------------------------------------- triggers

static bool enabled() { return !mo::reduceMotion(); }

void Server::animOpen(View* v) {
    if (!enabled()) return;
    endAnims(v, false);
    wlr_scene_node_set_enabled(&v->tree->node, false);
    v->pendingOpen = true;
    v->mappedAt = mo::now();
    scheduleAll(this);
}

void Server::animClose(View* v) {
    bool wasPending = v->pendingOpen;
    v->pendingOpen = false;
    endAnims(v, false);
    if (!enabled() || wasPending || v->minimized || !v->tree->node.enabled) return;
    Snap snap;
    if (!snapshot(this, v, snap)) {
        if (getenv("SPHERE_ANIM_DEBUG")) fprintf(stderr, "[anim] close: no snapshot\n");
        return;
    }
    Anim* a = start(this, Anim::Close, nullptr, snap, 0.12);
    a->from = a->ref = v->frameBox();
    // where the window was in the stack: closing windows stay under the ones above them
    if (v->tree->node.parent == lViews) {
        wlr_scene_node_reparent(&a->tree->node, lViews);
        wlr_scene_node_place_above(&a->tree->node, &v->tree->node);
    }
}

void Server::animZoom(View* v, const wlr_box& fromFrame, const wlr_box& toFrame) {
    if (!enabled() || !v->mapped || v->minimized || v->pendingOpen) return;
    endAnims(v, true);
    if (fromFrame.width == toFrame.width && fromFrame.height == toFrame.height && fromFrame.x == toFrame.x &&
        fromFrame.y == toFrame.y)
        return;
    Snap snap;
    if (!snapshot(this, v, snap)) return;
    Anim* a = start(this, Anim::Zoom, v, snap, 0.18);
    // callers have already moved the tree to the new place (the size follows when the client
    // redraws): the snapshot shows the old frame size at the new position
    a->ref = {v->x, v->y, fromFrame.width, fromFrame.height};
    a->from = fromFrame;
    a->to = toFrame;
    wlr_scene_node_set_enabled(&v->tree->node, false);
    placeScaled(a, a->nodes[0], a->ref, fromFrame.x, fromFrame.y, fromFrame.width, fromFrame.height);
}

void Server::animMinimize(View* v, bool on) {
    if (!enabled() || !v->mapped) return;
    endAnims(v, false);
    Snap snap;
    if (!snapshot(this, v, snap)) return;
    wlr_box icon = v->icon;
    if (icon.width <= 0) {
        // no Dock rect from the shell: the bottom centre of the window's screen
        Output* o = v->lastOutput ? v->lastOutput : primaryOutput();
        wlr_box full = o ? o->full : wlr_box{0, 0, 1280, 720};
        icon = {full.x + full.width / 2 - 24, full.y + full.height - 62, 48, 48};
    }
    int strips = std::clamp(snap.box.height / 5, 24, 120);
    Anim* a;
    if (icon.y + icon.height / 2 > snap.box.y + snap.box.height / 2) {
        a = start(this, Anim::Genie, v, snap, 0.36, strips);
        a->to = icon;
        a->reverse = !on;
        int bw = snap.bw, bh = snap.bh;
        auto cut = [&](const std::vector<wlr_scene_buffer*>& nodes) {
            for (int i = 0; i < strips; i++) {
                double y0 = bh * (double)i / strips, y1 = bh * (double)(i + 1) / strips;
                wlr_fbox src{0, y0, (double)bw, y1 - y0};
                wlr_scene_buffer_set_source_box(nodes[i], &src);
            }
        };
        cut(a->nodes);
        for (auto& layer : a->ghosts) cut(layer);
        genieFrame(a, a->nodes, on ? 0.f : 1.f, 1);
    } else {
        // the icon is above (a Dock at the top): a plain zoom into it
        a = start(this, Anim::Zoom, v, snap, 0.24);
        wlr_box f = v->frameBox();
        a->ref = f;
        a->from = on ? f : icon;
        a->to = on ? icon : f;
        if (on) a->revealed = true;   // nothing to show at the end
    }
    if (!on) wlr_scene_node_set_enabled(&v->tree->node, false);
}

} // namespace sc
