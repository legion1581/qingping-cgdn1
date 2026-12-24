#!/usr/bin/env python3
"""Generate the extra number fonts for the sensor screen (setting "Number font").

Stock draws its digits as thin nested outlines (31 x 55 px, components/stockui/stock_assets.c).
These are solid alternatives in the same 55 px digit height, 1 bit per pixel like the stock
artwork, so they sit in the same place on the screen and fit a four-digit CO2 reading:

    1  Bold     DejaVu Sans Condensed Bold   (Bitstream Vera / DejaVu licence)
    2  Mono     Noto Sans Mono Bold          (SIL Open Font License 1.1), tabular digits
    3  Segment  seven-segment, drawn here    (no font file)
    4  Dots     5 x 7 LED dot matrix, drawn here

The licences allow embedding rendered glyphs; the font files are not shipped.

Writes firmware/components/stockui/digit_fonts.{c,h} and the preview images in
firmware/components/web/www/index.html (between the FONT-PREVIEWS markers; font 0 = stock,
read back from stock_assets.c), and a contact sheet for checking by eye:

    tools/gen_digit_fonts.py [--sheet /tmp/fonts.png]

Needs Pillow and the fonts above (Ubuntu: fonts-dejavu-core, fonts-noto-mono or fonts-noto-core);
the "%" of Segment and Dots comes from DejaVu too.
"""
import argparse
import base64
import io
import re
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "firmware/components/stockui"
WEB = ROOT / "firmware/components/web/www/index.html"

H = 55          # digit height, as stock (rows 39..93)
MAX_W = 31      # widest digit, as stock: "9999" must fit the 160 px screen
SS = 4          # supersampling for rendering

FONTS = [
    # name, file, tabular, gap, percent height
    ("Bold", "/usr/share/fonts/truetype/dejavu/DejaVuSansCondensed-Bold.ttf", False, 5, 27),
    ("Mono", "/usr/share/fonts/truetype/noto/NotoSansMono-Bold.ttf", True, 4, 27),
    ("Segment", "segment", True, 5, 27),
    ("Dots", "dots", True, 5, 27),
]
CHARS = "0123456789"


def threshold(img):
    """Grey supersampled image -> 1-bit list of rows (downsampled by SS)."""
    w, h = img.size
    small = img.resize((max(1, round(w / SS)), max(1, round(h / SS))), Image.LANCZOS)
    return [[1 if small.getpixel((x, y)) >= 128 else 0 for x in range(small.width)] for y in range(small.height)]


def trim_cols(rows):
    w = len(rows[0])
    cols = [x for x in range(w) if any(r[x] for r in rows)]
    if not cols:
        return [[0] for _ in rows]
    a, b = cols[0], cols[-1] + 1
    return [r[a:b] for r in rows]


def trim_rows(rows):
    ys = [y for y, r in enumerate(rows) if any(r)]
    return rows[ys[0]:ys[-1] + 1], ys[0]


def center_in(rows, width):
    w = len(rows[0])
    left = (width - w) // 2
    return [[0] * left + r + [0] * (width - w - left) for r in rows]


def render_ttf(path, tabular, pct_h):
    # Size so the union of the digits is H tall.
    probe = ImageFont.truetype(path, 100 * SS)
    tops, bots = [], []
    for ch in CHARS:
        b = probe.getbbox(ch)
        tops.append(b[1])
        bots.append(b[3])
    size = 100 * SS * H * SS / (max(bots) - min(tops)) / SS
    font = ImageFont.truetype(path, round(size * SS))
    asc_top = min(font.getbbox(ch)[1] for ch in CHARS)
    base_bot = max(font.getbbox(ch)[3] for ch in CHARS)

    def glyph(ch, f=font, top=None, bot=None):
        b = f.getbbox(ch)
        top = b[1] if top is None else top
        bot = b[3] if bot is None else bot
        img = Image.new("L", (b[2] - b[0] + 4 * SS, bot - top), 0)
        ImageDraw.Draw(img).text((-b[0] + 2 * SS, -top), ch, font=f, fill=255)
        return img

    digits = {}
    for ch in CHARS:
        digits[ch] = trim_cols(threshold(glyph(ch, top=asc_top, bot=base_bot)))
    # Squeeze horizontally if the widest digit is over MAX_W.
    widest = max(len(r[0]) for r in digits.values())
    if widest > MAX_W:
        k = MAX_W / widest
        for ch in CHARS:
            img = glyph(ch, top=asc_top, bot=base_bot)
            img = img.resize((max(1, round(img.width * k)), img.height), Image.LANCZOS)
            digits[ch] = trim_cols(threshold(img))
        widest = max(len(r[0]) for r in digits.values())
    if tabular:
        for ch in CHARS:
            digits[ch] = center_in(digits[ch], widest)
    k = min(1.0, MAX_W / widest) if widest else 1.0
    point = trim_cols(threshold(glyph(".")))
    point, _ = trim_rows(point)
    minus_img = glyph("\u2212", top=asc_top, bot=base_bot) if font.getbbox("\u2212")[2] > 0 else glyph("-", top=asc_top, bot=base_bot)
    minus = trim_cols(threshold(minus_img))
    minus, minus_y = trim_rows(minus)
    pfont = ImageFont.truetype(path, round(size * SS * pct_h / H))
    percent, _ = trim_rows(trim_cols(threshold(glyph("%", f=pfont))))
    return digits, point, (minus, minus_y), percent


def render_segment(pct_path, pct_h):
    """Seven segments in a MAX_W x H cell, bevelled ends, 1 px between segments."""
    W, T, G = MAX_W, 8, 1   # width, stroke, gap
    S = SS

    def seg_h(d, x0, x1, yc):
        t = T * S / 2
        d.polygon([(x0 * S, yc * S), (x0 * S + t, yc * S - t), (x1 * S - t, yc * S - t), (x1 * S, yc * S),
                   (x1 * S - t, yc * S + t), (x0 * S + t, yc * S + t)], fill=255)

    def seg_v(d, xc, y0, y1):
        t = T * S / 2
        d.polygon([(xc * S, y0 * S), (xc * S + t, y0 * S + t), (xc * S + t, y1 * S - t), (xc * S, y1 * S),
                   (xc * S - t, y1 * S - t), (xc * S - t, y0 * S + t)], fill=255)

    xl, xr = T / 2, W - T / 2
    yt, ym, yb = T / 2, H / 2, H - T / 2
    segs = {
        "a": lambda d: seg_h(d, xl + G, xr - G, yt),
        "b": lambda d: seg_v(d, xr, yt + G, ym - G),
        "c": lambda d: seg_v(d, xr, ym + G, yb - G),
        "d": lambda d: seg_h(d, xl + G, xr - G, yb),
        "e": lambda d: seg_v(d, xl, ym + G, yb - G),
        "f": lambda d: seg_v(d, xl, yt + G, ym - G),
        "g": lambda d: seg_h(d, xl + G, xr - G, ym),
    }
    on = {"0": "abcdef", "1": "bc", "2": "abged", "3": "abgcd", "4": "fgbc", "5": "afgcd",
          "6": "afgedc", "7": "abc", "8": "abcdefg", "9": "abcdfg"}

    def cell(chars):
        img = Image.new("L", (W * S, H * S), 0)
        d = ImageDraw.Draw(img)
        for c in chars:
            segs[c](d)
        return threshold(img)

    digits = {ch: cell(on[ch]) for ch in CHARS}
    point = [[1] * 7 for _ in range(7)]
    minus_full = cell("g")
    minus, minus_y = trim_rows(trim_cols(minus_full))
    return digits, point, (minus, minus_y), percent_from(pct_path, pct_h)


def percent_from(path, pct_h):
    """A "%" pct_h px tall from a font file (for the drawn fonts)."""
    pf = ImageFont.truetype(path, 100 * SS)
    b = pf.getbbox("%")
    pf = ImageFont.truetype(path, round(100 * SS * pct_h * SS / (b[3] - b[1])))
    b = pf.getbbox("%")
    img = Image.new("L", (b[2] - b[0] + 4 * SS, b[3] - b[1]), 0)
    ImageDraw.Draw(img).text((-b[0] + 2 * SS, -b[1]), "%", font=pf, fill=255)
    return trim_rows(trim_cols(threshold(img)))[0]


DOTS = {  # classic 5 x 7 LED digits, top row first
    "0": ["01110", "10001", "10011", "10101", "11001", "10001", "01110"],
    "1": ["00100", "01100", "00100", "00100", "00100", "00100", "01110"],
    "2": ["01110", "10001", "00001", "00010", "00100", "01000", "11111"],
    "3": ["11111", "00010", "00100", "00010", "00001", "10001", "01110"],
    "4": ["00010", "00110", "01010", "10010", "11111", "00010", "00010"],
    "5": ["11111", "10000", "11110", "00001", "00001", "10001", "01110"],
    "6": ["00110", "01000", "10000", "11110", "10001", "10001", "01110"],
    "7": ["11111", "00001", "00010", "00100", "01000", "01000", "01000"],
    "8": ["01110", "10001", "10001", "01110", "10001", "10001", "01110"],
    "9": ["01110", "10001", "10001", "01111", "00001", "00010", "01100"],
    "-": ["00000", "00000", "00000", "11111", "00000", "00000", "00000"],
}


def render_dots(pct_path, pct_h):
    """5 x 7 matrix of rounded dots filling a MAX_W x H cell."""
    S = SS
    px_w, px_h = MAX_W / 5, H / 7          # pitch
    dw, dh = px_w - 1.3, px_h - 1.8        # dot size (1..2 px gaps between dots)

    def cell(pattern):
        img = Image.new("L", (MAX_W * S, H * S), 0)
        d = ImageDraw.Draw(img)
        for r, line in enumerate(pattern):
            for c, v in enumerate(line):
                if v == "1":
                    x0 = (c * px_w + (px_w - dw) / 2) * S
                    y0 = (r * px_h + (px_h - dh) / 2) * S
                    d.rounded_rectangle([x0, y0, x0 + dw * S, y0 + dh * S], radius=min(dw, dh) * S / 4, fill=255)
        return threshold(img)

    digits = {ch: cell(DOTS[ch]) for ch in CHARS}
    dot = cell(["10000"] + ["00000"] * 6)
    point, _ = trim_rows(trim_cols(dot))
    minus, minus_y = trim_rows(trim_cols(cell(DOTS["-"])))
    return digits, point, (minus, minus_y), percent_from(pct_path, pct_h)


def pack(rows):
    w = len(rows[0])
    stride = (w + 7) // 8
    out = []
    for r in rows:
        for i in range(stride):
            v = 0
            for bit in range(8):
                x = i * 8 + bit
                if x < w and r[x]:
                    v |= 0x80 >> bit
            out.append(v)
    return out


def c_bitmap(name, rows, y):
    data = ",".join(f"0x{v:02x}" for v in pack(rows))
    return (f"static const uint8_t {name}_bits[] = {{{data}}};\n"
            f"static const stock_bitmap_t {name} = {{{len(rows[0])}, {len(rows)}, 0, {y}, {name}_bits}};\n")


# ----------------------------------------------------------------------- previews


def stock_font():
    """Stock digits / point / percent from stock_assets.c (for the font-0 preview)."""
    src = (OUT_DIR / "stock_assets.c").read_text()
    out = {}
    for m in re.finditer(r"static const uint8_t (stock_\w+)_bits\[\] = \{([^}]*)\};\s*"
                         r"const stock_bitmap_t \1 = \{(\d+), (\d+),", src):
        name, data, w, h = m.group(1), m.group(2), int(m.group(3)), int(m.group(4))
        vals = [int(v, 16) for v in data.split(",") if v.strip()]
        stride = (w + 7) // 8
        out[name] = [[1 if vals[y * stride + x // 8] & (0x80 >> (x & 7)) else 0 for x in range(w)] for y in range(h)]
    digits = {ch: out[f"stock_digit_{ch}"] for ch in CHARS}
    return digits, out["stock_point"], out["stock_percent"]


def layout(text, digits, point, minus, percent, gap, gap_one=None, pct=False):
    """[(x, y, rows)] as the firmware draws it, centred like stock."""
    items = []
    for ch in text:
        if ch == ".":
            items.append((point, H - len(point)))
        elif ch == "-":
            items.append((minus[0], minus[1]))
        else:
            items.append((digits[ch], 0))
    def g(a, b):
        if gap_one is not None and "." not in (a, b) and ("1" in (a, b)):
            return gap_one
        return gap
    w = 0
    for i, ch in enumerate(text):
        w += len(items[i][0][0])
        if i + 1 < len(text) and ch != ".":
            w += g(ch, text[i + 1])
    x = 80 - w // 2 - 1
    out = []
    for i, ch in enumerate(text):
        if i:
            x += g(text[i - 1], ch)
        rows, y = items[i]
        out.append((x, y, rows))
        x += len(rows[0])
    if pct:
        out.append((x + gap, H - len(percent), percent))
    return out


def preview_png(samples, scale=2):
    """One 160-px-wide strip per sample, white on black like the panel."""
    img = Image.new("L", (160, (H + 8) * len(samples) + 8), 0)
    px = img.load()
    for si, placed in enumerate(samples):
        y0 = 8 + si * (H + 8)
        for x, y, rows in placed:
            for ry, r in enumerate(rows):
                for rx, v in enumerate(r):
                    X, Y = x + rx, y0 + y + ry
                    if v and 0 <= X < 160 and 0 <= Y < img.height:
                        px[X, Y] = 255
    img = img.resize((img.width * scale, img.height * scale), Image.NEAREST).convert("1")
    buf = io.BytesIO()
    img.save(buf, "PNG", optimize=True)
    return img, base64.b64encode(buf.getvalue()).decode()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--sheet", help="also write a contact sheet PNG here")
    a = ap.parse_args()

    fonts = []
    for name, path, tabular, gap, pct_h in FONTS:
        if path == "segment":
            d, p, m, pc = render_segment(FONTS[0][1], pct_h)
        elif path == "dots":
            d, p, m, pc = render_dots(FONTS[0][1], pct_h)
        else:
            if not Path(path).exists():
                sys.exit(f"missing font {path}")
            d, p, m, pc = render_ttf(path, tabular, pct_h)
        for ch in CHARS:
            assert len(d[ch]) == H, (name, ch, len(d[ch]))
            assert len(d[ch][0]) <= MAX_W, (name, ch, len(d[ch][0]))
        fonts.append((name, d, p, m, pc, gap))

    h = ["// Generated by tools/gen_digit_fonts.py. Do not edit.",
         "// Extra number fonts for the sensor screen (setting digit_font 1..DIGIT_FONT_COUNT; 0 = stock).",
         "#pragma once", '#include "stock_assets.h"', "",
         "typedef struct {",
         "  const char *name;",
         "  const stock_bitmap_t *digit[10];  // H tall; y = 0",
         "  const stock_bitmap_t *point;      // y: top row below the digit top",
         "  const stock_bitmap_t *minus;",
         "  const stock_bitmap_t *percent;",
         "  uint8_t gap;                      // px between characters",
         "} digit_font_t;", "",
         f"#define DIGIT_FONT_COUNT {len(fonts)}",
         "extern const digit_font_t digit_fonts[DIGIT_FONT_COUNT];", ""]
    c = ["// Generated by tools/gen_digit_fonts.py. Do not edit.",
         "// Bold rendered from DejaVu Sans Condensed Bold (Bitstream Vera / DejaVu licence), Mono from",
         "// Noto Sans Mono Bold (SIL OFL 1.1); Segment and Dots are drawn by the generator.",
         '#include "digit_fonts.h"', ""]
    for fi, (name, d, p, m, pc, gap) in enumerate(fonts, 1):
        for ch in CHARS:
            c.append(c_bitmap(f"f{fi}_d{ch}", d[ch], 0))
        c.append(c_bitmap(f"f{fi}_point", p, H - len(p)))
        c.append(c_bitmap(f"f{fi}_minus", m[0], m[1]))
        c.append(c_bitmap(f"f{fi}_percent", pc, H - len(pc)))
    c.append("const digit_font_t digit_fonts[DIGIT_FONT_COUNT] = {")
    for fi, (name, *_rest) in enumerate(fonts, 1):
        gap = _rest[-1]
        digs = ", ".join(f"&f{fi}_d{ch}" for ch in CHARS)
        c.append(f'    {{"{name}", {{{digs}}}, &f{fi}_point, &f{fi}_minus, &f{fi}_percent, {gap}}},')
    c.append("};")
    (OUT_DIR / "digit_fonts.h").write_text("\n".join(h))
    (OUT_DIR / "digit_fonts.c").write_text("\n".join(c) + "\n")

    # Previews: CO2 "1234" and temperature "23.8"; stock first.
    sd, sp, spc = stock_font()
    stock_minus = ([[1] * 31] + [[1] + [0] * 29 + [1]] * 2 + [[1, 0, 0] + [1] * 25 + [0, 0, 1]] * 2
                   + [[1] + [0] * 29 + [1]] * 2 + [[1] * 31], 24)  # two nested outlines, as stockui dash()
    previews = [("Classic", [layout("1234", sd, sp, stock_minus, spc, 6, 12), layout("23.8", sd, sp, stock_minus, spc, 6, 12)])]
    for name, d, p, m, pc, gap in fonts:
        previews.append((name, [layout("1234", d, p, m, pc, gap), layout("23.8", d, p, m, pc, gap)]))
    html = []
    sheet = []
    for i, (name, samples) in enumerate(previews):
        img, b64 = preview_png(samples)
        sheet.append(img)
        html.append(f'<label class="pick"><input type="radio" name="font" value="{i}">'
                    f'<img alt="{name}" src="data:image/png;base64,{b64}"><span>{name}</span></label>')
    page = WEB.read_text()
    start, end = "<!--FONT-PREVIEWS-->", "<!--/FONT-PREVIEWS-->"
    if start not in page:
        sys.exit(f"{WEB}: no {start} marker")
    a0 = page.index(start) + len(start)
    a1 = page.index(end)
    WEB.write_text(page[:a0] + "\n" + "\n".join(html) + "\n" + page[a1:])
    print(f"wrote {OUT_DIR / 'digit_fonts.c'} ({len(fonts)} fonts), previews in {WEB.name}")

    if a.sheet:
        w = sum(i.width for i in sheet) + 10 * (len(sheet) - 1)
        out = Image.new("1", (w, max(i.height for i in sheet)), 1)
        x = 0
        for i in sheet:
            out.paste(i, (x, 0))
            x += i.width + 10
        out.save(a.sheet)
        print("sheet:", a.sheet)


if __name__ == "__main__":
    main()
