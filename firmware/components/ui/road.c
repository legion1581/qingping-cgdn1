// Highway (games.h): a top-down road on the 1-bit panel. Your car steers to the lane under the
// finger on the strip (left end = left lane, as Bounce Ball's paddle) and glides to its centre,
// so it never sits on a lane line between two cars; slower traffic comes down
// the four lanes and you weave through it. The road speeds up as you go; the score is the
// distance driven; one crash ends the run; the best score is kept. It is always passable: one
// lane is kept open all the way down, and it only moves to a neighbouring lane, with a stretch
// where both are clear while it does.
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

static const char *TAG = "road";

#define ROAD_L 20        // the road's inside, x 20..139: four lanes of 30 px
#define ROAD_R 140
#define LANES 4
#define LANE_W 30
#define CAR_W 12
#define CAR_H 20
#define TRUCK_W 14
#define TRUCK_H 34
#define PLAYER_Y 100     // the top of your car
#define SPEED0 70.0f     // px/s the road moves at the start
#define SPEED_MAX 230.0f
#define SPEED_UP 3.0f    // px/s gained every second
#define TRAFFIC 0.55f    // traffic comes down at this share of the road's speed (they drive slower)
#define MAX_CARS 8
#define MAX_BITS 24
#define DASH 8           // lane marks: 8 px on, 8 off
#define TREE_GAP 36
#define SHIFT_CLEAR 85.0f // traffic px both lanes stay clear while the open lane moves over
#define IDLE_MS 60000
#define POS_LEFT 0xE1    // raw strip position at the left end
#define POS_RIGHT 0x09   // and at the right end

typedef struct {
  bool on;
  bool truck;
  int lane;
  float y;
} car_t;

typedef struct {
  float x, y, vx, vy;
  int64_t until;
} bit_t;

static int s_best = -1;

int game_road_best(void) {
  if (s_best < 0) {
    char b[12];
    s_best = settings_get_str("road_best", b, sizeof b) == ESP_OK ? atoi(b) : 0;
  }
  return s_best;
}

static void save_best(int score) {
  char b[12];
  snprintf(b, sizeof b, "%d", score);
  settings_set_str("road_best", b);
  s_best = score;
}

// The finger's place on the strip, as your car's centre on the road; -1 with no finger.
static float finger_x(void) {
  if (!touch_down()) return -1;
  uint8_t pos, flags;
  touch_last(&pos, &flags);
  float u = (float)(POS_LEFT - (int)pos) / (float)(POS_LEFT - POS_RIGHT);  // 0 left .. 1 right
  if (u < 0) u = 0;
  if (u > 1) u = 1;
  return ROAD_L + u * (ROAD_R - ROAD_L);  // a quarter of the strip per lane
}

static void wheels(int x, int y, int w, int h) {
  gfx_fill(x, y + 3, 1, 5, 15);
  gfx_fill(x + w - 1, y + 3, 1, 5, 15);
  gfx_fill(x, y + h - 8, 1, 5, 15);
  gfx_fill(x + w - 1, y + h - 8, 1, 5, 15);
}

// Your car, seen from above, nose up: a solid body with dark windows.
static void draw_player(int x, int y) {
  wheels(x, y, CAR_W, CAR_H);
  gfx_fill(x + 2, y, CAR_W - 4, 1, 15);
  gfx_fill(x + 1, y + 1, CAR_W - 2, CAR_H - 2, 15);
  gfx_fill(x + 2, y + CAR_H - 1, CAR_W - 4, 1, 15);
  gfx_fill(x + 3, y + 5, CAR_W - 6, 3, 0);   // windscreen
  gfx_fill(x + 3, y + 14, CAR_W - 6, 2, 0);  // rear window
  gfx_pixel(x + 2, y + 1, 0);                // headlights' outline
  gfx_pixel(x + CAR_W - 3, y + 1, 0);
}

// Traffic: an outlined car with a solid roof, or a truck (solid cab in front, a box behind).
static void draw_traffic(const car_t *c) {
  int y = (int)lroundf(c->y);
  if (c->truck) {
    int x = ROAD_L + c->lane * LANE_W + (LANE_W - TRUCK_W) / 2;
    wheels(x, y, TRUCK_W, TRUCK_H);
    gfx_fill(x + 3, y + TRUCK_H - 5, 1, 4, 15);  // the middle axle on each side
    gfx_fill(x + TRUCK_W - 4, y + TRUCK_H - 5, 1, 4, 15);
    gfx_fill(x + 2, y, TRUCK_W - 4, 9, 15);          // cab
    gfx_fill(x + 4, y + 2, TRUCK_W - 8, 2, 0);       // its windscreen
    gfx_frame(x + 1, y + 10, TRUCK_W - 2, TRUCK_H - 10, 15);  // box
    gfx_hline(x + 3, y + 10 + (TRUCK_H - 10) / 2, TRUCK_W - 6, 15);
  } else {
    int x = ROAD_L + c->lane * LANE_W + (LANE_W - CAR_W) / 2;
    wheels(x, y, CAR_W, CAR_H);
    gfx_hline(x + 2, y, CAR_W - 4, 15);
    gfx_hline(x + 2, y + CAR_H - 1, CAR_W - 4, 15);
    gfx_fill(x + 1, y + 1, 1, CAR_H - 2, 15);
    gfx_fill(x + CAR_W - 2, y + 1, 1, CAR_H - 2, 15);
    gfx_fill(x + 3, y + 6, CAR_W - 6, 8, 15);  // roof
  }
}

static void car_box(const car_t *c, float *x, float *w, float *h) {
  *w = c->truck ? TRUCK_W : CAR_W;
  *h = c->truck ? TRUCK_H : CAR_H;
  *x = ROAD_L + c->lane * LANE_W + (LANE_W - *w) / 2.0f;
}

// A small tree by the road (5 x 6).
static void tree(int x, int y) {
  gfx_fill(x + 1, y, 3, 1, 15);
  gfx_fill(x, y + 1, 5, 3, 15);
  gfx_fill(x + 1, y + 4, 3, 1, 15);
  gfx_pixel(x + 2, y + 5, 15);
}

typedef enum { READY, PLAY, CRASH, OVER } state_t;

void game_road(QueueHandle_t q, uint8_t *fb, void (*show)(const uint8_t *fb)) {
  game_road_best();
  state_t st = READY;
  car_t cars[MAX_CARS] = {0};
  bit_t bits[MAX_BITS] = {0};
  float px = ROAD_L + LANE_W * 1.5f, target_x = px, speed = SPEED0, scroll = 0, dist = 0, since_spawn = 0, gap = 60;
  int open = 1, was_open = 1;           // the lane kept clear, and the one it moved from
  float clear_left = 0, next_shift = 200;  // traffic px: both clear for this; the next move after this
  int score = 0;
  bool new_best = false;
  int64_t last = esp_timer_get_time(), t_input = last, t_crash = 0, t_over = 0;
  ESP_LOGI(TAG, "Highway");

  for (;;) {
    int64_t now = esp_timer_get_time();
    float dt = (now - last) / 1e6f;
    if (dt > 0.04f) dt = 0.04f;
    last = now;

    // input: the finger's place steers; the queue starts, restarts and leaves
    float fx = finger_x();
    if (fx >= 0) t_input = now;
    touch_event_t e;
    bool tap = false;
    while (xQueueReceive(q, &e, 0)) {
      if (e.kind == TOUCH_TAP) tap = true;
      if (e.kind == TOUCH_LONG && e.zone == 1 && (st == READY || st == OVER)) {
        ESP_LOGI(TAG, "left, best %d", s_best);
        while (touch_down()) vTaskDelay(pdMS_TO_TICKS(10));
        xQueueReset(q);
        return;
      }
    }
    if (((st == READY || st == OVER) && now - t_input > IDLE_MS * 1000LL) || ui_updating()) return;
    if (tap && (st == READY || (st == OVER && now - t_over > 600000))) {
      memset(cars, 0, sizeof cars);
      speed = SPEED0;
      dist = 0;
      score = 0;
      since_spawn = 0;
      gap = 40;
      px = target_x = ROAD_L + LANE_W * 1.5f;  // start in the second lane
      open = was_open = 1;
      clear_left = 0;
      next_shift = 150;
      new_best = false;
      st = PLAY;
    }

    if (st == PLAY && fx >= 0) {
      int lane = (int)((fx - ROAD_L) / LANE_W);
      if (lane < 0) lane = 0;
      if (lane > LANES - 1) lane = LANES - 1;
      target_x = ROAD_L + lane * LANE_W + LANE_W / 2.0f;
    }
    if (st == PLAY) {
      float k = 1.0f - expf(-dt * 18.0f);  // glides over in ~0.2 s
      px += (target_x - px) * k;
    }
    const float half = CAR_W / 2.0f;
    if (px < ROAD_L + half) px = ROAD_L + half;
    if (px > ROAD_R - half) px = ROAD_R - half;

    if (st == PLAY || st == READY) {
      float v = st == PLAY ? speed : SPEED0 * 0.5f;  // the start screen idles along
      scroll += v * dt;
      if (st == PLAY) {
        speed = fminf(SPEED_MAX, speed + SPEED_UP * dt);
        dist += v * dt;
        score = (int)(dist / 10.0f);
        float tv = v * TRAFFIC * dt;
        for (int i = 0; i < MAX_CARS; i++) {
          if (!cars[i].on) continue;
          cars[i].y += tv;
          if (cars[i].y > GFX_H) cars[i].on = false;
        }
        // the open lane moves now and then, to a neighbour, both kept clear for a stretch
        clear_left -= tv;
        next_shift -= tv;
        if (next_shift <= 0 && clear_left <= 0) {
          was_open = open;
          open += (open == 0 || (open < LANES - 1 && esp_random() & 1)) ? 1 : -1;
          clear_left = SHIFT_CLEAR;
          next_shift = SHIFT_CLEAR + 120.0f + (float)(esp_random() % 200);
        }
        // a new car once the last has come far enough, never in the open lane
        since_spawn += tv;
        if (since_spawn >= gap) {
          bool used[LANES] = {false};
          used[open] = true;
          if (clear_left > 0) used[was_open] = true;
          // your lane only with a way out: a lane beside you clear around your car
          int mine = (int)((px - ROAD_L) / LANE_W);
          if (mine > LANES - 1) mine = LANES - 1;
          bool way_out = false;
          for (int d = -1; d <= 1; d += 2) {
            int l = mine + d;
            if (l < 0 || l >= LANES) continue;
            bool clear = true;
            for (int i = 0; i < MAX_CARS; i++) {
              float x, w, h;
              if (!cars[i].on || cars[i].lane != l) continue;
              car_box(&cars[i], &x, &w, &h);
              if (cars[i].y + h > 20.0f && cars[i].y < PLAYER_Y + CAR_H + 4) clear = false;
            }
            if (clear) way_out = true;
          }
          if (!way_out) used[mine] = true;
          int n_used = 0;
          for (int i = 0; i < MAX_CARS; i++) {
            if (cars[i].on && cars[i].y < 4.0f + CAR_H) used[cars[i].lane] = true;
          }
          for (int l = 0; l < LANES; l++) n_used += used[l];
          int slot = -1;
          for (int i = 0; i < MAX_CARS; i++) {
            if (!cars[i].on) {
              slot = i;
              break;
            }
          }
          if (slot >= 0 && n_used < LANES) {
            int pick = (int)(esp_random() % (LANES - n_used));
            int lane = 0;
            for (; lane < LANES; lane++) {
              if (!used[lane] && pick-- == 0) break;
            }
            bool truck = esp_random() % 5 == 0;
            cars[slot] = (car_t){true, truck, lane, -(float)(truck ? TRUCK_H : CAR_H)};
            since_spawn = 0;
            // closer together as it speeds up
            float g = 64.0f - 26.0f * (speed - SPEED0) / (SPEED_MAX - SPEED0);
            gap = g * (0.55f + (float)(esp_random() % 100) / 100.0f);
          }
        }
        // a crash: 1 px of grace on each side
        float pl = px - half + 1, pr = px + half - 1, pt = PLAYER_Y + 1, pb = PLAYER_Y + CAR_H - 1;
        for (int i = 0; i < MAX_CARS && st == PLAY; i++) {
          if (!cars[i].on) continue;
          float x, w, h;
          car_box(&cars[i], &x, &w, &h);
          if (pr > x && pl < x + w && pb > cars[i].y && pt < cars[i].y + h) {
            st = CRASH;
            t_crash = now;
            for (int j = 0; j < MAX_BITS; j++) {
              float a = (float)(esp_random() % 628) / 100.0f;
              float sp = 25.0f + (float)(esp_random() % 60);
              bits[j] = (bit_t){px, PLAYER_Y + (cars[i].y + h < PLAYER_Y + 6 ? 1.0f : CAR_H / 2.0f), sp * cosf(a),
                                sp * sinf(a), now + 400000 + (int64_t)(esp_random() % 400000)};
            }
            ESP_LOGI(TAG, "crash at %d", score);
          }
        }
      }
    }
    if (st == CRASH && now - t_crash > 900000) {
      st = OVER;
      t_over = now;
      if (score > s_best) {
        save_best(score);
        new_best = true;
      }
      ESP_LOGI(TAG, "over at %d (best %d)", score, s_best);
    }
    for (int i = 0; i < MAX_BITS; i++) {
      if (bits[i].until <= now) continue;
      bits[i].x += bits[i].vx * dt;
      bits[i].y += bits[i].vy * dt;
      bits[i].vx *= 1.0f - 2.0f * dt;
      bits[i].vy *= 1.0f - 2.0f * dt;
    }

    // draw
    gfx_bind(fb);
    gfx_clear();
    int off = (int)scroll;
    gfx_fill(ROAD_L - 2, 0, 1, GFX_H, 15);  // the road's edges
    gfx_fill(ROAD_R + 1, 0, 1, GFX_H, 15);
    for (int l = 1; l < LANES; l++) {  // lane marks, coming down
      int x = ROAD_L + l * LANE_W;
      for (int y = off % (2 * DASH) - 2 * DASH; y < GFX_H; y += 2 * DASH) gfx_fill(x, y, 1, DASH, 15);
    }
    for (int y = off % TREE_GAP - TREE_GAP; y < GFX_H; y += TREE_GAP) {  // trees on both sides
      tree(7, y);
      tree(GFX_W - 12, y + TREE_GAP / 2);
    }
    for (int i = 0; i < MAX_CARS; i++) {
      if (cars[i].on) draw_traffic(&cars[i]);
    }
    bool blink = st == CRASH && ((now - t_crash) / 120000) & 1;
    if (st != OVER && !blink) draw_player((int)lroundf(px - half), PLAYER_Y);
    for (int i = 0; i < MAX_BITS; i++) {
      if (bits[i].until > now) gfx_pixel((int)bits[i].x, (int)bits[i].y, 15);
    }
    char s[24];
    if (st != READY) {
      snprintf(s, sizeof s, "%d", score);
      int w = gfx_text_width(&font_small, s);
      gfx_fill(ROAD_L, 0, w + 4, 10, 0);
      gfx_text(&font_small, ROAD_L + 2, 1, s, 15, GFX_LEFT);
    }
    if (st == READY || st == OVER) {
      gfx_fill(0, 44, GFX_W, 56, 0);
    }
    if (st == READY) {
      gfx_text(&font_medium, GFX_W / 2, 48, "Highway", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 70, "tap to start", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 80, "slide to steer", 15, GFX_CENTER);
      snprintf(s, sizeof s, "best %d", s_best);
      gfx_text(&font_small, GFX_W / 2, 90, s, 15, GFX_CENTER);
    } else if (st == OVER) {
      gfx_text(&font_medium, GFX_W / 2, 48, new_best ? "New best!" : "Crashed", 15, GFX_CENTER);
      snprintf(s, sizeof s, "%d", score);
      gfx_text(&font_small, GFX_W / 2, 70, s, 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 80, "tap to drive again", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 90, "hold the middle to leave", 15, GFX_CENTER);
    }
    show(fb);
    vTaskDelay(pdMS_TO_TICKS(12));
  }
}
