// Home Assistant Bluetooth proxy: the unit's BLE radio scans, and the advertisements go to
// Home Assistant over the ESPHome native API (plaintext, TCP 6053, mDNS _esphomelib._tcp),
// so HA's Bluetooth integrations (BTHome, Xiaomi, Govee, ...) can use it like an ESPHome
// proxy. Passive and active scanning, and up to 3 GATT connections that Home Assistant
// drives (active connections with remote caching).
//
// settings()->bt_proxy decides at start: off, the Bluetooth controller's memory goes back to
// the heap (so changing it restarts the unit). On battery it pauses unless bt_battery.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
  bool on;            // enabled in the settings (the stack is running)
  bool scanning;      // the radio is scanning now
  bool active;        // active scanning
  bool paused;        // on battery, waiting for USB
  uint8_t clients;    // API connections (Home Assistant)
  uint8_t subscribed; // ... of which receive advertisements
  uint32_t adverts;   // advertisements received since start
  uint32_t sent;      // ... passed to Home Assistant
  uint32_t dropped;   // ... lost because the queue was full
  uint8_t connections;  // Bluetooth devices connected (or being connected) for Home Assistant
} btproxy_status_t;

// Call after net_mdns_setup() (adds the _esphomelib service). Releases the Bluetooth memory
// when the proxy is off.
void btproxy_start(void);
// Re-reads bt_active / bt_battery.
void btproxy_apply(void);
void btproxy_status(btproxy_status_t *out);
