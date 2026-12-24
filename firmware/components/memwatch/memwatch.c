#include "memwatch.h"

#include <string.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_private/cache_utils.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"

static const char *TAG = "mem";

static memwatch_event_t s_ev[MEMWATCH_EVENTS];
static volatile uint32_t s_count;              // lows recorded so far
static volatile uint32_t s_low = MEMWATCH_THRESHOLD;  // next event below this
static volatile uint32_t s_min = UINT32_MAX;          // true low since start
static volatile bool s_on;
static uint32_t s_logged;

// Runs on every internal allocation in task context, with the cache on (so flash code is
// fine). It must not allocate or lock. Two cores racing here can at worst mix one record.
static void __attribute__((noinline)) record(size_t size, uint32_t caps) {
  size_t free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);  // sums counters, no lock
  if (free < s_min) {
    s_min = free;
  }
  if (free >= s_low) {
    return;
  }
  s_low = free > MEMWATCH_STEP ? free - MEMWATCH_STEP : 0;
  memwatch_event_t *e = &s_ev[s_count % MEMWATCH_EVENTS];
  e->uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
  e->free = free;
  e->size = size;
  e->caps = caps;
  const char *n = pcTaskGetName(NULL);
  strlcpy(e->task, n ? n : "?", sizeof(e->task));
  s_count++;
}

// Heap hooks (CONFIG_HEAP_USE_HOOKS). They can run from ISRs or with the cache off, so
// they stay in IRAM (the heap header declares them HEAP_IRAM_ATTR) and bail out before
// touching flash code.
void esp_heap_trace_alloc_hook(void *ptr, size_t size, uint32_t caps) {
  if (!s_on || !ptr || !esp_ptr_internal(ptr)) {
    return;
  }
  if (xPortInIsrContext() || !spi_flash_cache_enabled()) {
    return;
  }
  record(size, caps);
}

void esp_heap_trace_free_hook(void *ptr) {
  (void)ptr;
}

static void check(void *arg) {
  (void)arg;
  uint32_t n = s_count;
  if (n - s_logged > MEMWATCH_EVENTS) {
    s_logged = n - MEMWATCH_EVENTS;
  }
  for (; s_logged < n; s_logged++) {
    const memwatch_event_t *e = &s_ev[s_logged % MEMWATCH_EVENTS];
    ESP_LOGW(TAG, "internal RAM low: %" PRIu32 " B free after a %" PRIu32 " B allocation by %s (caps 0x%" PRIx32
                  ", up %" PRIu32 " s)",
             e->free, e->size, e->task, e->caps, e->uptime_s);
  }
}

void memwatch_start(void) {
  psram_tasks_start();
  s_on = true;
  const esp_timer_create_args_t a = {.callback = check, .name = "memwatch"};
  esp_timer_handle_t t;
  if (esp_timer_create(&a, &t) == ESP_OK) {
    esp_timer_start_periodic(t, 2000000);
  }
}

uint32_t memwatch_low(void) {
  uint32_t m = s_min;
  return m == UINT32_MAX ? (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) : m;
}

int memwatch_events(memwatch_event_t *out, int max) {
  uint32_t n = s_count;
  uint32_t first = n > MEMWATCH_EVENTS ? n - MEMWATCH_EVENTS : 0;
  int k = 0;
  for (uint32_t i = first; i < n && k < max; i++) {
    out[k++] = s_ev[i % MEMWATCH_EVENTS];
  }
  return k;
}

BaseType_t task_create_psram(TaskFunction_t fn, const char *name, uint32_t stack_bytes, void *arg,
                             UBaseType_t prio, TaskHandle_t *out) {
  BaseType_t r = xTaskCreateWithCaps(fn, name, stack_bytes, arg, prio, out, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (r != pdPASS) {
    ESP_LOGW(TAG, "%s: no PSRAM stack, using internal RAM", name);
    r = xTaskCreate(fn, name, stack_bytes, arg, prio, out);
  }
  return r;
}
