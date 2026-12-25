// History on the screen: a long press in the middle of a reading's page shows its last 24 hours
// (a tap in the middle: 7 days) from the stored hourly history. The ends switch to the reading
// on either side (right end = next, the page order); a long press, or a minute untouched, goes
// back.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "games.h"  // ui_updating()
#include "levels.h"

// now_value: the reading now (false: none yet), for the title.
void hist_view(QueueHandle_t touch_q, uint8_t *fb, void (*show)(const uint8_t *fb), metric_t m,
               bool (*now_value)(metric_t m, float *v));
