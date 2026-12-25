// CGDN1 OLED, 160 x 128, on SPI2 (HSPI): SCLK 5, MOSI 4, DC 2, RST 22, CS 15 held low.
//
// Two factory panels, picked by lcd_id from the factory record:
//   lcd_id 1  4-bit grey, 8 MHz. Command 00 10 (column 0), then 128 columns of 80 bytes;
//             column c is frame row c, two pixels per byte, low nibble first.
//   other     1-bit, 2 MHz. Per page: B0 <page> 00 11, then 128 bytes; page p holds
//             frame x 8p..8p+7 (bit 0 first), byte 127 - y holds frame row y.
// Both streams as the stock firmware sends them (noxend/qingping-cgdn1, nemethhh/
// esphome-qingping-cgdn1, both verified on hardware for lcd_id 1).
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t oled_init(uint8_t lcd_id);
// SPI clock in MHz (0 = the panel's default: 1-bit 2 MHz as stock, grey 8 MHz). Live.
void oled_set_clock_mhz(int mhz);
void oled_show(const uint8_t *fb);  // a gfx.h framebuffer
void oled_set_on(bool on);
void oled_set_contrast(uint8_t c);
