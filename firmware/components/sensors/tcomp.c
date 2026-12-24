// Stock's temperature self-heating compensation (Qingping 4.8.5, Sensor_Temp_Humi_Temp_Fix_Task),
// ported from its disassembly; see docs/hardware.md "Temperature compensation". The model is
// raw SHT4x temperature plus five heat-source curves of time; it runs once a second.

#include "memwatch.h"
#include "tcomp.h"

#include <math.h>
#include <string.h>
#include "esp_flash.h"
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "tcomp";

// Piecewise cubics, value / 10000 in degrees C. Constants exactly as stock stores them.
typedef struct {
  double t1, a[2], b[6];
} model3_t;
typedef struct {
  double tmax, k, c[3];
} model2_t;

static const model3_t PRE = {1200, {10.288467313132514, -24778.832215649065},
                             {-63.89875545624044, 0.038722865402681175, -9.578169525070734e-06,
                              -14.76911061946425, 0.002048246327797731, -9.423988878154432e-08}};
static const model3_t CHG = {2000, {-5.895304541018959, -50136.197864496324},
                             {-111.93648927230642, 0.09037562449514912, -2.8655718423920007e-05,
                              -6.100628223515754, 0.0006464288432308507, 0.0}};
static const model3_t DONE = {6000, {-60292.9664820073, -302448.55028207874},
                              {6.841134842508077, -0.0016753264405149615, 2.2600454574472906e-07,
                               84.8684530552672, -0.007906957677746823, 2.438464861143075e-07}};
static const model2_t DIS = {3600, 16.32204328517696,
                             {8.456100837633594, -0.004002620029362993, 5.993886915689473e-07}};
static const model2_t BRIGHT = {100, 0, {-100.0, 0, 0}};

#define ON_MAX 8000
#define CHG_MAX 7000
#define DONE_MAX 13000
#define DIS_MAX 3600
#define BR_MAX 2000

static double m3(const model3_t *m, double t) {
  int k = t <= m->t1 ? 0 : 1;
  return (m->a[k] + m->b[3 * k] * t + m->b[3 * k + 1] * t * t + m->b[3 * k + 2] * t * t * t) / 10000.0;
}

static double m2(const model2_t *m, double t) {
  if (t > m->tmax) t = m->tmax;
  return (m->k + m->c[0] * t + m->c[1] * t * t + m->c[2] * t * t * t) / 10000.0;
}

static struct {
  bool ready;
  int16_t on, chg, dis, br;
  uint8_t mode;  // 0 on battery, 1 charging, 2 charged on USB
  int8_t bs;     // battery % when charging began
  float last;    // previous output, -100 before the first
  float x, y;
} st;

static int clampi(int v, int lo, int hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

// Charging-curve time, or for the other modes the time on the "charging done" curve.
static int ceff(void) {
  if (st.mode == 1) return st.chg;
  return (int16_t)truncf(DONE_MAX - (float)st.chg * DONE_MAX / CHG_MAX);
}

// Moves from the charging curve to the equivalent point of the "done" curve, and back.
static int to_done(int c) {
  if (c >= CHG_MAX) return CHG_MAX;
  float v = (float)m3(&CHG, c);
  for (int i = 0; i < DONE_MAX; i += 10) {
    if (m3(&DONE, i) > v) return (int16_t)truncf((float)((DONE_MAX - i) * CHG_MAX) / DONE_MAX);
  }
  return c;
}

static int to_chg(int c) {
  if (c >= DONE_MAX) return 0;
  float v = (float)m3(&DONE, c);
  for (int i = 0; i < CHG_MAX; i += 10) {
    if (m3(&CHG, i) < v) return i;
  }
  return c;
}

// Saved state, as stock keeps it in its config store: preheat seconds (id 22), display
// brightness % (23), raw temperature x100 at save time (24, "iPowerOffTemper") and the
// charging weight (26: charging seconds, or minus them when not charging, -1 for none).
typedef struct {
  int16_t on, lcd, t100, w;
} saved_t;

// Stock's TLV config store, page A or B at 0x3D0000/0x3D1000 (u16 magic 0x55AA, u32 length
// at +4, then u32 id, u32 len, data). Used once, the first time this firmware runs.
static bool stock_saved(saved_t *s) {
  static const uint32_t pages[] = {0x3D0000, 0x3D1000};
  for (int p = 0; p < 2; p++) {
    uint8_t hdr[8];
    if (flash_read_safe(pages[p], hdr, sizeof(hdr)) != ESP_OK) continue;
    uint16_t magic = hdr[0] | hdr[1] << 8;
    uint32_t len = hdr[4] | hdr[5] << 8 | hdr[6] << 16 | (uint32_t)hdr[7] << 24;
    if ((magic != 0x55AA && magic != 0xAA55) || len > 0x1000 - 8) continue;
    int found = 0;
    for (uint32_t o = 8; o + 8 <= 8 + len;) {
      uint32_t rec[2];
      if (flash_read_safe(pages[p] + o, rec, sizeof(rec)) != ESP_OK) break;
      int16_t v = 0;
      if (rec[1] == 2 && flash_read_safe(pages[p] + o + 8, &v, 2) == ESP_OK) {
        switch (rec[0]) {
          case 22: s->on = v; found |= 1; break;
          case 23: s->lcd = v; found |= 2; break;
          case 24: s->t100 = v; found |= 4; break;
          case 26: s->w = v; found |= 8; break;
        }
      }
      if (rec[1] > 0x1000) break;
      o += 8 + rec[1];
    }
    if (found) return true;
  }
  return false;
}

void tcomp_init(float t_raw) {
  saved_t s = {3600, 100, 0, 0};  // stock's defaults
  const char *from = "defaults";
  nvs_handle_t h;
  size_t n = sizeof(s);
  if (nvs_open("tcomp", NVS_READONLY, &h) == ESP_OK) {
    if (nvs_get_blob(h, "state", &s, &n) == ESP_OK && n == sizeof(s)) from = "saved";
    nvs_close(h);
  }
  if (strcmp(from, "saved") != 0 && stock_saved(&s)) from = "previous firmware's store";
  int cur = (int)lroundf(t_raw * 100);
  ESP_LOGI(TAG, "init from %s: on %d s, display %d %%, off temp %.2f C (now %.2f), weight %d", from, s.on,
           s.lcd, s.t100 / 100.0, cur / 100.0, s.w);

  memset(&st, 0, sizeof(st));
  st.mode = 2;
  st.last = -100.0f;
  // Equivalent preheat time: resume if the board is still as warm as when it was switched
  // off, otherwise the point of the preheat curve that matches how far it has cooled.
  float diff = (float)((cur - s.t100) / 100.0);
  int r = s.on;
  if (diff < 0) {
    float f1 = (float)m3(&PRE, s.on) - diff;
    if (f1 >= 0) {
      r = 0;
    } else {
      for (int i = 0; i < s.on; i += 60) {
        if (m3(&PRE, i) < f1) {
          r = i;
          break;
        }
      }
    }
  }
  st.on = (int16_t)clampi(r, 0, ON_MAX);
  int a = s.lcd * 20;
  if (st.on < s.on) a = (int)((1.0 - (double)(s.on - st.on) / ON_MAX) * a);
  st.br = (int16_t)clampi(a, 0, BR_MAX);
  int w = s.w;
  st.mode = 1;
  if (w < 0) {
    w = -w;
    st.mode = 2;
  }
  if (st.on < s.on) w = st.on - s.on + w;
  st.chg = (int16_t)clampi(w, 0, CHG_MAX);
  st.ready = true;
}

bool tcomp_ready(void) {
  return st.ready;
}

void tcomp_step(float t_raw, int state, int batt_pct, bool display_on) {
  st.on = (int16_t)(st.on < ON_MAX ? st.on + 1 : ON_MAX);
  int c = ceff();
  switch (state) {
    case 0:
      if (c > 0.8 * DONE_MAX) st.bs = 0;
      if (st.mode == 1) st.chg = (int16_t)clampi(to_done(c), 0, CHG_MAX);
      st.dis = (int16_t)clampi(st.dis + 1, 0, DIS_MAX);
      st.chg = (int16_t)clampi(st.chg - 1, 0, CHG_MAX);
      break;
    case 1:
      if (st.mode != 1) {
        if (st.mode == 0 && c > 0.7 * DONE_MAX) st.bs = (int8_t)clampi(batt_pct, 0, 100);
        st.chg = (int16_t)clampi(to_chg(c), 0, CHG_MAX);
      }
      st.chg = (int16_t)clampi((int)(200.0 / (200 - st.bs) + st.chg), 0, CHG_MAX);
      st.dis = (int16_t)clampi(st.dis - 2, 0, DIS_MAX);
      break;
    default:
      if (c > 0.8 * DONE_MAX) st.bs = 0;
      if (st.mode == 1) st.chg = (int16_t)clampi(to_done(c), 0, CHG_MAX);
      st.chg = (int16_t)clampi(st.chg - 1, 0, CHG_MAX);
      st.dis = (int16_t)clampi(st.dis - 1, 0, DIS_MAX);
      break;
  }
  st.mode = (uint8_t)state;
  // The display's heat follows its on/off state slowly (0..100 % over 2000 s).
  int tgt = display_on ? 100 : 0;
  if (st.br / 20 < tgt) st.br++;
  if (tgt < st.br / 20) st.br--;
  st.br = (int16_t)clampi(st.br, 0, BR_MAX);

  int lcd = st.br / 20;
  int bs = clampi(st.bs, 0, 100);
  double p = m3(&PRE, st.on);
  double cc = st.mode == 1 ? m3(&CHG, st.chg) : m3(&DONE, ceff());
  double d = m2(&DIS, st.dis);
  double b = m2(&BRIGHT, lcd);
  float x = (float)((float)((float)(t_raw + p) + d) + b);  // without the charging term
  float y = (float)(cc * (300 - bs) / 300.0 + x);
  if (-100.0f < st.last) {  // big jumps move 0.3 C a second
    if (y < st.last && st.last - y > 3.0f) {
      y = (float)(st.last - 0.3);
    } else if (st.last < y && y - st.last > 3.0f) {
      y = (float)(st.last + 0.3);
    }
  }
  st.last = y;
  st.x = x;
  st.y = y;
}

float tcomp_temp(void) {
  return st.y;
}

float tcomp_temp_no_charge(void) {
  return st.x;
}

void tcomp_save(float t_raw) {
  if (!st.ready) return;
  saved_t s = {
      .on = st.on,
      .lcd = (int16_t)(st.br / 20),
      .t100 = (int16_t)lroundf(t_raw * 100),
      .w = (int16_t)(st.mode == 1 ? st.chg : (st.chg == 0 ? -1 : -st.chg)),
  };
  nvs_handle_t h;
  if (nvs_open("tcomp", NVS_READWRITE, &h) != ESP_OK) return;
  saved_t old;
  size_t n = sizeof(old);
  if (nvs_get_blob(h, "state", &old, &n) != ESP_OK || n != sizeof(old) || memcmp(&old, &s, sizeof(s))) {
    nvs_set_blob(h, "state", &s, sizeof(s));
    nvs_commit(h);
  }
  nvs_close(h);
}

void tcomp_info(int *on, int *chg, int *dis, int *lcd, int *mode) {
  *on = st.on;
  *chg = st.chg;
  *dis = st.dis;
  *lcd = st.br / 20;
  *mode = st.mode;
}
