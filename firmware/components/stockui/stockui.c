#include "stockui.h"

#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
#include "gfx.h"
#include "fonts.h"
#include "digit_fonts.h"
#include "stock_assets.h"
#include "weather_icons.h"

#define GAP 6
#define GAP_ONE 12
#define LEVEL 15

// stockui_value_big draws classic digits as filled shapes at level 15 (traced into outlines after
// scaling) and the rest (the % sign) at ART_LEVEL, so the two can be told apart.
#define ART_LEVEL 8
static bool s_solid;
static uint8_t s_lv = LEVEL;

static void blit(const stock_bitmap_t *b, int x, int y) {
  int stride = (b->w + 7) / 8;
  for (int r = 0; r < b->h; r++) {
    for (int c = 0; c < b->w; c++) {
      if (b->bits[r * stride + c / 8] & (0x80 >> (c & 7))) {
        gfx_pixel(x + c, y + r, s_lv);
      }
    }
  }
}

static const stock_bitmap_t *glyph(char ch) {
  static const stock_bitmap_t *const d[10] = {&stock_digit_0, &stock_digit_1, &stock_digit_2, &stock_digit_3,
                                              &stock_digit_4, &stock_digit_5, &stock_digit_6, &stock_digit_7,
                                              &stock_digit_8, &stock_digit_9};
  if (ch >= '0' && ch <= '9') {
    return d[ch - '0'];
  }
  if (ch == '.') {
    return &stock_point;
  }
  return NULL;  // '-' is drawn, not a bitmap
}

#define DASH_W 31

static const digit_font_t *s_font;  // NULL = stock

void stockui_set_font(int font) {
  s_font = font >= 1 && font <= DIGIT_FONT_COUNT ? &digit_fonts[font - 1] : NULL;
}

static const stock_bitmap_t *font_glyph(char ch) {
  if (ch >= '0' && ch <= '9') return s_font->digit[ch - '0'];
  if (ch == '.') return s_font->point;
  return s_font->minus;
}

static int font_width(const char *s) {
  int w = 0;
  for (int i = 0; s[i]; i++) {
    w += font_glyph(s[i])->w;
    if (s[i + 1] && s[i] != '.') w += s_font->gap;
  }
  return w;
}

static int char_w(char ch) {
  const stock_bitmap_t *g = glyph(ch);
  return g ? g->w : DASH_W;
}

static int gap_between(char a, char b) {
  if (a == '.' || b == '.') {
    return GAP;
  }
  return (a == '1' || b == '1') ? GAP_ONE : GAP;
}

// Width as stock centres it: the gap after the decimal point is not counted.
int stockui_value_width(const char *s) {
  if (s_font) return font_width(s);
  int w = 0;
  for (int i = 0; s[i]; i++) {
    w += char_w(s[i]);
    if (s[i + 1] && s[i] != '.') {
      w += gap_between(s[i], s[i + 1]);
    }
  }
  return w;
}

// The filled shape of a classic digit (31 x 55, '1' 10 x 55): a squared seven-segment figure
// with 11 px strokes, the same shapes tools/gen_ui_assets.py traces into the digit bitmaps.
static void solid_digit(char ch, int x, int top) {
  if (ch == '1') {
    gfx_fill(x, top, 10, STOCK_DIGIT_H, LEVEL);
    return;
  }
  static const char *const seg[10] = {"abcdef", "", "abged", "abgcd", "fgbc", "afgcd", "afgecd", "abc", "abcdefg",
                                      "abfgcd"};
  const int w = 31, h = STOCK_DIGIT_H, t = 11, mid = (h - t) / 2;
  for (const char *s = seg[ch - '0']; *s; s++) {
    switch (*s) {
      case 'a': gfx_fill(x, top, w, t, LEVEL); break;
      case 'd': gfx_fill(x, top + h - t, w, t, LEVEL); break;
      case 'g': gfx_fill(x, top + mid, w, t, LEVEL); break;
      case 'f': gfx_fill(x, top, t, mid + t, LEVEL); break;
      case 'b': gfx_fill(x + w - t, top, t, mid + t, LEVEL); break;
      case 'e': gfx_fill(x, top + mid, t, h - mid, LEVEL); break;
      case 'c': gfx_fill(x + w - t, top + mid, t, h - mid, LEVEL); break;
    }
  }
}

// A dash in the classic stroke style: two nested outlines, 1 px lines with 2 px gaps.
static void dash(int x, int top) {
  int y = top + 24;
  if (s_solid) {
    gfx_fill(x, y, DASH_W, 8, LEVEL);
    return;
  }
  gfx_frame(x, y, DASH_W, 8, LEVEL);
  gfx_frame(x + 3, y + 3, DASH_W - 6, 2, LEVEL);
}

// Draws the digits of s from x with their top row at `top`; returns x after the last one.
static int number(const char *s, int x, int top) {
  if (s_font) {  // a solid font: its own glyphs and gap
    for (int i = 0; s[i]; i++) {
      if (i) x += s_font->gap;
      const stock_bitmap_t *g = font_glyph(s[i]);
      blit(g, x, top + g->y);
      x += g->w;
    }
    return x;
  }
  char prev = 0;
  for (int i = 0; s[i]; i++) {
    if (prev) {
      x += gap_between(prev, s[i]);
    }
    const stock_bitmap_t *g = glyph(s[i]);
    if (g && s_solid) {
      if (s[i] == '.') {
        gfx_fill(x, top + STOCK_DIGIT_H - 3, 3, 3, LEVEL);
      } else {
        solid_digit(s[i], x, top);
      }
    } else if (g) {
      // Digits are 55 tall from the top row; the point sits on the baseline.
      blit(g, x, top + STOCK_DIGIT_H - g->h);
    } else {
      dash(x, top);
    }
    x += char_w(s[i]);
    prev = s[i];
  }
  return x;
}

void stockui_value(metric_t m, const char *s, int dx, int dy) {
  int x = 80 - stockui_value_width(s) / 2 - 1 + dx;
  int top = STOCK_DIGIT_TOP + dy;
  x = number(s, x, top);
  if (m == METRIC_RH && strcmp(s, "-") != 0) {
    if (s_font) {
      blit(s_font->percent, x + s_font->gap, top + s_font->percent->y);
    } else {
      blit(&stock_percent, x + GAP, top + STOCK_DIGIT_H - stock_percent.h);
    }
  }
  static const stock_bitmap_t *const label[METRIC_COUNT] = {&stock_label_pm25, &stock_label_pm10, &stock_label_co2,
                                                            &stock_label_temp, &stock_label_rh};
  const stock_bitmap_t *l = label[m];
  blit(l, l->x + dx, l->y + dy);
}

void stockui_waiting(metric_t m, int phase, int dx, int dy) {
  static const uint8_t order[3] = {1, 2, 0};  // middle, right, left
  int active = order[(phase % 3 + 3) % 3];
  for (int i = 0; i < 3; i++) {
    int x = 61 + 15 * i + dx, y = 59 + dy;
    gfx_frame(x, y, 8, 8, LEVEL);
    gfx_fill(x + 3, y + 3, 2, 2, LEVEL);
    if (i == active) gfx_frame(x - 3, y - 3, 14, 14, LEVEL);
  }
  static const stock_bitmap_t *const label[METRIC_COUNT] = {&stock_label_pm25, &stock_label_pm10, &stock_label_co2,
                                                            &stock_label_temp, &stock_label_rh};
  const stock_bitmap_t *l = label[m];
  blit(l, l->x + dx, l->y + dy);
}

extern const stock_bitmap_t boot_logo;

void stockui_boot_logo(void) {
  blit(&boot_logo, boot_logo.x, boot_logo.y);
}

// The reading as large as the screen allows: drawn at the normal size off-screen, its digits
// (and % sign) scaled up to fill the width, or the height above the label, which stays at its
// normal size at the bottom. Any number font; the solid fonts are scaled with bilinear smoothing,
// classic digits are scaled as filled shapes and traced into two 1 px outlines.
#define BIG_TOP 2
#define BIG_LABEL_Y 112  // label rows 112..126
#define BIG_BOTTOM (BIG_LABEL_Y - 5)

static inline uint8_t fb_px(const uint8_t *fb, int x, int y) {
  return (fb[y * GFX_STRIDE + x / 2] >> ((x & 1) * 4)) & 0x0F;
}

void stockui_value_big(metric_t m, const char *s, int dx, int dy) {
  static uint8_t *tmp;
  if (!tmp) {
#ifdef ESP_PLATFORM
    tmp = heap_caps_malloc(GFX_BYTES, MALLOC_CAP_SPIRAM);
#endif
    if (!tmp) tmp = malloc(GFX_BYTES);
    if (!tmp) {
      stockui_value(m, s, dx, dy);
      return;
    }
  }
  uint8_t *dst = gfx_buffer();
  gfx_bind(tmp);
  gfx_clear();
  // Classic: filled digit shapes (level 15) and the % sign (ART_LEVEL); scaled, then traced into
  // fresh 1 px outlines, so the lines stay 1 px with clear gaps at any size.
  bool classic = !s_font;
  s_solid = classic;
  s_lv = classic ? ART_LEVEL : LEVEL;
  stockui_value(m, s, 0, 0);  // digits in rows 39..93, label from 110
  s_solid = false;
  s_lv = LEVEL;
  gfx_bind(dst);
  int x0 = GFX_W, x1 = -1, y0 = GFX_H, y1 = -1;
  for (int y = 0; y < 105; y++) {
    for (int x = 0; x < GFX_W; x++) {
      if (fb_px(tmp, x, y)) {
        if (x < x0) x0 = x;
        if (x > x1) x1 = x;
        if (y < y0) y0 = y;
        if (y > y1) y1 = y;
      }
    }
  }
  if (x1 >= 0) {
    int sw = x1 - x0 + 1, sh = y1 - y0 + 1;
    int bw = GFX_W - 6, bh = BIG_BOTTOM - BIG_TOP;  // 3 px margins: room for the 1 px orbit
    float k = (float)bw / sw;
    if ((float)bh / sh < k) k = (float)bh / sh;
    int dw = (int)(sw * k), dh = (int)(sh * k);
    int ox = (GFX_W - dw) / 2 + dx, oy = BIG_TOP + (bh - dh) / 2 + dy;
    // classic: distance (in px, chessboard) from each scaled filled pixel to the outside
    uint8_t *dist = NULL;
    if (classic) {
#ifdef ESP_PLATFORM
      dist = heap_caps_malloc((size_t)dw * dh, MALLOC_CAP_SPIRAM);
#endif
      if (!dist) dist = malloc((size_t)dw * dh);
    }
    if (dist) {
      for (int y = 0; y < dh; y++) {
        int sy = (int)((y + 0.5f) / k);
        for (int x = 0; x < dw; x++) {
          int sx = (int)((x + 0.5f) / k);
          dist[y * dw + x] = (sx < sw && sy < sh && fb_px(tmp, x0 + sx, y0 + sy) == LEVEL) ? 255 : 0;
        }
      }
#define D(x, y) (((x) < 0 || (y) < 0 || (x) >= dw || (y) >= dh) ? 0 : dist[(y) * dw + (x)])
      for (int y = 0; y < dh; y++) {  // forward pass
        for (int x = 0; x < dw; x++) {
          uint8_t *p = &dist[y * dw + x];
          if (!*p) continue;
          int v = D(x - 1, y);
          if (D(x - 1, y - 1) < v) v = D(x - 1, y - 1);
          if (D(x, y - 1) < v) v = D(x, y - 1);
          if (D(x + 1, y - 1) < v) v = D(x + 1, y - 1);
          if (v + 1 < *p) *p = v + 1;
        }
      }
      for (int y = dh - 1; y >= 0; y--) {  // backward pass
        for (int x = dw - 1; x >= 0; x--) {
          uint8_t *p = &dist[y * dw + x];
          if (!*p) continue;
          int v = D(x + 1, y);
          if (D(x + 1, y + 1) < v) v = D(x + 1, y + 1);
          if (D(x, y + 1) < v) v = D(x, y + 1);
          if (D(x - 1, y + 1) < v) v = D(x - 1, y + 1);
          if (v + 1 < *p) *p = v + 1;
        }
      }
#undef D
      int inner = 1 + (int)(3 * k + 0.5f);  // the second outline, its gap scaled with the digit
      for (int y = 0; y < dh; y++) {
        for (int x = 0; x < dw; x++) {
          uint8_t v = dist[y * dw + x];
          if (v == 1 || v == inner) gfx_pixel(ox + x, oy + y, LEVEL);
        }
      }
      free(dist);
    }
    for (int y = 0; y < dh; y++) {
      float fy = (y + 0.5f) / k - 0.5f;
      int iy = (int)(fy < 0 ? -1 : fy);
      float ty = fy - iy;
      for (int x = 0; x < dw; x++) {
        float fx = (x + 0.5f) / k - 0.5f;
        int ix = (int)(fx < 0 ? -1 : fx);
        float tx = fx - ix;
        float v = 0;
        for (int j = 0; j < 2; j++) {
          int sy = iy + j;
          if (sy < 0 || sy >= sh) continue;
          float wy = j ? ty : 1 - ty;
          for (int i = 0; i < 2; i++) {
            int sx = ix + i;
            if (sx < 0 || sx >= sw) continue;
            uint8_t p = fb_px(tmp, x0 + sx, y0 + sy);
            if (dist && p == LEVEL) continue;  // traced above
            if (classic && p) p = LEVEL;       // the % sign
            v += wy * (i ? tx : 1 - tx) * p;
          }
        }
        int lv = (int)(v + 0.5f);
        if (lv > 0) gfx_pixel(ox + x, oy + y, lv > 15 ? 15 : lv);
      }
    }
  }
  static const stock_bitmap_t *const label[METRIC_COUNT] = {&stock_label_pm25, &stock_label_pm10, &stock_label_co2,
                                                            &stock_label_temp, &stock_label_rh};
  const stock_bitmap_t *l = label[m];
  blit(l, l->x + dx, BIG_LABEL_Y + dy);
}

// A degree sign, 8 x 8, in the style of the digits: a square around a 2 x 2 dot in the classic font
// (like its ring digits, straight lines only), a solid 2 px ring in the others.
static void degree(int x, int top) {
  static const uint8_t ring[8] = {0x3c, 0x7e, 0xe7, 0xc3, 0xc3, 0xe7, 0x7e, 0x3c};
  static const uint8_t thin[8] = {0xff, 0x81, 0x81, 0x99, 0x99, 0x81, 0x81, 0xff};
  const uint8_t *r = s_font ? ring : thin;
  for (int y = 0; y < 8; y++) {
    for (int c = 0; c < 8; c++) {
      if (r[y] & (0x80 >> c)) gfx_pixel(x + c, top + y, LEVEL);
    }
  }
}

void stockui_clock(const char *time, const char *ampm, const char *date, int dx, int dy) {
  int w = gfx_text_width(&font_big, time), wa = ampm && ampm[0] ? gfx_text_width(&font_medium, ampm) + 4 : 0;
  int x = (GFX_W - w - wa) / 2 + dx;
  int base = 88 + dy;  // baseline of the time
  gfx_text(&font_big, x, base - font_big.ascent, time, LEVEL, GFX_LEFT);
  if (wa) gfx_text(&font_medium, x + w + 4, base - font_medium.ascent, ampm, LEVEL, GFX_LEFT);
  if (date && date[0]) gfx_text(&font_medium, GFX_W / 2 + dx, base + 24 - font_medium.ascent, date, LEVEL, GFX_CENTER);
}

void stockui_weather(int icon, const char *temp, const char *text, const gfx_font_t *text_font, int dx, int dy) {
  // icon on the left, vertically centred on the digits (rows 39..93)
  if (icon >= 0 && icon < WX_ICON_COUNT) {
    blit(weather_icons[icon], 6 + dx, STOCK_DIGIT_TOP + 4 + dy);
  }
  // the temperature and its degree sign centred in the rest (x 58..158)
  bool none = strcmp(temp, "-") == 0;
  int w = stockui_value_width(temp) + (none ? 0 : 3 + 8);
  int x = 108 - w / 2 + dx, top = STOCK_DIGIT_TOP + dy;
  x = number(temp, x, top);
  if (!none) degree(x + 3, top);
  // condition (and place) on the label row
  if (text && text[0]) {
    gfx_text(text_font, 80 + dx, 108 + dy, text, LEVEL, GFX_CENTER);
  }
}

// Status bar icons: one set, all 11 rows tall on rows ICON_Y.., 1 px lines in 45 degree steps
// (clean on the 1-bit panel). Wi-Fi on the left with the Bluetooth rune after it; the battery
// on the right with the charging bolt before it.
#define ICON_Y 5
#define ICON_H 11
#define WIFI_X 6
#define BT_X 25
#define BAT_W 20  // body 18 + 2 px tip
#define BAT_X (GFX_W - 6 - BAT_W)
#define BOLT_X (BAT_X - 10)

static void icon(const char *const rows[ICON_H], int x0, char upto) {
  // draws the cells marked '#' (or, for Wi-Fi, the parts up to `upto`: d dot, i, m, o arcs)
  for (int y = 0; y < ICON_H; y++) {
    for (int x = 0; rows[y][x]; x++) {
      char c = rows[y][x];
      if (c == '#' || (c != '.' && c <= upto)) gfx_fill(x0 + x, ICON_Y + y, 1, 1, LEVEL);
    }
  }
}

static const char *const WIFI_ICON[ICON_H] = {  // levels: d dot < i inner < m middle < o outer
    "...ooooooooo...", "..o.........o..", ".o...........o.", "o....mmmmm....o",
    "....m.....m....", "...m.......m...", "..m...iii...m..", ".....i...i.....",
    "....i.....i....", "......ddd......", "......ddd......"};
static const char *const BT_ICON[ICON_H] = {
    "...#..", "...##.", "...#.#", "#..##.", ".#.#..", "..##..",
    ".#.#..", "#..##.", "...#.#", "...##.", "...#.."};
static const char *const BOLT_ICON[ICON_H] = {
    "....##", "...##.", "..##..", ".##...", "##....", "######",
    "....##", "...##.", "..##..", ".##...", "##...."};

static void battery(int pct) {
  const int bw = BAT_W - 2;  // body
  gfx_frame(BAT_X, ICON_Y, bw, ICON_H, LEVEL);
  gfx_fill(BAT_X + bw, ICON_Y + 3, 2, ICON_H - 6, LEVEL);  // tip
  if (pct > 100) pct = 100;
  int fill = pct >= 95 ? bw - 4 : (pct * (bw - 4) + 50) / 100;
  if (fill > 0) gfx_fill(BAT_X + 2, ICON_Y + 2, fill, ICON_H - 4, LEVEL);
}

void stockui_header(const stockui_header_t *h) {
  if (h->wifi > 0) {
    static const char upto[5] = {0, 'd', 'i', 'm', 'o'};  // 1: the dot ... 4: all three arcs
    icon(WIFI_ICON, WIFI_X, upto[h->wifi > 4 ? 4 : h->wifi]);
  }
  if (h->bt) {
    icon(BT_ICON, BT_X, 0);
  }
  for (int i = 0; i < h->pages; i++) {
    // stock's five dots; a sixth (the weather page) keeps the row centred
    int x = STOCK_DOTS_X0 - (h->pages - 5) * STOCK_DOTS_PITCH / 2 + i * STOCK_DOTS_PITCH;
    if (i == h->page) {
      gfx_frame(x - 1, STOCK_DOTS_Y - 1, 4, 4, LEVEL);
    } else {
      gfx_fill(x, STOCK_DOTS_Y, 2, 2, LEVEL);
    }
  }
  if (h->usb) {
    icon(BOLT_ICON, BOLT_X, 0);
  }
  battery(h->battery);
}
