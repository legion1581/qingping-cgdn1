// Screen, touch, button and status light:
//   - pages on a strip (stock's carousel): the tiles (all five readings), then temperature,
//     humidity, CO2, PM2.5 and PM10 in stock's layout with our own artwork (components/stockui),
//     the weather and clock pages if on, and Settings last. A moving finger drags the strip
//     and it stops when the finger stops (finger toward the left end = next page); on release a
//     flick goes on to the neighbour, otherwise it settles on the nearest page. A tap at an end
//     changes page (left end = next, right end = previous, both wrap);
//   - Settings: a tap in the middle there (or a long press in the middle anywhere) opens the
//     settings menu (menu.c), worked with the strip: right end down, left end up, the middle selects;
//   - the status bar slides away after SB_HIDE_MS without a touch, so the page has the whole
//     screen; a touch brings it back;
//   - status light in the stock level colour of the reading shown (components/levels);
//   - after `screensaver_s` idle (switch `saver_on`) a screensaver (components/saver); any touch
//     ends it;
//   - on battery the display goes off after `display_off_s` idle.
// Firmware update (web page or network push): stock's update screen (arrow, bar in 10 % steps)
// with the status light cycling through the rainbow, until the device restarts or the upload
// fails. Wi-Fi setup mode starts from Settings -> Network -> Wi-Fi setup.
#include "ui.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "btproxy.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "fonts.h"
#include "freertos/task.h"
#include "gfx.h"
#include "esp_system.h"
#include "hk.h"
#include "games.h"
#include "wifiui.h"
#include "histui.h"
#include "trend.h"
#include "menu.h"
#include "levels.h"
#include "net.h"
#include "esp_random.h"
#include "saver.h"
#include "oled.h"
#include "sensors.h"
#include "settings.h"
#include "stock_assets.h"
#include "stockui.h"
#include "tiles.h"
#include "touch.h"
#include "weather.h"

static const char *TAG = "ui";

#define BUTTON_CLICK_MAX_MS 1000
#define BUTTON_OFF_MS 2000
#define REFRESH_MS 500
#define SPLASH_MIN_MS 2000  // the boot logo stays at least this long
#define BODY_Y 21  // rows from here down move on a page change; the header stays (stock: rows 39-124; the tiles start at 22)
#define MENU_MS 30000          // the menu closes after this long without a touch
#define SB_HIDE_MS 30000       // the status bar hides after this long without a touch
#define NIGHT_DIM 8            // night mode: screen contrast and the light at an eighth
#define NIGHT_SHOW_MS 30000    // night mode "screen off": a touch shows it this long
#define ROTATE_PAUSE_MS 60000  // auto-rotate waits this long after a touch

typedef enum { OVL_NONE, OVL_MENU } overlay_t;

// Screen buffers (10 KB each) live in PSRAM: the panel is fed by the CPU, not DMA (oled.c),
// and internal RAM is kept for Wi-Fi, Bluetooth and task stacks. ui_buffers() allocates them.
static uint8_t *s_fb;  // what the panel shows
static uint8_t *s_page_a, *s_page_b, *s_page_c;  // a: current page, b: next, c: previous
static uint8_t *s_frame;                       // one frame of the page strip

static uint8_t *fb_alloc(void) {
  uint8_t *p = heap_caps_calloc(1, GFX_BYTES, MALLOC_CAP_SPIRAM);
  if (!p) p = calloc(1, GFX_BYTES);
  assert(p);
  return p;
}

static void ui_buffers(void) {
  if (s_fb) return;
  // The artwork is stored deflated; it goes into PSRAM before anything is drawn.
  if (!gfx_assets_unpack() || !stockui_assets_unpack()) ESP_LOGE(TAG, "artwork did not unpack");
  s_fb = fb_alloc();
  s_page_a = fb_alloc();
  s_page_b = fb_alloc();
  s_page_c = fb_alloc();
  s_frame = fb_alloc();
}

static int s_page = METRIC_COUNT + 2;  // page id: metric_t, PAGE_WEATHER, PAGE_CLOCK, PAGE_TILES, PAGE_SETTINGS
#define PAGE_WEATHER METRIC_COUNT
#define PAGE_CLOCK (METRIC_COUNT + 1)
#define PAGE_TILES (METRIC_COUNT + 2)     // the five readings on one screen
#define PAGE_SETTINGS (METRIC_COUNT + 3)  // opens the menu
#define PAGES_MAX (METRIC_COUNT + 4)

static metric_t tile_big(void) {
  uint8_t m = settings()->tile_big;
  return m < METRIC_COUNT ? (metric_t)m : METRIC_CO2;
}

// The pages shown, in order; returns the count.
static int page_list(int *ids) {
  static const uint8_t ORDER[] = {METRIC_TEMP, METRIC_RH, METRIC_CO2, METRIC_PM25, METRIC_PM10};
  int n = 0;
  ids[n++] = PAGE_TILES;
  for (int i = 0; i < METRIC_COUNT; i++) ids[n++] = ORDER[i];
  if (settings()->weather_on) ids[n++] = PAGE_WEATHER;
  if (settings()->clock_page) ids[n++] = PAGE_CLOCK;
  ids[n++] = PAGE_SETTINGS;
  return n;
}

static int n_pages(void) {
  int ids[PAGES_MAX];
  return page_list(ids);
}

// Position of page id p in the list, -1 if it is not shown (switched off).
static int page_index(int p) {
  int ids[PAGES_MAX], n = page_list(ids);
  for (int i = 0; i < n; i++) {
    if (ids[i] == p) return i;
  }
  return -1;
}

// The first page shown (where a switched-off page falls back to).
static int first_page(void) {
  int ids[PAGES_MAX];
  page_list(ids);
  return ids[0];
}

// The page shown was switched off: back to the first (the tiles).
static void fix_page(void) {
  if (page_index(s_page) < 0) s_page = first_page();
}

// The metric the light and the screensaver follow on page p (the others: the big tile's).
static metric_t page_metric(int p) {
  return p < METRIC_COUNT ? (metric_t)p : tile_big();
}
static bool s_display_on = true;
static bool s_night;      // night mode is in effect now
static bool s_night_off;  // the screen was switched off by night mode
static bool s_saver;
static overlay_t s_overlay;
static int64_t s_overlay_until;
static int64_t s_last_input;
// Full screen: 0 with the status bar, 1 with it hidden; between while it slides away
// or back. The bar slides up off the screen, a Carousel page moves up by FULL_LIFT to the middle
// of the whole screen and the tiles stretch over it.
static float s_full;
#define FULL_LIFT 15   // the Carousel body (digits rows 39..93, label to ~118) centred on 128 rows
#define FULL_MS 320    // a whole slide
static uint8_t s_contrast;
static volatile int s_identify;  // LED blinks left for HomeKit identify
static volatile uint32_t s_loops;  // ui_run iterations (every 20 ms or less)
static volatile int s_ota = -1;   // firmware update progress 0..100, -1 = none
static int s_ota_shown = -1;

static volatile bool s_saver_req;  // the web page's "Try it"

static int64_t now_ms(void) {
  return esp_timer_get_time() / 1000;
}

// --------------------------------------------------------------------------- values

static void value_text(metric_t m, const sensors_t *d, char *out, size_t n) {
  switch (m) {
    case METRIC_PM25:
      if (d->pm_ok) snprintf(out, n, "%u", d->pm25 > 999 ? 999 : d->pm25);
      else strlcpy(out, "-", n);
      break;
    case METRIC_PM10:
      if (d->pm_ok) snprintf(out, n, "%u", d->pm10 > 999 ? 999 : d->pm10);
      else strlcpy(out, "-", n);
      break;
    case METRIC_CO2:
      if (d->co2_ok) snprintf(out, n, "%u", d->co2 > 9999 ? 9999 : d->co2);
      else strlcpy(out, "-", n);
      break;
    case METRIC_TEMP:
      if (d->th_ok) {
        float t = settings()->temp_f ? d->temp * 9.0f / 5.0f + 32.0f : d->temp;
        snprintf(out, n, "%.1f", (double)t);  // a minus sign is drawn as the stroke dash
      } else {
        strlcpy(out, "-", n);
      }
      break;
    case METRIC_RH:
      if (d->th_ok) snprintf(out, n, "%d", (int)lroundf(d->rh));
      else strlcpy(out, "-", n);
      break;
    default:
      strlcpy(out, "-", n);
  }
}

static bool value_ok(metric_t m, const sensors_t *d) {
  return m == METRIC_CO2 ? d->co2_ok : (m == METRIC_TEMP || m == METRIC_RH) ? d->th_ok : d->pm_ok;
}

static float value_num(metric_t m, const sensors_t *d) {
  switch (m) {
    case METRIC_PM25: return d->pm25;
    case METRIC_PM10: return d->pm10;
    case METRIC_CO2: return d->co2;
    case METRIC_TEMP: return d->temp;  // levels are in Celsius
    default: return d->rh;
  }
}

// --------------------------------------------------------------------------- light

// While an update installs: the colour wheel, stepped by a hardware timer (board.c).
static void led_rainbow(void) {
  board_led_rainbow(settings()->led_on ? (uint8_t)(255 * settings()->led_level / 100) : 0);
}

static bool s_starting = true;  // cyan from power-on until the first reading

static void led_cyan(void) {
  if (!settings()->led_on) return;
  rgbf_t v = level_rgb(LED_CYAN);
  float k = 255.0f * settings()->led_level / 100.0f;
  board_led((uint8_t)(v.r * k), (uint8_t)(v.g * k), (uint8_t)(v.b * k));
}

static void update_led(const sensors_t *d) {
  if (s_starting) {
    for (int m = 0; m < METRIC_COUNT; m++) {
      if (value_ok((metric_t)m, d)) s_starting = false;
    }
  }
  if (!s_display_on || !settings()->led_on) {
    board_led(0, 0, 0);
    return;
  }
  led_colour_t c;
  if (s_ota >= 0) {
    led_rainbow();
    return;
  }
  if (s_identify > 0) {
    c = (s_identify & 1) ? LED_WHITE : LED_OFF;
  } else if (s_night && settings()->night_led_off) {
    c = LED_OFF;
  } else if (settings()->co2_alert_on && d->co2_alert) {
    c = (now_ms() / 500) & 1 ? LED_RED : LED_OFF;  // CO2 alert: flashing red on every page
  } else if (s_starting) {
    c = LED_CYAN;  // starting up: no reading yet
  } else if (s_overlay == OVL_MENU || s_page == PAGE_SETTINGS) {
    c = LED_PURPLE;  // the settings page and menu: no reading to show
  } else if (!value_ok(page_metric(s_page), d)) {
    c = (now_ms() / 500) & 1 ? LED_ORANGE_BLINK : LED_OFF;  // stock: orange blinking, no data
  } else {
    c = level_colour(page_metric(s_page), value_num(page_metric(s_page), d));
  }
  rgbf_t v = level_rgb(c);
  float k = 255.0f * settings()->led_level / 100.0f;
  if (s_night) {
    // night mode: the light dims with the screen, to an eighth (a lit channel never rounds to zero)
    k /= NIGHT_DIM;
    uint8_t r = (uint8_t)(v.r * k), g = (uint8_t)(v.g * k), b = (uint8_t)(v.b * k);
    if (v.r > 0.f && !r) r = 1;
    if (v.g > 0.f && !g) g = 1;
    if (v.b > 0.f && !b) b = 1;
    board_led(r, g, b);
    return;
  }
  board_led((uint8_t)(v.r * k), (uint8_t)(v.g * k), (uint8_t)(v.b * k));
}

// --------------------------------------------------------------------------- drawing

static int wifi_icon(void) {
  net_status_t n;
  net_status(&n);
  if (n.sta_up) return 4;
  if (n.ap_on) return (now_ms() / 600) & 1 ? 4 : 0;   // setup mode: blinking
  if (n.ssid[0]) return 1 + (int)((now_ms() / 400) % 4);  // connecting: arcs build up
  return 0;
}

// The Bluetooth rune shows while Home Assistant is connected to the proxy and receiving.
static bool bt_icon(void) {
  btproxy_status_t b;
  btproxy_status(&b);
  return b.on && b.scanning && b.subscribed > 0;
}

// Stock's update screen, pixel for pixel (captured from stock 4.8.5 on the simulator): an
// outlined up arrow over three bars, and a 114 x 7 frame whose inner bar grows in 10 % steps
// of 11 px (1 % already shows the first step, like stock).
static const uint32_t OTA_ARROW[30] = {  // 22 px wide, top-left at (71, 31), MSB = left
    0x000C00, 0x001200, 0x002100, 0x004080, 0x008040, 0x010020, 0x020010, 0x040008,
    0x080004, 0x100002, 0x200001, 0x3F003F, 0x010020, 0x010020, 0x010020, 0x010020,
    0x010020, 0x010020, 0x010020, 0x010020, 0x010020, 0x010020, 0x010020, 0x01FFE0,
    0x000000, 0x000000, 0x01FFE0, 0x000000, 0x000000, 0x01FFE0};

static void draw_ota(int pct) {
  for (int y = 0; y < 30; y++) {
    for (int x = 0; x < 22; x++) {
      if (OTA_ARROW[y] & (1u << (21 - x))) gfx_pixel(71 + x, 31 + y, 15);
    }
  }
  gfx_frame(25, 71, 114, 7, 15);
  int steps = pct <= 0 ? 0 : (pct >= 100 ? 10 : (pct + 9) / 10);
  if (steps) gfx_fill(27, 73, steps * 11, 3, 15);
}

// Night mode window (local time; may wrap past midnight). False while the clock is not set.
static bool is_night(void) {
  const settings_t *c = settings();
  time_t now = time(NULL);
  if (!c->night_on || now < 1735689600 || c->night_from == c->night_to) return false;
  struct tm lt;
  localtime_r(&now, &lt);
  int m = lt.tm_hour * 60 + lt.tm_min;
  return c->night_from < c->night_to ? (m >= c->night_from && m < c->night_to)
                                     : (m >= c->night_from || m < c->night_to);
}

// Local time as the clock shows it; false while the clock has not been set (no SNTP yet).
static bool clock_text(char *tm_s, size_t tn, char *ampm, size_t an, char *date, size_t dn) {
  time_t now = time(NULL);
  struct tm lt;
  if (now < 1735689600) {  // before 2025: not set
    strlcpy(tm_s, "--:--", tn);
    ampm[0] = date[0] = 0;
    return false;
  }
  localtime_r(&now, &lt);
  if (settings()->clock_24h) {
    snprintf(tm_s, tn, "%02d:%02d", lt.tm_hour, lt.tm_min);
    ampm[0] = 0;
  } else {
    int h = lt.tm_hour % 12;
    snprintf(tm_s, tn, "%d:%02d", h ? h : 12, lt.tm_min);
    strlcpy(ampm, lt.tm_hour < 12 ? "AM" : "PM", an);
  }
  strftime(date, dn, "%a %e %b", &lt);  // "Tue 22 Dec"
  return true;
}

static void draw_clock(int dx, int dy) {
  char t[8], a[4], d[24];
  clock_text(t, sizeof t, a, sizeof a, d, sizeof d);
  stockui_clock(t, a, d, dx, dy);
}

// The weather page: icon, outside temperature, condition (or what is missing).
static void draw_weather(int dx, int dy) {
  const settings_t *c = settings();
  weather_t w;
  weather_get(&w);
  stockui_set_font(c->digit_font);
  if (!w.ok) {
    const char *why = !c->wx_place[0] ? "Set a location on the web page" : w.error[0] ? "No weather data" : "Loading weather";
    stockui_weather(-1, "-", why, &font_small, dx, dy);
    return;
  }
  float t = c->temp_f ? w.temp * 9.0f / 5.0f + 32.0f : w.temp;
  char v[8];
  snprintf(v, sizeof(v), "%d", (int)lroundf(t));
  char text[64];
  const char *cond = weather_text(w.code);
  snprintf(text, sizeof(text), "%s, %s", cond, c->wx_place);
  // the place's name up to its first comma ("Berlin, Germany" -> "Berlin")
  char *comma = strchr(text + strlen(cond) + 2, ',');
  if (comma) *comma = 0;
  for (const char *q = text; *q; q++) {
    if ((unsigned char)*q >= 0x80) {  // the screen fonts are ASCII: leave the place out
      strlcpy(text, cond, sizeof(text));
      break;
    }
  }
  const gfx_font_t *f = &font_medium;
  if (gfx_text_width(f, text) > GFX_W - 4) f = &font_small;
  if (gfx_text_width(f, text) > GFX_W - 4) {
    strlcpy(text, cond, sizeof(text));
    f = gfx_text_width(&font_medium, text) > GFX_W - 4 ? &font_small : &font_medium;
  }
  stockui_weather(weather_icon(w.code, w.day), v, text, f, dx, dy);
}

// The status bar shows until SB_HIDE_MS without a touch (any touch brings it back).
static bool header_shown(void) {
  return now_ms() - s_last_input < SB_HIDE_MS;
}

static void draw_header(int p, const sensors_t *d) {
  int n = n_pages();
  stockui_header_t h = {.wifi = wifi_icon(), .bt = bt_icon(), .usb = d->usb, .battery = d->battery_mv ? d->battery_pct : 100,
                        .page = page_index(p), .pages = n > 1 ? n : 0};  // one page: no dots
  stockui_header(&h);
  int s = (int)lroundf(BODY_Y * s_full);  // sliding up and off with the full screen
  if (s > 0) {
    uint8_t *fb = gfx_buffer();
    memmove(fb, fb + s * GFX_STRIDE, (size_t)(BODY_Y - s) * GFX_STRIDE);
    memset(fb + (BODY_Y - s) * GFX_STRIDE, 0, (size_t)s * GFX_STRIDE);
  }
}

// Renders page p into fb; `header` false for the screensaver.
static void draw_tiles(const sensors_t *d, int dir, float u) {
  char text[METRIC_COUNT][16];
  tiles_data_t td = {.temp_f = settings()->temp_f, .full = s_full};
  for (int m = 0; m < METRIC_COUNT; m++) {
    value_text(m, d, text[m], sizeof text[m]);
    td.text[m] = text[m];
  }
  tiles_draw(&td, tile_big(), dir, u);
}

// The trend arrow at the bottom right of a reading's page (7 x 9): up rising, down falling.
static void trend_arrow(int dir, int x, int y) {
  if (!dir) return;
  int tip = dir > 0 ? y : y + 8, s = dir > 0 ? 1 : -1;
  gfx_fill(x + 3, y, 1, 9, 15);  // shaft
  for (int i = 1; i <= 3; i++) {  // head
    gfx_pixel(x + 3 - i, tip + s * i, 15);
    gfx_pixel(x + 3 + i, tip + s * i, 15);
  }
}

static void render(int p, uint8_t *fb, bool header, int dx, int dy) {
  sensors_t d;
  sensors_get(&d);
  gfx_bind(fb);
  gfx_clear();
  if (s_ota >= 0) {
    draw_ota(s_ota);
    return;
  }
  if (s_overlay == OVL_MENU) {
    menu_draw();
    return;
  }
  if (header && s_full < 1.0f) {
    draw_header(p, &d);
  }
  dy -= (int)lroundf(FULL_LIFT * s_full);
  if (p == PAGE_TILES) {
    draw_tiles(&d, 0, 0.0f);
    return;
  }
  if (p == PAGE_SETTINGS) {
    menu_page(dx, dy);
    return;
  }
  if (p == PAGE_WEATHER) {
    draw_weather(dx, dy);
    return;
  }
  if (p == PAGE_CLOCK) {
    draw_clock(dx, dy);
    return;
  }
  if (!value_ok(p, &d)) {
    stockui_waiting(p, (int)(now_ms() / REFRESH_MS), dx, dy);  // no reading yet: stock's animation
    return;
  }
  char v[16];
  value_text(p, &d, v, sizeof(v));
  stockui_set_font(settings()->digit_font);
  stockui_value(p, v, dx, dy);
  trend_arrow(trend_dir(p), GFX_W - 12 + dx, 112 + dy);
}

static void show(const uint8_t *fb) {
  if (memcmp(fb, s_fb, GFX_BYTES) != 0) {
    memcpy(s_fb, fb, GFX_BYTES);
    oled_show(fb);  // from the caller's buffer: the tiles animation draws in internal RAM
  }
}

static void saver_data(saver_data_t *sd, char text[METRIC_COUNT][16]) {
  sensors_t d;
  sensors_get(&d);
  for (int m = 0; m < METRIC_COUNT; m++) {
    value_text(m, &d, text[m], 16);
    sd->text[m] = text[m];
  }
  sd->temp_f = settings()->temp_f;
  static char ct[8], ca[4], cd[24];
  clock_text(ct, sizeof ct, ca, sizeof ca, cd, sizeof cd);
  sd->clock_time = ct;
  sd->clock_ampm = ca;
  sd->clock_date = cd;
}

static void refresh(void) {
  if (s_saver && s_ota < 0) {
    char text[METRIC_COUNT][16];
    saver_data_t sd;
    saver_data(&sd, text);
    gfx_bind(s_page_a);
    gfx_clear();
    stockui_set_font(settings()->digit_font);
    saver_draw(&sd);
  } else {
    fix_page();
    render(s_page, s_page_a, true, 0, 0);
  }
  show(s_page_a);
  sensors_t d;
  sensors_get(&d);
  update_led(&d);
}

static inline uint8_t px(const uint8_t *fb, int x, int y) {
  return (fb[y * GFX_STRIDE + x / 2] >> ((x & 1) * 4)) & 0x0F;
}

// Page change as stock does it (measured on stock 4.8.5 in the simulator): the pages sit on a
// strip, PAGE_PX apart, and only the body (rows from BODY_Y) moves; the header stays and shows
// the dots of the page nearest the centre. A moving finger drags the strip (DRAG_NUM/DRAG_DEN
// px per touch unit, finger toward the left end = strip to the left = next page coming in from
// the right) and it stops when the finger stops. On release: a fast flick goes to the
// neighbour in its direction; otherwise the strip settles on the nearest page (past half
// way = the neighbour, else back). A tap at an end moves the strip a whole page.
#define PAGE_PX GFX_W
#define DRAG_NUM 2
#define DRAG_DEN 3
#define FLICK_SPEED 50  // touch units per 100 ms (stock flicks log release_speed >= 5)
#define FLICK_TRAVEL 37 // and at least this much travel (stock's swipe distance)
#define SETTLE_MS_MIN 90
#define SETTLE_MS_PER_PX 1.4f  // a whole page takes ~ 90 + 224 ms

static QueueHandle_t s_touch_q;

static int page_step(int step) {
  int ids[PAGES_MAX], n = page_list(ids), i = page_index(s_page);
  if (i < 0) i = 0;
  return ids[((i + step) % n + n) % n];
}

static int s_next, s_prev;  // the pages either side on the strip

// The strip around the current page: `step` pages on (+) or back (-) as the neighbour that way.
static void strip_prepare(int step) {
  fix_page();
  s_next = page_step(step > 0 ? step : 1);
  s_prev = page_step(step < 0 ? step : -1);
  render(s_page, s_page_a, true, 0, 0);
  render(s_next, s_page_b, true, 0, 0);
  render(s_prev, s_page_c, true, 0, 0);
}

// One frame of the strip at offset `off` px (+ = moved right, previous page coming in).
// Whole bytes (2 px) per step, so each row is at most two memcpy and no bit shifting.
static void strip_show(int off) {
  uint8_t *frame = s_frame;
  if (off > PAGE_PX) off = PAGE_PX;
  if (off < -PAGE_PX) off = -PAGE_PX;
  const uint8_t *nb = off < 0 ? s_page_b : s_page_c;
  const uint8_t *head = off < -PAGE_PX / 2 ? s_page_b : off > PAGE_PX / 2 ? s_page_c : s_page_a;
  int by = s_full >= 1.0f ? 0 : BODY_Y;  // full screen: the whole page moves
  memcpy(frame, head, by * GFX_STRIDE);
  int ob = off / 2;  // bytes
  for (int y = by; y < GFX_H; y++) {
    uint8_t *d = frame + y * GFX_STRIDE;
    const uint8_t *cur = s_page_a + y * GFX_STRIDE, *n = nb + y * GFX_STRIDE;
    if (ob <= 0) {  // current page to the left, next one after it
      memcpy(d, cur - ob, GFX_STRIDE + ob);
      memcpy(d + GFX_STRIDE + ob, n, -ob);
    } else {  // previous page to the left, current one after it
      memcpy(d, n + GFX_STRIDE - ob, ob);
      memcpy(d + ob, cur, GFX_STRIDE - ob);
    }
  }
  show(frame);
}

// Animates the strip from `from` to `to` px with ease-out, then makes the page at `to` current.
static void strip_settle(int from, int to) {
  const float ms = SETTLE_MS_MIN + SETTLE_MS_PER_PX * abs(to - from);
  const int64_t t0 = esp_timer_get_time();
  int frames = 0;
  for (;;) {
    float u = (float)(esp_timer_get_time() - t0) / (ms * 1000.0f);
    if (u > 1.0f) u = 1.0f;
    float e = 1.0f - (1.0f - u) * (1.0f - u) * (1.0f - u);  // ease-out cubic
    strip_show(from + (int)lroundf((to - from) * e));
    frames++;
    if (u >= 1.0f) break;
    vTaskDelay(1);  // let the idle task and lower-priority work run between frames
  }
  if (to != 0) {
    s_page = to < 0 ? s_next : s_prev;
  }
  ESP_LOGI(TAG, "settle %d -> %d: %d frames in %d ms, page %d", from, to, frames,
           (int)((esp_timer_get_time() - t0) / 1000), s_page);
  refresh();
}

static void go(int step) {  // tap at an end: a whole page (`step` pages on)
  strip_prepare(step);
  strip_settle(0, -step * PAGE_PX);
}

static int drag_offset(int travel) {
  int off = -travel * DRAG_NUM / DRAG_DEN;
  return off > PAGE_PX ? PAGE_PX : off < -PAGE_PX ? -PAGE_PX : off;
}

static void handle_touch(const touch_event_t *e);

// The finger is moving: the strip follows it until it is lifted, then settles.
static void drag(void) {
  strip_prepare(0);
  int off = 0, shown = 1;
  for (;;) {
    touch_event_t e;
    if (xQueueReceive(s_touch_q, &e, 0)) {
      if (e.kind == TOUCH_RELEASE) {
        off = drag_offset(e.travel);
        int to;
        if (abs(e.speed) >= FLICK_SPEED && abs(e.travel) >= FLICK_TRAVEL &&
            (e.speed > 0) == (e.travel > 0)) {
          to = e.travel > 0 ? -PAGE_PX : PAGE_PX;  // flick
        } else {
          to = off < -PAGE_PX / 2 ? -PAGE_PX : off > PAGE_PX / 2 ? PAGE_PX : 0;  // nearest
        }
        strip_settle(off, to);
        return;
      }
      strip_settle(off, 0);  // a long press / hold took over (a still finger)
      handle_touch(&e);
      return;
    }
    int travel;
    if (touch_travel(&travel)) {
      off = drag_offset(travel);
    }
    if (off != shown) {
      strip_show(off);
      shown = off;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// --------------------------------------------------------------------------- screensaver

static void saver_start(void) {
  s_saver = true;
  saver_begin(settings()->saver_style, page_metric(s_page), esp_random());
  ESP_LOGI(TAG, "screensaver: %s", saver_name(saver_style()));
}

static void saver_step(void) {
  char text[METRIC_COUNT][16];
  saver_data_t sd;
  saver_data(&sd, text);
  saver_tick(&sd);
}

void ui_saver_now(void) {
  s_saver_req = true;
}

// --------------------------------------------------------------------------- input

static void set_display(bool on) {
  s_display_on = on;
  sensors_set_display(on);
  oled_set_on(on);
  if (on) {
    refresh();
  } else {
    board_led(0, 0, 0);
  }
  ESP_LOGI(TAG, "display %s", on ? "on" : "off");
}

// Any input: wakes the screen, ends the screensaver. Returns true if it was consumed so.
static bool wake(void) {
  s_last_input = now_ms();
  if (!s_display_on) {
    set_display(true);
    return true;
  }
  if (s_saver) {
    s_saver = false;
    refresh();
    return true;
  }
  return false;
}

// Slides the status bar away (target 1, full screen) or back (0), easing in and out.
static void full_to(float target) {
  float from = s_full;
  if (from == target) return;
  const float ms = FULL_MS * fabsf(target - from);
  const int64_t t0 = esp_timer_get_time();
  int frames = 0;
  for (;;) {
    float v = (float)(esp_timer_get_time() - t0) / (ms * 1000.0f);
    if (v > 1.0f) v = 1.0f;
    float e = v < 0.5f ? 4 * v * v * v : 1 - (2 - 2 * v) * (2 - 2 * v) * (2 - 2 * v) / 2;
    s_full = from + (target - from) * e;
    fix_page();
    render(s_page, s_page_a, true, 0, 0);
    show(s_page_a);
    frames++;
    if (v >= 1.0f) break;
    vTaskDelay(1);
  }
  s_full = target;
  ESP_LOGI(TAG, "status bar %s: %d frames in %d ms", target > 0.5f ? "hidden" : "shown", frames,
           (int)((esp_timer_get_time() - t0) / 1000));
}

// Opens the menu, sliding it in over the page from the right.
static void menu_show(void) {
  memcpy(s_page_b, s_fb, GFX_BYTES);
  menu_open();
  s_overlay = OVL_MENU;
  s_overlay_until = now_ms() + MENU_MS;
  render(s_page, s_page_c, true, 0, 0);
  menu_slide(s_page_b, s_page_c, 1);
  refresh();
  ESP_LOGI(TAG, "menu");
}

// Closes it, the page sliding back in from the left (with its status bar).
static void menu_hide(bool slide) {
  s_overlay = OVL_NONE;
  s_full = 0.0f;
  fix_page();
  if (slide) {
    memcpy(s_page_b, s_fb, GFX_BYTES);
    render(s_page, s_page_c, true, 0, 0);
    menu_slide(s_page_b, s_page_c, -1);
  }
  refresh();
  ESP_LOGI(TAG, "menu closed");
}

static void restart_now(void) {
  gfx_bind(s_page_a);
  gfx_clear();
  gfx_text(&font_medium, GFX_W / 2, 52, "Restarting", 15, GFX_CENTER);
  show(s_page_a);
  sensors_save_state();
  vTaskDelay(pdMS_TO_TICKS(400));
  esp_restart();
}

static void menu_result(menu_result_t r) {
  s_overlay_until = now_ms() + MENU_MS;
  if (r == MENU_CLOSED) {
    menu_hide(true);
  } else if (r == MENU_WIFI_SETUP || r == MENU_HK_QR) {
    // then back to the list it came from
    (r == MENU_HK_QR ? homekit_qr : wifi_join)(s_touch_q, s_page_a, show);
    s_last_input = now_ms();
    s_overlay_until = now_ms() + MENU_MS;
    refresh();
  } else if (r == MENU_RESTART) {
    restart_now();
  } else if (r == MENU_GAME || r == MENU_GAME_BALL || r == MENU_GAME_ROAD || r == MENU_GAME_SKY || r == MENU_GAME_STAR) {
    // until the player leaves; then back to the list
    void (*game)(QueueHandle_t, uint8_t *, void (*)(const uint8_t *)) =
        r == MENU_GAME ? game_run : r == MENU_GAME_BALL ? game_ball : r == MENU_GAME_ROAD ? game_road : r == MENU_GAME_SKY ? game_sky : game_star;
    game(s_touch_q, s_page_a, show);
    s_last_input = now_ms();
    s_overlay_until = now_ms() + MENU_MS;
    refresh();
  } else {
    refresh();
  }
}

// A swipe in the menu moves the selection a row per MENU_DRAG_STEP of travel as the finger goes.
#define MENU_DRAG_STEP 30
static void menu_drag(void) {
  int done = 0;
  for (;;) {
    touch_event_t e;
    if (xQueueReceive(s_touch_q, &e, 0)) {
      if (e.kind != TOUCH_RELEASE) handle_touch(&e);
      return;
    }
    int travel;
    if (touch_travel(&travel)) {
      int want = -travel / MENU_DRAG_STEP;  // finger toward the right end = down
      for (; done < want; done++) menu_key(MENU_NEXT);
      for (; done > want; done--) menu_key(MENU_PREV);
      s_overlay_until = now_ms() + MENU_MS;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

static void menu_touch(const touch_event_t *e) {
  switch (e->kind) {
    case TOUCH_TAP:
      menu_result(menu_key(e->zone == 0 ? MENU_NEXT : e->zone == 2 ? MENU_PREV : MENU_OK));  // right end = down
      break;
    case TOUCH_LONG:
      if (e->zone == 1) menu_result(menu_key(MENU_BACK));
      break;
    case TOUCH_DRAG:
      menu_drag();
      break;
    default:
      break;
  }
}

// A tap in the middle of the tiles page turns them: every tile moves one slot along the ring
// and the next reading grows into the big tile (kept as the big tile setting). The frames are
// drawn in a buffer in internal RAM while it runs (faster than PSRAM for the per-pixel work).
#define TILES_MS 420  // each tile eases its own part of the turn (tiles.c)

static void tiles_rotate(int dir) {
  sensors_t d;
  sensors_get(&d);
  const int64_t t0 = esp_timer_get_time();
  uint8_t *buf = heap_caps_malloc(GFX_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  uint8_t *fb = buf ? buf : s_frame;
  int frames = 0;
  for (;;) {
    float v = (float)(esp_timer_get_time() - t0) / (TILES_MS * 1000.0f);
    if (v > 1.0f) v = 1.0f;
    gfx_bind(fb);
    gfx_clear();
    if (s_full < 1.0f) draw_header(PAGE_TILES, &d);
    draw_tiles(&d, dir, v);
    show(fb);
    frames++;
    if (v >= 1.0f) break;
    vTaskDelay(1);
  }
  free(buf);
  settings()->tile_big = (uint8_t)((tile_big() + dir + METRIC_COUNT) % METRIC_COUNT);
  ESP_LOGI(TAG, "tiles %+d: %d frames in %d ms, big tile %d", dir, frames,
           (int)((esp_timer_get_time() - t0) / 1000), settings()->tile_big);
  settings_save();
  refresh();
}

static bool hist_now(metric_t m, float *v) {
  sensors_t d;
  sensors_get(&d);
  if (!value_ok(m, &d)) return false;
  *v = value_num(m, &d);
  return true;
}

static void handle_touch(const touch_event_t *e) {
  if (e->kind == TOUCH_HOLD) return;  // Wi-Fi setup is in the menu now
  if (wake()) {
    return;
  }
  if (s_overlay == OVL_MENU) {
    menu_touch(e);
    return;
  }
  if (e->kind == TOUCH_LONG && e->zone == 1) {
    if (s_page < METRIC_COUNT) {
      hist_view(s_touch_q, s_page_a, show, (metric_t)s_page, hist_now);  // a reading's history
      s_last_input = now_ms();
      refresh();
    } else {
      menu_show();  // elsewhere a long press in the middle opens the menu
    }
    return;
  }
  if (e->kind == TOUCH_TAP && e->zone == 1 && s_page == PAGE_SETTINGS) {
    menu_show();
    return;
  }
  if (s_full > 0.0f) {
    full_to(0.0f);  // the status bar slides back first, then the touch does its job
  }
  switch (e->kind) {
    case TOUCH_DRAG:
      drag();  // the strip follows the finger (stock's carousel)
      break;
    case TOUCH_TAP:
      if (e->zone == 0) {
        go(1);  // right end: the page on the right (next; stock had it on the left end)
      } else if (e->zone == 2) {
        go(-1);  // left end: the page on the left (previous)
      } else if (s_page == PAGE_TILES) {
        tiles_rotate(1);  // middle: the next reading into the big tile
      }
      break;
    default:
      break;
  }
}

// Battery: "Goodbye", then drop the power latch (the unit goes dark once the button is up).
static void power_off(const char *why) {
  ESP_LOGW(TAG, "switching off (%s)", why);
  led_cyan();
  gfx_bind(s_page_a);
  gfx_clear();
  gfx_text(&font_medium, GFX_W / 2, 52, "Goodbye", 15, GFX_CENTER);
  show(s_page_a);
  sensors_save_state();  // stock saves its temperature model here too
  vTaskDelay(pdMS_TO_TICKS(600));
  oled_set_on(false);
  board_power_off();
  // A held button keeps the board powered: stay dark until it is let go and the power goes.
  // Still running 2 s after that (USB plugged in meanwhile): start again.
  while (board_button_pressed()) vTaskDelay(pdMS_TO_TICKS(50));
  vTaskDelay(pdMS_TO_TICKS(2000));
  esp_restart();
}

static void poll_button(void) {
  static bool was_down;
  static int64_t t_down;
  static bool long_done;
  bool down = board_button_pressed();
  int64_t now = now_ms();

  if (down && !was_down) {
    t_down = now;
    long_done = false;
  } else if (down && !long_done && now - t_down >= BUTTON_OFF_MS) {
    long_done = true;
    if (board_usb_present()) {
      set_display(false);  // on USB the board stays powered: just go dark
    } else {
      power_off("button");
    }
  } else if (!down && was_down && !long_done && now - t_down < BUTTON_CLICK_MAX_MS) {
    if (s_saver) {
      wake();
    } else {
      s_last_input = now;
      set_display(!s_display_on);
    }
  }
  was_down = down;
}

uint32_t ui_loop_count(void) {
  return s_loops;
}

bool ui_updating(void) {
  return s_ota >= 0;
}

void ui_ota_progress(int pct) {
  s_ota = pct > 100 ? 100 : pct;
}

// Enters / leaves the update screen; returns true while it is up (input then ignored).
static bool ota_screen(void) {
  int p = s_ota;
  if (p == s_ota_shown) return p >= 0;
  if (p >= 0 && s_ota_shown < 0) {
    ESP_LOGI(TAG, "update screen");
    s_overlay = OVL_NONE;
    s_saver = false;
    if (!s_display_on) {
      s_display_on = true;
      sensors_set_display(true);
      oled_set_on(true);
    }
  } else if (p < 0) {
    ESP_LOGI(TAG, "update screen closed");
    s_last_input = now_ms();
  }
  s_ota_shown = p;
  refresh();
  return p >= 0;
}

void ui_identify(void) {
  s_identify = 6;  // three white blinks
}

static bool s_panel_ready;
static int64_t s_splash_ms = -1;

void ui_splash(void) {
  ui_buffers();
  if (oled_init(board_lcd_id()) != ESP_OK) {
    return;
  }
  s_panel_ready = true;
  oled_set_contrast(settings()->contrast);
  gfx_bind(s_fb);
  gfx_clear();
  stockui_boot_logo();
  oled_show(s_fb);
  oled_set_on(true);
  led_cyan();  // starting up
  s_splash_ms = now_ms();
}

void ui_run(QueueHandle_t touch_q) {
  ui_buffers();
  if (!s_panel_ready) {
    ESP_ERROR_CHECK(oled_init(board_lcd_id()));
  }
  if (s_splash_ms >= 0 && now_ms() - s_splash_ms < SPLASH_MIN_MS) {
    vTaskDelay(pdMS_TO_TICKS(SPLASH_MIN_MS - (now_ms() - s_splash_ms)));
  }
  s_touch_q = touch_q;
  menu_init(s_page_b, s_page_c, s_frame, show);
  s_contrast = settings()->contrast;
  oled_set_contrast(s_contrast);
  s_last_input = now_ms();
  refresh();

  int64_t last_refresh = now_ms(), last_saver = now_ms(), last_blink = now_ms();
  for (;;) {
    s_loops++;
    touch_event_t e;
    bool updating = ota_screen();
    if (xQueueReceive(touch_q, &e, pdMS_TO_TICKS(20)) && !updating) {
      handle_touch(&e);
    }
    if (updating) {
      led_rainbow();
      continue;  // stock: the update screen ignores the strip and the button
    }
    poll_button();
    int64_t now = now_ms();
    const settings_t *c = settings();
    // night mode: dim (an eighth of the contrast) or switch the screen off when idle
    bool night = is_night();
    if (night != s_night) {
      s_night = night;
      ESP_LOGI(TAG, "night mode %s", night ? "starts" : "ends");
      if (!night && s_night_off) {
        s_night_off = false;
        if (!s_display_on) set_display(true);
      }
      refresh();  // the light
    }
    uint8_t want = s_night && c->night_mode == 0 ? (uint8_t)(c->contrast / NIGHT_DIM ? c->contrast / NIGHT_DIM : 1) : c->contrast;
    static uint8_t mhz;  // panel SPI clock (hidden setting oled_mhz, 0 = default)
    if (c->oled_mhz != mhz) {
      mhz = c->oled_mhz;
      oled_set_clock_mhz(mhz);
    }
    if (want != s_contrast) {
      s_contrast = want;
      oled_set_contrast(s_contrast);
    }
    if (s_night && c->night_mode == 1 && s_display_on && now - s_last_input > NIGHT_SHOW_MS) {
      set_display(false);
      s_night_off = true;
    }
    // the status bar slides away after SB_HIDE_MS without a touch (a touch brings it back)
    if (s_display_on && !s_saver && s_overlay == OVL_NONE) {
      float want = header_shown() ? 0.0f : 1.0f;
      if (want != s_full) full_to(want);
    }
    // a sample of every reading a minute, for the trend arrows
    static int64_t last_trend;
    if (now - last_trend >= TREND_SAMPLE_MS) {
      last_trend = now;
      sensors_t d;
      sensors_get(&d);
      float v[METRIC_COUNT];
      bool ok[METRIC_COUNT];
      for (int m = 0; m < METRIC_COUNT; m++) {
        ok[m] = value_ok((metric_t)m, &d);
        v[m] = value_num((metric_t)m, &d);
      }
      trend_push(v, ok);
    }
    // pages turning by themselves, paused for a minute after any input
    static int64_t last_rotate;
    if (c->rotate_on && s_display_on && !s_saver && s_overlay == OVL_NONE && now - s_last_input >= ROTATE_PAUSE_MS &&
        now - last_rotate >= (int64_t)(c->rotate_s < 3 ? 3 : c->rotate_s) * 1000) {
      last_rotate = now;
      go(page_step(1) == PAGE_SETTINGS ? 2 : 1);  // the Settings page is skipped
    }
    if (s_overlay != OVL_NONE && now > s_overlay_until) {
      menu_hide(true);
    }
    // idle timers
    int64_t idle = now - s_last_input;
    static int64_t s_usb_seen;  // switch-off counts idle time on battery only
    if (board_usb_present()) {
      s_usb_seen = now;
    }
    if (c->power_off_s && !board_usb_present() && idle > c->power_off_s * 1000LL &&
        now - s_usb_seen > c->power_off_s * 1000LL) {
      power_off("idle on battery");  // stock: 1800 s
      s_last_input = now;            // on hardware the unit is off; keeps the sim from looping
    }
    if (s_display_on && !board_usb_present() && c->display_off_s && idle > c->display_off_s * 1000LL) {
      set_display(false);
    } else if (s_display_on && !s_saver && s_overlay == OVL_NONE &&
               ((c->saver_on && c->screensaver_s && idle > c->screensaver_s * 1000LL) || s_saver_req)) {
      saver_start();
      last_saver = now;
      refresh();
    } else if (s_saver && c->saver_style != saver_style()) {
      saver_start();  // style changed on the web page while it runs: show the new one
      refresh();
    } else if (s_saver && !c->saver_on && !s_saver_req) {
      wake();  // switched off while it runs
    }
    s_saver_req = false;
    if (s_identify > 0 && now - last_blink >= 300) {
      last_blink = now;
      s_identify--;
      refresh();
    }
    if (s_display_on && s_saver && now - last_saver >= saver_period_ms()) {
      last_saver = now;
      saver_step();
      refresh();
    } else if (s_display_on && now - last_refresh >= REFRESH_MS) {
      last_refresh = now;
      refresh();
    }
  }
}
