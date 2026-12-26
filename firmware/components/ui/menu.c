// The settings menu on the screen (menu.h). A list of rows under a title; the selected row is a
// lit bar with its text cut out. Rows: a submenu (chevron, sometimes a summary), a switch
// (a toggle drawn as a switch whose knob slides), a choice (its value; a tap steps it, wrapping),
// an action, a read-only line, and Back. Moving the selection slides the bar (and the list when it
// scrolls); a submenu slides in from the right and back out. Every change is saved at once and
// applied the way the web page applies it; the two that need a restart ask first.
#include "menu.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "btproxy.h"
#include "digit_fonts.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "fonts.h"
#include "games.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gfx.h"
#include "hk.h"
#include "levels.h"
#include "net.h"
#include "saver.h"
#include "sensors.h"
#include "settings.h"
#include "weather.h"

static const char *TAG = "menu";

#define ROW_Y0 16
#define ROW_H 16
#define ROWS 7       // (128 - 16) / 16
#define MOVE_MS 110
#define SLIDE_MS 210
#define KNOB_MS 140

typedef enum { T_SUB, T_TOGGLE, T_CHOICE, T_ACTION, T_INFO, T_BACK } type_t;

// Every row by id; the lists below hold ids.
enum {
  // submenus
  M_MAIN, M_DISPLAY, M_PAGES, M_LIGHT, M_NIGHT, M_NETWORK, M_HOMEKIT, M_BATTERY, M_ABOUT, M_CONFIRM,
  M_GAMES,
  // switches
  S_SAVER, S_WEATHER, S_CLOCK, S_CLOCK24, S_ROTATE, S_LED, S_CO2ALERT, S_NIGHT, S_NIGHTLED,
  S_BATSAVER, S_BTPROXY, S_HOMEKIT,
  // choices
  C_BRIGHT, C_FONT, C_UNITS, C_SAVERSTYLE, C_SAVERAFTER, C_BIGTILE, C_ROTATE_S, C_LEDLEVEL,
  C_CO2AT, C_NIGHTMODE, C_SCREENOFF, C_POWEROFF,
  // actions
  A_WIFISETUP, A_RESTART, A_CONFIRM, A_GAME_RUN, A_GAME_BALL, A_GAME_ROAD, A_GAME_SKY, A_GAME_STAR, A_HKQR,
  // read-only lines
  I_NIGHTHOURS, I_WIFI, I_SIGNAL, I_IP, I_HOST, I_HKSTATE, I_HKCODE, I_BATTERY, I_POWER,
  I_NAME, I_FIRMWARE, I_UPTIME, I_MEMORY, I_CONFIRM,
  BACK,
  ID_COUNT
};

typedef struct {
  uint8_t type;
  const char *label;
} row_t;

static const row_t ROW[ID_COUNT] = {
    [M_MAIN] = {T_SUB, "Settings"},          [M_DISPLAY] = {T_SUB, "Display"},
    [M_PAGES] = {T_SUB, "Pages"},            [M_LIGHT] = {T_SUB, "Status light"},
    [M_NIGHT] = {T_SUB, "Night mode"},       [M_NETWORK] = {T_SUB, "Network"},
    [M_HOMEKIT] = {T_SUB, "HomeKit"},        [M_BATTERY] = {T_SUB, "Battery"},
    [M_ABOUT] = {T_SUB, "About"},            [M_CONFIRM] = {T_SUB, "Restart?"},
    [M_GAMES] = {T_SUB, "Games"},            [A_GAME_RUN] = {T_ACTION, "Robo Run"}, [A_GAME_BALL] = {T_ACTION, "Bounce Ball"},
    [A_GAME_ROAD] = {T_ACTION, "Highway"}, [A_GAME_SKY] = {T_ACTION, "Sky Hop"},
    [A_GAME_STAR] = {T_ACTION, "Star Guard"},
    [S_SAVER] = {T_TOGGLE, "Screensaver"},   [S_WEATHER] = {T_TOGGLE, "Weather page"},
    [S_CLOCK] = {T_TOGGLE, "Clock page"},    [S_CLOCK24] = {T_TOGGLE, "24-hour clock"},
    [S_ROTATE] = {T_TOGGLE, "Turn pages"},   [S_LED] = {T_TOGGLE, "Light"},
    [S_CO2ALERT] = {T_TOGGLE, "CO2 alert"},  [S_NIGHT] = {T_TOGGLE, "Night mode"},
    [S_NIGHTLED] = {T_TOGGLE, "Light off"},  [S_BATSAVER] = {T_TOGGLE, "Battery saver"},
    [S_BTPROXY] = {T_TOGGLE, "BT proxy"},    [S_HOMEKIT] = {T_TOGGLE, "HomeKit"},
    [C_BRIGHT] = {T_CHOICE, "Brightness"},   [C_FONT] = {T_CHOICE, "Font"},
    [C_UNITS] = {T_CHOICE, "Units"},         [C_SAVERSTYLE] = {T_CHOICE, "Style"},
    [C_SAVERAFTER] = {T_CHOICE, "After"},    [C_BIGTILE] = {T_CHOICE, "Big tile"},
    [C_ROTATE_S] = {T_CHOICE, "Every"},      [C_LEDLEVEL] = {T_CHOICE, "Brightness"},
    [C_CO2AT] = {T_CHOICE, "Alert at"},      [C_NIGHTMODE] = {T_CHOICE, "Screen"},
    [C_SCREENOFF] = {T_CHOICE, "Screen off"}, [C_POWEROFF] = {T_CHOICE, "Switch off"},
    [A_WIFISETUP] = {T_SUB, "Join network"}, [A_RESTART] = {T_ACTION, "Restart"},
    [A_CONFIRM] = {T_ACTION, "Restart now"},  [A_HKQR] = {T_SUB, "Show QR code"},
    [I_NIGHTHOURS] = {T_INFO, "Hours"},      [I_WIFI] = {T_INFO, "Wi-Fi"},
    [I_SIGNAL] = {T_INFO, "Signal"},         [I_IP] = {T_INFO, "Address"},
    [I_HOST] = {T_INFO, "Name"},             [I_HKSTATE] = {T_INFO, "Status"},
    [I_HKCODE] = {T_INFO, "Code"},           [I_BATTERY] = {T_INFO, "Battery"},
    [I_POWER] = {T_INFO, "Power"},           [I_NAME] = {T_INFO, "Name"},
    [I_FIRMWARE] = {T_INFO, "Firmware"},     [I_UPTIME] = {T_INFO, "Up"},
    [I_MEMORY] = {T_INFO, "Memory"},         [I_CONFIRM] = {T_INFO, ""},
    [BACK] = {T_BACK, "Back"},
};

static const uint8_t L_MAIN[] = {M_DISPLAY, M_PAGES, M_LIGHT, M_NIGHT, M_NETWORK, M_HOMEKIT, M_BATTERY, M_GAMES, M_ABOUT, BACK, 0xFF};
static const uint8_t L_GAMES[] = {A_GAME_RUN, A_GAME_BALL, A_GAME_ROAD, A_GAME_SKY, A_GAME_STAR, BACK, 0xFF};
static const uint8_t L_DISPLAY[] = {C_BRIGHT, C_FONT, C_UNITS, S_SAVER, C_SAVERSTYLE, C_SAVERAFTER, BACK, 0xFF};
static const uint8_t L_PAGES[] = {C_BIGTILE, S_WEATHER, S_CLOCK, S_CLOCK24, S_ROTATE, C_ROTATE_S, BACK, 0xFF};
static const uint8_t L_LIGHT[] = {S_LED, C_LEDLEVEL, S_CO2ALERT, C_CO2AT, BACK, 0xFF};
static const uint8_t L_NIGHT[] = {S_NIGHT, C_NIGHTMODE, S_NIGHTLED, I_NIGHTHOURS, BACK, 0xFF};
static const uint8_t L_NETWORK[] = {I_WIFI, I_SIGNAL, I_IP, I_HOST, S_BTPROXY, A_WIFISETUP, BACK, 0xFF};
static const uint8_t L_HOMEKIT[] = {I_HKSTATE, I_HKCODE, S_HOMEKIT, BACK, 0xFF};
static const uint8_t L_HOMEKIT_QR[] = {I_HKSTATE, I_HKCODE, A_HKQR, S_HOMEKIT, BACK, 0xFF};  // not paired yet
static const uint8_t L_BATTERY[] = {I_BATTERY, I_POWER, S_BATSAVER, C_SCREENOFF, C_POWEROFF, BACK, 0xFF};
static const uint8_t L_ABOUT[] = {I_NAME, I_FIRMWARE, I_UPTIME, I_MEMORY, A_RESTART, BACK, 0xFF};
static const uint8_t L_CONFIRM[] = {I_CONFIRM, A_CONFIRM, BACK, 0xFF};
static const uint8_t *list_of(int m) {
  switch (m) {
    case M_MAIN: return L_MAIN;
    case M_DISPLAY: return L_DISPLAY;
    case M_PAGES: return L_PAGES;
    case M_LIGHT: return L_LIGHT;
    case M_NIGHT: return L_NIGHT;
    case M_NETWORK: return L_NETWORK;
    case M_HOMEKIT: {
      hk_status_t hs;
      hk_status(&hs);
      return hs.running && !hs.paired && hs.payload[0] ? L_HOMEKIT_QR : L_HOMEKIT;
    }
    case M_BATTERY: return L_BATTERY;
    case M_ABOUT: return L_ABOUT;
    case M_CONFIRM: return L_CONFIRM;
    case M_GAMES: return L_GAMES;
  }
  return L_MAIN;
}

static int list_len(const uint8_t *l) {
  int n = 0;
  while (l[n] != 0xFF) n++;
  return n;
}

// --------------------------------------------------------------------------- state

#define DEPTH_MAX 3
static struct {
  int menu, sel, top;
} s_stack[DEPTH_MAX];
static int s_depth;
static int s_confirm;  // what the confirm screen restarts for: S_BTPROXY, S_HOMEKIT or A_RESTART
static float s_hl = -1, s_scroll = -1;  // while moving: highlight row and scroll, in rows
static int s_knob_id = -1;
static float s_knob;                   // that switch's knob while it slides, 0 off .. 1 on

static uint8_t *s_a, *s_b, *s_frame;
static void (*s_show)(const uint8_t *fb);

#define CUR s_stack[s_depth]

void menu_init(uint8_t *a, uint8_t *b, uint8_t *frame, void (*show)(const uint8_t *fb)) {
  s_a = a;
  s_b = b;
  s_frame = frame;
  s_show = show;
}

void menu_open(void) {
  s_depth = 0;
  CUR.menu = M_MAIN;
  CUR.sel = 0;
  CUR.top = 0;
  s_hl = s_scroll = -1;
  s_knob_id = -1;
}

// --------------------------------------------------------------------------- values

static bool toggle_get(int id) {
  const settings_t *c = settings();
  switch (id) {
    case S_SAVER: return c->saver_on;
    case S_WEATHER: return c->weather_on;
    case S_CLOCK: return c->clock_page;
    case S_CLOCK24: return c->clock_24h;
    case S_ROTATE: return c->rotate_on;
    case S_LED: return c->led_on;
    case S_CO2ALERT: return c->co2_alert_on;
    case S_NIGHT: return c->night_on;
    case S_NIGHTLED: return c->night_led_off;
    case S_BATSAVER: return c->battery_saver;
    case S_BTPROXY: return c->bt_proxy;
    case S_HOMEKIT: return c->homekit;
  }
  return false;
}

static void toggle_set(int id, bool on) {
  settings_t *c = settings();
  switch (id) {
    case S_SAVER: c->saver_on = on; break;
    case S_WEATHER: c->weather_on = on; break;
    case S_CLOCK: c->clock_page = on; break;
    case S_CLOCK24: c->clock_24h = on; break;
    case S_ROTATE: c->rotate_on = on; break;
    case S_LED: c->led_on = on; break;
    case S_CO2ALERT: c->co2_alert_on = on; break;
    case S_NIGHT: c->night_on = on; break;
    case S_NIGHTLED: c->night_led_off = on; break;
    case S_BATSAVER: c->battery_saver = on; break;
    case S_BTPROXY: c->bt_proxy = on; break;
    case S_HOMEKIT: c->homekit = on; break;
  }
  settings_save();
  if (id == S_WEATHER) weather_refresh();
}

static const uint8_t BRIGHT[] = {40, 90, 150, 208, 255};
static const uint8_t LEDLV[] = {10, 25, 50, 75, 100};
static const uint8_t STYLES[] = {0, 1, 3, 4, 5};
static const uint16_t AFTER[] = {30, 60, 120, 300, 600};
static const uint8_t TILE[] = {METRIC_TEMP, METRIC_RH, METRIC_CO2, METRIC_PM25, METRIC_PM10};
static const char *const TILE_NAME[] = {"Temp", "Humidity", "CO2", "PM2.5", "PM10"};
static const uint16_t ROT[] = {5, 10, 15, 30, 60};
static const uint16_t CO2AT[] = {800, 1000, 1200, 1500, 2000};
static const uint16_t SCROFF[] = {0, 60, 300, 600, 1800};
static const uint16_t PWROFF[] = {0, 600, 1800, 3600, 7200};
#define N(a) ((int)(sizeof(a) / sizeof((a)[0])))

// Index of the value v in a table: the exact one, else the first larger (wraps to 0).
#define NEAREST(tab, v)                                  \
  do {                                                   \
    for (int i_ = 0; i_ < N(tab); i_++)                  \
      if ((tab)[i_] >= (v)) return i_;                   \
    return 0;                                            \
  } while (0)

static int choice_count(int id) {
  switch (id) {
    case C_FONT: return 1 + DIGIT_FONT_COUNT;
    case C_UNITS: case C_NIGHTMODE: return 2;
  }
  return 5;  // all the tables have five
}

static int choice_get(int id) {
  const settings_t *c = settings();
  switch (id) {
    case C_BRIGHT: NEAREST(BRIGHT, c->contrast);
    case C_FONT: return c->digit_font <= DIGIT_FONT_COUNT ? c->digit_font : 0;
    case C_UNITS: return c->temp_f;
    case C_SAVERSTYLE: NEAREST(STYLES, c->saver_style);
    case C_SAVERAFTER: NEAREST(AFTER, c->screensaver_s);
    case C_BIGTILE:
      for (int i = 0; i < N(TILE); i++) if (TILE[i] == c->tile_big) return i;
      return 2;
    case C_ROTATE_S: NEAREST(ROT, c->rotate_s);
    case C_LEDLEVEL: NEAREST(LEDLV, c->led_level);
    case C_CO2AT: NEAREST(CO2AT, c->co2_alert_ppm);
    case C_NIGHTMODE: return c->night_mode ? 1 : 0;
    case C_SCREENOFF: NEAREST(SCROFF, c->display_off_s);
    case C_POWEROFF: NEAREST(PWROFF, c->power_off_s);
  }
  return 0;
}

static void choice_set(int id, int i) {
  settings_t *c = settings();
  switch (id) {
    case C_BRIGHT: c->contrast = BRIGHT[i]; break;
    case C_FONT: c->digit_font = (uint8_t)i; break;
    case C_UNITS: c->temp_f = i; break;
    case C_SAVERSTYLE: c->saver_style = STYLES[i]; break;
    case C_SAVERAFTER: c->screensaver_s = AFTER[i]; break;
    case C_BIGTILE: c->tile_big = TILE[i]; break;
    case C_ROTATE_S: c->rotate_s = ROT[i]; break;
    case C_LEDLEVEL: c->led_level = LEDLV[i]; break;
    case C_CO2AT: c->co2_alert_ppm = CO2AT[i]; break;
    case C_NIGHTMODE: c->night_mode = (uint8_t)i; break;
    case C_SCREENOFF: c->display_off_s = SCROFF[i]; break;
    case C_POWEROFF: c->power_off_s = PWROFF[i]; break;
  }
  settings_save();
}

static void minutes(char *out, size_t n, unsigned s) {
  if (!s) snprintf(out, n, "Never");
  else if (s < 60) snprintf(out, n, "%u s", s);
  else if (s < 3600) snprintf(out, n, "%u min", s / 60);
  else snprintf(out, n, "%u h", s / 3600);
}

static void choice_text(int id, int i, char *out, size_t n) {
  switch (id) {
    case C_FONT: snprintf(out, n, "%s", i ? digit_fonts[i - 1].name : "Classic"); return;
    case C_UNITS: snprintf(out, n, i ? "\xB0" "F" : "\xB0" "C"); return;
    case C_SAVERSTYLE: snprintf(out, n, "%s", saver_name(STYLES[i])); return;
    case C_SAVERAFTER: minutes(out, n, AFTER[i]); return;
    case C_BIGTILE: snprintf(out, n, "%s", TILE_NAME[i]); return;
    case C_ROTATE_S: snprintf(out, n, "%u s", ROT[i]); return;
    case C_CO2AT: snprintf(out, n, "%u", CO2AT[i]); return;
    case C_NIGHTMODE: snprintf(out, n, i ? "Off" : "Dim"); return;
    case C_SCREENOFF: minutes(out, n, SCROFF[i]); return;
    case C_POWEROFF: minutes(out, n, PWROFF[i]); return;
  }
  out[0] = 0;  // the brightness levels are drawn as bars
}

static void hhmm(char *out, size_t n, int m) {
  snprintf(out, n, "%02d:%02d", m / 60 % 24, m % 60);
}

static void info_text(int id, char *out, size_t n) {
  const settings_t *c = settings();
  net_status_t ns;
  hk_status_t hs;
  sensors_t d;
  out[0] = 0;
  switch (id) {
    case I_NIGHTHOURS: {
      char a[8], b[8];
      hhmm(a, sizeof a, c->night_from);
      hhmm(b, sizeof b, c->night_to);
      snprintf(out, n, "%s-%s", a, b);
      return;
    }
    case I_WIFI: case I_SIGNAL: case I_IP: case I_HOST:
      net_status(&ns);
      if (id == I_WIFI) snprintf(out, n, "%s", ns.ap_on ? "setup" : ns.ssid[0] ? ns.ssid : "not set");
      if (id == I_SIGNAL) {
        if (!ns.sta_up) snprintf(out, n, ns.ssid[0] ? "connecting" : "-");
        else snprintf(out, n, "%s %d dBm", ns.rssi >= -60 ? "good" : ns.rssi >= -72 ? "fair" : "weak", ns.rssi);
      }
      if (id == I_IP) snprintf(out, n, "%s", ns.sta_up ? ns.ip : ns.ap_on ? "192.168.4.1" : "-");
      if (id == I_HOST) snprintf(out, n, "%s.local", ns.host);
      return;
    case I_HKSTATE: case I_HKCODE:
      hk_status(&hs);
      if (id == I_HKSTATE) snprintf(out, n, !hs.running ? "off" : hs.paired ? "paired" : "not paired");
      else snprintf(out, n, "%s", hs.running && hs.code[0] ? hs.code : "-");
      return;
    case I_BATTERY: case I_POWER:
      sensors_get(&d);
      if (id == I_BATTERY) {
        if (!d.battery_mv) snprintf(out, n, "-");
        else snprintf(out, n, "%u%% %d.%02dV", d.battery_pct, d.battery_mv / 1000, d.battery_mv % 1000 / 10);
      } else {
        snprintf(out, n, d.usb ? (d.charging ? "USB, charging" : "USB") : "battery");
      }
      return;
    case I_NAME: snprintf(out, n, "%s", c->name); return;
    case I_FIRMWARE: snprintf(out, n, "%s", esp_app_get_description()->version); return;
    case I_UPTIME: {
      int64_t m = esp_timer_get_time() / 60000000;
      if (m >= 1440) snprintf(out, n, "%dd %dh", (int)(m / 1440), (int)(m % 1440 / 60));
      else if (m >= 60) snprintf(out, n, "%dh %dm", (int)(m / 60), (int)(m % 60));
      else snprintf(out, n, "%dm", (int)m);
      return;
    }
    case I_MEMORY:
      snprintf(out, n, "%u KB free", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
      return;
    case I_CONFIRM:
      snprintf(out, n, s_confirm == A_RESTART ? "The device restarts" : "Applies after a restart");
      return;
  }
}

// What a submenu row shows before its chevron.
static void sub_summary(int id, char *out, size_t n) {
  const settings_t *c = settings();
  out[0] = 0;
  if (id == M_NIGHT) snprintf(out, n, c->night_on ? "on" : "off");
  if (id == M_LIGHT) snprintf(out, n, c->led_on ? "on" : "off");
  if (id == M_HOMEKIT) info_text(I_HKSTATE, out, n);
  if (id == M_BATTERY) {
    sensors_t d;
    sensors_get(&d);
    if (d.battery_mv) snprintf(out, n, "%u%%", d.battery_pct);
  }
}

// --------------------------------------------------------------------------- drawing

// Shortens s with ".." until it fits maxw pixels.
static void fit(char *s, int maxw) {  // s has room for two more characters
  if (gfx_text_width(&font_small, s) <= maxw) return;
  for (size_t n = strlen(s); n > 1; n--) {
    s[n - 1] = 0;
    char t[64];
    snprintf(t, sizeof t, "%s..", s);
    if (gfx_text_width(&font_small, t) <= maxw) {
      strcpy(s, t);
      return;
    }
  }
}

static void chevron(int x, int y, bool left, uint8_t lv) {  // 4 x 7, its tip at x (right) / x-3
  for (int i = 0; i < 4; i++) {
    int dx = left ? 3 - i : i;
    gfx_pixel(x - 3 + dx, y + i, lv);
    gfx_pixel(x - 3 + dx, y + 6 - i, lv);
  }
}

// A switch 19 x 11 at (x, y): off an outline with the knob left, on filled with the knob (a
// hole) right; t between slides the knob.
static void switch_draw(int x, int y, float t, uint8_t fg, uint8_t bg) {
  const int w = 19, h = 11, k = 7;
  if (t >= 0.5f) {
    gfx_fill(x, y + 1, w, h - 2, fg);
    gfx_fill(x + 1, y, w - 2, h, fg);
  } else {
    gfx_hline(x + 1, y, w - 2, fg);
    gfx_hline(x + 1, y + h - 1, w - 2, fg);
    gfx_fill(x, y + 1, 1, h - 2, fg);
    gfx_fill(x + w - 1, y + 1, 1, h - 2, fg);
  }
  int kx = x + 2 + (int)lroundf(t * (w - 4 - k));
  gfx_fill(kx, y + 2, k, k, t >= 0.5f ? bg : fg);
}

// Five steps of a brightness as bars that grow, filled up to level i.
static void bars(int xr, int y, int i, uint8_t fg) {
  for (int b = 0; b < 5; b++) {
    int x = xr - (4 - b) * 5 - 3, bh = 3 + b * 2;
    if (b <= i) gfx_fill(x, y + 9 - bh, 3, bh, fg);
    else gfx_hline(x, y + 8, 3, fg);
  }
}

static void draw_row(int id, int y, bool sel, int right) {
  uint8_t fg = sel ? 0 : 15, bg = sel ? 15 : 0;
  const row_t *r = &ROW[id];
  int ty = y + 1;  // font_small line top: capitals rows +4..+10 of the row
  char v[48];
  int lx = 4;
  gfx_cut(sel);
  if (r->type == T_BACK) {
    chevron(7, y + 5, true, fg);
    lx = 12;
  }
  const char *label = id == I_CONFIRM ? "" : r->label;  // "Back" at the top too (it closes the menu)
  int lw = gfx_text(&font_small, lx, ty, label, fg, GFX_LEFT) - lx;
  int room = right - lx - lw - 8;  // for the value
  switch (r->type) {
    case T_SUB:
      chevron(right - 1, y + 5, false, fg);
      sub_summary(id, v, sizeof v);
      fit(v, room - 8);
      gfx_text(&font_small, right - 8, ty, v, fg, GFX_RIGHT);
      break;
    case T_TOGGLE: {
      float t = id == s_knob_id ? s_knob : toggle_get(id) ? 1.0f : 0.0f;
      switch_draw(right - 19, y + 3, t, fg, bg);
      break;
    }
    case T_CHOICE: {
      int i = choice_get(id);
      if (id == C_BRIGHT || id == C_LEDLEVEL) {
        bars(right, y + 3, i, fg);
      } else {
        choice_text(id, i, v, sizeof v);
        fit(v, room);
        gfx_text(&font_small, right, ty, v, fg, GFX_RIGHT);
      }
      break;
    }
    case T_ACTION:
      if (id == A_GAME_RUN || id == A_GAME_BALL || id == A_GAME_ROAD || id == A_GAME_SKY || id == A_GAME_STAR) {
        snprintf(v, sizeof v, "best %d",
                 id == A_GAME_RUN    ? game_run_best()
                 : id == A_GAME_BALL ? game_ball_best()
                 : id == A_GAME_ROAD ? game_road_best()
                 : id == A_GAME_SKY  ? game_sky_best()
                                     : game_star_best());
        gfx_text(&font_small, right, ty, v, fg, GFX_RIGHT);
      }
      break;
    case T_INFO:
      info_text(id, v, sizeof v);
      if (id == I_CONFIRM) {
        gfx_text(&font_small, GFX_W / 2, ty, v, fg, GFX_CENTER);
        break;
      }
      if (id == I_HOST && gfx_text_width(&font_small, v) > room) {
        char *dot = strstr(v, ".local");
        if (dot) *dot = 0;  // the name alone if the whole does not fit
      }
      fit(v, room);
      gfx_text(&font_small, right, ty, v, fg, GFX_RIGHT);
      break;
  }
  gfx_cut(false);
}

static int visible_top(int sel, int top, int n) {
  if (n <= ROWS) return 0;
  if (sel < top + 1) top = sel - 1;          // keep a row above the selection in view
  if (sel > top + ROWS - 2) top = sel - ROWS + 2;  // ... and one below
  if (top < 0) top = 0;
  if (top > n - ROWS) top = n - ROWS;
  return top;
}

// The current list: title, rows from scroll (rows, fractional while it moves), bar at hl.
static void draw_list(float hl, float scroll) {
  const uint8_t *l = list_of(CUR.menu);
  int n = list_len(l);
  gfx_text(&font_small, GFX_W / 2, 0, ROW[CUR.menu].label, 15, GFX_CENTER);
  if (s_depth > 0) chevron(6, 3, true, 15);
  for (int x = 1; x < GFX_W; x += 3) gfx_pixel(x, 13, 15);  // dotted: a fully lit row is dim on this panel
  bool bar = n > ROWS;
  int right = GFX_W - (bar ? 7 : 4);
  int off = (int)lroundf(scroll * ROW_H);
  gfx_clip(0, ROW_Y0, GFX_W, GFX_H - ROW_Y0);
  int hy = ROW_Y0 + (int)lroundf(hl * ROW_H) - off;
  // the bar: rounded ends (corner pixels left out)
  gfx_fill(1, hy, right + 2, ROW_H - 1, 15);
  gfx_fill(0, hy + 1, right + 4, ROW_H - 3, 15);
  for (int i = 0; i < n; i++) {
    int y = ROW_Y0 + i * ROW_H - off;
    if (y <= ROW_Y0 - ROW_H || y >= GFX_H) continue;
    // a row under the bar is drawn cut out; where the bar is between rows both parts show
    bool under = hy < y + ROW_H - 1 && hy + ROW_H - 1 > y;
    if (!under) {
      draw_row(l[i], y, false, right);
    } else {
      // draw twice, clipped: inside the bar cut out, outside lit
      int y0 = hy > ROW_Y0 ? hy : ROW_Y0, y1 = hy + ROW_H - 1;
      gfx_clip(0, y0, GFX_W, y1 - y0);
      draw_row(l[i], y, true, right);
      gfx_clip(0, ROW_Y0, GFX_W, y0 - ROW_Y0);
      draw_row(l[i], y, false, right);
      gfx_clip(0, y1, GFX_W, GFX_H - y1);
      draw_row(l[i], y, false, right);
      gfx_clip(0, ROW_Y0, GFX_W, GFX_H - ROW_Y0);
    }
  }
  gfx_noclip();
  if (bar) {  // where the view is in the list
    int track = GFX_H - ROW_Y0 - 2, th = track * ROWS / n;
    int ty = ROW_Y0 + 1 + (int)lroundf((track - th) * scroll / (n - ROWS));
    gfx_fill(GFX_W - 2, ty, 2, th, 15);
  }
}

// The HomeKit list loses a row once paired: keep the selection inside the list.
static void clamp_sel(void) {
  int n = list_len(list_of(CUR.menu));
  if (CUR.sel >= n) CUR.sel = n - 1;
  if (CUR.top > CUR.sel) CUR.top = CUR.sel;
}

void menu_draw(void) {
  clamp_sel();
  draw_list(s_hl >= 0 ? s_hl : CUR.sel, s_scroll >= 0 ? s_scroll : CUR.top);
}

static void frame_out(void) {
  gfx_bind(s_frame);
  gfx_clear();
  menu_draw();
  s_show(s_frame);
}

static float ease_out(float v) {
  return 1 - (1 - v) * (1 - v) * (1 - v);
}

// Runs the statements over ms with e easing out from 0 to 1, a frame each time round.
#define ANIMATE(ms, ...)                                                      \
  do {                                                                        \
    const int64_t t0_ = esp_timer_get_time();                                 \
    for (;;) {                                                                \
      float v_ = (float)(esp_timer_get_time() - t0_) / ((ms) * 1000.0f);      \
      if (v_ > 1.0f) v_ = 1.0f;                                               \
      float e = ease_out(v_);                                                 \
      __VA_ARGS__                                                             \
      if (v_ >= 1.0f) break;                                                  \
      vTaskDelay(1);                                                          \
    }                                                                         \
  } while (0)

void menu_slide(const uint8_t *from, const uint8_t *to, int dir) {
  ANIMATE(SLIDE_MS, {
    int off = (int)lroundf(e * GFX_W) / 2 * 2;  // whole bytes
    int ob = off / 2;
    for (int y = 0; y < GFX_H; y++) {
      uint8_t *d = s_frame + y * GFX_STRIDE;
      const uint8_t *f = from + y * GFX_STRIDE, *t = to + y * GFX_STRIDE;
      if (dir > 0) {  // `to` comes in from the right
        memcpy(d, f + ob, GFX_STRIDE - ob);
        memcpy(d + GFX_STRIDE - ob, t, ob);
      } else {
        memcpy(d, t + GFX_STRIDE - ob, ob);
        memcpy(d + ob, f, GFX_STRIDE - ob);
      }
    }
    s_show(s_frame);
  });
}

static void render_to(uint8_t *fb) {
  gfx_bind(fb);
  gfx_clear();
  menu_draw();
}

// Into submenu m (dir +1) or back out (-1), sliding.
static void enter(int m) {
  if (s_depth + 1 >= DEPTH_MAX) return;
  render_to(s_a);
  s_depth++;
  CUR.menu = m;
  CUR.sel = m == M_CONFIRM ? 1 : 0;
  CUR.top = 0;
  render_to(s_b);
  menu_slide(s_a, s_b, 1);
}

static bool leave(void) {
  if (s_depth == 0) return false;
  render_to(s_a);
  s_depth--;
  render_to(s_b);
  menu_slide(s_a, s_b, -1);
  return true;
}

static void move(int step) {
  const uint8_t *l = list_of(CUR.menu);
  int n = list_len(l);
  int from = CUR.sel, ftop = CUR.top;
  int to = ((from + step) % n + n) % n;
  int ttop = visible_top(to, ftop, n);
  int ms = abs(to - from) > 1 ? MOVE_MS + 60 : MOVE_MS;  // wrapping round goes the long way
  ANIMATE(ms, {
    s_hl = from + (to - from) * e;
    s_scroll = ftop + (ttop - ftop) * e;
    frame_out();
  });
  CUR.sel = to;
  CUR.top = ttop;
  s_hl = s_scroll = -1;
}

static void flip(int id) {
  bool on = !toggle_get(id);
  s_knob_id = id;
  ANIMATE(KNOB_MS, {
    s_knob = on ? e : 1 - e;
    frame_out();
  });
  s_knob_id = -1;
  toggle_set(id, on);
  ESP_LOGI(TAG, "%s %s", ROW[id].label, on ? "on" : "off");
}

menu_result_t menu_key(menu_key_t k) {
  clamp_sel();
  const uint8_t *l = list_of(CUR.menu);
  int id = l[CUR.sel];
  switch (k) {
    case MENU_NEXT: move(1); return MENU_STAY;
    case MENU_PREV: move(-1); return MENU_STAY;
    case MENU_BACK: return leave() ? MENU_STAY : MENU_CLOSED;
    case MENU_OK: break;
  }
  if (id == A_WIFISETUP) return MENU_WIFI_SETUP;  // its own screens (wifiui.c)
  if (id == A_HKQR) return MENU_HK_QR;
  switch (ROW[id].type) {
    case T_SUB: enter(id); break;
    case T_BACK: return leave() ? MENU_STAY : MENU_CLOSED;
    case T_TOGGLE:
      if (id == S_BTPROXY || id == S_HOMEKIT) {  // the radio memory is only set up at start
        s_confirm = id;
        enter(M_CONFIRM);
      } else {
        flip(id);
      }
      break;
    case T_CHOICE: {
      int i = (choice_get(id) + 1) % choice_count(id);
      choice_set(id, i);
      char v[24];
      choice_text(id, i, v, sizeof v);
      ESP_LOGI(TAG, "%s: %s", ROW[id].label, v);
      break;
    }
    case T_ACTION:
      if (id == A_GAME_RUN) return MENU_GAME;
      if (id == A_GAME_BALL) return MENU_GAME_BALL;
      if (id == A_GAME_ROAD) return MENU_GAME_ROAD;
      if (id == A_GAME_SKY) return MENU_GAME_SKY;
      if (id == A_GAME_STAR) return MENU_GAME_STAR;
      if (id == A_RESTART) {
        s_confirm = A_RESTART;
        enter(M_CONFIRM);
      }
      if (id == A_CONFIRM) {
        if (s_confirm != A_RESTART) {
          bool on = !toggle_get(s_confirm);
          toggle_set(s_confirm, on);
          ESP_LOGI(TAG, "%s %s, restarting", ROW[s_confirm].label, on ? "on" : "off");
        }
        return MENU_RESTART;
      }
      break;
  }
  return MENU_STAY;
}

menu_result_t menu_close(void) {
  return MENU_CLOSED;
}

// --------------------------------------------------------------------------- carousel page

// A gear: a filled ring of octagonal outline with eight teeth, a hole in the middle.
static void gear(int cx, int cy) {
  for (int y = -18; y <= 18; y++) {
    for (int x = -18; x <= 18; x++) {
      float ax = fabsf((float)x), ay = fabsf((float)y);
      float d = fmaxf(fmaxf(ax, ay), (ax + ay) * 0.70710678f);
      // distance to the nearest of the eight axes (0, 45, 90 ... degrees)
      float r0 = fminf(ax, ay), r1 = fabsf(ax - ay) * 0.70710678f;
      float ray = fminf(r0, r1);
      bool on = (d <= 12.5f || (d <= 17.0f && ray <= 3.6f)) && d > 5.5f;
      if (on) gfx_pixel(cx + x, cy + y, 15);
    }
  }
}

void menu_page(int dx, int dy) {
  gear(GFX_W / 2 + dx, 56 + dy);
  gfx_text(&font_medium, GFX_W / 2 + dx, 80 + dy, "Settings", 15, GFX_CENTER);
  gfx_text(&font_small, GFX_W / 2 + dx, 104 + dy, "tap the middle", 15, GFX_CENTER);
}
