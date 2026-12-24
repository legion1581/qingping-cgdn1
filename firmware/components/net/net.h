// Wi-Fi: station on the configured network, and a setup access point for the web page.
//
//   - No network configured: the setup access point "AirMonitor-XXXX" (open) comes up and the
//     config page is at http://192.168.4.1 (captive DNS answers every name with it).
//   - Configured: station mode. If it has not connected for SETUP_FALLBACK_S, the setup access
//     point comes up alongside (station keeps retrying), so a changed router password can be
//     fixed from the page.
//   - net_setup_mode(true): the access point on demand (long hold of the touch strip).
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
  bool sta_up;          // station has an IP
  bool ap_on;           // setup access point is up
  char ip[16];          // station IP, "" if none
  char ssid[33];        // configured network
  char ap_ssid[33];     // setup access point name
  char host[40];        // mDNS host name, without ".local"
  int8_t rssi;          // station signal, 0 if not connected
} net_status_t;

// Netif, event loop and the Wi-Fi driver. Call before hk_start().
void net_init(void);
// mDNS host name and the _http service. Call after hk_start() (HomeKit initialises mDNS).
void net_mdns_setup(void);
// Starts station / access point from settings().
void net_start(void);
// Re-reads the network from settings() and reconnects.
void net_reconnect(void);
void net_setup_mode(bool on);

void net_status(net_status_t *out);
bool net_up(void);
const char *net_ip(void);  // "" until connected

// Scans for networks; writes a JSON array [{"ssid":..,"rssi":..,"secure":..},...] into buf.
esp_err_t net_scan_json(char *buf, size_t len);
