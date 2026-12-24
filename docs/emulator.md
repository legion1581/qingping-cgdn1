# Emulator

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

## Quick start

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

## Bluetooth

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

## Running the stock firmware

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

## Repository layout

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
