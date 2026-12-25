// Tiles screen (tiles.h). Layout on the 160 x 128 panel, below the status bar (with the bar
// hidden, `full` = 1, the same layout stretches over all 128 rows: big tile 48 rows, small 39,
// and the values may grow to scale 6 / 4 as far as they fit):
//   rows 22..59  big tile: name (medium) and unit (small) on the left, value (font_ov_big) right
//   row 60       line
//   rows 61..93  top-left / top-right small tiles: name and unit (small) above the value (font_ov)
//   row 94       line
//   rows 95..127 bottom-left / bottom-right small tiles
//   column 79    line between the small tiles
// A moving tile is an opaque card (it hides what it passes over, no outline) whose rectangle
// glides from one slot to the other; its text grows or shrinks with it (drawn from the font's
// strokes at the scale in between). 1 px lines only, as the rest of the screen (1-bit panel).
#include "tiles.h"

#include <math.h>
#include "fonts.h"
#include "gfx.h"

#define LEVEL 15
#define N METRIC_COUNT

// Slot columns in loop order: 0 big, then the small tiles going round (slot 1 top-left,
// 2 bottom-left, 3 bottom-right, 4 top-right), so "next" turns them clockwise. The rows follow
// `full` (geom).
static const int SLOT_X[N] = {0, 0, 0, 80, 80};
static const bool SLOT_LOW[N] = {false, false, true, true, false};  // in the bottom row

// Rows for the current `full`: 0 below the status bar, 1 the whole screen.
static struct {
  float f, top, big_h, small_h, row1, row2;
} G;

static void geom(float f) {
  G.f = f;
  G.top = TILES_TOP * (1.0f - f);
  G.big_h = 38.0f + 10.0f * f;
  G.small_h = 33.0f + 6.0f * f;
  G.row1 = G.top + G.big_h + 1.0f;  // a line between
  G.row2 = G.row1 + G.small_h + 1.0f;
}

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

static float lerp(float a, float b, float u) {
  return a + (b - a) * u;
}

// Largest scale up to kmax at which `s` (2 px strokes) is no wider than `avail`.
static float fit_k(float kmax, float avail, const char *s) {
  float k = kmax;
  for (int i = 0; i < 8 && k > 1.0f; i++) {
    int w = gfx_vtext_width(k, 2, s);
    if (w <= avail) break;
    k *= avail / (float)w;
    if (k < 1.0f) k = 1.0f;
  }
  return k;
}

// A tile in rectangle (x, y, w, h): `t` = 0 is the small layout (name and unit on top in the
// small font, value below at scale 3), 1 the big one (name at scale 2 with the unit under it,
// value right at scale 5). In between everything is interpolated and the text drawn from its
// strokes at the scale in between (gfx_vtext), so a tile moving to the big slot grows smoothly;
// at t = 0 and 1 (with the status bar) it is pixel for pixel the bitmap fonts. Without the bar
// (G.f = 1) the values may grow by one scale step, as far as they fit.
static void draw_tile(const tiles_data_t *d, metric_t m, float x, float y, float w, float h, float t) {
  const char *name = name_of(m), *unit = unit_of(m, d->temp_f), *val = d->text[m];
  float k = 1.0f + t;
  float nx = x + lerp(5.0f, 6.0f, t), ny = y + lerp(2.0f, 4.0f + 3.0f * G.f, t);
  int nw = gfx_vtext(nx, ny, k, 1, name, LEVEL, GFX_LEFT);
  float gap = t <= 0.0f ? 1.0f : 1.0f + 2.0f * t;  // the font's gap after a glyph at this scale
  float cap = 6.0f * k + 1.0f;                    // the name's cap height
  int sw = 0;
  if (m == METRIC_CO2) {  // subscript 2 (small): its foot 3 px below the baseline
    sw = gfx_vtext(nx + nw + gap, ny + cap - 7.0f + 3.0f, 1.0f, 1, "2", LEVEL, GFX_LEFT) + 1;
  }
  // the unit: right of the name at the top (small), under it (big); left out while the tile
  // changes size (it would cross the value)
  if (t <= 0.0f) {
    float ux = x + 5.0f + (float)(gfx_vtext_width(1.0f, 1, name) + 1 + sw) + 2.0f;
    gfx_vtext(ux, ny, 1.0f, 1, unit, LEVEL, GFX_LEFT);
  } else if (t >= 1.0f) {
    gfx_vtext(x + 6.0f, ny + cap + 5.0f, 1.0f, 1, unit, LEVEL, GFX_LEFT);
  }
  // value right-aligned (4 px in from the line on the left column, 5 px elsewhere), its foot
  // just above the tile's bottom: under the name in a small tile, beside it in the big one; in
  // the sizes between it slides under the name when there is no room beside it.
  float right = x + w - 5.0f + (t <= 0.0f && w < 79.5f ? 1.0f : 0.0f);
  float name_right = nx + nw + (sw ? gap + sw : 0.0f);
  float avail = lerp(right - (x + 4.0f), right - (name_right + 8.0f), t);
  float kv = fit_k(lerp(3.0f, 5.0f, t) + G.f, avail, val);
  float vtop = y + h - lerp(1.0f, 2.0f, t) - (6.0f * kv + 2.0f);
  if (t > 0.0f && t < 1.0f) {
    float vleft = right - (float)gfx_vtext_width(kv, 2, val);
    float room = (vleft - name_right - 4.0f) / 8.0f;  // 0: touching the name, 1: 8 px clear
    room = room < 0.0f ? 0.0f : room > 1.0f ? 1.0f : room;
    vtop = lerp(fmaxf(vtop, ny + cap + 3.0f), vtop, room);
  }
  gfx_vtext(right, vtop, kv, 2, val, LEVEL, GFX_RIGHT);
}

// Slot rectangle: the big tile spans the width; the small ones leave the lines free.
static void slot_rect(int slot, float r[4]) {
  r[0] = (float)SLOT_X[slot];
  r[1] = slot == 0 ? G.top : SLOT_LOW[slot] ? G.row2 : G.row1;
  r[2] = slot == 0 ? (float)GFX_W : SLOT_X[slot] ? 80.0f : 79.0f;
  r[3] = slot == 0 ? G.big_h : G.small_h;
}

// Smooth start and stop of one card's move inside its window [a, b] of the turn.
static float window(float u, float a, float b) {
  float s = (u - a) / (b - a);
  if (s <= 0.0f) return 0.0f;
  if (s >= 1.0f) return 1.0f;
  return s < 0.5f ? 4.0f * s * s * s : 1.0f - (-2.0f * s + 2.0f) * (-2.0f * s + 2.0f) * (-2.0f * s + 2.0f) / 2.0f;
}

static void rect_lerp(const float a[4], const float b[4], float e, float r[4]) {
  for (int i = 0; i < 4; i++) r[i] = lerp(a[i], b[i], e);
}

// The turn is choreographed so the cards make room for each other instead of crossing:
//   the big tile first shrinks into one half of the top row, then drops into its small slot;
//   the incoming tile rises into the other half, then (once that half is free) spreads over
//   the whole top row; each small tile follows just behind the tile whose slot it takes.
// "next" is drawn here; "previous" is its mirror image (left and right swapped).
static void card_rect(int slot, int in, int dir, float u, float r[4]) {
  float a[4], b[4], half[4];
  if (slot == 0) {  // leaving the big slot: to the half on the side of its small slot
    slot_rect(0, a);
    slot_rect(((0 - dir) % N + N) % N, b);
    half[0] = b[0], half[1] = G.top, half[2] = b[2], half[3] = G.big_h;
    if (u < 0.45f) rect_lerp(a, half, window(u, 0.0f, 0.45f), r);
    else rect_lerp(half, b, window(u, 0.45f, 0.85f), r);
  } else if (slot == in) {  // coming in: up into its half, then across the top row
    slot_rect(in, a);
    slot_rect(0, b);
    half[0] = a[0], half[1] = G.top, half[2] = a[2], half[3] = G.big_h;
    if (u < 0.55f) rect_lerp(a, half, window(u, 0.2f, 0.55f), r);
    else rect_lerp(half, b, window(u, 0.55f, 1.0f), r);
  } else {  // the j-th small tile behind the incoming one
    static const float A[N] = {0, 0.2f, 0.3f, 0.35f}, B[N] = {0, 0.65f, 0.75f, 0.85f};
    int j = (((slot - in) * dir) % N + N) % N;
    slot_rect(slot, a);
    slot_rect(((slot - dir) % N + N) % N, b);
    rect_lerp(a, b, window(u, A[j], B[j]), r);
  }
}

void tiles_draw(const tiles_data_t *d, int sel, int dir, float u) {
  if (dir == 0) u = 0.0f;
  geom(d->full < 0.0f ? 0.0f : d->full > 1.0f ? 1.0f : d->full);
  bool moving = u > 0.0f && u < 1.0f;
  if (!moving) {  // the grid lines only at rest: while moving, the cards alone make the layout
    int l1 = (int)lroundf(G.row1) - 1, l2 = (int)lroundf(G.row2) - 1;
    // dotted, one pixel in three: a row lit across the whole width comes out dim and patchy
    // on this panel (the more pixels a row lights, the less current each gets)
    for (int x = 3; x < GFX_W - 2; x += 3) {
      gfx_pixel(x, l1, LEVEL);
      gfx_pixel(x, l2, LEVEL);
    }
    for (int y = l1 + 3; y < GFX_H; y += 3) gfx_pixel(79, y, LEVEL);  // dotted too, to match
  }
  // Stacking while moving, bottom to top: the tile leaving the big slot, then the small tiles
  // each above the one whose slot it takes (a deck of cards going round), and the tile growing
  // into the big slot on top of all.
  int order[N], n = 0;
  if (dir == 0) {
    for (int s = 0; s < N; s++) order[n++] = s;
  } else {
    int in = dir > 0 ? 1 : N - 1;  // the slot whose tile moves to the big one
    order[n++] = 0;
    for (int j = 1; j < N - 1; j++) order[n++] = ((in + dir * j) % N + N) % N;
    order[n++] = in;
  }
  for (int k = 0; k < N; k++) {
    int slot = order[k];
    metric_t m = (metric_t)((sel + slot) % N);
    // "next" (dir +1): the tile in slot k moves to slot k-1; "previous": to k+1
    float r[4];
    if (moving) card_rect(slot, dir > 0 ? 1 : N - 1, dir, u, r);
    else slot_rect(u >= 1.0f ? ((slot - dir) % N + N) % N : slot, r);
    float fx = r[0], fy = r[1], fw = r[2];
    int x = (int)lroundf(fx), y = (int)lroundf(fy), w = (int)lroundf(fw), h = (int)lroundf(r[3]);
    if (moving) {
      gfx_fill(x, y, w, h, 0);
      gfx_clip(x, y, w, h);
    }
    // the layout follows the card's width: small at 80 px, big at the full 160
    float tl = (fw - 80.0f) / 80.0f;
    draw_tile(d, m, fx, fy, fw, r[3], tl < 0.0f ? 0.0f : tl > 1.0f ? 1.0f : tl);
    gfx_noclip();
  }
}
