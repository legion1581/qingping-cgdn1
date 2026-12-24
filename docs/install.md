# Installing

## From stock firmware, without opening the case

The USB-C port is power only and the UART is inside the glued case, so the first install goes
through stock's own network update (an MQTT "type-23" push). The same path first takes a full
backup of the flash, then optionally a trial run that hands back to stock by itself.

1. **Back up** the unit (below). Keep the backup private: it holds the unit's keys and HomeKit
   setup.
2. **Trial run** (optional, below): checks the firmware on your hardware and returns to stock.
3. **Install**: push `cgdn1-<version>.ota.bin` from a
   [release](https://github.com/legion1581/qingping-cgdn1/releases) the same way as the trial
   (`tools/sim_mqtt_ota.py --image cgdn1-<version>.ota.bin ...`). Restart stock right before the
   push: a stock that has been up for a long time can stall its download at 99 %.

## With the case open

`esptool` over UART0 (GPIO1/GPIO3 + GPIO0 for download mode). Keep the stock bootloader and
partition table: write the app image to a slot and point otadata at it.

## Updates

Once the firmware runs, Status → Software Update installs new releases (the device checks once a
day). Or from a PC: `python3 tools/ota_push.py airmonitor-xxxx.local cgdn1-<version>.bin`.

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

## Trial run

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
