# Phase 2: sphere-compositor

Phase 1 split SphereOS into `sphere-shell` and separate apps that run on any Wayland compositor.
What a client can't do is the job of this compositor: manage every window (ours and other
Linux apps), and draw what needs to see *behind* surfaces — real backdrop blur and Liquid Glass,
window shadows/corners for non-SphereOS apps, open/minimise animations.

## Dependencies

```bash
sudo apt install libwlroots-0.19-dev libinput-dev libseat-dev
```

(wlroots 0.19.2 is the Ubuntu 26.04 candidate; it pulls libdrm, pixman, libdisplay-info, xwayland bits.)

## Shape

```
src/compositor/
  main.cpp          backend (DRM/libinput on a TTY, or a window on the current desktop, or headless),
                    renderer + allocator, output layout, seat, protocol globals, socket, spawns sphere-shell
  server.*          wl_display, event loop, xdg-shell / layer-shell handlers
  view.*            a toplevel: geometry, state (focused, maximised, minimised), animation progress
  output.*          per-output frame: renders the scene with libsphere's gfx::Renderer
  input.*           pointer focus, interactive move/resize, keyboard shortcuts, cursor (cursor-shape)
  effects.*         backdrop blur regions, Liquid Glass regions, window shadows, animations
```

Rendering: wlroots' GLES2 renderer gives us its EGL context (`wlr_gles2_renderer_get_egl`) and
lets us bind the output buffer's FBO (`wlr_gles2_renderer_get_buffer_fbo`). Each frame is drawn by
the existing `gfx::Renderer` (shared with the clients, so the squircle SDF, Gaussian blur and glass
shaders are the same code): wallpaper/background layer → windows back to front (client texture via
`wlr_gles2_texture_get_attribs`, masked by a squircle, shadow below; `captureBackdrop()` before any
surface that asked for blur) → top layer (menu bar, dock) → overlay. `wlr_scene` is not used
because it can't run custom shaders; damage tracking is done with `wlr_damage_ring`.

## Protocols

| Protocol | Why |
|---|---|
| xdg-shell, xdg-decoration | windows; SphereOS apps keep their own decorations, other apps get server-side Golden Gate frames |
| wlr-layer-shell | sphere-shell's wallpaper / menu bar / dock / popups, exclusive zones → work area |
| ext-background-effect-v1 | blur behind regions; sphere-shell and the apps already ask for it, so their glass becomes see-through |
| sphere-glass-v1 (ours) | Liquid Glass regions (radius, tint, lens strength, chroma) rendered with the real backdrop, for the dock and popovers |
| xdg-activation-v1 | focus hand-over when the dock launches/raises apps (already used by shell and apps) |
| wlr-foreign-toplevel-management | dock: all windows of all apps (not only SphereOS ones), minimised windows, activate/close |
| cursor-shape, viewporter, fractional-scale, presentation-time | standard client support |
| data-device, primary-selection | copy/paste, drag and drop |
| ext-session-lock, ext-idle-notify | lock screen, idle |
| xwayland | X11 apps (later) |

## Window management (macOS behaviour)

- Click to focus and raise; focus follows new windows only with a valid activation token.
- Drag by title bar (`xdg_toplevel.move`), resize from edges/corners; snap to the work area.
- Zoom (green button) fills the work area between menu bar and dock; full screen hides both.
- Minimise: scale/genie animation into the dock slot reported by the shell; restore from the dock.
- Shortcuts: Cmd+Tab app switcher, Cmd+` window cycling, Cmd+Space search, Cmd+Q forwarded to the app.
- Window open/close: 0.25 s scale + fade (what the old in-process window manager did).

## Running it

- **Nested** in the current desktop: wlroots' Wayland backend opens a window (like `run-nested.sh`).
- **Headless**: `WLR_BACKENDS=headless` + screencopy for screenshots (replaces Weston in tests).
- **Real session**: `/usr/share/wayland-sessions/sphereos.desktop` → `sphere-session` (sets
  `XDG_CURRENT_DESKTOP=SphereOS`, starts the compositor, which starts `sphere-shell`), selectable in GDM.

## Milestones

1. tinywl-level compositor on `gfx::Renderer`: outputs, xdg-shell, layer-shell, seat, move/resize, nested + headless.
2. Shell integration: exclusive zones, work area, activation, foreign-toplevel → dock shows every app.
3. Effects: squircle corners + shadows for all windows, ext-background-effect blur, sphere-glass-v1.
4. Animations, app switcher, session files, lock screen.
