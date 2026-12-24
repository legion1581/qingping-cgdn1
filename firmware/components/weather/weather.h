// Current outdoor weather from Open-Meteo (open-meteo.com, free, no key) for the location set
// on the web page; fetched every 15 min while the weather page is on.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
  bool ok;          // a reading has arrived
  float temp;       // C
  int rh;           // %
  float wind;       // km/h
  int code;         // WMO weather code
  bool day;
  int64_t updated;  // unix time of the last successful fetch
  char error[48];   // why the last fetch failed ("" if it worked)
} weather_t;

void weather_start(void);
// Fetch now (settings changed).
void weather_refresh(void);
void weather_get(weather_t *out);
// "Partly cloudy", ... for a WMO code.
const char *weather_text(int code);
// weather_icons.h index for a WMO code by day or night.
int weather_icon(int code, bool day);
