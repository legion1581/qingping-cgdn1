// The classic sensor screen: the stock 4.8.5 layout (sizes and positions measured from it) with
// our own artwork from tools/gen_ui_assets.py. Pure C on top of gfx.h.
//
// Layout (all measured): digits 31 x 55 at rows 39..93; glyph gap 6 px, 12 px beside a "1"
// (a narrow 10 px glyph), 6 px around the decimal point; the number starts at
// x = 80 - floor(w'/2) - 1, w' = its width without the gap after the decimal point; "%" follows
// the digits and is not centred with them. Page labels / icons at rows 110..124.
#pragma once

#include <stdbool.h>
#include "gfx.h"
#include "levels.h"

typedef struct {
  int wifi;        // 0 hidden, 1..4 arcs shown (4 = full icon)
  bool bt;         // Bluetooth rune right of the Wi-Fi icon (Home Assistant is using the proxy)
  bool usb;        // charge bolt (stock shows it whenever USB is present)
  int battery;     // 0..100 %
  int page, pages; // page indicator
} stockui_header_t;

void stockui_header(const stockui_header_t *h);

// Draws the number `text` ("1234", "21.8", "-" for no reading) with its label for metric m,
// offset by (dx, dy) from the stock position (the screensaver moves it). For METRIC_RH a "%"
// follows the digits.
void stockui_value(metric_t m, const char *text, int dx, int dy);
// No reading yet, as stock: three small squares with a frame stepping across them (phase
// counts up; stock steps every ~0.43 s), above the page label.
void stockui_waiting(metric_t m, int phase, int dx, int dy);
// The boot logo, full screen.
void stockui_boot_logo(void);
// Unpacks the digit fonts, icons and logo (stored deflated) into PSRAM; call before drawing.
bool stockui_assets_unpack(void);

// The weather page body: icon (weather_icons.h, -1 none) on the left, the temperature `temp`
// ("12", "-3", "-" for none) with a degree sign, and `text` (condition, place) in text_font on
// the label row; offset by (dx, dy).
// Time (font_big), optional AM/PM after it, the date below; dy moves it all (0 = under the header).
void stockui_clock(const char *time, const char *ampm, const char *date, int dx, int dy);
void stockui_weather(int icon, const char *temp, const char *text, const gfx_font_t *text_font, int dx, int dy);

// Width of the number (as centred), for the screensaver's travel range.
int stockui_value_width(const char *text);
// The reading scaled up to fill the screen, its label small underneath (the Still screensaver).
void stockui_value_big(metric_t m, const char *text, int dx, int dy);

// Number font: 0 = stock (thin outlines), 1..DIGIT_FONT_COUNT = digit_fonts.h (solid).
void stockui_set_font(int font);
