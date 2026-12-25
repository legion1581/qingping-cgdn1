// Tiles screen: the five readings on one screen, like the Air Monitor 2's air page. One big
// tile (the selected reading) above a 2 x 2 grid of small ones. Rotating moves every tile one
// slot along a loop, clockwise for "next" (top-left -> big -> top-right -> bottom-right ->
// bottom-left -> top-left), the reverse for "previous"; a tile grows or shrinks smoothly.
// Pure C on gfx (host-compilable for previews and tests).
#pragma once

#include <stdbool.h>
#include "levels.h"

#define TILES_TOP 22  // first row the tiles use (the status bar is above)

typedef struct {
  const char *text[METRIC_COUNT];  // readings as the pages show them ("-" = none yet)
  bool temp_f;
  float full;  // 0: below the status bar (from TILES_TOP), 1: the whole screen; between: sliding
} tiles_data_t;

// Draws the tiles with metric `sel` in the big tile. While rotating, `dir` is +1 (next: the
// following reading comes into the big tile) or -1, and `u` the progress 0..1, linear: each
// tile eases its own move inside the turn. dir 0 draws them at rest.
void tiles_draw(const tiles_data_t *d, int sel, int dir, float u);
