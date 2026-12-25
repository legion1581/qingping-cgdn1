// Bounce Ball (games.h): a ball, a paddle and a wall of bricks, drawn for the 1-bit panel. The
// paddle sits under the finger: its position on the strip maps straight onto the screen width
// (left end = left edge), so sliding along the strip slides the paddle. Where the ball meets
// the paddle sets the angle it leaves at. Clear the wall for the next, faster level; three
// balls per game; the best score is kept.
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

static const char *TAG = "ball";

#define TOP 13          // the play field starts under the score line
#define COLS 8
#define ROWS 4
#define BRICK_W 18
#define BRICK_H 6
#define BRICK_X0 1
#define BRICK_Y0 18
#define BRICK_DX 20
#define BRICK_DY 8
#define PADDLE_Y 120
#define PADDLE_H 3
#define BALL 4          // the ball is BALL x BALL, corners off
#define SPEED0 75.0f    // px/s on level 1
#define SPEED_LEVEL 12.0f
#define SPEED_HIT 1.5f  // each paddle hit
#define SPEED_MAX 175.0f
#define MAX_ANGLE 1.05f // radians from straight up at the paddle's edge
#define SERVE_MS 900    // the ball rides the paddle this long, then goes
#define LIVES 3
#define IDLE_MS 60000
#define POS_LEFT 0xE1   // raw strip position at the left end
#define POS_RIGHT 0x09  // and at the right end
#define MAX_BITS 24

typedef struct {
  float x, y, vx, vy;
  int64_t until;
} bit_t;  // a fleck of a broken brick

static int s_best = -1;

int game_ball_best(void) {
  if (s_best < 0) {
    char b[12];
    s_best = settings_get_str("ball_best", b, sizeof b) == ESP_OK ? atoi(b) : 0;
  }
  return s_best;
}

static void save_best(int score) {
  char b[12];
  snprintf(b, sizeof b, "%d", score);
  settings_set_str("ball_best", b);
  s_best = score;
}

static int paddle_w(int level) {
  int w = 30 - 2 * (level - 1);
  return w < 18 ? 18 : w;
}

// The finger's place on the strip, as the paddle's centre in screen pixels; -1 with no finger.
static float finger_x(void) {
  if (!touch_down()) return -1;
  uint8_t pos, flags;
  touch_last(&pos, &flags);
  float u = (float)(POS_LEFT - (int)pos) / (float)(POS_LEFT - POS_RIGHT);  // 0 left .. 1 right
  if (u < 0) u = 0;
  if (u > 1) u = 1;
  return u * GFX_W;
}

static void draw_brick(int c, int r) {
  int x = BRICK_X0 + c * BRICK_DX, y = BRICK_Y0 + r * BRICK_DY;
  if (r & 1) {
    gfx_frame(x, y, BRICK_W, BRICK_H, 15);
  } else {
    gfx_fill(x, y, BRICK_W, BRICK_H, 15);
  }
}

typedef enum { READY, SERVE, PLAY, OVER } state_t;

void game_ball(QueueHandle_t q, uint8_t *fb, void (*show)(const uint8_t *fb)) {
  game_ball_best();
  state_t st = READY;
  bool brick[ROWS][COLS];
  bit_t bits[MAX_BITS] = {0};
  int level = 1, lives = LIVES, score = 0, left = 0;
  float px = GFX_W / 2.0f, bx = 0, by = 0, vx = 0, vy = 0, speed = SPEED0;
  bool new_best = false;
  int64_t last = esp_timer_get_time(), t_input = last, t_serve = 0, t_over = 0, t_flash = 0;
  ESP_LOGI(TAG, "Bounce Ball");

#define FILL_WALL()                                     \
  do {                                                  \
    for (int r = 0; r < ROWS; r++)                      \
      for (int c = 0; c < COLS; c++) brick[r][c] = true; \
    left = ROWS * COLS;                                 \
  } while (0)
  FILL_WALL();

  for (;;) {
    int64_t now = esp_timer_get_time();
    float dt = (now - last) / 1e6f;
    if (dt > 0.04f) dt = 0.04f;
    last = now;

    // input: the finger's place moves the paddle; the queue starts, restarts and leaves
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
      level = 1;
      lives = LIVES;
      score = 0;
      speed = SPEED0;
      new_best = false;
      FILL_WALL();
      st = SERVE;
      t_serve = now;
    }

    int pw = paddle_w(level);
    if (fx >= 0) {
      // follow the finger closely, smoothing the strip's jitter a little
      float k = 1.0f - expf(-dt * 30.0f);
      px += (fx - px) * k;
    }
    if (px < pw / 2.0f) px = pw / 2.0f;
    if (px > GFX_W - pw / 2.0f) px = GFX_W - pw / 2.0f;

    if (st == SERVE) {
      bx = px - BALL / 2.0f;
      by = PADDLE_Y - BALL;
      if (now - t_serve > SERVE_MS * 1000LL) {
        float a = ((float)(esp_random() % 100) / 100.0f - 0.5f) * 0.8f;  // a little off straight
        vx = speed * sinf(a);
        vy = -speed * cosf(a);
        st = PLAY;
      }
    } else if (st == PLAY) {
      // small steps, so the ball can't skip through a brick or the paddle
      float travel = speed * dt;
      int steps = (int)(travel / 1.5f) + 1;
      float sdt = dt / steps;
      for (int s = 0; s < steps && st == PLAY; s++) {
        float ox = bx, oy = by;
        bx += vx * sdt;
        by += vy * sdt;
        if (bx < 0) bx = 0, vx = fabsf(vx);
        if (bx > GFX_W - BALL) bx = GFX_W - BALL, vx = -fabsf(vx);
        if (by < TOP) by = TOP, vy = fabsf(vy);
        // the paddle: the angle out depends on where it hit
        float pl = px - pw / 2.0f;
        if (vy > 0 && oy + BALL <= PADDLE_Y && by + BALL >= PADDLE_Y && bx + BALL > pl - 1 && bx < pl + pw + 1) {
          float off = ((bx + BALL / 2.0f) - px) / (pw / 2.0f);
          if (off < -1) off = -1;
          if (off > 1) off = 1;
          speed = fminf(SPEED_MAX, speed + SPEED_HIT);
          vx = speed * sinf(off * MAX_ANGLE);
          vy = -speed * cosf(off * MAX_ANGLE);
          by = PADDLE_Y - BALL;
          t_flash = now;
        }
        // bricks: one per step; which face it came through decides the bounce
        int c0 = (int)((bx - BRICK_X0) / BRICK_DX), r0 = (int)((by - BRICK_Y0) / BRICK_DY);
        bool hit = false;
        for (int r = r0 - 1; r <= r0 + 1 && !hit; r++) {
          for (int c = c0 - 1; c <= c0 + 1 && !hit; c++) {
            if (r < 0 || r >= ROWS || c < 0 || c >= COLS || !brick[r][c]) continue;
            float x = BRICK_X0 + c * BRICK_DX, y = BRICK_Y0 + r * BRICK_DY;
            if (bx + BALL <= x || bx >= x + BRICK_W || by + BALL <= y || by >= y + BRICK_H) continue;
            hit = true;
            brick[r][c] = false;
            left--;
            score += (ROWS - r) * 10 * level;
            bool from_side = ox + BALL <= x || ox >= x + BRICK_W;
            if (from_side) {
              vx = -vx;
              bx = ox;
            } else {
              vy = -vy;
              by = oy;
            }
            for (int i = 0, n = 0; i < MAX_BITS && n < 6; i++) {  // flecks fly off
              if (bits[i].until > now) continue;
              float a = (float)(esp_random() % 628) / 100.0f;
              float v = 30.0f + (float)(esp_random() % 50);
              bits[i] = (bit_t){x + BRICK_W / 2.0f, y + BRICK_H / 2.0f, v * cosf(a), v * sinf(a),
                                now + 250000 + (int64_t)(esp_random() % 200000)};
              n++;
            }
          }
        }
        if (left == 0) {  // the wall is down: the next one, faster, with a narrower paddle
          level++;
          speed = SPEED0 + SPEED_LEVEL * (level - 1);
          if (speed > SPEED_MAX) speed = SPEED_MAX;
          FILL_WALL();
          st = SERVE;
          t_serve = now;
          ESP_LOGI(TAG, "level %d", level);
        } else if (by > GFX_H) {  // missed
          lives--;
          if (lives <= 0) {
            st = OVER;
            t_over = now;
            if (score > s_best) {
              save_best(score);
              new_best = true;
            }
            ESP_LOGI(TAG, "over at %d, level %d (best %d)", score, level, s_best);
          } else {
            st = SERVE;
            t_serve = now;
          }
        }
      }
    }
    for (int i = 0; i < MAX_BITS; i++) {
      if (bits[i].until <= now) continue;
      bits[i].x += bits[i].vx * dt;
      bits[i].y += bits[i].vy * dt;
      bits[i].vy += 200.0f * dt;  // they fall
    }

    // draw
    gfx_bind(fb);
    gfx_clear();
    char s[24];
    for (int r = 0; r < ROWS; r++)
      for (int c = 0; c < COLS; c++)
        if (brick[r][c]) draw_brick(c, r);
    for (int i = 0; i < MAX_BITS; i++) {
      if (bits[i].until > now) gfx_pixel((int)bits[i].x, (int)bits[i].y, 15);
    }
    int pl = (int)lroundf(px - pw / 2.0f);
    bool flash = now - t_flash < 60000;  // the paddle gives a little as the ball lands
    gfx_fill(pl, PADDLE_Y + (flash ? 1 : 0), pw, PADDLE_H, 15);
    if (st == SERVE || st == PLAY) {
      gfx_fill((int)bx + 1, (int)by, BALL - 2, BALL, 15);
      gfx_fill((int)bx, (int)by + 1, BALL, BALL - 2, 15);
    }
    if (st != READY) {
      snprintf(s, sizeof s, "%d", score);
      gfx_text(&font_small, GFX_W - 3, 1, s, 15, GFX_RIGHT);
      for (int i = 0; i < lives; i++) {  // balls left
        gfx_fill(3 + i * 7, 4, 4, 4, 15);
      }
      snprintf(s, sizeof s, "L%d", level);
      gfx_text(&font_small, GFX_W / 2, 1, s, 15, GFX_CENTER);
    }
    if (st == READY) {
      gfx_text(&font_medium, GFX_W / 2, 52, "Bounce Ball", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 74, "tap to start, slide to move", 15, GFX_CENTER);
      snprintf(s, sizeof s, "best %d", s_best);
      gfx_text(&font_small, GFX_W / 2, 90, s, 15, GFX_CENTER);
    } else if (st == OVER) {
      gfx_fill(0, 50, GFX_W, 52, 0);
      gfx_text(&font_medium, GFX_W / 2, 52, new_best ? "New best!" : "Game over", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 74, "tap to play again", 15, GFX_CENTER);
      gfx_text(&font_small, GFX_W / 2, 88, "hold the middle to leave", 15, GFX_CENTER);
    }
    show(fb);
    vTaskDelay(pdMS_TO_TICKS(12));
  }
#undef FILL_WALL
}
