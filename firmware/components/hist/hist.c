// Reading history: one record per hour (mean, min and max of the 60 s samples of each metric),
// 31 days kept in PSRAM for the web page and appended to a flash ring so it survives restarts.
//
// The ring is a range of the `test` partition stock never uses (docs/hardware.md "Flash use").
// 64-byte records, 64 per 4 KB sector; the sector ahead is erased when the ring wraps, so at
// least (sectors - 1) * 64 hours stay readable. The hour still being collected is also written
// at restart, so a restart only loses the samples since then.

#include "memwatch.h"
#include "hist.h"

#include <math.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sensors.h"

static const char *TAG = "hist";

#define SECTOR 4096
#define REC_SIZE 64
#define RING_SECTORS (HIST_RING_A_SECTORS + HIST_RING_B_SECTORS)
#define SLOTS (RING_SECTORS * SECTOR / REC_SIZE)
#define PER_SECTOR (SECTOR / REC_SIZE)
#define MAGIC 0x4831
#define SAMPLE_S 60
#define TIME_VALID 1735689600  // 2025-01-01: before this the clock has not been set

// Scale of the stored int16 per metric (temperature and humidity in tenths).
static const int16_t SCALE[HIST_METRICS] = {10, 10, 1, 1, 1, 1};
static const char *const KEYS[HIST_METRICS] = {"temp", "rh", "co2", "pm25", "pm10", "pm1"};

typedef struct __attribute__((packed)) {
  uint16_t magic;
  uint16_t crc;  // CRC-16 of the bytes after it
  uint32_t seq;
  uint32_t hour;  // unix time / 3600
  uint16_t n[HIST_METRICS];
  int16_t mean[HIST_METRICS], mn[HIST_METRICS], mx[HIST_METRICS];
  uint8_t pad[REC_SIZE - 12 - 2 * HIST_METRICS - 6 * HIST_METRICS];
} frec_t;
_Static_assert(sizeof(frec_t) == REC_SIZE, "record size");

typedef struct {
  uint32_t hour;  // 0: empty
  uint32_t seq;   // flash record it came from
  uint16_t n[HIST_METRICS];
  int16_t mean[HIST_METRICS], mn[HIST_METRICS], mx[HIST_METRICS];
} hour_t;

static hour_t *s_ram;  // HIST_HOURS entries, slot hour % HIST_HOURS
static SemaphoreHandle_t s_lock;
static const esp_partition_t *s_part;
static uint32_t s_seq, s_head;  // next sequence number and slot
static int s_records;            // valid records found at start

// The hour being collected.
static struct {
  uint32_t hour;
  double sum[HIST_METRICS];
  uint16_t n[HIST_METRICS];
  int16_t mn[HIST_METRICS], mx[HIST_METRICS];
} s_cur;

static uint16_t rec_crc(const frec_t *r) {
  return esp_rom_crc16_le(0, (const uint8_t *)r + 4, REC_SIZE - 4);
}

static hour_t *slot_of(uint32_t hour) {
  return &s_ram[hour % HIST_HOURS];
}

// Ring slot -> offset in the `test` partition: the ring spans two free ranges.
static uint32_t slot_off(uint32_t slot) {
  uint32_t sec = slot / PER_SECTOR, in = (slot % PER_SECTOR) * REC_SIZE;
  if (sec < HIST_RING_A_SECTORS) return HIST_RING_A + sec * SECTOR + in;
  return HIST_RING_B + (sec - HIST_RING_A_SECTORS) * SECTOR + in;
}

static void ring_load(void) {
  frec_t r;
  uint32_t best = 0;
  bool any = false;
  for (uint32_t i = 0; i < SLOTS; i++) {
    if (esp_partition_read(s_part, slot_off(i), &r, sizeof(r)) != ESP_OK) break;
    if (r.magic != MAGIC || r.crc != rec_crc(&r)) continue;
    s_records++;
    if (!any || r.seq > best) {
      best = r.seq;
      s_head = (i + 1) % SLOTS;
      any = true;
    }
    hour_t *h = slot_of(r.hour);
    // the same hour can be there twice (written at a restart, then completed): keep the later
    if (h->hour < r.hour || (h->hour == r.hour && h->seq < r.seq)) {
      h->hour = r.hour;
      h->seq = r.seq;
      memcpy(h->n, r.n, sizeof(h->n));
      memcpy(h->mean, r.mean, sizeof(h->mean));
      memcpy(h->mn, r.mn, sizeof(h->mn));
      memcpy(h->mx, r.mx, sizeof(h->mx));
    }
  }
  s_seq = any ? best + 1 : 1;
}

static void ring_append(const hour_t *h) {
  frec_t r;
  memset(&r, 0xFF, sizeof(r));
  r.magic = MAGIC;
  r.seq = s_seq;
  r.hour = h->hour;
  memcpy(r.n, h->n, sizeof(r.n));
  memcpy(r.mean, h->mean, sizeof(r.mean));
  memcpy(r.mn, h->mn, sizeof(r.mn));
  memcpy(r.mx, h->mx, sizeof(r.mx));
  r.crc = rec_crc(&r);
  for (int tries = 0; tries < 2; tries++) {
    uint32_t off = slot_off(s_head);
    if (s_head % PER_SECTOR == 0) {
      esp_partition_erase_range(s_part, off, SECTOR);
    } else {
      uint8_t b[REC_SIZE];
      bool blank = esp_partition_read(s_part, off, b, sizeof(b)) == ESP_OK;
      for (int i = 0; blank && i < REC_SIZE; i++) blank = b[i] == 0xFF;
      if (!blank) {  // a torn write: start the next sector
        s_head = (s_head / PER_SECTOR + 1) * PER_SECTOR % SLOTS;
        continue;
      }
    }
    if (esp_partition_write(s_part, off, &r, sizeof(r)) == ESP_OK) {
      s_seq++;
      s_head = (s_head + 1) % SLOTS;
    } else {
      ESP_LOGW(TAG, "write at %#lx failed", (unsigned long)off);
    }
    return;
  }
}

static void cur_to_hour(hour_t *h) {
  memset(h, 0, sizeof(*h));
  h->hour = s_cur.hour;
  for (int m = 0; m < HIST_METRICS; m++) {
    h->n[m] = s_cur.n[m];
    h->mean[m] = s_cur.n[m] ? (int16_t)lround(s_cur.sum[m] / s_cur.n[m]) : 0;
    h->mn[m] = s_cur.mn[m];
    h->mx[m] = s_cur.mx[m];
  }
}

static bool cur_any(void) {
  for (int m = 0; m < HIST_METRICS; m++) {
    if (s_cur.n[m]) return true;
  }
  return false;
}

// Finishes the hour being collected: into RAM and onto flash.
static void cur_flush(void) {
  if (!s_cur.hour || !cur_any()) return;
  hour_t h;
  cur_to_hour(&h);
  h.seq = s_seq;
  *slot_of(h.hour) = h;
  ring_append(&h);
}

static void cur_start(uint32_t hour) {
  memset(&s_cur, 0, sizeof(s_cur));
  s_cur.hour = hour;
  // continue an hour saved at a restart
  const hour_t *h = slot_of(hour);
  if (h->hour == hour) {
    for (int m = 0; m < HIST_METRICS; m++) {
      s_cur.n[m] = h->n[m];
      s_cur.sum[m] = (double)h->mean[m] * h->n[m];
      s_cur.mn[m] = h->mn[m];
      s_cur.mx[m] = h->mx[m];
    }
  }
}

static void add(int m, float v) {
  int16_t x = (int16_t)lroundf(v * SCALE[m]);
  if (!s_cur.n[m] || x < s_cur.mn[m]) s_cur.mn[m] = x;
  if (!s_cur.n[m] || x > s_cur.mx[m]) s_cur.mx[m] = x;
  s_cur.sum[m] += x;
  s_cur.n[m]++;
}

static void sample(void) {
  time_t now = time(NULL);
  if (now < TIME_VALID) return;
  uint32_t hour = (uint32_t)(now / 3600);
  sensors_t d;
  sensors_get(&d);
  xSemaphoreTake(s_lock, portMAX_DELAY);
  if (hour != s_cur.hour) {
    if (hour > s_cur.hour) cur_flush();  // a clock set backwards drops the hour being collected
    cur_start(hour);
  }
  if (d.th_ok) {
    add(0, d.temp);
    add(1, d.rh);
  }
  if (d.co2_ok) add(2, d.co2);
  if (d.pm_ok) {
    add(3, d.pm25);
    add(4, d.pm10);
    add(5, d.pm1);
  }
  xSemaphoreGive(s_lock);
}

static void hist_task(void *arg) {
  int64_t last = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(5000));
    time_t now = time(NULL);
    // on the minute, and at once when the clock is first set
    if (now >= TIME_VALID && (now / SAMPLE_S != last / SAMPLE_S || last < TIME_VALID)) {
      last = now;
      sample();
    }
  }
}

static void on_shutdown(void) {
  if (!s_lock) return;
  xSemaphoreTake(s_lock, pdMS_TO_TICKS(500));
  cur_flush();
  xSemaphoreGive(s_lock);
}

void hist_start(void) {
  s_part = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_TEST, "test");
  if (!s_part || s_part->size < HIST_RING_B + HIST_RING_B_SECTORS * SECTOR) {
    ESP_LOGE(TAG, "no `test` partition for the history");
    return;
  }
  s_ram = heap_caps_calloc(HIST_HOURS, sizeof(hour_t), MALLOC_CAP_SPIRAM);
  if (!s_ram) s_ram = calloc(HIST_HOURS, sizeof(hour_t));
  if (!s_ram) return;
  s_lock = xSemaphoreCreateMutex();
  ring_load();
  ESP_LOGI(TAG, "%d records on flash, next slot %lu", s_records, (unsigned long)s_head);
  esp_register_shutdown_handler(on_shutdown);
  task_create_psram(hist_task, "hist", 3072, NULL, 2, NULL);  // flash goes through flashq
}

int hist_metric(const char *key) {
  for (int m = 0; m < HIST_METRICS; m++) {
    if (!strcmp(key, KEYS[m])) return m;
  }
  return -1;
}

int hist_scale(int m) {
  return SCALE[m];
}

uint32_t hist_get(int m, uint32_t *end_hour, int16_t *mean, int16_t *mn, int16_t *mx, uint16_t *n) {
  if (!s_lock || m < 0 || m >= HIST_METRICS) return 0;
  time_t now = time(NULL);
  uint32_t last = now >= TIME_VALID ? (uint32_t)(now / 3600) : 0;
  xSemaphoreTake(s_lock, portMAX_DELAY);
  if (!last) {  // clock not set yet: up to the newest stored hour
    for (int i = 0; i < HIST_HOURS; i++) {
      if (s_ram[i].hour > last) last = s_ram[i].hour;
    }
  }
  hour_t cur;
  cur_to_hour(&cur);
  for (int i = 0; i < HIST_HOURS; i++) {
    uint32_t hour = last - (HIST_HOURS - 1) + i;
    const hour_t *h = (cur.hour == hour && s_cur.n[m]) ? &cur : slot_of(hour);
    if (h->hour == hour && h->n[m]) {
      mean[i] = h->mean[m];
      mn[i] = h->mn[m];
      mx[i] = h->mx[m];
      n[i] = h->n[m];
    } else {
      n[i] = 0;
    }
  }
  xSemaphoreGive(s_lock);
  *end_hour = last + 1;
  return HIST_HOURS;
}

void hist_clear(void) {
  if (!s_lock) return;
  xSemaphoreTake(s_lock, portMAX_DELAY);
  esp_partition_erase_range(s_part, HIST_RING_A, HIST_RING_A_SECTORS * SECTOR);
  esp_partition_erase_range(s_part, HIST_RING_B, HIST_RING_B_SECTORS * SECTOR);
  memset(s_ram, 0, HIST_HOURS * sizeof(hour_t));
  uint32_t hour = s_cur.hour;
  memset(&s_cur, 0, sizeof(s_cur));
  s_cur.hour = hour;
  s_head = 0;
  s_seq = 1;
  s_records = 0;
  xSemaphoreGive(s_lock);
  ESP_LOGI(TAG, "cleared");
}

int hist_hours_stored(void) {
  if (!s_lock) return 0;
  int c = 0;
  xSemaphoreTake(s_lock, portMAX_DELAY);
  for (int i = 0; i < HIST_HOURS; i++) c += s_ram[i].hour != 0;
  xSemaphoreGive(s_lock);
  return c;
}
