// Air-quality levels, LED colours and the PM2.5 calibration, as the stock 4.8.5 firmware does
// them. Pure C (no ESP-IDF), shared by the screen/LED, HomeKit and the web page.
//
// From the stock image (docs/hardware.md "Status LED"): calculate_rgb_led_status at 0x400e6390
// picks the level; 0x400e7f90 maps it to R/G/B duty fractions; the thresholds are the stock
// defaults (China PM standard, index 0), confirmed live from its parameter struct.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { METRIC_PM25, METRIC_PM10, METRIC_CO2, METRIC_TEMP, METRIC_RH, METRIC_COUNT } metric_t;

typedef enum {
  LED_OFF,
  LED_BLUE,
  LED_GREEN,
  LED_YELLOW,
  LED_ORANGE,
  LED_RED,
  LED_DARK_RED,
  LED_PURPLE,
  LED_WHITE,
  LED_ORANGE_BLINK,  // stock: no valid reading yet
  LED_CYAN,          // starting up, and "Goodbye"
} led_colour_t;

typedef struct {
  float r, g, b;  // duty fraction 0..1, as stock drives GPIO25 / 21 / 19
} rgbf_t;

// Stock LED colour for a reading of `m` (value in display units: ug/m3, ppm, C, %).
led_colour_t level_colour(metric_t m, float value);
rgbf_t level_rgb(led_colour_t c);
const char *level_colour_name(led_colour_t c);

// Short level word for the web page ("Excellent", "Good", ...); NULL for temperature/humidity.
const char *level_word(metric_t m, float value);

// The level bands of `m` for the page's information sheets, best first: the values each covers
// as the screen shows them (inclusive; NAN = open end), its word and colour. Returns the count.
typedef struct {
  float from, to;
  const char *word;
  led_colour_t colour;
} level_band_t;
int level_bands(metric_t m, level_band_t *out, int max);

// PM thresholds: 0 China (stock default), 1 US EPA, 2 European (CAQI-like). Default 0.
void levels_set_pm_standard(int std);
int levels_pm_standard(void);

// HomeKit Air Quality (1 excellent .. 5 poor) from PM2.5, by the chosen standard.
uint8_t level_hap_air_quality(float pm25);

// Stock PM2.5 display calibration: raw sensor value -> what stock shows (identity up to 61,
// then a measured curve, capped at 999). Measured point for point in the simulator.
// Apply the particle calibration curve to PM2.5 and PM10 (in place).
void pm_calibrate(uint16_t *pm25, uint16_t *pm10);
