#!/usr/bin/env python3
"""Builds firmware/components/web/www/index.html from firmware/components/web/src/:
index.tpl.html with @@FAV@@ (favicon + home-screen icon tags, fav.txt), @@QR@@ (the QR-code
encoder, qr.js), @@SUNS@@/@@SUNL@@ (brightness icons) and @@FONTS@@ (the number-font previews:
the FONT-PREVIEWS block that tools/gen_digit_fonts.py keeps in the current index.html).

    tools/build_web.py
"""
import os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "firmware", "components", "web", "src")
OUT = os.path.join(ROOT, "firmware", "components", "web", "www", "index.html")
SUNS = ('<svg width="16" height="16" viewBox="0 0 16 16"><circle cx="8" cy="8" r="2.6" fill="currentColor"/>'
        '<g stroke="currentColor" stroke-width="1.4" stroke-linecap="round"><path d="M8 1.8v1.4M8 12.8v1.4M1.8 8h1.4'
        'M12.8 8h1.4M3.6 3.6l1 1M11.4 11.4l1 1M3.6 12.4l1-1M11.4 4.6l1-1"/></g></svg>')
SUNL = ('<svg width="22" height="22" viewBox="0 0 16 16"><circle cx="8" cy="8" r="3" fill="currentColor"/>'
        '<g stroke="currentColor" stroke-width="1.5" stroke-linecap="round"><path d="M8 .9v2M8 13.1v2M.9 8h2M13.1 8h2'
        'M3 3l1.4 1.4M11.6 11.6 13 13M3 13l1.4-1.4M11.6 4.4 13 3"/></g></svg>')


def main():
    t = open(os.path.join(SRC, "index.tpl.html"), encoding="utf-8").read()
    cur = open(OUT, encoding="utf-8").read()
    m = re.search(r"<!--FONT-PREVIEWS-->.*?<!--/FONT-PREVIEWS-->", cur, re.S)
    if not m:
        sys.exit("no FONT-PREVIEWS block in " + OUT)
    parts = {"@@FAV@@": open(os.path.join(SRC, "fav.txt"), encoding="utf-8").read(),
             "@@QR@@": open(os.path.join(SRC, "qr.js"), encoding="utf-8").read(),
             "@@SUNS@@": SUNS, "@@SUNL@@": SUNL, "@@FONTS@@": m.group(0)}
    for k, v in parts.items():
        if k not in t:
            sys.exit("template lacks " + k)
        t = t.replace(k, v)
    if "@@" in t:
        sys.exit("unfilled placeholder: " + t[t.index("@@"):t.index("@@") + 20])
    open(OUT, "w", encoding="utf-8").write(t)
    print(os.path.relpath(OUT, ROOT), len(t.encode()), "bytes")


if __name__ == "__main__":
    main()
