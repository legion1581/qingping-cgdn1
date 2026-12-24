#pragma once
// Internal-RAM watch and PSRAM task stacks.
//
// Internal RAM (the ESP32's own 520 KB) is what the Bluetooth controller, Wi-Fi and
// flash-writing code must use; PSRAM takes everything else. memwatch records each new
// internal-RAM low point below MEMWATCH_THRESHOLD: which task's allocation took it there,
// how big it was and when. The device log gets one line per new low.

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define MEMWATCH_THRESHOLD 20480
#define MEMWATCH_STEP 256  // a new low must be this much lower to be recorded
#define MEMWATCH_EVENTS 8

typedef struct {
  uint32_t uptime_s;  // when
  uint32_t free;      // internal RAM left after the allocation
  uint32_t size;      // the allocation that set the low
  uint32_t caps;      // its MALLOC_CAP_* flags
  char task[16];      // the allocating task
} memwatch_event_t;

// Starts recording (the hook is passive before this) and the 2 s log check.
void memwatch_start(void);
// The lowest internal free seen by any allocation since memwatch_start(). Unlike
// heap_caps_get_minimum_free_size(), which adds each region's own low (reached at
// different times), this is a level the device really reached.
uint32_t memwatch_low(void);
// Copies up to max recorded lows, oldest first; returns how many.
int memwatch_events(memwatch_event_t *out, int max);

// True when the calling task's stack is in PSRAM.
bool on_psram_stack(void);
// Flash queue + link-time wraps that make PSRAM stacks safe (psram_tasks.c).
void psram_tasks_start(void);
// Calls handed from PSRAM stacks to the flash and radio workers since boot.
void psram_forwarded(uint32_t *flash, uint32_t *radio);
// A raw flash read that is safe on any stack (esp_flash_read is not).
esp_err_t flash_read_safe(uint32_t addr, void *dst, size_t len);

// Creates a task whose stack lives in PSRAM, falling back to internal RAM.
// NVS / esp_partition calls and esp_restart are made safe by psram_tasks.c; the task
// must still never call into the Wi-Fi or Bluetooth drivers, OTA or spi_flash directly.
BaseType_t task_create_psram(TaskFunction_t fn, const char *name, uint32_t stack_bytes, void *arg,
                             UBaseType_t prio, TaskHandle_t *out);
