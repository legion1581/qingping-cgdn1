// 160 x 128 framebuffer, 4-bit grey (0 = off, 15 = full), two pixels per byte, low nibble
// = even x, row-major. Landscape as the user sees the device. Pure C, no ESP-IDF include,
// so it can be compiled for host tests.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GFX_W 160
#define GFX_H 128
#define GFX_STRIDE (GFX_W / 2)
#define GFX_BYTES (GFX_STRIDE * GFX_H)

typedef struct {
  uint32_t off;  // into the font bitmap
  uint8_t w, h;
  int8_t x, y;   // offset of the bitmap from the pen position / line top
  uint8_t adv;
} gfx_glyph_t;

typedef struct {
  const uint8_t *bitmap;
  const gfx_glyph_t *glyphs;
  uint8_t first, last;
  uint8_t line_h, ascent;
} gfx_font_t;

typedef enum { GFX_LEFT, GFX_CENTER, GFX_RIGHT } gfx_align_t;

void gfx_bind(uint8_t *fb);  // the buffer every call below draws into
uint8_t *gfx_buffer(void);
void gfx_clear(void);
void gfx_pixel(int x, int y, uint8_t level);
// Limits every call below to the rectangle (clipped to the screen); gfx_noclip() lifts it.
void gfx_clip(int x, int y, int w, int h);
void gfx_noclip(void);
// Text cut out of what is under it (cleared pixels) instead of drawn; off by default.
void gfx_cut(bool on);
void gfx_fill(int x, int y, int w, int h, uint8_t level);
void gfx_frame(int x, int y, int w, int h, uint8_t level);
void gfx_hline(int x, int y, int w, uint8_t level);
// Draws `s` with its line top at y; returns the width in pixels.
int gfx_text(const gfx_font_t *f, int x, int y, const char *s, uint8_t level, gfx_align_t align);
int gfx_text_width(const gfx_font_t *f, const char *s);

// The screen font drawn from its strokes at any scale k >= 1 (1 = font_small, 2 = font_medium;
// font_ov = 3 and font_ov_big = 5 with 2 px strokes), so text can grow smoothly. `top` is the
// row of the capitals' top, x the left (GFX_LEFT) or right (GFX_RIGHT) ink edge. Returns the
// ink width in pixels.
int gfx_vtext(float x, float top, float k, int stroke, const char *s, uint8_t level, gfx_align_t align);
int gfx_vtext_width(float k, int stroke, const char *s);

// Unpacks the fonts' bitmaps (stored deflated) into PSRAM; call before any text is drawn.
bool gfx_assets_unpack(void);
