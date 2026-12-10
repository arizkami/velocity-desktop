#!/usr/bin/env python3
"""SphereOS Symbols: the UI glyphs of SphereDesktop, drawn here as code (GPL-3.0, like the rest).

    tools/symbols/symbols.py [out-dir]        (default: data/symbols)

The style follows Samsung One UI and Android 17 (Material 3 Expressive): soft, rounded and a little
heavy, solid shapes where they read better, and levels (Wi-Fi, battery) drawn as a dim full shape with
the bright part on top. Every symbol is designed on a 24-unit grid:
  * strokes: 2 units (1.8 x WEIGHT), round caps and joins; a few heavier marks go up to 2.7;
  * corners: rectangles get ROUND x their radius (up to a full pill);
  * ".fill" variants are solid, with cut-outs (knock-outs) where the outline variant has lines;
  * filled shapes get a 1.6-unit round stroke of their own, which softens every corner the same way;
  * a badge on a shape (bell.badge, folder.badge.plus...) is separated from it by a 1.5-unit gap;
  * "dim" parts (with g.dimmed()) are drawn at 30 % (the empty part of a level).
Each file is one mask: white draws, grey draws dimmer, black cuts, in order; the viewBox is the glyph's
tight bounds, so the shell fits the drawing, not an empty canvas, into the box it is given.
Names follow the ones the code asks for (wifi, speaker.wave.2.fill...), so the set drops in.
"""
import math
import os
import sys

SW = 1.8          # regular stroke (before WEIGHT)
WEIGHT = 1.12     # every stroke width is multiplied by this: One UI's slightly heavier line
SOFT = 1.6        # the round stroke around filled shapes
ROUND = 1.3       # rectangle corner radii are multiplied by this
DIM = "#4d4d4d"   # mask grey for dim parts: ~30 %

ICONS = {}


def icon(name):
    def deco(fn):
        ICONS[name] = fn
        return fn
    return deco


class G:
    """One symbol: an ordered list of white (draw) and black (cut) shapes, and the points it covers."""

    def __init__(self):
        self.els = []
        self.pts = []   # (x, y, half-width) for the bounds
        self.ink = "white"

    class _Dim:
        def __init__(self, g):
            self.g = g

        def __enter__(self):
            self.g.ink = DIM

        def __exit__(self, *a):
            self.g.ink = "white"

    def dimmed(self):
        """with g.dimmed(): ... draws the empty part of a level at ~30 %."""
        return G._Dim(self)

    # -- the bounds
    def _cover(self, pts, w):
        for x, y in pts:
            self.pts.append((x, y, w / 2))

    def _style(self, fill, w, cut):
        c = "black" if cut else self.ink
        if fill:
            return f'fill="{c}" stroke="{c}" stroke-width="{w if w else SOFT}" stroke-linejoin="round" stroke-linecap="round"'
        return f'fill="none" stroke="{c}" stroke-width="{w * WEIGHT:.3g}" stroke-linejoin="round" stroke-linecap="round"'

    # -- primitives (cut=True: a knock-out; it doesn't grow the bounds)
    def line(self, *pts, w=SW, cut=False, close=False):
        d = "M" + " L".join(f"{x:g} {y:g}" for x, y in pts) + (" Z" if close else "")
        self.els.append(f'<path d="{d}" {self._style(False, w, cut)}/>')
        if not cut:
            self._cover(pts, w * WEIGHT)
        return self

    def poly(self, *pts, w=None, cut=False):
        d = "M" + " L".join(f"{x:g} {y:g}" for x, y in pts) + " Z"
        self.els.append(f'<path d="{d}" {self._style(True, w, cut)}/>')
        if not cut:
            self._cover(pts, w or SOFT)
        return self

    def rect(self, x, y, w, h, r=0, fill=False, sw=SW, cut=False):
        r = min(r * ROUND, w / 2, h / 2)
        if fill:
            # the soft stroke sits on the outline: inset by half of it, so the size is what was asked
            k = SOFT / 2
            x, y, w, h, r = x + k, y + k, w - 2 * k, h - 2 * k, max(0, r - k)
            self.els.append(f'<rect x="{x:g}" y="{y:g}" width="{w:g}" height="{h:g}" rx="{r:g}" {self._style(True, None, cut)}/>')
            if not cut:
                self._cover([(x, y), (x + w, y + h)], SOFT)
        else:
            self.els.append(f'<rect x="{x:g}" y="{y:g}" width="{w:g}" height="{h:g}" rx="{r:g}" {self._style(False, sw, cut)}/>')
            if not cut:
                self._cover([(x, y), (x + w, y + h)], sw * WEIGHT)
        return self

    def circle(self, cx, cy, r, fill=False, sw=SW, cut=False):
        if fill:
            self.els.append(f'<circle cx="{cx:g}" cy="{cy:g}" r="{r:g}" fill="{"black" if cut else self.ink}"/>')
            if not cut:
                self._cover([(cx - r, cy - r), (cx + r, cy + r)], 0)
        else:
            self.els.append(f'<circle cx="{cx:g}" cy="{cy:g}" r="{r:g}" {self._style(False, sw, cut)}/>')
            if not cut:
                self._cover([(cx - r, cy - r), (cx + r, cy + r)], sw * WEIGHT)
        return self

    def ellipse(self, cx, cy, rx, ry, fill=False, sw=SW, cut=False):
        st = f'fill="{"black" if cut else self.ink}"' if fill else self._style(False, sw, cut)
        self.els.append(f'<ellipse cx="{cx:g}" cy="{cy:g}" rx="{rx:g}" ry="{ry:g}" {st}/>')
        if not cut:
            self._cover([(cx - rx, cy - ry), (cx + rx, cy + ry)], 0 if fill else sw * WEIGHT)
        return self

    def arc(self, cx, cy, r, a0, a1, w=SW, cut=False):
        """An arc from angle a0 to a1 (degrees, clockwise from +x on screen: -90 is up)."""
        p0 = (cx + r * math.cos(math.radians(a0)), cy + r * math.sin(math.radians(a0)))
        p1 = (cx + r * math.cos(math.radians(a1)), cy + r * math.sin(math.radians(a1)))
        large = 1 if (a1 - a0) % 360 > 180 else 0
        d = f"M{p0[0]:.3f} {p0[1]:.3f} A{r:g} {r:g} 0 {large} 1 {p1[0]:.3f} {p1[1]:.3f}"
        self.els.append(f'<path d="{d}" {self._style(False, w, cut)}/>')
        if not cut:
            n = 24
            self._cover([(cx + r * math.cos(math.radians(a0 + (a1 - a0) * i / n)),
                          cy + r * math.sin(math.radians(a0 + (a1 - a0) * i / n))) for i in range(n + 1)], w * WEIGHT)
        return self

    def path(self, d, fill=False, w=SW, cut=False):
        """Absolute M / L / H / V / C / Q / Z only (sampled for the bounds)."""
        self.els.append(f'<path d="{d}" {self._style(fill, (w if not fill else None), cut)}/>')
        if not cut:
            self._cover(sample(d), SOFT if fill else w * WEIGHT)
        return self

    def svg(self, name):
        if not self.pts:
            raise ValueError(name + ": empty")
        x0 = min(x - h for x, y, h in self.pts)
        y0 = min(y - h for x, y, h in self.pts)
        x1 = max(x + h for x, y, h in self.pts)
        y1 = max(y + h for x, y, h in self.pts)
        x0, y0, x1, y1 = round(x0 - 0.25, 2), round(y0 - 0.25, 2), round(x1 + 0.25, 2), round(y1 + 0.25, 2)
        w, h = round(x1 - x0, 2), round(y1 - y0, 2)
        body = "\n    ".join(self.els)
        return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="{x0:g} {y0:g} {w:g} {h:g}" width="{w:g}" height="{h:g}">\n'
                f'  <!-- SphereOS Symbols: {name} (GPL-3.0-or-later; tools/symbols/symbols.py) -->\n'
                f'  <mask id="m" maskUnits="userSpaceOnUse" x="{x0 - 2:g}" y="{y0 - 2:g}" width="{w + 4:g}" height="{h + 4:g}">\n'
                f'    {body}\n'
                f'  </mask>\n'
                f'  <rect x="{x0 - 2:g}" y="{y0 - 2:g}" width="{w + 4:g}" height="{h + 4:g}" fill="currentColor" mask="url(#m)"/>\n'
                f'</svg>\n')


def sample(d):
    toks = d.replace(",", " ")
    out, i, cmd, cur, start = [], 0, None, (0.0, 0.0), (0.0, 0.0)
    parts = []
    num = ""
    for ch in toks:
        if ch.isalpha():
            if num.strip():
                parts.append(float(num)); num = ""
            parts.append(ch)
        elif ch in " \n\t":
            if num.strip():
                parts.append(float(num)); num = ""
        elif ch == "-" and num.strip() and num[-1] not in "eE":
            parts.append(float(num)); num = "-"
        else:
            num += ch
    if num.strip():
        parts.append(float(num))
    while i < len(parts):
        if isinstance(parts[i], str):
            cmd = parts[i]; i += 1
        if cmd in "ML":
            cur = (parts[i], parts[i + 1]); i += 2
            if cmd == "M":
                start = cur; cmd = "L"
            out.append(cur)
        elif cmd == "H":
            cur = (parts[i], cur[1]); i += 1; out.append(cur)
        elif cmd == "V":
            cur = (cur[0], parts[i]); i += 1; out.append(cur)
        elif cmd == "C":
            p1, p2, p3 = (parts[i], parts[i + 1]), (parts[i + 2], parts[i + 3]), (parts[i + 4], parts[i + 5]); i += 6
            for k in range(1, 13):
                t = k / 12
                a = (1 - t) ** 3; b = 3 * (1 - t) ** 2 * t; c = 3 * (1 - t) * t * t; e = t ** 3
                out.append((a * cur[0] + b * p1[0] + c * p2[0] + e * p3[0], a * cur[1] + b * p1[1] + c * p2[1] + e * p3[1]))
            cur = p3
        elif cmd == "Q":
            p1, p2 = (parts[i], parts[i + 1]), (parts[i + 2], parts[i + 3]); i += 4
            for k in range(1, 9):
                t = k / 8
                out.append(((1 - t) ** 2 * cur[0] + 2 * (1 - t) * t * p1[0] + t * t * p2[0],
                            (1 - t) ** 2 * cur[1] + 2 * (1 - t) * t * p1[1] + t * t * p2[1]))
            cur = p2
        elif cmd == "Z":
            cur = start
        else:
            raise ValueError("path command " + str(cmd))
    return out


def rot(pts, deg, cx=12, cy=12):
    a = math.radians(deg)
    return [(round(cx + (x - cx) * math.cos(a) - (y - cy) * math.sin(a), 3),
             round(cy + (x - cx) * math.sin(a) + (y - cy) * math.cos(a), 3)) for x, y in pts]


# ================================================================== status and system
def battery(g, level, bolt=False):
    """Android 16 / One UI: a soft pill, the empty part dim, the charge bright from the left."""
    x0, y0, w, h, r = 1.4, 6.2, 19.4, 11.6, 4.4
    with g.dimmed():
        g.rect(x0, y0, w, h, r / ROUND, fill=True)
        g.rect(21.5, 9.6, 2.1, 4.8, 1.05 / ROUND, fill=True)
    if bolt:
        # charging: the full bright pill with the bolt cut out of it, inside the battery's own height
        g.rect(x0, y0, w, h, r / ROUND, fill=True)
        g.rect(21.5, 9.6, 2.1, 4.8, 1.05 / ROUND, fill=True)
        g.poly((12.6, 7.4), (7.4, 12.9), (10.9, 12.9), (9.9, 16.6), (15.1, 11.1), (11.6, 11.1), w=1, cut=True)
        return
    if level <= 0:
        return
    # the charge: the bright pill, clipped at the level (straight edge, like Android 16)
    cw = max(r * 0.8, w * level)
    g.els.append(f'<clipPath id="m-c"><rect x="{x0 - 1:g}" y="{y0 - 1:g}" width="{cw + 1:g}" height="{h + 2:g}"/></clipPath>')
    g.els.append('<g clip-path="url(#m-c)">')
    g.rect(x0, y0, w, h, r / ROUND, fill=True)
    if level >= 1:
        g.rect(21.5, 9.6, 2.1, 4.8, 1.05 / ROUND, fill=True)
    g.els.append('</g>')


for _lv in (0, 25, 50, 75, 100):
    icon(f"battery.{_lv}percent")(lambda g, lv=_lv: battery(g, lv / 100))
icon("battery.100percent.bolt")(lambda g: battery(g, 1, bolt=True))


@icon("bolt.fill")
def _(g):
    g.poly((13.6, 2), (4.8, 13.6), (11, 13.6), (10.2, 22), (19.2, 10.2), (12.8, 10.2))


@icon("sun.max.fill")
def _(g):
    g.circle(12, 12, 4.6, fill=True)
    for k in range(8):
        a = math.radians(k * 45)
        g.line((12 + 7.4 * math.cos(a), 12 + 7.4 * math.sin(a)), (12 + 9.8 * math.cos(a), 12 + 9.8 * math.sin(a)), w=2)


@icon("sun.min")
def _(g):
    g.circle(12, 12, 4)
    for k in range(8):
        a = math.radians(k * 45)
        g.circle(12 + 7.4 * math.cos(a), 12 + 7.4 * math.sin(a), 1.05, fill=True)


@icon("moon.fill")
def _(g):
    g.circle(11.5, 12.5, 8.8, fill=True)
    g.circle(17.6, 7.2, 7.2, fill=True, cut=True)


@icon("switch.2")
def _(g):
    g.rect(2.5, 3.5, 19, 7.6, 3.8)
    g.circle(17.7, 7.3, 2.1, fill=True)
    g.rect(2.5, 12.9, 19, 7.6, 3.8, fill=True)
    g.circle(6.3, 16.7, 2.1, fill=True, cut=True)


@icon("circle.lefthalf.filled")
def _(g):
    g.circle(12, 12, 9.2)
    g.path("M12 2.8 C6.9 2.8 2.8 6.9 2.8 12 C2.8 17.1 6.9 21.2 12 21.2 Z", fill=True)


def magnifier(g, plus=False):
    g.circle(10.2, 10.2, 6.6)
    g.line((15.2, 15.2), (21, 21), w=2.4)
    if plus:
        g.line((10.2, 7.3), (10.2, 13.1))
        g.line((7.3, 10.2), (13.1, 10.2))


icon("magnifyingglass")(lambda g: magnifier(g))
icon("plus.magnifyingglass")(lambda g: magnifier(g, True))


def bell(g, badge=False):
    g.path("M12 2.6 C8.3 2.6 6 5.4 6 9.2 V13.2 L3.8 16.3 V17.6 H20.2 V16.3 L18 13.2 V9.2 C18 5.4 15.7 2.6 12 2.6 Z", fill=True)
    g.path("M9.6 19.2 Q9.9 21.6 12 21.6 Q14.1 21.6 14.4 19.2 Z", fill=True)
    if badge:
        g.circle(18.6, 5.4, 5.2, fill=True, cut=True)
        g.circle(18.6, 5.4, 3.6, fill=True)


icon("bell.fill")(lambda g: bell(g))
icon("bell.badge.fill")(lambda g: bell(g, True))


@icon("clock.fill")
def _(g):
    g.circle(12, 12, 9.8, fill=True)
    g.line((12, 12), (12, 6.2), w=2, cut=True)
    g.line((12, 12), (15.8, 14.4), w=2, cut=True)


@icon("calendar.badge.clock")
def _(g):
    g.rect(2.5, 4.5, 15.5, 15, 2.8)
    g.line((2.5, 9), (18, 9))
    g.line((6.6, 2.5), (6.6, 6.2))
    g.line((13.9, 2.5), (13.9, 6.2))
    g.circle(17.8, 17.6, 6.4, fill=True, cut=True)
    g.circle(17.8, 17.6, 5, fill=True)
    g.line((17.8, 17.6), (17.8, 14.9), w=1.5, cut=True)
    g.line((17.8, 17.6), (19.8, 18.8), w=1.5, cut=True)


def lock(g, fill):
    g.path("M7.6 10.6 V7.6 C7.6 4.9 9.5 2.8 12 2.8 C14.5 2.8 16.4 4.9 16.4 7.6 V10.6", w=2)
    g.rect(4.5, 10.3, 15, 11.2, 2.6, fill=fill)
    if fill:
        g.circle(12, 15.2, 1.5, fill=True, cut=True)
        g.line((12, 15.6), (12, 18), w=1.6, cut=True)
    else:
        g.circle(12, 15.4, 1.3, fill=True)


icon("lock.fill")(lambda g: lock(g, True))
icon("lock")(lambda g: lock(g, False))


# ================================================================== connectivity
# Wi-Fi: three tiers, One UI style: a solid wedge and two solid bands of one fan; a weaker signal
# dims the outer tiers (wifi.1, wifi.2), "wifi" is full
FAN = (12, 20.6)
TIERS = ((0, 6.6), (9, 13.2), (15.6, 19.8))


def sector(g, r0, r1, a0=-135, a1=-45, cx=FAN[0], cy=FAN[1], cut=False):
    def pt(r, a):
        return cx + r * math.cos(math.radians(a)), cy + r * math.sin(math.radians(a))
    if r0 <= 0:
        p, q = pt(r1, a0), pt(r1, a1)
        d = f"M{cx:g} {cy:g} L{p[0]:.3f} {p[1]:.3f} A{r1:g} {r1:g} 0 0 1 {q[0]:.3f} {q[1]:.3f} Z"
    else:
        p, q, u, v = pt(r1, a0), pt(r1, a1), pt(r0, a1), pt(r0, a0)
        d = (f"M{p[0]:.3f} {p[1]:.3f} A{r1:g} {r1:g} 0 0 1 {q[0]:.3f} {q[1]:.3f} L{u[0]:.3f} {u[1]:.3f} "
             f"A{r0:g} {r0:g} 0 0 0 {v[0]:.3f} {v[1]:.3f} Z")
    g.els.append(f'<path d="{d}" {g._style(True, None, cut)}/>')
    if not cut:
        n = 16
        g._cover([pt(r, a0 + (a1 - a0) * i / n) for r in (r0, r1) for i in range(n + 1)], SOFT)


def wifi(g, level=3, tiers=TIERS, **kw):
    for i, (r0, r1) in enumerate(tiers):
        if i < level:
            sector(g, r0, r1, **kw)
        else:
            with g.dimmed():
                sector(g, r0, r1, **kw)


icon("wifi")(lambda g: wifi(g))
icon("wifi.2")(lambda g: wifi(g, 2))
icon("wifi.1")(lambda g: wifi(g, 1))


@icon("wifi.slash")
def _(g):
    wifi(g, 0)
    g.line((4, 2.6), (20, 21.2), w=4.4, cut=True)
    g.line((4, 2.6), (20, 21.2), w=2.2)


@icon("wifi.exclamationmark")
def _(g):
    wifi(g, 3, tiers=((0, 5.6), (7.6, 11.2), (13.2, 16.8)), cx=10.4, cy=20.4)
    g.rect(19.4, 4.6, 8.4, 18, 4, fill=True, cut=True)
    g.line((23.4, 8.2), (23.4, 15.2), w=2.4)
    g.circle(23.4, 19.2, 1.5, fill=True)


@icon("bluetooth")
def _(g):
    g.line((6.5, 7.3), (17.2, 16.5), (12, 21.2), (12, 2.8), (17.2, 7.5), (6.5, 16.7), w=2)


@icon("network")
def _(g):
    for (x, y) in ((12, 4.2), (4.6, 18.6), (19.4, 18.6)):
        g.line((12, 12.4), (x, y))
    g.circle(12, 12.4, 2.4, fill=True)
    g.circle(12, 4.2, 2.6, fill=True)
    g.circle(4.6, 18.6, 2.6, fill=True)
    g.circle(19.4, 18.6, 2.6, fill=True)


@icon("globe")
def _(g):
    g.circle(12, 12, 9.4)
    g.ellipse(12, 12, 4, 9.4)
    g.line((2.6, 12), (21.4, 12))
    g.path("M4.4 6.8 Q12 9.2 19.6 6.8", w=1.5)
    g.path("M4.4 17.2 Q12 14.8 19.6 17.2", w=1.5)


@icon("airplane")
def _(g):
    up = [(12, 2.2), (13.4, 3.8), (13.4, 9.4), (21.6, 14.2), (21.6, 16.2), (13.4, 13.8), (13.4, 18.4), (15.8, 20.2),
          (15.8, 21.8), (12, 20.8), (8.2, 21.8), (8.2, 20.2), (10.6, 18.4), (10.6, 13.8), (2.4, 16.2), (2.4, 14.2),
          (10.6, 9.4), (10.6, 3.8)]
    g.poly(*rot(up, 90))


@icon("dot.radiowaves.left.and.right")
def _(g):
    g.circle(12, 12, 2.3, fill=True)
    for r in (5.4, 9.4):
        g.arc(12, 12, r, -42, 42, w=2)
        g.arc(12, 12, r, 138, 222, w=2)


@icon("airplay.audio")
def _(g):
    g.arc(12, 11.5, 4.4, 145, 395, w=1.9)
    g.arc(12, 11.5, 8.6, 140, 400, w=1.9)
    g.poly((12, 14.2), (16.8, 21), (7.2, 21))


# ================================================================== sound and media
def speaker(g, waves=0, slash=False):
    g.path("M2.6 9.4 C2.6 8.6 3.2 8.2 4 8.2 H7 L11.2 4.4 C11.9 3.8 13 4.2 13 5.2 V18.8 C13 19.8 11.9 20.2 11.2 19.6 "
           "L7 15.8 H4 C3.2 15.8 2.6 15.4 2.6 14.6 Z", fill=True)
    for r in (4.4, 8.2, 12)[:waves]:
        g.arc(13, 12, r, -40, 40, w=2.1)
    if slash:
        g.line((2.4, 2.8), (21, 21.4), w=4.6, cut=True)
        g.line((2.4, 2.8), (21, 21.4), w=2.1)


icon("speaker.fill")(lambda g: speaker(g))
icon("speaker.slash.fill")(lambda g: speaker(g, slash=True))
for _n in (1, 2, 3):
    icon(f"speaker.wave.{_n}.fill")(lambda g, n=_n: speaker(g, n))


@icon("microphone.fill")
def _(g):
    g.rect(8.6, 2.2, 6.8, 11.6, 3.4, fill=True)
    g.path("M5.4 11.2 C5.4 15.3 8.3 18 12 18 C15.7 18 18.6 15.3 18.6 11.2")
    g.line((12, 18), (12, 21.6))
    g.line((8.6, 21.6), (15.4, 21.6))


def phones(g):
    g.path("M4 16.4 V12.4 C4 7.4 7.6 3.6 12 3.6 C16.4 3.6 20 7.4 20 12.4 V16.4")
    g.rect(2.6, 13, 5.2, 8, 2, fill=True)
    g.rect(16.2, 13, 5.2, 8, 2, fill=True)


icon("headphones")(phones)


@icon("headset")
def _(g):
    g.path("M4 15.4 V12 C4 7.2 7.6 3.6 12 3.6 C16.4 3.6 20 7.2 20 12 V15.4")
    g.rect(2.6, 12, 5.2, 7.4, 2, fill=True)
    g.rect(16.2, 12, 5.2, 7.4, 2, fill=True)
    g.path("M18.8 19.4 Q18.4 21.6 15.6 21.6 H13.4", w=1.6)
    g.circle(12.6, 21.6, 1.4, fill=True)


@icon("airpods")
def _(g):
    for cx, sx in ((7.6, 9.1), (16.4, 14.9)):
        g.circle(cx, 7.4, 3.6, fill=True)
        g.rect(sx - 1.15 - (0 if sx > cx else 0), 7.4, 2.3, 12.6, 1.15, fill=True)


@icon("hifispeaker.fill")
def _(g):
    g.rect(5, 2, 14, 20, 3.2, fill=True)
    g.circle(12, 6.8, 1.9, fill=True, cut=True)
    g.circle(12, 14.8, 4.3, fill=True, cut=True)
    g.circle(12, 14.8, 2.2, fill=True)


@icon("play.fill")
def _(g):
    g.poly((6.6, 3.6), (19.8, 12), (6.6, 20.4), w=2.4)


@icon("pause.fill")
def _(g):
    g.rect(5.6, 3.6, 4.6, 16.8, 1.5, fill=True)
    g.rect(13.8, 3.6, 4.6, 16.8, 1.5, fill=True)


@icon("forward.fill")
def _(g):
    g.poly((1.8, 6), (11.4, 12), (1.8, 18), w=1.8)
    g.poly((12, 6), (21.6, 12), (12, 18), w=1.8)


@icon("backward.fill")
def _(g):
    g.poly((22.2, 6), (12.6, 12), (22.2, 18), w=1.8)
    g.poly((12, 6), (2.4, 12), (12, 18), w=1.8)


@icon("music.note")
def _(g):
    g.ellipse(8.2, 18, 3.8, 3, fill=True)
    g.line((11.6, 18), (11.6, 3), w=2)
    g.path("M11.6 3 C14.6 3.6 17.6 5.4 18 9.4", w=2)


@icon("film")
def _(g):
    g.rect(3, 2.5, 18, 19, 2.6)
    g.line((7.6, 2.5), (7.6, 21.5))
    g.line((16.4, 2.5), (16.4, 21.5))
    for y in (7.4, 12, 16.6):
        g.line((3, y), (7.6, y), w=1.5)
        g.line((16.4, y), (21, y), w=1.5)


@icon("video")
def _(g):
    g.rect(1.6, 5.8, 14, 12.4, 3, fill=True)
    g.poly((16.8, 10.4), (22.2, 7.2), (22.2, 16.8), (16.8, 13.6), w=1.6)


# ================================================================== devices
@icon("display")
def _(g):
    g.rect(2, 3.2, 20, 13.8, 2.4)
    g.line((12, 17), (12, 20.6))
    g.line((7.6, 20.6), (16.4, 20.6))


@icon("tv")
def _(g):
    g.rect(2, 3.6, 20, 13.6, 2.4)
    g.line((6.6, 20.6), (17.4, 20.6))


@icon("desktopcomputer")
def _(g):
    g.rect(2, 2.8, 20, 14.4, 2.4)
    g.line((2, 13.4), (22, 13.4))
    g.poly((9.6, 17.2), (14.4, 17.2), (15.4, 21.2), (8.6, 21.2))


@icon("iphone")
def _(g):
    g.rect(6.2, 1.8, 11.6, 20.4, 3)
    g.line((10.6, 4.8), (13.4, 4.8), w=1.6)


def keyboard(g, fill):
    g.rect(1.6, 5.6, 20.8, 12.8, 2.6, fill=fill)
    for y in (9.2, 12.4):
        for x in (5.4, 8.7, 12, 15.3, 18.6):
            g.circle(x, y, 0.95, fill=True, cut=fill)
    g.line((7.8, 15.4), (16.2, 15.4), w=1.6, cut=fill)


icon("keyboard")(lambda g: keyboard(g, False))
icon("keyboard.fill")(lambda g: keyboard(g, True))


@icon("computermouse.fill")
def _(g):
    g.rect(5.8, 2.4, 12.4, 19.2, 6.2, fill=True)
    g.line((12, 2.4), (12, 8.6), w=1.5, cut=True)


@icon("printer.fill")
def _(g):
    g.rect(7, 2.6, 10, 5.4, 1.2)
    g.rect(2.4, 7.4, 19.2, 9.6, 2.6, fill=True)
    g.rect(6, 13, 12, 9.4, 1.6, fill=True, cut=True)
    g.rect(7.4, 13.6, 9.2, 7.6, 1)
    g.circle(17.8, 10.4, 1, fill=True, cut=True)


def drive(g, fill):
    g.rect(1.8, 7, 20.4, 10, 2.6, fill=fill)
    g.circle(17.6, 12, 1.2, fill=True, cut=fill)
    g.line((5.4, 12), (11, 12), w=1.6, cut=fill)


icon("internaldrive")(lambda g: drive(g, False))
icon("internaldrive.fill")(lambda g: drive(g, True))


@icon("externaldrive")
def _(g):
    g.rect(1.8, 9, 20.4, 9.6, 2.6)
    g.circle(17.6, 13.8, 1.2, fill=True)
    g.path("M8 9 V6.6 Q8 4.6 10 4.6 H14 Q16 4.6 16 6.6 V9", w=1.6)


@icon("gamecontroller.fill")
def _(g):
    g.path("M7.2 6.2 H16.8 C19.8 6.2 21.5 9 22 13.2 C22.5 17.6 21 19.4 19.4 19.4 C17.9 19.4 17 18 16 16.4 H8 "
           "C7 18 6.1 19.4 4.6 19.4 C3 19.4 1.5 17.6 2 13.2 C2.5 9 4.2 6.2 7.2 6.2 Z", fill=True)
    g.line((7.4, 9.4), (7.4, 13.6), w=1.6, cut=True)
    g.line((5.3, 11.5), (9.5, 11.5), w=1.6, cut=True)
    g.circle(16.4, 10.2, 1.1, fill=True, cut=True)
    g.circle(18.4, 12.6, 1.1, fill=True, cut=True)


@icon("camera.fill")
def _(g):
    g.rect(1.8, 6.4, 20.4, 14, 3.2, fill=True)
    g.rect(7.6, 3.6, 8.8, 4.6, 1.6, fill=True)
    g.circle(12, 13.4, 4.6, fill=True, cut=True)
    g.circle(12, 13.4, 3, fill=True)


# ================================================================== files and documents
FOLDER = ("M2.6 6.6 C2.6 5.3 3.6 4.3 4.9 4.3 H9 C9.6 4.3 10.1 4.5 10.5 4.9 L11.9 6.4 H19.1 "
          "C20.4 6.4 21.4 7.4 21.4 8.7 V17.4 C21.4 18.7 20.4 19.7 19.1 19.7 H4.9 C3.6 19.7 2.6 18.7 2.6 17.4 Z")


@icon("folder")
def _(g):
    g.path(FOLDER)
    g.line((2.6, 9.4), (21.4, 9.4))


@icon("folder.fill")
def _(g):
    g.path(FOLDER, fill=True)
    g.line((2.6, 9.2), (21.4, 9.2), w=1.2, cut=True)


@icon("folder.badge.plus")
def _(g):
    g.path(FOLDER)
    g.line((2.6, 9.4), (21.4, 9.4))
    g.circle(19.2, 18.2, 5.8, fill=True, cut=True)
    g.line((19.2, 14.8), (19.2, 21.6), w=2)
    g.line((15.8, 18.2), (22.6, 18.2), w=2)


PAGE = ("M7 2.4 H13.4 L19 8 V19.6 C19 20.8 18 21.6 16.9 21.6 H7.1 C6 21.6 5 20.8 5 19.6 V4.4 C5 3.3 5.9 2.4 7 2.4 Z")


@icon("document")
def _(g):
    g.path(PAGE)
    g.path("M13.4 2.4 V6.8 C13.4 7.5 13.9 8 14.6 8 H19")


@icon("text.document")
def _(g):
    g.path(PAGE)
    g.path("M13.4 2.4 V6.8 C13.4 7.5 13.9 8 14.6 8 H19")
    for y, x1 in ((12, 15.6), (15, 15.6), (18, 12.6)):
        g.line((8.4, y), (x1, y), w=1.5)


@icon("list.clipboard")
def _(g):
    g.rect(4.4, 4, 15.2, 18, 2.6)
    g.rect(8.4, 2.2, 7.2, 3.8, 1.3, fill=True)
    for y in (10.4, 14, 17.6):
        g.circle(8.4, y, 1, fill=True)
        g.line((11, y), (16, y), w=1.5)


@icon("photo")
def _(g):
    g.rect(2, 4, 20, 16, 2.6)
    g.circle(8, 9.4, 1.9, fill=True)
    g.poly((3.6, 18.4), (9, 13), (12.4, 16.2), (15.6, 12.8), (20.4, 18.4), w=1.2)


def trash(g, fill):
    g.line((3.2, 5.8), (20.8, 5.8))
    g.path("M9 5.8 V4.4 C9 3.6 9.6 3 10.4 3 H13.6 C14.4 3 15 3.6 15 4.4 V5.8")
    body = "M5.4 5.8 L6.4 19.4 C6.5 20.6 7.4 21.4 8.6 21.4 H15.4 C16.6 21.4 17.5 20.6 17.6 19.4 L18.6 5.8"
    if fill:
        g.path(body + " Z", fill=True)
        for x in (9.8, 14.2):
            g.line((x, 9.4), (x, 17.6), w=1.5, cut=True)
    else:
        g.path(body)
        for x in (10, 14):
            g.line((x, 9.6), (x, 17.4), w=1.5)


icon("trash")(lambda g: trash(g, False))
icon("trash.fill")(lambda g: trash(g, True))


def share(g, fill):
    box = "M8.4 8.8 H6.6 C5.4 8.8 4.4 9.8 4.4 11 V19.2 C4.4 20.4 5.4 21.4 6.6 21.4 H17.4 C18.6 21.4 19.6 20.4 19.6 19.2 V11 C19.6 9.8 18.6 8.8 17.4 8.8 H15.6"
    if fill:
        g.path("M4.4 11 C4.4 9.8 5.4 8.8 6.6 8.8 H17.4 C18.6 8.8 19.6 9.8 19.6 11 V19.2 C19.6 20.4 18.6 21.4 17.4 21.4 H6.6 C5.4 21.4 4.4 20.4 4.4 19.2 Z", fill=True)
        g.line((12, 2.4), (12, 14.6), w=4.4, cut=True)
        g.line((8.4, 6), (12, 2.4), (15.6, 6), w=4.4, cut=True)
    else:
        g.path(box)
    g.line((12, 2.4), (12, 14.6))
    g.line((8.4, 6), (12, 2.4), (15.6, 6))


icon("square.and.arrow.up.fill")(lambda g: share(g, True))


def down_circle(g, fill):
    g.circle(12, 12, 9.6, fill=fill)
    g.line((12, 6.8), (12, 16.6), w=2, cut=fill)
    g.line((7.8, 12.6), (12, 16.8), (16.2, 12.6), w=2, cut=fill)


icon("arrow.down.circle")(lambda g: down_circle(g, False))
icon("arrow.down.circle.fill")(lambda g: down_circle(g, True))


# ================================================================== windows and interface
@icon("macwindow")
def _(g):
    g.rect(2, 3.6, 20, 16.8, 2.6)
    g.line((2, 8.4), (22, 8.4))
    for x in (5, 7.6, 10.2):
        g.circle(x, 6, 0.95, fill=True)


@icon("rectangle.on.rectangle")
def _(g):
    g.rect(7.2, 3.4, 14.4, 11, 2.4)
    g.rect(1.4, 8.6, 16.2, 13.2, 3, fill=True, cut=True)
    g.rect(2.4, 9.6, 14.4, 11, 2.4)


@icon("rectangle.3.group")
def _(g):
    g.rect(2, 3.6, 11.4, 16.8, 2.4)
    g.rect(15.4, 3.6, 6.6, 7.4, 2.2)
    g.rect(15.4, 13, 6.6, 7.4, 2.2)


@icon("dock.rectangle")
def _(g):
    g.rect(2, 3, 20, 18, 2.8)
    g.rect(5.4, 15.2, 13.2, 3.2, 1.6, fill=True)


@icon("square.grid.2x2")
def _(g):
    for x in (2.8, 13.2):
        for y in (2.8, 13.2):
            g.rect(x, y, 8, 8, 2.2)


@icon("square.grid.3x3.fill")
def _(g):
    for x in (2.4, 9.4, 16.4):
        for y in (2.4, 9.4, 16.4):
            g.rect(x, y, 5.2, 5.2, 1.4, fill=True)


@icon("app")
def _(g):
    g.rect(2.8, 2.8, 18.4, 18.4, 5.2)


@icon("sidebar.left")
def _(g):
    g.rect(2, 3.6, 20, 16.8, 2.6)
    g.line((9, 3.6), (9, 20.4))
    for y in (7.6, 10.6, 13.6):
        g.line((4.6, y), (6.4, y), w=1.4)


@icon("list.bullet")
def _(g):
    for y in (5.6, 12, 18.4):
        g.circle(4.4, y, 1.45, fill=True)
        g.line((9, y), (20.6, y))


@icon("ellipsis.circle")
def _(g):
    g.circle(12, 12, 9.6)
    for x in (7.6, 12, 16.4):
        g.circle(x, 12, 1.35, fill=True)


def gear(g, fill):
    n, ro, ri = 8, 10.2, 8.1
    pts = []
    for k in range(n):
        a = 2 * math.pi * k / n
        for da, r in ((-0.17, ri), (-0.11, ro), (0.11, ro), (0.17, ri)):
            pts.append((12 + r * math.cos(a + da), 12 + r * math.sin(a + da)))
    # the valleys: between the last point of a tooth and the first of the next, on the inner radius
    if fill:
        g.poly(*pts, w=1.2)
        g.circle(12, 12, 3.4, fill=True, cut=True)
    else:
        g.line(*pts, w=1.7, close=True)
        g.circle(12, 12, 3.2, sw=1.7)


icon("gearshape.fill")(lambda g: gear(g, True))
icon("gearshape")(lambda g: gear(g, False))


@icon("cursorarrow")
def _(g):
    g.poly((6, 2.6), (18.8, 14.6), (13, 15), (16.2, 21), (13.8, 22), (10.8, 16.2), (6.4, 20.2), w=1.6)


@icon("rectangle.and.hand.point.up.left.fill")
def _(g):
    g.rect(1.6, 3, 19.2, 13, 2.6, fill=True)
    arrow = [(12.6, 8.6), (22, 17.4), (17.8, 17.7), (20.2, 22.1), (18.4, 22.9), (16.2, 18.6), (12.9, 21.6)]
    g.poly(*arrow, w=4.2, cut=True)
    g.poly(*arrow, w=1.4)


@icon("camera.viewfinder")
def _(g):
    g.path("M2.8 8 V5.2 C2.8 3.9 3.9 2.8 5.2 2.8 H8")
    g.path("M16 2.8 H18.8 C20.1 2.8 21.2 3.9 21.2 5.2 V8")
    g.path("M21.2 16 V18.8 C21.2 20.1 20.1 21.2 18.8 21.2 H16")
    g.path("M8 21.2 H5.2 C3.9 21.2 2.8 20.1 2.8 18.8 V16")
    g.rect(6.8, 8.8, 10.4, 7.6, 1.8, fill=True)
    g.rect(9.6, 7.4, 4.8, 2.4, 0.9, fill=True)
    g.circle(12, 12.6, 2, fill=True, cut=True)


@icon("apple.terminal")
def _(g):
    g.rect(2, 3.4, 20, 17.2, 3)
    g.line((6, 9), (9.2, 11.8), (6, 14.6))
    g.line((11.4, 15), (16, 15))


@icon("textformat.size")
def _(g):
    g.line((2.6, 20), (8.6, 4.2), (14.6, 20), w=2)
    g.line((5, 14.4), (12.2, 14.4), w=2)
    g.line((14.8, 20), (18.3, 11), (21.8, 20), w=1.7)
    g.line((15.9, 17.1), (20.7, 17.1), w=1.7)


# ================================================================== navigation and actions
def chevron(name, pts):
    icon(name)(lambda g: g.line(*pts, w=2.4))


chevron("chevron.left", [(15.4, 3.6), (7.6, 12), (15.4, 20.4)])
chevron("chevron.right", [(8.6, 3.6), (16.4, 12), (8.6, 20.4)])
chevron("chevron.up", [(3.6, 15.4), (12, 7.6), (20.4, 15.4)])
chevron("chevron.down", [(3.6, 8.6), (12, 16.4), (20.4, 8.6)])


@icon("chevron.up.chevron.down")
def _(g):
    g.line((6.8, 8.8), (12, 3.8), (17.2, 8.8), w=2.2)
    g.line((6.8, 15.2), (12, 20.2), (17.2, 15.2), w=2.2)


@icon("checkmark")
def _(g):
    g.line((3.6, 12.6), (9.4, 18.4), (20.4, 5.4), w=2.4)


@icon("plus")
def _(g):
    g.line((12, 3.4), (12, 20.6), w=2.2)
    g.line((3.4, 12), (20.6, 12), w=2.2)


@icon("minus")
def _(g):
    g.line((3.4, 12), (20.6, 12), w=2.2)


@icon("xmark")
def _(g):
    g.line((4.8, 4.8), (19.2, 19.2), w=2.2)
    g.line((19.2, 4.8), (4.8, 19.2), w=2.2)


@icon("xmark.circle.fill")
def _(g):
    g.circle(12, 12, 9.8, fill=True)
    g.line((8.4, 8.4), (15.6, 15.6), w=2, cut=True)
    g.line((15.6, 8.4), (8.4, 15.6), w=2, cut=True)


@icon("info.circle")
def _(g):
    g.circle(12, 12, 9.6)
    g.circle(12, 7.6, 1.35, fill=True)
    g.line((12, 11), (12, 17), w=2)


@icon("exclamationmark.triangle.fill")
def _(g):
    g.poly((12, 2.8), (22, 20.4), (2, 20.4), w=2.6)
    g.line((12, 8.8), (12, 13.8), w=2.2, cut=True)
    g.circle(12, 17, 1.35, fill=True, cut=True)


@icon("exclamationmark.bubble.fill")
def _(g):
    g.path("M5.4 3 H18.6 C20.4 3 21.6 4.2 21.6 6 V14.6 C21.6 16.4 20.4 17.6 18.6 17.6 H11.2 L6.4 21.4 "
           "C6 21.7 5.4 21.4 5.4 20.9 V17.6 C3.6 17.6 2.4 16.4 2.4 14.6 V6 C2.4 4.2 3.6 3 5.4 3 Z", fill=True)
    g.line((12, 6.4), (12, 11.2), w=2.2, cut=True)
    g.circle(12, 14.2, 1.3, fill=True, cut=True)


@icon("arrow.clockwise")
def _(g):
    g.arc(12, 12.6, 8.2, -60, 250, w=2)
    end = (12 + 8.2 * math.cos(math.radians(-60)), 12.6 + 8.2 * math.sin(math.radians(-60)))
    g.line((end[0] - 4.6, end[1] - 1.6), end, (end[0] - 0.6, end[1] + 4.4), w=2)


@icon("arrow.uturn.backward")
def _(g):
    g.line((8.6, 4.8), (4, 9.4), (8.6, 14), w=2)
    g.path("M4 9.4 H14.4 C17.6 9.4 20.2 12 20.2 15.1 C20.2 18.2 17.6 20.8 14.4 20.8 H10.8", w=2)


@icon("square.and.pencil")
def _(g):
    g.path("M11 4.6 H6.2 C4.9 4.6 3.8 5.7 3.8 7 V17.8 C3.8 19.1 4.9 20.2 6.2 20.2 H17 C18.3 20.2 19.4 19.1 19.4 17.8 V13")
    pen = rot([(16.4, -0.4), (19.4, -0.4), (19.4, 12.6), (17.9, 16.2), (16.4, 12.6)], 45, 17.9, 8)
    g.poly(*pen, w=3.6, cut=True)
    g.poly(*pen, w=1.2)


@icon("star.fill")
def _(g):
    pts = []
    for k in range(10):
        r = 10.4 if k % 2 == 0 else 4.6
        a = math.radians(-90 + 36 * k)
        pts.append((12 + r * math.cos(a), 12.8 + r * math.sin(a)))
    g.poly(*pts, w=2)


# ================================================================== people and privacy
def person(g, x=12, y=0, s=1.0, cut=False):
    g.circle(x, y + 7.2 * s, 4.2 * s, fill=True, cut=cut)
    g.path(f"M{x - 8 * s:g} {y + 21 * s:g} C{x - 8 * s:g} {y + 16.2 * s:g} {x - 4.4 * s:g} {y + 13.4 * s:g} {x:g} {y + 13.4 * s:g} "
           f"C{x + 4.4 * s:g} {y + 13.4 * s:g} {x + 8 * s:g} {y + 16.2 * s:g} {x + 8 * s:g} {y + 21 * s:g} Z", fill=True, cut=cut)


icon("person.fill")(lambda g: person(g))


@icon("person.2.fill")
def _(g):
    person(g, 15.6, 1.2, 0.82)
    g.circle(8.6, 7.8, 5.6, fill=True, cut=True)
    g.path("M-1.2 22 C-1.2 15.6 3.4 12.6 8.6 12.6 C13.8 12.6 18.4 15.6 18.4 22 Z", fill=True, cut=True)
    person(g, 8.6, 0.8, 0.9)


@icon("person.wave.2.fill")
def _(g):
    person(g, 9.6, 1, 0.86)
    g.arc(9.6, 8.6, 6.8, -38, 38, w=1.8)
    g.arc(9.6, 8.6, 10.6, -38, 38, w=1.8)


@icon("hand.raised.fill")
def _(g):
    for x, y, h in ((5.2, 7.4, 10), (8.4, 3.6, 12.6), (11.6, 2.6, 13), (14.8, 4.6, 11)):
        g.rect(x, y, 3, h, 1.5, fill=True)
    g.path("M5.2 13 H17.8 V15.4 L19.8 12.6 C20.5 11.7 21.8 11.9 22 13 C22.1 13.7 21.9 14.3 21.5 14.9 L18.2 20 "
           "C17.1 21.4 15.6 22 14 22 H10.2 C7.4 22 5.2 19.8 5.2 17 Z", fill=True)


@icon("accessibility")
def _(g):
    g.circle(12, 12, 10)
    g.circle(12, 6.8, 1.7, fill=True)
    g.line((6.6, 9.6), (12, 10.4), (17.4, 9.6))
    g.line((12, 10.4), (12, 14.2))
    g.line((9, 19), (12, 14.2), (15, 19))


@icon("ear")
def _(g):
    g.path("M6.8 9.2 C6.8 5.6 9.3 2.8 12.8 2.8 C16.3 2.8 18.8 5.6 18.8 9.2 C18.8 12.4 16.6 13.4 15.6 15.2 "
           "C14.8 16.8 14.8 18.8 13.2 20.2 C11.9 21.4 9.6 21.2 8.6 19.6")
    g.path("M10 9.6 C10 7.8 11.2 6.4 12.8 6.4 C14.4 6.4 15.6 7.8 15.6 9.4 C15.6 10.8 14.4 11.4 13.4 12.2", w=1.6)


@icon("key")
def _(g):
    g.circle(7, 12, 4.6)
    g.line((11.6, 12), (21.6, 12), w=2)
    g.line((18.4, 12), (18.4, 15.4), w=2)
    g.line((21.2, 12), (21.2, 14.6), w=2)


SHIELD = "M12 2.4 L19.8 5.4 V11 C19.8 16.2 16.5 19.9 12 21.8 C7.5 19.9 4.2 16.2 4.2 11 V5.4 Z"


@icon("shield.lefthalf.filled")
def _(g):
    g.path(SHIELD)
    g.path("M12 2.4 L4.2 5.4 V11 C4.2 16.2 7.5 19.9 12 21.8 Z", fill=True)


@icon("location.fill")
def _(g):
    g.poly((20.6, 3.4), (3.4, 10.6), (11.4, 12.6), (13.4, 20.6), w=1.6)


def house(g, fill):
    if fill:
        g.path("M12 2.8 L21.4 10.8 C21.8 11.2 21.5 11.8 21 11.8 H19 V19 C19 20.2 18.1 21 17 21 H7 C5.9 21 5 20.2 5 19 "
               "V11.8 H3 C2.5 11.8 2.2 11.2 2.6 10.8 Z", fill=True)
        g.rect(9.8, 14.4, 4.4, 7, 1.2, fill=True, cut=True)
    else:
        g.line((2.8, 11), (12, 3.2), (21.2, 11))
        g.path("M5.4 9 V19 C5.4 19.9 6.1 20.6 7 20.6 H17 C17.9 20.6 18.6 19.9 18.6 19 V9")
        g.line((10, 20.6), (10, 15), (14, 15), (14, 20.6))


icon("house")(lambda g: house(g, False))
icon("house.fill")(lambda g: house(g, True))


# ================================================================== everything else
@icon("tortoise.fill")
def _(g):
    g.path("M2.6 15 C2.6 10 6.2 6.6 10.8 6.6 C15.4 6.6 19 10 19 15 Z", fill=True)
    g.line((2.4, 12.4), (19.2, 12.4), w=1.2, cut=True)
    g.line((8.4, 7.4), (7.4, 12.4), w=1.2, cut=True)
    g.line((13.2, 7.4), (14.2, 12.4), w=1.2, cut=True)
    g.path("M18.2 13.4 C18.6 11.6 19.6 10.6 21 10.6 C22.4 10.6 23 11.8 22.6 13 C22.3 13.9 21.4 14.4 20.2 14.4 Z", fill=True)
    g.rect(4.4, 14.4, 3.4, 4.8, 1.5, fill=True)
    g.rect(13.6, 14.4, 3.4, 4.8, 1.5, fill=True)


@icon("hare.fill")
def _(g):
    g.ellipse(10, 15, 7.4, 5, fill=True)
    g.circle(17.4, 11, 3.8, fill=True)
    g.line((15.8, 8.4), (11.6, 3), w=2.8)
    g.line((18, 7.6), (16.6, 2.4), w=2.8)
    g.circle(2.8, 13.4, 1.9, fill=True)
    g.line((16.2, 17.6), (20.6, 19.4), w=2.6)
    g.line((5.4, 18.8), (10.2, 20.4), w=2.6)
    g.circle(18.6, 10.4, 0.85, fill=True, cut=True)


@icon("camera.macro")
def _(g):
    g.path("M6.6 4.2 C6.6 9.6 8.8 12.6 12 12.6 C15.2 12.6 17.4 9.6 17.4 4.2 L14.6 6.8 L12 2.8 L9.4 6.8 Z", fill=True)
    g.line((12, 12.6), (12, 21.4))
    g.path("M12 19.2 C9.2 19.2 6.8 17.6 6.2 14.8 C9 14.8 11.4 16.4 12 19.2", w=1.6)
    g.path("M12 17.2 C14.8 17.2 17.2 15.6 17.8 12.8 C15 12.8 12.6 14.4 12 17.2", w=1.6)


@icon("target")
def _(g):
    g.circle(12, 12, 9.6)
    g.circle(12, 12, 5.4)
    g.circle(12, 12, 1.8, fill=True)


@icon("plus.forwardslash.minus")
def _(g):
    g.line((6.2, 2.8), (6.2, 10.6), w=2)
    g.line((2.3, 6.7), (10.1, 6.7), w=2)
    g.line((18.6, 3.2), (5.4, 20.8), w=2)
    g.line((13.8, 17.4), (21.6, 17.4), w=2)


@icon("percent")
def _(g):
    g.circle(6.8, 6.8, 3.2)
    g.circle(17.2, 17.2, 3.2)
    g.line((19.2, 3.6), (4.8, 20.4), w=2)


@icon("power")
def _(g):
    g.arc(12, 13, 8.4, -50, 230, w=2.2)
    g.line((12, 2.6), (12, 11.4), w=2.2)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "..", "data", "symbols")
    os.makedirs(out, exist_ok=True)
    for name, fn in ICONS.items():
        g = G()
        fn(g)
        with open(os.path.join(out, name + ".svg"), "w") as f:
            f.write(g.svg(name))
    print(f"{len(ICONS)} symbols -> {os.path.normpath(out)}")


if __name__ == "__main__":
    main()
