// Tiles screen (tiles.h). Layout on the 160 x 128 panel, below the status bar:
//   rows 22..59  big tile: name (medium) and unit (small) on the left, value (font_ov_big) right
//   row 60       line
//   rows 61..93  top-left / top-right small tiles: name and unit (small) above the value (font_ov)
//   row 94       line
//   rows 95..127 bottom-left / bottom-right small tiles
//   column 79    line between the small tiles
// Every element of a moving tile glides from its place in one layout to its place in the other;
// the font switches at half way. 1 px lines only, as the rest of the screen (1-bit panel).
#include "tiles.h"

#include <math.h>
#include "fonts.h"
#include "gfx.h"

#define LEVEL 15
#define N METRIC_COUNT
#define OV_BIG_GAP 6  // font_ov_big / font_ov advance past the last glyph (pixel_font gap)
#define OV_GAP 4

// Slot rectangles (top-left) in loop order: 0 big, then the small tiles going round.
static const int SLOT_X[N] = {0, 80, 80, 0, 0};
static const int SLOT_Y[N] = {TILES_TOP, 61, 95, 95, 61};
// slot 1 top-right, 2 bottom-right, 3 bottom-left, 4 top-left

static const char *name_of(metric_t m) {
  static const char *const NAMES[N] = {"PM2.5", "PM10", "CO", "Temp", "RH"};
  return NAMES[m];
}

static const char *unit_of(metric_t m, bool temp_f) {
  switch (m) {
    case METRIC_PM25:
    case METRIC_PM10: return "ug/m3";
    case METRIC_CO2: return "ppm";
    case METRIC_TEMP: return temp_f ? "\xb0" "F" : "\xb0" "C";
    default: return "%";
  }
}

// Width of a small tile's name (CO2 with its subscript), so the unit can follow it.
static int small_name_w(metric_t m) {
  int w = gfx_text_width(&font_small, name_of(m));
  return m == METRIC_CO2 ? w + gfx_text_width(&font_small, "2") : w;
}

// Text in `f` with its capitals starting at row `top` (cap height: small 7, medium 13).
static int text_top(const gfx_font_t *f, int cap, float x, float top, const char *s, int align) {
  return gfx_text(f, (int)lroundf(x), (int)lroundf(top) - (f->ascent - cap), s, LEVEL, align);
}

// A tile drawn in rectangle (x, y, w, h): the big layout (name and unit left, value right in
// font_ov_big) or the small one (name and unit on top, value below in font_ov).
static void draw_tile(const tiles_data_t *d, metric_t m, int x, int y, int w, bool big) {
  const char *name = name_of(m), *unit = unit_of(m, d->temp_f);
  if (big) {
    int nw = text_top(&font_medium, 13, x + 6, y + 4, name, GFX_LEFT);
    if (m == METRIC_CO2) {  // subscript 2: its foot 3 px below the baseline
      text_top(&font_small, 7, x + 6 + nw, y + 4 + 13 - 7 + 3, "2", GFX_LEFT);
    }
    text_top(&font_small, 7, x + 6, y + 22, unit, GFX_LEFT);
    gfx_text(&font_ov_big, x + w - 5 + OV_BIG_GAP, y + 4, d->text[m], LEVEL, GFX_RIGHT);
  } else {
    int nw = text_top(&font_small, 7, x + 5, y + 2, name, GFX_LEFT);
    if (m == METRIC_CO2) {
      text_top(&font_small, 7, x + 5 + nw, y + 2 + 3, "2", GFX_LEFT);
    }
    text_top(&font_small, 7, x + 5 + small_name_w(m) + 2, y + 2, unit, GFX_LEFT);
    // right edge as the grid at rest: 4 px in from the line on the left column, 5 px on the right
    gfx_text(&font_ov, x + w - 5 + (w == 79) + OV_GAP, y + 12, d->text[m], LEVEL, GFX_RIGHT);
  }
}

static float lerp(float a, float b, float u) {
  return a + (b - a) * u;
}

#ifndef TILES_FRAME
#define TILES_FRAME 1
#endif

// Slot rectangle: the big tile spans the width; the small ones leave the lines free.
static void slot_rect(int slot, float r[4]) {
  r[0] = (float)SLOT_X[slot];
  r[1] = (float)SLOT_Y[slot];
  r[2] = slot == 0 ? (float)GFX_W : SLOT_X[slot] ? 80.0f : 79.0f;
  r[3] = slot == 0 ? 38.0f : 33.0f;
}

void tiles_draw(const tiles_data_t *d, int sel, int dir, float u) {
  if (dir == 0) u = 0.0f;
  bool moving = u > 0.0f && u < 1.0f;
  gfx_hline(2, 60, GFX_W - 4, LEVEL);
  gfx_hline(2, 94, GFX_W - 4, LEVEL);
  gfx_fill(79, 61, 1, GFX_H - 61, LEVEL);
  // While moving, each tile is an opaque framed card sliding over the others: small-to-small
  // moves first, then the tile leaving the big slot, the one entering it last (on top).
  int order[N], n = 0;
  for (int slot = 1; slot < N; slot++) {
    if (((slot - dir) % N + N) % N != 0) order[n++] = slot;
  }
  order[n++] = 0;
  for (int slot = 1; slot < N; slot++) {
    if (((slot - dir) % N + N) % N == 0) order[n++] = slot;
  }
  for (int k = 0; k < N; k++) {
    int slot = order[k];
    metric_t m = (metric_t)((sel + slot) % N);
    // "next" (dir +1): the tile in slot k moves to slot k-1; "previous": to k+1
    int to = ((slot - dir) % N + N) % N;
    float ra[4], rb[4];
    slot_rect(slot, ra);
    slot_rect(to, rb);
    int x = (int)lroundf(lerp(ra[0], rb[0], u)), y = (int)lroundf(lerp(ra[1], rb[1], u));
    int w = (int)lroundf(lerp(ra[2], rb[2], u)), h = (int)lroundf(lerp(ra[3], rb[3], u));
    if (moving) {
      gfx_fill(x, y, w, h, 0);
      if (TILES_FRAME) gfx_frame(x, y, w, h, LEVEL);
      gfx_clip(x + 1, y + 1, w - 2, h - 2);
    }
    draw_tile(d, m, x, y, w, w >= 150);  // the big text only once the card is nearly full width
    gfx_noclip();
  }
}
