// Games on the screen, started from the settings menu (Games). Each runs in the ui task until
// the player leaves (a long press in the middle while no round is on) or nothing touches the
// strip for a minute, then returns.
#pragma once

#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

// Robo Run: a robot runs along the ground; a touch anywhere jumps (hold for a higher jump) over
// crates and under drones. It speeds up as it goes; the best score is kept.
void game_run(QueueHandle_t touch_q, uint8_t *fb, void (*show)(const uint8_t *fb));
int game_run_best(void);
