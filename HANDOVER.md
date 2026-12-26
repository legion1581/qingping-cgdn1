# CGDN1 project — handover

Handover for an agent continuing this project. Read `README.md` and `docs/hardware.md` first;
this file is the working state, the remaining research, and the things that will bite you.

## What this is

A QEMU workbench for the **Qingping Air Monitor Lite (CGDN1)**, ESP32‑WROVER‑B, 4 MB flash.
Goal: the user's own ESP32 firmware with Home Assistant, flashed **without opening the glued
case**, plus a **no‑open full‑flash backup** of their unit first. Nothing has been flashed to
the real device.

- Repo lives on the SFTP share: `…/Work/dev/qingping_cgdn1` (git; **commit locally after every
  change, never push, no Claude co‑author** — user's standing rule).
- Docker cannot bind‑mount the gvfs share, so `tools/dev.sh` mirrors the repo to a local cache
  `~/.cache/qingping_cgdn1` (`$CACHE`) and builds from there.

## Environment / how to run

```
tools/dev.sh qemu        # build/rebuild QEMU (Espressif fork + our overlay) -> $CACHE/qemu-install
tools/dev.sh fw          # build our firmware (IDF 5.5.7 in docker)
tools/dev.sh reader      # build the flash-reader app -> reader.bin + reader.ota.bin (+CRC)
tools/dev.sh image       # assemble our 4 MB flash.bin
tools/dev.sh sim [--flash NAME]   # bridge + QEMU, http://127.0.0.1:8080
tools/dev.sh stock DUMP  # run a 4 MB stock dump (adds factory_record + hap factory_nvs, sim patch)
tools/dev.sh dumptest    # rehearse the backup end-to-end (reader in inactive slot, verify dump)
```

- Add `CGDN1_QEMU_ARGS="-gdb tcp:127.0.0.1:1234"` to `dev.sh sim` to expose a gdb stub.
  Add `-S` to pause at reset when breakpoints must be installed before the first instruction.
  `CGDN1_BT_TRACE=1` traces HCI; `CGDN1_I2C_TRACE`/`CGDN1_SPI_TRACE` for buses.
- GDB: use the one in the IDF docker image (`espressif/idf:v5.5.7`,
  `xtensa-esp32-elf-gdb`). **It has NO Python** — use gdb command files with breakpoint
  `commands`/`end`, not `source *.py`. Pattern that works: `-batch -x file.gdb`.
- Stock logs on **UART1** (bridge tags `[u1]`), our firmware on UART0 (`[u0]`).
- The sim's emulated Wi‑Fi AP is `CGDN1-Sim` (open); the host is `10.0.2.2` from the guest
  (QEMU user‑net → host 127.0.0.1). BLE goes through `tools/btvirt.sh` (virtual controller;
  currently `hci2`, but query it with `tools/btvirt.sh status`). Never touch the user's real
  adapters (hci0/hci1).

## Proven — including the complete MQTT OTA and backup

1. **Own firmware** runs in QEMU with screen/touch/sensors/LED/power + Wi‑Fi.
2. **Stock 4.8.5** runs fully (`tools/dev.sh stock <dump>`): logo → sensor pages, Wi‑Fi, BLE
   beacons, HomeKit WAC, long‑touch network reset → pairing. Catskull's redacted dump is the
   test image; `tools/hap_factory_nvs.py` seeds a blank `factory_nvs` so HomeKit init doesn't
   crash‑loop.
3. **No‑open backup, reader side (`reader/`, `tools/dev.sh dumptest`) — PROVEN.** An IDF‑5.5
   reader app boots under the **real stock IDF‑4.0.3 bootloader** from the inactive OTA slot and
   streams the whole 4 MB out; `dump_receiver.py` verifies it byte‑for‑byte. `reader.ota.bin`
   passes stock's own OTA validator (nemethhh's `cgdn1_ota_push.py` checks).
4. **BLE Private‑Access provisioning — PROVEN through the emulated stack.** `sim_ble_provision.py`
   discovers the Qingping service `22210000-554a-4546-5542-46534450464d`, writes Wi‑Fi + token +
   MQTT broker + topics; stock applies the Wi‑Fi and joins `CGDN1-Sim`.
5. **Complete MQTT type‑23 OTA and reader dump — PROVEN.** Stock's separate APP_MQTT gateway
   subscribed, accepted type‑23, downloaded `reader.ota.bin` over HTTP, wrote it to the inactive
   slot at 100%, rebooted into `cgdn1_reader`, and streamed a valid 4 MB dump. Receiver CRC was
   `7ceff088` on both ends; the dump matched the running `stock-live.bin` byte‑for‑byte
   (SHA‑256 `6cd7d077352296d595f46793e636d5fd53271fbf524f7622343af70c4a6a8e15`).

## The OTA completes on unmodified stock — NO patches needed (corrected 2026-12-17)

The earlier belief that the OTA needed three gdb patches (seed broker strings, skip the reboot,
force the PSRAM write) was **wrong**. All three are simulator conveniences for forcing a run out
of a fragmented mid-session state; **none are required on a real device or on a fresh sim boot.**
What actually happens on unmodified stock:

1. **The broker config persists** — not RAM-only. BLE Private-Access provisioning writes it into
   the **`test` partition config store** at ~`0x3D15A4` (ServerIp/Port/ClientId/User/Pass/Rx/Tx),
   below the factory record at `0x3D2000`. It survives reboot. (Earlier "only the SSID reaches
   `nvs`" was a misread: the broker strings live in `test`, not `nvs`.)
2. **Stock's post-binding reboot (`绑定重启回调`) is fine — do NOT suppress it.** It is actually
   helpful: it hands the OTA a *fresh, unfragmented* internal heap. After it, APP_MQTT reloads
   the persisted config and dials the broker on its own.
3. **The flash write succeeds unforced.** The OTA download buffer is `malloc`'d at `0x400e1177`
   (→ `0x400970a0`). On a fresh boot it lands in **internal DRAM**, so `arch_flash_write`
   (`0x40164278`, guard at `0x401642df`) accepts it — the OTA runs to 100%, reboots into the
   reader, and the 4 MB dump verifies.

**Proof (no gdb, nothing forced):** an instance left running on `stock-flash.bin` with the broker
up ran its type-23 OTA to completion and **flipped its own otadata by itself** — `otaseq0=5,
otaseq1=6` ⇒ active slot = the reader (`0.1.0`). Confirm with
`xxd -s 0xD000 -l4 -e img` / `xxd -s 0xE000 -l4 -e img` and the slot app name at `0x10000+0x30`
(`miio_app` = stock, `cgdn1_reader`/`0.1.0` = reader).

The `data from DROM` warning (`arch_flash_write` rejecting a source `<= 0x3fefffff`, i.e. PSRAM at
`0x3f8xxxxx` / DROM at `0x3f4xxxxx`) only appears when the buffer spills to **PSRAM under internal-
heap fragmentation** — seen on a sim instance up for ~2 h (64 KB free) but not on a fresh boot
(69 KB free). It is a *transient retry*, not a hard stop: stock keeps retrying until the buffer is
internal and the OTA still finishes. This is why a real unit — fresh after its binding reboot —
never needs the write-force. The `qp_ota_write_flash:510,0` log is **510-byte chunk, ESP_OK (0)**,
not a zero-byte write.

`tools/sim_mqtt_ota.py` no longer starts a second type‑23 publisher on SUBSCRIBE (it raced the
publisher started on CONNECT).

## Rehearsal recipe — plain stock, no gdb

Use a stock image that boots stock (`miio_app`) **and** is in bound/enabled state so APP_MQTT
dials the broker. A freshly provisioned unit is in that state; in the sim, an image that was BLE-
provisioned and already dialing (its APP_MQTT logs `Error transport connect` on a retry loop) is
the one to use — a config-only image like `stock-flash.bin.pristine` has the strings but not the
enabled flag, so it won't dial on its own.

```
# 1. broker + HTTP + type-23 push, and dump receiver (no gdb anywhere)
python3 -u tools/sim_mqtt_ota.py --image $CACHE/reader.ota.bin --url-host 10.0.2.2 \
    --http-port 8072 --down qingping/SIM/down --up qingping/SIM/up --push-after 12 &
python3 -u tools/dump_receiver.py --host 127.0.0.1 --port 8071 --out $CACHE/dump.bin &

# 2. boot a FRESH copy of the bound/enabled stock image
cp $CACHE/stock-flash.bin $CACHE/stock-run.bin   # (a bound, dialing stock image)
tools/dev.sh sim --flash stock-run.bin
```

APP_MQTT connects, subscribes to the down topic, takes type-23, downloads over HTTP, writes the
slot, reboots into `cgdn1_reader`, and the receiver gets the 4 MB dump (CRC matches on both ends).
Start each attempt from a FRESH copy — QEMU opens the drive writable, so a completed OTA flips the
image's otadata to the reader and the next boot would run the reader instead of stock.

For the **real device**: BLE-provision the unit against your broker (Wi-Fi + broker + topics),
let stock reboot, then push type-23 with `tools/sim_mqtt_ota.py` (or nemethhh's
`cgdn1_ota_push.py`). No firmware patch at any step.

## `tools/sim_ota_writefix.gdb` — keep only as a fragmentation fallback

It still works and is harmless, but it is **not** the intended path. Use it only to force an OTA
out of a fragmented/mid-session sim state (e.g. after long uptime) when you don't want to restart:
it seeds broker strings, skips the reboot, and forces the PSRAM-source compare at `0x401642df`.
Do not treat any of those as needed for a real device.

## Real unit backed up (2026-12-18)

The no-open backup worked on the user's unit, unmodified stock 4.8.5, exactly as rehearsed: BLE
provisioning from the laptop (`sim_ble_provision.py --adapter hci0`, unit found by its
advertisement) → stock joined Wi-Fi and our broker (`sim_mqtt_ota.py`) → type-23 → reader
installed in ~25 s (real hardware is far faster than the sim's ~280 s) → 4 MB dump, CRC OK →
reader switched otadata back → stock 4.8.5 reconnected one minute after the push. The backup
stays private on the laptop (`~/.cache/qingping_cgdn1/backup/`, with notes), not on this share.

Findings: the unit's stock app is byte-identical to catskull's 4.8.5 (no Qingping CRC trailer at
the image end on this unit); its bootloader is the same code built on another machine (only
path strings differ), so the bootloader analysis holds. The spare slot held an older stock
build, now replaced by the reader. Gotcha: two Wi-Fi networks on separate subnets — the PC must be on the network the unit
joins, and the reader's READER_HOST must be the PC's address there. The unit now dials the
broker at the PC's address on that network; the next push (cgdn1) needs no new provisioning while
the PC keeps that address.

## Custom firmware 0.2.0 (2026-12-18) — stock look, web page, HomeKit

See README "The firmware". Verified in the simulator: pages pixel-identical to stock
(`tools/test_stockui.sh`), stock LED levels/colours, PM2.5 curve, screensaver; web API
(settings, auth, scan, captive redirect, OTA between both slots); HomeKit pairing, reads, events,
identify, removal with aiohomekit (`tools/sim_hap_test.py`), with both a generated code and the
`factory_nvs` setup info; the full conversion — unmodified stock takes `cgdn1.ota.bin` by type-23,
reboots into it under the stock bootloader, then web-OTAs itself back and forth.

Emulator fix that came out of it: the Wi-Fi model's reset kept the RX DMA descriptor address of
the previous boot, so after any `esp_restart()` with Wi-Fi up frames were DMA'd into the new
boot's heap (TLSF assert / QEMU segfault). `esp32_wifi_reset_enter` now resets the MAC fully.

0.2.1 adds the task list to the page (`/api/tasks`; FreeRTOS trace facility + 64-bit run-time
stats in `sdkconfig.defaults`). In the sim, idle: 18 tasks, ~1 % busy, internal RAM ~94 KB free
(lowest ~66 KB). Lowest stack margins are IDF's own `ipc0`/`ipc1` (~550-600 B, by design) and
`sys_evt` (~1 KB); ours all have > 2 KB. Two tasks are named `httpd`: the page's server and
HomeKit's (esp-homekit-sdk runs its own esp_http_server on 5556).

**Real unit backup (2026-12-18).** Done the no-open way: BLE-provisioned stock onto the PC's
broker (PC and unit must be on the same network — the first try failed across two Wi-Fi
networks), unmodified stock 4.8.5 took the reader by type-23 in ~33 s, the reader dumped and
returned the unit to stock. Backup: `~/.cache/qingping_cgdn1/backup/cgdn1-backup-20261218.bin`
(private, read-only, not in git). Checked against our layout: partition table identical; stock
app byte-identical to the 4.8.5 reference (after the simulator patch); **bootloader is a different
build** from the reference (same stock IDF header); factory record serial present, **`lcd_id` 0
(1-bit panel)** — every earlier sim run used 1; `factory_nvs` has real HomeKit setup info;
`nvs_keys`/`minvs` blank. On the workbench with `--lcd-id 0`: stock runs from the backup under
its own bootloader; 0.2.2 injected into its spare slot boots under that bootloader, reads the
serial, picks the 1-bit panel, uses the unit's HomeKit setup (pair with the label code), draws
pages identical to stock, and network-updates between slots. Note: dumps taken by the reader have
otadata pointing at the reader slot; point a copy at slot 0 before booting it (`real-stock.bin`).

0.2.2: network update push (`tools/ota_push.py`) plus OTA guards (product check, stall/interrupt
abort); swipes fire mid-gesture and the page slide is time-based (220 ms ease-out, row memcpy,
as fast as the panel takes frames; logs `slide: N frames in M ms`). The simulator cannot judge
smoothness: its QEMU SPI is instant (~120 frames/slide) and the bridge forwards a frame only after
8 ms of panel quiet. Stock in the sim: 4-6 frames per swipe. Expect ~20 frames (≈10 ms per frame
at 2 MHz 1-bit or 8 MHz grey) on the real panel — check the log line there.

0.2.3: **boot guard** (`firmware/main/main.c`). The stock bootloader has no rollback, so a
build that crashes at start-up would loop for good. Restarts caused by a crash (panic, watchdog)
are counted in RTC memory; after 3 in a row before 60 s of uptime the firmware boots the other
slot (stock after the first install, the previous version after an update). Normal restarts and
power cycles reset the count. Tested: `TEST_CRASH_S=5 tools/dev.sh fw` (crashes 5 s after boot)
injected into the unit's backup → 3 crash restarts → stock 4.8.5 boots. Not covered: a hang
without a crash (no task-watchdog panic), and a crash before `app_main`.

0.2.4: **update screen** (`firmware/components/ui/ui.c`, `draw_ota`). Stock's own screen,
captured by forcing stock's OTA percent byte (state struct 0x3ffc39d8 + 98, int8, -1 = none) in
the sim with gdb: stock's OLED task then switches to page 12. Outlined up arrow over three bars
at (71,31), 114x7 frame at (25,71), inner bar 3 px high from x 27, filled in 10 % steps of 11 px
(`ceil(pct/10)*11`: 1 % shows one step, 94 % is full). Status light white at half duty (stock
reports 50/50/50). Web and network updates call `ui_ota_progress()` (hook passed to
`web_start`) once the upload is a valid image; input is ignored while it is up; a failed upload
closes it. Sim: 0 px different from stock outside the bar; truncated image → screen closes.

0.2.5: **battery** (`firmware/components/power`, settings on the page). Stock's own power
saving (from its strings/code): Wi-Fi modem sleep (`Set ps type: 2` = max modem once connected),
`power_off_time` (auto switch-off, default 1800 s idle on battery), no esp_pm, no light/deep
sleep; it runs FreeRTOS single-core. Ours, on battery only (USB = full rate):
- battery saver (default on): Wi-Fi `WIFI_PS_MAX_MODEM`; SCD40 low-power periodic measurement
  (0x21AC, every 30 s, ~1/5 of the current); PM fan (GPIO18 = `board_pm_power`, N's map, not yet
  confirmed on hardware) runs 30 s per sample every `pm_interval_s` (default 300), reading taken at
  the end of the 30 s and held;
- switch off after `power_off_s` idle (default 1800, stock) — "Goodbye", latch released;
- `cpu_saver` (default OFF, experimental): esp_pm 240→80 MHz idle + automatic light sleep, blocked
  by an `ESP_PM_NO_LIGHT_SLEEP` lock while the LED is lit (LEDC stops in light sleep).
  `CONFIG_PM_ENABLE` + tickless idle are compiled in; nothing changes until this is on.
  **Not verifiable in QEMU**: once the CPU clock is switched, esp_timer alarms stop firing in the
  sim (no boot-guard "healthy", no power tick). The QEMU TIMG model recomputes a running LACT
  count from `apb_freq_hz` instead of rebasing it, so a likely emulator artefact — but esp_timer
  drives the OTA restart and the boot guard, so it stays off until proven on the real unit.
Sim checks (lcd 0): saver on from boot → timers OK, CO2 LP mode, page/web/HomeKit fine; idle
switch-off at 90 s → latch released; network OTA on battery with the saver → installs + restarts.

0.2.6: **trial build** (`firmware/main/probe.c`, `PROBE=real|sim tools/dev.sh fw`), made after
the first real install hung on stock's update screen (steady white light). Two separate
problems, found 2026-12-22: stock's type-23 can stall at 99 % (below, 0.2.7), and on the next
boot 0.2.3 itself aborted in PSRAM start-up on the unit's package ID 3, before any of our code ran. It is the full firmware, run once with a
guaranteed way back, installed by the same stock type-23 push:
- first thing in app_main: otadata → the other slot (stock), as the reader does at its end. Any
  later restart (crash, watchdog, power loss, button, end of trial) boots stock. A single crash is
  enough (the boot guard needs three; it is compiled out here).
- PSRAM is NOT started by IDF at boot (`sdkconfig.probe`: SPIRAM_BOOT_HW_INIT/BOOT_INIT off), so
  start-up up to app_main matches the reader's, proven on the unit. `probe_psram()` starts it as a
  later step: `esp_psram_init()` → `esp_psram_extram_test()` → add to heap (+ malloc threshold,
  DMA reserve). In the release image a PSRAM hang would come before any of our code: no way back.
- the log (esp_log vprintf hook → 12 KB ring) streams over TCP to `tools/probe_log.py` (:8073) once
  Wi-Fi is up, including the lines from before; start-up steps marked "step X: start/done in N ms
  (internal heap free)"; status every 30 s (heap, PSRAM, Wi-Fi, readings, lowest stack); the
  receiver prints a step summary when the stream closes or goes quiet for 45 s (a reset sends no
  TCP close).
- RTC watchdog (whole-chip reset) re-armed at 90 s, fed at each step, then only while the UI loop
  runs (`ui_loop_count()`). The release keeps IDF's default (RTC WDT off after start-up).
- Step order = release order except the log stream wait and PSRAM, which come after net_start.
  (Moving sensors after HomeKit crashed it: HomeKit's update task calls `sensors_get()`, which now
  returns zeros before `sensors_start()` instead of taking a NULL mutex.)
- Wi-Fi + PC address from `reader-local.defaults` (chmod 600; image chmod 600). Default 600 s.
- Test options: `TEST_CRASH_S=N` (combines with PROBE) and `TEST_HANG_S=N` (freezes the UI task).
Sim (backup's stock in slot 0, trial in slot 1, unit's bootloader, lcd 0): all steps OK (PSRAM
late: 4 MB, test passed); normal end → clean close → stock; crash at 45 s → stock at once; UI
frozen at 30 s → RTC WDT reset (RTCWDT_SYS_RESET) at ~120 s → stock.
**Emulator change**: upstream QEMU has no RTC watchdog. `sim/qemu/overlay/hw/misc/esp32_rtc_cntl.c`
(+ header) adds stage 0 (arm/feed/expire → CPU/system/RTC reset; no write protection; expiry
disables it). Normal boots unaffected: stock's bootloader arms it (9 s), both firmwares disable it.
Other 0.2.6 changes: the `nvs` partition is never erased any more (it holds stock's settings;
the unit's has 190 free + 68 reclaimable entries of 504); PSRAM bank switching off (unused;
heap gets the full 4 MB).

0.2.7: **PSRAM on package ID 3** (`firmware/components/esp_psram`, docs/hardware.md "Package ID 3").
What bricked the unit with 0.2.3: its eFuse says `CHIP_PACKAGE = 3`, an ID Espressif never
assigned, and IDF 5.5.7's PSRAM start-up aborts on it before `app_main` (restart every ~0.4 s,
latch never raised, nothing on UART0). Stock copes because Qingping patched their IDF fork. The
project now carries IDF 5.5.7's `esp_psram` with package 3 added to the D0WD branch (CLK 17,
CS 16), the same fix as noxend's; its CMakeLists stops the build on any other IDF version.
The 0.2.6 trial build used the same driver later on, so it would have hit the same abort.
**Emulator change**: the sim boots with the unit's BLOCK0 by default (`tools/efuse_image.py`
profile `cgdn1`, written at every sim start; `EFUSE=generic` for the old one). MAC and ADC_VREF
are left blank on purpose (see the script). IDF shows the chip as v0.0 in the sim.
Sim checks: unpatched 0.2.3 in the unit's dump → "Not a valid or known package id: 3" + loop;
patched build (dev) → PSRAM 4 MB, test OK, Wi-Fi + web + HomeKit; release build in the unit's
dump (stock bootloader, otadata blank, lcd 0) → boots once, PSRAM OK, factory HomeKit info,
setup AP, boot guard healthy at 60 s. The serial bench (CH340, RTS → EN, DTR → IO0, 3.3 V from
the adapter) now resets into download mode by itself: `esptool --before default-reset`.
**On the real unit (2026-12-22): 0.2.7 installed by stock's type-23 and runs.** `/api/state`:
PSRAM heap 4 190 700 B free, internal 94-99 KB, all sensors live, HomeKit up with the factory
setup info, joined Wi-Fi through `/api/config`. How it went:
- The unit had to be re-provisioned for the home network (BLE from the desktop's hci0, Wi-Fi +
  broker on the PC); stock took Wi-Fi at once but dialled the broker only after pairing mode.
- **First push stalled at 99 %** (steady screen, stock kept sending type 10/13, no reboot).
  Flash read over serial: otadata unchanged (stock), slot 2 = the image up to 0x11628c, i.e.
  exactly 2234 of stock's 510-byte writes, the last 2264 bytes never written. Stock had taken the
  push on a long-running heap (no binding reboot in between).
- **Second push, right after a reset into stock** (fresh heap, broker settings persisted, back on
  MQTT in 4 s): 100 % in 50 s, otadata switched, rebooted into 0.2.7. So: before a type-23,
  restart stock first. Fits the PSRAM-buffer retry described above (sim only so far); not proven,
  stock's UART1 log would tell.
- UART0 "garbage" explained (docs/hardware.md): the CH340 runs ~3.7 % slow (read at ~119600),
  and stock's bootloader moves the console to UART1 on GPIO0 and unroutes GPIO1/3.

**0.2.8 (2026-12-22): installed on the real unit** by web OTA (`tools/ota_push.py`, 19 s upload, now `miio_fw1`); sensors, Wi-Fi, HomeKit OK; internal heap ~88 KB free (was ~98 KB: the third 10 KB page buffer for the strip).
- Console back on UART0: `board.c` constructor `board_console_pins` re-attaches GPIO1/3 to UART0,
  points the ROM print at UART0 and releases GPIO0 (stock's bootloader had UART1 TX there). With
  the CH340 on TX/RX, our whole log incl. a panic is readable (at ~119600 on this adapter).
- Page change like stock (docs/hardware.md "Touch strip"): a carousel. The finger drags a strip
  of pages (⅔ px per unit) and it stops when the finger stops; release = flick to the neighbour
  (≥ 50 units / 100 ms and ≥ 37 travel) or settle on the nearest page (past half = neighbour).
  Taps at the ends (left next, right previous, wrap; zones 60/185) move a whole page. Only the
  body (rows 32+) moves; dots follow the page nearest the centre. `touch.c` posts TOUCH_DRAG /
  TOUCH_RELEASE (travel, speed) and `touch_travel()`; a long press needs a finger that never
  went ≥ 25 units away. Recorded against stock in the simulator: same offsets, same
  commit/spring-back decisions, dots switch at −82 px on both.
- Simulator: frames are now forwarded every ~33 ms during continuous drawing (was 200 ms), so
  our slide shows in the browser (it collapsed into one frame before; stock's slower redraws
  showed). `CGDN1_NIC_OPTS` adds user-network options (e.g. `net=10.0.5.0/24,host=…`).
- 99 % stall: not reproduced in the simulator. Stock with the unit's Dec 18 config gets Wi-Fi
  and its APP_MQTT tasks but logs `AIRMX_MQTT: wifi is not connected` once a second and never
  dials, with or without the gdb seeding (`sim_airmx_seed.gdb`) and after a fresh BLE
  provisioning in pairing mode (bound boot after `绑定重启回调` too). The earlier "dialing" sim
  image is gone. A stock image stripped of its Wi-Fi password (NVS rebuilt) also aborts at boot
  with virtual Bluetooth on — use the untouched `stock-flash.bin` for BLE work.

**0.2.9 (2026-12-22, simulator):** number font setting (`digit_font`, NVS `dfont`): 0 stock
outlines (pixel-identical to before, checked against the 0.2.8 renderer), 1 Bold (DejaVu Sans
Condensed Bold), 2 Mono (Noto Sans Mono Bold), 3 Segment (drawn), 4 Dots (5 x 7, drawn). Same
55 px digit height and centring rule, widest digit 31 px so "9999" fits; label stays stock.
`tools/gen_digit_fonts.py` writes `components/stockui/digit_fonts.{c,h}` and the preview PNGs in
the web page (radio tiles; choosing one POSTs at once). User asked for it on 2026-12-22 after
liking the carousel; also asked why stock logs on UART1 (docs/hardware.md) and for 115200 (the
firmware already is; the CH340 is off).

**0.2.10 (2026-12-22, simulator):** screensaver switch and styles, host name setting.
- `components/saver` (pure C, host-compilable): 0 Bounce (stock's motion, moved here from ui.c
  unchanged), 1 Cycle (Bounce through all readings, 5 s each), 2 Overview (all five readings in
  a small block bouncing off the edges, 100 ms/px), 3 Stars (90-star field, 40 ms), 4 Life (80 x
  64 cells of 2 x 2 px, 150 ms, reseeded on period-1/2 repeats for 20 gens, extinction or 800
  gens). Everything keeps moving (OLED wear). Number font applies to Bounce/Cycle.
- Settings: `saver_on` (NVS `sv_on`; an old `saver_s` = 0 migrates to off + 120 s), `saver_style`
  (`sv_style`), `host` (`host`; empty = airmonitor-<suffix>, a-z/0-9/inner "-", ≤ 32, change
  restarts: DHCP name + mDNS `<host>.local`). Style change applies at once, also mid-saver.
- Web: `POST /api/saver` starts it now ("Show on the device now"); `GET /saver.bin` = previews
  (`tools/gen_saver_previews.py` renders them with the firmware code via
  `firmware/test/saver_host.c`: zlib XOR-delta 1-bit frames, ~80 KB, cached a day) played on
  canvases by the page (needs DecompressionStream). GIFs were tried: 200+ KB.
- Checked in the sim: all five styles on screen (frame periods ~50/50/100/40/150 ms), touch
  wakes to the normal page, switch off = no saver, host change → `airmonitor.local`.

**0.2.11 (2026-12-22, simulator):** web page in three tabs + status bar, HomeKit QR code.
- Status bar on every tab (sticky): model, Wi-Fi (bars by RSSI, SSID, dBm), HomeKit (paired /
  not paired / off), the five readings with level-colour dots, battery icon (fill colour by %,
  bolt on USB) with % and "charging", uptime.
- Overview: readings, Wi-Fi (status, signal quality, IP, `<host>.local` link), HomeKit (QR
  code + setup code in a label-style box). Settings: Network (Wi-Fi join, name, host name),
  Display (°F, brightness, light, number font, screensaver), Sensors (+ CO₂ calibration),
  Battery, HomeKit (on/off, remove pairings), Security. Status: Device, Tasks (only polled while
  the tab is open), Firmware update + Restart. Tabs are URL hashes (#overview/#settings/#status).
- QR: own encoder in the page (byte mode, level M, versions 1-6, mask by penalty); decoded OK
  by OpenCV for 5 test strings and from a screenshot of the page. Payload = SDK's
  `esp_hap_get_setup_payload` (category 10 sensor, IP flag), matches a hand computation.
- Factory setup info (the real unit: `factory_nvs` hap_setup = only setup_id, 16 B salt, 384 B
  SRP verifier; no code, no payload): `POST /api/homekit/code` checks a typed label code
  (x = SHA512(salt | SHA512("Pair-Setup:" code)), v = 5^x mod N3072, compare) and keeps it
  (settings `hk_label`, "" forgets); then the screen info overlay and the QR show it. Tested in
  the sim with a factory_nvs made for a known code (nvs_partition_gen): wrong codes refused,
  right one accepted with or without dashes (~0.5 s), kept across a restart.
- INSTALLED on the unit 2026-12-22 by web OTA (0.2.8 miio_fw1 → 0.2.11 miio_fw2, upload 20 s): sensors, Wi-Fi,
  HomeKit (factory setup, its setup ID, label code not yet entered), PSRAM 4 MB, internal heap 84 KB.
- 0.2.12 (2026-12-22): certified HomeKit pairing with the MFi coprocessor (I2C0 0x10, stock
  uses it through Espressif's MFi SDK: its strings name "Coprocessor Version: 2.0C (0x05)" /
  "3.0 (0x07)"). `hk/mfi.c`, after Apple's HomeKitADK HAPMFiHWAuth.c: at start read protocol
  version + self test (bits 7/6 = cert/key OK); if good, `hap_priv.features |= HAP_FF_HARDWARE_AUTH`
  (mDNS ff=1). M4 with method 1: challenge = HKDF-SHA512(K, "MFi-Pair-Setup-Salt",
  "MFi-Pair-Setup-Info", 32); chip signs SHA-256 of it (3.0: write 0x21, start 0x10=1, status
  0x10 == 0x10, length 0x11 = 64, read 0x12); cert = 0x30 length, 0x31.. 128-B parts; sub-TLV
  {0x0A sig, 0x09 cert} ChaCha20-Poly1305 (session key, "PS-Msg04") → TLV 0x05. The SDK stub
  `hap_pair_setup_manage_mfi_auth` (esp_mfi_dummy.c) is made weak by
  `firmware/patches/esp-homekit-sdk-mfi-weak.patch` (dev.sh applies patches after checkout -f);
  the map shows the dummy's text discarded. Setting `hk_mfi` (default on, "Certified pairing").
  `/api/state` homekit.auth = chip / none / off. Sim: 0x10 reads 0xff → "none", pairs uncertified
  as before. `tools/hap_pair_check.py` (own SRP-6a client, stops after M4): against the sim
  method 0 verifies, wrong code → error 2, method 1 → error 1 (no chip), as intended.
- 0.2.12 FAILED on the unit (installed 2026-12-22): chip found (device 0x07, protocol 3.0,
  self test 0xc0) but M4 → error 1: the retry budget (40 × 5 ms) was shorter than the chip's
  ECDSA time. 0.2.13: retries time-based up to 2 s; measured on the unit: signature + cert in
  782 ms with 435 NACK retries. `tools/hap_pair_check.py <unit-ip> --code <label code>`
  → M4 carries a 64-B signature + 608-B cert (CN=IPA_…, OU=Apple Accessories, issuer Apple
  Accessories Certification Authority - 00000002, valid 2025-05-23..2049), signature VERIFIES.
  mDNS TXT shows ff=1 (unicast query to <unit-ip>:5353). 0.2.13 also adds `/api/log`
  (components/logbuf: esp_log hook into a 32 KB PSRAM ring, admin-protected) and
  homekit.auth_chip / auth_last in /api/state, for diagnosing with the case closed.
- 0.2.14: stock stores the label code IN PLAIN TEXT in the `nvs` partition, namespace
  `cleargrass`: setup_code = "<label code>", setup_payload = "X-HM://<payload><setup id>" (same code/ID/
  category as ours, plus flag bit 30 = WAC, which we don't do). At start, when hk_label is not
  set, hk.c reads it, checks it against the factory verifier and keeps it: QR without typing.
  "Forget code" now erases hk_label (next start reads stock's again). Tested in the sim with a
  factory_nvs + cleargrass nvs for 111-22-333 (matches in 446 ms; forget + restart re-reads).
  Page favicon (SVG data URI) + apple-touch-icon (180 px PNG8) + theme-color.
  INSTALLED on the unit 2026-12-22 (web OTA, miio_fw1; 0.2.13 in miio_fw2). Verified there:
  forget code + restart → "stock's stored setup code: matches" (98 ms on real hw), QR shown;
  auth = chip. Not yet paired with the iPhone.
- 0.2.15: manual label-code entry dropped (every unit has stock's stored code): no
  `/api/homekit/code`, no Check / Forget buttons; if the code is not found the card says to use
  the label. Sim screenshot checked (QR + code shown, generated setup).
- 0.2.16: stock's names: default name "Qingping Air Monitor Lite" (stock's HomeKit + BLE name;
  the old default "Air Monitor XXXX" is migrated at load), manufacturer "Qingping Technology
  (Beijing) Co., Ltd." (stock's HAP accessory info, next to model CGDN1, fw "1.1.0" in stock).
  Host name stays airmonitor-xxxx (stock's DHCP name Qingping-Air-Monitor-Lite would clash between
  units). Info overlay falls back to font_small for a name wider than the screen (it fits medium).
  INSTALLED 2026-12-22 (miio_fw2): mDNS instance "Qingping Air Monitor Lite", 1 paired controller
  (the user's iPhone paired on 0.2.14).
- 0.2.17: web page redone in iOS Settings style: large title, sticky translucent status-chip
  bar, grouped inset lists, iOS switches, sliders (28 px thumb, filled track, value in % beside
  them; the old range inputs inherited text-input padding, so on the phone the thumb stopped
  short of both ends), pickers with a check badge, bottom tab bar, light + dark
  (prefers-color-scheme). Every control applies at once (POST of the one key); name, host,
  HomeKit and certified pairing confirm first (they restart). Wi-Fi: scan list with lock and
  signal icons, tap → join form. Admin password has its own Set button. Checked with Playwright
  (Chromium, iPhone 13 emulation): sliders reach 1 and max, switch / number / picker each change
  /api/config. gen_digit_fonts.py now emits `label class="pick"`.
  INSTALLED 2026-12-22 (miio_fw1; 0.2.16 in miio_fw2): HomeKit still paired (1), auth chip.
- 0.2.18: MQTT (components/mq, esp-mqtt): settings mqtt_on / uri / user / pass / topic / ha /
  interval_s (default 30 s), applied without a restart (mq_apply). Retained JSON on
  <base>/state (temperature, humidity, co2, pm1, pm25, pm10, battery, charging, usb, rssi),
  <base>/status online/offline (LWT); Home Assistant discovery homeassistant/<sensor|binary_sensor>/
  cgdn1_<mac>/<key>/config (9 entities, one device). Base = mqtt_topic or qingping/<host>.
  Tested in the sim against a local eclipse-mosquitto (docker, 127.0.0.1:1883 = guest 10.0.2.2):
  connect, discovery, state every 30 s, switch off → "offline". /api/state mqtt {on, connected,
  base}. Stacks raised (measured on the unit: ipc1 516 B, ipc0 604 B, sys_evt 720 B left):
  CONFIG_ESP_IPC_TASK_STACK_SIZE 1536, CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE 3072 → sim ipc1
  1028 B, sys_evt 1512 B left.

- 0.2.19: stock's temperature model, humidity correction and battery % (docs/stock-compensation.md,
  reversed from stock's code). components/sensors/tcomp.c runs it each second (catching up by
  elapsed seconds); state saved in NVS `tcomp` at restart (shutdown handler), switch-off (ui
  power_off) and every 10 min, seeded the first time from stock's config store at 0x3D0000.
  The temperature setting is now a correction added after the model (default 0, new NVS key
  tcorr_c100; the old toff_c100 = 6 subtracted is ignored). Battery: stock's table, latches,
  display smoothing and charge state (s_data.charging = stock's state 1), read every second.
  Sim: init from defaults/saved/stock's store all seen; battery → charging → charged
  transitions; 4048 mV now 94 % (old curve 86 %); steady USB raw 28.5 → 21.9 °C, RH 32 → 50 %
  (stock's 220.12 constant reads ~3 points higher than plain Magnus). Settings page wording no
  longer refers to stock; number font 0 is "Classic".

- 0.2.20: history, levels sheets, Still/Overview savers, weather page, stock particle formula.
  components/hist: hourly mean/min/max of 6 metrics, 744 h in PSRAM, 64-byte records in a
  flash ring over the two `test` ranges stock never touches (test+0xE000 ×11 sectors,
  test+0x1A000 ×9; slot_off()). /api/history?m=, /api/history/clear, /api/levels; the page
  (source now components/web/src/index.tpl.html, built by tools/build_web.py) has AM2-style
  24 h / 30 d charts and ⓘ level sheets. PM: stock's formula for PM2.5 and PM10 (levels.c
  pm_calibrate), PM colours fixed (purple then deep red), CO₂ shown 400..9999. Savers: Life
  removed, Overview is now full-screen static (font_row, Inter Display 24 px) with Still's
  1 px/min orbit; stored style moved to NVS sv_sty (old sv_style 4→3, 5→4). Weather page
  (components/weather, Open-Meteo over plain HTTP, every 15 min): settings weather_on /
  wx_lat / wx_lon / wx_place; location search runs in the browser (geocoding API, CORS *);
  sixth page with icon (tools/gen_weather_icons.py), outside temperature, condition + place.
  Fonts regenerated from the Inter 4.1 release zip (INTER_DIR). /api/tasks heap reports the
  PSRAM chip ID and physical size (esp_psram_cgdn1_info in the vendored driver).

- 0.2.21/0.2.22: PSRAM line on the Status page; two-row status bar (model, FW, Wi-Fi, HomeKit,
  battery, uptime / the five readings).
- 0.2.23: night mode (dim to 1/8 contrast or screen off after 30 s idle, light off; settings
  night_*), time zone (POSIX TZ built by the page from the browser's zone, settings tz/tz_name,
  settings_apply_tz), PM standard (China / US EPA / European tables from stock, levels.c
  levels_set_pm_standard; HomeKit air quality follows it), CO2 alert (sensors co2_alert with
  100 ppm hysteresis at co2_alert_ppm, default 2000 = the old HomeKit rule; light flashes red,
  HomeKit CO2 detected, MQTT co2_alert + HA binary_sensor), clock page + Clock screensaver
  (font_big has ':'), pages turning by themselves (rotate_*; paused 60 s after input), history
  CSV and settings backup/restore (both done in the page; the backup leaves out passwords and
  the SSID). Sim: all of it checked; POSIX TZ verified for 8 zones in Chromium.
- 0.2.24: Home Assistant Bluetooth proxy (components/btproxy): NimBLE scanner (BLE-only
  controller, host memory in PSRAM, no GATT server, nothing persisted to nvs) + our own
  ESPHome native-API server, plaintext, TCP 6053, mDNS _esphomelib._tcp. Answers as API 1.10
  (features from DeviceInfoResponse: passive scan | raw advertisements | scanner state and mode
  = 97); batches of 16 adverts every 100 ms; HA's SetMode switches active/passive (saved);
  scans only while a client is subscribed and, unless bt_battery, only on USB. Settings
  bt_proxy (restart: when off the controller + host memory is released to the heap at start),
  bt_active, bt_battery. MQTT discovery now carries connections [["mac", wifi mac]] so HA
  merges the ESPHome device with the MQTT one. No active connections yet (feature flag 2).
  Memory: the five 10 KB screen buffers moved from internal BSS to PSRAM (panel is fed by the
  CPU, no DMA): internal free in the sim 57 -> 129 KB with the proxy off, 94 KB with it on
  (the sim lacks the real controller's runtime allocations; measure on the unit). The real
  controller's IRAM did not fit (release link 2.4 KB over; Wi-Fi IRAM options were already
  off): SPI master and I2C master ISRs left IRAM. IRAM now ~3 KB from full: watch it.
  Release image 1.63 MB of the 1.875 MB slot. touch / weather stacks raised (unit had 484 / 580
  bytes left). Sim: CONFIG_CGDN1_BT_PVHCI (sdkconfig.defaults; off in sdkconfig.release) wraps
  the controller/VHCI entry points (-Wl,--wrap) onto the paravirtual HCI device -> btvirt
  (tools/btvirt.sh start, sudo); NimBLE's VHCI transport waits for notify_host_send_available
  after each packet, which the shim calls. Run the sim with 6053 forwarded:
  CGDN1_HOSTFWD='tcp:127.0.0.1:18080-:80,tcp:127.0.0.1:5556-:5556,tcp:127.0.0.1:6053-:6053'.
  Verified with aioesphomeapi 46.35 (HA's client): hello/device info/list entities, raw
  adverts from btvirt's controller, scanner state, active/passive switch, 70 s keepalive,
  pause on battery (STOPPED) and resume. btvirt only reports an advert when advertising is
  (re)enabled, so toggle it (hcitool -i hciN cmd 0x08 0x000a 00/01) to get a stream.
  INSTALLED on the unit 2026-12-23 (miio_fw1; 0.2.22 in fw2), proxy switched on. Unit
  internal RAM: proxy off 109 KB free (low 70 KB); on 49 KB free (low 27 KB during a client
  session): the real BLE controller costs ~60 KB internal. Real reception from the PC with
  aioesphomeapi: 29 devices / 140 adverts in 20 s, none dropped. mDNS _esphomelib answers.
  Release string pool is ~128 KB (attributed to libesp_app_format in idf_size: merged .str1.1).
- 0.2.25: the page is embedded gzipped (web/CMakeLists.txt makes www/index.html.gz at build
  time, mtime=0) and served with Content-Encoding: gzip: 88 KB -> 30.6 KB, release 1.57 MB.
- 0.2.26: CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096 (was IDF's 16384). Tried and dropped
  CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP: it silently raises Wi-Fi to 16 static RX + 16 static TX
  buffers + RX BA window 16 (~35 KB internal; sim free 94 -> 68 KB); with those pinned back and 6
  static TX (dynamic TX is not allowed with it unless SPIRAM_IGNORE_NOTFOUND) it measured the
  same as the 4 KB limit alone. Unit, proxy on: 54 KB free / low 31-33 KB (0.2.25: 49 / 27-32):
  most internal RAM is fixed (BT controller ~60 KB, Wi-Fi static RX 16 KB, task stacks); the
  low-water mark is set during start-up. Next lever if needed: task stacks of tasks that never
  write flash into PSRAM (CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY + xTaskCreateWithCaps).
  Still screensaver: stockui_value_big() draws the reading off-screen at its normal size and
  scales digits (+ % / degree) bilinearly to fill 154 x 105 px, label at its size at row 112.
- 0.2.27: unit showed internal_min 10.6 KB after ~9 h (0.2.26). But heap_caps_get_minimum_free_size
  sums each DRAM region's own low, reached at different times: pessimistic (sim: sum 72 KB vs
  really-reached 94 KB). New component memwatch: CONFIG_HEAP_USE_HOOKS alloc hook (IRAM; skips
  ISR / cache-off, no locks, no allocation) tracks the true low (/api/tasks heap.internal_low,
  shown on the Status page) and records each new low under 20 KB (256 B steps, last 8:
  heap.lows {uptime_s, free, size, caps, task}; one W "mem:" log line each).
  CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y (IDF default forced mbedTLS internal; HomeKit SRP/HKDF on
  each controller connect). CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y +
  task_create_psram() (xTaskCreateWithCaps SPIRAM, fallback internal) for weather (6144),
  mq (5120), hk_update (4096): they make no flash call (reads included: IDF asserts a flash op
  never starts on a PSRAM stack) and no Wi-Fi/BT driver call (ESP32 rev1 PSRAM cache-bug note in
  the FreeRTOS Kconfig help) -> net_status() returns an RSSI the net supervisor caches each
  second. touch (can start Wi-Fi setup) and btp_api (calls into the BT controller via NimBLE)
  stay internal. Sim proxy off: 129 -> 153 KB free. SRAM1-as-IRAM
  (CONFIG_ESP_SYSTEM_ESP32_SRAM1_REGION_AS_IRAM, +40 KB IRAM paid from DRAM) is the IRAM lever.
  Unit (2026-12-23, miio_fw2, proxy on, ESPHome client + 8 parallel page/CSV loads): 67 KB free
  (0.2.26: 53-54 KB), true low 47.9 KB (the summed min said 36.4 KB), no lows under 20 KB; 42
  BLE devices / 192 adverts in 20 s; HomeKit paired, auth chip.
- 0.2.28: Status page shows internal RAM and PSRAM as used-% bars with "free of total"
  (/api/state firmware.heap_internal_total / heap_psram_total). Unit: 71 of 276 KB internal free,
  3.83 of 4.00 MB PSRAM. SRAM1-as-IRAM rejected: stock's IDF 4.0.3 bootloader predates it (IDF's
  help: the app fails to boot) and it takes the whole 40 KB from the heap.
- 0.2.29: most task stacks in PSRAM, made safe by memwatch/psram_tasks.c:
  - link-time --wrap of esp_partition_read/_raw/write/_raw/erase_range: from a PSRAM stack the
    op runs in "flashq" (3 KB internal stack, prio 10) while the caller waits (task notify).
    NVS, the HomeKit keystore and the history ring all go through esp_partition, so any task
    may use NVS. OTA (esp_ota_end -> bootloader_flash/spi_flash_mmap) is NOT covered: the web
    page's httpd stays internal.
  - --wrap esp_restart: from a PSRAM stack it hands over to a one-off internal "restart" task
    (shutdown handlers write NVS / stop Wi-Fi). Not via flashq: a PSRAM task holding the NVS
    lock waiting on flashq would deadlock against a restart job needing that lock.
  - --wrap xTaskCreatePinnedToCore (xTaskCreate is an inline wrapper of it): "hap-loop" and
    "mqtt_task" get PSRAM stacks. --wrap httpd_start: HomeKit's server (port
    CONFIG_HAP_HTTP_SERVER_PORT, 12 KB stack) gets task_caps SPIRAM.
  - ours: ui (app_main starts it and returns, freeing the 6 KB main stack), sensors, touch,
    btp_api, plus weather/mq/hk_update (0.2.27); mDNS via CONFIG_MDNS_TASK_CREATE_FROM_SPIRAM
    + MDNS_MEMORY_ALLOC_SPIRAM.
  - no Wi-Fi/BT driver calls from PSRAM stacks: net_setup_mode() only flags + notifies the
    net supervisor (which applies the mode); BT scan start/stop runs in the NimBLE host task
    via a ble_npl event (scan_apply), the API task only sets s_want / broadcasts state.
  - stays internal: web httpd (OTA), hist (flash ring), flashq, net_sup, sys_evt, tiT, wifi,
    nimble_host, btController, esp_timer, Tmr Svc, ipc, IDLE.
  Sim (proxy + MQTT + weather on): internal free 101 -> 142 KB. Tested: HomeKit full pair /
  read accessories / remove x2 (aiohomekit), HomeKit reset -> clean restart, proxy SetMode
  active/passive (saved), setup-mode hold on/off, switch-off on battery (tcomp saved, read back
  after power-on), web OTA, 12 min soak.

Still open:
- Real-hardware checks: slide frame rate on the panel, task list (stack/heap headroom with real sensors and a paired Home hub), battery ADC on the unit (sim has no eFuse ADC calibration),
  the stock temperature model against a reference thermometer (it was tuned for stock's own heat), the PM fan pin (GPIO18) and the real battery gain of the saver; `cpu_saver` on hardware.

## Gotchas

- **Never flash the sim‑patched stock image to a real device** (the pvhci BT patch). Backups and
  per‑unit secrets stay private.
- The bash tool's `cwd` resets between calls — use absolute paths in redirects, and clean up
  stray `node sim/bridge/server.mjs` (holds ports 7801‑7803/8080) and `sim_mqtt_ota.py`/
  `dump_receiver.py` before restarting the sim. `pkill -f` can match the shell itself (exit 144);
  prefer `pgrep -f … | while read p; do kill $p; done`.
- After a failed OTA the device reboots to stock and a second seeded run usually won't reconnect
  — start each attempt from a restored flash.
- QEMU opens the flash image writable: a completed OTA changes it (otadata). Work on copies.
- Host port 8081 is taken on this machine; the sim forwards the config page to 18080.
- Driving stock's UI by script: swipe 0x40↔0xB0 in 140 ms (slower ones are refused), and stock
  sets the status light only when a swipe settles.
- Reverse‑engineering helpers: `scratchpad/re/img.py` (segment map, string/word search),
  `scratchpad/re/dis.sh START END` (annotated disasm via the IDF objdump),
  `scratchpad/analysis/app0.strings`. Stock app ELF SHA `02be8387f29662be`; IROM adjust‑vma
  `0x400d0018`.

### 0.2.29 on the unit (2026-12-23, miio_fw2; 0.2.28 kept in miio_fw1)
- Readings live, HomeKit paired (auth chip), BT proxy: 36 devices / 165 adverts in 20 s.
- Internal RAM with proxy on + 16 parallel page/history requests: free 102 KB (0.2.28: 65 KB),
  true low 84 KB (0.2.28: 39 KB); no low-memory events, no errors in the log.
- PSRAM stacks on the unit: btp_api, hap-loop, hk_update, httpd (HAP), mdns, mq, sensors, touch, ui,
  weather (mqtt_task only exists when MQTT is on; it is off on this unit).

### 0.2.30 (2026-12-23)
- Status page: the task table is titled "FreeRTOS tasks" and has a sortable "Stack in" column
  (PSRAM / Internal, from /api/tasks stack_psram); the footer counts the PSRAM stacks. Internal
  stacks are in internal DRAM (SRAM1/SRAM2), never IRAM. Two rows are named httpd: the web page's
  server (Internal) and HomeKit's server (PSRAM).
- Installed on the unit 2026-12-23 (miio_fw1; 0.2.29 kept in miio_fw2): HomeKit paired (chip), proxy on, 102 KB internal free, 10 of 25 stacks in PSRAM.

### 0.2.31 (2026-12-23)
- Web status bar: row 1 is an iOS-like status line (FW, Wi-Fi, HomeKit, uptime; battery % + icon in
  the right corner, icon green > 50 %, yellow 21–50 %, red <= 20 %, bolt on USB). Model dropped.
  Below 520 px the Wi-Fi name and HomeKit word hide (icons stay; HomeKit icon blue when paired).
  The large title now sits below the sticky two-row bar.
- Night mode: the status light dims with the screen to an eighth (NIGHT_DIM), a lit channel never
  rounds to zero; "Status light off" still wins. Sim: green 4,99,2 -> 0,12,0.
- Installed on the unit 2026-12-23 (miio_fw2; 0.2.30 kept in miio_fw1): HomeKit paired (chip), proxy on, 103 KB internal free.

### 0.2.32 (2026-12-23): more of everything in PSRAM
- memwatch/psram_tasks.c is now a general forwarder. Link-time wraps (list in memwatch/CMakeLists.txt,
  keep it in step with the FWD lines) send calls made on a PSRAM stack to an internal-stack worker:
  - "flashq" (4 KB): esp_partition_* (+ mmap), esp_ota_* (begin/write/end/abort/set_boot/description),
    raw reads via flash_read_safe() (esp_flash_read itself is NOT wrapped: esp_partition and the panic
    handler sit on it; tcomp.c uses flash_read_safe).
  - "radioq" (3 KB): the public esp_wifi_* calls made outside the Wi-Fi task, and the NimBLE->controller
    VHCI calls (real controller only; the emulator's pvhci_sim.c wraps those itself).
  Called on an internal stack (or from an ISR / before the scheduler) the wrapper calls straight through.
  /api/tasks heap.fwd_flash / fwd_radio count forwarded calls.
- New PSRAM stacks: both HTTP servers (web page incl. firmware update + Wi-Fi scan, HomeKit), hist,
  net_sup. Also fixed latent cases: esp_wifi_set_ps from the sensors task, HAP's esp_wifi_get_mac.
- CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y: our big buffers (EXT_RAM_BSS_ATTR: oled s_pages,
  web s_snap, settings s_cfg, saver s_star, btproxy batch buf), memwatch/extram.lf (mdns_send, lwip
  dns, HAP network io) and IDF's own Wi-Fi/lwIP bss mappings. Static DRAM 63.0 -> 38.5 KB.
- CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM 10 -> 6 (= RX BA window), ~6.4 KB.
- Sim: internal free 142 -> 180 KB (true low 162 KB). Two web OTAs (the 2nd served by the PSRAM-stack
  server), 12 min soak 22 cycles 0 failures 0 resets (HomeKit pair/list/remove, proxy modes, Wi-Fi
  scan, page/CSV, settings, touch + setup hold), history clear, HomeKit reset, battery switch-off +
  tcomp restore: all OK.
- Web: HomeKit-style mark (house in a house) in the status line; tapping a reading in status row 2
  opens its history; Clock screensaver preview (gen_saver_previews.py had only 5 styles);
  stack-free colours: orange < 768 B, red < 512 B (ipc0 at ~950 B free was flagged by the old 1 KB line).
- Installed on the unit 2026-12-23 (miio_fw1; 0.2.31 kept in miio_fw2): HomeKit paired (chip); proxy 38 devices/204 adverts in 20 s, active/passive switching OK (VHCI via radioq on the real controller); Wi-Fi scan 20 networks; internal free 141 KB (0.2.31: 103 KB), true low 123 KB under 12 parallel page/CSV loads; 13 of 26 stacks in PSRAM; no errors. Not yet exercised on the unit: a web update served by the PSRAM-stack server (the next install will be the first).

### 0.2.33 (2026-12-24)
- Battery: on USB with charging done the battery shows 100 % (sensors.c, after the hysteresis):
  the curve read 95 % at the charger's float voltage all day.
- Start-up: the panel comes up right after settings_init() with the RoboLegion wordmark
  (assets/boot_logo.png -> tools/gen_boot_logo.py -> stockui/boot_logo.c), held >= 2 s; until a
  page's first reading arrives, stock's waiting animation (three 7x7 squares at x 65/78/91,
  y 59, an 11x11 frame stepping middle/right/left every ~0.43 s) instead of a blank value.
  Before: dark for ~12 s, then the page.
- Artwork: every bitmap that was lifted from stock (outlined digits, point, %, page labels,
  status icons) is redrawn by tools/gen_ui_assets.py (same sizes and positions). The lifted
  originals are not in the repository; tools/gen_stock_assets.py / test_stockui.sh removed.
- Updates from GitHub releases: components/update (PSRAM task "update", 8 KB): GET
  api.github.com/repos/$CONFIG_CGDN1_UPDATE_REPO/releases/latest (cert bundle), picks the
  asset cgdn1-<ver>.bin (not .ota.bin), compares versions; install follows redirects by hand
  (esp_http_client_set_redirection), checks magic / app desc / project cgdn1, writes through
  the flash worker, shows the update bar, restarts. Daily check (first 2 min after boot,
  retry 1 h after an error) when settings upd_auto (default on). Web: Status -> Software
  Update; POST /api/update/check, /api/update/install; /api/state firmware.update.
  tools/release.sh builds + publishes (refuses PVHCI / dev Wi-Fi builds).
- Bluetooth proxy stage 2: active connections (features ACTIVE_CONNECTIONS | REMOTE_CACHING),
  3 slots (CONFIG_BT_NIMBLE_MAX_CONNECTIONS). API task queues ops; the NimBLE host task runs
  ble_gap_connect (scanning paused while connecting), MTU exchange (connected reported after
  it), lazy discovery on GetServices (services -> characteristics -> descriptors, PSRAM
  tables), read_long, write_flat / write_long / no_rsp, notify (HA writes the CCCD itself),
  connections-free updates. s_tx mutex for socket writes from both tasks; a failed send marks
  the client dead and the API task closes it; a client's devices are disconnected when it
  goes. NimBLE host stack 5120. Emulator test: tools-free BlueZ GATT peripheral on btvirt's
  controller + aioesphomeapi: 6 rounds of connect / services / reads (incl. 300-byte long
  read) / writes / notifications / bad-handle error / disconnect, all pass; client drop
  frees the slot. Not yet tried on the unit.
- Public repo prep: LICENSE (MIT, as the README already said), NOTICE.md, README rewritten
  for users at the top, assets/hero.png and assets/demo.gif (from the emulator).
- Soak (emulator, 12 min): 22 cycles, 0 failures, 0 resets; internal free 173 KB.
- Installed on the unit 2026-12-24 from the GitHub release asset (miio_fw2; 0.2.32 kept in miio_fw1): boots clean, HomeKit paired (chip), battery 100 % on USB, update check reaches GitHub (latest 0.2.33, up to date), proxy flags 103, 25 devices / 136 adverts in 15 s, internal free 136 KB (low 129 KB).

### 0.2.34 (2026-12-24): screen text for the 1-bit panel

The unit's panel is 1-bit (lcd_id 0): oled.c lights every pixel at level >= 4, so the
anti-aliased Inter text came out blobby. Now:
- font_small / font_medium are this project's straight-line pixel font (`tools/pixel_font.py`):
  one 5 x 7 design, scale 1 and scale 2 (the same strokes redrawn with 1 px lines). Baselines
  match the old fonts (ascent 11 / 15). font_big / font_row (clock, Overview numbers) stay Inter.
- Wi-Fi icon redrawn as three concentric flat-top arcs with 45-degree legs + a 3 x 3 dot
  (same row split, so the signal-level masking is unchanged).
- Classic degree sign: two nested squares instead of the thin double circle.
- Boot logo: `tools/gen_boot_logo.py --wordmark ROBOLEGION` (pixel font, scale 3, 2 px strokes).
- Setup screen: the AP name falls back to the small font if it does not fit.
Checked in the emulator by thresholding its frames like oled.c (every page, weather, info,
boot logo, all screensaver previews).

### 0.2.35 (2026-12-24)
- Overview screensaver redrawn for the 1-bit panel: CO₂ big at the top (font_ov_big, 2 px pixel strokes),
  the other four in a 2×2 grid (font_ov) with small labels, right-aligned so there's no gap on the right.
- Info screen (long press in the middle) reorganised: name, WI-FI section (network right, IP big, host.local),
  HOMEKIT section (paired state right, setup code alone on a big line), footer FW + uptime. Pixel fonts only;
  long text is shortened with "..", never clipped.
- Classic digits: two nested 1 px outlines 2 px apart (were three, 1 px apart, which crowded on the
  1-bit panel); dash, degree sign and the start-up waiting boxes match. Still screensaver in Classic
  scales the filled digit shapes and traces fresh outlines (chessboard distance 1 and 1+round(3k)),
  so the lines stay 1 px at any size instead of a smeared bilinear upscale.

### 0.2.36 (2026-12-24): tiles screen, Bluetooth icon, update link
- **Tiles screen** (setting `tiles_on`, NVS `tiles`, web Settings → Display "Tiles screen"): the
  five metric pages become one page (`PAGE_TILES`): one big tile (`s_tile_sel`, RAM only,
  starts on the page that was showing) above a 2 x 2 grid. components/tiles (pure C,
  host-compilable): slots in loop order big, top-right, bottom-right, bottom-left, top-left;
  a tap at an end (left = next) moves every tile one slot in 300 ms (ease-in-out, ~47 frames
  in the emulator). While moving the tiles are opaque framed cards (gfx_clip, new in gfx),
  laid out inside their interpolated rectangle; the big text only once a card is >= 150 px
  wide. Swipes still page to weather/clock; with no other page a swipe turns the tiles. Auto
  page turning goes round the ring once, then to the next page. Light and screensaver follow
  the big tile. BODY_Y 32 -> 21 so the whole tiles area moves on a page swipe.
- **Bluetooth icon**: 7 x 13 rune right of the Wi-Fi icon while Home Assistant is subscribed
  to the proxy and the radio scans (`bt_icon()`); web status bar item proxy/idle/paused.
- **Web status bar "Update 0.2.x"** pill when `firmware.update.available` (or installing);
  click = `#update` (Status tab, scrolled to Software Update, again after the task table loads).
  Phones: uptime hidden while the pill shows.
- Home Assistant (TrueNAS) runs the unit as an ESPHome Bluetooth proxy since 2026-12-24.
- Installed on the unit 2026-12-24 from the release (miio_fw1; 0.2.35 kept in miio_fw2); boot guard healthy, HA proxy reconnected, 135 KB internal free.

### 0.2.37 (2026-12-24): themes
- `tiles_on` (0.2.36 only) replaced by `theme` (NVS `theme`: 0 Carousel default, 1 Tiles); the
  0.2.36 `tiles` key is ignored, so a unit that had tiles on comes back as Carousel.
- Number font and screensavers belong to Carousel: the web page hides those groups for Tiles,
  and the screensaver never starts in Tiles (one that runs stops when Tiles is chosen).
- Overview screensaver removed (Tiles replaces it). Saver numbers kept: 2 is a hole
  (`SAVER_REMOVED`); a stored or posted 2 becomes 0 (Bounce).
- `sb_hide` / `sb_hide_s` (NVS `sb_hide`, `sb_hide_s`, default off / 30 s): the status bar
  hides after that long without a touch, both themes (`header_shown()` in ui.c); a touch
  brings it back (wake() sets s_last_input before the touch acts).
- Previews: saver.bin now holds the 5 screensavers then the 2 themes (saver_host styles
  100 Carousel slide, 101 Tiles turning); canvases pick their entry with `data-prev`.
  70.7 KB (was 45 KB).
- Installed on the unit 2026-12-24 from the release (miio_fw2; 0.2.36 kept in miio_fw1); HA proxy reconnected, 136 KB internal free.

### 0.2.38 (2026-12-24): smoother tiles
- Tiles theme is a single page: no weather/clock pages, so no page dots.
- Tiles animation: no card outlines; cards stay opaque. A swipe drags the tiles with the finger
  (u = travel/150 px); release commits past 35 % or on a flick, else springs back. Taps ease in-out over 300 ms.
- Animation frames render into a temporary internal-RAM buffer (freed after); show() streams from the caller's
  buffer; gfx_fill has a memset fast path. Emulator: 84 frames per 300 ms turn (was 47).
- Hidden setting `oled_mhz` (POST /api/config, 0 = default: mono 2 MHz, grey 8 MHz) re-adds the panel SPI
  device live, to test a faster 1-bit panel clock. Not in the UI; untested above 2 MHz on the real panel.
- Installed on the unit 2026-12-24 via the updater (miio_fw1; 0.2.37 kept in miio_fw2).

### 0.2.39 (2026-12-24): tiles grow and shrink
- gfx_vtext / vfont.c (tools/gen_vfont.py): the screen's pixel font drawn from its strokes at any scale
  (pixel-identical to font_small / medium / ov / ov_big at scales 1, 2, 3, 5), so a tile's name (scale 1..2)
  and value (3..5, 2 px strokes) grow smoothly while it moves to the big slot. Tiles at rest are unchanged.
- Choreographed turn (tiles.c card_rect): the big tile shrinks into one half of the top row, then drops to
  its small slot; the incoming tile rises into the other half, then spreads across; the small tiles follow
  in staggered windows. Stacking: leaving tile bottom, incoming top. No grid lines while moving; the unit is
  left out while a tile changes size; the value slides under the name when there is no room beside it.
- tiles_draw takes linear progress (each tile eases its own window); a tap turn is 420 ms.
- Installed on the unit 2026-12-24 via the updater (miio_fw2; 0.2.38 kept in miio_fw1).

### 0.2.40 (2026-12-24): full screen without the status bar
- "Hide the status bar" now gives the readings the whole screen: ui.c s_full (0 bar, 1 full) animates over
  320 ms (full_to, ease in-out). The bar slides up off the screen (draw_header shifts its rows); a Carousel page
  moves up FULL_LIFT 15 rows to the middle (and the strip then moves whole frames); the tiles stretch over 128 rows
  (tiles_data_t.full: big 48 rows, small 39) with values up to scale 6 / 4, fitted to the tile width (fit_k).
- A touch first slides the bar back, then does its job. Tiles with the bar are unchanged pixel for pixel.
- Installed on the unit 2026-12-24 via the updater (miio_fw1; 0.2.39 kept in miio_fw2).

### 0.2.41 (2026-12-24): brand wordmark on the boot screen
- `tools/gen_boot_logo.py --robolegion`: ROBO light (1 px strokes, condensed 2.5 x 3.5) and LEGION heavy
  (4 px strokes, scale 3), one height (22 px), 153 px wide, as website/logo_final/robolegion_wordmark.svg sets it.
- Installed on the unit 2026-12-24 via the updater (miio_fw2; 0.2.40 kept in miio_fw1).

### 0.2.42 (2026-12-24): one icon set in the status bar
- Wi-Fi (15 x 11, levels dot / 1-3 arcs), Bluetooth rune (6 x 11), charging bolt (6 x 11) and battery
  (20 x 11, body 18 + tip, fill in proportion) are all 11 rows on rows 5..15 (stockui.c icon()); the page dots moved
  to row 10 (STOCK_DOTS_Y) to sit on their centre. The old stock_wifi / stock_bolt / stock_battery_full bitmaps are no
  longer drawn.
- Installed on the unit 2026-12-24 via the updater (miio_fw1; 0.2.41 kept in miio_fw2).

### 0.2.43: one carousel with a settings menu (2026-12-24)
- Themes are gone (`theme`, `sb_hide`, `sb_hide_s` removed from settings, the web page and the
  API; their NVS keys are left unused). Pages: tiles, Temp, RH, CO2, PM2.5, PM10, weather and
  clock if on, Settings. The ends and swipes move the strip on every page (the tile-turning code
  in ui.c is gone; tiles.c still has the choreography, used by saver_host style 101 only).
- `tile_big` (new, default CO2): the reading in the big tile; menu Pages → Big tile and the web
  page's Display group.
- The status bar always hides after 30 s without a touch (SB_HIDE_MS), no setting.
- components/ui/menu.c: the on-screen menu (OVL_MENU). Middle tap on the Settings page or a long
  middle press anywhere opens it; ends move (left = down), middle selects, long middle = back,
  a swipe moves a row per 30 travel (0.2.44: right end = down, left end = up); closes after 30 s. Rows: submenu, switch (sliding knob),
  choice (tap steps, wraps), action, read-only, Back. BT proxy / HomeKit / Restart ask first
  ("Restart?") and restart from the ui task (esp_restart wrap hands over to an internal stack).
- gfx_cut(): text cut out of a lit bar (gfx_text otherwise only brightens).
- Emulator after a PC reboot: run `tools/btvirt.sh start`, then power-cycle the sim (the
  bridge mounts /tmp/bt-server-bredrle at QEMU start), else NimBLE logs HCI timeouts.
- Release image 1636 KB of 1920 KB.
- Installed on the unit 2026-12-24 via the updater (miio_fw2; 0.2.42 kept in miio_fw1): boot guard healthy, HomeKit paired (chip), 135 KB internal free, Home Assistant back on the BT proxy.

### 0.2.44 (2026-12-24)
- Menu: right end = down, left end = up (a swipe toward the right end = down).
- Status → Device: "Firmware slot" bar under Internal RAM / PSRAM: `fw_slot` (running partition)
  and `fw_size` in /api/state; the size is read once from the image's segment headers
  (web.c image_size, flash_read_safe; equals the .bin length).
- 0.2.44 installed on the unit 2026-12-24 via the updater (miio_fw1; 0.2.43 in miio_fw2): healthy, HomeKit chip, 135 KB internal free; slot bar 1676016 / 1966080.

### 0.2.45: Games (2026-12-24)
- Menu → Games → Robo Run (components/ui/games.c): an original endless runner (robot, crates,
  crate stacks, drones; the user asked for Chrome's dinosaur game with its sprites: declined,
  same play with our own art). Runs inside the ui task until a long middle press on the
  start / game-over screen or 60 s untouched, then back to the Games list.
- Jumps poll the finger directly (touch_down(), new in components/touch): a jump starts at
  touch-down, letting go while rising cuts it short. Start / restart go by TOUCH_TAP so a hold
  can mean leave. Best score in NVS (settings_set_str "run_best").
- Host check: a scripted player (jump when a crate is 4..14 px ahead) survives 6000 frames.
- 0.2.45 installed on the unit 2026-12-24 via the updater (miio_fw2; 0.2.44 kept in miio_fw1): healthy, HomeKit paired (chip), 135 KB internal free.

### 0.3.1 (2026-12-24): compressed updates and artwork

- `gfx/inflate.c`: own raw-deflate decoder (puff.c structure). Not the ROM miniz: the chip runs
  with the PSRAM cache workaround, and ROM code isn't built with it. Host-tested against Python
  zlib (20 streams incl. the release bin, levels 0-9) and 400 corrupted/truncated streams under
  ASan/UBSan.
- `update/fwota.c`: one installer for the GitHub updater and the web upload. Sniffs gzip
  (1f 8b), unpacks on the fly (32 KB PSRAM window), stages the first 4 KB to check the app
  descriptor before touching the slot, checks gzip CRC32 + size, then esp_ota_end verifies the
  image as before. The updater prefers the release asset `cgdn1-VER.bin.gz`; release.sh now
  uploads it. 0.2.45 and older only know the plain .bin.
- Artwork: `tools/pack_assets.py` runs at build time on fonts.c, digit_fonts.c, stock_assets.c,
  weather_icons.c, boot_logo.c (sources unchanged; host harnesses still compile them). Arrays
  become `(blob + offset)` into an EXT_RAM_BSS blob, unpacked in ui_buffers() before the splash.
  33 KB -> 6.6 KB; release image 1,679,856 -> 1,662,928 B (-17 KB net, decoder code included).
- Web server stack 6144 -> 7168 (PSRAM): after gzipped uploads it had 1040 B left.
- Emulator: .gz upload of the 1.57 MB dev image (1.06 MB) installed and booted (~6 min, the
  emulated CPU unpacks slowly); damaged byte -> "damaged (checksum)", cut short -> "damaged",
  gzip of junk -> "not an ESP32 application image"; slot untouched each time.
- Not run: the probe build (PROBE=1) with the EXT_RAM blob; the updater's .gz download (needs a
  published release).
- 0.3.1 published and installed on the unit 2026-12-24 via the updater (plain .bin, as 0.2.45 can't unpack .gz; miio_fw1, 0.2.45 kept in miio_fw2): healthy, HomeKit paired (chip), BT proxy client back, 134 KB internal free, slot 1,662,928 / 1,966,080.

### 0.3.2 (2026-12-24): second game, light colours, no 7 s hold

- `ui/ball.c`: Bounce Ball. Paddle centre = raw strip position (touch_last: 0xE1 left end ..
  0x09 right end) mapped onto the width, smoothed (1 - e^-30dt); exit angle from the hit
  offset (±60°); 8x4 bricks, 3 lives, faster walls and a narrower paddle per level; best in NVS
  `ball_best`. Leave = long press in the middle on the start/end screens (as Robo Run).
  Host run (scripted player) cleared 4 walls; a still paddle loses 3 balls -> game over.
- Status light: purple on the Settings page and in the menu (CO2 alert still wins); rainbow
  (hue round every 3 s) while an update installs, replacing stock's white. Games return when
  an update starts (`ui_updating()`), so the update screen and rainbow show.
- The 7 s hold at an end no longer starts Wi-Fi setup (Settings -> Network -> Wi-Fi setup does).
- Emulator: Settings page 24,0,74 (purple), menu purple, Temp blue, Tiles green; rainbow
  sampled through the full hue range during a .gz upload; game -> update screen mid-game;
  paddle follows drags to both edges.
- 0.3.2 published and installed on the unit 2026-12-24 via the updater (miio_fw2; 0.3.1 kept in miio_fw1): healthy, HomeKit paired (chip), BT proxy client back, 135 KB internal free, slot 1,672,096 / 1,966,080.

### 0.3.3 (2026-12-24): dotted grid lines

- User photo: the tiles screen's full-width 1 px lines came out faint and patchy on the real
  panel while the vertical line and text were solid. The panel dims a row the more pixels it
  lights (passive-matrix style row loading); the emulator can't show this. The tiles grid and
  the menu's title rule are now dotted (one pixel in three). Watch for the same effect on
  other wide lit areas (menu selection bar, Bounce Ball brick rows).
- 0.3.3 published and installed on the unit 2026-12-24 via the updater (miio_fw1; 0.3.2 kept in miio_fw2). First compressed download confirmed in the log: 'gzipped image, 1122963 bytes' -> '1122963 bytes in, 1672128 bytes written', ~44 s.

### 0.3.4 (2026-12-25): smooth rainbow

- The update rainbow stepped: it was set from the ui loop, which stalls while flash is written,
  and linear 8-bit values step coarsely at the dim end. Now `board_led_fade()` hands each
  segment to the LEDC hardware fade (`ledc_fade_func_install(0)`, `ledc_set_fade_time_and_start`
  NO_WAIT), 24 points round the wheel in 4.8 s, gamma 2.5 at the points. Once fades are in use
  `board_led()` switches to `ledc_set_duty_and_update` (waits for a running fade, <= 200 ms).
- Emulator, during a .gz upload: 116 LED changes in 6 s in small steps (1,2,3,4,7,10,12,15...)
  vs one jump per 250 ms before.
- 0.3.4 published and installed on the unit 2026-12-25 via the updater (miio_fw2; 0.3.3 kept in miio_fw1); gz download 1,125,641 bytes; boot guard healthy, HomeKit chip pairing, BT proxy client back, 133 KB internal free (low 115 KB).

### 0.3.5 (2026-12-25): join Wi-Fi from the screen, HomeKit QR on the screen
- ui/wifiui.c (Settings → Network → Join network, menu result MENU_WIFI_SETUP): scan list
  (net_scan: one entry per SSID, strongest first, tick on the current one, lock + bars), then
  - keyboard for secure networks: 16 cells of 10 px across the strip (prev set, 12 characters,
    next set, delete, done; 8 sets cover printable ASCII). Finger position = touch_last raw
    0xE1 (left) .. 0x09 (right), ±3 px hysteresis; lifting types the cell from ~40 ms before
    the lift (the last readings move as the finger leaves). Delete on empty = back; done needs
    0 or 8+ characters. The password is shown in clear on the screen, never logged.
  - "Set up with phone": net_setup_mode(true) + QR `WIFI:S:AirMonitor-XXXX;;`, then once a client
    joins (net_status.ap_clients) a QR of http://192.168.4.1/; done when the page's save makes the
    station reconnect. The emulator's SoftAP model joins a "client" at once, so there it goes
    straight to the second QR.
  - WPS PBC (net_wps_start): station only for its duration (apply_mode holds still), events in
    the event task (success → try the credentials it got; failed/timeout/overlap → restore).
    esp_wifi_wps_enable/start/disable added to the radioq wraps.
- net_try(): the new network is tried with its own credentials (s_try_*, cur_ssid()); saved by
  the supervisor once it has an IP; after 3 disconnects (own ASSOC_LEAVE ignored) or 25 s the
  saved network comes back (back_to_saved). Reasons: 15/202/204/2/14 → "Wrong password?",
  201/210/211 → "Network not found". The old OVL_SETUP overlay and the 10-minute setup screen are gone.
- Simulator builds (CONFIG_CGDN1_BT_PVHCI) add a made-up secure "Sim WPA" to the list: its join
  fails with 201, which exercises the keyboard and the fallback.
- HomeKit → Show QR code (only listed while not paired; menu clamps the selection when the list
  shrinks): QR of hk_status.payload at 4 px + the code in three groups; leaves once paired.
- components/qrcode: Project Nayuki's QR Code generator (MIT), unchanged.
- Release image 1,712,816 B (+36 KB: WPS, QR, screens); ~253 KB free in the slot.
- 0.3.5 published and installed on the unit 2026-12-25 via the updater (miio_fw1; 0.3.4 kept in miio_fw2); gz 1,150,884 bytes; boot guard healthy, HomeKit chip pairing, BT proxy client back, 134 KB internal free (low 116 KB). Slider keyboard, WPS and the phone QR's first screen still to be tried on the unit.

### 0.3.6 (2026-12-25): rainbow on a hardware timer, "Back" in the main menu
- The update rainbow is stepped by a GPTimer interrupt (CONFIG_GPTIMER_ISR_CACHE_SAFE) every 5 ms
  that writes the LEDC low-speed channel registers itself (board.c rb_tick/rb_set: IRAM code,
  DRAM gamma table and state, no switch - its jump table would sit in flash). It runs on while
  flash writes stall the UI task; one lap in 2.56 s. board_led() stops it. The LEDC fade service
  (0.3.4) is gone.
- Emulator, during an upload: 151 LED changes in 30 s, largest jump 18 %, longest gap 172 ms
  (0.3.5's fades: stalls of seconds on the unit).
- Main menu: its last row says "Back" like the submenus (it closes the menu).
- Cyan status light (LED_CYAN 0/0.75/0.75 × level) from ui_splash until the first valid reading of any metric (s_starting), replacing the orange blink at boot; and during "Goodbye". Emulator: cyan at 2.6 s with the logo, green at 11 s.
- power_off: after dropping the latch it now stays dark while the button is held (the held button keeps the board powered; the UI loop used to relight the LED), then esp_restart() if still alive 2 s after release (USB plugged in meanwhile). Emulator: button held 6 s, cyan then dark, no relight.
- 0.3.6 published (bin 1,715,072 B, gz 1,151,771 B) and installed on the unit 2026-12-25 via the updater (gz download, miio_fw2; 0.3.5 kept in miio_fw1): boot guard healthy, HomeKit paired via chip, BT proxy client back, 133 KB internal free.

### 0.3.7 (2026-12-25): middle tap turns the tiles
- On the tiles page a middle tap plays the ring turn (tiles_draw dir +1 over 420 ms, frames in an internal-RAM buffer) and the next reading becomes the big tile; saved as settings tile_big (same as Settings → Pages → Big tile). Ends still change page; a long middle press still opens the menu. If the status bar is hidden it slides back first. Emulator: CO2 → Temp → RH, ~51 frames per turn.
- 0.3.7 published (bin 1,715,472 B, gz 1,152,023 B) and installed on the unit 2026-12-25 via the updater (gz, miio_fw1; 0.3.6 kept in miio_fw2): boot guard healthy, HomeKit paired via chip, BT proxy client back, 133 KB internal free.

### 0.3.8 (2026-12-25): tiles turn clockwise
- tiles.c SLOT_X mirrored to {0, 0, 0, 80, 80}: slot 1 top-left, 2 bottom-left, 3 bottom-right, 4 top-right. "Next" (the middle tap) now turns clockwise: the top-left reading rises into the big tile, the big one shrinks into the top right, the right column moves down, the bottom row left, the left column up. Reading order unchanged (CO2 → Temp → RH → PM2.5 → PM10). Emulator: 49 frames in 428 ms.
- 0.3.8 published (bin 1,715,472 B, gz 1,152,026 B) and installed on the unit 2026-12-25 via the updater (gz, miio_fw2; 0.3.7 kept in miio_fw1): boot guard healthy, HomeKit paired via chip, BT proxy client back, 133 KB internal free.

### 0.3.9 (2026-12-25): end taps follow the page order on screen
- A tap on the right end now goes to the next page (the one on the right, the dot moving right), the left end to the previous one. Stock 4.8.5 had it the other way round (left end = next, as the strip moves left); swipes unchanged (finger toward the left = next). Emulator: right, right, left = Tiles → Temp → RH → Temp.
- 0.3.9 published (bin 1,715,472 B, gz 1,152,025 B) and installed on the unit 2026-12-25 via the updater (gz, miio_fw1; 0.3.8 kept in miio_fw2): boot guard healthy, HomeKit paired via chip, BT proxy client back, 134 KB internal free.

### 0.3.10 (2026-12-25): third game, Highway
- ui/road.c: top-down four-lane road (lanes 30 px, x 20..139). Your car steers to the lane under the finger (a quarter of the strip per lane) and glides to its centre (no parking on a lane line between two cars: it was an exploit, traffic gaps 18 px > car). Traffic (cars 12x20, trucks 14x34, 1 in 5) comes down at 0.55 of the road speed (70 → 230 px/s, +3/s); score = distance / 10; one crash ends it; best in settings str "road_best". Menu Games → Highway (MENU_GAME_ROAD).
- Always passable: an open lane no car spawns in, moving only to a neighbour with both lanes clear for 85 traffic px (SHIFT_CLEAR); and a car spawns in your lane only if a lane beside you is clear from y 20 down past your car.
- PC check (host harness with a planner that knows the cars, 4.8 s horizon): 16 seeds x 192 s at top speed, no unavoidable moment, no crash; a car that never steers crashes at 65..113. Emulator: menu → start → steer → crash → "New best! 26" → hold middle → Games list shows best 26.
- 0.3.10 published (bin 1,719,680 B, gz 1,154,863 B) and installed on the unit 2026-12-25 via the updater (gz, miio_fw2; 0.3.9 kept in miio_fw1; 0.3.10 > 0.3.9 compared numerically OK): boot guard healthy, HomeKit paired via chip, BT proxy client back, 133 KB internal free.

### 0.3.11 (2026-12-25): trend arrows, history on the screen, Sky Hop, steadier middle taps
- Trend arrows (ui/trend.c): one sample per metric a minute (31 kept, reset by a missing reading); after 11 samples the mean of the newest 3 vs the oldest 3 against a step (CO2 50 ppm, temp 0.3 °C, RH 2 %, PM 3) draws a 7x9 ↑/↓ right of the label on each reading's page. Sampling pauses while a game or the history view runs. Emulator: CO2 650 → 1000, ↑ after ~12 min; steady PM2.5 shows none.
- History view (ui/histui.c): a long middle press on a reading's page opens its graph from the history store (hist_get): 24 h (1 h buckets) or 7 days (4 h buckets), each bucket a min–max bar plus a mean dot joined by lines, dotted guides with min/mid/max labels, minimum span per metric, °F if set; "No history yet" when empty. Middle tap = 24 h ↔ 7 days, ends = previous/next reading (right = next), long press / 60 s idle / an update = back. On the tiles, Weather, Clock and Settings pages the long press still opens the menu. Redraws every 10 s.
- Sky Hop (ui/sky.c) replaces the planned Snake: an original flap-genre game (drone through gaps in towers). Each finger landing lifts (touch_presses() counter in the touch reader, so a press between frames isn't lost); gaps 46 → 36 px, consecutive gaps at most 38 px apart, speed 52 → 82 px/s; best in settings str "sky_best"; Games → Sky Hop. PC check (planner): no impossible gap in 8 seeds x 240 s. Emulator: lifts counted 1:1 with taps, crash → game-over card (towers cleared) → tap restarts, hold leaves; the emulator runs the game at ~1/3 speed (slow frames, dt capped at 40 ms), real unit full speed.
- Touch: a drag now needs 10 raw units of travel when it starts in the middle zone (8 at the ends; was 3), so a slightly wobbly middle tap or long press isn't taken as a small swipe. Emulator: 7-unit wobbles on the tiles page turned the tiles (taps).
- 0.3.11 published (bin 1,726,240 B, gz 1,159,142 B) and installed on the unit 2026-12-25 via the updater (gz, miio_fw1; 0.3.10 kept in miio_fw2): boot guard healthy, HomeKit paired via chip, BT proxy client back, 132 KB internal free.

### 0.3.12 (2026-12-25): Sky Hop takes any press
- On the unit most Sky Hop presses were short slides (the log: drags of 100–180 units ending at the right end), which lifted (any finger landing counts) but didn't restart after a crash: only a clean TOUCH_TAP did. Now the start screen and the game-over screen take any short press anywhere (TOUCH_TAP or a drag's TOUCH_RELEASE; 0.6 s after the crash); holding the middle still leaves. Other games unchanged (a finger still on the strip at the crash would restart them on release). Emulator: start by a slide, lifts from an end tap and a slide, restarts from a slide and from an end tap, hold leaves.
- Not changed: a touch-down "settling" filter was tried and dropped; the unit's log showed real slides, not a reading glitch.
- 0.3.12 published (bin 1,726,224 B, gz 1,159,122 B) and installed on the unit 2026-12-25 via the updater (gz) into miio_fw2; boot guard healthy, HomeKit chip-paired, BT proxy client back, 131,923 B internal free.

## 0.3.13: Star Guard

Fifth game (ui/star.c, Settings → Games): the ship at the bottom follows the finger along the strip
(absolute position, as Bounce Ball's paddle) and fires on its own every 190 ms. Rocks drift down:
big (3 shots) breaks into two middle (2 shots), middle into two small (1 shot); 5/10/15 points. A
broken big rock sometimes leaves a capsule: a three-way gun for 10 s. Three ships, 2 s untouchable
after a loss (close rocks are cleared); rocks that get past cost nothing; spawn rate, speed and the
share of big rocks ramp up over 3 minutes. Any short press starts; after the game is over only a
press that began after it restarts (the finger is usually still down when the last ship goes).
State lives in one PSRAM block for the run (the ui task's stack has ~3.5 KB spare). Best score in
settings key star_best. PC autopilot (human-speed finger): runs of 20–136 s, 400–3100 points.
- 0.3.13 published (bin 1,734,176 B, gz 1,164,231 B) and installed on the unit 2026-12-25 via the updater (gz) into miio_fw1; boot guard healthy, HomeKit chip-paired, BT proxy client back, 131,551 B internal free.

## 0.3.14: /history.csv

GET /history.csv (web.c history_csv_get): all stored hours, one row an hour, every reading's
mean/min/max, with `local_time` (device time zone, "YYYY-MM-DD HH:MM:SS", read as a date by
spreadsheets) and `utc_time`. Open like the other read-only pages. The page's Download as CSV
button now saves this same file. Checked in the emulator against /api/history: 13,104 values,
0 mismatches.
- 0.3.14 installed on the unit 2026-12-25 via tools/ota_push.py into miio_fw2 (boot guard healthy, history kept), then published (bin 1,735,536 B, gz 1,165,230 B).

- README tours redone for 0.3.14 (2026-12-25): assets/demo.gif (device) and assets/web-tour.gif (web page).
  Names, addresses, codes and place in them are made up. Recorder and compositor: ~/.cache/qingping_cgdn1/tour.

### 0.3.15 (2026-12-25): hidden rows of the web page
- `[hidden]{display:none!important}`: rows with `.cell{display:flex}` ignored `hidden`, so Status > Software Update
  showed "Download and Install" and the notes when already up to date.
- 0.3.15 published and installed on the unit 2026-12-25 with its own updater (miio_fw1; 0.3.14 kept in miio_fw2): healthy, HomeKit paired (chip), proxy client back, no hidden rows showing.
