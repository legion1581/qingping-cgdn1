#!/usr/bin/env python3
"""Screen artwork for the classic page layout: digits, decimal point, percent sign, page labels
and header icons, drawn here from simple shapes (original drawings, 1 bit per pixel).

Writes firmware/components/stockui/stock_assets.c. Each bitmap keeps the size and the place on
screen the layout code expects (stock_assets.h); --sheet saves a preview.

Digits: the strokes of a squared seven-segment figure, merged into one shape and drawn as three
nested outlines (the edge and 3 px in, so 2 px gaps that stay clear on the 1-bit panel) with a dark
core.

    tools/gen_ui_assets.py [--sheet PNG]
"""
import argparse, os
from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "firmware", "components", "stockui", "stock_assets.c")

DIGIT_W, DIGIT_H, T = 31, 55, 11  # digit box and stroke width
DIGIT_TOP = 39
DIGIT_X = {0: 38, 1: 16, 2: 25, 3: 8, 4: 45, 5: 75, 6: 62, 7: 82, 8: 108, 9: 119}  # layout reference x


def segments(w, h, t):
    mid = (h - t) // 2
    return {
        "a": (0, 0, w, t), "d": (0, h - t, w, t), "g": (0, mid, w, t),
        "f": (0, 0, t, mid + t), "b": (w - t, 0, t, mid + t),
        "e": (0, mid, t, h - mid), "c": (w - t, mid, t, h - mid),
    }


DIGITS = {0: "abcdef", 2: "abged", 3: "abgcd", 4: "fgbc", 5: "afgcd", 6: "afgecd", 7: "abc", 8: "abcdefg", 9: "abfgcd"}


def rings(mask):
    """Lit where the chessboard distance to the outside is 0 or 3 (two nested outlines, 2 px apart)."""
    w, h = mask.size
    m = mask.load()
    cur = {(x, y) for y in range(h) for x in range(w) if m[x, y]}
    out = Image.new("1", (w, h), 0)
    o = out.load()
    depth = 0
    while cur:
        # the pixels of cur next to the outside (or the box edge) form this depth's ring
        edge = {(x, y) for (x, y) in cur
                if any((x + dx, y + dy) not in cur for dx in (-1, 0, 1) for dy in (-1, 0, 1))}
        if depth in (0, 3):
            for x, y in edge:
                o[x, y] = 1
        cur -= edge
        depth += 1
    return out


def digit(n):
    if n == 1:
        im = Image.new("1", (10, DIGIT_H), 0)
        ImageDraw.Draw(im).rectangle((0, 0, 9, DIGIT_H - 1), fill=1)
        return rings(im)
    im = Image.new("1", (DIGIT_W, DIGIT_H), 0)
    dr = ImageDraw.Draw(im)
    seg = segments(DIGIT_W, DIGIT_H, T)
    for s in DIGITS[n]:
        x, y, w, h = seg[s]
        dr.rectangle((x, y, x + w - 1, y + h - 1), fill=1)
    return rings(im)


# Small label font: 1-pixel squared strokes, 15 px high. Each glyph: width, list of lines.
H = 15
GLYPHS = {
    "P": (9, [(0, 0, 0, 14), (0, 0, 8, 0), (8, 0, 8, 7), (0, 7, 8, 7)]),
    "M": (11, [(0, 0, 0, 14), (0, 0, 10, 0), (10, 0, 10, 14), (5, 0, 5, 10)]),
    "2": (9, [(0, 0, 8, 0), (8, 0, 8, 7), (0, 7, 8, 7), (0, 7, 0, 14), (0, 14, 8, 14)]),
    "5": (9, [(0, 0, 8, 0), (0, 0, 0, 7), (0, 7, 8, 7), (8, 7, 8, 14), (0, 14, 8, 14)]),
    "1": (5, [(4, 0, 4, 14), (1, 0, 4, 0)]),
    "0": (9, [(0, 0, 8, 0), (0, 0, 0, 14), (8, 0, 8, 14), (0, 14, 8, 14)]),
    "C": (9, [(0, 0, 8, 0), (0, 0, 0, 14), (0, 14, 8, 14)]),
    "O": (9, [(0, 0, 8, 0), (0, 0, 0, 14), (8, 0, 8, 14), (0, 14, 8, 14)]),
    ".": (2, [(0, 13, 1, 13), (0, 14, 1, 14)]),
}
SMALL_2 = (6, [(0, 6, 5, 6), (5, 6, 5, 10), (0, 10, 5, 10), (0, 10, 0, 14), (0, 14, 5, 14)])  # CO2 subscript


def label(text, w, subscript_last=False):
    im = Image.new("1", (w, H), 0)
    dr = ImageDraw.Draw(im)
    glyphs = [GLYPHS[c] for c in text]
    if subscript_last:
        glyphs[-1] = SMALL_2
    gap = 3
    total = sum(g[0] for g in glyphs) + gap * (len(glyphs) - 1)
    x = (w - total) // 2
    for gw, lines in glyphs:
        for x0, y0, x1, y1 in lines:
            dr.line((x + x0, y0, x + x1, y1), fill=1)
        x += gw + gap
    return im


def thermometer():
    im = Image.new("1", (7, 15), 0)
    dr = ImageDraw.Draw(im)
    dr.line((2, 1, 2, 9), fill=1)
    dr.line((4, 1, 4, 9), fill=1)
    dr.point((3, 0), fill=1)
    dr.ellipse((0, 8, 6, 14), outline=1)
    dr.line((3, 5, 3, 11), fill=1)  # the reading
    dr.rectangle((2, 10, 4, 12), fill=1)
    return im


def droplet():
    im = Image.new("1", (9, 15), 0)
    dr = ImageDraw.Draw(im)
    dr.ellipse((0, 6, 8, 14), outline=1)
    dr.line((4, 0, 0, 8), fill=1)
    dr.line((4, 0, 8, 8), fill=1)
    dr.rectangle((1, 7, 7, 9), fill=0)
    dr.ellipse((0, 6, 8, 14), outline=1)
    dr.rectangle((1, 6, 7, 8), fill=0)
    dr.line((1, 6, 4, 1), fill=1)
    dr.line((7, 6, 4, 1), fill=1)
    dr.line((2, 10, 2, 11), fill=1)  # highlight
    return im


def wifi():
    """Three arcs and a dot, drawn as straight lines: a flat top and 45-degree legs, nested around
    the dot. Rows: outer 1..4, middle 5..8, inner 9..11, dot 12..14 (stockui shows fewer arcs for a
    weaker signal by starting at a lower row)."""
    im = Image.new("1", (19, 15), 0)
    dr = ImageDraw.Draw(im)
    for top, half, legs in ((1, 6, 3), (5, 3, 3), (9, 1, 2)):
        dr.line((9 - half, top, 9 + half, top), fill=1)
        dr.line((9 - half - 1, top + 1, 9 - half - legs, top + legs), fill=1)
        dr.line((9 + half + 1, top + 1, 9 + half + legs, top + legs), fill=1)
    dr.rectangle((8, 12, 10, 14), fill=1)
    return im


def bolt():
    im = Image.new("1", (4, 8), 0)
    for x, y in ((3, 0), (2, 1), (1, 2), (0, 3), (1, 3), (2, 3), (3, 3), (3, 4), (2, 5), (1, 6), (0, 7)):
        im.putpixel((x, y), 1)
    return im


def battery():
    im = Image.new("1", (11, 6), 0)
    dr = ImageDraw.Draw(im)
    dr.rectangle((0, 0, 9, 5), fill=1)
    dr.line((10, 2, 10, 3), fill=1)
    return im


def percent():
    im = Image.new("1", (15, 15), 0)
    dr = ImageDraw.Draw(im)
    dr.rectangle((0, 0, 4, 4), outline=1)
    dr.rectangle((10, 10, 14, 14), outline=1)
    dr.line((14, 0, 0, 14), fill=1)
    return im


def point():
    im = Image.new("1", (3, 3), 0)
    ImageDraw.Draw(im).rectangle((0, 0, 2, 2), fill=1)
    return im


def pack(im):
    w, h = im.size
    stride = (w + 7) // 8
    b = bytearray(stride * h)
    for y in range(h):
        for x in range(w):
            if im.getpixel((x, y)):
                b[y * stride + x // 8] |= 0x80 >> (x & 7)
    return b


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sheet")
    a = ap.parse_args()
    items = []  # (name, image, x, y)
    for n in range(10):
        items.append((f"stock_digit_{n}", digit(n), DIGIT_X[n], DIGIT_TOP))
    items += [
        ("stock_point", point(), 99, 91),
        ("stock_percent", percent(), 119, 79),
        ("stock_label_pm25", label("PM2.5", 56), 53, 110),
        ("stock_label_pm10", label("PM10", 48), 57, 110),
        ("stock_label_co2", label("CO2", 38, subscript_last=True), 62, 110),
        ("stock_label_temp", thermometer(), 77, 110),
        ("stock_label_rh", droplet(), 76, 110),
        ("stock_wifi", wifi(), 7, 5),
        ("stock_bolt", bolt(), 136, 7),
        ("stock_battery_full", battery(), 146, 9),
    ]
    out = ["// Generated by tools/gen_ui_assets.py: original drawings for the classic page layout.",
           "// Do not edit; change the generator.", '#include "stock_assets.h"', ""]
    for name, im, x, y in items:
        w, h = im.size
        rows = ",".join(f"0x{v:02x}" for v in pack(im))
        out.append(f"// {name}: {w} x {h} at ({x}, {y})")
        out.append(f"static const uint8_t {name}_bits[] = {{{rows}}};")
        out.append(f"const stock_bitmap_t {name} = {{{w}, {h}, {x}, {y}, {name}_bits}};")
        out.append("")
    open(OUT, "w").write("\n".join(out))
    print(f"{os.path.relpath(OUT, ROOT)}: {len(items)} bitmaps")
    if a.sheet:
        W = sum(im.size[0] + 6 for _, im, _, _ in items)
        sh = Image.new("L", (W, 60), 60)
        x = 0
        for _, im, _, _ in items:
            sh.paste(im.convert("L"), (x, 0))
            x += im.size[0] + 6
        sh.resize((W * 3, 180), Image.NEAREST).save(a.sheet)


if __name__ == "__main__":
    main()
