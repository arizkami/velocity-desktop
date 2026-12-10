#!/usr/bin/env python3
"""Find traffic lights in a screenshot (8-bit RGB/RGBA PNG): prints rows with 3+ red/yellow/green blobs
as (colour, centre x, width). Measures button size and spacing without image libraries."""
import struct, sys, zlib

def load(p):
    d = open(p, 'rb').read(); i = 8; idat = b''
    while i < len(d):
        n, t = struct.unpack('>I4s', d[i:i + 8]); c = d[i + 8:i + 8 + n]; i += 12 + n
        if t == b'IHDR': w, h, bd, ct = struct.unpack('>IIBB', c[:10])
        elif t == b'IDAT': idat += c
    bpp = {2: 3, 6: 4}[ct]; raw = zlib.decompress(idat); st = w * bpp; prev = bytearray(st); rows = []; o = 0
    for y in range(h):
        f = raw[o]; line = bytearray(raw[o + 1:o + 1 + st]); o += 1 + st
        for x in range(st):
            a = line[x - bpp] if x >= bpp else 0; b = prev[x]; c = prev[x - bpp] if x >= bpp else 0
            if f == 1: line[x] = (line[x] + a) & 255
            elif f == 2: line[x] = (line[x] + b) & 255
            elif f == 3: line[x] = (line[x] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line); prev = line
    return w, h, bpp, rows

def col(r, g, b):
    if r > 220 and 70 < g < 120 and b < 120: return 'R'
    if r > 220 and 160 < g < 210 and b < 90: return 'Y'
    if r < 90 and g > 170 and b < 110: return 'G'

w, h, bpp, rows = load(sys.argv[1])
for y in range(h):
    line = rows[y]; runs = []; x = 0
    while x < w:
        c = col(*line[x * bpp:x * bpp + 3])
        if c:
            s = x
            while x < w and col(*line[x * bpp:x * bpp + 3]) == c: x += 1
            runs.append((c, s + (x - s) / 2, x - s))
        x += 1
    big = [r for r in runs if r[2] >= 8]
    if len(big) >= 3: print(y, big)
