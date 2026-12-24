# CGDN1 open firmware

Open firmware for the **Qingping Air Monitor Lite (CGDN1)**, the ESP32 air monitor with a PM2.5,
PM10, CO₂, temperature and humidity sensor. It replaces the stock firmware with one that talks
to HomeKit and Home Assistant directly, keeps a month of history on the device, and has a web
page for everything. No cloud account, no app.

![The firmware's screen and web page](assets/hero.png)

![Pages, carousel and screensavers](assets/demo.gif)

## Features

- **The screen you know**: PM2.5, PM10, CO₂, temperature and humidity pages with the same
  layout, level colours and status light; drag along the touch strip and the pages follow your
  finger like a carousel, or tap an end to turn the page. Optional weather and clock pages, pages
  that turn by themselves, and night mode (dims or switches off the screen and the light).
- **Number fonts and screensavers**: five number styles; screensavers that drift the reading,
  cycle the pages, show all five readings, a starfield, a clock, or one reading filling the screen.
- **HomeKit**, with certified pairing through the board's own Apple authentication chip (no
  "Uncertified Accessory" prompt): temperature, humidity, CO₂ (level, peak, alert), air quality
  (PM2.5 / PM10) and battery. Pairs with the code printed on the device; the web page shows its
  QR code.
- **Home Assistant**: MQTT with discovery, and a **Bluetooth proxy** (ESPHome API, found by Home
  Assistant by itself) that forwards nearby Bluetooth sensors and lets Home Assistant connect to
  up to three Bluetooth devices through the monitor.
- **Web page** (`http://airmonitor-xxxx.local/`): live readings, history charts (hourly for a day,
  daily low–high for a month, CSV export), what each level means, Wi-Fi setup, all settings,
  settings backup, device and memory status, and the FreeRTOS task list.
- **Updates from GitHub releases**: the device checks once a day and offers new versions on the
  Status tab; it installs only when you tap Install. Two firmware slots, so a failed download
  never touches the running version.
- **Temperature and battery done properly**: the same self-heating compensation and battery
  curve as stock, CO₂ self-calibration, PM2.5 calibration curve, adjustable corrections.

## Installing

A unit on stock firmware has no way in over USB (the USB-C port is power only), so the first
install uses stock's own network update: see [Backing up the device without
opening it](#backing-up-the-device-without-opening-it) and [Trial run before
installing](#trial-run-before-installing-real-unit) — back the unit up first, then push
`cgdn1-<version>.ota.bin` from a release the same way. With the case open, `esptool` over UART0
works too (keep the stock bootloader and partition table: flash the app to a slot).

After that, updates come from this repository's releases: Status → Software Update → Install,
or from a PC:

```sh
python3 tools/ota_push.py airmonitor-xxxx.local cgdn1-<version>.bin
```

**Before building your own: ESP-IDF must be exactly 5.5.7** (see below, "Package ID 3").

## Development

The firmware is developed against an emulator that runs the **same firmware image** you would
flash, with the board around it modelled: screen, touch strip, sensors, LED, button, power latch.

```
firmware/  (ESP-IDF 5.5)  ──build──>  flash.bin (bootloader + stock partition table + app)
                                          │ boots unmodified in
Espressif QEMU (esp32) + sim/qemu/overlay: CGDN1 board models
   OLED on SPI2 (+DC/RST)     ATtiny touch strip @ I2C1 0x0C (+INT GPIO32)
   SCD40 / SHT4x / PMSA003I   back button, USB, charge, power latch, rails
   RGB LED via LEDC           full GPIO block with interrupts
                                          │ JSON lines (TCP 7801) + UART0 (TCP 7802)
sim/bridge (Node)  ──WebSocket──>  sim/web: screen, touch strip, button, LED,
                                   room sliders, pin levels, serial console
```

### Quick start

Needs Docker, Node 18+, rsync. Builds run in Docker on a local mirror of the tree
(`~/.cache/qingping_cgdn1`), so the checkout can live on a network share.

```sh
tools/dev.sh qemu     # first time ~5 min: QEMU with the board models (incremental after)
tools/dev.sh fw       # firmware build (espressif/idf:v5.5.7)
tools/dev.sh image    # 4 MB flash image + factory record + eFuse image
tools/dev.sh sim      # then open http://127.0.0.1:8080
```

In the page: drag along the touch strip (or ← / →), click its ends or middle to tap, hold `L`
to hold the left end (stock: 7 s triggers its network reset); hold the back button (or space)
2 s with USB unplugged to power off, press it to power on again.

**Firmware** (Power card): switch between the custom firmware (`flash.bin`), the sim-patched
stock 4.8.5 (`stock-flash.bin`, after `tools/dev.sh stock DUMP`) and any 4 MB image in
`~/.cache/qingping_cgdn1/images/`. Each image keeps its flash between boots like a real unit;
**Restore flash** puts it back as built. The serial console tags every line with its source
(UART0: our firmware, UART1: stock, simulator) and decodes stock's GBK messages. The room sliders set what the sensors see; the SHT4x/SCD40 self-heat sliders
model the warm case, so the firmware's temperature compensation is exercised too.

`LCD_ID=0 tools/dev.sh image` / `sim` switches to the 1-bit panel variant.

**ESP-IDF must be exactly 5.5.7.** The CGDN1's ESP32 reports package ID 3 in eFuse, which no
upstream ESP-IDF knows: its PSRAM start-up aborts before `app_main`, and a unit running such a
build restarts every ~0.4 s and stays on only while the button is held (0.2.3 did this to a unit;
docs/hardware.md "Package ID 3"). The project carries a patched copy of IDF 5.5.7's `esp_psram`
(`firmware/components/esp_psram`), and the build stops on any other IDF version. The simulator
boots with the unit's eFuse by default (`EFUSE=generic tools/dev.sh sim` for QEMU's own), so it
catches the same failure.

### Bluetooth

```sh
tools/btvirt.sh start     # BlueZ btvirt (sudo for /dev/vhci); the simulator uses it when running
```

The ESP32's Bluetooth controller is replaced by a paravirtual one (`cgdn1_pvhci` device, stock
shim in `tools/pvhci/`) that carries HCI to BlueZ's `btvirt`. `btvirt` also registers one
virtual controller in this computer's kernel, so `bluetoothctl`, bleak and other BlueZ tools
see the simulated unit on a virtual radio; real adapters are not touched (the script only
unblocks and powers its own virtual controller). Espressif vendor HCI commands are answered by
the device. Stock 4.8.5 advertises continuously, alternating a Xiaomi MiBeacon (service
data 0xFE95, product 0x0C3D = cgllc.airm.cgd1st) and a Qingping beacon (0xFDCD, product
0x24), and runs LE scans; the host sees it as "Qingping Air Monitor Lite"
(`sudo hcitool -i hciN lescan`, hciN = the virtual controller from `tools/btvirt.sh status`).

A full GATT **connection** works through this path too: `tools/sim_ble_provision.py` connects
to stock's Qingping provisioning service over the virtual controller, discovers its
characteristics and writes the Private-Access provisioning (Wi-Fi + MQTT broker), the way the
Qingping app / `bitrate16/qingping` does. Stock joins the simulator's Wi-Fi and **persists the
broker config to its `test` partition store**, so it survives the post-binding reboot and APP_MQTT
dials the broker on its own afterwards. The full type-23 path is proven on **unmodified stock with
no patches**: APP_MQTT subscribes, takes type-23 from `tools/sim_mqtt_ota.py`, downloads
`reader.ota.bin`, reaches 100%, reboots into the reader, and produces a CRC-verified 4 MB dump
(an instance left dialing the broker flipped its own otadata to the reader slot with no gdb
attached). On a fresh boot the OTA write buffer is in internal RAM and `arch_flash_write` accepts
it; the `data from DROM` warning only appears under internal-heap fragmentation after long sim
uptime, where it is a transient retry rather than a failure. `tools/sim_ota_writefix.gdb` remains
only as a fragmentation fallback — it is not needed on a real device (see HANDOVER.md and
`docs/hardware.md` "BLE provisioning"). The reader-side path is also rehearsed independently by
`tools/dev.sh dumptest` (above).

### Running the stock firmware

```sh
tools/dev.sh stock path/to/4MB-dump.bin
```

Boots a full stock flash dump (a copy) on the same simulated board. With the redacted
4.8.5 dump from catskull/qingping-co2-research it shows the qingping logo, then its own
PM2.5 page with the value from the PM sensor model and the USB/battery icons, reads CO2
every 5 s, brings Wi-Fi up and waits for provisioning: the Mi Home access point
`cgllc-airm-cgd1st_mibt0000`, then HomeKit setup (WAC2, access point
`Qingping Air Monitor Lite-00000`), plus the BLE beacons above; it logs on UART1.

Holding the left end of the touch strip ~7 s triggers stock's network reset ("触发重置网络操作"):
three-square progress animation, "Resetting all HomeKit Data", reboot, then the large Wi-Fi
pairing icon (binding state, one boot only). That stock
firmware, never written for QEMU or for these models, drives the panel, sensors, ADC and
pins the way the hardware notes describe is the check that the board models are right.

The copy is patched for the simulator by `tools/stock_sim_patch.py` (SIMULATOR ONLY, never
flash it): its Bluetooth controller entry points are replaced by the paravirtual controller
(`--bt pvhci`, default; Bluetooth through btvirt) or its Bluetooth bring-up is made to fail at
once (`--bt off`, a path stock already handles). Without either, the bring-up blocks for good
in `esp_bt_controller_init` (no QEMU emulates the radio) and stock reboots in a loop. Only the
known 4.8.5 build is patched (checked by ELF hash and the original bytes). `STOCK_PATCH=0`
runs the dump unmodified.

Redacted dumps have `factory_nvs`, `nvs_keys` and `minvs` erased (the per-unit miio and
HomeKit secrets). Stock's HomeKit init then dereferences NULL ("Setup ID absent") and reboots
every few seconds, so `dev.sh stock` writes placeholder HomeKit setup info into a blank
`factory_nvs` (`tools/hap_factory_nvs.py`: setup ID ES32, SRP verifier for 111-22-333, the
values the firmware's own setup payload X-HM://002LETYN1ES32 encodes). miio runs without a
DID (unprovisioned), as on a factory-fresh unit with no cloud identity.

## The firmware in detail

**Screen and light as stock.** The five pages in stock order (PM2.5, PM10, CO₂, temperature,
humidity) in stock's layout, with artwork redrawn for this project (`tools/gen_ui_assets.py`: the outlined
digits, labels and status icons are generated, not copied). It starts with its own logo
(`tools/gen_boot_logo.py`) and shows stock's three-square waiting animation until the first
reading arrives. The status light shows the stock level
colour of the page shown, with stock's thresholds and duty values; PM2.5 is shown through stock's
calibration curve; after 120 s idle the stock screensaver drifts the reading around without the
header (switchable, plus four more styles: Cycle, a full-screen Overview, Stars, Still); an
optional page shows the outside weather (Open-Meteo, location set on the web page), another the
clock; pages can turn by themselves; night mode dims the screen or switches it off and the light
off; the CO₂ alert flashes the light red (also HomeKit / MQTT); PM levels follow China, US EPA or
European thresholds; history exports as CSV and settings back up to a file; the unit can be a Home Assistant
Bluetooth proxy (ESPHome API, found by HA by itself; scans on USB power; up to 3 GATT connections
for HA, with remote caching as ESPHome's v3 connections); on battery the screen goes off after 600 s idle. All of it measured from stock 4.8.5
(`docs/hardware.md` "Stock screen, status light and calibration").

**Additions.** A long press in the middle of the strip shows the device's address and HomeKit
code; holding either end 7 s (stock's network-reset gesture) starts Wi-Fi setup mode (access
point `AirMonitor-XXXX`, page at http://192.168.4.1, captive DNS). Setup mode also starts by
itself when no network is configured, or alongside the station after 3 min without a connection.

**Web page** (port 80, `http://airmonitor-xxxx.local/`), tabs Overview / Settings / Status
under a status bar (Wi-Fi, HomeKit, readings, battery, uptime); HomeKit QR code (on a unit with
factory setup info, from stock's stored copy of the code, checked against it); live readings and levels, battery,
**history** (tap a reading: 24 hourly averages or 30 daily low–high bars in the level colour,
average / lowest / highest; hourly mean, min and max of every reading kept 31 days on flash,
`components/hist`), **levels** (ⓘ on a reading: its bands as the status light grades them, the
standard behind them, and for temperature and humidity the ASHRAE-55 comfort chart), Wi-Fi
(scan, join), settings (name, °C/°F, temperature (added after the self-heating model)/humidity/CO₂ corrections, stock PM2.5
curve on/off, CO₂ self-calibration, light on/brightness, screen brightness, number font (stock
outlines or four solid fonts: Bold, Mono, Segment, Dots; previews on the page, applies at once;
`tools/gen_digit_fonts.py` generates them), screensaver on/off, delay and style (animated
previews, `tools/gen_saver_previews.py`; "Show on the device now"), host name (`<host>.local`),
battery screen-off times, HomeKit on/off, admin password), CO₂ forced calibration to 420 ppm,
restart, and **firmware update**: upload a `.bin`, it goes to the other OTA slot, is checked and
booted (`/api/ota`; the JSON API is in `firmware/components/web/web.h`). With an admin password
set, everything that changes the device needs HTTP basic auth (user `admin`).

**Updates from releases** (0.2.33): `components/update` asks the GitHub API for this repository's
latest release (`CONFIG_CGDN1_UPDATE_REPO`) once a day (Settings: "Check automatically") and on
"Check for Update"; the release's `cgdn1-<version>.bin` asset installs on "Download and Install"
(`POST /api/update/check`, `/api/update/install`; state in `/api/state` → `firmware.update`). The
download is checked like an upload (ESP32 image, project `cgdn1`) and verified before the slot is
switched. `tools/release.sh` builds and publishes a release.

**Updates over the network** — no browser needed:

```sh
python3 tools/ota_push.py airmonitor-xxxx.local cgdn1-release.bin [--password PASS]
```

It uploads to `/api/ota`, waits for the restart and exits 0 only if the device came back on the
pushed version from the other slot (`curl -u admin:PASS --data-binary @cgdn1.bin
http://HOST/api/ota` does the same upload). The device takes only our firmware or the reader
(the image's project name; `?force=1` / `--force` overrides), refuses non-images, aborts an upload
that is cut off or stalls for 30 s (the server answers again afterwards) and keeps running the
current firmware in all those cases. `.ota.bin` files (with stock's CRC trailer) install too.

**Tasks** (0.2.1, `/api/tasks`): the FreeRTOS task list like stock's `esp32_task_info_viewer` —
each task's state, core, priority, CPU share since the previous refresh (at least 1 s; both
cores = 100 %) and lowest free stack since it started (red under 512 B), plus internal RAM free,
lowest and largest block, and PSRAM. For checking stack and heap headroom on the real unit.

**HomeKit** (esp-homekit-sdk, pinned in `tools/dev.sh`): Temperature, Humidity, CO₂ (level,
peak, detected above 2000 ppm until below 1000), Air Quality (from PM2.5 with stock's
35/75/115/150 thresholds, PM2.5/PM10 densities), Battery. It uses the unit's own HomeKit setup
info from `factory_nvs` (the code printed for the device pairs; stock's plain-text copy of the code
in `nvs` namespace `cleargrass` is read and checked, so the page shows the QR code straight away); without it a random code is
generated once and shown on the screen and page. Pair setup is authenticated with the board's
Apple authentication coprocessor (I2C0 0x10, `firmware/components/hk/mfi.c`), as stock does, so
the Home app adds it without the "Uncertified Accessory" prompt; the open SDK leaves this out, and
`firmware/patches/esp-homekit-sdk-mfi-weak.patch` (applied by `tools/dev.sh`) lets mfi.c replace
its stub. Settings → HomeKit → "Certified pairing" switches it off; without a working chip (the
simulator) it pairs uncertified. `tools/hap_pair_check.py HOST --code CODE` runs pair setup up to
M4 and verifies the chip's signature and certificate without pairing anything. Home Assistant can use it through its HomeKit Controller
integration. Settings and HomeKit keys live in the stock `nvs` partition under their own
namespaces; the partition table stays stock's.

**Testing it in the simulator.** The bridge forwards the guest's port 80 to
http://127.0.0.1:18080 and HomeKit's 5556 to 127.0.0.1:5556 (`CGDN1_HOSTFWD` overrides).
`tools/sim_hap_test.py --code CODE` pairs with aiohomekit straight over the forwarded port (mDNS
does not cross QEMU user networking), reads every characteristic, checks events and identify,
then removes the pairing. `tools/sim_shot.mjs` drives the page (swipes, holds, environment) and
saves screenshots. Verified end to end: unmodified stock takes `cgdn1.ota.bin` by type-23,
reboots into this firmware under the stock bootloader, which then pairs with the factory setup
code and updates itself over the web page between both slots.

## What is real and what is modelled

Real: the bootloader (ESP-IDF 5.5 for now), the partition table (identical to stock 4.8.5),
the firmware binary, flash contents (`flash.bin` persists across power cycles, like NVS on the
device), the CPU, timers, interrupts, the I2C/SPI controllers, LEDC.

Modelled from the stock firmware's behaviour (sources in `docs/hardware.md`): the OLED
controller's command/data stream for both panel variants, the touch controller's 2-byte
report, SCD40 / SHT4x / PMSA003I command sets with CRCs, the power circuit (latch, USB,
button). ADC1 is modelled for the battery (channel 3, 1:2 divider) and charge sense (channel 7).
LEDC fades and their interrupts are modelled (stock fades its status LED and waits for the
fade to finish; without this its system init never completed).

Two Wi-Fi hardware details the closed IDF 4.0 MAC library depends on are modelled: the MAC's
microsecond timer (TSF, WIFI_BASE+0xC00), which times its hardware handshakes, and the
request/acknowledge bit pair at 0x3FF5C018 (bit 23 set → bit 24 reads back). Without them
the Wi-Fi task spun forever, `esp_wifi_*` calls never returned, and miio's main task held its
lock for good, which froze stock's Bluetooth side and its network reset too.

Wi-Fi is emulated (from lcgamboa/qemu, originally a159x36/qemu): one open access point,
named `CGDN1-Sim` by default (`tools/dev.sh sim --wifi-ssid NAME`), with QEMU user networking
behind it: DHCP gives the firmware 10.0.2.15 and the host computer is 10.0.2.2. The firmware
joins it when built with `CONFIG_CGDN1_WIFI_SSID` (the dev default) and, as a smoke test,
fetches the simulator page from 10.0.2.2:8080 once. No WPA: the emulated networks are open.

Not modelled: the Bluetooth radio (a paravirtual controller carries HCI to BlueZ's btvirt
instead, see "Bluetooth" above), the MFi chip beyond ACKs.

Panel geometry and touch direction follow the hardware notes of two independent projects; the
first hardware test should confirm orientation (`docs/hardware.md`).

## Backing up the device without opening it

The CGDN1's UART is only reachable inside the glued case, and there is no built-in flash
read-out, secret menu or USB data path (USB-C is power only; the only electrical dump —
esptool over UART0 — needs the case open). So the only no-open way to take a full backup is to
run our own code via the stock firmware's own OTA and have it read the flash out over Wi-Fi.

`reader/` is that code: a tiny ESP-IDF app that joins Wi-Fi, reads the whole 4 MB SPI flash
(`esp_flash_read`, raw — bootloader, both app slots, `nvs`, `factory_nvs`, `nvs_keys`, `minvs`
and the factory record) and streams it to `tools/dump_receiver.py` on a PC (TCP 8071). It
latches power early, like the firmware.

**It never leaves the unit stuck.** The receiver answers "OK" only once the CRC matches and the
file is on disk; the reader then points otadata back at the other slot — the stock firmware
that installed it — and restarts. If no dump is confirmed within 15 min (wrong Wi-Fi, PC not
listening) it does the same. That otadata record is its only flash write, made after the dump
has been read. So the unit ends up on stock, as before, with the reader left in the spare slot.

`stock`'s type-23 OTA writes the reader to the **inactive** slot and reboots into it — the
active app, bootloader and all per-device data are untouched. `reader.ota.bin` carries the
4-byte CRC-32 trailer stock checks and passes stock's image validation.

```sh
tools/dev.sh reader        # simulator build: reader.bin (slot image) + reader.ota.bin (pushed)
tools/dev.sh dumptest stock-clean.bin.pristine   # rehearse it in the simulator
```

`dumptest` writes the reader into a stock image's inactive slot (what the OTA would leave),
boots it under the **real stock bootloader** in the simulator, checks the streamed dump is
byte-for-byte the image it started from, and that stock boots again afterwards. The give-up
path was checked the same way with `READER_GIVE_UP_S=60` (no receiver; and a wrong network).
The MQTT transport is rehearsed by `tools/sim_mqtt_ota.py` against unmodified stock.

### Real unit

All from one Linux PC on the unit's network (2.4 GHz); nothing to install but `bleak`.

```sh
# 1. Reader for your network; PC_IP = this PC's LAN address. Settings stay in the cache.
READER_SSID='...' READER_PASS='...' READER_HOST=PC_IP tools/dev.sh reader   # -> reader-real.ota.bin
# 2. Receiver for the dump (TCP 8071), and broker + image server + type-23 push (1883, 8070).
python3 tools/dump_receiver.py --out cgdn1-backup.bin
python3 tools/sim_mqtt_ota.py --image ~/.cache/qingping_cgdn1/reader-real.ota.bin \
    --host 0.0.0.0 --url-host PC_IP --down qingping/cgdn1/down --up qingping/cgdn1/up --push-after 30
# 3. Pairing mode on the unit: hold an end of the touch strip ~7 s (stock's network reset;
#    it drops the unit's Qingping+ binding). Then point it at the PC over BLE:
python3 tools/sim_ble_provision.py --adapter hci0 --wifi-ssid '...' --wifi-password '...' \
    --mqtt-host PC_IP --mqtt-read qingping/cgdn1/down --mqtt-write qingping/cgdn1/up
```

Stock reboots, connects to the broker, gets the type-23 and downloads the reader (a few
minutes; keep it on USB power). The reader dumps, the receiver confirms, and the unit comes
back on stock. Keep `cgdn1-backup.bin` private: it holds the unit's keys and HomeKit setup.

### Trial run before installing (real unit)

A trial build of the firmware runs once and then hands back to stock, so a problem on the real
hardware can't leave the unit stuck (`firmware/main/probe.c`). Its first action points the next
boot back at stock; it starts PSRAM late, streams its whole log to the PC, resets itself through
the RTC watchdog if a step or the UI hangs for 90 s, and restarts into stock after 10 minutes.

```sh
PROBE=real tools/dev.sh fw          # network + PC address from reader-local.defaults -> cgdn1-probe.ota.bin
python3 tools/probe_log.py --log probe.log          # log receiver, TCP 8073
python3 tools/sim_mqtt_ota.py --image ~/.cache/qingping_cgdn1/cgdn1-probe.ota.bin \
    --host 0.0.0.0 --url-host PC_IP --down qingping/cgdn1/down --up qingping/cgdn1/up --push-after 30
```

The unit already points at the PC's broker after the backup, so no new provisioning: restart it
and stock connects. Keep the broker and image server running until stock has come back.

## Layout

| Path | What |
|---|---|
| `firmware/` | ESP-IDF project: `board` (pins, latch, LED, battery ADC, factory record), `oled`, `gfx` (+ generated fonts), `stockui` (page layout and artwork, drawn by `tools/gen_ui_assets.py`; boot logo from `tools/gen_boot_logo.py`), `levels` (stock levels, LED colours, PM2.5 curve), `touch`, `sensors`, `settings`, `net` (station, setup AP, captive DNS, mDNS), `web` (page + API + OTA), `hk` (HomeKit), `ui`; `test/` host tests |
| `reader/` | ESP-IDF flash-reader app: dumps the whole 4 MB over Wi-Fi for a no-open backup |
| `sim/qemu/overlay/` | Files copied over Espressif QEMU `esp-develop-9.2.2-20261109`: `hw/xtensa/cgdn1_board.c` (board models + ADC1), classic-ESP32 GPIO model; SPI fixes: GPSPI command phase, quad-read dummy cycles, GPSPI DMA out + TRANS_DONE IRQ, 64-byte buffer bound; catch-all stub over the peripheral window |
| `sim/bridge/` | Node bridge: starts QEMU in Docker, power logic, WebSocket |
| `sim/web/` | The simulator page |
| `firmware/components/update` | Updates from GitHub releases |
| `tools/` | `release.sh` (build + publish a release), `dev.sh`, flash-image helpers, font generator, `inject_slot.py` / `dump_receiver.py` / `append_crc.py` (backup rehearsal), `sim_shot.mjs` (drive the simulator, screenshots), `gen_ui_assets.py` (page artwork), `gen_boot_logo.py` (boot logo), `sim_hap_test.py` (HomeKit pairing test) |

## Bridge protocol (board channel, one JSON object per line)

QEMU → bridge: `hello {lcd_id}`, `fb {on, contrast, lcd_id, w, h, cmds, bytes, data}` (base64,
160×128, 4 bit/px, low nibble = even x), `gpio {level, out, en}` (hex, 40 pins), `led {r, g, b}`
(0–100 %).

Bridge → QEMU: `touch {down, pos, dir}`, `button {down}`, `usb {on, charging}`,
`env {co2, temp, rh, pm1, pm25, pm10, heat_sht, heat_scd}`, `frame`, `reset`.

## Licences

Firmware and tools: MIT (`LICENSE`). `sim/qemu/overlay/` modifies and extends QEMU:
GPL-2.0-or-later. Third-party pieces are listed in `NOTICE.md`.
Fonts: Inter (SIL OFL 1.1), rendered to bitmaps by `tools/gen_fonts.py`; the Bold and Mono
number fonts are rendered from DejaVu Sans Condensed Bold (Bitstream Vera / DejaVu licence) and
Noto Sans Mono Bold (SIL OFL 1.1) by `tools/gen_digit_fonts.py`.
`firmware/components/esp_psram/`: ESP-IDF v5.5.7's component with one change (its README.md),
Apache-2.0, Espressif Systems.
Wi-Fi emulation (`sim/qemu/overlay/hw/misc/esp32_{wifi,wifi_ap,wlan_packet,ana,fe,phya}.c`
and headers): from [lcgamboa/qemu](https://github.com/lcgamboa/qemu) branch `picsimlab-esp32`,
based on [a159x36/qemu](https://github.com/a159x36/qemu), GPL-2.0-or-later; added here: the
`ssid` property.
