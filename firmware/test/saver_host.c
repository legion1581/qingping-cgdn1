// Host: renders screensaver frames with components/saver for the web page previews.
//   saver_host STYLE FRAMES STEPS_PER_FRAME FONT OUT.raw [SKIP_STEPS]
// STYLE 100 / 101: the Carousel / Tiles theme (pages sliding / tiles turning, 50 ms a frame,
// FRAMES ignored).
// OUT.raw = FRAMES framebuffers (gfx.h layout) back to back. Sample readings as on a desk.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx.h"
#include "saver.h"
#include "stockui.h"
#include "tiles.h"

#define BODY_Y 21  // ui.c: the rows that move on a page change
#define REST 24    // frames a page / the tiles stand still
#define MOVE 7     // frames of a page move (~300 ms at 50 ms)
#define TILES_MOVE 9  // frames of a tiles turn (~420 ms)

static float ease(float u) {  // ui.c: ease-in-out cubic
  return u < 0.5f ? 4 * u * u * u : 1 - (2 - 2 * u) * (2 - 2 * u) * (2 - 2 * u) / 2;
}

static void header(int page, int pages) {
  stockui_header_t h = {.wifi = 4, .bt = true, .usb = true, .battery = 100, .page = page, .pages = pages};
  stockui_header(&h);
}

static void page(uint8_t *fb, int m, const saver_data_t *d) {
  gfx_bind(fb);
  gfx_clear();
  header(m, METRIC_COUNT);
  stockui_value((metric_t)m, d->text[m], 0, 0);
}

static int theme(int which, FILE *f, const saver_data_t *d) {
  static uint8_t fb[GFX_BYTES], a[GFX_BYTES], b[GFX_BYTES];
  int n = 0;
  for (int k = 0; k < METRIC_COUNT; k++) {
    int move = which == 100 ? MOVE : TILES_MOVE;
    for (int i = 0; i < REST + move; i++, n++) {
      // pages ease the whole move; the tiles get linear progress (each tile eases its own part)
      float v = (float)(i - REST + 1) / move, u = i < REST ? 0.0f : which == 100 ? ease(v) : v;
      if (which == 100) {  // the next page slides in from the right, the header stays
        page(a, k, d);
        page(b, (k + 1) % METRIC_COUNT, d);
        int off = (int)(u * GFX_W + 0.5f) & ~1, ob = off / 2;
        for (int y = 0; y < GFX_H; y++) {
          uint8_t *dst = fb + y * GFX_STRIDE;
          if (y < BODY_Y) { memcpy(dst, (u < 0.5f ? a : b) + y * GFX_STRIDE, GFX_STRIDE); continue; }
          memcpy(dst, a + y * GFX_STRIDE + ob, GFX_STRIDE - ob);
          memcpy(dst + GFX_STRIDE - ob, b + y * GFX_STRIDE, ob);
        }
      } else {
        tiles_data_t td = {.temp_f = d->temp_f};
        for (int m = 0; m < METRIC_COUNT; m++) td.text[m] = d->text[m];
        gfx_bind(fb);
        gfx_clear();
        header(0, 0);
        tiles_draw(&td, (METRIC_CO2 + k) % METRIC_COUNT, i < REST ? 0 : 1, u);
      }
      fwrite(fb, 1, sizeof(fb), f);
    }
  }
  return n;
}

int main(int argc, char **argv) {
  if (argc < 6) {
    fprintf(stderr, "usage: %s STYLE FRAMES STEPS_PER_FRAME FONT OUT.raw\n", argv[0]);
    return 2;
  }
  int style = atoi(argv[1]), frames = atoi(argv[2]), steps = atoi(argv[3]);
  stockui_set_font(atoi(argv[4]));
  FILE *f = fopen(argv[5], "wb");
  if (!f) return 1;
  saver_data_t d = {.text = {"6", "8", "728", "23.8", "44"}, .temp_f = false,
                    .clock_time = "14:05", .clock_ampm = "", .clock_date = "Tue 22 Dec"};
  if (style >= 100) {
    int n = theme(style, f, &d);
    fclose(f);
    printf("theme %d: %d frames, 50 ms each\n", style, n);
    return 0;
  }
  static uint8_t fb[GFX_BYTES];
  saver_begin(style, 2, 12345);
  for (int s = argc > 6 ? atoi(argv[6]) : 0; s > 0; s--) saver_tick(&d);
  for (int i = 0; i < frames; i++) {
    gfx_bind(fb);
    gfx_clear();
    saver_draw(&d);
    fwrite(fb, 1, sizeof(fb), f);
    for (int s = 0; s < steps; s++) saver_tick(&d);
  }
  fclose(f);
  printf("%s: %d frames, %d ms each\n", saver_name(style), frames, steps * saver_period_ms());
  return 0;
}
