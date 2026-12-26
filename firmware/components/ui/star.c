// Star Guard (games.h): a ship at the bottom of the screen fires on its own, all the time; it
// sits under the finger on the strip (left end = left edge, as Bounce Ball's paddle), so the
// player only slides it. Rocks drift down: a big one takes three shots and breaks into two
// middle ones, a middle one takes two and breaks into two small ones, a small one takes one.
// Now and then a broken rock leaves a capsule: catch it for a three-way gun for a while. A rock
// that reaches the ship costs one of three ships; rocks that get past cost nothing. Rocks come
// faster and more often as the run goes on; the best score is kept.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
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

static const char *TAG = "star";

#define SHIP_W 11
#define SHIP_H 9
#define SHIP_Y 114        // the ship's top
#define SHIP_MIN 6.0f     // the ship's centre stays within these
#define SHIP_MAX (GFX_W - 6.0f)
#define FIRE_MS 190       // a shot this often
#define SHOT_V 210.0f     // px/s up
#define SPREAD_V 55.0f    // px/s sideways for the three-way gun's outer shots
#define SPREAD_S 10.0f    // seconds the three-way gun lasts
#define LIVES 3
#define SAFE_MS 2000      // blinking and untouchable after a lost ship
#define MAX_ROCKS 16
#define MAX_SHOTS 24
#define MAX_BITS 40
#define MAX_STARS 16
#define HUD_H 10
#define IDLE_MS 60000
#define POS_LEFT 0xE1     // raw strip position at the left end
#define POS_RIGHT 0x09    // and at the right end

// rock sizes: 0 small, 1 middle, 2 big
static const int ROCK_R[3] = {3, 6, 9};
static const int ROCK_HP[3] = {1, 2, 3};
static const int ROCK_PTS[3] = {15, 10, 5};
#define SHAPES 3          // outline variants per size
#define BOX 19            // the largest rock's box

typedef struct {
  bool on;
  uint8_t size, hp, shape;
  float x, y, vx, vy;
  int64_t flash;          // drawn solid until then (a hit)
} rock_t;

typedef struct {
  bool on;
  float x, y, vx;
} shot_t;

typedef struct {
  float x, y, vx, vy;
  int64_t until;
} bit_t;

typedef struct {
  float x, y;
  uint8_t layer;          // 0 far (slow), 1 near
} star_t;

// The whole game's state, in PSRAM for the run (the ui task's stack is small).
typedef struct {
  uint32_t rock[3][SHAPES][BOX];  // rock outlines (and craters), one bit per pixel
  rock_t rocks[MAX_ROCKS];
  shot_t shots[MAX_SHOTS];
  bit_t bits[MAX_BITS];
  star_t stars[MAX_STARS];
} world_t;

static int s_best = -1;

int game_star_best(void) {
  if (s_best < 0) {
    char b[12];
    s_best = settings_get_str("star_best", b, sizeof b) == ESP_OK ? atoi(b) : 0;
  }
  return s_best;
}

static void save_best(int score) {
  char b[12];
  snprintf(b, sizeof b, "%d", score);
  settings_set_str("star_best", b);
  s_best = score;
}

// A lumpy disc: its edge wanders in and out with the angle, different for each shape.
static float edge(int size, int shape, float a) {
  static const float ph[SHAPES][2] = {{0.3f, 1.9f}, {2.2f, 0.7f}, {4.1f, 3.3f}};
  float r = ROCK_R[size];
  return r * (0.86f + 0.14f * sinf(3 * a + ph[shape][0]) + 0.08f * sinf(5 * a + ph[shape][1]));
}

static void build_rocks(world_t *w) {
  for (int s = 0; s < 3; s++) {
    int r = ROCK_R[s], n = 2 * r + 1;
    for (int k = 0; k < SHAPES; k++) {
      // inside: the pixel's distance under the edge at its angle
      uint32_t in[BOX] = {0};
      for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
          float dx = x - r, dy = y - r;
          if (sqrtf(dx * dx + dy * dy) <= edge(s, k, atan2f(dy, dx)) + 0.3f) in[y] |= 1u << x;
        }
      }
#define IN(yy, xx) ((in[yy] >> (xx)) & 1)
      for (int y = 0; y < n; y++) {
        uint32_t row = 0;
        for (int x = 0; x < n; x++) {
          if (!IN(y, x)) continue;
          bool rim = s == 0 || x == 0 || y == 0 || x == n - 1 || y == n - 1 || !IN(y - 1, x) || !IN(y + 1, x) ||
                     !IN(y, x - 1) || !IN(y, x + 1);
          if (rim) row |= 1u << x;
        }
        w->rock[s][k][y] = row;
      }
      // a crater or two on the bigger ones
      if (s == 2) {
        int cx = r - 3 + k, cy = r - 2 + (k & 1) * 3;
        w->rock[s][k][cy] |= 3u << cx;
        w->rock[s][k][cy + 1] |= 1u << (cx - 1) | 1u << (cx + 2);
        w->rock[s][k][cy + 2] |= 3u << cx;
        w->rock[s][k][r + 3] |= 1u << (r + 3 - k);
      } else if (s == 1) {
        w->rock[s][k][r - 1 + (k & 1)] |= 1u << (r + 1 - k);
      }
    }
  }
#undef IN
}

static void draw_rock(const world_t *w, const rock_t *o, int64_t now) {
  int r = ROCK_R[o->size], n = 2 * r + 1;
  int x0 = (int)lroundf(o->x) - r, y0 = (int)lroundf(o->y) - r;
  bool solid = o->flash > now;
  for (int y = 0; y < n; y++) {
    uint32_t row = w->rock[o->size][o->shape][y];
    if (solid) {  // fill between the row's first and last edge pixel
      if (!row) continue;
      int a = __builtin_ctz(row), b = 31 - __builtin_clz(row);
      gfx_fill(x0 + a, y0 + y, b - a + 1, 1, 15);
      continue;
    }
    for (int x = 0; row; x++, row >>= 1) {
      if (row & 1) gfx_pixel(x0 + x, y0 + y, 15);
    }
  }
}

// The ship, nose up: a swept-wing dart with a dark cockpit and a flickering flame.
static void draw_ship(int cx, int y, bool flame) {
  static const char *ART[SHIP_H] = {
      ".....#.....",
      "....###....",
      "....#.#....",
      "...##.##...",
      "..#######..",
      ".##.###.##.",
      "##..###..##",
      "#...#.#...#",
      "....#.#....",
  };
  int x0 = cx - SHIP_W / 2;
  for (int r = 0; r < SHIP_H; r++) {
    for (int c = 0; c < SHIP_W; c++) {
      if (ART[r][c] == '#') gfx_pixel(x0 + c, y + r, 15);
    }
  }
  if (flame) gfx_fill(cx, y + SHIP_H, 1, 2, 15);
}

// The capsule: a small diamond with a dot (7 x 7).
static void draw_capsule(int cx, int cy) {
  for (int d = 0; d <= 3; d++) {
    gfx_pixel(cx - d, cy - 3 + d, 15);
    gfx_pixel(cx + d, cy - 3 + d, 15);
    gfx_pixel(cx - d, cy + 3 - d, 15);
    gfx_pixel(cx + d, cy + 3 - d, 15);
  }
  gfx_pixel(cx, cy, 15);
}

static void draw_life(int x, int y) {  // a 5 x 4 ship for the ships left
  gfx_pixel(x + 2, y, 15);
  gfx_fill(x + 1, y + 1, 3, 1, 15);
  gfx_fill(x, y + 2, 5, 1, 15);
  gfx_pixel(x, y + 3, 15);
  gfx_pixel(x + 4, y + 3, 15);
}

static float frand(float a, float b) { return a + (b - a) * (float)(esp_random() % 10000) / 10000.0f; }

// The finger's place on the strip, as the ship's centre; -1 with no finger.
static float finger_x(void) {
  if (!touch_down()) return -1;
  uint8_t pos, flags;
  touch_last(&pos, &flags);
  float u = (float)(POS_LEFT - (int)pos) / (float)(POS_LEFT - POS_RIGHT);  // 0 left .. 1 right
  if (u < 0) u = 0;
  if (u > 1) u = 1;
  return SHIP_MIN + u * (SHIP_MAX - SHIP_MIN);
}

static void burst(bit_t *bits, float x, float y, int n, float sp, int64_t now) {
  for (int j = 0, made = 0; j < MAX_BITS && made < n; j++) {
    if (bits[j].until > now) continue;
    float a = frand(0, 6.283f), v = frand(sp * 0.4f, sp);
    bits[j] = (bit_t){x, y, v * cosf(a), v * sinf(a), now + 250000 + (int64_t)(esp_random() % 350000)};
    made++;
  }
}

static rock_t *free_rock(rock_t *rocks) {
  for (int i = 0; i < MAX_ROCKS; i++) {
    if (!rocks[i].on) return &rocks[i];
  }
  return NULL;
}

typedef enum { READY, PLAY, OVER } state_t;

static void run(world_t *w, QueueHandle_t q, uint8_t *fb, void (*show)(const uint8_t *fb)) {
  build_rocks(w);
  state_t st = READY;
  rock_t *rocks = w->rocks;
  shot_t *shots = w->shots;
  bit_t *bits = w->bits;
  star_t *stars = w->stars;
  for (int i = 0; i < MAX_STARS; i++) {
    stars[i] = (star_t){frand(0, GFX_W), frand(0, GFX_H), (uint8_t)(i & 1)};
  }
  float sx = GFX_W / 2.0f, t_run = 0, spawn_in = 1.0f, cap_x = 0, cap_y = -1, spread = 0;
  int score = 0, lives = LIVES, hits = 0;
  bool new_best = false;
  uint32_t presses_over = 0;
  int64_t last = esp_timer_get_time(), t_input = last, t_over = 0, t_fire = 0, safe_until = 0, t_lost = 0;
  ESP_LOGI(TAG, "Star Guard");

  for (;;) {
    int64_t now = esp_timer_get_time();
    float dt = (now - last) / 1e6f;
    if (dt > 0.04f) dt = 0.04f;
    last = now;

    // input: the finger's place steers; any short press starts and restarts; holding the middle
    // with no run on leaves
    float fx = finger_x();
    if (fx >= 0) t_input = now;
    touch_event_t e;
    bool tap = false;
    while (xQueueReceive(q, &e, 0)) {
      if (e.kind == TOUCH_TAP || e.kind == TOUCH_RELEASE) tap = true;
      if (e.kind == TOUCH_LONG && e.zone == 1 && (st == READY || st == OVER)) {
        ESP_LOGI(TAG, "left, best %d", s_best);
        while (touch_down()) vTaskDelay(pdMS_TO_TICKS(10));
        xQueueReset(q);
        return;
      }
    }
    if (((st == READY || st == OVER) && now - t_input > IDLE_MS * 1000LL) || ui_updating()) return;
    // after a run, only a press that began after it ended restarts (the finger is usually still
    // on the strip when the last ship goes)
    if ((st == READY && tap) || (st == OVER && tap && now - t_over > 600000 && touch_presses() != presses_over)) {
      memset(w->rocks, 0, sizeof w->rocks);
      memset(w->shots, 0, sizeof w->shots);
      score = 0, lives = LIVES, hits = 0, t_run = 0, spawn_in = 0.8f, cap_y = -1, spread = 0;
      safe_until = 0, t_fire = now, new_best = false;
      if (fx >= 0) sx = fx;
      st = PLAY;
    }

    // stars drift down behind everything, faster in front
    for (int i = 0; i < MAX_STARS; i++) {
      stars[i].y += (stars[i].layer ? 34.0f : 14.0f) * dt;
      if (stars[i].y >= GFX_H) stars[i] = (star_t){frand(0, GFX_W), 0, stars[i].layer};
    }

    if (st == PLAY) {
      t_run += dt;
      float k = 1.0f - expf(-dt * 22.0f);  // the ship catches up with the finger in ~0.15 s
      if (fx >= 0) sx += (fx - sx) * k;
      if (sx < SHIP_MIN) sx = SHIP_MIN;
      if (sx > SHIP_MAX) sx = SHIP_MAX;

      // the guns: one shot up, or three with the capsule's gun
      if (now - t_fire >= FIRE_MS * 1000LL) {
        t_fire = now;
        int n = spread > 0 ? 3 : 1;
        for (int g = 0; g < n; g++) {
          for (int i = 0; i < MAX_SHOTS; i++) {
            if (shots[i].on) continue;
            shots[i] = (shot_t){true, sx, SHIP_Y - 2, n == 1 ? 0 : (g - 1) * SPREAD_V};
            break;
          }
        }
      }
      if (spread > 0) spread -= dt;
      for (int i = 0; i < MAX_SHOTS; i++) {
        if (!shots[i].on) continue;
        shots[i].y -= SHOT_V * dt;
        shots[i].x += shots[i].vx * dt;
        if (shots[i].y < -4 || shots[i].x < -2 || shots[i].x > GFX_W + 2) shots[i].on = false;
      }

      // new rocks from the top: more often, faster and bigger as the run goes on
      float lvl = fminf(1.0f, t_run / 180.0f);  // 0 .. 1 over three minutes
      spawn_in -= dt;
      if (spawn_in <= 0) {
        rock_t *o = free_rock(rocks);
        if (o) {
          int roll = (int)(esp_random() % 100);
          int size = roll < 25 + (int)(25 * lvl) ? 2 : roll < 65 + (int)(10 * lvl) ? 1 : 0;
          float r = ROCK_R[size];
          float vy = frand(16, 26) + 34 * lvl + (2 - size) * 4;
          *o = (rock_t){true, (uint8_t)size, (uint8_t)ROCK_HP[size], (uint8_t)(esp_random() % SHAPES),
                        frand(r + 2, GFX_W - r - 2), -r, frand(-12, 12), vy, 0};
        }
        spawn_in = frand(0.75f, 1.35f) * (1.45f - 0.95f * lvl);
      }
    }
    // the rocks keep drifting, also behind the start and game-over cards
    for (int i = 0; i < MAX_ROCKS; i++) {
      rock_t *o = &rocks[i];
      if (!o->on) continue;
      o->x += o->vx * dt;
      o->y += o->vy * dt;
      float r = ROCK_R[o->size];
      if (o->x < r && o->vx < 0) o->vx = -o->vx;  // they bounce off the sides
      if (o->x > GFX_W - 1 - r && o->vx > 0) o->vx = -o->vx;
      if (o->y - r > GFX_H) o->on = false;
    }

    if (st == PLAY) {
      // shots against rocks
      for (int i = 0; i < MAX_SHOTS; i++) {
        if (!shots[i].on) continue;
        for (int j = 0; j < MAX_ROCKS; j++) {
          rock_t *o = &rocks[j];
          if (!o->on) continue;
          float r = ROCK_R[o->size] + 1.0f, dx = shots[i].x - o->x, dy = shots[i].y - o->y;
          if (dx * dx + dy * dy > r * r && !(fabsf(dx) <= r && dy > 0 && dy < r + 4)) continue;
          shots[i].on = false;
          hits++;
          if (--o->hp > 0) {
            o->flash = now + 70000;
            o->y -= 1.0f;  // a small knock back
            break;
          }
          // broken: points, flecks, and the halves (or nothing for a small one)
          score += ROCK_PTS[o->size];
          burst(bits, o->x, o->y, 4 + 4 * o->size, 30 + 15 * o->size, now);
          if (o->size == 2 && cap_y < 0 && spread <= 0 && esp_random() % 100 < 22) {
            cap_x = o->x, cap_y = o->y;
          }
          if (o->size > 0) {
            rock_t whole = *o;
            o->on = false;
            for (int h = -1; h <= 1; h += 2) {
              rock_t *p = free_rock(rocks);
              if (!p) break;
              int s = whole.size - 1;
              *p = (rock_t){true, (uint8_t)s, (uint8_t)ROCK_HP[s], (uint8_t)(esp_random() % SHAPES),
                            whole.x + h * ROCK_R[s], whole.y, whole.vx * 0.5f + h * frand(18, 30),
                            whole.vy * frand(0.8f, 1.05f), 0};
            }
          } else {
            o->on = false;
          }
          break;
        }
      }

      // the capsule falls; the ship catches it
      if (cap_y >= 0) {
        cap_y += 30.0f * dt;
        if (fabsf(cap_x - sx) < 8 && cap_y > SHIP_Y - 4 && cap_y < SHIP_Y + SHIP_H + 3) {
          spread = SPREAD_S;
          cap_y = -1;
          ESP_LOGI(TAG, "three-way gun");
        } else if (cap_y > GFX_H + 4) {
          cap_y = -1;
        }
      }

      // rocks against the ship: a circle of 4 px round its middle, and the nose
      if (now >= safe_until) {
        for (int j = 0; j < MAX_ROCKS; j++) {
          rock_t *o = &rocks[j];
          if (!o->on) continue;
          float r = ROCK_R[o->size] - 0.5f;
          float dx = o->x - sx, dy = o->y - (SHIP_Y + 5), dn = o->y - (SHIP_Y + 1);
          if (dx * dx + dy * dy > (r + 4) * (r + 4) && dx * dx + dn * dn > (r + 1) * (r + 1)) continue;
          o->on = false;
          lives--;
          burst(bits, sx, SHIP_Y + 4, 20, 70, now);
          t_lost = now;
          spread = 0;
          ESP_LOGI(TAG, "ship lost at %d (%d left)", score, lives);
          if (lives <= 0) {
            st = OVER;
            t_over = now;
            presses_over = touch_presses();
            if (score > s_best) {
              save_best(score);
              new_best = true;
            }
            ESP_LOGI(TAG, "over at %d after %.0f s, %d hits (best %d)", score, t_run, hits, s_best);
          } else {
            safe_until = now + SAFE_MS * 1000LL;
            // a breather: the rocks close above go
            for (int i = 0; i < MAX_ROCKS; i++) {
              if (rocks[i].on && rocks[i].y > SHIP_Y - 40) {
                burst(bits, rocks[i].x, rocks[i].y, 4, 30, now);
                rocks[i].on = false;
              }
            }
          }
          break;
        }
      }
    }
    for (int i = 0; i < MAX_BITS; i++) {
      if (bits[i].until <= now) continue;
      bits[i].x += bits[i].vx * dt;
      bits[i].y += bits[i].vy * dt;
      bits[i].vx *= 1.0f - 2.5f * dt;
      bits[i].vy *= 1.0f - 2.5f * dt;
    }

    // draw
    gfx_bind(fb);
    gfx_clear();
    for (int i = 0; i < MAX_STARS; i++) {
      gfx_pixel((int)stars[i].x, (int)stars[i].y, 15);
      if (stars[i].layer && i % 4 == 1) gfx_pixel((int)stars[i].x, (int)stars[i].y + 1, 15);
    }
    for (int i = 0; i < MAX_ROCKS; i++) {
      if (rocks[i].on) draw_rock(w, &rocks[i], now);
    }
    for (int i = 0; i < MAX_SHOTS; i++) {
      if (shots[i].on) gfx_fill((int)lroundf(shots[i].x), (int)lroundf(shots[i].y), 1, 4, 15);
    }
    if (cap_y >= 0 && ((now / 150000) & 1)) draw_capsule((int)cap_x, (int)cap_y);
    bool blink = now < safe_until && ((now / 110000) & 1);
    bool gone = st == OVER || (st == PLAY && now - t_lost < 350000 && t_lost);
    if (st != OVER && !blink && !gone) draw_ship((int)lroundf(sx), SHIP_Y, st == PLAY && ((now / 60000) & 1));
    for (int i = 0; i < MAX_BITS; i++) {
      if (bits[i].until > now) gfx_pixel((int)bits[i].x, (int)bits[i].y, 15);
    }
    char s[28];
    if (st == PLAY) {  // the score at the top left, ships left (and the gun's time) at the top right
      snprintf(s, sizeof s, "%d", score);
      gfx_fill(0, 0, gfx_text_width(&font_small, s) + 4, HUD_H, 0);
      gfx_text(&font_small, 2, 1, s, 15, GFX_LEFT);
      int x = GFX_W - 2 - 5;
      gfx_fill(GFX_W - 2 - 7 * LIVES, 0, 7 * LIVES + 2, HUD_H, 0);
      for (int i = 0; i < lives; i++, x -= 7) draw_life(x, 3);
      if (spread > 0) {
        int w = (int)(30 * spread / SPREAD_S) + 1;
        gfx_fill(GFX_W / 2 - 15, 3, w, 2, 15);
      }
    }
    if (st == READY || st == OVER) gfx_fill(0, 30, GFX_W, 70, 0);
    if (st == READY) {
      gfx_text(&font_medium, GFX_W / 2, 36, "Star Guard", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 58, "tap to start", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 68, "slide to steer", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 78, "the guns fire on their own", 15, GFX_CENTER);
      snprintf(s, sizeof s, "best %d", s_best);
      gfx_text(&font_small, GFX_W / 2, 89, s, 15, GFX_CENTER);
    } else if (st == OVER) {
      gfx_text(&font_medium, GFX_W / 2, 36, new_best ? "New best!" : "Game over", 15, GFX_CENTER);
      snprintf(s, sizeof s, "%d", score);
      gfx_text(&font_medium, GFX_W / 2, 56, s, 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 78, "tap to fly again", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 88, "hold the middle to leave", 15, GFX_CENTER);
    }
    show(fb);
    vTaskDelay(pdMS_TO_TICKS(12));
  }
}

void game_star(QueueHandle_t q, uint8_t *fb, void (*show)(const uint8_t *fb)) {
  game_star_best();
  world_t *w = heap_caps_calloc(1, sizeof *w, MALLOC_CAP_SPIRAM);
  if (!w) w = calloc(1, sizeof *w);
  if (!w) {
    ESP_LOGE(TAG, "no memory");
    return;
  }
  run(w, q, fb, show);
  free(w);
}
