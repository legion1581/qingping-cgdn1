// Sky Hop (games.h): a little drone flies right past towers with a gap in each; a finger
// landing anywhere on the strip gives it a lift (gravity does the rest). Each tower passed
// scores one; the gaps narrow and the towers come faster as you go; touching a tower or the
// ground ends the run; the best score is kept. Consecutive gaps never move more than a lift can
// climb or a fall can drop in the time between them.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "fonts.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "games.h"
#include "gfx.h"
#include "settings.h"
#include "touch.h"

static const char *TAG = "sky";

#define TOP 13            // the sky starts under the score line
#define GROUND 122        // the ground line
#define DRONE_X 34
#define DRONE_W 11
#define DRONE_H 7
#define GRAVITY 560.0f    // px/s2
#define LIFT_V -146.0f    // px/s straight after a lift: it rises ~19 px
#define SPEED0 52.0f      // px/s the towers come at the start
#define SPEED_MAX 82.0f
#define TOWER_W 14
#define CAP_W 18
#define CAP_H 4
#define SPACING 74        // px between towers
#define GAP0 46           // the first gaps, narrowing to GAP_MIN
#define GAP_MIN 36
#define MAX_SHIFT 38      // most a gap moves from one tower to the next
#define MAX_TOWERS 4
#define IDLE_MS 60000

typedef struct {
  bool on, passed;
  float x;
  int gap_y, gap_h;  // the gap's top and height
} tower_t;

static int s_best = -1;

int game_sky_best(void) {
  if (s_best < 0) {
    char b[12];
    s_best = settings_get_str("sky_best", b, sizeof b) == ESP_OK ? atoi(b) : 0;
  }
  return s_best;
}

static void save_best(int score) {
  char b[12];
  snprintf(b, sizeof b, "%d", score);
  settings_set_str("sky_best", b);
  s_best = score;
}

// The drone (11 x 7): a rotor bar on top that flickers as it spins, a body with a window, skids.
static void draw_drone(int x, int y, int frame, bool lifting) {
  if (frame & 1) {
    gfx_hline(x, y, 4, 15);
    gfx_hline(x + 7, y, 4, 15);
  } else {
    gfx_hline(x + 1, y, 2, 15);
    gfx_hline(x + 8, y, 2, 15);
  }
  gfx_pixel(x + 2, y + 1, 15);  // rotor masts
  gfx_pixel(x + 8, y + 1, 15);
  gfx_fill(x + 1, y + 2, 9, 3, 15);  // body
  gfx_pixel(x + 7, y + 3, 0);        // window, looking ahead
  gfx_pixel(x + 8, y + 3, 0);
  gfx_pixel(x + 10, y + 3, 15);      // nose
  gfx_pixel(x + 2, y + 5, 15);       // skids
  gfx_pixel(x + 8, y + 5, 15);
  gfx_hline(x + 1, y + 6, lifting ? 3 : 9, 15);
  if (lifting) gfx_hline(x + 7, y + 6, 3, 15);
}

// A tower: outlined columns above and below the gap, with a solid cap at the gap's edges.
static void draw_tower(const tower_t *t) {
  int x = (int)lroundf(t->x);
  int top_end = t->gap_y, bot_start = t->gap_y + t->gap_h;
  if (top_end - CAP_H > TOP) gfx_frame(x, TOP, TOWER_W, top_end - CAP_H - TOP, 15);
  gfx_fill(x - (CAP_W - TOWER_W) / 2, top_end - CAP_H, CAP_W, CAP_H, 15);
  gfx_fill(x - (CAP_W - TOWER_W) / 2, bot_start, CAP_W, CAP_H, 15);
  if (GROUND > bot_start + CAP_H) gfx_frame(x, bot_start + CAP_H, TOWER_W, GROUND - bot_start - CAP_H, 15);
  for (int yy = TOP + 4; yy < top_end - CAP_H - 2; yy += 6) gfx_hline(x + 3, yy, TOWER_W - 6, 15);  // windows
  for (int yy = bot_start + CAP_H + 4; yy < GROUND - 2; yy += 6) gfx_hline(x + 3, yy, TOWER_W - 6, 15);
}

typedef enum { READY, PLAY, FALL, OVER } state_t;

void game_sky(QueueHandle_t q, uint8_t *fb, void (*show)(const uint8_t *fb)) {
  game_sky_best();
  state_t st = READY;
  tower_t towers[MAX_TOWERS] = {0};
  float y = 60, vy = 0, speed = SPEED0, scroll = 0;
  int score = 0, last_gap = 50, frame = 0, lifts = 0;
  bool new_best = false;
  uint32_t presses = touch_presses();
  int64_t last = esp_timer_get_time(), t_input = last, t_fall = 0, t_over = 0, t_lift = 0;
  ESP_LOGI(TAG, "Sky Hop");

  for (;;) {
    int64_t now = esp_timer_get_time();
    float dt = (now - last) / 1e6f;
    if (dt > 0.04f) dt = 0.04f;
    last = now;
    frame++;

    // input: a finger landing lifts the drone (and starts a run); the queue restarts and leaves
    bool down = touch_down();
    if (down) t_input = now;
    uint32_t p = touch_presses();
    bool press = p != presses;
    presses = p;
    touch_event_t e;
    bool tap = false;
    while (xQueueReceive(q, &e, 0)) {
      if (e.kind == TOUCH_TAP || e.kind == TOUCH_RELEASE) tap = true;  // any short press, anywhere
      if (e.kind == TOUCH_LONG && e.zone == 1 && (st == READY || st == OVER)) {
        ESP_LOGI(TAG, "left, best %d", s_best);
        while (touch_down()) vTaskDelay(pdMS_TO_TICKS(10));
        xQueueReset(q);
        return;
      }
    }
    if (((st == READY || st == OVER) && now - t_input > IDLE_MS * 1000LL) || ui_updating()) return;
    if ((st == READY && tap) || (st == OVER && tap && now - t_over > 600000)) {
      memset(towers, 0, sizeof towers);
      y = 60, vy = LIFT_V, speed = SPEED0, score = 0, last_gap = 50 - GAP0 / 2 + 20, new_best = false;
      for (int i = 0; i < MAX_TOWERS; i++) towers[i].x = GFX_W + 30 + i * SPACING;  // first spawned below
      for (int i = 0; i < MAX_TOWERS; i++) towers[i].on = false;
      st = PLAY;
      lifts = 0;
      t_lift = now;
      press = false;
    }

    if (st == PLAY) {
      if (press) {
        lifts++;
        vy = LIFT_V;
        t_lift = now;
      }
      speed = fminf(SPEED_MAX, SPEED0 + score * 1.2f);
      int gap_h = GAP0 - score / 3;
      if (gap_h < GAP_MIN) gap_h = GAP_MIN;
      // towers: move left; a new one SPACING after the last, its gap near the previous one
      float rightmost = -1000;
      for (int i = 0; i < MAX_TOWERS; i++) {
        if (!towers[i].on) continue;
        towers[i].x -= speed * dt;
        if (towers[i].x < -CAP_W) towers[i].on = false;
        else if (towers[i].x > rightmost) rightmost = towers[i].x;
      }
      if (rightmost < GFX_W - SPACING) {
        for (int i = 0; i < MAX_TOWERS; i++) {
          if (towers[i].on) continue;
          int lo = TOP + 8, hi = GROUND - 8 - gap_h;
          int a = last_gap - MAX_SHIFT, b = last_gap + MAX_SHIFT;
          if (a < lo) a = lo;
          if (b > hi) b = hi;
          int gy = a + (int)(esp_random() % (uint32_t)(b - a + 1));
          towers[i] = (tower_t){true, false, rightmost < 0 ? GFX_W + 10 : rightmost + SPACING, gy, gap_h};
          last_gap = gy;
          break;
        }
      }
    }
    if (st == PLAY || st == FALL) {
      vy += GRAVITY * dt;
      y += vy * dt;
      if (y < TOP) y = TOP, vy = 0;
    }
    if (st == PLAY) {
      bool hit = y + DRONE_H >= GROUND;
      for (int i = 0; i < MAX_TOWERS && !hit; i++) {
        const tower_t *t = &towers[i];
        if (!t->on) continue;
        float l = t->x - (CAP_W - TOWER_W) / 2.0f, r = l + CAP_W;
        if (DRONE_X + DRONE_W - 1 > l && DRONE_X + 1 < r && (y + 1 < t->gap_y || y + DRONE_H - 1 > t->gap_y + t->gap_h))
          hit = true;
        if (!t->passed && t->x + TOWER_W < DRONE_X) {
          towers[i].passed = true;
          score++;
        }
      }
      if (hit) {
        st = FALL;
        t_fall = now;
        vy = vy < 0 ? 0 : vy;
        ESP_LOGI(TAG, "crash at %d (y %d, lifts %d)", score, (int)y, lifts);
      }
    }
    if (st == FALL && (y + DRONE_H >= GROUND || now - t_fall > 1500000)) {
      if (y + DRONE_H > GROUND) y = GROUND - DRONE_H;
      st = OVER;
      t_over = now;
      if (score > s_best) {
        save_best(score);
        new_best = true;
      }
      ESP_LOGI(TAG, "over at %d (best %d)", score, s_best);
    }
    if (st == READY) {  // hovering, bobbing
      y = 58 + 4 * sinf(now / 300000.0f);
    }
    if (st != OVER) scroll += (st == PLAY ? speed : SPEED0 * 0.6f) * dt;

    // draw
    gfx_bind(fb);
    gfx_clear();
    for (int x = 0; x < GFX_W; x += 2) gfx_pixel(x, TOP - 2, 15);  // dotted line under the score
    int off = (int)scroll % 8;
    for (int x = -off; x < GFX_W; x += 8) {  // the ground, its marks moving with the run
      gfx_hline(x, GROUND, 4, 15);
      gfx_pixel(x + 6, GROUND + 3, 15);
    }
    for (int i = 0; i < MAX_TOWERS; i++) {
      if (towers[i].on) draw_tower(&towers[i]);
    }
    bool lifting = st == PLAY && now - t_lift < 150000;
    draw_drone(DRONE_X, (int)lroundf(y), st == FALL || st == OVER ? 0 : frame / 2, lifting);
    char s[24];
    if (st != READY) {
      snprintf(s, sizeof s, "%d", score);
      gfx_text(&font_small, 2, 0, s, 15, GFX_LEFT);
      snprintf(s, sizeof s, "best %d", s_best);
      gfx_text(&font_small, GFX_W - 2, 0, s, 15, GFX_RIGHT);
    }
    if (st == READY) gfx_fill(0, 74, GFX_W, 40, 0);
    if (st == OVER) gfx_fill(0, TOP, GFX_W, GROUND - TOP, 0);  // a clean card between the score and the ground
    if (st == READY) {
      gfx_text(&font_medium, GFX_W / 2, 24, "Sky Hop", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 78, "touch to lift", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 88, "fly through the gaps", 15, GFX_CENTER);
      snprintf(s, sizeof s, "best %d", s_best);
      gfx_text(&font_small, GFX_W / 2, 98, s, 15, GFX_CENTER);
    } else if (st == OVER) {
      gfx_text(&font_medium, GFX_W / 2, 22, new_best ? "New best!" : "Crashed", 15, GFX_CENTER);
      snprintf(s, sizeof s, "%d", score);
      gfx_text(&font_medium, GFX_W / 2, 48, s, 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 84, "tap to fly again", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 96, "hold the middle to leave", 15, GFX_CENTER);
    }
    show(fb);
    vTaskDelay(pdMS_TO_TICKS(12));
  }
}
