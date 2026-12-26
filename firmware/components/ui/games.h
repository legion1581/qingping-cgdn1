// Games on the screen, started from the settings menu (Games). Each runs in the ui task until
// the player leaves (a long press in the middle while no round is on) or nothing touches the
// strip for a minute, then returns.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

// True while a firmware update installs (ui.c): a game then steps aside for the update screen.
bool ui_updating(void);

// Robo Run: a robot runs along the ground; a touch anywhere jumps (hold for a higher jump) over
// crates and under drones. It speeds up as it goes; the best score is kept.
void game_run(QueueHandle_t touch_q, uint8_t *fb, void (*show)(const uint8_t *fb));
int game_run_best(void);

// Bounce Ball: knock out a wall of bricks with a ball; the paddle at the bottom follows the
// finger along the strip. Three balls; each cleared wall brings a faster one.
void game_ball(QueueHandle_t touch_q, uint8_t *fb, void (*show)(const uint8_t *fb));
int game_ball_best(void);

// Highway: drive down a four-lane road; your car follows the finger along the strip and weaves
// through slower traffic. It speeds up as you go; one crash ends the run; the best is kept.
void game_road(QueueHandle_t touch_q, uint8_t *fb, void (*show)(const uint8_t *fb));
int game_road_best(void);

// Sky Hop: a drone flies through the gaps between towers; a finger landing on the strip gives
// it a lift. Gaps narrow as you go; a tower or the ground ends the run; the best is kept.
void game_sky(QueueHandle_t touch_q, uint8_t *fb, void (*show)(const uint8_t *fb));
int game_sky_best(void);

// Star Guard: a ship at the bottom fires on its own and follows the finger along the strip;
// rocks drift down and break into smaller ones when shot. Three ships; the best is kept.
void game_star(QueueHandle_t touch_q, uint8_t *fb, void (*show)(const uint8_t *fb));
int game_star_best(void);
