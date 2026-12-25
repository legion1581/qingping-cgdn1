// Screensavers. Pure C on top of gfx.h and stockui.h (compiled for the host as well, to draw
// the previews on the web page: tools/gen_saver_previews.sh).
//
//   0 Bounce   stock 4.8.5: the page's reading drifts, header hidden (measured motion)
//   1 Cycle    as Bounce, but shows every reading in turn (5 s each)
//   2 (was Overview until 0.2.37: the tiles theme shows all readings; a stored 2 = Bounce)
//   3 Stars    a star field flying towards you
//   4 Still    the reading centred, header hidden, a 1 px step once a minute
//   5 Clock    time and date, a 1 px step once a minute
//
// Every style moves the picture, at least by a pixel a minute, so no pixel stays lit for long
// (OLED wear). Before 0.2.20 style 4 was Life and 5 Still (settings maps the stored value).
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "levels.h"

#define SAVER_STYLES 6
#define SAVER_REMOVED 2  // no longer offered

typedef struct {
  const char *text[METRIC_COUNT];  // each reading as its page shows it ("-" = none)
  bool temp_f;
  const char *clock_time;  // "14:05" / "2:05" ("--:--" while the clock is not set)
  const char *clock_ampm;  // "PM" in 12-hour mode, else ""
  const char *clock_date;  // "Tue 22 Dec"
} saver_data_t;

const char *saver_name(int style);
// Starts `style` (out of range = 0) from page `page`; seed for the random styles.
void saver_begin(int style, int page, uint32_t seed);
int saver_style(void);
// How often saver_tick() should run.
int saver_period_ms(void);
// One step of motion.
void saver_tick(const saver_data_t *d);
// Draws the current step into the bound (cleared) gfx buffer. The number font is whatever
// stockui_set_font() last chose.
void saver_draw(const saver_data_t *d);
