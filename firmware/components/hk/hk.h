// HomeKit accessory (esp-homekit-sdk). Pair setup is authenticated with the board's Apple
// authentication coprocessor (mfi.c), as stock does, so the Home app adds it without the
// "Uncertified Accessory" prompt; without the chip (simulator, or switched off) it pairs as an
// uncertified accessory.
//
// Services: Temperature, Humidity, Carbon Dioxide (level, peak, detected), Air Quality
// (PM2.5 / PM10 densities, quality from the stock PM2.5 thresholds), Battery.
//
// Setup code: the unit's own HomeKit setup info in `factory_nvs` (namespace hap_setup, the
// same one stock uses) when present: pair with the code printed for the device. Otherwise a
// random code and setup ID are generated once, stored in our settings namespace, and shown on
// the screen (info overlay) and the web page. With factory info only a salt and SRP verifier
// are stored, not the code; stock keeps the code itself in plain text (nvs "cleargrass"
// setup_code), so it is read from there at start, checked against them and kept (hk_label),
// and the screen and the web page (QR code) show it.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "mfi.h"

typedef struct {
  bool running;
  int paired;             // paired controllers
  bool factory_setup;     // using the unit's factory setup info
  char code[12];          // "123-45-678"; with factory info only once checked (stock's stored copy)
  char setup_id[5];
  char payload[24];       // X-HM:// setup URI (QR code content), when the code is known
  mfi_state_t auth;       // pair setup authentication with the board's MFi chip
} hk_status_t;

// Call after net_init(), before net_mdns_setup() (HomeKit initialises mDNS).
void hk_start(void (*identify)(void));
void hk_status(hk_status_t *out);
// Forgets all pairings (and the accessory ID); the accessory restarts.
void hk_reset_pairings(void);
