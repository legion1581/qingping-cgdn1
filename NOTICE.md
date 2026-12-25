# Third-party components

| What | Where | Licence |
|---|---|---|
| ESP-IDF v5.5.7 `esp_psram` component, with the package-ID-3 change described in its README | `firmware/components/esp_psram/` | Apache-2.0, © Espressif Systems |
| ESP-IDF, esp-homekit-sdk, mDNS (fetched at build time, not in this repository) | `tools/dev.sh` | Apache-2.0, © Espressif Systems |
| esp-homekit-sdk patch (MFi hook) | `firmware/patches/` | Apache-2.0, as the SDK it patches |
| Inter Display glyphs (clock and Overview numbers), rendered to bitmaps | `firmware/components/gfx/fonts.c` | SIL Open Font License 1.1, © The Inter Project Authors |
| DejaVu Sans Condensed Bold glyphs (Bold number font, "%" of Segment and Dots) | `firmware/components/stockui/digit_fonts.c` | Bitstream Vera / DejaVu fonts licence |
| Noto Sans Mono Bold glyphs (Mono number font) | `firmware/components/stockui/digit_fonts.c` | SIL Open Font License 1.1, © Google |
| QR Code generator by Project Nayuki, unchanged (setup code on the screen) | `firmware/components/qrcode/` | MIT, © Project Nayuki |
| QEMU board models and fixes over Espressif QEMU | `sim/qemu/overlay/` | GPL-2.0-or-later |
| Wi-Fi emulation from lcgamboa/qemu (`picsimlab-esp32`), based on a159x36/qemu | `sim/qemu/overlay/hw/misc/esp32_*` | GPL-2.0-or-later |
| BlueZ `btvirt` (downloaded by `tools/btvirt.sh`, not in this repository) | — | GPL-2.0-or-later |

Everything else (firmware, tools, the generated screen artwork and weather icons) is this
project's own work under the MIT licence in `LICENSE`. The RoboLegion logo
(`assets/boot_logo.png`, `firmware/components/stockui/boot_logo.c`) is the author's mark: it is
not covered by the MIT licence; forks should replace it (`tools/gen_boot_logo.py`).

The device photo in `assets/hero.png` is Qingping's own product image, used only to show the
hardware; it is not covered by the MIT licence.

"Qingping" and "HomeKit" are trademarks of their owners. This project is not affiliated with or
endorsed by Qingping or Apple; the device names are used only to say what the firmware runs on
and talks to.
