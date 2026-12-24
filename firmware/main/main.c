// Qingping Air Monitor Lite (CGDN1) custom firmware: the stock screen and status light, plus a
// config web page (settings, Wi-Fi, firmware update) and a HomeKit accessory.
#include "board.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "hist.h"
#include "hk.h"
#include "net.h"
#include "power.h"
#include "logbuf.h"
#include "mq.h"
#include "probe.h"
#include "sensors.h"
#include "settings.h"
#include "touch.h"
#include "ui.h"
#include "weather.h"
#include "memwatch.h"
#include "update.h"
#include "btproxy.h"
#include "web.h"

static const char *TAG __attribute__((unused)) = "main";

#if !CONFIG_CGDN1_PROBE
// Boot guard. The stock bootloader has no rollback, so a build that crashes at start-up on the
// real hardware would loop for good. Count restarts caused by a crash (panic, watchdog); after
// GUARD_MAX of them in a row, before the firmware has stayed up GUARD_HEALTHY_S, boot the other
// slot (stock after the first install, the previous version after an update). The count lives
// in RTC memory: it survives crash restarts but not a power cycle.
#define GUARD_MAGIC 0xC6D11B00u
#define GUARD_MAX 3
#define GUARD_HEALTHY_S 60

static RTC_NOINIT_ATTR uint32_t s_guard_magic;
static RTC_NOINIT_ATTR uint32_t s_guard_crashes;

static void guard_healthy(void *arg) {
  s_guard_crashes = 0;
  ESP_LOGI(TAG, "boot guard: up %d s, healthy", GUARD_HEALTHY_S);
}

static void boot_guard(void) {
  esp_reset_reason_t r = esp_reset_reason();
  bool crash = r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT;
  if (s_guard_magic != GUARD_MAGIC || !crash) {
    s_guard_magic = GUARD_MAGIC;
    s_guard_crashes = 0;
  }
  if (crash) {
    s_guard_crashes++;
    ESP_LOGW(TAG, "boot guard: crash restart %lu of %d", (unsigned long)s_guard_crashes, GUARD_MAX);
  }
  if (s_guard_crashes >= GUARD_MAX) {
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    esp_app_desc_t d;
    if (other && esp_ota_get_partition_description(other, &d) == ESP_OK &&
        esp_ota_set_boot_partition(other) == ESP_OK) {
      ESP_LOGE(TAG, "boot guard: %d crash restarts, going back to %s (%s %s)", GUARD_MAX, other->label,
               d.project_name, d.version);
      s_guard_crashes = 0;
      esp_restart();
    }
    ESP_LOGE(TAG, "boot guard: the other slot holds no valid app; staying");
    s_guard_crashes = 0;
  }
  static esp_timer_handle_t t;
  const esp_timer_create_args_t a = {.callback = guard_healthy, .name = "guard"};
  if (esp_timer_create(&a, &t) == ESP_OK) {
    esp_timer_start_once(t, GUARD_HEALTHY_S * 1000000LL);
  }
}

#endif  // !CONFIG_CGDN1_PROBE

#if CONFIG_CGDN1_TEST_CRASH_S > 0
static void test_crash(void *arg) {
  ESP_LOGE(TAG, "test build: crashing on purpose");
  abort();
}
#endif

static void start_test_crash(void) {
#if CONFIG_CGDN1_TEST_CRASH_S > 0
  static esp_timer_handle_t crash_t;
  const esp_timer_create_args_t ca = {.callback = test_crash, .name = "crash"};
  esp_timer_create(&ca, &crash_t);
  esp_timer_start_once(crash_t, CONFIG_CGDN1_TEST_CRASH_S * 1000000LL);
#endif
}

#if CONFIG_CGDN1_PROBE
// Trial build (probe.c): the same start-up, as marked steps, with PSRAM started late (after the
// log stream to the PC is up) and the next boot already pointed back at stock. No boot guard:
// every restart goes back to stock anyway.
void app_main(void) {
  probe_begin();
  start_test_crash();
  probe_step("board");
  board_init();
  probe_step("settings");
  settings_init();
  probe_step("sensors");
  sensors_start();  // before HomeKit, as in the release order: its update task reads them
  probe_step("net_init");
  net_init();
  probe_step("homekit");
  hk_start(ui_identify);
  probe_step("mdns");
  net_mdns_setup();
  probe_step("net_start");
  net_start();
  probe_step("log_stream");
  probe_wait_stream(60);
  probe_step("psram");
  probe_psram();
  probe_step("power");
  power_start();
  probe_step("web");
  web_start(ui_ota_progress, ui_saver_now);
  probe_step("touch");
  QueueHandle_t touch_q = xQueueCreate(8, sizeof(touch_event_t));
  touch_start(touch_q);
  probe_init_done();
  ui_run(touch_q);
}
#else
static void ui_task(void *arg) {
  ui_run((QueueHandle_t)arg);
  vTaskDelete(NULL);
}

void app_main(void) {
  logbuf_start();  // the web page's log (GET /api/log)
  memwatch_start();  // log each new internal-RAM low under 20 KB
  ESP_LOGI(TAG, "CGDN1 custom firmware starting");
  boot_guard();
  start_test_crash();
  board_init();
  settings_init();
  ui_splash();  // the panel on, with the boot logo, before the slower start-up below
  sensors_start();
  hist_start();  // hourly history on flash (needs the clock: samples start once SNTP has set it)
  net_init();
  hk_start(ui_identify);  // before the mDNS setup: HomeKit initialises mDNS
  net_mdns_setup();
  net_start();
  power_start();  // battery saving (Wi-Fi power save needs the driver from net_init)
  web_start(ui_ota_progress, ui_saver_now);  // the screen shows stock's update bar
  mq_start();
  weather_start();  // the weather page's data (only fetches while it is on)
  update_start(ui_ota_progress);  // daily release check; installs on request from the web page
  btproxy_start();  // Home Assistant Bluetooth proxy, or the Bluetooth memory back to the heap
  QueueHandle_t touch_q = xQueueCreate(8, sizeof(touch_event_t));
  touch_start(touch_q);
  // The UI runs in its own task with a PSRAM stack; returning frees this task's internal
  // 6 KB stack (CONFIG_ESP_MAIN_TASK_STACK_SIZE is only needed for the start-up above).
  if (task_create_psram(ui_task, "ui", 6144, touch_q, 1, NULL) != pdPASS) {
    ui_run(touch_q);
  }
}
#endif  // CONFIG_CGDN1_PROBE
