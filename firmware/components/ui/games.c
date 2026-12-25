// Games (games.h). Robo Run: an endless side-scroller drawn for the 1-bit panel. The robot
// stays at the left; the ground, the obstacles and two clouds scroll past, faster as the run
// goes on. Input is the raw finger state (touch_down), so a jump starts the moment the strip is
// touched; letting go while rising cuts the jump short.
#include "games.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "fonts.h"
#include "freertos/task.h"
#include "gfx.h"
#include "settings.h"
#include "touch.h"

static const char *TAG = "game";

#define GROUND 108      // the ground line
#define ROBOT_X 18
#define GRAVITY 1500.0f  // px/s2
#define JUMP_V 400.0f    // px/s up at take-off (a full jump ~53 px)
#define CUT_V 160.0f     // letting go while rising caps the climb at this
#define SPEED0 85.0f     // px/s at the start
#define SPEED_MAX 230.0f
#define SPEED_UP 3.5f    // px/s gained every second
#define IDLE_MS 60000
#define MAX_OBST 4

// --------------------------------------------------------------------------- art

static const char *const ROBOT[] = {  // 13 x 12, the legs below
    "......#......", "......#......", "...#######...", "..#.......#..", "..#.##.##.#..",
    "..#.......#..", "...#######...", ".....###.....", "..#########..", ".##.#####.##.",
    "#...#####...#", "....#####....",
};
static const char *const LEGS[3][3] = {
    {"....#...#....", "...#.....#...", "..##.....##.."},  // stride
    {"....#...#....", "....#...#....", "...##...##..."},  // together
    {"....#...#....", "...##...##...", "............."},  // in the air
};
static const char *const DRONE[2][7] = {
    {"###........###", ".#####..#####.", "......##......", "....######....", "...#.####.#...",
     "....######....", "....#....#...."},
    {".#..........#.", ".#####..#####.", "......##......", "....######....", "...#.####.#...",
     "....######....", "....#....#...."},
};
static const char *const CLOUD[] = {
    ".....###.........", "...##...##.###...", "..#.......#...#..", ".#.............##",
    "#................#", ".################.",
};

static void sprite(const char *const *rows, int n, int x, int y) {
  for (int r = 0; r < n; r++) {
    for (int c = 0; rows[r][c]; c++) {
      if (rows[r][c] == '#') gfx_pixel(x + c, y + r, 15);
    }
  }
}

static void crate(int x, int y, int w, int h) {  // a box with a cross brace
  gfx_frame(x, y, w, h, 15);
  for (int i = 1; i < h - 1; i++) {
    int d = (i * (w - 2)) / (h - 1);
    gfx_pixel(x + 1 + d, y + i, 15);
    gfx_pixel(x + w - 2 - d, y + i, 15);
  }
}

// --------------------------------------------------------------------------- the game

typedef enum { O_CRATE, O_WIDE, O_STACK, O_DRONE } kind_t;
typedef struct {
  float x;
  kind_t kind;
  bool on;
} obst_t;

static void obst_box(const obst_t *o, int *x, int *y, int *w, int *h) {
  *x = (int)o->x;
  *w = *h = 11;
  switch (o->kind) {
    case O_CRATE: *w = 11; *h = 11; break;
    case O_WIDE: *w = 22; *h = 11; break;
    case O_STACK: *w = 11; *h = 21; break;
    case O_DRONE: *w = 14; *h = 7; break;
  }
  *y = o->kind == O_DRONE ? GROUND - 31 : GROUND - *h;
}

static void obst_draw(const obst_t *o, int frame) {
  int x, y, w, h;
  obst_box(o, &x, &y, &w, &h);
  switch (o->kind) {
    case O_CRATE: crate(x, y, 11, 11); break;
    case O_WIDE: crate(x, y, 11, 11); crate(x + 11, y, 11, 11); break;
    case O_STACK: crate(x, y + 10, 11, 11); crate(x, y, 11, 11); break;
    case O_DRONE: sprite(DRONE[frame & 1], 7, x, y); break;
  }
}

static int s_best = -1;

int game_run_best(void) {
  if (s_best < 0) {
    char b[12];
    s_best = settings_get_str("run_best", b, sizeof b) == ESP_OK ? atoi(b) : 0;
  }
  return s_best;
}

static void save_best(int score) {
  char b[12];
  snprintf(b, sizeof b, "%d", score);
  settings_set_str("run_best", b);
  s_best = score;
}

typedef enum { READY, PLAY, OVER } state_t;

void game_run(QueueHandle_t q, uint8_t *fb, void (*show)(const uint8_t *fb)) {
  game_run_best();
  state_t st = READY;
  float y = 0, vy = 0, speed = SPEED0, dist = 0, next_gap = 0, cloud[2] = {40, 120};
  float pebble[10];
  for (int i = 0; i < 10; i++) pebble[i] = (float)(esp_random() % 160);
  obst_t ob[MAX_OBST] = {0};
  int score = 0, frame = 0;
  bool was_down = touch_down(), rising_held = false, new_best = false;
  int64_t last = esp_timer_get_time(), t_over = 0, t_input = last;
  ESP_LOGI(TAG, "Robo Run");

  for (;;) {
    int64_t now = esp_timer_get_time();
    float dt = (now - last) / 1e6f;
    if (dt > 0.04f) dt = 0.04f;
    last = now;
    frame++;

    // input: the finger itself, plus the queue for leaving
    bool down = touch_down();
    bool press = down && !was_down;
    was_down = down;
    if (down) t_input = now;
    touch_event_t e;
    bool tap = false;  // the start and end screens go by taps: a hold there means leave
    while (xQueueReceive(q, &e, 0)) {
      if (e.kind == TOUCH_TAP) tap = true;
      if (e.kind == TOUCH_LONG && e.zone == 1 && st != PLAY) {
        ESP_LOGI(TAG, "left, best %d", s_best);
        while (touch_down()) vTaskDelay(pdMS_TO_TICKS(10));  // let go before the menu sees it
        xQueueReset(q);
        return;
      }
    }
    if ((st != PLAY && now - t_input > IDLE_MS * 1000LL) || ui_updating()) return;

    if (st != PLAY) press = false;  // a run starts on a tap (released), not on touch-down
    if (tap && st == READY) {
      st = PLAY;
    } else if (tap && st == OVER && now - t_over > 600000) {
      st = PLAY;
      y = vy = 0;
      speed = SPEED0;
      dist = 0;
      next_gap = 0;
      memset(ob, 0, sizeof ob);
      new_best = false;
      press = false;
    }

    if (st == PLAY) {
      // the robot
      if (press && y == 0) {
        vy = JUMP_V;
        rising_held = true;
      }
      if (rising_held && !down) {
        rising_held = false;
        if (vy > CUT_V) vy = CUT_V;  // short hop
      }
      if (y > 0 || vy > 0) {
        y += vy * dt;
        vy -= GRAVITY * dt;
        if (y <= 0) {
          y = 0;
          vy = 0;
          rising_held = false;
        }
      }
      // the world
      float dx = speed * dt;
      dist += dx;
      speed = fminf(SPEED_MAX, speed + SPEED_UP * dt);
      score = (int)(dist / 8);
      for (int i = 0; i < 2; i++) {
        cloud[i] -= dx * 0.25f;
        if (cloud[i] < -20) cloud[i] = 160 + (float)(esp_random() % 60);
      }
      for (int i = 0; i < 10; i++) {
        pebble[i] -= dx;
        if (pebble[i] < -3) pebble[i] = 160 + (float)(esp_random() % 20);
      }
      next_gap -= dx;
      for (int i = 0; i < MAX_OBST; i++) {
        if (!ob[i].on) continue;
        ob[i].x -= dx * (ob[i].kind == O_DRONE ? 1.15f : 1.0f);
        if (ob[i].x < -24) ob[i].on = false;
      }
      if (next_gap <= 0) {
        for (int i = 0; i < MAX_OBST; i++) {
          if (ob[i].on) continue;
          uint32_t r = esp_random() % 100;
          ob[i].kind = r < 40 ? O_CRATE : r < 62 ? O_WIDE : r < 82 ? O_STACK : O_DRONE;
          if (dist < 400 && ob[i].kind == O_STACK) ob[i].kind = O_CRATE;  // an easy start
          ob[i].x = 162;
          ob[i].on = true;
          break;
        }
        // room to land and jump again: grows with the speed
        next_gap = speed * 0.75f + 45 + (float)(esp_random() % 90);
      }
      // hits (a little forgiving: the robot's box is inset)
      int ry = GROUND - 15 - (int)y;
      for (int i = 0; i < MAX_OBST; i++) {
        if (!ob[i].on) continue;
        int ox, oy, ow, oh;
        obst_box(&ob[i], &ox, &oy, &ow, &oh);
        if (ROBOT_X + 3 < ox + ow - 1 && ROBOT_X + 10 > ox + 1 && ry + 2 < oy + oh - 1 && ry + 14 > oy + 1) {
          st = OVER;
          t_over = now;
          if (score > s_best) {
            save_best(score);
            new_best = true;
          }
          ESP_LOGI(TAG, "over at %d (best %d)", score, s_best);
          break;
        }
      }
    }

    // draw
    gfx_bind(fb);
    gfx_clear();
    if (st == PLAY) {
      for (int i = 0; i < 2; i++) sprite(CLOUD, 6, (int)cloud[i], i ? 44 : 28);
    }
    gfx_hline(0, GROUND, GFX_W, 15);
    for (int i = 0; i < 10; i++) {
      int px = (int)pebble[i];
      if (i & 1) gfx_hline(px, GROUND + 3 + (i % 3), 3, 15);
      else gfx_pixel(px, GROUND + 2 + (i % 4), 15);
    }
    for (int i = 0; i < MAX_OBST; i++) {
      if (ob[i].on) obst_draw(&ob[i], frame / 4);
    }
    int ry = GROUND - 15 - (int)y;
    sprite(ROBOT, 12, ROBOT_X, ry);
    int legs = y > 0 ? 2 : st == PLAY ? (int)(dist / 9) & 1 : 1;
    sprite(LEGS[legs], 3, ROBOT_X, ry + 12);
    if (st == OVER) {  // crossed-out eyes
      gfx_fill(ROBOT_X + 3, ry + 4, 7, 1, 0);
      gfx_pixel(ROBOT_X + 4, ry + 3, 15);
      gfx_pixel(ROBOT_X + 5, ry + 5, 15);
      gfx_pixel(ROBOT_X + 5, ry + 3, 15);
      gfx_pixel(ROBOT_X + 4, ry + 5, 15);
      gfx_pixel(ROBOT_X + 7, ry + 3, 15);
      gfx_pixel(ROBOT_X + 8, ry + 5, 15);
      gfx_pixel(ROBOT_X + 8, ry + 3, 15);
      gfx_pixel(ROBOT_X + 7, ry + 5, 15);
    }
    char s[24];
    if (st == READY) {
      gfx_text(&font_medium, GFX_W / 2, 6, "Robo Run", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 30, "tap to start, touch to jump", 15, GFX_CENTER);
      snprintf(s, sizeof s, "best %d", s_best);
      gfx_text(&font_small, GFX_W / 2, 46, s, 15, GFX_CENTER);
    } else {
      snprintf(s, sizeof s, "%05d", score);
      gfx_text(&font_small, GFX_W - 3, 1, s, 15, GFX_RIGHT);
      snprintf(s, sizeof s, "HI %05d", s_best > score ? s_best : score);
      gfx_text(&font_small, GFX_W - 42, 1, s, 15, GFX_RIGHT);
    }
    if (st == OVER) {
      gfx_text(&font_medium, GFX_W / 2, 18, new_best ? "New best!" : "Game over", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 40, "tap to run again", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 54, "hold the middle to leave", 15, GFX_CENTER);
    }
    show(fb);
    vTaskDelay(pdMS_TO_TICKS(12));
  }
}
