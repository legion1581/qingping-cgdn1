# What the firmware does

## Screen and touch strip

- Pages: PM2.5, PM10, CO₂, temperature, humidity; optional weather (Open-Meteo) and clock pages.
- Drag along the strip and the page follows your finger; tap an end to turn the page.
- Long press in the middle (or a tap on the Settings page): the settings menu, with About,
  Network, HomeKit and Games (Robo Run, Bounce Ball, Highway, Sky Hop, Star Guard).
- Network → Join network: the networks around, strongest first. A secure one opens a keyboard
  on the strip: slide to a character (shown large), lift to type it; the cells at the ends switch
  the character set, delete, and join. Also "Set up with phone" (a QR code joins the setup access
  point `AirMonitor-XXXX`, a second opens its page at http://192.168.4.1) and the router's WPS
  button. The saved network stays until the new one connects; a failed join brings it back.
- HomeKit → Show QR code (while not paired): the setup QR code and code for the Home app.
- Status light in the level colour of the page shown; purple on the Settings page and in the
  menu; CO₂ alert flashes it red; it cycles through the rainbow while an update installs.
- Number fonts: Classic (outlined), Bold, Mono, Segment, Dots.
- Screensavers: Bounce, Cycle, Stars, Still, Clock.
- Pages can turn by themselves; night mode dims or switches off the screen and the light.
- On battery the screen goes off after 10 minutes idle; hold the button 2 s to power off.

## Sensors

- Temperature compensated for the case's self-heating (the same model as stock).
- PM2.5 calibration curve, CO₂ self-calibration and forced calibration to 420 ppm, adjustable
  offsets. PM levels by China, US EPA or European thresholds.
- History: hourly mean, min and max of every reading, 31 days, kept on flash.

## HomeKit

- Temperature, humidity, CO₂ (level, peak, alert), air quality (PM2.5 / PM10), battery.
- Pairs with the code printed on the device (the web page shows the QR code, and so does the
  screen while not paired: Settings → HomeKit → Show QR code).
- Certified pairing through the board's Apple authentication chip, so no "Uncertified
  Accessory" prompt. `tools/hap_pair_check.py HOST --code CODE` checks it without pairing.

## Home Assistant

- MQTT with discovery (Settings → MQTT).
- Bluetooth proxy (ESPHome API on port 6053, found by Home Assistant by itself): forwards nearby
  Bluetooth advertisements, and connects to up to 3 devices for integrations that need a
  connection. Scans on USB power (optionally on battery too).

## Web page

`http://airmonitor-xxxx.local/`, three tabs:

- **Overview**: readings with their levels (tap ⓘ for what they mean, tap a reading for its
  history), outside weather, Wi-Fi, HomeKit QR code.
- **Settings**: Wi-Fi, name, display, screensaver, sensors, battery, HomeKit, MQTT, Bluetooth
  proxy, night mode, time zone, settings backup / restore, admin password.
- **Status**: device, memory, FreeRTOS tasks, software update, install from file, restart.

The JSON API is in `firmware/components/web/web.h`. With an admin password set, changes need
HTTP basic auth (user `admin`).

## Updates

- **From releases:** the device checks this repository's latest release once a day and offers it
  under Status → Software Update; Install downloads it, checks it and restarts into it.
- **From a PC:** `python3 tools/ota_push.py HOST cgdn1-<version>.bin` (or upload the file on the
  Status tab).
- **Compressed:** since 0.3.1 the device downloads the release's `.bin.gz` (about a third
  smaller) and unpacks it while writing the slot; the web upload and `ota_push.py` take it too.
  The slot always holds the plain image, which the bootloader checks as before.
- Two firmware slots: a failed or cut-off update never touches the running version. The device
  only takes this firmware's images.

## Memory

Most task stacks live in PSRAM; calls that must run from internal RAM (flash, Wi-Fi, Bluetooth
controller) are forwarded to two small workers. About 140 KB of internal RAM stays free with the
Bluetooth proxy on.

The screen artwork (fonts, digit styles, icons, logo: 33 KB) is stored deflated in the app slot
(6.6 KB, `tools/pack_assets.py` at build time) and unpacked into PSRAM at start-up.

## Partitions

The stock partition table and bootloader stay. The firmware uses the two app slots, stock's
`nvs` (own namespaces) and unused space in the `test` partition for history. See
[hardware.md](hardware.md) "Flash use".
