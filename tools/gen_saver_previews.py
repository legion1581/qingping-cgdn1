#!/usr/bin/env python3
"""Previews of the screensavers for the settings page.

Compiles components/saver with firmware/test/saver_host.c for the host and renders a few
seconds of each style exactly as the firmware draws it, as the 1-bit panel shows it (level >= 4,
oled.c). Writes firmware/components/web/www/saver_previews.bin, which the device serves as
/saver.bin and the page plays on a canvas:

    per style: u16 frames, u16 ms per frame, u32 n, then n bytes of zlib data holding the frames
    as 1-bit bitmaps (160 x 128, MSB = left), each XORed with the one before (the first with
    an empty screen). Little-endian.

    tools/gen_saver_previews.py [--sheet PATH]   (PATH: a PNG with frames of each, to check)
"""
import argparse, os, struct, subprocess, tempfile, zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
C = os.path.join(ROOT, "firmware", "components")
OUT = os.path.join(C, "web", "www", "saver_previews.bin")
W, H = 160, 128
FB = W * H // 2
# (style, frames, ticks per frame, ms per tick): the screensavers offered (2, Overview, went in
# 0.2.37), then the Carousel and Tiles themes (saver_host styles 100 / 101). The page's canvases
# take them in this order (data-prev).
ENTRIES = [(0, 120, 1, 50), (1, 100, 3, 50), (3, 60, 1, 40), (4, 1, 1, 1000), (5, 1, 1, 1000),
           (100, 0, 1, 50), (101, 0, 1, 50)]
SKIP = 0


def build(tmp):
    exe = os.path.join(tmp, "saver_host")
    srcs = [os.path.join(ROOT, "firmware", "test", "saver_host.c")] + [
        os.path.join(C, p) for p in ("saver/saver.c", "tiles/tiles.c", "stockui/stockui.c", "stockui/stock_assets.c",
                                     "stockui/digit_fonts.c", "stockui/weather_icons.c", "stockui/boot_logo.c", "gfx/gfx.c", "gfx/fonts.c", "gfx/vfont.c", "levels/levels.c")]
    inc = [f"-I{os.path.join(C, d)}" for d in ("gfx", "stockui", "levels", "saver", "tiles")]
    subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-O2", *inc, *srcs, "-lm", "-o", exe], check=True)
    return exe


def bitmaps(raw):
    out = []
    for k in range(len(raw) // FB):
        fb = raw[k * FB:(k + 1) * FB]
        bits = bytearray(W * H // 8)
        for y in range(H):
            row = fb[y * (W // 2):(y + 1) * (W // 2)]
            for x in range(W):
                if (row[x >> 1] >> ((x & 1) * 4)) & 15 >= 4:
                    bits[(y * W + x) >> 3] |= 0x80 >> (x & 7)
        out.append(bytes(bits))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sheet")
    a = ap.parse_args()
    blob, sheet = bytearray(), []
    with tempfile.TemporaryDirectory() as tmp:
        exe = build(tmp)
        for s, n, ticks, period in ENTRIES:
            raw = os.path.join(tmp, f"s{s}.raw")
            subprocess.run([exe, str(s), str(n), str(ticks), "0", raw, str(SKIP)], check=True, stdout=subprocess.DEVNULL)
            frames = bitmaps(open(raw, "rb").read())
            prev, delta = bytes(W * H // 8), bytearray()
            for f in frames:
                delta += bytes(x ^ y for x, y in zip(f, prev))
                prev = f
            z = zlib.compress(bytes(delta), 9)
            blob += struct.pack("<HHI", len(frames), ticks * period, len(z)) + z
            sheet.append(frames)
            print(f"style {s}: {len(frames)} frames x {ticks * period} ms, {len(z)} bytes")
    open(OUT, "wb").write(blob)
    print(f"{os.path.relpath(OUT, ROOT)}: {len(blob)} bytes")
    if a.sheet:
        from PIL import Image
        cols = 8
        im = Image.new("L", (cols * (W + 4), len(sheet) * (H + 4)), 60)
        for i, frames in enumerate(sheet):
            for j in range(cols):
                f = frames[j * len(frames) // cols]
                im.paste(Image.frombytes("1", (W, H), f).convert("L"), (j * (W + 4), i * (H + 4)))
        im.save(a.sheet)


if __name__ == "__main__":
    main()
