# CGDN1 hardware notes

Collected from the stock 4.8.5 firmware analyses and hardware tests of other projects; each fact
names its source. The simulator models exactly this; anything marked *unverified* is what the
first test on our own unit has to confirm.

Sources: [noxend/qingping-cgdn1 docs/hardware.md](https://github.com/noxend/qingping-cgdn1/blob/main/docs/hardware.md) (N),
[nemethhh/esphome-qingping-cgdn1 docs/hardware.md](https://github.com/nemethhh/esphome-qingping-cgdn1/blob/main/docs/hardware.md) (E),
[catskull/qingping-co2-research docs/PINOUT.md](https://github.com/catskull/qingping-co2-research/blob/master/docs/PINOUT.md) (C).

## SoC and flash

ESP32-WROVER-B, 4 MB flash DIO 80 MHz, stock bootloader ESP-IDF 4.0.3 (v4.0.3-219), no secure boot,
no flash encryption, no rollback (N, E, C; bootloader confirmed in C's dump: never reads GPIO inputs,
so no button-triggered recovery or test-app boot). The factory-MAC eFuse fails its CRC on these
units (E, C) → `CONFIG_ESP_MAC_IGNORE_MAC_CRC_ERROR`. USB-C carries power only (N).

| Partition | Type | Offset | Size | Contents |
|---|---|---|---|---|
| nvs | data/nvs | 0x9000 | 0x4000 | stock Wi-Fi, `cleargrass` settings, HomeKit pairing keys |
| otadata | data/ota | 0xD000 | 0x2000 | boot slot selection |
| phy_init | data/phy | 0xF000 | 0x1000 | |
| miio_fw1 | app/ota_0 | 0x10000 | 0x1E0000 | |
| miio_fw2 | app/ota_1 | 0x1F0000 | 0x1E0000 | |
| test | app/test | 0x3D0000 | 0x23000 | stock config store; factory record at 0x3D2000 |
| factory_nvs | data/nvs | 0x3F3000 | 0x4000 | HomeKit setup (`hap_setup`) |
| nvs_keys | data/nvs_keys | 0x3F7000 | 0x1000 | |
| minvs | data/0xFE | 0x3F8000 | 0x4000 | miIO data |

Factory record at 0x3D2000 (N): `5A`, MAC, `A5`, serial length at +0x4A and serial, `lcd_id` at +0x5D.

### Package ID 3

Our unit's eFuse BLOCK0 (espefuse, 2026-12-21): `CHIP_PACKAGE = 3`, `CHIP_PACKAGE_4BIT = 0`,
silicon v1.0, coding scheme 3/4, VDDSDIO forced to 3.3 V, factory-MAC CRC wrong. Package 3 is
an ID Espressif never assigned (0 D0WDQ6, 1 D0WDQ5, 2 D2WDQ5, 4 PICO-D4, 5 PICO-V3-02,
6 D0WDR2-V3, 7 U4WDH). noxend's units have the same (N: `firmware/components/esp_psram`).

PSRAM start-up picks the PSRAM pins by package ID, and upstream ESP-IDF calls `abort()` on any
ID it doesn't know ("Not a valid or known package id: 3"). That is true of every release from
4.0 to 5.5. Qingping's own IDF 4.0.3 fork logs the error and carries on with the D0WD pins (CLK
GPIO17, CS GPIO16): stock prints it on every boot, on UART1. An unpatched IDF 5 build with PSRAM
started at boot therefore aborts before `app_main`, before the power latch goes up: the unit
restarts every ~0.4 s, UART0 shows only the ROM banner and `entry 0x40080638` each time, and on
battery it stays on only while the button is held. Firmware 0.2.3 did this to our unit (recovered
over serial, 2026-12-22). Fixed in 0.2.7 by a patched copy of IDF's `esp_psram`
(`firmware/components/esp_psram/README.md`), the same fix as N's.

The simulator now boots with this BLOCK0 by default (`tools/efuse_image.py`, profile `cgdn1`),
so a build that would abort on the unit aborts in the simulator too.
Per-device: never write it, nor anything from 0x3F3000.

## Pins

| GPIO | Function | Source |
|---|---|---|
| 23 | power latch, high at boot or the unit switches off on battery | N, E |
| 13 | peripheral rail, powers the PM sensor | N, E |
| 18 | high stops the PM sensor fan (N, on hardware); E drives it high as a rail | N, E |
| 36 | back button, low while pressed | N, E, C |
| 34 | USB present, low | E, C |
| 35 | charging, low on USB | N, E |
| 39 | battery voltage, ADC1 ch3, 1:2 divider | N, E |
| 25 / 21 / 19 | RGB LED R / G / B (LEDC) | N, E, C |
| 26 / 27 | I2C0 SDA / SCL, 20 kHz: SCD40 0x62, SHT4x 0x44, PMSA003I 0x12, MFi 0x10 | N, E, C |
| 12 / 14 | I2C1 SDA / SCL, 400 kHz: touch controller 0x0C | N, E, C |
| 32 | touch data ready, low | N, E, C |
| 4 / 5 / 15 / 2 / 22 | OLED MOSI / SCLK / CS (held low) / DC / RST | N, E, C |

## Observed running stock 4.8.5 in the simulator

- Stock logs on **UART1**, not UART0 (which explains a silent UART0 on hardware).
- **Where UART1 goes (stock bootloader, disassembled 2026-12-22):** its console set-up does
  `uart_tx_switch(1)`, sets IO_MUX MCU_SEL = 2 (plain GPIO) on GPIO1 and GPIO3, routes U1TXD
  (signal 17) to **GPIO0** with `gpio_matrix_out` and U1RXD from GPIO35, at 115200. So after the
  stock bootloader, UART0 reaches no pin: stock's log, the ROM's prints and any app's early logs
  and panic output come out on **GPIO0 (the BOOT pad)**, and an app logging on UART0 is silent on
  hardware. QEMU doesn't model the pin mux, so in the simulator UART0 output still shows.
- **Why stock moves its log off UART0** (inference from the image, not documented anywhere): stock
  is Xiaomi's MIIO Wi-Fi module firmware built for this product (`miio_app`, IDF fork "Sparrow",
  strings `cmd.get_down`, `down update_fw`, `cmd.mcu_version`, `MIIO MCU VER`, `cmd.factory`,
  `mcu_fw_download`, a UART driver). In Xiaomi's module design UART0 (GPIO1/3, the module's
  pins to the product's MCU) carries the MIIO text protocol (`get_down` / `result` / `props`,
  factory test), so logs must not appear there and the SDK sends them to UART1 instead. The
  Air Monitor Lite has no separate MCU, but the module firmware keeps that layout; GPIO0 for the
  log TX is simply a free pad that is already on the test points (BOOT).
- Serial bench: the CH340 adapter used here (USB bcdDevice a2.33) runs ~3.7 % slow; at 115200 the
  ESP32 is right at the edge of its window (clean from ~115 200 to 124 000), so reads are
  intermittently garbled. Read at ~119 600. esptool is unaffected (the ROM autobauds to the host).
  The ESP32 side is exact (all consoles run at 115200 off the 40 MHz crystal; Wi-Fi works, which
  needs the crystal within ppm), so the fix is an adapter with an accurate clock (CP2102, FT232,
  CH340 with a crystal), not a different firmware baud rate.
  Opening the port resets the chip (RTS on EN), whatever pyserial's line settings.
- Stock drives GPIO13 **and GPIO18** high (E's map); N reports 18 high stops the PM fan.
  Our firmware keeps 18 low for now — to be settled on hardware.
- Stock's flash access is QIO at 80 MHz; its OLED transfers use SPI DMA; it reads the battery
  through ADC1 one-shot (RTC controller) and waits on the done bit.
- Boot order: settings → I2C1 (touch) → MFi check on I2C0 → sensors → OLED (`lcd id 1`) →
  miIO stack → BT controller → PHY → HomeKit → Wi-Fi.
- SCD40: stock stops then starts periodic measurement (`3F86`, `21B1`), polls data-ready
  (`E4B8`) and reads `EC05` as **15 bytes**, checking the CRC of all five words (the last two
  go to unused outputs). A real SCD40 therefore answers beyond the documented 9 bytes; the
  simulator returns two zero words there. What they hold on hardware is unknown.
- With no network stored, stock provisions three ways at once: Mi Home access point
  `cgllc-airm-cgd1st_mibt0000`, HomeKit WAC2 access point `Qingping Air Monitor Lite-00000`
  (MFi chip on I2C0 for authentication), and BLE beacons, alternating a Xiaomi MiBeacon
  (0xFE95, product 0x0C3D = model `cgllc.airm.cgd1st`) and a Qingping one (0xFDCD, product
  0x24) (S, from the simulator running stock 4.8.5).
- Long touch: Global_Task counts ticks while the left end is held (touch event bits & 6 == 4);
  at 40 ticks (~7.2 s) it logs "触发重置网络操作", saves the page position, calls the miio
  restore (clears miio network/binding data, erases the 0x3E9000 sector, sends
  `cmd.restore` when connected, resets HomeKit data) and arms a 5 s "reboot timer". After the
  reboot stock is in binding state for one boot and shows the large Wi-Fi icon. The touch
  driver's `TT` in "release ... TT:%d" counts 10 ms ticks and saturates at 400.
- Secrets: `factory_nvs` (namespace `hap_setup`: setup_id, setup_salt, setup_verifier, read by
  esp-homekit-sdk's `hap_platform_keystore`). `minvs` and `nvs_keys` are blank (all 0xFF) in
  the unit's backup: stock never uses NVS encryption (no nvs_flash_secure_init) or `minvs`.
  `phy_init` holds stock's PHY init data ("PHYINIT"); stock keeps RF calibration in `nvs`
  namespace `phy`. Ours uses neither (init data built in, calibration not stored). The firmware's
  setup payload is the SDK default X-HM://002LETYN1ES32 (code 111-22-333, ID ES32); the real
  per-unit setup values come from `factory_nvs`.
- Stock logs mostly in GBK, a few lines (battery task) in UTF-8.
- The status LED is faded (ledc_fade_start with WAIT_DONE); sys_init blocks until the fade's
  duty-change-end interrupt, and only then creates Global_Task (long touch, timeouts).
- Pairing (Qingping+): binding is a BLE GATT session with the phone (`qpble gatts task`); the
  device re-enters binding mode on a GATT disconnect in some states.
- BLE provisioning (Private Access) GATT service `22210000-554a-4546-5542-46534450464d`
  (bitrate16/qingping; confirmed against stock 4.8.5 in the simulator). Characteristics, each
  written as `<len+1><type><data>` in 20-byte ATT Write-Command chunks:
  `0000000d` Wi-Fi (type 0x01, `"<ssid>","<password>"`), `00000001` link token (type 0x01 then
  0x02, 16 bytes) / MQTT connection (type 0x17, `<host> <port> <login> <password>`) / MQTT
  topics (type 0x18, `<client_id> <read_topic> <write_topic>`). Reads notify on `0000000e`,
  `00000002`, `00000018`. Stock applies the Wi-Fi command at once (persists SSID to `nvs`) and
  starts the private-MQTT tasks (`airmx_mqtt_*`). The broker config (ServerIp/Port/ClientId/
  User/Pass/Rx/Tx) **persists** into the `test` partition config store at ~`0x3D15A4` (below the
  factory record at `0x3D2000`), so it survives the post-binding reboot (`绑定重启回调`). After
  the reboot APP_MQTT reloads it and dials the broker on its own. (Earlier notes that only the
  SSID persisted were a misread — the broker strings live in `test`, not `nvs`.)
- Type-23 OTA completes on **unmodified stock, no patches** (corrected 2026-12-17). An instance
  left dialing a local broker ran the OTA to 100% with no gdb and flipped its own otadata by
  itself (`otaseq0=5 → otaseq1=6`, active slot = reader `0.1.0`). The OTA download buffer is
  `malloc`'d (`0x400e1177` → `0x400970a0`); on a fresh boot it lands in internal DRAM, which
  `arch_flash_write` (`0x40164278`, guard `0x401642df`) accepts. The `[W] arch_flash: data from
  DROM.` warning (source `<= 0x3fefffff` = PSRAM `0x3f8xxxxx` / DROM `0x3f4xxxxx`) only appears
  when the buffer spills to PSRAM under internal-heap **fragmentation** (seen after ~2 h sim
  uptime, 64 KB free; absent on a fresh boot, 69 KB free). It is a transient retry, not a hard
  stop — stock retries until the buffer is internal and the OTA still finishes. The
  `qp_ota_write_flash:510,0` line is a 510-byte chunk + ESP_OK (0), not a zero-byte write.
  `tools/sim_ota_writefix.gdb` (seed strings + skip reboot + force the PSRAM compare) is only a
  fragmentation fallback for forcing a run out of a stale sim state; it is **not** needed on a
  fresh boot or a real device.

## Stock screen, status light and calibration (measured from stock 4.8.5 in the simulator)

**Screen.** Strictly 1-bit (levels 0/15). Pages PM2.5 → PM10 → CO₂ → temperature → humidity
(`page_sequence` 82721); next page wraps, previous stops at the first. Swipes need speed and
distance (stock logs `slideing dir … speed:N`; slow drags are refused with "not more slideing").
Header: Wi-Fi icon (7,5); page indicator 2×2 dots at x = 68 + 6i, y 13, the current page a
hollow 4×4 square one pixel up-left; charge bolt (136,7) whenever USB is present; battery
(146,9). Digits 31×55 at rows 39..93 in a multi-stroke outline style, a narrow 10 px "1"; glyph
gap 6 px, 12 px beside a "1", 6 px around the 3×3 decimal point; the number starts at
x = 80 − ⌊w′/2⌋ − 1 with w′ its width without the gap after the point; humidity's 15×15 "%"
follows the digits outside the centring; labels/icons at rows 110..124. PM10 shows at most 999.
Our firmware keeps this layout (sizes and positions) with its own drawings of the digits, labels and
icons (`tools/gen_ui_assets.py`).

**Screensaver** (`screensaver_type` 1, after 120 s idle; stock logs "准备进入屏保页面:120"): the
header disappears and the reading with its label moves 1 px per ~50 ms — right along the top or
bottom edge, then diagonally back left while crossing to the other edge (digit top between rows
4 and 39, about ±17 px around the centre). Any touch ends it. Other defaults logged at boot
(`QP_Plus_Setting`): display off 600 s and power off 1800 s idle (battery), auto slide 120 s,
`temp_unit` 0, CO₂ sampling interval 2.

**Status light** (`calculate_rgb_led_status` 0x400e6390): the level of the page shown, evaluated
when a swipe settles (stock does not re-evaluate while staying on a page; our firmware does).
Thresholds (live parameter struct at 0x3f800114.., defaults; the PM tables are picked by
`ucPm25Standard`, 0 = China, from pointer arrays at 0x3ffbdce4 / 0x3ffbdcf8):

| | |
|---|---|
| PM2.5 | ≤35 green · ≤75 yellow · ≤115 orange · ≤150 red · ≤250 purple · >250 deep red |
| PM10 | <50 green · <150 yellow · <250 orange · <350 red · <420 purple · ≥420 deep red |
| CO₂ | ≤1000 green · ≤2000 orange · ≤3000 red · >3000 dark red |
| Temperature | <23.0 blue · <26.5 green · <28.0 yellow · ≥28.0 orange |
| Humidity | <20 orange · <40 yellow · <60 green · ≥60 blue |
| no reading | orange, blinking |

Colour → duty fraction R/G/B (0x400e7f90; driven as percent on GPIO25/21/19): blue 0/0.45/1,
green 0.045/1/0.025, yellow 0.5/0.5/0, orange 0.75/0.3/0, red 0.85/0/0, dark red 0.51/0/0.49,
purple 0.25/0/0.75, white 0.35/0.35/0.4, orange-blinking 0.7/0.3/0.09. Other standards in the
image: US EPA PM2.5 12/35/55/150/250 and PM10 54/154/254/354/424, and 14/29/54/109 (PM2.5),
24/49/89/179 (PM10).

**Particle calibration** (read from stock's PM task, 0.2.20 does the same). Atmospheric
PM2.5 and PM10 from the PMSA003I, once a second, no averaging; PM1 is never used:
if either is 0 both are 0; if PM2.5 > 592 both are 999; if PM2.5 > 61 both go through
`y = 1 / (0.874 / x − 0.000475)` (truncated), else both stay raw; then each is capped at 999.
This reproduces every point measured in the simulator (62→73, 100→120, 200→256, 500→785).
Cloud zoom/offset calibration exists (default 0). CO₂: 0 or ≥30000 → 399, ≤399 → 400 + a
random 2–3, above 9999 → 9999; ours floors at 400 and caps at 9999.

**PSRAM:** the unit's chip reads ID 0x15535d0d (EID 0x53: 64 Mbit), so it is **8 MB**; the ESP32
maps 4 MB into its address space (the heap: ~4.1 MB free). The upper 4 MB is reachable only
through the himem bank-switching API (CONFIG_SPIRAM_BANKSWITCH_ENABLE, 32 KB windows), not
through malloc. Neither stock nor we use it. /api/tasks heap.psram_phys shows the size.

**Flash use of the `test` partition (0x3D0000–0x3F2FFF) by stock 4.8.5:** 0x3D0000/0x3D1000
config store (two copies), 0x3D2000 factory record, 0x3D3000 history index, 0x3D4000–0x3DCFFF
history data, 0x3DD000 scratch, 0x3E9000 scene JSON. Never touched: 0x3DE000–0x3E8FFF and
0x3EA000–0x3F2FFF, where our hourly history ring lives (20 sectors, 1280 hours).

**Temperature, humidity and battery %** (full detail: [stock-compensation.md](stock-compensation.md)).
Stock estimates the room as the raw SHT4x reading plus five heat curves of time, run once a
second: preheating (on-time, → −6.0 °C), charging (→ −9.2 °C peak, −6.1 °C after 2000 s),
"charging done" (fading from −6.0 °C), discharging (→ +0.65 °C) and the display (−1.0 °C, slewing
over 2000 s after it switches on or off). The charging term is weighted by (300 − battery % when
charging began)/300; jumps over 3 °C move 0.3 °C/s; clamped 0..50 °C (40 on USB). At switch-off
and restart it saves on-time, display level, the raw temperature and a charging weight (its
`test`-partition config store, ids 22/23/24/26); at start it resumes if the board is still as warm,
or picks the matching point of the preheat curve. Humidity is rescaled from the sensor's
temperature to the estimate without the charging term (Magnus numerator 17.62·243.12, but 220.12
in the denominators), ×0.9 above 55 %RH raw, capped 99.9. Steady state on USB, display on:
raw − 7.0 °C. Battery %: 2 × the 5-sample ADC average (eFuse calibration only, nothing stored per
unit), a 101-entry 4200…2900 mV table, latched to only fall on battery / only rise on USB, the
shown value following 1 %/30 s for 20 min after a plug change. Charged above 4050 mV or when the
charger says so; charging again at 3949 mV or below. Our firmware does all of this since 0.2.19
(state in NVS `tcomp`, seeded once from stock's store; also saved every 10 min).

## OLED (160 x 128)

`lcd_id` 1 (seen on hardware by N and E): 4-bit grey, 8 MHz. Init stream, then
`00 10` and 128 columns of 80 bytes; column c is screen row c, two pixels per byte, low nibble first.
Other `lcd_id`: 1-bit, 2 MHz, per page `B0 <page> 00 11` + 128 bytes (from the stock image).
**Our unit is `lcd_id` 0** (its factory record, from the 2026-12-18 backup): the 1-bit panel.
Checked against stock with the emulator's panel trace (`CGDN1_OLED_TRACE=/cache/FILE`, one line
per command byte, one per data run with an FNV-1a hash): from the backup, stock 4.8.5 and our
0.2.2 send the identical init stream (`AE 20 81 D0 A0 A6 A9 02 AD 80 C0 D5 F0 D9 13 DB 2B DC 35
30`), the same contrast and the same `B0 <page> 00 11` + 128-byte page writes; the CO₂ page is
pixel-identical apart from the Wi-Fi icon (stock had no network in the sim) and the battery fill
(known open item). Only difference: stock sends `AF` before its first frame, we after a blank one.

**Stock bootloader on our unit** differs from the catskull reference build: same source
(`ESP32_MIoT_Sparrow/debug/esp-idf`, same strings), built on another machine (paths
`/mnt/e/OneDrive/Workspace/…` vs `/home/share/projects/…`) with different inlining in the
low-level flash-command / SFDP / XMC start-up functions. The boot-selection, otadata, partition
table and image-check functions are identical apart from moved literal-pool offsets (same loaded
values). It boots our 0.2.2 in the simulator.
CS must stay low: toggling it per byte drops command arguments (N). Upright orientation: N's
`flip = 0`, chosen by eye — *unverified on our unit*.

## Touch strip

ATtiny814 at 0x0C on I2C1, plain 2-byte read: position (about 0x09 to 0xE1), flags (bit 7 finger
down; low nibble 0x08 / 0x04 direction). Stock: a swipe travels > 37 units, a tap < 25 (C).
Position increases toward the **left** end (E, from the stock gesture code and device logs);
the direction nibble is 0x08 moving left, 0x04 moving right. Stock: finger toward the left =
next page; a still touch at either end held 7.2 s (40 x 180 ms, Global_Task) triggers the
network reset ("触发重置网络操作"); a touch starting in the middle zone (60..185) is a drag.

Stock page changes (measured in the simulator, 2026-12-22, `drag.cjs`-style recordings of
the body's horizontal offset per frame):
- **Carousel.** The pages sit on one strip, 160 px apart; only the body (digits rows 39..93,
  label 110..124) moves, the header (Wi-Fi, charge, battery) never does. A moving finger drags
  the strip at ≈ ⅔ px per touch unit (finger toward the left end = strip to the left = next
  page coming in from the right), and **it stops when the finger stops** (held at −32 px for
  1.2 s with the finger still). Both pages show while the strip is between them. The page dots
  (rows 12..15) follow the page nearest the centre: they switch at about −82 px, finger still down.
- **Release.** Stock logs `touch: release SPOS RPOS TT release_speed` (speed ≈ position change
  per 100 ms / 10). A flick (`release_speed` 8 / −8; 3 was not enough) goes on to the neighbour
  ("slideing dir ± … speed", "more slideing"). Otherwise "not more slideing! target,current":
  the strip settles on the nearest page — dragged past half a page it completes (−93 px
  expected → next page), else it springs back (−60, −40, −20, 0 at ~33 ms frames). The settle
  takes ~100..200 ms, decelerating.
- **Taps.** A still touch at the **left end** (> 185) is the next page, at the **right end**
  (< 60) the previous page, both wrapping; the middle does nothing. On **release**, also after
  a long hold (short of the 7.2 s reset). The strip then moves a whole page (−55 → +43 → +13 → 0
  as frames of it).
Our firmware does the same since 0.2.8 (`touch.c` drag/release/speed, `ui.c` strip), except that
since 0.3.9 a tap on the right end is the next page (the one on the right) and the left end the
previous one.

## Stock over-the-air update (how the first install gets in without opening the case)

Stock 4.8.x takes a type `"23"` message on its private MQTT down topic: downloads the URL, writes
the inactive slot, checks only a CRC-32 trailer, reboots into it (E). Images must have ≤ 8 segments,
URL ≤ 127 characters (E). A stock slot dump is exactly image + trailer (verified on C's dump).
