// Reading history: hourly mean / min / max of temperature, humidity, CO2, PM2.5, PM10 and PM1,
// 31 days in PSRAM, kept on flash across restarts (a ring in the `test` partition).
#pragma once

#include <stdint.h>

#define HIST_METRICS 6  // temp, rh, co2, pm25, pm10, pm1
#define HIST_HOURS 744  // 31 days

// Flash ring inside the `test` partition (0x3D0000), in the two ranges the previous firmware
// never touches (its config, history, scratch and scene sectors sit around them):
// 0x3DE000-0x3E8FFF (11 sectors) and 0x3EA000-0x3F2FFF (9 sectors): 1280 hours.
#define HIST_RING_A 0xE000
#define HIST_RING_A_SECTORS 11
#define HIST_RING_B 0x1A000
#define HIST_RING_B_SECTORS 9

void hist_start(void);
// Metric index for "temp", "rh", "co2", "pm25", "pm10", "pm1"; -1 if unknown.
int hist_metric(const char *key);
// Stored values are the reading times this (10 for temperature and humidity, else 1).
int hist_scale(int m);
// The last HIST_HOURS hours of metric m, oldest first, ending with the hour in progress;
// n[i] = 0 where there is nothing. *end_hour = (unix time / 3600) just after the last one.
uint32_t hist_get(int m, uint32_t *end_hour, int16_t *mean, int16_t *mn, int16_t *mx, uint16_t *n);
void hist_clear(void);
int hist_hours_stored(void);
