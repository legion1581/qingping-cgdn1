#include "logbuf.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#define SIZE_PSRAM (32 * 1024)
#define SIZE_INTERNAL (4 * 1024)
#define LOG_LINE_LEN 192

static char *s_buf;
static size_t s_size, s_head, s_len;  // ring: s_len bytes ending before (s_head + s_len) % s_size
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_prev;

static void put(const char *p, size_t n) {
  portENTER_CRITICAL(&s_mux);
  for (size_t i = 0; i < n; i++) {
    s_buf[(s_head + s_len) % s_size] = p[i];
    if (s_len < s_size) {
      s_len++;
    } else {
      s_head = (s_head + 1) % s_size;  // full: drop the oldest byte
    }
  }
  portEXIT_CRITICAL(&s_mux);
}

// Formatting happens on the caller's stack, outside the lock.
static int hook(const char *fmt, va_list ap) {
  char line[LOG_LINE_LEN];
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(line, sizeof(line), fmt, ap2);
  va_end(ap2);
  if (n > 0) {
    size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
    if ((size_t)n >= sizeof(line)) line[len - 1] = '\n';
    put(line, len);
  }
  return s_prev ? s_prev(fmt, ap) : n;
}

void logbuf_start(void) {
  if (s_buf) return;
  s_buf = heap_caps_malloc(SIZE_PSRAM, MALLOC_CAP_SPIRAM);
  s_size = SIZE_PSRAM;
  if (!s_buf) {
    s_buf = heap_caps_malloc(SIZE_INTERNAL, MALLOC_CAP_INTERNAL);
    s_size = SIZE_INTERNAL;
  }
  if (!s_buf) return;
  s_prev = esp_log_set_vprintf(hook);
}

size_t logbuf_size(void) {
  return s_buf ? s_size : 0;
}

size_t logbuf_read(char *out, size_t max) {
  if (!s_buf) return 0;
  portENTER_CRITICAL(&s_mux);
  size_t n = s_len < max ? s_len : max;
  size_t start = (s_head + s_len - n) % s_size;  // the newest n bytes
  size_t first = s_size - start < n ? s_size - start : n;  // two memcpys: short critical section
  memcpy(out, s_buf + start, first);
  memcpy(out + first, s_buf, n - first);
  portEXIT_CRITICAL(&s_mux);
  return n;
}
