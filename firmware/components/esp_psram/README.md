# esp_psram: ESP-IDF v5.5.7, patched for package ID 3

A copy of `components/esp_psram` from ESP-IDF v5.5.7 (`test_apps` left out). The project's
copy replaces IDF's own component. It has one change, in `esp32/esp_psram_impl_quad.c`.

**Why.** The ESP32-WROVER-B modules in the CGDN1 have `CHIP_PACKAGE = 3` in eFuse BLOCK0, an ID
Espressif never assigned (known IDs: 0, 1, 2, 4, 5, 6, 7). Upstream PSRAM start-up reads the
package ID to pick the PSRAM pins and calls `abort()` on any ID it doesn't know. That happens
during IDF start-up, before `app_main` and before the power latch (GPIO23) is raised, so a
build with PSRAM enabled restarts every ~0.4 s on a real unit and stays on only while the button
is held. Version 0.2.3 bricked a unit this way (docs/hardware.md, "Package ID 3").

Qingping's own IDF 4.0.3 fork logs the same error and falls back to the D0WD pins. This copy
does the same: package 3 joins the D0WD branch (PSRAM CLK GPIO17, CS GPIO16).

**Updating IDF.** `CMakeLists.txt` stops the build on any IDF version but 5.5.7. To move to
another version, copy that version's `components/esp_psram` here and re-apply the change: add
`CGDN1_PKG_ESP32_WROVER_B` (3) to the `ESP32D0WDQ6 || ESP32D0WDQ5` branch in
`esp32/esp_psram_impl_quad.c`, and keep the guard.

Licence: Apache-2.0, as ESP-IDF (copyright Espressif Systems).
