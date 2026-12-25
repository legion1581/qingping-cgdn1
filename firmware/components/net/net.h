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
  uint8_t ap_clients;   // phones joined to the setup access point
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

typedef struct {
  char ssid[33];
  int8_t rssi;
  bool secure;
} net_ap_t;

// Scans (blocking, a few seconds): up to max networks, one entry per name, strongest first.
// -1 if the radio cannot scan now.
int net_scan(net_ap_t *out, int max);

// Joining another network from the screen. The saved network stays saved until the new one
// connects (then it replaces it); if it fails (3 refusals or 25 s) the saved one comes back.
typedef enum { NET_TRY_IDLE, NET_TRY_BUSY, NET_TRY_WPS, NET_TRY_OK, NET_TRY_FAIL } net_try_t;
// Reasons for a WPS failure (net_try_state); otherwise the driver's disconnect reason.
#define NET_WPS_TIMEOUT 1001
#define NET_WPS_OVERLAP 1002
#define NET_WPS_FAILED 1003
void net_try(const char *ssid, const char *pass);
// WPS push button: waits up to 2 min for the router's button, then tries what it hands over.
esp_err_t net_wps_start(void);
void net_try_cancel(void);
// After OK or FAIL has been shown: back to idle.
void net_try_done(void);
net_try_t net_try_state(uint16_t *reason);
const char *net_try_ssid(void);

// Scans for networks; writes a JSON array [{"ssid":..,"rssi":..,"secure":..},...] into buf.
esp_err_t net_scan_json(char *buf, size_t len);
