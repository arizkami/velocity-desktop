// sphere-compositor: screens, layer-shell arrangement (work area), wlr-output-management, gamma.
#include "server.h"

namespace sc {

Output::Output(Server* srv, wlr_output* o) : s(srv), out(o) {
    o->data = this;
    wlr_output_init_render(o, s->allocator, s->renderer);
    wlr_output_state st;
    wlr_output_state_init(&st);
    wlr_output_state_set_enabled(&st, true);
    if (wlr_output_mode* m = wlr_output_preferred_mode(o)) wlr_output_state_set_mode(&st, m);
    // headless tests: SPHERE_HEADLESS_SIZE=1440x900 (outputs without modes take any size)
    if (const char* hs = getenv("SPHERE_HEADLESS_SIZE"); hs && wl_list_empty(&o->modes)) {
        int w = 0, h = 0;
        if (sscanf(hs, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) wlr_output_state_set_custom_mode(&st, w, h, 0);
    }
    if (const char* sc = getenv("SPHERE_SCALE")) wlr_output_state_set_scale(&st, (float)atof(sc));
    wlr_output_commit_state(o, &st);
    wlr_output_state_finish(&st);

    frame.on(&o->events.frame, [this](void*) {
        s->tickAnims();
        s->tickOverview();
        s->updateBlur();
        wlr_scene_output_commit(so, nullptr);
        timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        wlr_scene_output_send_frame_done(so, &now);
    });
    requestState.on(&o->events.request_state, [this](void* d) {
        auto* ev = static_cast<wlr_output_event_request_state*>(d);
        wlr_output_commit_state(out, ev->state);
        s->arrangeAll();
    });
    destroy.on(&o->events.destroy, [this](void*) { delete this; });

    wlr_output_layout_output* lo = wlr_output_layout_add_auto(s->layout, o);
    so = wlr_scene_output_create(s->scene, o);
    wlr_scene_output_layout_add_output(s->sceneLayout, lo, so);
    s->outputs.push_back(this);
    fprintf(stderr, "[compositor] output %s %dx%d @%.2f\n", o->name, o->width, o->height, o->scale);
}

Output::~Output() {
    s->outputs.remove(this);
    for (LayerSurf* l : s->layers)
        if (l->ls->output == out) l->ls->output = nullptr;
    for (View* v : s->views)
        if (v->lastOutput == this) v->lastOutput = nullptr;
    s->arrangeAll();
}

Output* Server::outputAt(double lx, double ly) {
    wlr_output* o = wlr_output_layout_output_at(layout, lx, ly);
    if (o) return static_cast<Output*>(o->data);
    return primaryOutput();
}

Output* Server::primaryOutput() {
    if (wlr_output* o = wlr_output_layout_output_at(layout, cursor->x, cursor->y)) return static_cast<Output*>(o->data);
    return outputs.empty() ? nullptr : outputs.front();
}

float Server::maxScale() {
    float m = 1;
    for (Output* o : outputs)
        if (o->out->enabled) m = std::max(m, o->out->scale);
    return m;
}

void Server::arrangeLayers(Output* o) {
    wlr_box full{};
    wlr_output_layout_get_box(layout, o->out, &full);
    o->full = full;
    wlr_box usable = full;
    // exclusive zones first (top to bottom), then everything else in what is left
    const zwlr_layer_shell_v1_layer order[] = {ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, ZWLR_LAYER_SHELL_V1_LAYER_TOP,
                                               ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND};
    for (int pass = 0; pass < 2; pass++)
        for (auto layer : order)
            for (LayerSurf* l : layers) {
                if (l->ls->output != o->out || l->ls->current.layer != layer || !l->ls->initialized) continue;
                bool excl = l->ls->current.exclusive_zone > 0;
                if ((pass == 0) != excl) continue;
                wlr_scene_layer_surface_v1_configure(l->scene, &full, &usable);
                int lx, ly;
                wlr_scene_node_coords(&l->scene->tree->node, &lx, &ly);
                wlr_scene_node_set_position(&l->popups->node, lx, ly);
            }
    bool changed = usable.x != o->usable.x || usable.y != o->usable.y || usable.width != o->usable.width ||
                   usable.height != o->usable.height;
    o->usable = usable;
    if (changed)
        for (View* v : views) {
            if (v->lastOutput != o) continue;
            if (v->maximized) v->setMaximized(true);
            if (v->fullscreen) v->setFullscreen(true);
        }
}

void Server::arrangeAll() {
    for (Output* o : outputs) arrangeLayers(o);
    updateOutputConfig();
}

void Server::updateOutputConfig() {
    wlr_output_configuration_v1* cfg = wlr_output_configuration_v1_create();
    for (Output* o : outputs) {
        wlr_output_configuration_head_v1* h = wlr_output_configuration_head_v1_create(cfg, o->out);
        wlr_box b{};
        wlr_output_layout_get_box(layout, o->out, &b);
        h->state.enabled = o->out->enabled;
        h->state.x = b.x;
        h->state.y = b.y;
    }
    wlr_output_manager_v1_set_configuration(outputMgr, cfg);
}

static bool applyConfig(Server* s, wlr_output_configuration_v1* cfg, bool test) {
    bool ok = true;
    wlr_output_configuration_head_v1* h;
    wl_list_for_each(h, &cfg->heads, link) {
        wlr_output_state st;
        wlr_output_state_init(&st);
        wlr_output_head_v1_state_apply(&h->state, &st);
        if (test) ok &= wlr_output_test_state(h->state.output, &st);
        else ok &= wlr_output_commit_state(h->state.output, &st);
        wlr_output_state_finish(&st);
    }
    if (!test && ok) {
        wl_list_for_each(h, &cfg->heads, link) {
            if (h->state.enabled) wlr_output_layout_add(s->layout, h->state.output, h->state.x, h->state.y);
            else wlr_output_layout_remove(s->layout, h->state.output);
        }
    }
    return ok;
}

void Server::setupOutputs() {
    newOutput.on(&backend->events.new_output, [this](void* d) { new Output(this, static_cast<wlr_output*>(d)); });
    layoutChange.on(&layout->events.change, [this](void*) { arrangeAll(); });

    outputMgr = wlr_output_manager_v1_create(dpy);
    outApply.on(&outputMgr->events.apply, [this](void* d) {
        auto* cfg = static_cast<wlr_output_configuration_v1*>(d);
        if (applyConfig(this, cfg, false)) wlr_output_configuration_v1_send_succeeded(cfg);
        else wlr_output_configuration_v1_send_failed(cfg);
        wlr_output_configuration_v1_destroy(cfg);
        arrangeAll();
        for (View* v : views) v->deco.update();   // the frame's pixels follow the scale
    });
    outTest.on(&outputMgr->events.test, [this](void* d) {
        auto* cfg = static_cast<wlr_output_configuration_v1*>(d);
        if (applyConfig(this, cfg, true)) wlr_output_configuration_v1_send_succeeded(cfg);
        else wlr_output_configuration_v1_send_failed(cfg);
        wlr_output_configuration_v1_destroy(cfg);
    });

    gamma = wlr_gamma_control_manager_v1_create(dpy);
    setGamma.on(&gamma->events.set_gamma, [](void* d) {
        auto* ev = static_cast<wlr_gamma_control_manager_v1_set_gamma_event*>(d);
        wlr_output_state st;
        wlr_output_state_init(&st);
        if (wlr_gamma_control_v1_apply(ev->control, &st)) {
            if (!wlr_output_test_state(ev->output, &st)) wlr_gamma_control_v1_send_failed_and_destroy(ev->control);
            else wlr_output_commit_state(ev->output, &st);
        }
        wlr_output_state_finish(&st);
    });
}

} // namespace sc
