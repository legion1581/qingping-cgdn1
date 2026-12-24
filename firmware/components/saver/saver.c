#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR  // host build (previews)
#endif
#include "saver.h"

#include <string.h>
#include "fonts.h"
#include "gfx.h"
#include "stock_assets.h"
#include "stockui.h"

#define LEVEL 15

static int s_style;
static uint32_t s_rng = 1;

static uint32_t rnd(void) {  // xorshift32
  s_rng ^= s_rng << 13;
  s_rng ^= s_rng >> 17;
  s_rng ^= s_rng << 5;
  return s_rng;
}

static const char *const NAMES[SAVER_STYLES] = {"Bounce", "Cycle", "Overview", "Stars", "Still", "Clock"};

const char *saver_name(int style) {
  return style >= 0 && style < SAVER_STYLES ? NAMES[style] : NAMES[0];
}

int saver_style(void) {
  return s_style;
}

// --------------------------------------------------------------------------- 0 Bounce, 1 Cycle

// Stock motion (measured on 4.8.5): 1 px per 50 ms step; along the top or bottom edge to the
// right end of the range, then diagonally back to the left while crossing to the other edge.
static int s_sx, s_sy, s_phase, s_dir_y;
static int s_page;
static int s_cycle_ticks;

#define CYCLE_TICKS 100  // 5 s per reading

static void bounce_range(const char *v, int *xmin, int *xmax) {
  int w = stockui_value_width(v);
  int x0 = 80 - w / 2 - 1;
  *xmin = -17;  // stock travels about 17 px either side of centre
  *xmax = 17;
  if (x0 + *xmin < 0) *xmin = -x0;
  if (x0 + w + *xmax > GFX_W) *xmax = GFX_W - w - x0;
  if (*xmax < *xmin) *xmax = *xmin;
}

static void bounce_tick(const char *v) {
  int xmin, xmax;
  bounce_range(v, &xmin, &xmax);
  const int ymin = 4 - STOCK_DIGIT_TOP, ymax = 0;  // digit top between rows 4 and 39
  if (s_phase == 0) {
    if (s_sx < xmax) {
      s_sx++;
    } else {
      s_phase = 1;
    }
  } else {
    s_sy += s_dir_y;
    if (s_sx > xmin) s_sx--;
    if (s_sy <= ymin || s_sy >= ymax) {
      s_sy = s_sy < ymin ? ymin : s_sy > ymax ? ymax : s_sy;
      s_dir_y = -s_dir_y;
      s_phase = 0;
    }
  }
}

static void cycle_tick(const saver_data_t *d) {
  if (++s_cycle_ticks >= CYCLE_TICKS) {
    s_cycle_ticks = 0;
    s_page = (s_page + 1) % METRIC_COUNT;
    int xmin, xmax;  // a wider number may not fit where the last one was
    bounce_range(d->text[s_page], &xmin, &xmax);
    if (s_sx < xmin) s_sx = xmin;
    if (s_sx > xmax) s_sx = xmax;
  }
  bounce_tick(d->text[s_page]);
}

// --------------------------------------------------------------------------- 2 Overview

// All five readings over the whole screen, one row each: label on the left, the value in a
// large figure right-aligned, the unit after it. Static apart from the one-pixel orbit the
// Still style makes (orbit_* below), so it never burns in.
#define OV_PITCH 25
#define OV_BASE0 21       // baseline of the first row
#define OV_LABEL_X 3
#define OV_VALUE_RIGHT 124
static int s_orbit_ticks, s_orbit_pos;
static const int8_t ORBIT_X[9] = {0, 1, 1, 0, -1, -1, -1, 0, 1}, ORBIT_Y[9] = {0, 0, 1, 1, 1, 0, -1, -1, -1};

static void orbit_tick(int ticks_per_step) {
  if (++s_orbit_ticks >= ticks_per_step) {
    s_orbit_ticks = 0;
    s_orbit_pos = (s_orbit_pos + 1) % 9;
  }
}

static void overview_draw(const saver_data_t *d) {
  static const char *const LABEL[METRIC_COUNT] = {"PM2.5", "PM10", "CO2", "Temp", "Humidity"};
  const char *unit[METRIC_COUNT] = {"", "", "ppm", d->temp_f ? "\xb0" "F" : "\xb0" "C", "%"};
  int ox = ORBIT_X[s_orbit_pos], oy = ORBIT_Y[s_orbit_pos];
  for (int m = 0; m < METRIC_COUNT; m++) {
    int base = OV_BASE0 + m * OV_PITCH + oy;
    gfx_text(&font_medium, OV_LABEL_X + ox, base - font_medium.ascent, LABEL[m], LEVEL, GFX_LEFT);
    const char *v = d->text[m];
    gfx_text(&font_row, OV_VALUE_RIGHT + ox, base - font_row.ascent, v, LEVEL, GFX_RIGHT);
    if (strcmp(v, "-") != 0 && unit[m][0]) {
      gfx_text(&font_small, OV_VALUE_RIGHT + 3 + ox, base - font_small.ascent, unit[m], LEVEL, GFX_LEFT);
    }
  }
}

// --------------------------------------------------------------------------- 3 Stars

#define NSTARS 90
#define STAR_FAR 1024
#define STAR_SPEED 14  // depth units per step
#define STAR_FOV 48    // a star at STAR_FAR sits within +-48 px of the centre
typedef struct {
  int16_t x, y, z;
} star_t;
EXT_RAM_BSS_ATTR static star_t s_star[NSTARS];

static void star_new(star_t *s, bool any_depth) {
  s->x = (int16_t)((int)(rnd() % 2048) - 1024);
  s->y = (int16_t)((int)(rnd() % 2048) - 1024);
  s->z = (int16_t)(any_depth ? 64 + rnd() % (STAR_FAR - 64) : STAR_FAR);
}

static bool star_xy(int x, int y, int z, int *px, int *py) {
  *px = GFX_W / 2 + x * STAR_FOV / z;
  *py = GFX_H / 2 + y * STAR_FOV / z;
  return *px >= 0 && *px < GFX_W && *py >= 0 && *py < GFX_H;
}

static void stars_tick(void) {
  for (int i = 0; i < NSTARS; i++) {
    star_t *s = &s_star[i];
    s->z -= STAR_SPEED;
    int px, py;
    if (s->z < 16 || !star_xy(s->x, s->y, s->z, &px, &py)) {
      star_new(s, false);
    }
  }
}

static void line(int x0, int y0, int x1, int y1, uint8_t level) {
  int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
  int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  for (;;) {
    gfx_pixel(x0, y0, level);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * err;
    if (e2 >= dy) {
      err += dy;
      x0 += sx;
    }
    if (e2 <= dx) {
      err += dx;
      y0 += sy;
    }
  }
}

static void stars_draw(void) {
  for (int i = 0; i < NSTARS; i++) {
    const star_t *s = &s_star[i];
    int px, py;
    if (!star_xy(s->x, s->y, s->z, &px, &py)) continue;
    if (s->z < STAR_FAR / 2) {
      int tx, ty;  // near: a short streak back to where it was two steps ago, and 2 x 2
      star_xy(s->x, s->y, s->z + 2 * STAR_SPEED, &tx, &ty);
      line(tx, ty, px, py, 10);
      gfx_fill(px, py, 2, 2, LEVEL);
    } else {
      gfx_pixel(px, py, s->z < STAR_FAR * 2 / 3 ? LEVEL : 8);
    }
  }
}

// --------------------------------------------------------------------------- 4 Still

// The page's reading as large as the screen allows, its label underneath, header hidden. It
// steps one pixel round a 3 x 3 square once a minute, too little to see, so no pixel stays lit
// for hours.
#define STILL_STEP_TICKS 60

static void still_draw(const saver_data_t *d) {
  stockui_value_big(s_page, d->text[s_page], ORBIT_X[s_orbit_pos], ORBIT_Y[s_orbit_pos]);
}

// --------------------------------------------------------------------------- common

void saver_begin(int style, int page, uint32_t seed) {
  s_style = style >= 0 && style < SAVER_STYLES ? style : 0;
  s_rng = seed ? seed : 1;
  s_page = page >= 0 && page < METRIC_COUNT ? page : 0;
  s_sx = s_sy = 0;  // stock starts at the page position, moving up
  s_phase = 1;
  s_dir_y = -1;
  s_cycle_ticks = 0;
  s_orbit_ticks = s_orbit_pos = 0;
  if (s_style == 3) {
    for (int i = 0; i < NSTARS; i++) star_new(&s_star[i], true);
  }
}

int saver_period_ms(void) {
  static const int MS[SAVER_STYLES] = {50, 50, 1000, 40, 1000, 1000};
  return MS[s_style];
}

void saver_tick(const saver_data_t *d) {
  switch (s_style) {
    case 0: bounce_tick(d->text[s_page]); break;
    case 1: cycle_tick(d); break;
    case 2:
    case 4:
    case 5: orbit_tick(STILL_STEP_TICKS); break;
    default: stars_tick(); break;
  }
}

void saver_draw(const saver_data_t *d) {
  switch (s_style) {
    case 0:
    case 1: stockui_value(s_page, d->text[s_page], s_sx, s_sy); break;
    case 2: overview_draw(d); break;
    case 4: still_draw(d); break;
    case 5:  // centred on the whole screen (the header is hidden)
      stockui_clock(d->clock_time ? d->clock_time : "--:--", d->clock_ampm, d->clock_date,
                    ORBIT_X[s_orbit_pos], -14 + ORBIT_Y[s_orbit_pos]);
      break;
    default: stars_draw(); break;
  }
}
