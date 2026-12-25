#include "touch.h"
#include "memwatch.h"

#include <stdbool.h>
#include <stdlib.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"

#define PIN_SDA 12
#define PIN_SCL 14
#define PIN_INT 32
#define TOUCH_ADDR 0x0C

#define TAP_MAX 25
// Units of travel before a touch counts as a drag; less is a press (a finger rolling on the
// strip moves its reported position a few units). More in the middle, where a press is a tap
// or the long press and a swipe soon goes much further anyway.
#define DRAG_MIN_MID 10
#define DRAG_MIN_END 8
#define SPEED_MS 100    // release speed: position change over this long
#define HIST 16         // position samples kept for it (one per ~10 ms loop)
#define LONG_MS 700
#define HOLD_MS 7000  // stock: 40 x 180 ms = 7.2 s
#define RELEASE_TIMEOUT_MS 150  // INT stayed high this long while "down": treat as released
// Stock's end zones (measured on stock 4.8.5 in the simulator): a still touch below 60 is the
// right end, above 185 the left end; 60..185 is the middle (stock: no page change there).
#define ZONE_LOW 60
#define ZONE_HIGH 185

static const char *TAG = "touch";

static i2c_master_dev_handle_t s_dev;
static QueueHandle_t s_q;
static volatile uint8_t s_last_pos, s_last_flags;

static int64_t now_ms(void) {
  return esp_timer_get_time() / 1000;
}

static uint8_t zone_of(uint8_t pos) {
  return pos < ZONE_LOW ? 0 : (pos > ZONE_HIGH ? 2 : 1);
}

static void post(touch_kind_t kind, uint8_t pos, int travel, int speed) {
  touch_event_t e = {.kind = kind, .zone = zone_of(pos), .pos = pos, .travel = travel, .speed = speed};
  xQueueSend(s_q, &e, 0);
  static const char *const names[] = {"tap", "drag", "release", "long", "hold"};
  ESP_LOGI(TAG, "%s zone %u pos 0x%02x travel %d speed %d", names[kind], e.zone, pos, travel, speed);
}

static bool s_long_sent, s_hold_sent;
static int s_max_travel;  // furthest the finger got from where it went down
static volatile bool s_dragging;
static volatile int s_travel;
static struct {
  int64_t t;
  uint8_t pos;
} s_hist[HIST];
static int s_hist_n;

static void hist_add(int64_t t, uint8_t pos) {
  s_hist[s_hist_n++ % HIST] = (typeof(s_hist[0])){t, pos};
}

// Position change over the last SPEED_MS (stock logs the same idea as `release_speed`).
static int speed_now(int64_t now, uint8_t last) {
  int n = s_hist_n < HIST ? s_hist_n : HIST;
  uint8_t from = last;
  for (int i = 1; i <= n; i++) {
    const typeof(s_hist[0]) *h = &s_hist[(s_hist_n - i) % HIST];
    from = h->pos;
    if (now - h->t >= SPEED_MS) {
      break;
    }
  }
  return (int)last - (int)from;
}

// Finger up (or its report lost). A drag ends with TOUCH_RELEASE. Like stock, a still touch
// at either end counts as a tap however long it lasted (only the 7 s network-reset hold
// doesn't); in the middle a touch held past LONG_MS was the long press and is not a tap too.
static void released(int64_t now, uint8_t start, uint8_t last) {
  int travel = (int)last - (int)start;
  if (s_dragging) {
    s_dragging = false;
    post(TOUCH_RELEASE, start, travel, speed_now(now, last));
  } else if (abs(travel) < TAP_MAX && !s_hold_sent && !(s_long_sent && zone_of(start) == 1)) {
    post(TOUCH_TAP, start, travel, 0);
  }
}

bool touch_travel(int *travel) {
  *travel = s_travel;
  return s_dragging;
}

static volatile bool s_finger;  // a finger is on the strip now
static volatile uint32_t s_presses;  // finger landings so far

bool touch_down(void) {
  return s_finger;
}

uint32_t touch_presses(void) {
  return s_presses;
}

static void touch_task(void *arg) {
  bool down = false;
  uint8_t start = 0, last = 0;
  int64_t t_down = 0, t_read = 0;

  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(10));
    int64_t now = now_ms();

    if (gpio_get_level(PIN_INT) == 0) {
      uint8_t b[2];
      if (i2c_master_receive(s_dev, b, sizeof(b), 20) != ESP_OK) {
        continue;
      }
      s_last_pos = b[0];
      s_last_flags = b[1];
      t_read = now;
      bool finger = b[1] & 0x80;
      if (finger && !down) {
        down = true;
        s_long_sent = false;
        s_hold_sent = false;
        s_dragging = false;
        start = last = b[0];
        s_travel = 0;
        s_max_travel = 0;
        s_hist_n = 0;
        t_down = now;
        hist_add(now, last);
      } else if (finger) {
        last = b[0];
        hist_add(now, last);
        // Stock: the page follows a moving finger at once (a carousel), not only on release.
        int travel = (int)last - (int)start;
        s_travel = travel;
        if (abs(travel) > s_max_travel) {
          s_max_travel = abs(travel);
        }
        if (!s_dragging && !s_long_sent && abs(travel) >= (zone_of(start) == 1 ? DRAG_MIN_MID : DRAG_MIN_END)) {
          s_dragging = true;
          post(TOUCH_DRAG, start, travel, 0);
        }
      } else if (down) {
        down = false;
        released(now, start, last);
      }
    } else if (down && now - t_read > RELEASE_TIMEOUT_MS && now - t_down > RELEASE_TIMEOUT_MS) {
      down = false;  // the controller stopped reporting without a finger-up: take it as one
      released(now, start, last);
    }

    if (down && !s_finger) s_presses++;
    s_finger = down;
    // A long press is a still finger: not one that dragged away and came back.
    if (down && !s_long_sent && now - t_down >= LONG_MS && s_max_travel < TAP_MAX) {
      s_long_sent = true;
      post(TOUCH_LONG, start, 0, 0);
    }
    if (down && s_long_sent && !s_hold_sent && now - t_down >= HOLD_MS && s_max_travel < TAP_MAX) {
      s_hold_sent = true;
      post(TOUCH_HOLD, start, 0, 0);
    }
  }
}

void touch_start(QueueHandle_t q) {
  s_q = q;
  gpio_config_t io = {.pin_bit_mask = 1ULL << PIN_INT, .mode = GPIO_MODE_INPUT,
                      .pull_up_en = GPIO_PULLUP_ENABLE};
  gpio_config(&io);

  i2c_master_bus_config_t bus_cfg = {
      .i2c_port = I2C_NUM_1,
      .sda_io_num = PIN_SDA,
      .scl_io_num = PIN_SCL,
      .clk_source = I2C_CLK_SRC_DEFAULT,
      .glitch_ignore_cnt = 7,
      .flags.enable_internal_pullup = true,
  };
  i2c_master_bus_handle_t bus;
  ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &bus));
  i2c_device_config_t dev_cfg = {
      .dev_addr_length = I2C_ADDR_BIT_LEN_7,
      .device_address = TOUCH_ADDR,
      .scl_speed_hz = 400000,
  };
  ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &dev_cfg, &s_dev));
  task_create_psram(touch_task, "touch", 4096, NULL, 6, NULL);  // I2C and a queue only
  ESP_LOGI(TAG, "started");
}

void touch_last(uint8_t *pos, uint8_t *flags) {
  *pos = s_last_pos;
  *flags = s_last_flags;
}
