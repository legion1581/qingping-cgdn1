// Host: renders screensaver frames with components/saver for the web page previews.
//   saver_host STYLE FRAMES STEPS_PER_FRAME FONT OUT.raw [SKIP_STEPS]
// OUT.raw = FRAMES framebuffers (gfx.h layout) back to back. Sample readings as on a desk.
#include <stdio.h>
#include <stdlib.h>
#include "gfx.h"
#include "saver.h"
#include "stockui.h"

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
