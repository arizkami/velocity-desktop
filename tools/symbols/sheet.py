#!/usr/bin/env python3
"""Contact sheet of a symbol directory: tools/symbols/sheet.py SVG-DIR OUT.png [columns] [--dark] [--big]"""
import os
import re
import sys

import gi
gi.require_version("GdkPixbuf", "2.0")
from gi.repository import GdkPixbuf  # noqa: E402


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    dark = "--dark" in sys.argv
    src, out = args[0], args[1]
    cols = int(args[2]) if len(args) > 2 else 10
    names = sorted(f[:-4] for f in os.listdir(src) if f.endswith(".svg"))
    cw, ch, box = (264, 200, 120) if "--big" in sys.argv else (132, 112, 44)
    rows = (len(names) + cols - 1) // cols
    W, H = cols * cw + 32, rows * ch + 32
    bg, fg, lab = ("#1c1c1e", "#f2f2f7", "#98989d") if dark else ("#f5f5f7", "#1d1d1f", "#6e6e73")
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}">',
             f'<rect width="{W}" height="{H}" fill="{bg}"/>']
    for i, n in enumerate(names):
        s = open(os.path.join(src, n + ".svg")).read()
        vb = re.search(r'viewBox="([^"]+)"', s).group(1).split()
        vw, vh = float(vb[2]), float(vb[3])
        k = box / max(vw, vh, 1)
        x = 16 + (i % cols) * cw + (cw - vw * k) / 2
        y = 16 + (i // cols) * ch + 14 + (box - vh * k) / 2
        inner = s[s.index("<mask"):s.rindex("</svg>")]
        inner = inner.replace('id="m', f'id="m{i}').replace("url(#m", f"url(#m{i}").replace("currentColor", fg)
        parts.append(f'<svg x="{x:.2f}" y="{y:.2f}" width="{vw * k:.2f}" height="{vh * k:.2f}" '
                     f'viewBox="{" ".join(vb)}" overflow="visible">{inner}</svg>')
        label = n if len(n) <= 22 else n[:21] + "…"
        parts.append(f'<text x="{16 + (i % cols) * cw + cw / 2}" y="{16 + (i // cols) * ch + ch - 24}" font-family="sans-serif" '
                     f'font-size="10" fill="{lab}" text-anchor="middle">{label}</text>')
    parts.append("</svg>")
    data = "\n".join(parts).encode()
    ld = GdkPixbuf.PixbufLoader.new_with_type("svg")
    ld.write(data)
    ld.close()
    ld.get_pixbuf().savev(out, "png", [], [])
    print(f"{len(names)} symbols -> {out}")


if __name__ == "__main__":
    main()
