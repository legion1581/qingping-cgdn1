#include "gfx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "vfont.h"

static uint8_t *s_fb;
static int s_x0, s_y0, s_x1 = GFX_W, s_y1 = GFX_H;  // clip rectangle, end exclusive

void gfx_clip(int x, int y, int w, int h) {
  s_x0 = x < 0 ? 0 : x;
  s_y0 = y < 0 ? 0 : y;
  s_x1 = x + w > GFX_W ? GFX_W : x + w;
  s_y1 = y + h > GFX_H ? GFX_H : y + h;
}

static bool s_cut;  // gfx_text clears its pixels instead (dark text on a lit bar)

void gfx_cut(bool on) {
  s_cut = on;
}

void gfx_noclip(void) {
  s_x0 = s_y0 = 0;
  s_x1 = GFX_W;
  s_y1 = GFX_H;
}

void gfx_bind(uint8_t *fb) {
  s_fb = fb;
}

uint8_t *gfx_buffer(void) {
  return s_fb;
}

void gfx_clear(void) {
  memset(s_fb, 0, GFX_BYTES);
}

static inline uint8_t get_px(int x, int y) {
  uint8_t b = s_fb[y * GFX_STRIDE + x / 2];
  return (x & 1) ? (b >> 4) : (b & 0x0F);
}

void gfx_pixel(int x, int y, uint8_t level) {
  if (x < s_x0 || x >= s_x1 || y < s_y0 || y >= s_y1) {
    return;
  }
  uint8_t *b = &s_fb[y * GFX_STRIDE + x / 2];
  int shift = (x & 1) * 4;
  *b = (uint8_t)((*b & ~(0x0F << shift)) | ((level & 0x0F) << shift));
}

void gfx_fill(int x, int y, int w, int h, uint8_t level) {
  // clipped, then whole bytes (two pixels) with memset and the odd pixel at either end alone
  int x0 = x < s_x0 ? s_x0 : x, x1 = x + w > s_x1 ? s_x1 : x + w;
  int y0 = y < s_y0 ? s_y0 : y, y1 = y + h > s_y1 ? s_y1 : y + h;
  if (x0 >= x1 || y0 >= y1) {
    return;
  }
  const uint8_t pair = (uint8_t)((level & 0x0F) | (level << 4));
  for (int j = y0; j < y1; j++) {
    int a = x0, b = x1;
    if (a & 1) gfx_pixel(a++, j, level);
    if (b & 1) gfx_pixel(--b, j, level);
    if (b > a) memset(&s_fb[j * GFX_STRIDE + a / 2], pair, (size_t)(b - a) / 2);
  }
}

void gfx_hline(int x, int y, int w, uint8_t level) {
  gfx_fill(x, y, w, 1, level);
}

void gfx_frame(int x, int y, int w, int h, uint8_t level) {
  gfx_fill(x, y, w, 1, level);
  gfx_fill(x, y + h - 1, w, 1, level);
  gfx_fill(x, y, 1, h, level);
  gfx_fill(x + w - 1, y, 1, h, level);
}

static const gfx_glyph_t *glyph(const gfx_font_t *f, char c) {
  unsigned char u = (unsigned char)c;
  if (u < f->first || u > f->last) {
    return NULL;
  }
  return &f->glyphs[u - f->first];
}

int gfx_text_width(const gfx_font_t *f, const char *s) {
  int w = 0;
  for (; *s; s++) {
    const gfx_glyph_t *g = glyph(f, *s);
    if (g) {
      w += g->adv;
    }
  }
  return w;
}

int gfx_text(const gfx_font_t *f, int x, int y, const char *s, uint8_t level, gfx_align_t align) {
  int w = gfx_text_width(f, s);
  if (align == GFX_CENTER) {
    x -= w / 2;
  } else if (align == GFX_RIGHT) {
    x -= w;
  }
  for (; *s; s++) {
    const gfx_glyph_t *g = glyph(f, *s);
    if (!g) {
      continue;
    }
    const uint8_t *bm = f->bitmap + g->off;
    int stride = (g->w + 1) / 2;
    for (int gy = 0; gy < g->h; gy++) {
      for (int gx = 0; gx < g->w; gx++) {
        uint8_t cov = (bm[gy * stride + gx / 2] >> ((gx & 1) * 4)) & 0x0F;
        if (!cov) {
          continue;
        }
        int px = x + g->x + gx, py = y + g->y + gy;
        if (px < s_x0 || px >= s_x1 || py < s_y0 || py >= s_y1) {
          continue;
        }
        if (s_cut) {
          if (cov >= 8) gfx_pixel(px, py, 0);
          continue;
        }
        uint8_t v = (uint8_t)((cov * level + 7) / 15);
        if (v > get_px(px, py)) {
          gfx_pixel(px, py, v);
        }
      }
    }
    x += g->adv;
  }
  return w;
}

// ---- scalable pixel font (vfont.h) ----

static const vfont_glyph_t *vglyph(unsigned char c) {
  if (c >= 0x20 && c <= 0x7E) return &vfont_glyphs[c - 0x20];
  if (c == 0xB0) return &vfont_glyphs[VFONT_COUNT - 1];
  return NULL;
}

// Gap after a glyph: 1 px at scale 1, k + 1 from scale 2 (as pixel_font.font), linear between.
static float vgap(float k) {
  return k <= 1.0f ? 1.0f : k < 2.0f ? 1.0f + 2.0f * (k - 1.0f) : k + 1.0f;
}

static int vglyph_w(const vfont_glyph_t *g, float k, int stroke) {
  if (k <= 1.0f) stroke = 1;
  return (int)lroundf((g->w - 1) * k) + stroke;
}

static void vline(int x0, int y0, int x1, int y1, uint8_t level) {
  int dx = abs(x1 - x0), dy = -abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  for (;;) {
    gfx_pixel(x0, y0, level);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * err;
    if (e2 >= dy) { err += dy; x0 += sx; }
    if (e2 <= dx) { err += dx; y0 += sy; }
  }
}

int gfx_vtext_width(float k, int stroke, const char *s) {
  float x = 0.0f, last_gap = 0.0f;
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    const vfont_glyph_t *g = vglyph(*p);
    if (!g) continue;
    last_gap = vgap(k);
    x += (g->n ? (float)vglyph_w(g, k, stroke) : 3.0f * k) + last_gap;  // a space: 4k with its gap
  }
  return (int)lroundf(x - last_gap);
}

int gfx_vtext(float x, float top, float k, int stroke, const char *s, uint8_t level, gfx_align_t align) {
  if (k < 1.0f) k = 1.0f;
  int w = gfx_vtext_width(k, stroke, s);
  float pen = align == GFX_RIGHT ? x - w : align == GFX_CENTER ? x - w / 2.0f : x;
  int st = k <= 1.0f ? 1 : stroke, oy = (int)lroundf(top);
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    const vfont_glyph_t *g = vglyph(*p);
    if (!g) continue;
    int ox = (int)lroundf(pen), gw = vglyph_w(g, k, stroke);
    for (int i = 0; i < g->n; i++) {
      const uint8_t *t = &vfont_strokes[(g->first + i) * 3];
      int x0 = ox + (int)lroundf((t[1] >> 4) * k), y0 = oy + (int)lroundf((t[1] & 15) * k);
      int x1 = ox + (int)lroundf((t[2] >> 4) * k), y1 = oy + (int)lroundf((t[2] & 15) * k);
      if (t[0] == 0) {  // bar from one grid point to the other, `st` px thick
        gfx_fill(x0, y0, x1 - x0 + st, y1 - y0 + st, level);
      } else if (t[0] == 1) {
        for (int j = 0; j < st; j++) vline(x0 + j, y0, x1 + j, y1, level);
      } else {  // a dot: k x k (with thick strokes at least stroke + 1, sitting on the
        // baseline), no wider than the glyph's cell, as the bitmap fonts crop it
        int d = (int)lroundf(k);
        if (st > 1 && d < st + 1) d = st + 1;
        int dw = d < ox + gw - x0 ? d : ox + gw - x0;
        gfx_fill(x0, st == 1 ? y0 : y0 + st - d, dw, d, level);
      }
    }
    pen += (g->n ? (float)vglyph_w(g, k, stroke) : 3.0f * k) + vgap(k);
  }
  return w;
}
