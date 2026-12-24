// Trial build: the full firmware, run once on a real unit with a guaranteed way back.
//
// The stock firmware's own update (MQTT type "23") installs this into the spare slot and boots
// it, exactly as it would the release firmware. Then:
//
//  1. Before anything else, otadata is pointed back at the other slot (the stock firmware that
//     installed it), as the flash reader does when it finishes. From here on ANY restart, for
//     whatever reason (crash, watchdog, power loss, the button, the end of the trial), boots
//     stock again. This record is the trial's only flash write outside our own nvs namespaces.
//  2. PSRAM is not started at boot (sdkconfig.probe), so start-up up to app_main is the same as
//     the flash reader's, which ran on the real unit. The release firmware starts PSRAM before
//     any of our code runs; if that hung, nothing could switch back. Here it is a later step.
//  3. Every log line is kept in RAM and streamed over TCP to tools/probe_log.py on the PC once
//     Wi-Fi is up, from the first line of app_main. Each start-up step is marked
//     ("step X: start" / "step X: done in N ms").
//  4. The RTC watchdog (it resets the whole chip, whatever the CPUs are doing) is fed at each
//     step and then only while the UI loop keeps running. A step or the UI stuck for 90 s
//     resets the unit, which then boots stock.
//  5. After CONFIG_CGDN1_PROBE_RUN_S the trial ends: the unit restarts into stock.
//
// Wi-Fi comes from the build (CONFIG_CGDN1_WIFI_SSID/PASSWORD), so the trial needs no setup.
#include "sdkconfig.h"

#if CONFIG_CGDN1_PROBE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_private/esp_psram_extram.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/wdt_hal.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "net.h"
#include "probe.h"
#include "sensors.h"
#include "soc/rtc.h"
#include "ui.h"

static const char *TAG = "probe";

#define RWDT_TIMEOUT_S 90
#define STATUS_EVERY_S 30
#define UI_STALL_WARN_S 10

static bool s_back;                        // next boot goes to the other slot
static const esp_partition_t *s_other;
static volatile bool s_streaming;          // log stream to the PC connected
static volatile bool s_closing;            // restart coming: end the stream cleanly
static int64_t s_begin_us;
static TaskHandle_t s_main_task;           // runs the start-up steps, then the UI loop

// ---------------------------------------------------------------------------------------------
// Log capture: every line also goes into a ring buffer that the sender task drains to the PC.
// Lines from before Wi-Fi is up wait there. If the ring fills (no PC), newer lines are dropped
// and counted, so the start-up log is what survives.

#define RB_SIZE (12 * 1024)
#define LOG_LINE_MAX 192

static char s_rb[RB_SIZE];
static size_t s_rb_head, s_rb_len;
static uint32_t s_rb_dropped;
static portMUX_TYPE s_rb_mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_prev_vprintf;

static void rb_put(const char *p, size_t n) {
  portENTER_CRITICAL(&s_rb_mux);
  if (n > RB_SIZE - s_rb_len) {
    s_rb_dropped += n;
  } else {
    size_t w = (s_rb_head + s_rb_len) % RB_SIZE;
    for (size_t i = 0; i < n; i++) {
      s_rb[w] = p[i];
      w = (w + 1) % RB_SIZE;
    }
    s_rb_len += n;
  }
  portEXIT_CRITICAL(&s_rb_mux);
}

// Copy up to max bytes without consuming them (the sender drops them once sent).
static size_t rb_peek(char *out, size_t max) {
  portENTER_CRITICAL(&s_rb_mux);
  size_t n = s_rb_len < max ? s_rb_len : max;
  for (size_t i = 0, r = s_rb_head; i < n; i++) {
    out[i] = s_rb[r];
    r = (r + 1) % RB_SIZE;
  }
  portEXIT_CRITICAL(&s_rb_mux);
  return n;
}

static void rb_consume(size_t n) {
  portENTER_CRITICAL(&s_rb_mux);
  s_rb_head = (s_rb_head + n) % RB_SIZE;
  s_rb_len -= n;
  portEXIT_CRITICAL(&s_rb_mux);
}

static uint32_t rb_take_dropped(void) {
  portENTER_CRITICAL(&s_rb_mux);
  uint32_t d = s_rb_dropped;
  s_rb_dropped = 0;
  portEXIT_CRITICAL(&s_rb_mux);
  return d;
}

// Formatting happens on the caller's stack, outside the lock (newlib's printf may allocate).
static int probe_vprintf(const char *fmt, va_list ap) {
  char line[LOG_LINE_MAX];
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(line, sizeof(line), fmt, ap2);
  va_end(ap2);
  if (n > 0) {
    size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
    if ((size_t)n >= sizeof(line)) {
      line[len - 1] = '\n';  // truncated: keep the line structure
    }
    rb_put(line, len);
  }
  return s_prev_vprintf ? s_prev_vprintf(fmt, ap) : n;
}

static int send_all(int s, const char *p, size_t n) {
  while (n) {
    int w = send(s, p, n, 0);
    if (w <= 0) {
      return -1;
    }
    p += w;
    n -= (size_t)w;
  }
  return 0;
}

// Connects to the PC once Wi-Fi is up and streams the ring; reconnects if the PC goes away.
// It logs nothing itself while connected (that would feed its own stream).
static void sender_task(void *arg) {
  static char buf[512];
  bool told = false;
  for (;;) {
    if (!net_up()) {
      vTaskDelay(pdMS_TO_TICKS(300));
      continue;
    }
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(CONFIG_CGDN1_PROBE_PORT)};
    inet_pton(AF_INET, CONFIG_CGDN1_PROBE_HOST, &a.sin_addr);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
      vTaskDelay(pdMS_TO_TICKS(2000));
      continue;
    }
    struct timeval tv = {.tv_sec = 5};
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
      if (!told) {
        ESP_LOGW(TAG, "log stream: %s:%d not answering, retrying", CONFIG_CGDN1_PROBE_HOST,
                 CONFIG_CGDN1_PROBE_PORT);
        told = true;
      }
      close(s);
      vTaskDelay(pdMS_TO_TICKS(2000));
      continue;
    }
    s_streaming = true;
    for (;;) {
      uint32_t dropped = rb_take_dropped();
      if (dropped) {
        char m[64];
        int k = snprintf(m, sizeof(m), "[probe: %lu bytes of log dropped]\n", (unsigned long)dropped);
        if (send_all(s, m, (size_t)k)) {
          break;
        }
      }
      size_t n = rb_peek(buf, sizeof(buf));
      if (!n && s_closing) {
        shutdown(s, SHUT_WR);  // the PC sees the end of the trial, not a silent drop
        break;
      }
      if (!n) {
        vTaskDelay(pdMS_TO_TICKS(100));
        continue;
      }
      if (send_all(s, buf, n)) {
        break;
      }
      rb_consume(n);
    }
    s_streaming = false;
    close(s);
    if (s_closing) {
      vTaskDelete(NULL);
    }
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

// Before a restart: give the sender up to max_ms to empty the ring and close the stream.
static void flush_log(int max_ms) {
  s_closing = true;
  for (int t = 0; t < max_ms && s_streaming; t += 50) {
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  vTaskDelay(pdMS_TO_TICKS(300));  // the last segments and the FIN out of lwIP
}

// ---------------------------------------------------------------------------------------------
// RTC watchdog: resets the whole chip (CPUs, peripherals, flash cache) when not fed in time,
// even with interrupts off or a CPU stuck on the bus. IDF turns it off during start-up; the
// trial arms it again for itself.

static wdt_hal_context_t s_rwdt;

static void rwdt_start(void) {
  wdt_hal_init(&s_rwdt, WDT_RWDT, 0, false);
  wdt_hal_write_protect_disable(&s_rwdt);
  wdt_hal_config_stage(&s_rwdt, WDT_STAGE0, RWDT_TIMEOUT_S * rtc_clk_slow_freq_get_hz(),
                       WDT_STAGE_ACTION_RESET_SYSTEM);
  wdt_hal_enable(&s_rwdt);
  wdt_hal_write_protect_enable(&s_rwdt);
}

static void rwdt_feed(void) {
  wdt_hal_write_protect_disable(&s_rwdt);
  wdt_hal_feed(&s_rwdt);
  wdt_hal_write_protect_enable(&s_rwdt);
}

// ---------------------------------------------------------------------------------------------

static int64_t up_ms(void) {
  return (esp_timer_get_time() - s_begin_us) / 1000;
}

static bool point_to_other_slot(void) {
  const esp_partition_t *run = esp_ota_get_running_partition();
  const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
  esp_app_desc_t d;
  if (!other || esp_ota_get_partition_description(other, &d) != ESP_OK) {
    ESP_LOGE(TAG, "the other slot holds no valid app: NO WAY BACK, the trial will not restart");
    return false;
  }
  esp_err_t e = esp_ota_set_boot_partition(other);
  if (e != ESP_OK) {
    ESP_LOGE(TAG, "pointing the next boot at %s failed (%s): NO WAY BACK", other->label,
             esp_err_to_name(e));
    return false;
  }
  ESP_LOGI(TAG, "running from %s; next boot, whatever happens: %s (%s %s)", run ? run->label : "?",
           other->label, d.project_name, d.version);
  s_other = other;
  return true;
}

#if CONFIG_CGDN1_TEST_HANG_S > 0
// Test only: freeze the main task (the UI loop) without crashing, as a stuck driver would. The
// RTC watchdog must then reset the unit, which boots the other slot.
static void test_hang(void *arg) {
  ESP_LOGE(TAG, "test build: freezing the UI task on purpose");
  vTaskSuspend(s_main_task);
}
#endif

void probe_begin(void) {
  s_begin_us = esp_timer_get_time();
  s_main_task = xTaskGetCurrentTaskHandle();
#if CONFIG_CGDN1_TEST_HANG_S > 0
  static esp_timer_handle_t hang_t;
  const esp_timer_create_args_t ha = {.callback = test_hang, .name = "hang"};
  esp_timer_create(&ha, &hang_t);
  esp_timer_start_once(hang_t, CONFIG_CGDN1_TEST_HANG_S * 1000000LL);
#endif
  s_prev_vprintf = esp_log_set_vprintf(probe_vprintf);
  const esp_app_desc_t *app = esp_app_get_description();
  uint8_t mac[6] = {0};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  ESP_LOGI(TAG, "trial build %s, MAC %02x:%02x:%02x:%02x:%02x:%02x, reset reason %d, %d s after boot",
           app->version, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], (int)esp_reset_reason(),
           (int)(s_begin_us / 1000000));
  s_back = point_to_other_slot();
  rwdt_start();
  ESP_LOGI(TAG, "hardware watchdog armed (%d s); log stream to %s:%d once Wi-Fi is up; trial %d s",
           RWDT_TIMEOUT_S, CONFIG_CGDN1_PROBE_HOST, CONFIG_CGDN1_PROBE_PORT, CONFIG_CGDN1_PROBE_RUN_S);
  xTaskCreate(sender_task, "probe_tx", 3072, NULL, 3, NULL);
}

static const char *s_step;
static int64_t s_step_ms;

void probe_step(const char *name) {
  int64_t now = up_ms();
  if (s_step) {
    ESP_LOGI(TAG, "step %s: done in %lld ms (internal heap free %u)", s_step, now - s_step_ms,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  }
  s_step = name;
  s_step_ms = now;
  if (name) {
    ESP_LOGI(TAG, "step %s: start", name);
  }
  rwdt_feed();
}

void probe_wait_stream(int timeout_s) {
  for (int i = 0; i < timeout_s * 10 && !s_streaming; i++) {
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  if (s_streaming) {
    ESP_LOGI(TAG, "log stream up (unit ip %s)", net_ip());
  } else {
    ESP_LOGW(TAG, "no log stream after %d s (Wi-Fi %s); going on, the log waits in RAM", timeout_s,
             net_up() ? "up" : "down");
  }
}

void probe_psram(void) {
  esp_err_t e = esp_psram_init();
  if (e != ESP_OK) {
    ESP_LOGE(TAG, "psram: init failed: %s; running without it", esp_err_to_name(e));
    return;
  }
  ESP_LOGI(TAG, "psram: %u bytes mapped; memory test", (unsigned)esp_psram_get_size());
  int64_t t0 = up_ms();
  if (!esp_psram_extram_test()) {
    ESP_LOGE(TAG, "psram: MEMORY TEST FAILED; not using it");
    return;
  }
  ESP_LOGI(TAG, "psram: memory test passed in %lld ms", up_ms() - t0);
  e = esp_psram_extram_add_to_heap_allocator();
  if (e != ESP_OK) {
    ESP_LOGE(TAG, "psram: adding to the heap failed: %s", esp_err_to_name(e));
    return;
  }
  heap_caps_malloc_extmem_enable(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL);
  esp_psram_extram_reserve_dma_pool(CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL);
  ESP_LOGI(TAG, "psram: in the heap, %u bytes free",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static void report_status(void) {
  sensors_t s;
  sensors_get(&s);
  net_status_t n;
  net_status(&n);
  ESP_LOGI(TAG,
           "status: up %lld s, ui loops %lu | heap internal %u (min %u), psram %u | wifi %s %s rssi %d"
           " | co2 %s%u, %.1f C %.0f %%, pm2.5 %s%u | battery %d mV, usb %d",
           up_ms() / 1000, (unsigned long)ui_loop_count(),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), n.sta_up ? "up" : "down", n.ip,
           n.rssi, s.co2_ok ? "" : "(none) ", s.co2, s.temp, s.rh, s.pm_ok ? "" : "(none) ", s.pm25,
           s.battery_mv, s.usb);
  UBaseType_t cnt = uxTaskGetNumberOfTasks();
  TaskStatus_t *ts = malloc(sizeof(TaskStatus_t) * (cnt + 4));
  if (ts) {
    cnt = uxTaskGetSystemState(ts, cnt + 4, NULL);
    const TaskStatus_t *low = NULL;
    for (UBaseType_t i = 0; i < cnt; i++) {
      if (!low || ts[i].usStackHighWaterMark < low->usStackHighWaterMark) {
        low = &ts[i];
      }
    }
    if (low) {
      ESP_LOGI(TAG, "status: %u tasks, lowest stack headroom %s %u B", (unsigned)cnt, low->pcTaskName,
               (unsigned)low->usStackHighWaterMark);
    }
    free(ts);
  }
}

static void supervisor_task(void *arg) {
  uint32_t last_loops = ui_loop_count();
  int64_t last_progress = up_ms(), next_status = up_ms(), started = up_ms();
  bool ui_seen = false, stall_told = false, ended = false;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    int64_t now = up_ms();
    uint32_t loops = ui_loop_count();
    if (loops != last_loops) {
      if (!ui_seen) {
        ESP_LOGI(TAG, "step ui: running (screen up %lld ms after the step started)", now - started);
        ui_seen = true;
      }
      last_loops = loops;
      last_progress = now;
      stall_told = false;
      rwdt_feed();
    } else if (now - last_progress > UI_STALL_WARN_S * 1000 && !stall_told) {
      ESP_LOGE(TAG, "ui loop stuck for %d s; the watchdog resets the unit at %d s", UI_STALL_WARN_S,
               RWDT_TIMEOUT_S);
      stall_told = true;
    }
    if (now >= next_status) {
      report_status();
      next_status = now + STATUS_EVERY_S * 1000;
    }
    if (!ended && now >= (int64_t)CONFIG_CGDN1_PROBE_RUN_S * 1000) {
      if (s_back) {
        report_status();
        ESP_LOGI(TAG, "trial over after %d s: restarting into %s", CONFIG_CGDN1_PROBE_RUN_S,
                 s_other->label);
        flush_log(5000);
        esp_restart();
      }
      // Keep running (and feeding the watchdog): restarting would only boot the trial again.
      ESP_LOGW(TAG, "trial over, but there is no way back to the other slot: staying");
      ended = true;
    }
  }
}

void probe_init_done(void) {
  probe_step(NULL);
  ESP_LOGI(TAG, "all start-up steps done after %lld ms; step ui: start", up_ms());
  xTaskCreate(supervisor_task, "probe_sup", 3584, NULL, 4, NULL);
}

#endif  // CONFIG_CGDN1_PROBE
