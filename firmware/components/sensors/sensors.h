// Sensors on I2C0 (SDA 26, SCL 27): SCD40 CO2 at 0x62, SHT4x temperature/humidity at 0x44,
// PMSA003I particles at 0x12 (on the switched rail, GPIO13). Also the battery.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
  bool co2_ok, th_ok, pm_ok;
  uint16_t co2;              // ppm, with the configured offset
  uint16_t co2_raw;          // as the SCD40 reports it
  bool co2_alert;            // at or above settings co2_alert_ppm (clears 100 ppm below)
  float temp, rh;            // room estimate: stock's self-heating model plus the user correction
  float temp_raw, rh_raw;    // as the SHT4x reads them inside the case
  uint16_t pm1, pm25, pm10;  // ug/m3, atmospheric; pm25 with the stock calibration if enabled
  uint16_t pm25_raw;         // PM2.5 as the PMSA003I reports it
  uint16_t pm10_raw;         // PM10 as the PMSA003I reports it
  int battery_mv;            // 0 until the first reading
  uint8_t battery_pct;
  bool usb, charging;
} sensors_t;

void sensors_start(void);
// The I2C0 bus (i2c_master_bus_handle_t) after sensors_start(), for the other device on it:
// the Apple authentication chip at 0x10 (components/hk). NULL before.
void *sensors_i2c_bus(void);
void sensors_get(sensors_t *out);
// The display's on/off state, a heat source in stock's temperature model (ui).
void sensors_set_display(bool on);
// Saves the temperature model's state for the next start (switch-off; restarts do it themselves).
void sensors_save_state(void);

// SCD40 maintenance, run by the sensor task (they stop and restart the periodic measurement).
// Battery saving (power component): SCD40 low-power periodic measurement (every 30 s instead
// of 5 s) and the PM sensor fan only for 30 s every settings.pm_interval_s.
void sensors_set_low_power(bool on);

void sensors_set_asc(bool on);                    // automatic self-calibration (persisted in the SCD40)
esp_err_t sensors_force_calibration(uint16_t ppm);  // forced recalibration to `ppm` (e.g. 420 outdoors)
