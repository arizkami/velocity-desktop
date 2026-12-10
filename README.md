# SphereDesktop

A macOS-style desktop environment ("Golden Gate" theme) written in C++20 for Wayland: a shell
(menu bar, dock, Control Center, notifications) and apps that run as separate programs.
The visual design follows the dark Golden Gate look of the sibling `../WacOS` project
(metrics, palette, Liquid Glass materials), redrawn procedurally — no bundled images or fonts.

![desktop](screenshots/desktop.png)

| System Settings · About | Control Center | Menus |
|---|---|---|
| ![settings](screenshots/settings.png) | ![control center](screenshots/control-center.png) | ![menu](screenshots/menu.png) |

The screenshots come from `tools/headless/readme-shots.sh`, which runs sphere-compositor headless (nothing
shows on your screen) with the dark appearance, the procedural wallpaper, the SphereOS Symbols and the
procedural app icons. The personal-use `icons/` and `wallpapers/` never appear in a published picture.

License: [GPL-3.0](LICENSE)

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
| Text | CoreText-style: HarfBuzz shaping (GPOS kerning, ligatures), unhinted FreeType outlines at 1/4-px horizontal positions with the baseline on the pixel grid, unrounded hhea metrics. Fonts (see [Fonts](#fonts)): **Inter Variable** for the UI, its optical size switched from 14 to 32 at 20 pt and its weight set on the variable axes; characters Inter lacks come from **Google Sans** (Thai and most other scripts), then **Noto Sans CJK** (Han, kana, Hangul, the JP / KR / SC cut by script), then fontconfig's fallback for that character and language, at the run's weight. Emoji come in colour from **Noto Color Emoji**. Its bitmaps are area-averaged down to the text size and drawn as premultiplied RGBA. Sequences become one glyph: ZWJ families, skin tones, flags, keycaps, and VS16 (❤️). Without Inter it falls back to SF Pro / Ubuntu / DejaVu, whichever is installed |
| Layout | Yoga flexbox, rebuilt every frame (immediate-mode style), used for menu bar, dock, menus and windows |

## Architecture

```
sphere-shell        wallpaper (background layer), menu bar (top layer, reserves 24 px), dock (top layer,
                    reserves its height; taller surface for magnification + tooltips), popups (overlay
                    layer, created while a menu / Control Center / banner is up). Without layer-shell
                    (GNOME, Weston) all of it is one fullscreen window instead.
sphere-files        \
sphere-terminal      \ one window per process, drawn by libsphere's App class (sphere/app.h)
sphere-settings      /
sphere-activity     /
libsphere           gfx · text · ui · platform (Wayland) · sphere (App, IPC, theme, settings, sysinfo)
```

**Finder** (`sphere-files`, `src/apps/files/`): opens documents in their default app (GIO) or *Open With*
any app that handles the type, launches apps from *Applications* (the installed .desktop apps), and
follows the folder on disk (GFileMonitor). New Folder (⇧⌘N, then named in place), rename in place (↩),
Duplicate (⌘D), Copy / Cut / Paste (⌘C ⌘X ⌘V, between Finder windows; copies and moves run in the
background), Move to Trash (⌘⌫), Put Back and Empty Trash (freedesktop Trash, so GNOME's Trash agrees),
Get Info (⌘I), search this folder (⌘F), sort by any column, hidden files (⇧⌘.), shift / ⌘-click and
arrow-key selection, type-to-select, a right-click menu, picture thumbnails, mounted drives in the
sidebar. Drag and drop (Wayland's `text/uri-list`, so other apps take part too): drag items (or the
whole selection) out of a window — the pointer carries their icons, name and a count — onto a folder, a
sidebar place, the Trash, another Finder window or any app that takes files; and drop files from anywhere
onto a folder, a sidebar place or the window's folder. On the same disk it moves, onto another disk it
copies; hold Option (or Ctrl) to copy, Shift (or ⌘) to move (sphere-compositor turns the keys into the
drop's action). Dragged out of the Trash, items move, and lose their Trash record. Not yet: the system
clipboard (Nautilus can't paste Finder's copies), spring-loaded folders, undo.

**Quick Look** (Space, or File > Quick Look): a window of its own (`sphere-files --quicklook`) that shows
pictures at their own shape and edge to edge (no title bar: the window lights, the name and a Liquid
Glass "Open with" float over the content; behind text and icons the window is blurred glass), text and source code, a PDF's first page (pdftoppm) and a movie frame
(ffmpeg; both cached in `~/.cache/sphereos/quicklook`), anything else as its big icon with kind, size and
date; "Open with <App>" in the title bar. It follows the Finder selection (arrow keys in either window)
and closes on Space / Esc. **Get Info** (⌘I) opens one Info window per item (`sphere-files --info PATH`):
General (kind, size and size on disk — folders counted in the background — where, created, modified,
Locked), More Info (dimensions, last opened), Name & Extension (rename on ↩), Comments (saved in the
`user.xdg.comment` xattr), Open with (+ Change All… sets the default app for the type), Preview, Sharing
& Permissions.

**Open / Save dialogs are Finder panels.** `sphere-files --portal` is an xdg-desktop-portal FileChooser
backend (`org.freedesktop.impl.portal.desktop.sphere`): every app that asks the portal for a file (GTK 4,
Firefox, Chrome, Electron, Flatpak apps, our own Settings) gets a Finder window with the sidebar, Save As
field, the app's file-type pop-up (files that don't match are dimmed), Cancel / Open (or Save, with the
"already exists. Replace?" sheet). `scripts/install.sh` puts `sphere.portal` in
`/usr/share/xdg-desktop-portal/portals` and the D-Bus service in `/usr/share/dbus-1/services` (the portal
reads backends only from there); `sphereos-portals.conf` picks it, GTK's chooser if it's missing.
Apps that draw their own GTK 3 dialog without the portal (`GTK_USE_PORTAL` unset) still show GTK's.

**Screen sharing asks in the shell.** When an app asks to share or record the screen through the portal
(Chrome / Firefox video calls, OBS, Zoom, Discord, Flatpak apps), a "Choose what to share" sheet comes up:
- it names the asking app, the app that was active when the request came (the portal does not say);
- it shows each screen as a picture taken that moment, and windows as rows when the portal offers them;
- Share sends the pick, double-clicking a tile or pressing ↩ shares it, and Cancel or ⎋ declines.

While anything is shared, the menu bar shows a purple indicator. Its menu says which app shares what, and
**Stop Sharing** ends every stream.

How it works:
- xdg-desktop-portal-wlr does the recording, with PipeWire streams from wlr-screencopy. It must be installed
  (`sudo apt install xdg-desktop-portal-wlr`). `sphereos-portals.conf` routes ScreenCast and Screenshot to it.
  - Without it, the portal has no ScreenCast at all and apps fail without a word (Discord's Share Screen
    does nothing). The shell checks at login and posts "Screen Sharing Isn't Set Up" while it's missing.
  - After installing it, run `scripts/install.sh` (for its config) and log in again, or restart the portal
    (`systemctl --user restart xdg-desktop-portal`) and the app.
- `session/xdg-desktop-portal-wlr.conf` is its config. `scripts/install.sh` installs it as
  `/etc/xdg/xdg-desktop-portal-wlr/SphereOS`, a file that applies only in SphereOS sessions:
  - `chooser_cmd = sphere-shell --pick-screen` reads the sources on stdin, asks the running shell and prints
    the pick. Printing nothing declines.
  - `exec_before` / `exec_after` (`sphere-shell --send sharing start|stop`) turn the indicator on and off.
- Stop Sharing ends xdg-desktop-portal-wlr's process, which ends its streams. D-Bus starts it again for the
  next request.
- Only whole screens can be shared for now. Window capture needs `ext-foreign-toplevel-image-capture-source`,
  which wlroots 0.19 lacks, so sphere-compositor does not offer windows to the portal yet.

The shell starts apps (`sphere-<id>` next to its own binary) with an `xdg-activation` token, raises
running ones by handing them a token over IPC, shows the focused app's menus, a running dot and a
window list per app in the dock (New Window / Hide / Quit), and rebroadcasts settings changes, so
Control Center and System Settings stay in sync. Glass in the shell samples the wallpaper (a client
can't see other clients); real blur of whatever is behind needs the compositor — see
[docs/compositor-plan.md](docs/compositor-plan.md).

Shell features: transparent menu bar (dark text over a bright wallpaper, white text with a soft halo over a
dark one, measured from the wallpaper's top edge, as in macOS 26) with working dark drop-down menus and live clock/battery,
Control Center (see below), a Liquid Glass dock laid
out like macOS (pinned apps · open unpinned apps · Downloads, minimised windows, Trash
empty/full). A **minimised window** gets its own tile just left of the Trash, in the order they went:
a picture of the window (saved by the compositor as it goes) with its app's icon on the corner; a click
brings it back out of the tile, right-click offers Show Window / Close Window. Desktop & Dock ›
"Minimize windows into application icon" (`dock.minimizeToApp = 1`) puts them in the app's icon instead,
as before. The Dock has cos² magnification, tooltips, bounce, running indicators and right-click menus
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

**Tray icons** (`src/shell/tray.cpp`): other apps' tray icons (Discord, Steam, Telegram, Nextcloud,
anything using libappindicator / libayatana-appindicator, Qt, Electron or KDE's StatusNotifierItem) appear in the
menu bar left of the system items. They are drawn **monochrome** in the bar's ink, like macOS's menu bar extras:
an app's `-symbolic` / `-panel` icon when it has one; otherwise its icon's shape. For an icon that is a coloured
tile or disc with a logo on it, only the logo is kept. NeedsAttention adds an orange dot; Passive items are hidden.
A click opens the app's menu (com.canonical.dbusmenu; submenus are listed under their title). An item without a
menu is activated instead. The shell is the session's `org.kde.StatusNotifierWatcher`. Where another watcher
already runs (GNOME's AppIndicator extension), the shell registers as a host of that one instead.
`tools/headless/tray-item.py tile|shape|name:ICON [Active|NeedsAttention]` is a test item.

**The menu bar works**: the Sphere menu has Software Update… (System Settings ▸ General ▸
Software Update), Recent Items (apps opened last), Force Quit (SphereOS apps, plus the system monitor), Sleep
and Lock Screen (logind), Restart / Shut Down / Log Out (GNOME's session manager, which asks for
confirmation itself; elsewhere logind after a SphereOS alert). The desktop's Files menu empties the
Trash (after an alert) and quits the shell. Status items open their menus: Wi-Fi (on/off, known and
other networks — connect, or System Settings for a password — disconnect), Bluetooth (on/off, paired
devices connect/disconnect, battery level), Battery (state, power source, Energy Mode from
power-profiles-daemon), Focus, Input Sources (the keyboard layout that types now, EN / TH, and a
list to switch; sphere-compositor only); the search icon opens Spotlight; the clock opens Notification Center
(month calendar with today marked, the notifications received, Clear). App windows have macOS 26/27
traffic lights drawn by `shaders/light_fs.glsl` from measurements of WacOS's 2x capture (flat fill
lightening downwards, dark side rim, soft under-glow, hover glyphs) and Tahoe-style sidebar panels
(see-through when the compositor blurs behind windows, an opaque frosted tone otherwise).

**Light and dark appearance**: the shell and the apps follow
`org.gnome.desktop.interface color-scheme`. `prefer-dark` is dark; anything else is light, which is
what Control Center's Dark Mode switch and Settings > Appearance write.
- They switch live within a second, without a restart.
- The palette in `src/sphere/theme.h` (`kInk`, `kContent`, `kCard`..., plus `fg(alpha)` for neutral
  fills and text) and every glass material change with it.
- Light mode follows macOS: white windows, Settings' grey page with white boxes, milky menus,
  Control Center and Dock, and Terminal's "Clear Light".
- The menu bar text follows the wallpaper under it, as in macOS 26, not the appearance.
- `SPHERE_APPEARANCE=light|dark` overrides the setting, for testing.

**Spotlight** (`src/shell/spotlight.cpp`; Alt+Space, the menu bar's magnifier, or
`sphere-shell --send spotlight`), Tahoe style:
- A glass search capsule in the upper middle of the screen. It finds apps, files in your home folder
  (names, 5 levels deep), System Settings panes and shell actions, and works as a calculator (Return
  copies the result).
- Four round mode buttons: Applications, Files, Actions and Clipboard. Choose one with a click,
  ⌘/Ctrl+1–4, or Tab.
- The capsule, the buttons and the results panel are one liquid shape. `Renderer::glassBlobs` draws
  the smooth union of rounded rects in the glass shader, and computes the matching blur region for the
  compositor.
- The pieces move like water. On open, the buttons bud off the capsule's end one by one and pull free;
  a moving button stretches along its path. When you type they are swallowed again, and the results
  panel drips out of the capsule's underside and tears away. `SPHERE_ANIM_SLOW=8` shows it slowly.

**Motion** (`src/sphere/motion.h`): every animation runs on wall-clock time, so an uneven frame rate never
makes it jump. Things that appear ease in and out; things that go ease in. The timings are short:
- 120 ms to dismiss something.
- 180 ms to open a panel.
- 240 ms for something to travel.
- Windows: open 140 ms, close 120 ms, zoom 180 ms, genie 360 ms.

Panels blur into focus as they appear and out of focus as they go: Control Center, Notification Center,
Launchpad, alerts, the password prompt and Spotlight (`Renderer::blurShape` / `blurBlobs`).

**Liquid Glass, as in macOS 26 Tahoe** (`src/sphere/theme.*`):
- Toolbars float. In Files and System Settings the content fills the window to the top and scrolls
  under the toolbar, fading into the window there (`scrollEdge`).
- The toolbar capsules, buttons and the search field are Liquid Glass lenses that refract the files
  or settings passing under them (`capsule` / `glassControl`). The toolbar captures the window's own
  backdrop once a frame.
- Menus, pop-ups, alerts and sheets inside a window are frosted glass over the window's content
  (`popoverGlass`), not holes onto the desktop.
- Terminal follows FUXX Terminal's look: tabs in the title bar, the terminal on a card inset in the
  window. With see-through windows the window is tinted glass over the compositor's blur.
- Control Center is Tahoe's grid of Liquid Glass modules with no panel behind them:
  - Wi-Fi, Bluetooth, Nearby and Airplane Mode (2×2).
  - Now Playing (2×2): any MPRIS player, through `playerctl` when it is installed.
  - Focus, Dark Mode and Screen Mirroring (which opens Displays).
  - Display and Sound sliders. The whole module drags.
  - Screenshot, Low Power (power-profiles-daemon), the input source, and System Settings.

  Every module is clickable as a whole and changes at once.
- Quick Look floats its controls over the picture in the same material.

The apps: **Files** (browses your real filesystem; list view with Date Modified/Size/Kind or icon
view, floating glass toolbar, history), **Terminal** (below), and **System Settings** (below).

### Activity Monitor

`sphere-activity` (`src/apps/activity/`), in Launchpad and Spotlight, and in the menu bar's Force Quit
menu ("Open Activity Monitor…"). Every process, read from `/proc`, in four tabs as on macOS:

- **CPU**: % CPU (of one core, so a busy multi-threaded program goes past 100 %), CPU Time, Threads,
  PID, User; below, System / User / Idle and the CPU load graph (system red, user blue), threads,
  processes and cores.
- **Memory**: Memory (resident), Private Memory (anonymous + shared memory), Swap; below, physical
  memory, used, cached files, swap, app / wired / compressed (zswap) memory and the memory pressure graph,
  green / yellow / red from the kernel's pressure stall information (`/proc/pressure/memory`).
- **Disk**: bytes each process read and wrote (your own processes: the kernel shows other users' only to
  root); below, reads / writes and data in and out, with a read (up) / write (down) graph.
- **Network**: open sockets per process (your own); below, packets and data received and sent, with a graph.

Apps' processes show their app's icon, and an app's main process its name ("Firefox", "Files"); the
kernel's own threads are one row, `kernel_task`. Click a column to sort by it (again: the other way),
type to search (name, PID or user), and pick a view from the ⋯ button or the View menu: All Processes,
All Processes Hierarchically (a tree under `kernel_task` → init), My, System, Other User or Active
Processes. Updates every 1, 2 or 5 seconds (View menu). Inspect a process (double-click, ↩ or ⌘I) for
its parent, user, state, start time, CPU, memory, executable and command line. Quit Process (the ✕
button, ⌥⌘Q or the right-click menu) asks first and sends SIGTERM, or SIGKILL with Force Quit; another
user's process is quit through polkit (`pkexec kill`, the password asked by sphere-shell's agent).
⌘1–⌘4 switch tabs. Not yet: per-process network traffic (needs eBPF), energy use, GPU.

### Terminal

A real terminal. Each program runs on a PTY (`forkpty`, `TERM=xterm-256color`, `COLORTERM=truecolor`)
and is drawn by its own VT emulator in `src/apps/terminal/vt.cpp`, with no libvterm and no new dependencies.

- **The emulator** handles:
  - UTF-8 text, including wide East Asian characters, emoji widths, and Thai and other combining marks.
  - 16, 256 and true colour, plus bold, dim, underline, double underline, strikethrough and inverse.
  - Scroll regions, insert and delete, tab stops, DEC line drawing, and the alternate screen
    (vim, less, nano, htop).
  - Cursor shapes, bracketed paste, focus events, and mouse reporting (X10 and SGR).
  - The OSC 0/2 title, OSC 7 working directory, OSC 4/10/11/12 colour queries and OSC 52 copy.
  - Scrollback of 10,000 lines.
- **Tabs** sit in the title bar. `+` opens a tab with your login shell. `⌄` lists the installed shells
  (bash, zsh, fish...) and the coding agents found on `PATH` or in `~/.local/bin`, `~/.bun/bin` and
  similar folders. The agents are Claude Code, Codex, Gemini CLI, OpenCode, Aider, Copilot CLI and others.
  Agents run through your login shell, so they get your environment.
  - A tab shows the program's title, or the program in the foreground.
  - An orange dot marks a bell in a background tab.
  - A tab closes when its program exits, and the window closes with its last tab.
- **Selection:**
  - Drag to select, double-click for a word, triple-click for a line, Shift-click to extend.
  - The right-click menu has Copy, Paste, Select All and Clear Scrollback. A middle click pastes.
  - Copy and paste go through the Wayland clipboard (`src/platform/clipboard.cpp`).
- **Scrolling:** the wheel scrolls back, and a badge shows how far back you are (click it to return).
  In full-screen programs the wheel sends arrow keys, or mouse events when the program asks for them.
  Shift+PageUp/PageDown/Home/End scroll from the keyboard.
- **Ctrl keys** go to the program, so `^C`, `^W` and `^R` work. Terminal shortcuts use Super (⌘) or Ctrl+Shift:
  - `T` new tab, `N` new window, `W` close tab.
  - `C` copy, `V` paste, `K` clear scrollback.
  - `[` and `]` switch tabs, and so does Ctrl+Tab. Super+1…9 jumps to a tab.
- **Line and block characters** (`─│┌╭━═█▄░`...) are drawn rather than taken from the font, so boxes
  join without gaps.
- `sphere-terminal DIR` starts in DIR. `sphere-terminal [DIR] -e CMD...` runs a command.
- `build/sphere-vt-test` runs the emulator's and the PTY's unit tests. It needs no display.

### System Settings and Control Center talk to the real system

`src/sphere/system.{h,cpp}` is the one backend for System Settings and the shell's menu bar / Control
Center. Nothing is simulated: every pane reads the machine and every switch, slider and pop-up changes it.

| Pane | Linux API |
|------|-----------|
| Wi-Fi, Network | NetworkManager (D-Bus): radio on/off, scan, join (saved profile, or new WPA-PSK profile with a password sheet), hidden network, disconnect, forget, per-device IP / MAC |
| Bluetooth | BlueZ (D-Bus): power, discovery while the pane is open, pair + trust + connect, disconnect, battery % |
| Battery | UPower (level, charging, time left, health, cycle count), power-profiles-daemon (Energy Mode), GSettings power plugin (idle actions, power button) |
| Displays | sysfs backlight written through logind `SetBrightness` (no root); Mutter DisplayConfig `ApplyMonitorsConfig` for resolution, refresh rate (incl. VRR), scale, rotation and main display: each change is verified first (method 0), then applied persistently so GNOME Shell asks to keep it and reverts after 20 s; Night Light. In the SphereOS session (no Mutter) monitors and modes come from DRM; changes are applied by sphere-displays (labwc) or at the next login (Weston) |
| Sound | PulseAudio protocol via libpulse (PipeWire's pipewire-pulse): output/input volume and mute, default device. **Audio Output** lists the hardware's outputs from ALSA (alsa-lib): each card's playback PCMs, named from their jacks (Speakers / Headphones), HDMI / DisplayPort ports with the monitor's name from its ELD (unplugged ones dimmed), USB interfaces. Picking one uses the sound server's sink for it, or has the server open the PCM (`module-alsa-sink`, sink `sphere_alsa_<card>_<dev>`), makes it the default output and closes the ones opened for earlier picks, so a DAW can have the device again. A sink opened that way has only a software volume, so SphereOS also sets the card's own mixer controls. On the way to that output (Master/PCM and Headphone or Speaker) they go to 0 dB and on; the other analog output is switched off, as auto-mute would. Without this an HDA headphone output left at −28 dB stays quiet even at 100%. The same step lowers the software volume by the dB the hardware gained, so nothing gets suddenly louder. It runs again when headphones go in or out. `build/sphere-audio-probe CARD headphones|speakers` shows what it would set and changes nothing. The pick is kept in `settings.conf` (`sound.output`); the shell reopens it after the sound server restarts. Control Center: the button at the end of the Sound slider opens the same lists (Output, then Input; only what is plugged in), with Audio Settings… **Audio Input** does the same for microphones: the capture PCMs (Built-in Microphone from the DMIC array, External Microphone on the mic / headset jack, dimmed while nothing is plugged in, USB interfaces), opened with `module-alsa-source` (`sphere_alsa_in_<card>_<dev>`) when the server has no source for them; kept as `sound.input` and reopened at login like the output |
| General | hostnamed (rename, asks polkit), timedated (NTP, time zone picker), localed, AccountsService, mounted disks (statvfs), XDG autostart login items, systemd service states (Sharing) |
| Software Update | General ▸ Software Update (`sphere-settings softwareupdate`), `src/apps/settings/updates.cpp`. It uses the distribution's package manager. **apt** (Debian, Ubuntu): `apt list --upgradable` reads the cached lists without root; **Check Now** runs `pkexec apt-get update`; **Update Now** runs `pkexec apt-get upgrade --with-new-pkgs`, non-interactive, keeping local config files and removing nothing, with progress from `APT::Status-Fd`. **pacman** (Arch): `checkupdates` (pacman-contrib) syncs a copy of the databases as the user, so a check never leaves a partial upgrade (without it, `pacman -Qu`); **Update Now** runs `pkexec pacman -Syu --noconfirm`, with progress from its `(n/m) upgrading` lines. The password prompt is SphereOS's own polkit dialog. Security updates come first. **Restart Now** appears when `/var/run/reboot-required` exists, or on Arch when the running kernel's modules are gone. The output goes to a file, not a pipe, so closing Settings mid-install doesn't stop apt or dpkg. `SPHERE_UPDATE_FAKE=apt\|pacman\|fail` runs canned scripts for testing. |
| Appearance, Accessibility, Desktop & Dock, Notifications, Focus, Lock Screen, Privacy, Keyboard, Mouse, Trackpad | GSettings `org.gnome.desktop.*` / `org.gnome.settings-daemon.*` (color scheme, accent, text size, a11y, per-app notifications, idle/lock, privacy, repeat rate, pointer speed, tap to click...); the dock's own options stay in `settings.conf` |
| Wallpaper | `org.gnome.desktop.background` (picture + fit); choices from `~/Pictures/Wallpapers`, `~/Pictures`, `wallpapers/`, `/usr/share/backgrounds` (rescanned when the pane opens, thumbnails decoded off the UI thread through the shared `~/.cache/thumbnails`); **Choose…** picks any picture with the desktop file chooser (xdg-desktop-portal, zenity as fallback) |
| Printers | CUPS (`lpstat`, `lpoptions -d`) |

Keys missing on a desktop (no GNOME schemas, no trackpad...) show dimmed. The shell polls Wi-Fi/Bluetooth/
volume every 3 s (`sys::refreshStatus()`, ~2 ms) so changes made elsewhere show up; its menu bar clock
follows the GNOME clock options. `sphere-settings <pane>` opens a pane directly (`wifi`, `bluetooth`,
`network`, `battery`, `general`, `about`, `storage`, `datetime`, `login`, `language`, `sharing`,
`accessibility`, `appearance`, `controlcenter`, `dock`, `displays`, `wallpaper`, `notifications`, `sound`,
`focus`, `lock`, `privacy`, `users`, `keyboard`, `mouse`, `trackpad`, `printers`).

Careful with headless test scripts here: a scripted click on a switch really changes the machine.

### Languages: English and ไทย

Everything SphereOS draws (the shell, menu bar, Dock, Launchpad, Spotlight, Control Center, the apps,
dialogs, the compositor's screenshot toolbar) is in English or Thai. Choose in **System Settings >
General > Language & Region**: Automatic follows the session's locale (`LANG=th_TH.UTF-8` gives Thai),
or pick English or ไทย. The change applies at once in every SphereOS window, without logging out.
In Thai, dates use Thai month and day names and the Buddhist-era year (10 ธ.ค. 2569), as macOS does.
Other apps' names come from their `.desktop` files (`Name[th]`) when they have one.

- The translations are in `po/th/*.po` (gettext's PO format), built into the programs, so no locale has
  to be generated on the machine. The API is `src/sphere/i18n.h` (`tr`, `trf`, `trn`, dates); the rules
  and the Thai glossary are in `docs/i18n.md`.
- `tools/i18n/extract.py` lists what is untranslated; `--add th FILE` appends it to `po/th/FILE.po`.
- `SPHERE_LANG=th` (or `en`) overrides the setting, for tests and screenshots.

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
scripts/run-headless.sh out.png --wallpaper data/wallpapers/golden-gate-fog.jpg
```

Those icon packs are third-party/Apple artwork for personal use: `icons/` and a local `wallpapers/` are
git-ignored and must not be redistributed with the project.

**Wallpapers that ship with SphereOS** are four Creative Commons photos of the Golden Gate Bridge from
Wikimedia Commons, in `data/wallpapers/` (installed to `share/sphereos/wallpapers`):

- Baker Beach at sunset, by Christian Mehlführer (CC BY 3.0).
- Marshall's Beach, by Frank Schulenburg (CC BY-SA 4.0).
- Battery East, by Frank Schulenburg (CC BY-SA 4.0).
- North view in fog, by Radomianin (CC BY-SA 4.0).

System Settings › Wallpaper lists them first. Authors, links and licenses are in
[data/wallpapers/CREDITS.md](data/wallpapers/CREDITS.md). Without a pick, the desktop keeps the procedural
Golden Gate scene, or GNOME's picture if one is set.

### SphereOS Symbols

The UI glyphs (menu bar, Control Center, Settings sidebar, Files toolbar and sidebar, dock stacks...) are
SphereDesktop's own SVG set, **SphereOS Symbols**, in `data/symbols/`, in the style of Samsung One UI and
Android 17: soft, rounded, a little heavy, solid where that reads better. The first round has 125 symbols:
every name the code asks for, plus a few common ones (xmark, info.circle, power...). App icons are not
part of the set.

![SphereOS Symbols](screenshots/symbols.png)

- **The grid.** Each symbol is drawn on a 24-unit grid:
  - strokes are 2 units, with round caps and joins; corners are generously rounded;
  - `.fill` variants are solid, with knock-outs where the outline variant has lines;
  - a badge (bell.badge, folder.badge.plus...) sits 1.5 units clear of its shape.
- **Levels.** As on Android, the empty part of a level is drawn dim (30 %) under the bright part:
  - Wi-Fi has three tiers: `wifi.1`, `wifi.2` and `wifi` (full), picked from the signal strength in the
    menu bar, the Wi-Fi menu and Settings;
  - the battery is a soft pill filled from the left (`battery.0percent`…`battery.100percent`); charging is
    the full pill with a bolt cut out of it.
- **The files.** Each SVG is one `currentColor` mask (white draws, grey draws dim) with a tight `viewBox`, so the shell fits the drawing
  itself into the box, like SF Symbols. Names follow SF Symbols, so the set drops into the existing code.
- **Where they're looked up.** `$SPHERE_SYMBOLS`, then `./data/symbols`, then `<exe>/../data/symbols`, then
  `share/sphereos/symbols` (installed by CMake).
  - The set is used even with `--no-icons`.
  - A name it doesn't have falls back to the personal `icons/` set, then to the procedural glyph.
- **Changing them.** The SVGs are generated: edit `tools/symbols/symbols.py`, then run:
  - `python3 tools/symbols/symbols.py` to write `data/symbols/`;
  - `python3 tools/symbols/sheet.py data/symbols screenshots/symbols.png 14 --dark` for the sheet above.

## Build

Dependencies (Debian/Ubuntu): `libwayland-dev wayland-protocols libegl-dev libgles-dev libfreetype-dev
libfontconfig-dev libxkbcommon-dev libpng-dev libgdk-pixbuf-2.0-dev libharfbuzz-dev libglib2.0-dev libpulse-dev
cmake ninja-build weston`.
Yoga is taken from the system (`libyoga-dev`) if present, otherwise fetched from GitHub (v3.2.1).

```bash
cmake -S . -B build -G Ninja && cmake --build build
```

### Fonts

The UI font is [Inter](https://fonts.google.com/specimen/Inter), with
[Google Sans](https://fonts.google.com/specimen/Google+Sans) for Thai and
[Noto Sans CJK](https://fonts.google.com/noto/specimen/Noto+Sans+SC) for Chinese, Japanese and Korean, all
from Google Fonts under the SIL Open Font License. They aren't kept in the repository:

```bash
scripts/get-fonts.sh               # Inter + Google Sans (about 6 MB) -> data/fonts/ (git-ignored)
sudo apt install fonts-noto-cjk    # Noto Sans CJK, if your system doesn't have it
sudo apt install fonts-noto-color-emoji   # colour emoji, if your system doesn't have them
```

The apps add `$SPHERE_FONTS`, `./data/fonts`, `<exe>/../data/fonts` or `share/sphereos/fonts` to fontconfig for
themselves; nothing is installed system-wide. `scripts/install.sh` copies `data/fonts/` along.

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
  cursor theme) and starts it: sphere-compositor when it was built (window animations, blur), else labwc,
  else Weston; if sphere-compositor fails at start the session goes on with labwc.
  `~/.config/sphereos/session.conf` can pick one: `SPHEREOS_COMPOSITOR=labwc` (or `weston`, `sphere`).
- On labwc, `sphere-shell` runs as layer-shell panels and sees every app's windows
  (wlr-foreign-toplevel): running apps appear in the Dock, and the menu bar shows the active app's menus:
  - GTK 3 / GTK 4 apps that export their actions or menu bar on D-Bus (org.gtk.Actions / org.gtk.Menus:
    Text Editor, Nautilus, Terminal...): About, Settings, New Window, Keyboard Shortcuts, their own menus.
  - Qt and KDE apps (VLC, qBittorrent, Kate...), and Chromium / Electron apps running on X11: their whole
    menu bar (com.canonical.dbusmenu, with check marks and shortcuts), through the
    `com.canonical.AppMenu.Registrar` the shell provides; the app hides its in-window menu bar. The
    registration's window id means nothing on Wayland, so a menu goes to the active window whose app it
    belongs to (by the registering process: its desktop file, executable, command).
  - On sphere-compositor, Wayland-native Chrome, Brave and other Chromium browsers show their whole menu
    bar: File, Edit, View, History, Tools, Profiles and Help. These apps announce their dbusmenu with KDE's
    `org_kde_kwin_appmenu` protocol (`protocols/kde-appmenu.xml`, from plasma-wayland-protocols). The
    compositor lists each window's service, path and pid in
    `$XDG_RUNTIME_DIR/sphere-compositor-<display>.appmenus`, and the shell matches them to the active
    window by process. Electron apps and Firefox use the same protocol. Firefox needs
    `widget.gtk.global-menu.enabled` and `widget.gtk.global-menu.wayland.enabled` in about:config.
  - On labwc, Electron apps export menus only on X11: `SPHEREOS_ELECTRON_MENUS=1` in
    `~/.config/sphereos/session.conf` runs them under XWayland (menus in the menu bar, but blurry at
    fractional scales).
  - Every app gets the app menu (Hide, Hide Others, Quit), File > Close Window and the Window menu, which act
    through the compositor.
  - File also lists the desktop entry's actions. For Claude these are New Chat and New Claude Code Session;
    other apps get New Window, New Private Window and so on.
  - Apps that export no menus still get a working Edit menu and View menu on sphere-compositor. Examples
    are GTK 4 apps without a menu bar. The two menus hold:
    - Edit: Undo, Redo, Cut, Copy, Paste, Select All, Find.
    - View: Zoom In, Zoom Out, Actual Size, Full Screen, and Reload for Electron / Chromium.

    The compositor types each item's usual shortcut into the window: `key ctrl+c` on its control FIFO,
    `$XDG_RUNTIME_DIR/sphere-compositor-<display>.ctl`.
  - `sphere-shell --send menu-item MENU ITEM` picks an item of the active app's menu bar (scripting, tests).
- Password prompts: the shell is the session's polkit authentication agent (apps asking for administrator
  rights: `pkexec`, Software, Disks...) and `SUDO_ASKPASS` points at `sphereos-askpass`, so `sudo -A ...`
  asks in the same dialog.
- Displays (labwc): `sphere-displays` sets up the screens through wlr-output-management at login and
  whenever System Settings > Displays changes something (applied right away, fractional scales such as
  150 %); screens never changed there keep GNOME's scale from `~/.config/monitors.xml`. Settings are in
  `~/.config/sphereos/displays.conf` (delete it to go back to the defaults). The file also keeps the main
  display (`main=yes`), positions (`pos=X,Y`; screens without one go side by side, the main display
  first) and screens turned off (`enabled=no`, never the last one). On Weston the same file is
  used at the next login, with whole-number scales. Built-in panels also get the common smaller sizes
  (scaled up by the GPU), as on GNOME.
- Other apps' windows look like SphereOS's: titlebars labwc draws (Qt, X11 apps) use the SphereOS
  labwc theme, and GTK 3 / GTK 4 / libadwaita apps get the SphereOS GTK theme (`GTK_THEME`), which turns
  their window buttons into traffic lights on the left (light and dark follow the app). The button order
  is GNOME's `button-layout` setting, given for this session only by a dconf layer under your own
  settings (`DCONF_PROFILE`), so GNOME keeps its layout. Chrome, Brave and other Chromium browsers get the same
  traffic lights when their theme is GTK (Settings > Appearance > Theme / Mode: GTK); with their Classic or
  custom-colour themes they draw their own buttons ("Use system title bar and borders" gives them the
  labwc titlebar instead). Firefox and Electron apps draw their own titlebars.
  `SPHEREOS_WINDOW_STYLE=app` in `~/.config/sphereos/session.conf` leaves apps as they are.
- **sphere-compositor** (the default): SphereOS's own compositor (wlroots 0.19), built when
  `libwlroots-0.19-dev libinput-dev libseat-dev` are installed (`scripts/install.sh` says when it can't
  be). `SPHEREOS_COMPOSITOR=labwc` in `~/.config/sphereos/session.conf` uses labwc instead (log out and in).
  It draws Golden Gate frames (traffic lights, title, rounded top corners, soft shadow) for apps that let
  the compositor decorate them (Qt/KDE apps, X11 apps, others that ask for server-side decorations), and puts traffic
  lights over the buttons of apps that draw their own titlebar when `share/sphereos/window-rules` (or
  `~/.config/sphereos/window-rules`, read first) has a line for them: the colour under the lights is read
  from the app's own pixels. Clicks: red closes, yellow minimises, green goes full screen (Option-click or
  a double-click on the titlebar zooms). Same keys as labwc; Super-drag moves any window. Everything the
  shell needs is there (layer-shell, foreign-toplevel, activation, screencopy, output management, Xwayland).
  **Real glass**: it implements ext-background-effect-v1, so the Dock, menus, Control Center, Launchpad and
  the sidebars of SphereOS apps show the live windows behind them blurred (not a blur of the wallpaper, as
  on labwc). Tuning: `SPHERE_BLUR_SIGMA` (logical px, default 14; 0 turns it off),
  `SPHERE_BLUR_SATURATION` (default 1.6); `SPHERE_SEE_THROUGH=0` makes the shell draw its old wallpaper glass.
  **Window animations** (WacOS / macOS timings): windows grow in when they open, shrink and fade when they
  close, glide when zoomed, full-screened or snapped, and **genie** into their own new tile by the Trash
  when minimised (or into the app's icon, see the Dock; the shell tells the compositor where each is) and back out when restored, with **motion blur** along
  the way (`SPHERE_MOTION_BLUR=0` turns that off). With GLES2 the genie is drawn as a smooth mesh with
  anti-aliased sides instead of stepped strips (`SPHERE_GENIE_MESH=0` brings the strips back). `SPHERE_REDUCE_MOTION=1` turns them off;
  `SPHERE_ANIM_SLOW=10` plays them ten times slower.
  Opening windows come into focus as they grow in, and closing ones go out of focus as they shrink.
  **Several screens**: each screen is set up from `~/.config/sphereos/displays.conf` the moment it is
  plugged in (mode, scale, rotation; `pos=X,Y` places it, `enabled=no` turns it off; without a saved
  scale it follows the screen's density: 2x from ~190 dpi). The menu bar, Dock and popups sit on the
  **main display** (System Settings > Displays > Use as: Main display, saved as `main=yes`; otherwise
  the built-in panel, else the first screen) and move with it; every other screen gets its own
  wallpaper. New windows open on the screen under the pointer. When a screen is unplugged or turned off,
  its windows move to the main display at the same place in the work area (zoomed and full-screen
  ones stay so), and windows follow a screen that is moved. Super+Shift+Left / Right / Up / Down moves the
  active window to the screen on that side, Ctrl+Super+Shift+Right to the next one. Mission Control
  lays out each screen's windows on that screen.
  **Lite graphics** (GPUs that can't keep up): wlroots' GLES2 renderer on EGL, with no backdrop blur and no
  motion blur in the compositor, and no Gaussian passes in the shell and apps, whose glass becomes flat
  frosted panels. The compositor picks it at start for software rendering (llvmpipe...), GPUs without
  OpenGL ES 3 or tiny texture limits, and at run time when the blur costs more than
  `SPHERE_BLUR_BUDGET_MS` (default 8 ms) in most measured frames; it then tells running apps (blur
  capabilities go to none) and remembers the GPU in `~/.cache/sphereos/graphics-lite` for the next login
  (delete it to measure again). `SPHERE_GRAPHICS=lite` in `~/.config/sphereos/session.conf` forces it,
  `SPHERE_GRAPHICS=full` keeps blur on whatever it costs.
  Not yet: Night Shift (gamma works), a lock screen, rounded bottom corners, mirroring, an arrangement view in Settings.
  Try it in a window first: `/opt/sphereos/bin/sphere-compositor -s /opt/sphereos/bin/sphere-terminal`.
- `sphere-screenshot [FILE]` saves the screen (wlr-screencopy) to `~/Pictures/Screenshots`.
- Keys (labwc): Super = Launchpad, Alt+Space = Spotlight (Super+Space stays the keyboard layout switch), F3 / Ctrl+Up = Mission Control, Alt+Tab, Super+W close,
  Super+M minimise, Super+Up/Left/Right zoom/tile, Super+T Terminal, Super+E Files, volume and
  brightness keys, Print or Super+Shift+3 / 4 / 5 for a screenshot. Shortcuts follow the first keyboard
  layout, so they work the same while typing Thai.
- Screenshots go to Pictures/Screenshots. The screen flashes and a notification says so; click it to open
  the picture.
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
Terminal: see [Terminal](#terminal) (Ctrl goes to the program there). Shell: `Esc` closes menus, `Ctrl+Q` quits when fullscreen.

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
src/compositor/     sphere-compositor (wlroots scene graph): output.cpp screens / layer-shell / output management,
                    view.cpp windows / Xwayland / focus / foreign-toplevel, input.cpp seat / move / resize / keys,
                    deco.cpp Golden Gate frames, shadows, traffic lights over apps' own buttons (window-rules)
                    blur.cpp backdrop blur under glass surfaces (ext-background-effect-v1, GLES passes),
                    anim.cpp open / close / zoom / genie animations on snapshots
tools/symbols/      SphereOS Symbols generator (symbols.py -> data/symbols/*.svg) and contact sheet (sheet.py)
data/symbols/       SphereOS Symbols, the UI glyph set (generated, installed to share/sphereos/symbols)
tools/headless/     headless tests: lab-shot.sh (private labwc + shell + an app), comp-shot.sh (the same on
                    sphere-compositor; ACTIONS with sphere-vinput for pointer / keys, SIZE=1440x900),
                    readme-shots.sh (the README's screenshots), lights.py
themes/SphereOS/    window style for other apps: labwc theme (traffic-light SVGs), GTK 3 / GTK 4 CSS
src/apps/           sphere-files, sphere-terminal, sphere-settings, sphere-activity (Activity Monitor)
scripts/            headless / nested / fullscreen runners, install.sh / uninstall.sh
session/            login-session launcher (sphereos-session), Weston shell wrapper, session entry
po/                 translations: po/th/*.po (Thai), built in (cmake/EmbedCatalogs.cmake)
tools/i18n/         extract.py: finds untranslated text
docs/               design notes (compositor plan, i18n.md: translation rules and Thai glossary)
```

## License

SphereDesktop is free software under the **GNU General Public License v3.0**: you may redistribute and
modify it under the terms of the GPL, version 3 (see [LICENSE](LICENSE)). It comes with no warranty.
The SphereOS Symbols (`data/symbols/`, `tools/symbols/`) are part of SphereDesktop and under the same license.

Vendored and fetched pieces keep their own licenses, all compatible with the GPL-3.0:
- **`protocols/`** (Wayland protocol XML):
  - `wlr-*`, `weston-desktop-shell.xml` and `virtual-keyboard-unstable-v1.xml` are under MIT-style licenses.
  - `kde-appmenu.xml`, from plasma-wayland-protocols, is under the LGPL-2.1-or-later.
  - Each file carries its own notice.
- **Yoga**, when CMake fetches it, is under the MIT license.

The wallpapers in `data/wallpapers/` are photos under Creative Commons licenses (CC BY 3.0, CC BY-SA 4.0),
not the GPL; see [data/wallpapers/CREDITS.md](data/wallpapers/CREDITS.md) for each author and license.

The fonts fetched by `scripts/get-fonts.sh` (Inter, Google Sans) are under the SIL Open Font License 1.1;
their license texts are saved next to them. "Google Sans" is a trademark of Google LLC.

`icons/` and `wallpapers/` are local, personal-use copies. They are git-ignored, not part of SphereDesktop
and not covered by this license.
