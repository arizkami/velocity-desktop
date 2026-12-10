# WacOS behaviours to port (survey, December 2026)

What `~/DevProject/WacOS` does that SphereOS does not (yet). Paths: `rs/` = `WacOS/rust-teste/`,
shell files are under `rs/shell/src/`. "Side" says who has to do it here: **shell** (a layer-shell
client), **comp** (sphere-compositor: needs window textures / positions / input grabs), or **app**.

## 0. Motion vocabulary first (`anim.rs`)

Everything below uses it. **Ported** to `src/sphere/motion.h` (header-only, shared by shell, apps and
compositor); the shell's own panels still use their old `easeOut` and can move to `panelIn/panelOut`.
- Curves: `ease` cubic-bezier(.25,.1,.25,1), `ease_in_out` (.42,0,.58,1), `ease_out` (0,0,.58,1).
- Spring(response, damping), SwiftUI-style; default (.55, .825).
- `panel_in`: fade 180 ms + scale .96→1 on spring (.30,.78) (Tahoe: fade 80 ms, .98→1 out-expo 300 ms).
  `panel_out`: 150 ms back to .96. Reduce Motion turns moves/scales into short fades.
- Animate on real elapsed time per display frame, never "x % per tick"; never block on exit animations.

## 1. Windows (comp)

| Behaviour | Numbers | Here |
|---|---|---|
| **Genie** minimise / restore into the Dock slot | 0.58 s `ease`, ≤120 strips, funnel over p 0–.35, strip stagger `.05+(1-v)·.35` (`genio.rs`) | **done** (anim.cpp) |
| Open: grow .94→1 + fade | 180 ms cubic-out (Tahoe .985→1, spring .20/.54) (`abrir.rs`) | **done** |
| Close: shrink 5 % + fade | 180 ms (Tahoe 98 %, 210 ms) (`ampliar.rs`) | **done** (200 ms) |
| Zoom / move glide old rect → new | move .30 s ease-in-out, maximise .24 s (`ampliar.rs`) | **done** (260 ms, also snap / full screen) |
| Drag-to-edge snapping: half / quarter / fill, translucent preview | edge 12 px, corner 15 % (72–160 px); preview r14, fill .26, fade 90 ms (`encaixe.rs`) | partial (Super+←/→) |
| Green-button tiling menu on hover | 264×218 panel, 54×44 cells (`verde.rs`) | missing |
| Mission Control with live thumbnails + Spaces bar, drag window to a space | spring .40/.92, close .24 s (`missioncontrol.rs`) | partial (static, own apps) |
| Spaces / virtual desktops | zoom 320 ms (`espacos.rs`, `mesas.rs`) | missing |
| Stage Manager | strip 190, thumbs 138×92 (`palco.rs`) | missing |
| Click wallpaper → show desktop (windows slide to edges, 40 px peek) | spring .42/.95 (`revelar.rs`) | missing |
| Windows released past the work area slide back | 180 ms (`limites.rs`) | missing |
| Shake to find cursor | path > 4× diagonal in .7 s, cursor 4×→6× (`ponteiro.rs`) | missing |
| Hot corners | 120 ms dwell in a 2 px corner, off in fullscreen (`cantos.rs`) | missing |
| Cmd+Tab switcher with icons, Q quits, H hides | (`seletor.rs`) | missing (no UI) |
| Window shadow / outline / corners (Tahoe) | active σ20 α.69/.43 dy17, inactive σ15 α.62/.42 dy10; outline black .55/.22 + inner white .16; radius 16 squircle | compositor: σ≈13, r10 circular |
| Traffic lights | r7, first centre 16, pitch 23; inactive white .22 / black .18; ring black .12 | pitch 22, centre 19 |

## 2. Dock (shell; previews need comp)

- Magnification cos² over 2.6 slots (3.5 Tahoe), 48 → 128 px, τ .05 s; separator scales too. *Here: 1.6×.*
- Bounce: parabolic hop `4u(1-u)`, 620 ms period; launch ≤8 s, attention 1.86 s, badge +1 one nudge. *Here: |sin| 1 s.*
- Slot in/out 300 ms; drag off → "poof" (7 smoke balls, 420 ms); drag to reorder with live gap.
- Auto-hide (and smart hide only when the focused window covers it), reveal .32 s.
- Minimised windows as live thumbnails right of the divider; hover previews of an app's windows (250 ms).
- Downloads stack: fan / grid / list; jump lists (desktop Actions, recent files, media).

## 3. Menu bar and system UI (shell)

- **Dynamic Island** (`ilha*.rs`, 8k lines): notch or pill; modes Peek > HUD > Open > Media > Timer;
  springs open .5/.64, close .42/.86; HUDs for volume/brightness/Caps/"Copied"/battery; notification peeks;
  media art + 4 tinted bars + 48-band FFT; tabs Home / Timer / Clipboard / Shelf / Stats; camera-mic dot.
- Control Center (Tahoe): every module a glass tile in a 4-column grid, expands in place (spring .22/.92),
  Edit Controls gallery, sliders with a stretchy lens knob. *Here: fixed panel, 2 sliders.*
- Notification banners: stack of 3, 5 s (hover +1.5 s), re-flow τ 70 ms; Notification Center groups per app with
  stacked cards and widgets. *Here: one banner, flat history.*
- Menus: fade-out 150 ms, chosen item blinks (70 ms off), submenus after 200 ms, scroll arrows, glass capsule
  behind the open title. Menu bar auto-hide (120 ms reveal / 400 ms hide) and hide in fullscreen.
- Lock screen: big clock with wallpaper through the digits, shake on wrong password (15 px, 3.5 osc, 520 ms).
  **comp** first: ext-session-lock-v1.
- Boot splash with real readiness bar; Quick Note corner tile; tooltips after .7 s; What's New pager;
  lyrics next to the clock; StatusNotifierItem tray icons.

## 4. Apps and search

- **Spotlight** with own file index (`spotlight.rs`, `indice.rs`): grouped results, inline calculator, ~200
  settings tasks, modes Apps / Files / Actions / Clipboard, Quick Look on a result. *Here: Launchpad filter only.*
- **Quick Look** on Space (images, PDF, text, audio/video, Office). Missing.
- Finder: Columns, Gallery, Cover Flow; tags (Linux: xattr `user.xdg.tags`); spring-loaded folders; Get Info;
  tabs; Go to Folder; open/save panel (Linux: xdg-desktop-portal FileChooser backend); Put Back.
  *sphere-files: icons + list, cannot open files yet.*
- Other apps: Notes (Math Notes), Preview with Markup, Screenshot ⇧⌘3/4/5 with window-with-shadow capture,
  Calculator (RPN), Activity Monitor with memory pressure, Calendar, Reminders, Clock, Weather, Music, Time Machine
  "galaxy" restore view. Terminal in WacOS has a real PTY (sphere-terminal does not).
- System behaviours: memory pressure → Force Quit in memory mode; App Nap; Game Mode (turns glass and hooks off
  for fullscreen games); everything the shell changes is logged and undone on exit.

## 5. Glass (done in this pass)

WacOS captures the live windows behind each glass panel; SphereOS blurred only the wallpaper ("Mica").
sphere-compositor now implements ext-background-effect-v1 (`src/compositor/blur.cpp`); materials still to align
with WacOS's table: menu clear (.10,.10,.11 @.24, σ4) / frosted (.13 @.62, σ18), dock (.28 @.39 dark, .56 @.39 light),
Control Center .29 @.31, Spotlight .148 @.81 σ10, HUD .12 @.45 σ16, alerts .15 @.62 σ30. Saturation 1.8.

## Suggested order

1. Motion library (curves, springs, panel_in/out) in libsphere.
2. Shell-only: Dock numbers (magnification, bounce, poof, reorder, auto-hide), menu polish, banner stack,
   Tahoe Control Center, Island + HUDs.
3. Compositor groundwork: per-view transform / opacity / texture snapshot → open / close / zoom animations,
   genie, snapping preview, live Mission Control, Dock previews, hot corners, shake-to-find, lock screen.
4. Apps: Quick Look + Spotlight index, then Finder views.
