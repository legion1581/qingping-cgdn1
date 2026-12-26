# CGDN1 open firmware

Open firmware for the **Qingping Air Monitor Lite (CGDN1)**: HomeKit and Home Assistant without a
cloud account, a month of history on the device, and a web page for everything.

![Air Monitor Lite (CGDN1) open firmware](assets/hero.png)

## Highlights

- **HomeKit** with certified pairing (no "Uncertified Accessory"): temperature, humidity, CO₂,
  air quality, battery.
- **Home Assistant**: MQTT discovery, and a **Bluetooth proxy** that forwards nearby sensors and
  connects to up to 3 Bluetooth devices.
- **Screen**: pages you drag or tap through: all five readings as tiles (tap the middle to turn them), a page per reading
  (five number fonts), weather and clock pages, and Settings, a menu worked with the touch strip
  (switches, choices, network, HomeKit, battery, about) and five games: Robo Run, Bounce Ball, Highway, Sky Hop and Star Guard.
  Each reading's page shows a trend arrow when it is rising or falling; a long press in the
  middle shows its last 24 hours or 7 days as a graph.
  Join a Wi-Fi network from the screen (a keyboard on the touch strip, a QR code for your phone,
  or WPS) and show the HomeKit QR code there. Five screensavers, night mode; the
  status bar hides after 30 s so the readings fill the screen.
- **Web page** at `http://airmonitor-xxxx.local/`: readings, 30-day history, settings, status.
- **Updates from GitHub releases**, installed when you tap Install.

<table><tr>
<td width="57%"><img src="assets/demo.gif" alt="On the device: start-up logo, turning tiles, a page per reading, settings, typing a Wi-Fi password, five games and an update"></td>
<td width="43%"><img src="assets/web-tour.gif" alt="The web page: live readings, history graphs, settings, status and dark mode"></td>
</tr><tr>
<td align="center"><b>On the device</b></td><td align="center"><b>The web page</b></td>
</tr></table>

## Install

- **Already running this firmware:** Status → Software Update.
- **On stock firmware:** no-open install through stock's own network update: [docs/install.md](docs/install.md).
- **Files:** [releases](https://github.com/legion1581/qingping-cgdn1/releases) (`.bin` for the
  web page / `ota_push.py`; `.bin.gz`, a third smaller, for units on 0.3.1 or later;
  `.ota.bin` for the first install from stock).

## Build

```sh
tools/dev.sh fw            # build in Docker (ESP-IDF 5.5.7)
RELEASE=1 tools/dev.sh fw  # build for a real unit
python3 tools/ota_push.py airmonitor-xxxx.local ~/.cache/qingping_cgdn1/cgdn1-release.bin
```

ESP-IDF must be **exactly 5.5.7**: this ESP32 reports a package ID no upstream IDF knows, and the
project carries the PSRAM fix for it ([docs/hardware.md](docs/hardware.md), "Package ID 3").

## Emulator

The same firmware image runs in QEMU with the whole board modelled (screen, touch strip,
sensors, LED, button, Wi-Fi, Bluetooth), and the stock firmware runs there too:

```sh
tools/dev.sh qemu && tools/dev.sh image && tools/dev.sh sim   # then open http://127.0.0.1:8080
tools/dev.sh stock path/to/stock-dump.bin                     # stock firmware in the emulator
```

More: [docs/emulator.md](docs/emulator.md).

## Docs

- [docs/install.md](docs/install.md): backup, trial run and first install from stock
- [docs/firmware.md](docs/firmware.md): what the firmware does, in detail
- [docs/emulator.md](docs/emulator.md): the emulator, Bluetooth, stock in the emulator
- [docs/hardware.md](docs/hardware.md): the board, stock's behaviour, flash layout

## Licence

MIT ([LICENSE](LICENSE)); third-party parts in [NOTICE.md](NOTICE.md). Not affiliated with
Qingping or Apple.
