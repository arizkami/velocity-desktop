// sphere-compositor: backend, renderer, globals, startup command.
//   sphere-compositor [-s "startup command"] [--keys FILE] [-v]
// Backends follow wlroots: a TTY (DRM + libinput), a window on the current desktop (nested), or
// WLR_BACKENDS=headless (tests: tools/headless/comp-shot.sh).
#include "server.h"
#include <filesystem>
#include <csignal>
#include <sys/wait.h>

namespace sc {

void Server::spawn(const std::string& cmd) {
    pid_t pid = fork();
    if (pid == 0) {
        // the grandchild runs the command, so nothing is left for us to reap
        if (fork() == 0) {
            setsid();
            sigset_t set;
            sigemptyset(&set);
            sigprocmask(SIG_SETMASK, &set, nullptr);
            execl("/bin/sh", "/bin/sh", "-c", cmd.c_str(), (char*)nullptr);
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, nullptr, 0);
}

} // namespace sc

using namespace sc;

int main(int argc, char** argv) {
    std::string startup, keys;
    bool verbose = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if ((a == "-s" || a == "--startup") && i + 1 < argc) startup = argv[++i];
        else if (a == "--keys" && i + 1 < argc) keys = argv[++i];
        else if (a == "-v" || a == "--verbose") verbose = true;
        else {
            fprintf(stderr, "usage: sphere-compositor [-s \"startup command\"] [--keys FILE] [-v]\n");
            return a == "-h" || a == "--help" ? 0 : 2;
        }
    }
    wlr_log_init(verbose ? WLR_DEBUG : WLR_ERROR, nullptr);

    auto* s = new Server();
    const char* gt = getenv("GTK_THEME");
    s->dark = !(gt && !strstr(gt, ":dark")) && !getenv("SPHERE_LIGHT");
    if (const char* m = getenv("SPHERE_APPEARANCE")) s->dark = strcmp(m, "light") != 0;

    s->dpy = wl_display_create();
    s->loop = wl_display_get_event_loop(s->dpy);
    s->backend = wlr_backend_autocreate(s->loop, &s->session);
    if (!s->backend) {
        fprintf(stderr, "[compositor] no backend (run it on a TTY, inside a Wayland/X11 desktop, or WLR_BACKENDS=headless)\n");
        return 1;
    }
    // lite graphics asked for: wlroots' GLES2 renderer on EGL, which every GPU with a driver has
    // (not Vulkan, which some can't run well, nor pixman on the CPU unless EGL is missing)
    if (const char* g = getenv("SPHERE_GRAPHICS"); g && !strcmp(g, "lite") && !getenv("WLR_RENDERER")) {
        setenv("WLR_RENDERER", "gles2", 1);
        s->renderer = wlr_renderer_autocreate(s->backend);
        unsetenv("WLR_RENDERER");
        if (!s->renderer) fprintf(stderr, "[compositor] no EGL renderer, trying the others\n");
    }
    if (!s->renderer) s->renderer = wlr_renderer_autocreate(s->backend);
    if (!s->renderer) { fprintf(stderr, "[compositor] no renderer\n"); return 1; }
    wlr_renderer_init_wl_display(s->renderer, s->dpy);
    s->allocator = wlr_allocator_autocreate(s->backend, s->renderer);
    if (!s->allocator) { fprintf(stderr, "[compositor] no allocator\n"); return 1; }

    s->compositor = wlr_compositor_create(s->dpy, 6, s->renderer);
    wlr_subcompositor_create(s->dpy);
    wlr_data_device_manager_create(s->dpy);
    wlr_primary_selection_v1_device_manager_create(s->dpy);
    wlr_data_control_manager_v1_create(s->dpy);
    wlr_viewporter_create(s->dpy);
    wlr_fractional_scale_manager_v1_create(s->dpy, 1);
    wlr_single_pixel_buffer_manager_v1_create(s->dpy);
    wlr_presentation_create(s->dpy, s->backend, 2);
    wlr_screencopy_manager_v1_create(s->dpy);
    wlr_export_dmabuf_manager_v1_create(s->dpy);

    s->scene = wlr_scene_create();
    s->layout = wlr_output_layout_create(s->dpy);
    s->sceneLayout = wlr_scene_attach_output_layout(s->scene, s->layout);
    wlr_xdg_output_manager_v1_create(s->dpy, s->layout);
    for (auto** t : {&s->lBackground, &s->lBottom, &s->lViews, &s->lAnim, &s->lOverview, &s->lTop, &s->lFull, &s->lOverlay, &s->lPopups,
                     &s->lUnmanaged, &s->lDrag})
        *t = wlr_scene_tree_create(&s->scene->tree);

    s->setupOutputs();
    s->setupShell();
    s->setupInput();
    s->chooseGraphics();   // full, or lite (no blur) for GPUs that can't keep up
    s->setupBlur();
    s->loadBindings(keys);
    s->loadRules();

    const char* sock = wl_display_add_socket_auto(s->dpy);
    if (!sock) { fprintf(stderr, "[compositor] no socket\n"); return 1; }
    if (!wlr_backend_start(s->backend)) { fprintf(stderr, "[compositor] backend did not start\n"); return 1; }
    setenv("WAYLAND_DISPLAY", sock, 1);
    unsetenv("WAYLAND_SOCKET");
    s->setupControl(sock);
    if (s->xwayland) setenv("DISPLAY", s->xwayland->display_name, 1);
    setenv("XDG_SESSION_TYPE", "wayland", 1);
    setenv("SPHERE_COMPOSITOR_PID", std::to_string(getpid()).c_str(), 1);   // sphereos-shell-loop ends the session with it
    fprintf(stderr, "[compositor] WAYLAND_DISPLAY=%s DISPLAY=%s\n", sock, s->xwayland ? s->xwayland->display_name : "");

    auto quit = [](int, void* d) {
        wl_display_terminate(static_cast<wl_display*>(d));
        return 0;
    };
    wl_event_loop_add_signal(s->loop, SIGTERM, quit, s->dpy);
    wl_event_loop_add_signal(s->loop, SIGINT, quit, s->dpy);
    signal(SIGPIPE, SIG_IGN);

    // a pointer from the start, in the middle of the main display
    if (Output* o = s->mainOutput()) {
        wlr_box b{};
        wlr_output_layout_get_box(s->layout, o->out, &b);
        wlr_cursor_warp(s->cursor, nullptr, b.x + b.width / 2.0, b.y + b.height / 2.0);
    }
    s->setCursor("default");

    if (!startup.empty()) s->spawn(startup);
    wl_display_run(s->dpy);
    if (!s->ctlPath.empty()) unlink(s->ctlPath.c_str());
    if (!s->minimizedDir.empty()) {   // the minimised windows' pictures go with the session
        std::error_code ec;
        std::filesystem::remove_all(s->minimizedDir, ec);
    }
    if (!s->layoutFile.empty()) unlink(s->layoutFile.c_str());
    if (!s->appmenuFile.empty()) unlink(s->appmenuFile.c_str());

    fprintf(stderr, "[compositor] exiting\n");
    wl_display_destroy_clients(s->dpy);
    if (s->xwayland) wlr_xwayland_destroy(s->xwayland);
    wl_display_destroy(s->dpy);
    return 0;
}
