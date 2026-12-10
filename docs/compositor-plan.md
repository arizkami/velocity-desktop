# Phase 2: sphere-compositor

Phase 1 split SphereOS into `sphere-shell` and separate apps that run on any Wayland compositor.
What a client can't do is the job of this compositor: manage every window (ours and other
Linux apps), and draw what needs to see *behind* surfaces — real backdrop blur and Liquid Glass,
window shadows/corners for non-SphereOS apps, open/minimise animations.

## Status (December 2026)

Milestones 1 and 2 work, plus part of 3: `src/compositor/` builds `sphere-compositor`, which runs the
whole session (`SPHEREOS_COMPOSITOR=sphere`), tested headless with `tools/headless/comp-shot.sh`.
It uses **wlr_scene** for now rather than the custom `gfx::Renderer` path below: everything that is not
rendering (windows, layer-shell, input, protocols, frames) stays when the renderer changes for blur,
Liquid Glass and squircle corners. Frames are cairo/pango buffers in the scene; shadows are a 9-slice of
one blurred image; traffic lights over Electron apps' own buttons come from `session/window-rules`.

**Backdrop blur** (`blur.cpp`) works inside wlr_scene: for each surface with an ext-background-effect
blur region, at the output's frame, the nodes below it are drawn into a half-size buffer with a
wlr_render_pass, down-sampled (dual Kawase) and Gaussian-blurred with our own GLES programs in
wlroots' EGL context (`wlr_gles2_renderer_get_buffer_fbo`), saturated, masked by the client's alpha and
the region, and shown in a scene buffer placed right under the surface. It is rebuilt only when a
signature of the nodes below (positions, buffers, surface commit seq) changes, so idle costs nothing.
Clients draw tint + rim only (`gfx::Renderer::setSeeThrough`), and send their glass panels as the region,
rounded corners as whole-pixel rows. Lens refraction (Liquid Glass rim) still needs the sharp backdrop,
i.e. the custom renderer below.

**Window animations** (`anim.cpp`, curves from `src/sphere/motion.h`): wlr_scene cannot transform a live
tree, so the window's tree is drawn once into a snapshot buffer (the same scene walk as the blur), the
real tree is hidden, and scene buffers showing the snapshot are moved / scaled / faded per frame in
`lAnim` (above windows, below the Dock). Open (.94→1, 140 ms ease-in-out), close (→.94 + fade, 120 ms
ease-in), both cross-fading with an out-of-focus copy of the snapshot (halved three times, shown at full
size); zoom / full screen / snap (glide 180 ms ease-in-out, the live window cross-fades in for the
last 30 %), genie (360 ms ease-in-out: the snapshot is cut into up to 120 strips, each a scene buffer with its own source box, laid
along a funnel to the Dock icon from foreign-toplevel `set_rectangle`). Snapshots are taken before
wlroots hides the surface (the unmap listener runs first). Content is frozen during an animation.
Motion blur: under the snapshot, more scene buffers on the same buffer posed at the frame time ± up to
11 ms (eight thin samples; four for the genie, whose layers have a node per strip), each as opaque as
the window is fast there, so a moving or growing window smears along its path and a still one shows
none. `SPHERE_MOTION_BLUR=0` turns it off.

**Mission Control and the window switcher** (`overview.cpp`): Super-Tab / F3 / Ctrl-Up (and the shell's
Mission Control, which asks over the `.ctl` FIFO) take a picture of every window that is not minimised
(`framePicture`: the frame without its shadow), hide the live windows (`lViews`) and glide the pictures
into a grid per screen over a dimmed desktop, in `lOverview` (above windows, below the menu bar and Dock,
which stay usable). Hover or arrow keys outline a window and show its title; click / Return picks it,
Esc / the desktop leaves. Alt-Tab is a switcher in last-used order: a quick press swaps with the last
window, held ~0.1 s it shows a panel of window pictures and titles; Tab / Shift-Tab / arrows / the
pointer pick, letting go of Alt brings it forward (minimised windows come back), Esc cancels.

**Screenshots** (`screenshot.cpp`): Super-Shift-3 / Print take every screen, Super-Shift-4 a dragged
portion (Space: a window instead), Super-Shift-5 a bar with Entire Screen / Selected Window / Selected
Portion and Capture (the portion stays, with handles to move and resize it). Ctrl held: to the
clipboard (the compositor offers image/png itself), otherwise `~/Pictures/Screenshots`. The picture is
the scene drawn again into our own buffer up to the screenshot's nodes, so the bar and outlines are
never in it. A window is drawn alone into a transparent buffer (its shadow, titlebar, surface and subsurfaces, then its rounded corners cut, anti-aliased), whole even when covered; Alt leaves the shadow out. PNGs are written with libpng, premultiplied pixels turned back into straight alpha. Also `screenshot [screen|area|window]`
on the control FIFO (the shell's Spotlight uses it).

**Several screens** (`output.cpp`): every screen has its own scene output in one layout and is set up
from `displays.conf` when it appears (hotplug included), not only by `sphere-displays` at login. Layer
surfaces that name no screen (all of sphere-shell's but the extra wallpapers) live on the main display and
are moved when it changes; ones made for a screen are closed when it goes. `outputsChanged()` runs after
every layout change: windows of a moved screen move with it, windows left on no screen (unplugged, turned
off, or a smaller mode) go to the main display mapped into its work area (`moveToOutput`), the pointer is
brought back, and Mission Control / the screenshot bar are left (they were laid out for the old screens).

**Graphics modes** (`blur.cpp`): `chooseGraphics()` probes wlroots' GLES2/EGL context (GL_RENDERER, ES3
configs, max texture size) and picks full or lite; `updateBlur()` times blur frames with `glFinish` (the
first 120, then every 30th) and `goLite()` turns blur off at run time, sending
`ext_background_effect_manager_v1.capabilities(0)`, which clients take as "draw flat glass".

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
| data-device, primary-selection | copy/paste, drag and drop (drag icon follows any pointer motion; Option / Ctrl → copy, Shift / ⌘ → move via the source's compositor action) |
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
