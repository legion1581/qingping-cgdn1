// Joining a Wi-Fi network from the screen (wifiui.h): the list of networks found, a keyboard
// played with the finger along the strip, the phone route (a QR code that joins the setup access
// point) and WPS. The saved network stays saved until the new one has connected (net_try).
#include "wifiui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "sdkconfig.h"
#include "esp_timer.h"
#include "fonts.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "games.h"
#include "gfx.h"
#include "hk.h"
#include "net.h"
#include "qrcodegen.h"
#include "settings.h"
#include "touch.h"

static const char *TAG = "wifiui";

#define POS_LEFT 0xE1   // raw strip position at the left end
#define POS_RIGHT 0x09  // and at the right end
#define IDLE_MS (3 * 60 * 1000)
#define ROW_Y0 16
#define ROW_H 16
#define ROWS 7
#define MOVE_MS 90
#define DRAG_STEP 30

static QueueHandle_t s_q;
static uint8_t *s_fb;
static void (*s_show)(const uint8_t *fb);
static int64_t s_input;  // ms of the last touch

static int64_t now_ms(void) {
  return esp_timer_get_time() / 1000;
}

static void frame_begin(void) {
  gfx_bind(s_fb);
  gfx_clear();
}

static void frame_end(void) {
  s_show(s_fb);
}

static void shorten(char *s, int maxw);

static void title(const char *s) {
  char t[40];
  strlcpy(t, s, sizeof t - 2);
  shorten(t, GFX_W - 8);
  gfx_text(&font_small, GFX_W / 2, 0, t, 15, GFX_CENTER);
  for (int x = 1; x < GFX_W; x += 3) gfx_pixel(x, 13, 15);  // dotted: a fully lit row is dim on this panel
}

// The next touch event, or false. Any event counts as input.
static bool next_event(touch_event_t *e) {
  if (!xQueueReceive(s_q, e, 0)) return false;
  s_input = now_ms();
  return true;
}

static bool idle(void) {
  return now_ms() - s_input > IDLE_MS || ui_updating();
}

// Waits for the finger to leave the strip and drops what it queued.
static void settle(void) {
  while (touch_down()) vTaskDelay(pdMS_TO_TICKS(10));
  xQueueReset(s_q);
}

static void shorten(char *s, int maxw) {  // s has room for two more characters
  if (gfx_text_width(&font_small, s) <= maxw) return;
  for (size_t n = strlen(s); n > 1; n--) {
    s[n - 1] = 0;
    char t[48];
    snprintf(t, sizeof t, "%s..", s);
    if (gfx_text_width(&font_small, t) <= maxw) {
      strcpy(s, t);
      return;
    }
  }
}

// --------------------------------------------------------------------------- icons

static void lock_icon(int x, int y, uint8_t lv) {  // 7 x 9: a shackle over a body
  gfx_hline(x + 2, y, 3, lv);
  gfx_fill(x + 1, y + 1, 1, 3, lv);
  gfx_fill(x + 5, y + 1, 1, 3, lv);
  gfx_fill(x, y + 4, 7, 5, lv);
}

static void bars_icon(int xr, int y, int rssi, uint8_t lv) {  // four bars, 13 x 9, right edge xr
  int n = rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : 1;
  for (int b = 0; b < 4; b++) {
    int x = xr - 13 + b * 4, h = 3 + b * 2;
    if (b < n) gfx_fill(x, y + 9 - h, 2, h, lv);
    else gfx_hline(x, y + 8, 2, lv);
  }
}

static void check_icon(int x, int y, uint8_t lv) {  // 7 x 5
  for (int i = 0; i < 3; i++) gfx_pixel(x + i, y + 2 + i, lv);
  for (int i = 0; i < 5; i++) gfx_pixel(x + 2 + i, y + 4 - i, lv);
}

static void chevron(int x, int y, bool left, uint8_t lv) {  // 4 x 7
  for (int i = 0; i < 4; i++) {
    int dx = left ? 3 - i : i;
    gfx_pixel(x + dx, y + i, lv);
    gfx_pixel(x + dx, y + 6 - i, lv);
  }
}

static void del_icon(int x, int y, uint8_t lv) {  // 8 x 7: a tag pointing left with an x
  for (int i = 0; i < 4; i++) {
    gfx_pixel(x + 3 - i, y + i, lv);
    gfx_pixel(x + 3 - i, y + 6 - i, lv);
  }
  gfx_hline(x + 3, y, 5, lv);
  gfx_hline(x + 3, y + 6, 5, lv);
  gfx_fill(x + 7, y, 1, 7, lv);
  for (int i = 0; i < 3; i++) {
    gfx_pixel(x + 4 + i, y + 2 + i, lv);
    gfx_pixel(x + 6 - i, y + 2 + i, lv);
  }
}

// --------------------------------------------------------------------------- QR code

// Draws text as a QR code centred on (cx, cy), dark modules on a lit field with a two-module
// quiet zone, at the largest whole scale that fits size pixels.
static bool qr_draw(const char *text, int cx, int cy, int size) {
  uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(4)], tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(4)];
  if (!qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_LOW, 1, 4, qrcodegen_Mask_AUTO, true)) return false;
  int n = qrcodegen_getSize(qr), s = size / (n + 4);
  if (s < 1) return false;
  int w = (n + 4) * s, x0 = cx - w / 2, y0 = cy - w / 2;
  gfx_fill(x0, y0, w, w, 15);
  for (int y = 0; y < n; y++)
    for (int x = 0; x < n; x++)
      if (qrcodegen_getModule(qr, x, y)) gfx_fill(x0 + (x + 2) * s, y0 + (y + 2) * s, s, s, 0);
  return true;
}

// --------------------------------------------------------------------------- list

#define MAXN 12
enum { R_PHONE = 100, R_WPS, R_RESCAN, R_BACK };
static net_ap_t s_aps[MAXN];
static int s_n;
static int s_rows[MAXN + 4], s_nrows;

static void build_rows(void) {
  s_nrows = 0;
  for (int i = 0; i < s_n; i++) s_rows[s_nrows++] = i;
  s_rows[s_nrows++] = R_PHONE;
  s_rows[s_nrows++] = R_WPS;
  s_rows[s_nrows++] = R_RESCAN;
  s_rows[s_nrows++] = R_BACK;
}

static void scan_now(void) {
  frame_begin();
  title("Wi-Fi");
  gfx_text(&font_medium, GFX_W / 2, 50, "Searching", 15, GFX_CENTER);
  frame_end();
  s_n = net_scan(s_aps, MAXN);
  if (s_n < 0) s_n = 0;
#if CONFIG_CGDN1_BT_PVHCI
  // Simulator builds: its emulated networks are all open; a made-up secure one exercises the
  // keyboard and a failed join.
  if (s_n < MAXN) s_aps[s_n++] = (net_ap_t){"Sim WPA", -58, true};
#endif
  ESP_LOGI(TAG, "%d networks", s_n);
  build_rows();
}

static void draw_row(int r, int y, bool sel, int right) {
  uint8_t fg = sel ? 0 : 15;
  gfx_cut(sel);
  char v[44];
  if (r < MAXN) {
    const net_ap_t *a = &s_aps[r];
    bars_icon(right, y + 3, a->rssi, fg);
    int lx = right - 13 - 4;
    if (a->secure) {
      lock_icon(lx - 7, y + 3, fg);
      lx -= 11;
    }
    net_status_t ns;
    net_status(&ns);
    int nx = 4;
    if (ns.sta_up && !strcmp(ns.ssid, a->ssid)) {  // the network it is on
      check_icon(3, y + 5, fg);
      nx = 13;
    }
    strlcpy(v, a->ssid, sizeof v - 2);
    shorten(v, lx - nx - 4);
    gfx_text(&font_small, nx, y + 1, v, fg, GFX_LEFT);
  } else if (r == R_BACK) {
    chevron(4, y + 4, true, fg);
    gfx_text(&font_small, 12, y + 1, "Back", fg, GFX_LEFT);
  } else {
    const char *l = r == R_PHONE ? "Set up with phone" : r == R_WPS ? "WPS button" : "Search again";
    gfx_text(&font_small, 4, y + 1, l, fg, GFX_LEFT);
    if (r != R_RESCAN) chevron(right - 4, y + 4, false, fg);
  }
  gfx_cut(false);
}

static void draw_list(float hl, float scroll) {
  frame_begin();
  title(s_n ? "Choose a network" : "No networks found");
  bool bar = s_nrows > ROWS;
  int right = GFX_W - (bar ? 7 : 4);
  int off = (int)lroundf(scroll * ROW_H);
  int hy = ROW_Y0 + (int)lroundf(hl * ROW_H) - off;
  gfx_clip(0, ROW_Y0, GFX_W, GFX_H - ROW_Y0);
  gfx_fill(1, hy, right + 2, ROW_H - 1, 15);
  gfx_fill(0, hy + 1, right + 4, ROW_H - 3, 15);
  for (int i = 0; i < s_nrows; i++) {
    int y = ROW_Y0 + i * ROW_H - off;
    if (y <= ROW_Y0 - ROW_H || y >= GFX_H) continue;
    bool under = hy < y + ROW_H - 1 && hy + ROW_H - 1 > y;
    if (!under) {
      draw_row(s_rows[i], y, false, right);
      continue;
    }
    int y0 = hy > ROW_Y0 ? hy : ROW_Y0, y1 = hy + ROW_H - 1;
    gfx_clip(0, y0, GFX_W, y1 - y0);
    draw_row(s_rows[i], y, true, right);
    gfx_clip(0, ROW_Y0, GFX_W, y0 - ROW_Y0);
    draw_row(s_rows[i], y, false, right);
    gfx_clip(0, y1, GFX_W, GFX_H - y1);
    draw_row(s_rows[i], y, false, right);
    gfx_clip(0, ROW_Y0, GFX_W, GFX_H - ROW_Y0);
  }
  gfx_noclip();
  if (bar) {
    int track = GFX_H - ROW_Y0 - 2, th = track * ROWS / s_nrows;
    int ty = ROW_Y0 + 1 + (int)lroundf((track - th) * scroll / (s_nrows - ROWS));
    gfx_fill(GFX_W - 2, ty, 2, th, 15);
  }
  frame_end();
}

static int s_sel, s_top;

static int view_top(int sel, int top) {
  if (s_nrows <= ROWS) return 0;
  if (sel < top + 1) top = sel - 1;
  if (sel > top + ROWS - 2) top = sel - ROWS + 2;
  if (top < 0) top = 0;
  if (top > s_nrows - ROWS) top = s_nrows - ROWS;
  return top;
}

static void move(int step) {
  int from = s_sel, ftop = s_top;
  int to = ((from + step) % s_nrows + s_nrows) % s_nrows;
  int ttop = view_top(to, ftop);
  int ms = abs(to - from) > 1 ? MOVE_MS + 60 : MOVE_MS;
  int64_t t0 = esp_timer_get_time();
  for (;;) {
    float v = (esp_timer_get_time() - t0) / (ms * 1000.0f);
    if (v > 1) v = 1;
    float e = 1 - (1 - v) * (1 - v) * (1 - v);
    draw_list(from + (to - from) * e, ftop + (ttop - ftop) * e);
    if (v >= 1) break;
    vTaskDelay(1);
  }
  s_sel = to;
  s_top = ttop;
}

// The finger moving along the strip moves the selection a row per DRAG_STEP of travel.
static void follow_drag(void) {
  int done = 0;
  for (;;) {
    touch_event_t e;
    if (next_event(&e)) return;  // the release (or anything else) ends it
    int travel;
    if (touch_travel(&travel)) {
      int want = -travel / DRAG_STEP;  // toward the right end = down
      for (; done < want; done++) move(1);
      for (; done > want; done--) move(-1);
      s_input = now_ms();
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// --------------------------------------------------------------------------- keyboard

// Twelve characters a set, all of printable ASCII in eight sets. The cells along the strip:
// previous set, the set's characters, next set, delete, done.
static const char *const SETS[] = {"abcdefghijkl", "mnopqrstuvwx", "yz0123456789", "ABCDEFGHIJKL",
                                   "MNOPQRSTUVWX", "YZ !@#$%&*-_", ".,?+=/:;'\"()", "<>[]{}~^`|\\"};
static const char *const SET_NAME[] = {"a - l", "m - x", "y z 0 - 9", "A - L", "M - X", "Y Z symbols",
                                       "symbols", "symbols"};
#define NSETS 8
#define CELLS 16
#define CELL_W 10
#define C_PREV 0
#define C_NEXT 13
#define C_DEL 14
#define C_DONE 15
#define KB_Y 104

static int finger_cell(int cur) {
  if (!touch_down()) return -1;
  uint8_t pos, flags;
  touch_last(&pos, &flags);
  float u = (float)(POS_LEFT - (int)pos) / (float)(POS_LEFT - POS_RIGHT);
  if (u < 0) u = 0;
  if (u > 1) u = 1;
  float x = u * (GFX_W - 0.01f);
  int c = (int)(x / CELL_W);
  if (cur >= 0 && c != cur && x >= cur * CELL_W - 3 && x < (cur + 1) * CELL_W + 3) c = cur;  // hysteresis
  return c;
}

static char cell_char(int set, int c) {
  if (c < 1 || c > 12) return 0;
  const char *s = SETS[set];
  return (int)strlen(s) >= c ? s[c - 1] : 0;
}

static void draw_cell(int set, int c, bool lit) {
  int x = c * CELL_W, y = KB_Y;
  uint8_t fg = lit ? 0 : 15;
  if (lit) gfx_fill(x, y, CELL_W, GFX_H - y, 15);
  gfx_cut(lit);
  char ch = cell_char(set, c);
  if (c == C_PREV) chevron(x + 3, y + 8, true, fg);
  else if (c == C_NEXT) chevron(x + 3, y + 8, false, fg);
  else if (c == C_DEL) del_icon(x + 1, y + 8, fg);
  else if (c == C_DONE) check_icon(x + 1, y + 9, fg);
  else if (ch == ' ') {  // space: an open box
    gfx_hline(x + 2, y + 15, 6, fg);
    gfx_fill(x + 2, y + 12, 1, 3, fg);
    gfx_fill(x + 7, y + 12, 1, 3, fg);
  } else if (ch) {
    char s[2] = {ch, 0};
    gfx_text(&font_small, x + CELL_W / 2, y + 5, s, fg, GFX_CENTER);
  }
  gfx_cut(false);
}

static void draw_keyboard(const char *ssid, const char *pass, int set, int cell, const char *note) {
  frame_begin();
  title(ssid);
  // the password, its end in view, with a cursor
  int w = gfx_text_width(&font_small, pass);
  const char *p = pass;
  while (w > GFX_W - 10 && *p) w = gfx_text_width(&font_small, ++p);
  int x = gfx_text(&font_small, 3, 17, p, 15, GFX_LEFT) + 3;
  if ((now_ms() / 500) & 1) gfx_fill(x + 1, 19, 1, 10, 15);
  for (int i = 1; i < GFX_W; i += 3) gfx_pixel(i, 32, 15);
  // what the finger is on, large
  char ch = cell >= 0 ? cell_char(set, cell) : 0;
  if (note) {
    gfx_text(&font_small, GFX_W / 2, 58, note, 15, GFX_CENTER);
  } else if (ch && ch != ' ') {
    char s[2] = {ch, 0};
    gfx_vtext(GFX_W / 2, 42, 5, 2, s, 15, GFX_CENTER);
  } else if (cell >= 0) {
    const char *word = ch == ' ' ? "space" : cell == C_PREV ? "previous set" : cell == C_NEXT ? "next set"
                       : cell == C_DEL ? (pass[0] ? "delete" : "back") : cell == C_DONE ? "join" : "";
    gfx_text(&font_medium, GFX_W / 2, 52, word, 15, GFX_CENTER);
  } else {
    gfx_text(&font_small, GFX_W / 2, 48, "slide to a letter,", 15, GFX_CENTER);
    gfx_text(&font_small, GFX_W / 2, 62, "lift to type it", 15, GFX_CENTER);
  }
  char lab[24];
  snprintf(lab, sizeof lab, "%s   %d/%d", SET_NAME[set], set + 1, NSETS);
  gfx_text(&font_small, GFX_W / 2, 86, lab, 15, GFX_CENTER);
  for (int c = 0; c < CELLS; c++) draw_cell(set, c, c == cell);
  frame_end();
}

// Types a password with the finger: slide along the strip to a cell, lift to type it. Returns
// true with pass filled (Done), false to go back (delete with nothing typed).
static bool keyboard(const char *ssid, char *pass, size_t len) {
  int set = 0, cell = -1;
  int hist[8] = {-1, -1, -1, -1, -1, -1, -1, -1}, hi = 0;  // the cell each 10 ms while down
  int64_t down_at = 0, note_until = 0;
  const char *note = NULL;
  settle();
  for (;;) {
    touch_event_t e;
    while (next_event(&e)) {
    }
    if (idle()) return false;
    int c = finger_cell(cell);
    if (c >= 0) {
      if (cell < 0) down_at = now_ms();
      s_input = now_ms();
      hist[hi++ & 7] = c;
    } else if (cell >= 0) {
      // lifted: the cell from a few readings back (lifting the finger shifts the last ones)
      int pick = hist[(hi - 4) & 7] >= 0 ? hist[(hi - 4) & 7] : cell;
      if (now_ms() - down_at >= 60) {
        size_t n = strlen(pass);
        char ch = cell_char(set, pick);
        if (pick == C_PREV) set = (set + NSETS - 1) % NSETS;
        else if (pick == C_NEXT) set = (set + 1) % NSETS;
        else if (pick == C_DEL) {
          if (!n) return false;
          pass[n - 1] = 0;
        } else if (pick == C_DONE) {
          if (n >= 8 || n == 0) return true;
          note = "8 or more characters";
          note_until = now_ms() + 1500;
        } else if (ch && n + 1 < len) {
          pass[n] = ch;
          pass[n + 1] = 0;
        }
      }
      for (int i = 0; i < 8; i++) hist[i] = -1;
    }
    cell = c;
    if (note && now_ms() > note_until) note = NULL;
    draw_keyboard(ssid, pass, set, cell, note);
    vTaskDelay(pdMS_TO_TICKS(15));
  }
}

// --------------------------------------------------------------------------- joining

// A message in the large font (on two lines when it does not fit one), a smaller line under it.
static void center2(const char *a, const char *b) {
  if (a && gfx_text_width(&font_medium, a) <= GFX_W - 4) {
    gfx_text(&font_medium, GFX_W / 2, 40, a, 15, GFX_CENTER);
  } else if (a) {
    char l[40];
    strlcpy(l, a, sizeof l);
    char *cut = NULL;  // the space nearest the middle
    for (char *s = l; *s; s++)
      if (*s == ' ' && (!cut || abs((int)(s - l) * 2 - (int)strlen(l)) < abs((int)(cut - l) * 2 - (int)strlen(l)))) cut = s;
    if (cut) {
      *cut = 0;
      gfx_text(&font_medium, GFX_W / 2, 26, l, 15, GFX_CENTER);
      gfx_text(&font_medium, GFX_W / 2, 46, cut + 1, 15, GFX_CENTER);
    } else {
      gfx_text(&font_small, GFX_W / 2, 44, a, 15, GFX_CENTER);
    }
  }
  if (b) gfx_text(&font_small, GFX_W / 2, 74, b, 15, GFX_CENTER);
}

// Shows the try as it goes. True once connected (and saved), false when it failed (message
// shown; a tap goes on).
static bool joining(const char *ssid) {
  int64_t t0 = now_ms();
  for (;;) {
    uint16_t why;
    net_try_t st = net_try_state(&why);
    touch_event_t e;
    bool tap = false;
    while (next_event(&e)) tap |= e.kind == TOUCH_TAP;
    frame_begin();
    title(st == NET_TRY_WPS ? "WPS" : ssid[0] ? ssid : net_try_ssid());
    if (st == NET_TRY_WPS) {
      int left = 120 - (int)((now_ms() - t0) / 1000);
      char t[24];
      snprintf(t, sizeof t, "%d:%02d left", left < 0 ? 0 : left / 60, left < 0 ? 0 : left % 60);
      gfx_text(&font_small, GFX_W / 2, 30, "Press the WPS button", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 44, "on your router", 15, GFX_CENTER);
      gfx_text(&font_medium, GFX_W / 2, 66, t, 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 108, "touch to cancel", 15, GFX_CENTER);
      frame_end();
      if (tap) {
        net_try_cancel();
        return false;
      }
    } else if (st == NET_TRY_BUSY) {
      int dots = (int)((now_ms() / 400) % 4);
      char t[16] = "Joining";
      for (int i = 0; i < dots; i++) strcat(t, ".");
      gfx_text(&font_medium, 46, 44, t, 15, GFX_LEFT);
      int64_t el = now_ms() - t0;
      int w = (int)(el * 110 / 25000);
      gfx_frame(24, 74, 112, 7, 15);
      gfx_fill(26, 76, w > 108 ? 108 : w, 3, 15);
      frame_end();
    } else if (st == NET_TRY_OK) {
      net_try_done();
      char ip[40];
      snprintf(ip, sizeof ip, "%s", net_ip());
      ESP_LOGI(TAG, "joined %s", settings()->ssid);
      for (int64_t until = now_ms() + 5000; now_ms() < until;) {
        frame_begin();
        title(settings()->ssid);
        center2("Connected", ip);
        gfx_text(&font_small, GFX_W / 2, 108, "saved", 15, GFX_CENTER);
        frame_end();
        if (next_event(&e) && e.kind == TOUCH_TAP) break;
        vTaskDelay(pdMS_TO_TICKS(50));
      }
      return true;
    } else {  // failed (or cancelled)
      net_try_done();
      const char *msg = why == NET_WPS_TIMEOUT ? "No router answered"
                        : why == NET_WPS_OVERLAP ? "More than one router"
                        : why == NET_WPS_FAILED ? "WPS failed"
                        : (why == 15 || why == 202 || why == 204 || why == 2 || why == 14) ? "Wrong password?"
                        : (why == 201 || why == 210 || why == 211) ? "Network not found"
                        : "Could not join";
      ESP_LOGI(TAG, "%s (%u)", msg, why);
      settle();
      for (;;) {
        frame_begin();
        title(ssid[0] ? ssid : "Wi-Fi");
        center2(msg, settings()->ssid[0] ? "the saved network is back" : NULL);
        gfx_text(&font_small, GFX_W / 2, 108, "touch to go on", 15, GFX_CENTER);
        frame_end();
        if ((next_event(&e) && (e.kind == TOUCH_TAP || e.kind == TOUCH_LONG)) || idle()) break;
        vTaskDelay(pdMS_TO_TICKS(50));
      }
      settle();
      return false;
    }
    if (ui_updating()) {
      net_try_cancel();
      return false;
    }
    vTaskDelay(pdMS_TO_TICKS(40));
  }
}

// --------------------------------------------------------------------------- phone

// The setup access point and a QR code that joins it; then a second one that opens its page.
// Ends when the page has saved a network that connected, on a touch, or after 10 minutes.
static bool phone(void) {
  net_setup_mode(true);
  net_status_t ns;
  net_status(&ns);
  char was[33];
  strlcpy(was, ns.ssid, sizeof was);
  bool saw_down = false;
  int64_t until = now_ms() + 10 * 60 * 1000;
  settle();
  bool ok = false;
  for (;;) {
    net_status(&ns);
    if (ns.ap_clients && !ns.sta_up) saw_down = true;  // the page saved a network: reconnecting
    if (ns.sta_up && (saw_down || strcmp(ns.ssid, was))) ok = true;
    frame_begin();
    char q[64];
    bool joined = ns.ap_clients > 0;
    if (!ns.ap_on && !ok) {
      title("Set up with phone");
      center2("Starting", NULL);
    } else if (!joined) {
      snprintf(q, sizeof q, "WIFI:S:%s;;", ns.ap_ssid);
      qr_draw(q, 58, 64, 128);
      int x = 135;
      gfx_text(&font_small, x, 28, "Scan", 15, GFX_CENTER);
      gfx_text(&font_small, x, 42, "with", 15, GFX_CENTER);
      gfx_text(&font_small, x, 56, "your", 15, GFX_CENTER);
      gfx_text(&font_small, x, 70, "phone", 15, GFX_CENTER);
    } else {
      qr_draw("http://192.168.4.1/", 58, 64, 128);
      int x = 135;
      gfx_text(&font_small, x, 28, "Then", 15, GFX_CENTER);
      gfx_text(&font_small, x, 42, "open", 15, GFX_CENTER);
      gfx_text(&font_small, x, 56, "the", 15, GFX_CENTER);
      gfx_text(&font_small, x, 70, "page", 15, GFX_CENTER);
    }
    frame_end();
    touch_event_t e;
    if (ok) break;
    if ((next_event(&e) && e.kind == TOUCH_TAP) || now_ms() > until || ui_updating()) break;
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  net_setup_mode(false);
  if (ok) {
    ESP_LOGI(TAG, "the phone set up %s", ns.ssid);
    for (int64_t t = now_ms() + 5000; now_ms() < t;) {
      frame_begin();
      title(ns.ssid);
      center2("Connected", net_ip());
      frame_end();
      touch_event_t e;
      if (next_event(&e) && e.kind == TOUCH_TAP) break;
      vTaskDelay(pdMS_TO_TICKS(50));
    }
  }
  settle();
  return ok;
}

// --------------------------------------------------------------------------- the flow

void wifi_join(QueueHandle_t q, uint8_t *fb, void (*show)(const uint8_t *fb)) {
  s_q = q;
  s_fb = fb;
  s_show = show;
  s_input = now_ms();
  s_sel = s_top = 0;
  ESP_LOGI(TAG, "join a network");
  settle();
  scan_now();
  draw_list(s_sel, s_top);
  int64_t drawn = now_ms();
  for (;;) {
    if (idle()) break;
    touch_event_t e;
    if (!next_event(&e)) {
      if (now_ms() - drawn > 1000) {  // the tick on the network it is on follows the connection
        draw_list(s_sel, s_top);
        drawn = now_ms();
      }
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }
    if (e.kind == TOUCH_DRAG) {
      follow_drag();
      draw_list(s_sel, s_top);
      continue;
    }
    if (e.kind == TOUCH_LONG && e.zone == 1) break;  // back to the menu
    if (e.kind != TOUCH_TAP) continue;
    if (e.zone != 1) {
      move(e.zone == 0 ? 1 : -1);  // right end = down
      continue;
    }
    int r = s_rows[s_sel];
    bool done = false;
    if (r == R_BACK) break;
    if (r == R_RESCAN) {
      scan_now();
      s_sel = s_top = 0;
    } else if (r == R_PHONE) {
      done = phone();
    } else if (r == R_WPS) {
      net_wps_start();  // on failure the state says so and joining() shows it
      done = joining("");
    } else {
      const net_ap_t *a = &s_aps[r];
      char pass[65] = "";
      for (;;) {
        if (a->secure && !keyboard(a->ssid, pass, sizeof pass)) break;
        net_try(a->ssid, pass);
        if ((done = joining(a->ssid)) || !a->secure || idle()) break;
      }
      memset(pass, 0, sizeof pass);
    }
    if (done || idle()) break;
    settle();
    draw_list(s_sel, s_top);
    drawn = now_ms();
  }
  settle();
  ESP_LOGI(TAG, "left");
}

// --------------------------------------------------------------------------- HomeKit

void homekit_qr(QueueHandle_t q, uint8_t *fb, void (*show)(const uint8_t *fb)) {
  s_q = q;
  s_fb = fb;
  s_show = show;
  s_input = now_ms();
  settle();
  hk_status_t hs;
  hk_status(&hs);
  ESP_LOGI(TAG, "HomeKit QR code");
  int64_t until = now_ms() + 2 * 60 * 1000;
  while (now_ms() < until && !ui_updating()) {
    hk_status(&hs);
    frame_begin();
    if (hs.paired) {  // the Home app has just added it
      title("HomeKit");
      center2("Paired", NULL);
      frame_end();
      vTaskDelay(pdMS_TO_TICKS(2500));
      break;
    }
    qr_draw(hs.payload, 52, 64, 104);
    // the code as on the label: three groups down the right
    char g[3][4] = {{0}};
    int k = 0, j = 0;
    for (const char *p = hs.code; *p && k < 3; p++) {
      if (*p == '-') {
        k++;
        j = 0;
      } else if (j < 3) {
        g[k][j++] = *p;
      }
    }
    gfx_text(&font_small, 132, 14, "HomeKit", 15, GFX_CENTER);
    for (int i = 0; i < 3; i++) gfx_text(&font_medium, 132, 36 + i * 22, g[i], 15, GFX_CENTER);
    gfx_text(&font_small, 132, 108, "scan", 15, GFX_CENTER);
    frame_end();
    touch_event_t e;
    if (next_event(&e) && (e.kind == TOUCH_TAP || e.kind == TOUCH_LONG)) break;
    vTaskDelay(pdMS_TO_TICKS(200));
  }
  settle();
}
