// Persistent settings, in the stock `nvs` partition under our own namespace ("cgdn1").
//
// The partition table has to stay the stock one (see partitions.csv), so there is no partition
// of our own. NVS namespaces keep our keys apart from whatever stock left there; the full-flash
// backup taken before conversion preserves the original contents. `factory_nvs` (the unit's
// HomeKit setup info) is only ever read.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
  char name[32];        // shown in HomeKit, the web page, the mDNS host name
  char ssid[33];        // empty: no network, start the setup access point
  char pass[65];
  char host[33];        // mDNS / DHCP host name ("<host>.local"); empty = airmonitor-<suffix>
  char admin_pass[33];  // web page password for changes (HTTP basic auth); empty = none
  float temp_offset;    // degrees C added to the compensated temperature (stock's model)
  float rh_offset;      // percentage points added to the compensated humidity
  int16_t co2_offset;   // ppm added to the SCD40 reading
  bool pm25_cal;        // apply the particle calibration curve to PM2.5 and PM10
  bool temp_f;          // show Fahrenheit
  bool led_on;          // status light (stock: level colour of the page shown)
  uint8_t led_level;    // 1..100 % of the stock duty
  uint8_t contrast;     // OLED contrast 1..255 (stock uses 0xD0)
  uint8_t digit_font;   // number font on the screen: 0 stock outlines, 1..4 solid (digit_fonts.h)
  bool co2_asc;         // SCD40 automatic self-calibration
  bool saver_on;            // screensaver on/off
  uint16_t screensaver_s;   // idle this long -> screensaver (stock 120), 0 = never
  uint8_t saver_style;      // 0 Bounce (stock) .. SAVER_STYLES-1 (components/saver)
  uint16_t display_off_s;   // on battery: display off after this long idle (stock 600), 0 = never
  bool homekit;         // HomeKit accessory server on
  bool hk_mfi;          // pair with the board's Apple authentication chip (certified, as stock)
  // Battery (all of these apply only without USB power; on USB everything runs at full rate)
  bool battery_saver;       // Wi-Fi deep modem sleep (as stock), CO2 every 30 s, PM sampled
  bool cpu_saver;           // experimental: CPU 80 MHz when idle + automatic light sleep while
                            // the status light is off (not verifiable in the simulator)
  uint16_t pm_interval_s;   // with the saver: PM sensor sampled every this long (fan 30 s), 0 = always on
  uint16_t power_off_s;     // switch off after this long idle (stock 1800), 0 = never
  // MQTT (components/mq): readings for Home Assistant and others
  bool mqtt_on;
  char mqtt_uri[96];        // mqtt://host[:port] or mqtts://...
  char mqtt_user[33];
  char mqtt_pass[65];
  char mqtt_topic[65];      // base topic; empty = qingping/<host name>
  bool mqtt_ha;             // publish Home Assistant discovery
  uint16_t mqtt_interval_s; // state every this long (and on connect)
  // Weather page (components/weather, Open-Meteo)
  bool weather_on;          // an extra page with the outside weather
  float wx_lat, wx_lon;     // location, degrees
  char wx_place[48];        // its name as shown; empty = no location set
  char tz[48];              // POSIX TZ string (from the browser's time zone); empty = UTC
  char tz_name[40];         // its IANA name as the browser gave it ("Europe/Berlin"), for display
  // Night mode: from night_from to night_to (minutes after local midnight; may wrap)
  bool night_on;
  uint16_t night_from, night_to;
  uint8_t night_mode;       // 0 dim the screen, 1 screen off (a touch shows it for 30 s)
  bool night_led_off;       // status light off at night
  uint8_t pm_std;           // PM level thresholds: 0 China (stock default), 1 US EPA, 2 European
  bool co2_alert_on;        // flash the light red above co2_alert_ppm
  uint16_t co2_alert_ppm;   // also HomeKit "CO2 detected" and MQTT co2_alert (off 100 ppm below)
  bool clock_page;          // an extra page with the time and date
  uint8_t theme;            // 0 Carousel (a page per reading, fonts and screensavers), 1 Tiles
  bool sb_hide;             // hide the status bar after sb_hide_s without a touch (both themes)
  uint16_t sb_hide_s;
  uint8_t oled_mhz;         // panel SPI clock, MHz (0 = default; not on the page, for testing)
  bool clock_24h;
  bool rotate_on;           // turn the pages by themselves
  uint16_t rotate_s;        // every this long; paused for a minute after a touch
  bool bt_proxy;            // Home Assistant Bluetooth proxy (ESPHome API, port 6053); restart
  bool bt_active;           // active scanning (asks devices for their scan response)
  bool bt_battery;          // keep scanning on battery (off: only on USB power)
  bool upd_auto;            // check for a new release once a day (installing is always a tap)
} settings_t;

// Loads (defaults for anything missing). Call once, before anything reads settings().
esp_err_t settings_init(void);

// The live settings. Change fields, then settings_save().
settings_t *settings(void);
esp_err_t settings_save(void);

// Applies settings()->tz to the C library (localtime). Called at start and when it changes.
void settings_apply_tz(void);

// Device suffix from the Wi-Fi MAC, e.g. "3F2A" (for default names, AP SSID, host name).
const char *settings_suffix(void);

// Generic small values in our namespace (HomeKit fallback setup code etc.).
esp_err_t settings_get_str(const char *key, char *out, size_t len);
esp_err_t settings_set_str(const char *key, const char *val);
