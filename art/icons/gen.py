#!/usr/bin/env python3
"""SphereOS icon set generator (original artwork, no third-party assets).

Style: an Apple-like continuous-corner tile on the macOS grid, GNOME's simple
geometric glyphs and bottom "thickness" ledge, and liquid glass: glyphs are
lit glass (specular top edge, soft tinted shadow), tiles have a specular rim.

    python3 art/icons/gen.py            -> art/icons/out/{apps,places,mimetypes,symbols}/*.svg
                                           art/icons/out/preview.html

Every app icon comes in three appearances: default (colour tile, white glass
glyph), dark (dark tile, glyph in the app's colour) and clear (see-through
tile and glyph, for glass docks).
"""
import math
import os

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "out")

# ---------------------------------------------------------------- geometry
C = 256            # canvas 512, tile 412 wide (80.5 %, the macOS grid)
H = 206


def squircle(cx=C, cy=C, h=H, n=5.0, pts=144):
    d = []
    for i in range(pts):
        t = 2 * math.pi * i / pts
        c, s = math.cos(t), math.sin(t)
        x = cx + h * math.copysign(abs(c) ** (2 / n), c)
        y = cy + h * math.copysign(abs(s) ** (2 / n), s)
        d.append(f"{x:.2f},{y:.2f}")
    return "M" + " L".join(d) + "Z"


TILE = squircle()
LEDGE = squircle(cy=C + 9)


def rrect(x, y, w, h, r):
    return f'M{x+r},{y}H{x+w-r}A{r},{r} 0 0 1 {x+w},{y+r}V{y+h-r}A{r},{r} 0 0 1 {x+w-r},{y+h}H{x+r}A{r},{r} 0 0 1 {x},{y+h-r}V{y+r}A{r},{r} 0 0 1 {x+r},{y}Z'


def mix(a, b, t):
    pa = [int(a[i:i + 2], 16) for i in (1, 3, 5)]
    pb = [int(b[i:i + 2], 16) for i in (1, 3, 5)]
    return "#" + "".join(f"{round(x + (y - x) * t):02x}" for x, y in zip(pa, pb))


# ---------------------------------------------------------------- tile + glass
def defs(top, bot, mode):
    """Gradients and filters shared by one icon. 'M' = main glass fill."""
    deep = mix(bot, "#000000", 0.45)
    if mode == "dark":
        g1, g2 = mix(top, "#ffffff", 0.25), top
        t1, t2 = "#3a3a3e", "#1c1c1f"
    elif mode == "clear":
        g1, g2 = "#ffffff", "#e9eef7"
        t1, t2 = "#ffffff", "#ffffff"
    else:
        g1, g2 = "#ffffff", mix("#ffffff", top, 0.16)
        t1, t2 = top, bot
    clear = mode == "clear"
    return f'''
  <linearGradient id="tile" x1="0" y1="0" x2="0" y2="1">
    <stop offset="0" stop-color="{t1}" stop-opacity="{0.30 if clear else 1}"/>
    <stop offset="1" stop-color="{t2}" stop-opacity="{0.12 if clear else 1}"/>
  </linearGradient>
  <radialGradient id="glow" cx="0.28" cy="0.12" r="0.9">
    <stop offset="0" stop-color="#fff" stop-opacity="{0.22 if mode != 'dark' else 0.08}"/>
    <stop offset="0.6" stop-color="#fff" stop-opacity="0"/>
  </radialGradient>
  <radialGradient id="sheen" cx="0.5" cy="0.15" r="0.6">
    <stop offset="0" stop-color="#fff" stop-opacity="{0.22 if clear else 0.16}"/>
    <stop offset="1" stop-color="#fff" stop-opacity="0"/>
  </radialGradient>
  <linearGradient id="rim" x1="0" y1="0" x2="1" y2="1">
    <stop offset="0" stop-color="#fff" stop-opacity="{0.95 if clear else 0.75}"/>
    <stop offset="0.35" stop-color="#fff" stop-opacity="0.10"/>
    <stop offset="0.7" stop-color="#fff" stop-opacity="0.06"/>
    <stop offset="1" stop-color="#fff" stop-opacity="{0.70 if clear else 0.40}"/>
  </linearGradient>
  <linearGradient id="M" x1="0" y1="0" x2="0" y2="1">
    <stop offset="0" stop-color="{g1}" stop-opacity="{0.92 if clear else 1}"/>
    <stop offset="1" stop-color="{g2}" stop-opacity="{0.70 if clear else 1}"/>
  </linearGradient>
  <filter id="shadow" x="-20%" y="-20%" width="140%" height="150%">
    <feDropShadow dx="0" dy="10" stdDeviation="11" flood-color="#000" flood-opacity="{0.18 if clear else 0.30}"/>
  </filter>
  <filter id="glass" x="-20%" y="-20%" width="140%" height="150%">
    <feGaussianBlur in="SourceAlpha" stdDeviation="2" result="b"/>
    <feOffset in="b" dy="3" result="o"/>
    <feComposite in="SourceAlpha" in2="o" operator="out" result="edge"/>
    <feFlood flood-color="#fff" flood-opacity="{0.55 if mode == 'dark' else 0.95}"/>
    <feComposite in2="edge" operator="in" result="hl"/>
    <feOffset in="b" dy="-3" result="o2"/>
    <feComposite in="SourceAlpha" in2="o2" operator="out" result="edge2"/>
    <feFlood flood-color="{deep}" flood-opacity="{0.18 if mode != 'clear' else 0.10}"/>
    <feComposite in2="edge2" operator="in" result="lo"/>
    <feOffset in="SourceAlpha" dy="7" result="d"/>
    <feGaussianBlur in="d" stdDeviation="8" result="db"/>
    <feFlood flood-color="{'#000' if mode == 'dark' else deep}" flood-opacity="{0.45 if mode == 'dark' else 0.32}"/>
    <feComposite in2="db" operator="in" result="ds"/>
    <feMerge><feMergeNode in="ds"/><feMergeNode in="SourceGraphic"/><feMergeNode in="lo"/><feMergeNode in="hl"/></feMerge>
  </filter>
  <clipPath id="clip"><path d="{TILE}"/></clipPath>'''


def tile_svg(top, bot, glyph, mode="default", extra_defs=""):
    ledge = mix(bot, "#000000", 0.35) if mode == "default" else ("#0c0c0e" if mode == "dark" else "#ffffff")
    ledge_op = 1 if mode != "clear" else 0.10
    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 512 512" width="512" height="512">
<defs>{defs(top, bot, mode)}{extra_defs}
</defs>
<g filter="url(#shadow)">
  <path d="{LEDGE}" fill="{ledge}" fill-opacity="{ledge_op}"/>
  <path d="{TILE}" fill="url(#tile)"/>
</g>
<path d="{TILE}" fill="url(#glow)"/>
<g clip-path="url(#clip)"><ellipse cx="200" cy="30" rx="340" ry="190" fill="url(#sheen)"/></g>
<g filter="url(#glass)">{glyph}</g>
<path d="{TILE}" fill="none" stroke="url(#rim)" stroke-width="3.5"/>
<path d="{squircle(h=H + 1.5)}" fill="none" stroke="#000" stroke-opacity="{0.10 if mode != 'clear' else 0.06}" stroke-width="1.5"/>
</svg>
'''


# accent helpers: in clear mode colours turn into tinted glass
def A(col, mode, op=1.0):
    if mode == "clear":
        return f'fill="{col}" fill-opacity="{0.55 * op:.2f}"'
    return f'fill="{col}" fill-opacity="{op}"'


M = 'fill="url(#M)"'


# ---------------------------------------------------------------- app glyphs
def g_files(m):
    return f'''
  <path d="M112,170 a22,22 0 0 1 22,-22 h82 a16,16 0 0 1 11,5 l23,23 h128 a22,22 0 0 1 22,22 v150 a22,22 0 0 1 -22,22 h-244 a22,22 0 0 1 -22,-22z" {A("#0b3d91", m, 0.40)}/>
  <path d="M104,222 a22,22 0 0 1 22,-22 h260 a22,22 0 0 1 22,22 v134 a26,26 0 0 1 -26,26 h-252 a26,26 0 0 1 -26,-26z" {M}/>
  <circle cx="256" cy="290" r="50" {A("#2f7cf6", m)}/>
  <ellipse cx="256" cy="290" rx="92" ry="26" fill="none" stroke="#2f7cf6" stroke-width="10" stroke-opacity="{0.55 if m == 'clear' else 0.95}" transform="rotate(-16 256 290)"/>
  <path d="M206,290 a50,50 0 0 0 100,0" fill="#000" fill-opacity="0.12"/>
  <ellipse cx="240" cy="270" rx="16" ry="11" fill="#fff" fill-opacity="0.75" transform="rotate(-30 240 270)"/>'''


def g_launchpad(m):
    cols = ["#ff5f57", "#febc2e", "#28c840", "#0a84ff", "#bf5af2", "#ff9f0a", "#64d2ff", "#ff375f", "#30d158"]
    s = ""
    for i, c in enumerate(cols):
        x, y = 128 + (i % 3) * 92, 128 + (i // 3) * 92
        s += f'<path d="{rrect(x, y, 72, 72, 22)}" {A(c, m)}/>'
    return s


def g_browser(m):
    return f'''
  <circle cx="256" cy="256" r="118" {M}/>
  <g fill="none" stroke="#1673e6" stroke-opacity="{0.45 if m != 'clear' else 0.35}" stroke-width="7">
    <ellipse cx="256" cy="256" rx="52" ry="118"/><path d="M138,256H374 M152,200H360 M152,312H360"/>
  </g>
  <ellipse cx="256" cy="256" rx="170" ry="52" fill="none" stroke="#fff" stroke-width="12" stroke-opacity="0.9" transform="rotate(-24 256 256)"/>
  <circle cx="400" cy="190" r="20" {A("#ffd60a", m)}/>'''


def g_mail(m):
    return f'''
  <path d="{rrect(112, 156, 288, 200, 30)}" {M}/>
  <path d="M120,176 L256,276 L392,176" fill="none" stroke="#1a6fe0" stroke-opacity="0.55" stroke-width="12" stroke-linejoin="round" stroke-linecap="round"/>
  <path d="M124,342 L214,262 M388,342 L298,262" fill="none" stroke="#1a6fe0" stroke-opacity="0.25" stroke-width="8" stroke-linecap="round"/>'''


def g_maps(m):
    return f'''
  <path d="M110,160 L196,128 L316,166 L402,134 V352 L316,384 L196,346 L110,378Z" {M}/>
  <path d="M196,128 V346 M316,166 V384" stroke="#000" stroke-opacity="0.10" stroke-width="5"/>
  <path d="M110,300 C180,280 220,330 290,290 S380,230 402,240" fill="none" {'stroke="#ff9f0a"'} stroke-opacity="{0.6 if m == 'clear' else 1}" stroke-width="14" stroke-linecap="round"/>
  <path d="M300,250 c-36,0 -56,-26 -56,-54 a56,56 0 0 1 112,0 c0,28 -20,54 -56,54z M300,250 l-18,26 h36z" {A("#ff3b30", m)}/>
  <circle cx="300" cy="196" r="20" fill="#fff" fill-opacity="0.9"/>'''


def g_photos(m):
    return f'''
  <path d="{rrect(110, 128, 292, 256, 36)}" {M}/>
  <circle cx="320" cy="200" r="34" {A("#ffcc00", m)}/>
  <path d="M110,330 L196,240 L268,318 L310,276 L402,358 V348 a36,36 0 0 1 -36,36 H146 a36,36 0 0 1 -36,-36z" {A("#ff6a3d", m, 0.85)}/>
  <path d="M150,384 L250,286 L350,384z" {A("#d6336c", m, 0.75)}/>'''


def g_calendar(m):
    dots = "".join(f'<circle cx="{168 + (i % 5) * 44}" cy="{258 + (i // 5) * 40}" r="9" fill="#000" fill-opacity="0.14"/>' for i in range(15) if i != 8)
    return f'''
  <path d="{rrect(116, 126, 280, 266, 34)}" {M}/>
  <path d="M116,160 a34,34 0 0 1 34,-34 h212 a34,34 0 0 1 34,34 v52 H116z" {A("#ff453a", m)}/>
  <rect x="170" y="104" width="20" height="56" rx="10" fill="#fff" fill-opacity="0.95"/>
  <rect x="322" y="104" width="20" height="56" rx="10" fill="#fff" fill-opacity="0.95"/>
  {dots}
  <circle cx="300" cy="298" r="24" {A("#ff453a", m)}/>'''


def g_notes(m):
    lines = "".join(f'<rect x="160" y="{214 + i * 40}" width="{190 - (i == 3) * 70}" height="10" rx="5" fill="#a07a00" fill-opacity="0.35"/>' for i in range(4))
    return f'''
  <path d="{rrect(126, 116, 260, 290, 30)}" {M}/>
  <path d="M126,146 a30,30 0 0 1 30,-30 h200 a30,30 0 0 1 30,30 v30 H126z" {A("#ffd60a", m)}/>
  {lines}
  <path d="M330,350 L392,232 L416,246 L356,364 L326,376z" {A("#ff9f0a", m)}/>'''


def g_music(m):
    return f'''
  <path d="M206,140 L370,108 V316 a46,38 0 1 1 -28,-35 V172 L234,194 V346 a46,38 0 1 1 -28,-35z" {M}/>'''


def g_terminal(m):
    return f'''
  <path d="{rrect(104, 132, 304, 248, 30)}" fill="#000" fill-opacity="{0.35 if m != 'clear' else 0.15}"/>
  <path d="M152,206 L214,252 L152,298" fill="none" stroke="#fff" stroke-width="22" stroke-linecap="round" stroke-linejoin="round"/>
  <rect x="236" y="290" width="112" height="22" rx="11" {A("#30d158", m)}/>'''


def gear(cx, cy, r1, r2, teeth):
    """Gear outline: trapezoid teeth (wide at the root, narrower at the tip)."""
    step = 2 * math.pi / teeth
    d = []
    for i in range(teeth):
        a = i * step
        for rr, da in ((r1, -0.30), (r2, -0.18), (r2, 0.18), (r1, 0.30)):
            d.append(f"{cx + rr * math.cos(a + da * step):.1f},{cy + rr * math.sin(a + da * step):.1f}")
    return "M" + " L".join(d) + "Z"


def g_settings(m):
    return f'''
  <path d="{gear(256, 256, 120, 150, 12)} M256,194 a62,62 0 1 0 0.1,0z" {M} fill-rule="evenodd" stroke="url(#M)" stroke-width="10" stroke-linejoin="round"/>
  <circle cx="256" cy="256" r="34" {A("#8e8e93", m)}/>'''


def g_mission(m):
    return f'''
  <path d="{rrect(184, 118, 144, 100, 18)}" {M}/>
  <path d="{rrect(104, 238, 144, 110, 18)}" {M}/>
  <path d="{rrect(264, 238, 144, 110, 18)}" {M}/>
  <path d="{rrect(150, 372, 212, 22, 11)}" fill="#fff" fill-opacity="0.55"/>'''


def g_calculator(m):
    keys = ""
    for i in range(9):
        x, y = 140 + (i % 3) * 64, 214 + (i // 3) * 58
        keys += f'<rect x="{x}" y="{y}" width="50" height="44" rx="14" fill="#fff" fill-opacity="0.9"/>'
    return f'''
  <path d="{rrect(124, 118, 264, 296, 34)}" fill="#000" fill-opacity="{0.25 if m != 'clear' else 0.1}"/>
  <rect x="140" y="138" width="232" height="58" rx="14" fill="#fff" fill-opacity="0.18"/>
  <rect x="300" y="160" width="56" height="16" rx="8" fill="#fff" fill-opacity="0.9"/>
  {keys}
  <rect x="332" y="214" width="40" height="160" rx="14" {A("#ff9f0a", m)}/>'''


def g_clock(m):
    ticks = "".join(f'<rect x="252" y="118" width="8" height="{22 if i % 3 == 0 else 12}" rx="4" fill="#000" fill-opacity="0.30" transform="rotate({i * 30} 256 256)"/>' for i in range(12))
    return f'''
  <circle cx="256" cy="256" r="148" {M}/>
  {ticks}
  <rect x="248" y="170" width="16" height="96" rx="8" fill="#1c1c1e" transform="rotate(-50 256 256)"/>
  <rect x="249" y="146" width="14" height="120" rx="7" fill="#1c1c1e" transform="rotate(62 256 256)"/>
  <rect x="253" y="136" width="6" height="150" rx="3" {A("#ff9f0a", m)} transform="rotate(150 256 256)"/>
  <circle cx="256" cy="256" r="12" {A("#ff9f0a", m)}/>'''


def g_contacts(m):
    return f'''
  <path d="{rrect(122, 110, 268, 292, 34)}" {M}/>
  <circle cx="256" cy="220" r="52" {A("#8a6d4b", m, 0.85)}/>
  <path d="M168,356 c6,-52 44,-80 88,-80 s82,28 88,80z" {A("#8a6d4b", m, 0.85)}/>
  <rect x="100" y="160" width="30" height="22" rx="8" fill="#fff" fill-opacity="0.6"/>
  <rect x="100" y="230" width="30" height="22" rx="8" fill="#fff" fill-opacity="0.6"/>
  <rect x="100" y="300" width="30" height="22" rx="8" fill="#fff" fill-opacity="0.6"/>'''


def g_weather(m):
    return f'''
  <circle cx="206" cy="206" r="72" {A("#ffd60a", m)}/>
  <path d="M176,376 a62,62 0 0 1 -2,-124 a88,88 0 0 1 166,-20 a72,72 0 0 1 14,144z" {M}/>'''


def g_monitor(m):
    return f'''
  <path d="{rrect(104, 130, 304, 252, 30)}" fill="#000" fill-opacity="{0.35 if m != 'clear' else 0.15}"/>
  <path d="M128,290 H190 L218,214 L256,340 L290,250 L310,290 H384" fill="none" stroke="#30d158" stroke-opacity="{0.7 if m == 'clear' else 1}" stroke-width="16" stroke-linecap="round" stroke-linejoin="round"/>
  <path d="M128,180 H384 M128,340 H384" stroke="#fff" stroke-opacity="0.12" stroke-width="4"/>'''


def g_preview(m):
    return f'''
  <path d="{rrect(150, 110, 220, 260, 24)}" {M} transform="rotate(8 260 240)" fill-opacity="0.75"/>
  <path d="{rrect(122, 132, 220, 260, 24)}" {M}/>
  <path d="M138,330 L200,262 L252,320 L282,290 L326,336 V352 a20,20 0 0 1 -20,20 H158 a20,20 0 0 1 -20,-20z" {A("#34c759", m, 0.85)}/>
  <circle cx="290" cy="196" r="22" {A("#ffcc00", m)}/>
  <circle cx="330" cy="318" r="50" fill="#fff" fill-opacity="0.35" stroke="#1c1c1e" stroke-opacity="0.85" stroke-width="14"/>
  <path d="M366,354 L404,392" stroke="#1c1c1e" stroke-opacity="0.85" stroke-width="22" stroke-linecap="round"/>'''


def g_texteditor(m):
    lines = "".join(f'<rect x="172" y="{250 + i * 34}" width="{168 - (i == 3) * 60}" height="10" rx="5" fill="#000" fill-opacity="0.16"/>' for i in range(4))
    return f'''
  <path d="M146,110 h156 l64,64 v204 a24,24 0 0 1 -24,24 h-196 a24,24 0 0 1 -24,-24 v-244 a24,24 0 0 1 24,-24z" {M}/>
  <path d="M302,110 v40 a24,24 0 0 0 24,24 h40z" fill="#000" fill-opacity="0.10"/>
  <text x="172" y="222" font-family="Inter, Cantarell, sans-serif" font-weight="700" font-size="76" {A("#0a84ff", m)}>Aa</text>
  {lines}'''


def g_video(m):
    return f'''
  <path d="{rrect(104, 150, 304, 212, 32)}" {M}/>
  <path d="M104,192 H408 M104,320 H408" stroke="#000" stroke-opacity="0.10" stroke-width="5"/>
  <path d="M230,206 L310,256 L230,306z" {A("#bf5af2", m)} stroke="#bf5af2" stroke-width="16" stroke-linejoin="round"/>'''


def g_store(m):
    return f'''
  <path d="M136,206 L256,150 L376,206 V330 L256,386 L136,330z" {M}/>
  <path d="M136,206 L256,262 L376,206 M256,262 V386" fill="none" stroke="#000" stroke-opacity="0.12" stroke-width="6" stroke-linejoin="round"/>
  <path d="M256,104 v76 m-30,-30 l30,30 l30,-30" fill="none" stroke="#fff" stroke-width="18" stroke-linecap="round" stroke-linejoin="round"/>
  <circle cx="352" cy="140" r="14" {A("#ffd60a", m)}/>'''


def g_backups(m):
    return f'''
  <path d="M256,112 a144,144 0 1 1 -136,96" fill="none" stroke="#fff" stroke-width="24" stroke-linecap="round"/>
  <path d="M96,170 L126,232 L178,186z" {M}/>
  <rect x="180" y="214" width="152" height="108" rx="20" {M}/>
  <circle cx="300" cy="294" r="9" {A("#30d158", m)}/>'''


def g_camera(m):
    return f'''
  <path d="M120,190 a26,26 0 0 1 26,-26 h46 l22,-30 h84 l22,30 h46 a26,26 0 0 1 26,26 v150 a26,26 0 0 1 -26,26 h-220 a26,26 0 0 1 -26,-26z" {M}/>
  <circle cx="256" cy="266" r="72" fill="#1c1c1e" fill-opacity="0.85"/>
  <circle cx="256" cy="266" r="46" {A("#0a84ff", m, 0.9)}/>
  <circle cx="240" cy="250" r="14" fill="#fff" fill-opacity="0.75"/>'''


def g_disks(m):
    return f'''
  <path d="{rrect(110, 150, 292, 212, 34)}" {M}/>
  <rect x="140" y="300" width="164" height="16" rx="8" fill="#000" fill-opacity="0.18"/>
  <circle cx="360" cy="308" r="12" {A("#30d158", m)}/>
  <path d="M110,250 H402" stroke="#000" stroke-opacity="0.08" stroke-width="5"/>'''


def g_help(m):
    return f'''
  <circle cx="256" cy="256" r="140" {M}/>
  <path d="M206,214 a50,50 0 1 1 74,44 c-16,10 -24,18 -24,38" fill="none" stroke="#0a84ff" stroke-opacity="{0.6 if m == 'clear' else 1}" stroke-width="26" stroke-linecap="round"/>
  <circle cx="256" cy="346" r="16" {A("#0a84ff", m)}/>'''


APPS = [
    # file name, label, top colour, bottom colour, glyph
    ("files", "Files", "#5fb0ff", "#1666e0", g_files),
    ("launchpad", "Apps", "#4a4a52", "#26262b", g_launchpad),
    ("browser", "Browser", "#4fd0ff", "#0a6cf0", g_browser),
    ("mail", "Mail", "#64b5ff", "#1a6fe0", g_mail),
    ("maps", "Maps", "#8be07a", "#2aa14a", g_maps),
    ("photos", "Photos", "#ffb36b", "#f0487a", g_photos),
    ("calendar", "Calendar", "#ffffff", "#e4e4ea", g_calendar),
    ("notes", "Notes", "#fff3b0", "#f5cf3b", g_notes),
    ("music", "Music", "#ff6f8e", "#e8274f", g_music),
    ("terminal", "Terminal", "#4a4a52", "#16161a", g_terminal),
    ("settings", "System Settings", "#c7c7cc", "#7c7c84", g_settings),
    ("mission-control", "Mission Control", "#8a7dff", "#4b3ad6", g_mission),
    ("calculator", "Calculator", "#5a5a62", "#2a2a30", g_calculator),
    ("clock", "Clock", "#3a3a40", "#111114", g_clock),
    ("contacts", "Contacts", "#e9d4b4", "#b8956a", g_contacts),
    ("weather", "Weather", "#6ec6ff", "#2a7de1", g_weather),
    ("system-monitor", "Activity Monitor", "#4a4a52", "#16161a", g_monitor),
    ("image-viewer", "Preview", "#7fd1ff", "#2f8cf0", g_preview),
    ("text-editor", "Text Editor", "#f2f4f8", "#c9d2e0", g_texteditor),
    ("video-player", "Videos", "#c48bff", "#7a3ee0", g_video),
    ("software", "Software", "#5ac8fa", "#0a64e0", g_store),
    ("backups", "Backups", "#5fe0b8", "#139a7a", g_backups),
    ("camera", "Camera", "#9a9aa2", "#4a4a52", g_camera),
    ("disks", "Disks", "#b8bcc6", "#6c7280", g_disks),
    ("help", "Help", "#7fbaff", "#2f6fe0", g_help),
]
# white tiles need a coloured glyph even in the default look
LIGHT_TILES = {"calendar", "notes", "text-editor", "contacts", "settings", "disks"}


def app_svg(name, top, bot, glyph, mode):
    if mode == "default" and name in LIGHT_TILES:
        # white glass on a light tile would vanish: glyph glass is a soft grey instead
        svg = tile_svg(top, bot, glyph(mode), mode)
        return svg.replace('<stop offset="1" stop-color="' + mix("#ffffff", top, 0.16) + '"', '<stop offset="1" stop-color="#e8e8ee"', 1)
    return tile_svg(top, bot, glyph(mode), mode)


# ---------------------------------------------------------------- trash (no tile, like a real object)
def trash_svg(full):
    papers = '''
  <path d="M190,150 l40,-50 l60,30 l-20,40z" fill="#fff" fill-opacity="0.95" stroke="#c7c7cc" stroke-width="3"/>
  <path d="M250,140 l70,-40 l30,52 l-50,20z" fill="#f2f2f7" stroke="#c7c7cc" stroke-width="3"/>
  <path d="M170,170 l50,-30 l40,40 z" fill="#e5e5ea"/>''' if full else ""
    ribs = "".join(f'<path d="M{x},196 L{x + (x - 256) * 0.12:.0f},420" stroke="#fff" stroke-opacity="0.45" stroke-width="7" stroke-linecap="round"/>' for x in (196, 236, 276, 316))
    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 512 512" width="512" height="512">
<defs>
  <linearGradient id="bin" x1="0" y1="0" x2="1" y2="0">
    <stop offset="0" stop-color="#dfe6f0" stop-opacity="0.55"/><stop offset="0.5" stop-color="#ffffff" stop-opacity="0.25"/>
    <stop offset="1" stop-color="#c3cddb" stop-opacity="0.6"/>
  </linearGradient>
  <linearGradient id="rimg" x1="0" y1="0" x2="0" y2="1">
    <stop offset="0" stop-color="#fff"/><stop offset="1" stop-color="#d1d6de"/>
  </linearGradient>
  <filter id="sh" x="-20%" y="-20%" width="140%" height="150%"><feDropShadow dx="0" dy="10" stdDeviation="10" flood-opacity="0.28"/></filter>
</defs>
<g filter="url(#sh)">
  <path d="M150,190 L176,430 a26,26 0 0 0 26,24 h108 a26,26 0 0 0 26,-24 L362,190z" fill="url(#bin)" stroke="#fff" stroke-opacity="0.85" stroke-width="4"/>
  {ribs}
  {papers}
  <rect x="134" y="168" width="244" height="34" rx="17" fill="url(#rimg)" stroke="#9aa3b0" stroke-opacity="0.5" stroke-width="2"/>
  <rect x="150" y="172" width="200" height="8" rx="4" fill="#fff" fill-opacity="0.9"/>
</g>
</svg>
'''


# ---------------------------------------------------------------- places (folders)
FOLDER_TOP, FOLDER_BOT = "#7cc2ff", "#2f86f0"


def folder_svg(emblem, top=FOLDER_TOP, bot=FOLDER_BOT):
    back = mix(bot, "#000000", 0.18)
    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 512 512" width="512" height="512">
<defs>
  <linearGradient id="front" x1="0" y1="0" x2="0" y2="1">
    <stop offset="0" stop-color="{top}" stop-opacity="0.92"/><stop offset="1" stop-color="{bot}" stop-opacity="0.96"/>
  </linearGradient>
  <linearGradient id="rim" x1="0" y1="0" x2="1" y2="1">
    <stop offset="0" stop-color="#fff" stop-opacity="0.9"/><stop offset="0.4" stop-color="#fff" stop-opacity="0.15"/>
    <stop offset="1" stop-color="#fff" stop-opacity="0.35"/>
  </linearGradient>
  <filter id="sh" x="-20%" y="-20%" width="140%" height="150%"><feDropShadow dx="0" dy="9" stdDeviation="9" flood-color="#06306e" flood-opacity="0.32"/></filter>
  <filter id="em" x="-20%" y="-20%" width="140%" height="150%">
    <feOffset in="SourceAlpha" dy="-2.5" result="o"/><feComposite in="SourceAlpha" in2="o" operator="out" result="e"/>
    <feFlood flood-color="#05285c" flood-opacity="0.35"/><feComposite in2="e" operator="in" result="d"/>
    <feOffset in="SourceAlpha" dy="2.5" result="o2"/><feComposite in="SourceAlpha" in2="o2" operator="out" result="e2"/>
    <feFlood flood-color="#fff" flood-opacity="0.55"/><feComposite in2="e2" operator="in" result="l"/>
    <feMerge><feMergeNode in="SourceGraphic"/><feMergeNode in="d"/><feMergeNode in="l"/></feMerge>
  </filter>
</defs>
<g filter="url(#sh)">
  <path d="M60,140 a26,26 0 0 1 26,-26 h110 a24,24 0 0 1 17,7 l26,26 h187 a26,26 0 0 1 26,26 v220 a26,26 0 0 1 -26,26 h-340 a26,26 0 0 1 -26,-26z" fill="{back}"/>
  <rect x="84" y="150" width="344" height="80" rx="14" fill="#fff" fill-opacity="0.85"/>
  <path d="M52,214 a26,26 0 0 1 26,-26 h356 a26,26 0 0 1 26,26 v168 a30,30 0 0 1 -30,30 h-348 a30,30 0 0 1 -30,-30z" fill="url(#front)"/>
  <path d="M52,214 a26,26 0 0 1 26,-26 h356 a26,26 0 0 1 26,26 v168 a30,30 0 0 1 -30,30 h-348 a30,30 0 0 1 -30,-30z" fill="none" stroke="url(#rim)" stroke-width="3"/>
</g>
<g filter="url(#em)" fill="{mix(bot, '#000000', 0.38)}" fill-opacity="0.62" stroke="{mix(bot, '#000000', 0.38)}" stroke-opacity="0.62">{emblem}</g>
</svg>
'''


E = {
    "folder": "",
    "folder-documents": '<path d="M222,246 h50 l26,26 v76 a8,8 0 0 1 -8,8 h-68 a8,8 0 0 1 -8,-8 v-94 a8,8 0 0 1 8,-8z" stroke="none"/>',
    "folder-download": '<path d="M256,240 v90 M216,296 l40,40 l40,-40" fill="none" stroke-width="20" stroke-linecap="round" stroke-linejoin="round"/>',
    "user-desktop": '<rect x="196" y="244" width="120" height="80" rx="10" stroke="none"/><rect x="232" y="332" width="48" height="14" rx="5" stroke="none"/>',
    "user-home": '<path d="M256,236 l70,58 h-18 v56 h-36 v-36 h-32 v36 h-36 v-56 h-18z" stroke="none"/>',
    "folder-applications": '<path d="M256,236 l56,110 h-24 l-12,-26 h-40 l-12,26 h-24z M256,276 l-12,26 h24z" stroke="none" fill-rule="evenodd"/>',
    "folder-pictures": '<rect x="200" y="246" width="112" height="90" rx="10" stroke="none"/>',
    "folder-music": '<path d="M236,254 l70,-14 v80 a20,16 0 1 1 -12,-15 v-44 l-46,9 v62 a20,16 0 1 1 -12,-15z" stroke="none"/>',
    "folder-videos": '<rect x="198" y="254" width="116" height="80" rx="12" stroke="none"/>',
    "folder-publicshare": '<circle cx="256" cy="270" r="22" stroke="none"/><path d="M206,344 c4,-30 24,-44 50,-44 s46,14 50,44z" stroke="none"/>',
    "folder-templates": '<rect x="208" y="244" width="96" height="104" rx="10" fill="none" stroke-width="12" stroke-dasharray="18 12"/>',
}


# ---------------------------------------------------------------- file types
def doc_svg(badge, color, symbol=""):
    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 512 512" width="512" height="512">
<defs>
  <linearGradient id="pg" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#ffffff"/><stop offset="1" stop-color="#eef1f6"/></linearGradient>
  <linearGradient id="bg" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="{mix(color, '#ffffff', 0.25)}"/><stop offset="1" stop-color="{color}"/></linearGradient>
  <filter id="sh" x="-20%" y="-20%" width="140%" height="150%"><feDropShadow dx="0" dy="8" stdDeviation="9" flood-opacity="0.22"/></filter>
</defs>
<g filter="url(#sh)">
  <path d="M124,56 h178 l94,94 v282 a28,28 0 0 1 -28,28 h-244 a28,28 0 0 1 -28,-28 v-348 a28,28 0 0 1 28,-28z" fill="url(#pg)" stroke="#000" stroke-opacity="0.08" stroke-width="2"/>
  <path d="M302,56 v66 a28,28 0 0 0 28,28 h66z" fill="#dfe4ec"/>
</g>
{symbol}
{f'<rect x="146" y="352" width="220" height="64" rx="18" fill="url(#bg)"/><rect x="150" y="355" width="212" height="22" rx="11" fill="#fff" fill-opacity="0.25"/><text x="256" y="398" text-anchor="middle" font-family="Inter, Cantarell, sans-serif" font-weight="800" font-size="40" fill="#fff" letter-spacing="2">{badge}</text>' if badge else ''}
</svg>
'''


LINES = "".join(f'<rect x="150" y="{180 + i * 34}" width="{212 - (i % 3) * 40}" height="12" rx="6" fill="#c5ccd8"/>' for i in range(5))
DOCS = [
    ("text-x-generic", "TXT", "#8e8e93", LINES),
    ("x-office-document", "DOC", "#1a73e8", LINES),
    ("application-pdf", "PDF", "#ff3b30", '<rect x="150" y="176" width="212" height="22" rx="8" fill="#ff3b30" fill-opacity="0.85"/><rect x="150" y="218" width="96" height="84" rx="10" fill="#ffb3ad"/>' + "".join(f'<rect x="262" y="{220 + i * 28}" width="100" height="12" rx="6" fill="#c5ccd8"/>' for i in range(3)) + '<rect x="150" y="318" width="212" height="12" rx="6" fill="#c5ccd8"/>'),
    ("image-x-generic", "", "#34c759", '<rect x="150" y="190" width="212" height="200" rx="18" fill="#5ac8fa"/><circle cx="316" cy="238" r="22" fill="#ffd60a"/><path d="M150,350 l66,-74 l56,60 l30,-30 l60,56 v12 a18,18 0 0 1 -18,18 h-176 a18,18 0 0 1 -18,-18z" fill="#34c759"/>'),
    ("package-x-generic", "ZIP", "#8e6e4c", '<rect x="240" y="56" width="32" height="250" fill="#8e8e93" fill-opacity="0.25"/>' + "".join(f'<rect x="{240 + (i % 2) * 16}" y="{72 + i * 22}" width="16" height="12" rx="3" fill="#8e8e93"/>' for i in range(10)) + '<rect x="232" y="280" width="48" height="52" rx="10" fill="#8e8e93"/>'),
    ("audio-x-generic", "MP3", "#ff2d55", '<path d="M222,196 l90,-18 v120 a28,22 0 1 1 -16,-20 v-74 l-58,12 v96 a28,22 0 1 1 -16,-20z" fill="#ff2d55"/>'),
    ("video-x-generic", "MP4", "#af52de", '<rect x="160" y="196" width="192" height="130" rx="18" fill="#2c2c2e"/><path d="M236,226 l54,35 l-54,35z" fill="#fff"/>'),
    ("text-x-script", "CODE", "#5e5ce6", '<path d="M214,212 l-50,50 l50,50 M298,212 l50,50 l-50,50 M270,196 l-28,132" fill="none" stroke="#5e5ce6" stroke-width="20" stroke-linecap="round" stroke-linejoin="round"/>'),
]


# ---------------------------------------------------------------- symbols (monochrome, 24 px grid, stroke 1.8)
SYM = {
    "wifi": '<path d="M2.5,9 a14,14 0 0 1 19,0 M5.5,12.3 a9.5,9.5 0 0 1 13,0 M8.6,15.6 a5,5 0 0 1 6.8,0"/><circle cx="12" cy="19" r="1.6" fill="currentColor" stroke="none"/>',
    "bluetooth": '<path d="M7,7.5 l10,9 l-5,4.5 v-18 l5,4.5 l-10,9"/>',
    "battery": '<rect x="2" y="7" width="18" height="10" rx="3"/><path d="M22,10.5 v3"/><rect x="4.5" y="9.5" width="10" height="5" rx="1.3" fill="currentColor" stroke="none"/>',
    "battery-charging": '<rect x="2" y="7" width="18" height="10" rx="3"/><path d="M22,10.5 v3"/><path d="M12,8.5 l-3.5,4 h3 l-1,3 l3.5,-4 h-3z" fill="currentColor" stroke="none"/>',
    "search": '<circle cx="10.5" cy="10.5" r="6.5"/><path d="M15.5,15.5 l5,5"/>',
    "control-center": '<rect x="3" y="4" width="18" height="7" rx="3.5"/><circle cx="17.5" cy="7.5" r="2" fill="currentColor" stroke="none"/><rect x="3" y="13" width="18" height="7" rx="3.5"/><circle cx="6.5" cy="16.5" r="2" fill="currentColor" stroke="none"/>',
    "volume": '<path d="M4,9.5 h3 l5,-4 v13 l-5,-4 h-3z" fill="currentColor" stroke-linejoin="round"/><path d="M15.5,9 a4,4 0 0 1 0,6 M18,6.5 a7.5,7.5 0 0 1 0,11"/>',
    "volume-muted": '<path d="M4,9.5 h3 l5,-4 v13 l-5,-4 h-3z" fill="currentColor" stroke-linejoin="round"/><path d="M16,9.5 l5,5 M21,9.5 l-5,5"/>',
    "brightness": '<circle cx="12" cy="12" r="4"/><path d="M12,2.5 v2 M12,19.5 v2 M2.5,12 h2 M19.5,12 h2 M5.3,5.3 l1.4,1.4 M17.3,17.3 l1.4,1.4 M5.3,18.7 l1.4,-1.4 M17.3,6.7 l1.4,-1.4"/>',
    "night": '<path d="M20,14.5 A8.5,8.5 0 1 1 9.5,4 a7,7 0 0 0 10.5,10.5z"/>',
    "lock": '<rect x="5" y="10.5" width="14" height="10" rx="2.5" fill="currentColor" stroke="none"/><path d="M8,10.5 v-2.5 a4,4 0 0 1 8,0 v2.5"/>',
    "power": '<path d="M12,3 v8"/><path d="M7.2,6.2 a7.5,7.5 0 1 0 9.6,0"/>',
    "bell": '<path d="M6,16.5 v-5.5 a6,6 0 0 1 12,0 v5.5 l1.5,1.5 h-15z" stroke-linejoin="round"/><path d="M10,20.5 a2.2,2.2 0 0 0 4,0"/>',
    "settings": '<circle cx="12" cy="12" r="3"/><path d="M12,2.8 l1.6,2.4 l2.8,-0.6 l0.6,2.8 l2.4,1.6 l-1.4,2.5 l1.4,2.5 l-2.4,1.6 l-0.6,2.8 l-2.8,-0.6 l-1.6,2.4 l-1.6,-2.4 l-2.8,0.6 l-0.6,-2.8 l-2.4,-1.6 l1.4,-2.5 l-1.4,-2.5 l2.4,-1.6 l0.6,-2.8 l2.8,0.6z" stroke-linejoin="round"/>',
    "user": '<circle cx="12" cy="8.5" r="4"/><path d="M4.5,20.5 c0.8,-4 3.8,-6 7.5,-6 s6.7,2 7.5,6"/>',
    "folder": '<path d="M3,7 a2,2 0 0 1 2,-2 h4 l2,2 h8 a2,2 0 0 1 2,2 v9 a2,2 0 0 1 -2,2 h-14 a2,2 0 0 1 -2,-2z" stroke-linejoin="round"/>',
    "trash": '<path d="M4,6.5 h16 M9.5,6.5 v-2 a1,1 0 0 1 1,-1 h3 a1,1 0 0 1 1,1 v2 M6,6.5 l1,13 a1.5,1.5 0 0 0 1.5,1.4 h7 a1.5,1.5 0 0 0 1.5,-1.4 l1,-13"/>',
    "download": '<circle cx="12" cy="12" r="9"/><path d="M12,7.5 v8.5 M8.5,12.5 l3.5,3.5 l3.5,-3.5"/>',
    "printer": '<path d="M7,9 v-5 h10 v5"/><rect x="3" y="9" width="18" height="8" rx="2"/><rect x="7" y="14" width="10" height="6.5" rx="1" fill="currentColor" stroke="none"/>',
    "microphone": '<rect x="9" y="3" width="6" height="11" rx="3" fill="currentColor" stroke="none"/><path d="M5.5,11 a6.5,6.5 0 0 0 13,0 M12,17.5 v3.5"/>',
    "keyboard": '<rect x="2.5" y="6" width="19" height="12" rx="2.5"/><path d="M6,10 h.01 M9.3,10 h.01 M12.6,10 h.01 M15.9,10 h.01 M18.2,10 h.01 M8,14.5 h8" stroke-width="2.2"/>',
    "display": '<rect x="2.5" y="4" width="19" height="13" rx="2"/><path d="M9,20.5 h6 M12,17 v3.5"/>',
    "network-wired": '<rect x="8.5" y="2.5" width="7" height="6" rx="1.2"/><rect x="2.5" y="15.5" width="7" height="6" rx="1.2"/><rect x="14.5" y="15.5" width="7" height="6" rx="1.2"/><path d="M12,8.5 v3.5 M6,15.5 v-3.5 h12 v3.5"/>',
    "airplane": '<path d="M10.5,3.5 a1.5,1.5 0 0 1 3,0 v6 l7.5,4.5 v2 l-7.5,-2.5 v4.5 l2,1.5 v1.5 l-3.5,-1 l-3.5,1 v-1.5 l2,-1.5 v-4.5 l-7.5,2.5 v-2 l7.5,-4.5z" fill="currentColor" stroke="none"/>',
}


def sym_svg(body):
    return f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" width="24" height="24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">{body}</svg>\n'


# ---------------------------------------------------------------- write
def write(rel, text):
    p = os.path.join(OUT, rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "w") as f:
        f.write(text)


def main():
    for name, label, top, bot, glyph in APPS:
        for mode in ("default", "dark", "clear"):
            suffix = "" if mode == "default" else "-" + mode
            write(f"apps/{name}{suffix}.svg", app_svg(name, top, bot, glyph, mode))
    write("apps/user-trash.svg", trash_svg(False))
    write("apps/user-trash-full.svg", trash_svg(True))
    for name, em in E.items():
        write(f"places/{name}.svg", folder_svg(em))
    for name, badge, col, sym in DOCS:
        write(f"mimetypes/{name}.svg", doc_svg(badge, col, sym))
    for name, body in SYM.items():
        write(f"symbols/{name}-symbolic.svg", sym_svg(body))
    write("preview.html", preview())
    print("wrote", OUT)


def preview():
    def img(p, s, extra=""):
        return f'<img src="{p}" width="{s}" height="{s}" {extra}>'
    dock = ["files", "launchpad", "browser", "mail", "maps", "photos", "calendar", "notes", "music", "terminal", "settings"]
    sym_inline = {k: sym_svg(v).replace('width="24" height="24"', 'width="22" height="22"') for k, v in SYM.items()}

    def dockbar(mode):
        suf = "" if mode == "default" else "-" + mode
        cells = "".join(f'<div class="dk">{img(f"apps/{n}{suf}.svg", 64)}</div>' for n in dock)
        cells += '<div class="sep"></div>' + f'<div class="dk">{img("places/folder-download.svg", 64)}</div><div class="dk">{img("apps/user-trash.svg", 64)}</div>'
        return f'<div class="dock {mode}">{cells}</div>'

    def grid(mode):
        suf = "" if mode == "default" else "-" + mode
        return "".join(f'<figure>{img(f"apps/{n}{suf}.svg", 96)}<figcaption>{label}</figcaption></figure>' for n, label, *_ in APPS)

    menubar_syms = ["bluetooth", "battery-charging", "wifi", "search", "control-center"]
    return f'''<!DOCTYPE html>
<html><head><meta charset="utf-8"><title>SphereOS icons — preview</title>
<style>
  body {{ margin: 0; font: 14px/1.4 Inter, Cantarell, "SF Pro Text", sans-serif; background: #f5f5f7; color: #1c1c1e; }}
  header {{ padding: 36px 48px 8px; }}
  h1 {{ margin: 0; font-size: 30px; letter-spacing: -0.5px; }}
  h2 {{ margin: 34px 48px 12px; font-size: 18px; }}
  p.sub {{ margin: 6px 0 0; color: #6e6e73; }}
  .desk {{ margin: 18px 48px; height: 330px; border-radius: 22px; position: relative; overflow: hidden;
          background: radial-gradient(120% 90% at 20% 10%, #ff9a5a 0%, #e0517a 35%, #5b3fa8 70%, #1d2a6b 100%); }}
  .desk.night {{ background: radial-gradient(120% 90% at 20% 10%, #33508f 0%, #1c2550 45%, #0b0f22 100%); }}
  .menubar {{ position: absolute; top: 0; left: 0; right: 0; height: 30px; display: flex; align-items: center; gap: 16px;
             padding: 0 18px; color: #fff; background: rgba(0,0,0,.18); backdrop-filter: blur(20px); font-weight: 600; font-size: 13px; }}
  .menubar .r {{ margin-left: auto; display: flex; gap: 16px; align-items: center; }}
  .dock {{ position: absolute; bottom: 14px; left: 50%; transform: translateX(-50%); display: flex; align-items: center; gap: 6px;
          padding: 8px 10px; border-radius: 26px; background: rgba(255,255,255,.22); backdrop-filter: blur(24px) saturate(160%);
          box-shadow: inset 0 0 0 1px rgba(255,255,255,.45), 0 12px 40px rgba(0,0,0,.35); }}
  .dock.dark {{ background: rgba(30,30,34,.45); box-shadow: inset 0 0 0 1px rgba(255,255,255,.14), 0 12px 40px rgba(0,0,0,.5); }}
  .dock.clear {{ background: rgba(255,255,255,.10); }}
  .dk img {{ display: block; }}
  .sep {{ width: 1px; height: 52px; background: rgba(255,255,255,.45); margin: 0 6px; }}
  .tag {{ position: absolute; top: 44px; left: 22px; color: #fff; font-weight: 700; text-shadow: 0 1px 6px rgba(0,0,0,.4); }}
  .grid {{ display: grid; grid-template-columns: repeat(auto-fill, 120px); gap: 18px 10px; padding: 18px 48px; }}
  .panel {{ margin: 0 48px; border-radius: 20px; }}
  .panel.light {{ background: #fff; box-shadow: 0 1px 3px rgba(0,0,0,.08); }}
  .panel.dark {{ background: #1c1c1e; color: #f2f2f7; }}
  .panel.clear {{ background: radial-gradient(120% 120% at 0% 0%, #6aa8ff 0%, #8c5bd6 50%, #e0517a 100%); color: #fff; }}
  figure {{ margin: 0; text-align: center; }}
  figcaption {{ margin-top: 6px; font-size: 12px; opacity: .8; }}
  .row {{ display: flex; flex-wrap: wrap; gap: 26px; padding: 22px 30px; align-items: flex-end; }}
  .sym {{ display: grid; grid-template-columns: repeat(auto-fill, 92px); gap: 16px 8px; padding: 22px 30px; }}
  .sym figure svg {{ display: block; margin: 0 auto; }}
  .sizes {{ display: flex; flex-wrap: wrap; gap: 28px; align-items: flex-end; padding: 22px 30px; }}
  .note {{ margin: 8px 48px 40px; color: #6e6e73; font-size: 13px; }}
</style></head><body>
<header><h1>SphereOS icons</h1>
<p class="sub">Original set, not in use yet. Apple-style continuous-corner tiles on the macOS grid, GNOME-style simple
geometric glyphs with a bottom ledge, liquid glass glyphs and rims. Each app icon has Default, Dark and Clear looks.</p></header>

<div class="desk"><div class="menubar">● &nbsp;Files&nbsp; File &nbsp;Edit&nbsp; View &nbsp;Go<div class="r">{"".join(sym_inline[s] for s in menubar_syms)}<span>Wed 9 Dec&nbsp; 17:40</span></div></div>
<div class="tag">Default</div>{dockbar("default")}</div>
<div class="desk night"><div class="menubar">● &nbsp;Files&nbsp; File &nbsp;Edit<div class="r">{"".join(sym_inline[s] for s in menubar_syms)}<span>17:40</span></div></div>
<div class="tag">Dark</div>{dockbar("dark")}</div>
<div class="desk"><div class="tag">Clear</div>{dockbar("clear")}</div>

<h2>App icons — Default</h2><div class="panel light"><div class="grid">{grid("default")}</div></div>
<h2>App icons — Dark</h2><div class="panel dark"><div class="grid">{grid("dark")}</div></div>
<h2>App icons — Clear</h2><div class="panel clear"><div class="grid">{grid("clear")}</div></div>

<h2>Trash, folders and places</h2>
<div class="panel light"><div class="row">
  <figure>{img("apps/user-trash.svg", 112)}<figcaption>Trash</figcaption></figure>
  <figure>{img("apps/user-trash-full.svg", 112)}<figcaption>Trash (full)</figcaption></figure>
  {"".join(f'<figure>{img(f"places/{n}.svg", 112)}<figcaption>{n.replace("folder-", "").replace("user-", "")}</figcaption></figure>' for n in E)}
</div></div>

<h2>File types</h2>
<div class="panel light"><div class="row">{"".join(f'<figure>{img(f"mimetypes/{n}.svg", 112)}<figcaption>{n}</figcaption></figure>' for n, *_ in DOCS)}</div></div>

<h2>Symbols (menu bar, menus, Control Centre)</h2>
<div class="panel light"><div class="sym">{"".join(f'<figure>{sym_inline[k]}<figcaption>{k}</figcaption></figure>' for k in SYM)}</div></div>
<div class="panel dark" style="margin-top:14px"><div class="sym">{"".join(f'<figure>{sym_inline[k]}<figcaption>{k}</figcaption></figure>' for k in SYM)}</div></div>

<h2>Small sizes</h2>
<div class="panel light"><div class="sizes">{"".join(img("apps/files.svg", s) + img("apps/settings.svg", s) + img("places/folder.svg", s) for s in (16, 24, 32, 48, 64, 128))}</div></div>
<p class="note">Generated by art/icons/gen.py. Third-party apps (Firefox, Chrome, VS Code...) keep their own logos; the plan is to
place them on a glass tile of the same shape instead of redrawing trademarks.</p>
</body></html>
'''


if __name__ == "__main__":
    main()
