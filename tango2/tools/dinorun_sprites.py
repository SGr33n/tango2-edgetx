#!/usr/bin/env python3
"""Regenerate the sprite block of dinorun.lua from Chrome's 1x offline sprite sheet.

Usage: dinorun_sprites.py [-s SCALE] [--patch SCRIPT.lua ...]
  SCALE = screen pixels per Chrome pixel (default 2/3; 1/2 was the first version). Without
  --patch the Lua text is printed. With --patch the sprite block between the
  "-- BEGIN SPRITES" and "-- END SPRITES" markers of each script is replaced, and the
  SCALE / XO / YO lines are updated to match.
The sheet (components/neterror/resources/images/default_100_percent/offline/
100-offline-sprite.png in chromium) is downloaded next to this script when missing.
Needs Pillow. Each sprite is a string of horizontal runs of 3 bytes (y, x1, x2, all + 35).
"""
import argparse, os, re, urllib.request
from fractions import Fraction
from PIL import Image

URL = ("https://raw.githubusercontent.com/chromium/chromium/main/components/neterror/resources/"
       "images/default_100_percent/offline/100-offline-sprite.png")
SHEET = os.path.join(os.path.dirname(os.path.abspath(__file__)), "chrome-offline-sprite.png")

# name, x, y, w, h (sheet pixels), ink threshold (0-255 luminance below which a pixel is ink)
TREX = (848, 2, 44, 47)
SPRITES = [
    ("T_STAND", 848 + 0,   2, 44, 47, 170), ("T_BLINK", 848 + 44,  2, 44, 47, 170),
    ("T_RUN1",  848 + 88,  2, 44, 47, 170), ("T_RUN2",  848 + 132, 2, 44, 47, 170),
    ("T_CRASH", 848 + 220, 2, 44, 47, 170),
    ("T_DUCK1", 848 + 264, 2, 59, 47, 170), ("T_DUCK2", 848 + 323, 2, 59, 47, 170),
    ("CS1", 228, 2, 17, 35, 170), ("CS2", 228, 2, 34, 35, 170), ("CS3", 228, 2, 51, 35, 170),
    ("CL1", 332, 2, 25, 50, 170), ("CL2", 332, 2, 50, 50, 170), ("CL3", 332, 2, 75, 50, 170),
    ("P1", 134, 2, 46, 40, 170), ("P2", 180, 2, 46, 40, 170),
    ("CLOUD", 86, 2, 46, 14, 240),
    ("HZ0A", 2, 54, 300, 12, 235), ("HZ0B", 302, 54, 300, 12, 235),
    ("HZ1A", 602, 54, 300, 12, 235), ("HZ1B", 902, 54, 300, 12, 235),
]


def load():
    if not os.path.exists(SHEET):
        urllib.request.urlretrieve(URL, SHEET)
    im = Image.open(SHEET).convert("RGBA")
    return im.size, list(im.getdata())


def resample(px, size, x0, y0, w, h, thr, s, cov=0.5):
    sw, sh = size
    def ink(x, y):
        if not (0 <= x < sw and 0 <= y < sh):
            return False
        p = px[y * sw + x]
        return p[3] > 0 and (p[0] + p[1] + p[2]) / 3 < thr
    W, H = max(1, round(w * s)), max(1, round(h * s))
    rows = []
    for j in range(H):
        row = []
        for i in range(W):
            xa, xb, ya, yb = i / s, (i + 1) / s, j / s, (j + 1) / s
            tot = on = 0.0
            for yy in range(int(ya), min(h, int(yb) + 1)):
                oy = min(yb, yy + 1) - max(ya, yy)
                for xx in range(int(xa), min(w, int(xb) + 1)):
                    ox = min(xb, xx + 1) - max(xa, xx)
                    if ox <= 0 or oy <= 0:
                        continue
                    tot += ox * oy
                    if ink(x0 + xx, y0 + yy):
                        on += ox * oy
            row.append(tot > 0 and on / tot >= cov)
        rows.append(row)
    return rows


def eyes(px, size, x0, y0, w, h, thr):
    """Centres of 2x2 holes ringed by ink: the T-Rex eye, which averaging at a scale below 1
    would otherwise fill in."""
    sw, sh = size
    def ink(x, y):
        p = px[y * sw + x]
        return p[3] > 0 and (p[0] + p[1] + p[2]) / 3 < thr
    out = []
    for j in range(1, h - 3):
        for i in range(1, w - 3):
            hole = [(i, j), (i + 1, j), (i, j + 1), (i + 1, j + 1)]
            ring = [(i - 1, j), (i - 1, j + 1), (i + 2, j), (i + 2, j + 1),
                    (i, j - 1), (i + 1, j - 1), (i, j + 2), (i + 1, j + 2)]
            if (not any(ink(x0 + x, y0 + y) for x, y in hole)
                    and all(ink(x0 + x, y0 + y) for x, y in ring)):
                out.append((i + 1, j + 1))
    return out


def lua_str(d):
    out = []
    for c in d:
        o = ord(c)
        out.append("\\%03d" % o if o in (34, 92) or o < 32 or o > 126 else c)
    return "".join(out)


def encode(bm):
    d = ""
    for y, r in enumerate(bm):
        x = 0
        while x < len(r):
            if r[x]:
                x2 = x
                while x2 + 1 < len(r) and r[x2 + 1]:
                    x2 += 1
                d += chr(35 + y) + chr(35 + x) + chr(35 + x2)
                x = x2 + 1
            else:
                x += 1
    return d


def block(s):
    size, px = load()
    lines = []
    for name, x, y, w, h, thr in SPRITES:
        # 1-pixel lines (ground, cloud outline) would vanish at 50% coverage
        cov = 0.25 if name.startswith(("HZ", "CLOUD")) else 0.5
        bm = resample(px, size, x, y, w, h, thr, s, cov)
        if name.startswith("T_"):
            for ex, ey in eyes(px, size, x, y, w, h, thr):
                bm[min(len(bm) - 1, int(ey * s))][min(len(bm[0]) - 1, int(ex * s))] = False
        lines.append('local %s = { w = %d, h = %d, ox = 0, oy = 0, d = "%s" }'
                     % (name, len(bm[0]), len(bm), lua_str(encode(bm))))
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-s", "--scale", default="2/3")
    ap.add_argument("--patch", nargs="*")
    a = ap.parse_args()
    s = Fraction(a.scale)
    text = block(float(s))
    if not a.patch:
        print(text)
        return
    for p in a.patch:
        src = open(p, encoding="latin-1").read()
        src = re.sub(r"(-- BEGIN SPRITES\n).*?(\n-- END SPRITES)",
                     lambda m: m.group(1) + text + m.group(2), src, flags=re.S)
        src = re.sub(r"local SCALE = [^\n]*", "local SCALE = %s" % a.scale.replace(" ", ""), src)
        open(p, "w", encoding="latin-1").write(src)


main()
