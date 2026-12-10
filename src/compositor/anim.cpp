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
//             With GLES2 the window is drawn as a mesh (a row of vertices every ~2 px of its
//             height, rows joined by triangles) into a buffer of its own each frame, so its
//             edges bend smoothly instead of stepping strip by strip; ghosts go in the same buffer.
// Motion blur: behind the snapshot, kGhosts copies of it posed a few ms earlier and later (sharing
// its buffer), faint where the window moves fast and gone where it hardly moves: a smear along the
// path like a camera shutter's. SPHERE_MOTION_BLUR=0 turns it off.
#include "server.h"
#include "../sphere/motion.h"
#include <cairo.h>
#include <cctype>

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
    // genie as a mesh (GLES2): the snapshot as a texture, drawn into chain's buffers over `area`
    bool mesh = false;
    wlr_texture* tex = nullptr;
    wlr_swapchain* chain = nullptr;
    wlr_box area{};              // layout box the buffers cover
    int areaW = 0, areaH = 0;    // their pixels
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

// part of `src` (buffer pixels) drawn into a new dw x dh buffer, bilinear
static wlr_buffer* scaledCopy(Server* s, wlr_buffer* src, const wlr_fbox& box, int dw, int dh) {
    const wlr_drm_format* fmt = argbFormat(s);
    wlr_buffer* dst = fmt ? wlr_allocator_create_buffer(s->allocator, dw, dh, fmt) : nullptr;
    wlr_texture* tex = dst ? wlr_texture_from_buffer(s->renderer, src) : nullptr;
    wlr_render_pass* pass = tex ? wlr_renderer_begin_buffer_pass(s->renderer, dst, nullptr) : nullptr;
    if (!pass) {
        if (tex) wlr_texture_destroy(tex);
        if (dst) wlr_buffer_drop(dst);
        return nullptr;
    }
    wlr_render_rect_options clear{};
    clear.box = {0, 0, dw, dh};
    clear.color = {0, 0, 0, 0};
    clear.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
    wlr_render_pass_add_rect(pass, &clear);
    wlr_render_texture_options to{};
    to.texture = tex;
    to.src_box = box;
    to.dst_box = {0, 0, dw, dh};
    to.filter_mode = WLR_SCALE_FILTER_BILINEAR;
    to.blend_mode = WLR_RENDER_BLEND_MODE_NONE;
    wlr_render_pass_add_texture(pass, &to);
    wlr_render_pass_submit(pass);
    wlr_texture_destroy(tex);
    return dst;
}

// The window's frame (titlebar and content, no shadow), at most maxSide pixels a side (0: as it is).
wlr_buffer* Server::framePicture(View* v, int maxSide, int* bwOut, int* bhOut) {
    if (!v->mapped) return nullptr;
    Snap snap;
    if (!snapshot(this, v, snap)) return nullptr;
    wlr_box f = v->frameBox();
    double kx = (double)snap.bw / snap.box.width, ky = (double)snap.bh / snap.box.height;
    double x0 = std::max(0.0, (f.x - snap.box.x) * kx), y0 = std::max(0.0, (f.y - snap.box.y) * ky);
    double x1 = std::min((double)snap.bw, (f.x + f.width - snap.box.x) * kx);
    double y1 = std::min((double)snap.bh, (f.y + f.height - snap.box.y) * ky);
    wlr_fbox box{x0, y0, x1 - x0, y1 - y0};
    if (box.width < 2 || box.height < 2) {
        wlr_buffer_drop(snap.buf);
        return nullptr;
    }
    double k = maxSide > 0 ? std::min(1.0, maxSide / std::max(box.width, box.height)) : 1.0;
    int dw = std::max(1, (int)std::lround(box.width * k)), dh = std::max(1, (int)std::lround(box.height * k));
    // halve first (each a 2x2 average) so the last step doesn't skip pixels
    wlr_buffer* cur = snap.buf;
    while (cur && (box.width > dw * 2 || box.height > dh * 2)) {
        int hw = std::max(dw, (int)std::ceil(box.width / 2)), hh = std::max(dh, (int)std::ceil(box.height / 2));
        wlr_buffer* next = scaledCopy(this, cur, box, hw, hh);
        if (cur != snap.buf) wlr_buffer_drop(cur);
        cur = next;
        box = {0, 0, (double)hw, (double)hh};
    }
    wlr_buffer* out = cur ? scaledCopy(this, cur, box, dw, dh) : nullptr;
    if (cur && cur != snap.buf) wlr_buffer_drop(cur);
    wlr_buffer_drop(snap.buf);
    dropTempTextures(this);
    if (out) {
        if (bwOut) *bwOut = dw;
        if (bhOut) *bhOut = dh;
    }
    return out;
}

// The window as the Dock shows it while it is minimised (macOS: a tile by the Trash): the frame
// (titlebar and content, no shadow) at most 256 px a side, as a PNG the shell picks up by app id
// and order. Written before the minimised state goes out, so it is there when the shell hears of it.
void Server::saveMinimizedPicture(View* v) {
    if (minimizedDir.empty() || !v->mapped || !v->tree->node.enabled) return;
    int dw = 0, dh = 0;
    wlr_buffer* out = framePicture(v, 256, &dw, &dh);
    if (!out) return;
    std::vector<uint32_t> px((size_t)dw * dh);
    wlr_texture* tex = wlr_texture_from_buffer(renderer, out);
    bool ok = false;
    if (tex) {
        wlr_texture_read_pixels_options ro{};
        ro.data = px.data();
        ro.format = DRM_FORMAT_ARGB8888;
        ro.stride = (uint32_t)dw * 4;
        ok = wlr_texture_read_pixels(tex, &ro);
        wlr_texture_destroy(tex);
    }
    wlr_buffer_drop(out);
    dropTempTextures(this);
    if (!ok) return;
    static unsigned seq = 0;
    std::string app = v->appId();
    for (char& c : app)
        if (!isalnum((unsigned char)c) && c != '.' && c != '-' && c != '_') c = '_';
    char name[32];
    snprintf(name, sizeof name, "%06u-", ++seq);
    std::string path = minimizedDir + "/" + name + app + ".png", tmp = path + ".tmp";
    // DRM ARGB8888 and cairo's ARGB32 are the same premultiplied, native-endian words
    cairo_surface_t* cs = cairo_image_surface_create_for_data((unsigned char*)px.data(), CAIRO_FORMAT_ARGB32, dw, dh, dw * 4);
    if (cairo_surface_write_to_png(cs, tmp.c_str()) == CAIRO_STATUS_SUCCESS) rename(tmp.c_str(), path.c_str());
    else unlink(tmp.c_str());
    cairo_surface_destroy(cs);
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
    return on && !gLiteGraphics;   // lite graphics: one layer per window, no ghosts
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

static Anim* start(Server* s, Anim::Kind kind, View* v, Snap snap, double dur, int strips = 1, bool mesh = false) {
    auto* a = new Anim;
    a->kind = kind;
    a->v = v;
    a->snap = snap;
    a->t0 = mo::now();
    a->dur = dur * mo::slow();
    a->tree = wlr_scene_tree_create(s->lAnim);
    // scene order = creation order: the oldest ghost at the bottom, the snapshot itself on top
    a->mesh = mesh;
    if (mesh) {   // ghosts are drawn into the mesh's buffer
        a->ghostDt = kGenieDt;
        a->ghostAlpha = kGenieAlpha;
    } else if (motionBlur()) {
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
    if (a->tex) wlr_texture_destroy(a->tex);
    if (a->chain) wlr_swapchain_destroy(a->chain);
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

// The genie at progress p: snapshot row v (0 top .. 1 bottom) is at layout y = row(v), and a
// layout row y spans xl .. xr (the funnel narrows towards the icon as it gets lower).
struct GenieShape {
    wlr_box W, I;
    float A, B, span, fade;
    static constexpr float stagger = 0.35f;
    GenieShape(const Anim* a, float p) : W(a->snap.box), I(a->to) {
        A = mo::easeInOut(mo::clamp01(p / 0.4f));         // the funnel forms
        B = mo::clamp01((p - 0.22f) / 0.78f);              // the window pours through it
        span = std::max(1.f, (float)(I.y - W.y));
        fade = 1 - mo::clamp01((p - 0.88f) / 0.12f);
    }
    float row(float v) const {
        float q = mo::clamp01((B - (1 - v) * stagger) / (1 - stagger));
        q = mo::easeInOut(q);
        return mo::lerp(W.y + v * W.height, I.y + v * I.height, q);
    }
    void xs(float y, float& xl, float& xr) const {
        float t = mo::clamp01((y - W.y) / span);
        float bend = A * t * t * (3 - 2 * t);
        xl = mo::lerp((float)W.x, (float)I.x, bend);
        xr = mo::lerp((float)(W.x + W.width), (float)(I.x + I.width), bend);
    }
};

static void genieFrame(Anim* a, const std::vector<wlr_scene_buffer*>& nodes, float p, float alpha) {
    GenieShape g(a, p);
    int n = (int)nodes.size();
    float fade = g.fade;
    float prevY = g.row(0);
    for (int i = 0; i < n; i++) {
        float v1 = (i + 1) / (float)n;
        float ya = prevY, yb = g.row(v1);
        prevY = yb;
        float xl, xr;
        g.xs((ya + yb) / 2, xl, xr);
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

// ---------------------------------------------------------------- genie as a mesh (GLES2)

struct MeshGL {
    EGLDisplay dpy = EGL_NO_DISPLAY;
    EGLContext ctx = EGL_NO_CONTEXT;
    GLuint prog[2] = {0, 0};   // sampler2D / samplerExternalOES
    EGLDisplay prevDpy = EGL_NO_DISPLAY;
    EGLContext prevCtx = EGL_NO_CONTEXT;
    EGLSurface prevRead = EGL_NO_SURFACE, prevDraw = EGL_NO_SURFACE;
    void begin() {
        prevDpy = eglGetCurrentDisplay();
        prevCtx = eglGetCurrentContext();
        prevRead = eglGetCurrentSurface(EGL_READ);
        prevDraw = eglGetCurrentSurface(EGL_DRAW);
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx);
    }
    void end() {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glUseProgram(0);
        glDisableVertexAttribArray(0);
        glDisableVertexAttribArray(1);
        glDisableVertexAttribArray(2);
        glDisable(GL_BLEND);
        glFlush();
        if (prevCtx != EGL_NO_CONTEXT) eglMakeCurrent(prevDpy, prevDraw, prevRead, prevCtx);
        else eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
};

static const char* kMeshVs = R"(
attribute vec2 aPos;
attribute vec2 aUv;
attribute vec2 aEdge;
uniform vec2 uSize;
varying vec2 vUv;
varying vec2 vEdge;
void main() { vUv = aUv; vEdge = aEdge; gl_Position = vec4(aPos / uSize * 2.0 - 1.0, 0.0, 1.0); }
)";
static const char* kMeshFs = R"(
uniform SAMPLER uTex;
uniform float uAlpha;
varying vec2 vUv;
varying vec2 vEdge;   // px (across the edge) inside the left / right side: anti-aliased sides
void main() {
    float c = clamp(vEdge.x + 0.5, 0.0, 1.0) * clamp(vEdge.y + 0.5, 0.0, 1.0);
    gl_FragColor = texture2D(uTex, vUv) * (uAlpha * c);
}
)";

static GLuint meshProgram(bool external) {
    std::string head = external ? "#extension GL_OES_EGL_image_external : require\nprecision highp float;\n#define SAMPLER samplerExternalOES\n"
                                : "precision highp float;\n#define SAMPLER sampler2D\n";
    auto compile = [](GLenum type, const std::string& src) -> GLuint {
        GLuint sh = glCreateShader(type);
        const char* p = src.c_str();
        glShaderSource(sh, 1, &p, nullptr);
        glCompileShader(sh);
        GLint ok = 0;
        glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[1024];
            glGetShaderInfoLog(sh, sizeof log, nullptr, log);
            fprintf(stderr, "[compositor] genie shader: %s\n", log);
            glDeleteShader(sh);
            return 0;
        }
        return sh;
    };
    GLuint v = compile(GL_VERTEX_SHADER, std::string("precision highp float;\n") + kMeshVs);
    GLuint f = compile(GL_FRAGMENT_SHADER, head + kMeshFs);
    if (!v || !f) return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "aPos");
    glBindAttribLocation(p, 1, "aUv");
    glBindAttribLocation(p, 2, "aEdge");
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

// null without GLES2 (the strips are used then); SPHERE_GENIE_MESH=0 turns the mesh off
static MeshGL* meshGL(Server* s) {
    static MeshGL* g = nullptr;
    static bool tried = false;
    if (tried) return g;
    tried = true;
    const char* e = getenv("SPHERE_GENIE_MESH");
    if ((e && *e == '0') || !wlr_renderer_is_gles2(s->renderer)) return nullptr;
    auto* m = new MeshGL;
    wlr_egl* egl = wlr_gles2_renderer_get_egl(s->renderer);
    m->dpy = wlr_egl_get_display(egl);
    m->ctx = wlr_egl_get_context(egl);
    m->begin();
    m->prog[0] = meshProgram(false);
    if (wlr_gles2_renderer_check_ext(s->renderer, "GL_OES_EGL_image_external")) m->prog[1] = meshProgram(true);
    m->end();
    if (!m->prog[0]) {
        delete m;
        return nullptr;
    }
    g = m;
    return g;
}

// the mesh at progress p: a triangle strip, two vertices (left, right side) per snapshot row,
// positions in the buffer's pixels, each side pushed out a pixel (across the side) for its
// anti-aliasing ramp; edge = px inside the left / right side; box = its layout bounds
struct Mesh { std::vector<GLfloat> pos, uv, edge; };
static void genieMesh(const Anim* a, float p, Mesh& m, float& fade, double box[4]) {
    GenieShape g(a, p);
    fade = g.fade;
    int rows = std::clamp(a->snap.box.height / 2, 32, 600);
    double kx = (double)a->areaW / a->area.width, ky = (double)a->areaH / a->area.height;
    std::vector<double> Y(rows + 1), L(rows + 1), R(rows + 1);
    box[0] = box[1] = 1e9;
    box[2] = box[3] = -1e9;
    for (int i = 0; i <= rows; i++) {
        float y = g.row(i / (float)rows), xl, xr;
        g.xs(y, xl, xr);
        Y[i] = (y - a->area.y) * ky;
        L[i] = (xl - a->area.x) * kx;
        R[i] = (xr - a->area.x) * kx;
        box[0] = std::min(box[0], (double)xl);
        box[2] = std::max(box[2], (double)xr);
        box[1] = std::min(box[1], (double)y);
        box[3] = std::max(box[3], (double)y);
    }
    m.pos.clear();
    m.uv.clear();
    m.edge.clear();
    for (int i = 0; i <= rows; i++) {
        int i0 = std::max(0, i - 1), i1 = std::min(rows, i + 1);
        double dy = Y[i1] - Y[i0];
        // a side's slope: 1 px across it is 1/k px along the row
        auto across = [&](const std::vector<double>& X) {
            double s = std::fabs(dy) > 1e-3 ? (X[i1] - X[i0]) / dy : 0;
            return 1 / std::sqrt(1 + s * s);
        };
        double kl = across(L), kr = across(R);
        double w = std::max(1e-3, R[i] - L[i]);
        double xl = L[i] - 1 / kl, xr = R[i] + 1 / kr;
        float v = i / (float)rows;
        m.pos.insert(m.pos.end(), {(GLfloat)xl, (GLfloat)Y[i], (GLfloat)xr, (GLfloat)Y[i]});
        m.uv.insert(m.uv.end(), {(GLfloat)((xl - L[i]) / w), v, (GLfloat)((xr - L[i]) / w), v});
        m.edge.insert(m.edge.end(), {-1.f, (GLfloat)((R[i] - xl) * kr), (GLfloat)((xr - L[i]) * kl), -1.f});
    }
}

// one frame of the genie: the ghosts (where it was / will be a moment from now) then the window
static void drawGenieMesh(Server* s, Anim* a, float p, const std::function<float(double)>& progress, double now) {
    MeshGL* g = meshGL(s);
    wlr_buffer* out = g && a->chain ? wlr_swapchain_acquire(a->chain) : nullptr;
    if (!out) return;
    auto shapeAt = [a](float lin) { return a->reverse ? 1 - mo::easeInOut(lin) : mo::easeInOut(lin); };
    struct Layer { Mesh m; float alpha; };
    std::vector<Layer> layers;
    Layer main;
    double mb[4];
    float fade;
    genieMesh(a, shapeAt(p), main.m, fade, mb);
    main.alpha = fade;
    if (motionBlur() && p < 1)
        for (int k = 0; k < kGenieGhosts; k++) {
            float pg = progress(now + a->ghostDt[k] * mo::slow());
            if (pg == p) continue;
            Layer l;
            double gb[4];
            float gf;
            genieMesh(a, shapeAt(pg), l.m, gf, gb);
            double d = std::max({std::fabs(gb[0] - mb[0]), std::fabs(gb[1] - mb[1]), std::fabs(gb[2] - mb[2]), std::fabs(gb[3] - mb[3])});
            l.alpha = gf * a->ghostAlpha[k] * mo::clamp01((float)((d - 1.5) / 10.0));
            if (l.alpha >= 0.01f) layers.push_back(std::move(l));
        }
    layers.push_back(std::move(main));

    wlr_gles2_texture_attribs ta{};
    wlr_gles2_texture_get_attribs(a->tex, &ta);
    GLuint prog = ta.target == GL_TEXTURE_EXTERNAL_OES ? g->prog[1] : g->prog[0];
    g->begin();
    GLuint fbo = wlr_gles2_renderer_get_buffer_fbo(s->renderer, out);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, a->areaW, a->areaH);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    if (prog) {
        glUseProgram(prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(ta.target, ta.tex);
        glTexParameteri(ta.target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(ta.target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(ta.target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(ta.target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glUniform1i(glGetUniformLocation(prog, "uTex"), 0);
        glUniform2f(glGetUniformLocation(prog, "uSize"), (float)a->areaW, (float)a->areaH);
        GLint uAlpha = glGetUniformLocation(prog, "uAlpha");
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   // premultiplied
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glEnableVertexAttribArray(2);
        for (const Layer& l : layers) {
            glUniform1f(uAlpha, l.alpha);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, l.m.pos.data());
            glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, l.m.uv.data());
            glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 0, l.m.edge.data());
            glDrawArrays(GL_TRIANGLE_STRIP, 0, (GLsizei)(l.m.pos.size() / 2));
        }
        glBindTexture(ta.target, 0);
    }
    g->end();
    wlr_scene_buffer* n = a->nodes[0];
    wlr_scene_buffer_set_buffer(n, out);
    wlr_buffer_unlock(out);
    wlr_scene_buffer_set_dest_size(n, a->area.width, a->area.height);
    wlr_scene_node_set_position(&n->node, a->area.x, a->area.y);
    wlr_scene_node_set_enabled(&n->node, true);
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
        if (a->mesh) {
            drawGenieMesh(this, a, p, progress, now);
            if (p >= 1) finish(this, a, a->reverse);
            continue;
        }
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
    if (icon.y + icon.height / 2 > snap.box.y + snap.box.height / 2 && meshGL(this)) {
        // the mesh: one node showing a buffer redrawn every frame over the window and the icon
        wlr_box area = snap.box;
        int x1 = std::max(area.x + area.width, icon.x + icon.width), y1 = std::max(area.y + area.height, icon.y + icon.height);
        area.x = std::min(area.x, icon.x) - 2;
        area.y = std::min(area.y, icon.y) - 2;
        area.width = x1 + 2 - area.x;
        area.height = y1 + 2 - area.y;
        float sc = viewScale(this, v);
        int aw = std::min(8192, (int)std::ceil(area.width * sc)), ah = std::min(8192, (int)std::ceil(area.height * sc));
        const wlr_drm_format* fmt = argbFormat(this);
        wlr_swapchain* chain = fmt ? wlr_swapchain_create(allocator, aw, ah, fmt) : nullptr;
        wlr_texture* tex = chain ? wlr_texture_from_buffer(renderer, snap.buf) : nullptr;
        if (!tex) {
            if (chain) wlr_swapchain_destroy(chain);
            wlr_buffer_drop(snap.buf);
            return;
        }
        a = start(this, Anim::Genie, v, snap, 0.36, 1, true);
        a->to = icon;
        a->reverse = !on;
        a->chain = chain;
        a->tex = tex;
        a->area = area;
        a->areaW = aw;
        a->areaH = ah;
        drawGenieMesh(this, a, 0, [](double) { return 0.f; }, mo::now());
    } else if (icon.y + icon.height / 2 > snap.box.y + snap.box.height / 2) {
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
