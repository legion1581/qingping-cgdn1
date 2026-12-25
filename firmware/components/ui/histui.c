// History on the screen (histui.h): the hourly history (components/hist) of one reading as a
// graph. Each bucket (an hour over 24 h, four hours over 7 days) is a vertical line from its
// lowest to its highest reading, with the mean marked and the means joined. Dotted guide lines
// at the top, middle and bottom of the scale (full-width lit rows go dim on the panel).
#include "histui.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "fonts.h"
#include "freertos/task.h"
#include "gfx.h"
#include "hist.h"
#include "settings.h"
#include "touch.h"

static const char *TAG = "histui";

#define GX0 24   // graph area
#define GX1 156
#define GY0 16
#define GY1 104
#define IDLE_MS 60000

static const char *const KEY[METRIC_COUNT] = {"pm25", "pm10", "co2", "temp", "rh"};
static const char *const NAME[METRIC_COUNT] = {"PM2.5", "PM10", "CO2", "Temp", "RH"};
// the page order (Temp, RH, CO2, PM2.5, PM10), for the ends
static const metric_t ORDER[METRIC_COUNT] = {METRIC_TEMP, METRIC_RH, METRIC_CO2, METRIC_PM25, METRIC_PM10};

static const char *unit_of(metric_t m, bool f) {
  return m == METRIC_TEMP ? (f ? "\xb0" "F" : "\xb0" "C") : m == METRIC_RH ? "%" : m == METRIC_CO2 ? "ppm" : "ug/m3";
}

static void line(int x0, int y0, int x1, int y1) {
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1, dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1, err = dx + dy;
  for (;;) {
    gfx_pixel(x0, y0, 15);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * err;
    if (e2 >= dy) err += dy, x0 += sx;
    if (e2 <= dx) err += dx, y0 += sy;
  }
}

static void fmt(char *out, size_t n, float v, bool tenth) {
  if (tenth) snprintf(out, n, "%.1f", v);
  else snprintf(out, n, "%d", (int)lroundf(v));
}

typedef struct {
  int16_t *mean, *mn, *mx;
  uint16_t *n;
} hist_buf_t;

// Draws metric m over `hours` (24 or 168) into the bound buffer.
static void draw(const hist_buf_t *b, metric_t m, int hours, float now_value, bool now_ok) {
  bool f = settings()->temp_f && m == METRIC_TEMP;
  int hm = hist_metric(KEY[m]);
  float scale = (float)hist_scale(hm);
  uint32_t end_hour;
  hist_get(hm, &end_hour, b->mean, b->mn, b->mx, b->n);
  const int buckets = hours == 24 ? 24 : 42, per = hours / buckets;
  float bmin[42], bmax[42], bmean[42];
  bool have[42];
  float lo = INFINITY, hi = -INFINITY;
  int got = 0;
  for (int k = 0; k < buckets; k++) {
    float s = 0, w = 0, a = INFINITY, z = -INFINITY;
    for (int j = 0; j < per; j++) {
      int i = HIST_HOURS - hours + k * per + j;
      if (!b->n[i]) continue;
      float mean = b->mean[i] / scale, mn = b->mn[i] / scale, mx = b->mx[i] / scale;
      if (f) mean = mean * 1.8f + 32, mn = mn * 1.8f + 32, mx = mx * 1.8f + 32;
      s += mean * b->n[i];
      w += b->n[i];
      a = fminf(a, mn);
      z = fmaxf(z, mx);
    }
    have[k] = w > 0;
    if (have[k]) {
      bmean[k] = s / w, bmin[k] = a, bmax[k] = z;
      lo = fminf(lo, a), hi = fmaxf(hi, z);
      got++;
    }
  }

  gfx_clear();
  char t[32], v[16];
  bool tenth = m == METRIC_TEMP;
  if (now_ok) {
    fmt(v, sizeof v, f ? now_value * 1.8f + 32 : now_value, tenth);
    snprintf(t, sizeof t, "%s %s %s", NAME[m], v, unit_of(m, f));
  } else {
    snprintf(t, sizeof t, "%s", NAME[m]);
  }
  gfx_text(&font_small, 2, 1, t, 15, GFX_LEFT);
  gfx_text(&font_small, GFX_W - 2, 1, hours == 24 ? "24 h" : "7 days", 15, GFX_RIGHT);
  if (!got) {
    gfx_text(&font_medium, GFX_W / 2, 50, "No history yet", 15, GFX_CENTER);
    gfx_text(&font_small, GFX_W / 2, 72, "an hour at a time", 15, GFX_CENTER);
    return;
  }
  // a scale with some room, never flatter than a step of the reading
  float minspan = m == METRIC_CO2 ? 100 : m == METRIC_TEMP ? (f ? 2.0f : 1.0f) : m == METRIC_RH ? 5 : 5;
  if (hi - lo < minspan) {
    float c = (hi + lo) / 2;
    lo = c - minspan / 2, hi = c + minspan / 2;
  }
  if (m != METRIC_TEMP && lo < 0) lo = 0;
#define Y(val) (GY1 - (int)lroundf(((val) - lo) / (hi - lo) * (GY1 - GY0)))
  for (int x = GX0; x <= GX1; x += 3) {  // guides
    gfx_pixel(x, GY0, 15);
    gfx_pixel(x, (GY0 + GY1) / 2, 15);
    gfx_pixel(x, GY1, 15);
  }
  fmt(v, sizeof v, hi, tenth);
  gfx_text(&font_small, GX0 - 3, GY0 - 3, v, 15, GFX_RIGHT);
  fmt(v, sizeof v, (hi + lo) / 2, tenth);
  gfx_text(&font_small, GX0 - 3, (GY0 + GY1) / 2 - 3, v, 15, GFX_RIGHT);
  fmt(v, sizeof v, lo, tenth);
  gfx_text(&font_small, GX0 - 3, GY1 - 3, v, 15, GFX_RIGHT);
  float bw = (float)(GX1 - GX0) / buckets;
  int px = -1, py = 0;
  for (int k = 0; k < buckets; k++) {
    if (!have[k]) {
      px = -1;
      continue;
    }
    int x = GX0 + (int)lroundf(bw * (k + 0.5f));
    int y0 = Y(bmax[k]), y1 = Y(bmin[k]), ym = Y(bmean[k]);
    gfx_fill(x, y0, 1, y1 - y0 + 1, 15);
    gfx_fill(x - 1, ym - 1, 3, 3, 15);
    if (px >= 0) line(px, py, x, ym);
    px = x, py = ym;
  }
#undef Y
  gfx_text(&font_small, GX0, GY1 + 6, hours == 24 ? "-24h" : "-7d", 15, GFX_LEFT);
  gfx_text(&font_small, (GX0 + GX1) / 2, GY1 + 6, hours == 24 ? "-12h" : "-3.5d", 15, GFX_CENTER);
  gfx_text(&font_small, GX1, GY1 + 6, "now", 15, GFX_RIGHT);
}

void hist_view(QueueHandle_t q, uint8_t *fb, void (*show)(const uint8_t *fb), metric_t m,
               bool (*now_value)(metric_t m, float *v)) {
  hist_buf_t b = {
      heap_caps_malloc(HIST_HOURS * 2, MALLOC_CAP_SPIRAM), heap_caps_malloc(HIST_HOURS * 2, MALLOC_CAP_SPIRAM),
      heap_caps_malloc(HIST_HOURS * 2, MALLOC_CAP_SPIRAM), heap_caps_malloc(HIST_HOURS * 2, MALLOC_CAP_SPIRAM)};
  if (!b.mean || !b.mn || !b.mx || !b.n) {
    free(b.mean), free(b.mn), free(b.mx), free(b.n);
    return;
  }
  int hours = 24;
  int64_t t_input = esp_timer_get_time(), t_draw = 0;
  bool dirty = true;
  ESP_LOGI(TAG, "history %s", KEY[m]);
  for (;;) {
    touch_event_t e;
    int64_t now = esp_timer_get_time();
    if (xQueueReceive(q, &e, pdMS_TO_TICKS(50))) {
      t_input = now;
      if (e.kind == TOUCH_LONG) {
        while (touch_down()) vTaskDelay(pdMS_TO_TICKS(10));
        xQueueReset(q);
        break;
      }
      if (e.kind == TOUCH_TAP) {
        if (e.zone == 1) {
          hours = hours == 24 ? 168 : 24;
        } else {
          int i = 0;
          while (ORDER[i] != m) i++;
          i = (i + (e.zone == 0 ? 1 : METRIC_COUNT - 1)) % METRIC_COUNT;  // right end = next
          m = ORDER[i];
        }
        ESP_LOGI(TAG, "history %s %d h", KEY[m], hours);
        dirty = true;
      }
    }
    if (now - t_input > IDLE_MS * 1000LL || ui_updating()) break;
    if (dirty || now - t_draw > 10000000) {  // the hour in progress moves on
      float v = 0;
      bool ok = now_value(m, &v);
      gfx_bind(fb);
      draw(&b, m, hours, v, ok);
      show(fb);
      t_draw = now;
      dirty = false;
    }
  }
  free(b.mean), free(b.mn), free(b.mx), free(b.n);
  ESP_LOGI(TAG, "history closed");
}
