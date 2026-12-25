// Trend arrows (trend.h). The change is the mean of the newest three samples against the mean
// of the oldest three in the ring (up to 30 minutes back); steps: CO2 50 ppm, temperature
// 0.3 °C, humidity 2 %, PM2.5 and PM10 3 ug/m3.
#include "trend.h"
#include <math.h>

static float s_v[METRIC_COUNT][TREND_SAMPLES];
static int s_n[METRIC_COUNT];     // samples held (up to TREND_SAMPLES)
static int s_head[METRIC_COUNT];  // next slot to write

static float step_of(metric_t m) {
  switch (m) {
    case METRIC_CO2: return 50.0f;
    case METRIC_TEMP: return 0.3f;
    case METRIC_RH: return 2.0f;
    default: return 3.0f;
  }
}

void trend_push(const float v[METRIC_COUNT], const bool ok[METRIC_COUNT]) {
  for (int m = 0; m < METRIC_COUNT; m++) {
    if (!ok[m] || isnan(v[m])) {
      s_n[m] = 0;  // a gap starts it over
      continue;
    }
    s_v[m][s_head[m]] = v[m];
    s_head[m] = (s_head[m] + 1) % TREND_SAMPLES;
    if (s_n[m] < TREND_SAMPLES) s_n[m]++;
  }
}

int trend_dir(metric_t m) {
  int n = s_n[m];
  if (n < 11) return 0;  // 10 minutes at least
  float newest = 0, oldest = 0;
  for (int i = 0; i < 3; i++) {
    newest += s_v[m][(s_head[m] - 1 - i + 2 * TREND_SAMPLES) % TREND_SAMPLES];
    oldest += s_v[m][(s_head[m] - n + i + 2 * TREND_SAMPLES) % TREND_SAMPLES];
  }
  float d = (newest - oldest) / 3.0f;
  return d >= step_of(m) ? 1 : d <= -step_of(m) ? -1 : 0;
}
