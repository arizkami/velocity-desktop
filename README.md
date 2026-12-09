# SphereDesktop

A macOS-style desktop environment ("Golden Gate" theme) written in C++20 for Wayland: a shell
(menu bar, dock, Control Center, notifications) and apps that run as separate programs.
The visual design follows the dark Golden Gate look of the sibling `../WacOS` project
(metrics, palette, Liquid Glass materials), redrawn procedurally — no bundled images or fonts.

![desktop](screenshots/desktop.png)

| System Settings · About | Control Center | Menus |
|---|---|---|
| ![settings](screenshots/settings.png) | ![control center](screenshots/control-center.png) | ![menu](screenshots/menu.png) |

| Piece | How it's done |
|---|---|
| Windowing | Wayland client library shared by every program (`src/platform/wayland.*`): one EGL context, many surfaces — `wlr-layer-shell` panels for the shell, client-side-decorated `xdg-shell` windows for apps (shadow in transparent margins, move/resize/maximise/minimise), `xdg-activation` focus hand-over, `ext-background-effect` blur behind windows where the compositor offers it, `wlr-foreign-toplevel-management` (other apps' windows for the shell: activate, minimise, maximise, close), preferred buffer scale, key repeat |
| Processes | `sphere-shell` + `sphere-files`, `sphere-terminal`, `sphere-settings`; apps talk to the shell over a Unix socket (`src/sphere/ipc.h`): global menu bar (apps send their menus, the shell sends back chosen actions), focus, window titles for the dock, notifications, "open app X", settings changes (`~/.config/sphereos/settings.conf`) |
| GPU | EGL + OpenGL ES 3.0, offscreen scene FBO, premultiplied alpha |
| Blur | Separable Gaussian (`shaders/gauss_fs.glsl`), as in WacOS: σ 6 px at half resolution for Liquid Glass and σ 16 px at quarter resolution for frosted surfaces, re-captured beneath every window so glass shows what is actually behind it |
| Glass | `shaders/glass_fs.glsl`, following WacOS's pipeline: blur → Snell-law lens at the rim (n = 1.5, convex squircle bevel) with chromatic aberration → saturate(165–180 %) → tint → 5 % veil → 2.5 % grain → specular edge light (lens glass) or dark contour + light rim (frosted) |
| Corners | Apple-style continuous (squircle, 60 % smoothing) corners for every rounded shape (`shaders/lib_shape.glsl`); windows use a 24 px radius (about macOS 26's toolbar windows; WacOS uses 16) with concentric 17 px inner panels |
| Shapes | SDF rounded rects, erf gaussian shadows, procedural SDF icons (`shaders/icon_fs.glsl`) |
| Wallpaper | Procedural golden-hour scene from the rocky shore under the bridge, with the bridge in true perspective (`shaders/wallpaper_fs.glsl`), baked once per resize — see [wallpaper.png](screenshots/wallpaper.png) |
| Text | CoreText-style: HarfBuzz shaping (GPOS kerning, ligatures), unhinted FreeType outlines at 1/4-px horizontal positions with the baseline on the pixel grid, SF Pro Text / Display optical sizes switched at 20 pt with the tracking from the font's own `trak` table, unrounded hhea metrics; fontconfig picks SF Pro / Inter / Ubuntu / DejaVu, whichever is installed |
| Layout | Yoga flexbox, rebuilt every frame (immediate-mode style), used for menu bar, dock, menus and windows |

## Architecture

```
sphere-shell        wallpaper (background layer), menu bar (top layer, reserves 24 px), dock (top layer,
                    reserves its height; taller surface for magnification + tooltips), popups (overlay
                    layer, created while a menu / Control Center / banner is up). Without layer-shell
                    (GNOME, Weston) all of it is one fullscreen window instead.
sphere-files        \
sphere-terminal      > one window per process, drawn by libsphere's App class (sphere/app.h)
sphere-settings     /
libsphere           gfx · text · ui · platform (Wayland) · sphere (App, IPC, theme, settings, sysinfo)
```

The shell starts apps (`sphere-<id>` next to its own binary) with an `xdg-activation` token, raises
running ones by handing them a token over IPC, shows the focused app's menus, a running dot and a
window list per app in the dock (New Window / Hide / Quit), and rebroadcasts settings changes, so
Control Center and System Settings stay in sync. Glass in the shell samples the wallpaper (a client
can't see other clients); real blur of whatever is behind needs the compositor — see
[docs/compositor-plan.md](docs/compositor-plan.md).

Shell features: transparent menu bar with working dark drop-down menus and live clock/battery,
Control Center (Wi-Fi/Bluetooth/Focus/Dark Mode toggles, brightness and volume sliders, all real), a Liquid Glass dock laid
out like macOS (pinned apps · open unpinned apps · Downloads, minimised-window miniatures, Trash
empty/full), with cos² magnification, tooltips, bounce, running indicators and right-click menus
(window list / New Window / Hide / Quit, Open), notification banners, and **Launchpad** in the
Golden Gate style (the Apps icon in the Dock): a milky glass panel in the middle of the screen with a
search field and sections (Suggestions = recently opened, then Productivity, Creativity, Utilities,
Developer, Entertainment, Social, Games, Other) of five icons each with Show More. It lists every
installed `.desktop` entry (XDG data dirs, Flatpak and Snap exports) with the icon of your icon theme
(Yaru, hicolor, pixmaps; on a plain tile as in macOS 26 unless the SphereOS icon theme has one) and
the category from the entry's `Categories=`. Typing filters by name, generic name and keywords
(word prefixes), Enter opens the first result, arrow keys move the selection, Esc clears then
closes; apps start through GIO with an xdg-activation token. **Mission Control** (F3 or Ctrl+↑ while the
shell has focus, Window ▸ Mission Control, its Launchpad entry, or `sphere-shell --send mission-control`
from a keyboard shortcut) in the Golden Gate layout: the menu bar gives way to the Spaces bar, the desktop
dims, and the windows are arranged without overlapping (20 px from the sides, y 80 to ~104 above the
bottom, WacOS's row search); hover outlines a window in blue with its title in a capsule, click brings it
forward. The pictures are real: each SphereOS app renders its window into a PNG when the shell asks
(`snapshot` over IPC). Other programs' windows can't be seen by a client on GNOME
(`org.gnome.Shell.Introspect` is restricted to GNOME itself), so they need the SphereOS compositor.

**The menu bar works**: the Sphere menu has App Store / Software Update (the installed store or
updater), Recent Items (apps opened last), Force Quit (SphereOS apps, plus the system monitor), Sleep
and Lock Screen (logind), Restart / Shut Down / Log Out (GNOME's session manager, which asks for
confirmation itself; elsewhere logind after a SphereOS alert). The desktop's Files menu empties the
Trash (after an alert) and quits the shell. Status items open their menus: Wi-Fi (on/off, known and
other networks — connect, or System Settings for a password — disconnect), Bluetooth (on/off, paired
devices connect/disconnect, battery level), Battery (state, power source, Energy Mode from
power-profiles-daemon), Focus; the search icon opens Launchpad; the clock opens Notification Center
(month calendar with today marked, the notifications received, Clear). App windows have macOS 26/27
traffic lights drawn by `shaders/light_fs.glsl` from measurements of WacOS's 2x capture (flat fill
lightening downwards, dark side rim, soft under-glow, hover glyphs) and Tahoe-style sidebar panels
(see-through when the compositor blurs behind windows, an opaque frosted tone otherwise). The apps:
**Files** (browses your real filesystem; list view with Date Modified/Size/Kind or icon view,
capsule toolbar, history), **Terminal** (runs commands non-interactively via `sh -c` with a 3 s
timeout, supports `cd`/`clear`/`exit`), and **System Settings** (below).

### System Settings and Control Center talk to the real system

`src/sphere/system.{h,cpp}` is the one backend for System Settings and the shell's menu bar / Control
Center. Nothing is simulated: every pane reads the machine and every switch, slider and pop-up changes it.

| Pane | Linux API |
|------|-----------|
| Wi-Fi, Network | NetworkManager (D-Bus): radio on/off, scan, join (saved profile, or new WPA-PSK profile with a password sheet), hidden network, disconnect, forget, per-device IP / MAC |
| Bluetooth | BlueZ (D-Bus): power, discovery while the pane is open, pair + trust + connect, disconnect, battery % |
| Battery | UPower (level, charging, time left, health, cycle count), power-profiles-daemon (Energy Mode), GSettings power plugin (idle actions, power button) |
| Displays | sysfs backlight written through logind `SetBrightness` (no root); Mutter DisplayConfig `ApplyMonitorsConfig` for resolution, refresh rate (incl. VRR), scale, rotation and main display: each change is verified first (method 0), then applied persistently so GNOME Shell asks to keep it and reverts after 20 s; Night Light. In the SphereOS session (no Mutter) monitors and modes come from DRM; changes are applied by sphere-displays (labwc) or at the next login (Weston) |
| Sound | PulseAudio protocol via libpulse (PipeWire's pipewire-pulse): output/input volume and mute, default device |
| General | hostnamed (rename, asks polkit), timedated (NTP, time zone picker), localed, AccountsService, mounted disks (statvfs), XDG autostart login items, systemd service states (Sharing) |
| Appearance, Accessibility, Desktop & Dock, Notifications, Focus, Lock Screen, Privacy, Keyboard, Mouse, Trackpad | GSettings `org.gnome.desktop.*` / `org.gnome.settings-daemon.*` (color scheme, accent, text size, a11y, per-app notifications, idle/lock, privacy, repeat rate, pointer speed, tap to click...); the dock's own options stay in `settings.conf` |
| Wallpaper | `org.gnome.desktop.background` (picture + fit), choices from `/usr/share/backgrounds`, `~/Pictures/Wallpapers`, `wallpapers/` |
| Printers | CUPS (`lpstat`, `lpoptions -d`) |

Keys missing on a desktop (no GNOME schemas, no trackpad...) show dimmed. The shell polls Wi-Fi/Bluetooth/
volume every 3 s (`sys::refreshStatus()`, ~2 ms) so changes made elsewhere show up; its menu bar clock
follows the GNOME clock options. `sphere-settings <pane>` opens a pane directly (`wifi`, `bluetooth`,
`network`, `battery`, `general`, `about`, `storage`, `datetime`, `login`, `language`, `sharing`,
`accessibility`, `appearance`, `controlcenter`, `dock`, `displays`, `wallpaper`, `notifications`, `sound`,
`focus`, `lock`, `privacy`, `users`, `keyboard`, `mouse`, `trackpad`, `printers`).

Careful with headless test scripts here: a scripted click on a switch really changes the machine.

## Icon themes and photo wallpapers (optional, local testing only)

If an `icons/` folder exists next to the build (or is passed with `--icons DIR`), dock, file-list,
notification and Control Center icons are loaded from its `tahoe/`, `tahoe-macosicons/` or `sequoia/`
subfolders (`Finder.png`, `Safari.png`, `folder default.png`, …) through gdk-pixbuf; anything missing
falls back to the procedural SDF icons. Menu-bar status items, Control Center, the Files toolbar and
sidebar, and System Settings use the monochrome SF Symbols SVGs in `symbols-original/` (falling back to `simbolos/`; `menubar/` for brand glyphs), tinted on the
GPU; the battery symbol follows the real charge level and charging state. `--no-icons` forces the
procedural set (use it for screenshots you want to share). The wallpaper comes from the desktop configuration (Wayland has no wallpaper protocol), first match
wins, re-checked every 2 s so a change shows up live: `wallpaper = /path` (or `procedural`) in
`~/.config/sphereos/settings.conf`, then GNOME's `org.gnome.desktop.background` (`picture-uri-dark` when
the colour scheme prefers dark, slideshow `.xml` files give their first picture), then KDE Plasma's
`Image=`; with none of them it is the procedural Golden Gate scene. `--wallpaper FILE` pins a photo
(JPEG/PNG, decoded straight at screen size, cover-fit) for one run:

```bash
scripts/run-headless.sh out.png --wallpaper icons/bloqueio/tahoe-escuro.jpg
```

Those icon packs and wallpapers are third-party/Apple artwork for personal use: `icons/` and
`wallpapers/` are git-ignored and must not be redistributed with the project.

## Build

Dependencies (Debian/Ubuntu): `libwayland-dev wayland-protocols libegl-dev libgles-dev libfreetype-dev
libfontconfig-dev libxkbcommon-dev libpng-dev libgdk-pixbuf-2.0-dev libharfbuzz-dev libglib2.0-dev libpulse-dev
cmake ninja-build weston`.
Yoga is taken from the system (`libyoga-dev`) if present, otherwise fetched from GitHub (v3.2.1).

```bash
cmake -S . -B build -G Ninja && cmake --build build
```

## Install as a desktop session

`scripts/install.sh` builds a Release build (in `build-release/`, as you) and installs it into
`/opt/sphereos` (sudo only for the copy), with a **SphereOS** entry for the login screen
(`/usr/share/wayland-sessions/sphereos.desktop`). Your local `icons/` and `wallpapers/` are copied too
(personal use; `--no-assets` to skip). The session runs on **labwc** (`sudo apt install labwc`), or on
Weston when labwc isn't installed.

```bash
scripts/install.sh
```

Log out, pick **SphereOS** with the gear button on the login screen, log in.

- `/opt/sphereos/bin/sphereos-session` writes the compositor's configuration from your GNOME settings at
  every login (keyboard layouts with Super+Space to switch, key repeat, tap-to-click, natural scrolling,
  cursor theme) and starts it. `~/.config/sphereos/session.conf` can set `SPHEREOS_COMPOSITOR=weston`.
- On labwc, `sphere-shell` runs as layer-shell panels and sees every app's windows
  (wlr-foreign-toplevel): running apps appear in the Dock, and the menu bar shows the active app's menus.
  GTK apps that export their actions or menu bar on D-Bus (org.gtk.Actions / org.gtk.Menus: Text Editor,
  Nautilus...) get them (About, Settings, New Window, Keyboard Shortcuts, their own File/Edit/View...);
  every app gets the app menu (Hide, Hide Others, Quit), File > Close Window and the Window menu, which act
  through the compositor. Firefox, Chrome and Electron apps export no menus on Wayland.
- Password prompts: the shell is the session's polkit authentication agent (apps asking for administrator
  rights: `pkexec`, Software, Disks...) and `SUDO_ASKPASS` points at `sphereos-askpass`, so `sudo -A ...`
  asks in the same dialog.
- Displays (labwc): `sphere-displays` sets up the screens through wlr-output-management at login and
  whenever System Settings > Displays changes something (applied right away, fractional scales such as
  150 %); screens never changed there keep GNOME's scale from `~/.config/monitors.xml`. Settings are in
  `~/.config/sphereos/displays.conf` (delete it to go back to the defaults). On Weston the same file is
  used at the next login, with whole-number scales. Built-in panels also get the common smaller sizes
  (scaled up by the GPU), as on GNOME.
- Other apps' windows look like SphereOS's: titlebars labwc draws (Qt, X11 apps) use the SphereOS
  labwc theme, and GTK 3 / GTK 4 / libadwaita apps get the SphereOS GTK theme (`GTK_THEME`), which turns
  their window buttons into traffic lights on the left (light and dark follow the app). The button order
  is GNOME's `button-layout` setting, given for this session only by a dconf layer under your own
  settings (`DCONF_PROFILE`), so GNOME keeps its layout. Firefox, Chrome and Electron apps draw their own
  titlebars (Chrome: Settings > Appearance > "Use system title bar and borders" gives it the SphereOS one).
  `SPHEREOS_WINDOW_STYLE=app` in `~/.config/sphereos/session.conf` leaves apps as they are.
- `sphere-screenshot [FILE]` saves the screen (wlr-screencopy) to `~/Pictures/Screenshots`.
- Keys (labwc): Super = Launchpad, F3 / Ctrl+Up = Mission Control, Alt+Tab, Super+W close,
  Super+M minimise, Super+Up/Left/Right zoom/tile, Super+T Terminal, Super+E Files, volume and
  brightness keys, Print or Super+Shift+3 for a screenshot.
- The shell is the session's notification server (`org.freedesktop.Notifications`). Login items
  (XDG autostart) start.
- Logs: `~/.local/state/sphereos/session.log`.
- Not yet in this session: a lock screen, Night Shift.
- Remove: `sudo /opt/sphereos/bin/uninstall.sh` (keeps `~/.config/sphereos`).

## Test environments

Headless Weston (virtual display, no monitor needed) - renders, saves a PNG and exits. The shell
runs under kiosk-shell, an app (`APP=files|terminal|settings`) under desktop-shell as a window, shown
on the wallpaper (`--bare` for the window alone); app script coordinates are window coordinates:

```bash
scripts/run-headless.sh screenshots/desktop.png
WIDTH=1920 HEIGHT=1080 SCALE=2 RENDERER=pixman scripts/run-headless.sh out.png
# scripted input for testing UI states headlessly:
scripts/run-headless.sh menu.png --script "click 220 12; wait 5; move 260 68; wait 20"
scripts/run-headless.sh control-center.png --script "click 1290 12; wait 30"
scripts/run-headless.sh wallpaper.png --wallpaper-only
scripts/run-headless.sh dockmenu.png --script "rclick 403 865; wait 20"   # right-click (rclick) also works
APP=settings scripts/run-headless.sh settings.png --script "click 100 396; wait 10"   # Desktop & Dock
APP=files SCALE=2 scripts/run-headless.sh files.png
```

Headless compositors have no keyboard, so no window is ever "active"; `SPHERE_TEST_FOCUS=1` makes an
app behave as the focused one (e.g. to see its menus in the shell's menu bar).

Interactive, nested Weston window inside your current Wayland/X11 session. It runs in HiDPI: 1440×900
logical at buffer scale 2, or the host monitor's scale rounded up when GNOME reports a higher one, so on a
HiDPI or fractionally scaled desktop the window is only scaled down and stays sharp
(`SCALE=1` for the old 1× window, `WIDTH`/`HEIGHT` for another logical size):

```bash
scripts/run-nested.sh
```

The whole desktop in a nested Weston (fullscreen by default): Weston launches `sphere-shell` as its
desktop-shell client (`[shell] client=`; wallpaper = Weston background, menu bar = Weston panel, dock and
popups are subsurfaces of the panel so they stay above windows) and Files, Terminal and Settings open as
real windows that overlap, move and maximise:

```bash
scripts/run-weston.sh
WINDOWED=1 WIDTH=1440 HEIGHT=900 APPS="files" scripts/run-weston.sh
```

Fullscreen on your own Wayland desktop (no nested Weston; covers the whole monitor at its logical size,
rendered at 2× or the host scale rounded up; Ctrl+Q quits):

```bash
scripts/run-fullscreen.sh
```

On a wlroots compositor (sway, labwc, Wayfire, river, Hyprland...) `build/sphere-shell` uses layer-shell:
menu bar and dock become real panels and apps are ordinary windows next to any other Linux app.

Shortcuts in apps (Ctrl or Super): `Q` quit, `W` close, `M` minimise, `H` hide, `,` settings; Files:
`N` new window, `T` new Terminal, `1`/`2` icon/list view, `[`/`]` back/forward, `Up` enclosing folder;
Terminal: `N` new window, `L` clear. Shell: `Esc` closes menus, `Ctrl+Q` quits when fullscreen.

## Layout

```
shaders/            GLSL ES 3.0 shaders (embedded into the binaries at build time)
protocols/          vendored wlr-protocols XML (layer-shell, foreign-toplevel)
src/platform/       Wayland client: display, layer/toplevel surfaces, EGL, input, activation, other apps' windows (toplevels.cpp)
src/gfx/            renderer: squircle SDF rects, shadows, glass, Gaussian blur, icons, screenshots
src/text/           HarfBuzz/FreeType/fontconfig text and glyph atlas
src/ui/             Yoga wrapper (fluent Node API, hit regions, clipping)
src/sphere/         App base class (window chrome), IPC, theme/materials, settings, sysinfo, wallpaper,
                    system (NetworkManager/BlueZ/UPower/logind/PulseAudio/systemd/GSettings backend),
                    appindex (installed apps, icon-theme lookup, categories, launching)
src/shell/          sphere-shell (shell.cpp; launchpad.cpp, missioncontrol.cpp, topbar.cpp, notifyd.cpp = notification server,
                    appmenus.cpp = other apps' menus, auth.cpp = polkit agent / askpass)
src/tools/          sphere-displays (wlr-output-management), sphere-screenshot (wlr-screencopy)
themes/SphereOS/    window style for other apps: labwc theme (traffic-light SVGs), GTK 3 / GTK 4 CSS
src/apps/           sphere-files, sphere-terminal, sphere-settings
scripts/            headless / nested / fullscreen runners, install.sh / uninstall.sh
session/            login-session launcher (sphereos-session), Weston shell wrapper, session entry
docs/               design notes (compositor plan)
```
