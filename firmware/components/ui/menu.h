// The settings menu on the screen, driven by the touch strip: the ends move the selection
// (right end = down, left end = up), a tap in the middle switches a toggle, steps a choice or opens a list, a
// long press in the middle goes back. Settings change and save at once (settings_save) and
// apply as the web page applies them. Also the Settings page of the carousel.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { MENU_NEXT, MENU_PREV, MENU_OK, MENU_BACK } menu_key_t;
typedef enum { MENU_STAY, MENU_CLOSED, MENU_WIFI_SETUP, MENU_RESTART, MENU_GAME, MENU_GAME_BALL, MENU_GAME_ROAD, MENU_GAME_SKY, MENU_GAME_STAR, MENU_HK_QR } menu_result_t;

// Buffers (GFX_BYTES each) for the animations and the function that puts a frame on the panel.
void menu_init(uint8_t *a, uint8_t *b, uint8_t *frame, void (*show)(const uint8_t *fb));
// Starts at the main list.
void menu_open(void);
// Handles a key (plays its animation); MENU_CLOSED and the others: the menu is done.
menu_result_t menu_key(menu_key_t k);
// What closing now should do: MENU_RESTART when a setting that needs one changed.
menu_result_t menu_close(void);
// Draws the menu as it stands into the bound (cleared) buffer.
void menu_draw(void);
// Slides from one full screen to another (dir +1: `to` comes in from the right).
void menu_slide(const uint8_t *from, const uint8_t *to, int dir);
// The Settings page of the carousel (gear and label), offset like the other pages.
void menu_page(int dx, int dy);
