// Apple Authentication Coprocessor on I2C0 (see mfi.c): certified HomeKit pairing.
#pragma once

#include <stdbool.h>

typedef enum {
  MFI_OFF,    // switched off in the settings: pairing as an uncertified accessory
  MFI_NONE,   // no working coprocessor found (e.g. the simulator)
  MFI_READY,  // found; pair setup is authenticated with it (no "Uncertified Accessory")
} mfi_state_t;

// Call after sensors_start() (shares its I2C0 bus) and before hap_start() (sets the mDNS
// pairing feature flag).
mfi_state_t mfi_init(bool enable);
mfi_state_t mfi_state(void);
// Diagnostics for the web page: what the start-up probe read, and how the last signature went.
const char *mfi_chip_info(void);
const char *mfi_last_result(void);
