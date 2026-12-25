#include "levels.h"

#include <math.h>

// Stock thresholds (System_Parameters defaults / the standard-0 tables).
// PM tables per standard (stock carries all three; it uses the first by default).
static const uint16_t PM25_TAB[3][5] = {
    {35, 75, 115, 150, 250},     // China HJ 633 (stock default)
    {12, 35, 55, 150, 250},      // US EPA AQI breakpoints
    {14, 29, 54, 109, 10000},    // European, CAQI-like (five levels)
};
static const uint16_t PM10_TAB[3][5] = {
    {50, 150, 250, 350, 420},
    {54, 154, 254, 354, 424},
    {24, 49, 89, 179, 10000},
};
static const char *const PM_WORDS[3][6] = {
    {"Excellent", "Good", "Light pollution", "Moderate pollution", "Heavy pollution", "Severe pollution"},
    {"Good", "Moderate", "Unhealthy for sensitive groups", "Unhealthy", "Very unhealthy", "Hazardous"},
    {"Very low", "Low", "Medium", "High", "Very high", "Very high"},
};
static int s_std;
#define PM25_T PM25_TAB[s_std]  // value <= t: that level
#define PM10_T PM10_TAB[s_std]  // value <  t: that level

void levels_set_pm_standard(int std) {
  s_std = std >= 0 && std < 3 ? std : 0;
}

int levels_pm_standard(void) {
  return s_std;
}

// Level index 0..5 of a particle reading (the same rule as the LED).
static int pm_index(metric_t m, float v) {
  int i;
  if (m == METRIC_PM25) {
    for (i = 0; i < 5 && !(v <= PM25_T[i]); i++) {
    }
  } else {
    for (i = 0; i < 5 && !(v < PM10_T[i]); i++) {
    }
  }
  return i;
}
static const uint16_t CO2_T[] = {1000, 2000, 3000};          // value <= t
static const uint16_t TEMP_T[] = {2300, 2650, 2800};         // centi-degrees, value*100 < t
static const uint16_t RH_T[] = {2000, 4000, 6000};           // centi-percent, value*100 < t

// Particle levels: up to the fifth threshold purple, above it deep red (the worst).
static const led_colour_t PM_COLOURS[] = {LED_GREEN, LED_YELLOW, LED_ORANGE, LED_RED, LED_PURPLE, LED_DARK_RED};

led_colour_t level_colour(metric_t m, float v) {
  int i;
  switch (m) {
    case METRIC_PM25:
    case METRIC_PM10:
      i = pm_index(m, v);
      return PM_COLOURS[i];
    case METRIC_CO2:
      if (v <= CO2_T[0]) return LED_GREEN;
      if (v <= CO2_T[1]) return LED_ORANGE;
      if (v <= CO2_T[2]) return LED_RED;
      return LED_DARK_RED;
    case METRIC_TEMP: {
      float c = v * 100.0f;
      if (c < TEMP_T[0]) return LED_BLUE;
      if (c < TEMP_T[1]) return LED_GREEN;
      if (c < TEMP_T[2]) return LED_YELLOW;
      return LED_ORANGE;
    }
    case METRIC_RH: {
      float c = v * 100.0f;
      if (c < RH_T[0]) return LED_ORANGE;
      if (c < RH_T[1]) return LED_YELLOW;
      if (c < RH_T[2]) return LED_GREEN;
      return LED_BLUE;
    }
    default:
      return LED_OFF;
  }
}

rgbf_t level_rgb(led_colour_t c) {
  switch (c) {
    case LED_BLUE: return (rgbf_t){0.0f, 0.45f, 1.0f};
    case LED_GREEN: return (rgbf_t){0.045f, 1.0f, 0.025f};
    case LED_YELLOW: return (rgbf_t){0.5f, 0.5f, 0.0f};
    case LED_ORANGE: return (rgbf_t){0.75f, 0.3f, 0.0f};
    case LED_RED: return (rgbf_t){0.85f, 0.0f, 0.0f};
    case LED_DARK_RED: return (rgbf_t){0.51f, 0.0f, 0.49f};
    case LED_PURPLE: return (rgbf_t){0.25f, 0.0f, 0.75f};
    case LED_WHITE: return (rgbf_t){0.35f, 0.35f, 0.4f};
    case LED_ORANGE_BLINK: return (rgbf_t){0.7f, 0.3f, 0.09f};
    case LED_CYAN: return (rgbf_t){0.0f, 0.75f, 0.75f};
    default: return (rgbf_t){0, 0, 0};
  }
}

const char *level_colour_name(led_colour_t c) {
  static const char *n[] = {"off", "blue", "green", "yellow", "orange", "red", "dark red", "purple", "white", "orange (blinking)"};
  return (unsigned)c < sizeof(n) / sizeof(n[0]) ? n[c] : "?";
}

const char *level_word(metric_t m, float v) {
  switch (m) {
    case METRIC_PM25:
    case METRIC_PM10:
      return PM_WORDS[s_std][pm_index(m, v)];
    case METRIC_CO2:
      return v <= CO2_T[0] ? "Excellent" : v <= CO2_T[1] ? "Good" : v <= CO2_T[2] ? "Poor" : "Bad";
    case METRIC_TEMP: {
      float c = v * 100.0f;
      return c < TEMP_T[0] ? "Cool" : c < TEMP_T[1] ? "Comfortable" : c < TEMP_T[2] ? "Warm" : "Hot";
    }
    case METRIC_RH: {
      float c = v * 100.0f;
      return c < RH_T[0] ? "Very dry" : c < RH_T[1] ? "Dry" : c < RH_T[2] ? "Comfortable" : "Humid";
    }
    default:
      return 0;
  }
}

int level_bands(metric_t m, level_band_t *out, int max) {
  const char *const *pm = PM_WORDS[s_std];
  const int npm = PM25_T[4] >= 10000 ? 5 : 6;  // the European table has five levels
  int n = 0;
#define BAND(f, t, w, c) \
  do {                    \
    if (n < max) out[n] = (level_band_t){(f), (t), (w), (c)}; \
    n++;                  \
  } while (0)
  switch (m) {
    case METRIC_PM25:  // value <= threshold, whole ug/m3
      for (int i = 0; i < npm; i++) BAND(i ? PM25_T[i - 1] + 1 : 0, i < npm - 1 ? PM25_T[i] : NAN, pm[i], PM_COLOURS[i]);
      break;
    case METRIC_PM10:  // value < threshold
      for (int i = 0; i < npm; i++) BAND(i ? PM10_T[i - 1] : 0, i < npm - 1 ? PM10_T[i] - 1 : NAN, pm[i], PM_COLOURS[i]);
      break;
    case METRIC_CO2:
      BAND(NAN, CO2_T[0], "Excellent", LED_GREEN);
      BAND(CO2_T[0] + 1, CO2_T[1], "Good", LED_ORANGE);
      BAND(CO2_T[1] + 1, CO2_T[2], "Poor", LED_RED);
      BAND(CO2_T[2] + 1, NAN, "Bad", LED_DARK_RED);
      break;
    case METRIC_TEMP:  // value < threshold, tenths
      BAND(NAN, TEMP_T[0] / 100.0f - 0.1f, "Cool", LED_BLUE);
      BAND(TEMP_T[0] / 100.0f, TEMP_T[1] / 100.0f - 0.1f, "Comfortable", LED_GREEN);
      BAND(TEMP_T[1] / 100.0f, TEMP_T[2] / 100.0f - 0.1f, "Warm", LED_YELLOW);
      BAND(TEMP_T[2] / 100.0f, NAN, "Hot", LED_ORANGE);
      break;
    case METRIC_RH:  // value < threshold, whole %
      BAND(0, RH_T[0] / 100 - 1, "Very dry", LED_ORANGE);
      BAND(RH_T[0] / 100, RH_T[1] / 100 - 1, "Dry", LED_YELLOW);
      BAND(RH_T[1] / 100, RH_T[2] / 100 - 1, "Comfortable", LED_GREEN);
      BAND(RH_T[2] / 100, 100, "Humid", LED_BLUE);
      break;
    default:
      break;
  }
#undef BAND
  return n < max ? n : max;
}

uint8_t level_hap_air_quality(float pm25) {
  int i = pm_index(METRIC_PM25, pm25);  // HomeKit has five levels: the worst two share 5
  return (uint8_t)(i >= 4 ? 5 : i + 1);
}

// The particle sensor's calibration curve (applied to PM2.5 and PM10 together, decided by PM2.5):
// unchanged up to 61, then y = 1 / (0.874 / x - 0.000475), truncated; 999 above 592 (both).
static uint16_t pm_curve(uint16_t x) {
  double d = 0.874 / (double)x - 0.000475;
  if (d <= 0) return 999;
  double y = 1.0 / d;
  return y >= 999 ? 999 : (uint16_t)y;
}

void pm_calibrate(uint16_t *pm25, uint16_t *pm10) {
  uint16_t a = *pm25, b = *pm10;
  if (a == 0 || b == 0) {
    a = b = 0;
  } else if (a > 592) {
    a = b = 999;
  } else if (a > 61) {
    a = pm_curve(a);
    b = pm_curve(b);
  }
  *pm25 = a > 999 ? 999 : a;
  *pm10 = b > 999 ? 999 : b;
}
