// Task stacks in PSRAM, made safe.
//
// A task whose stack is in PSRAM must not run two kinds of code:
//   - Flash operations. While flash is written, erased or mapped the cache is off, so PSRAM
//     is unreachable, and IDF aborts if such an operation starts on a PSRAM stack.
//   - The closed Wi-Fi and Bluetooth controller libraries. They are not built with the
//     ESP32 PSRAM cache-bug workaround, so they must not touch a PSRAM stack (IDF's
//     FREERTOS_TASK_CREATE_ALLOW_EXT_MEM help).
// Both are forwarded instead of avoided. Every entry point that matters is wrapped at link
// time (--wrap, see CMakeLists.txt). Called from an internal stack, the wrapper calls the
// real function directly. Called from a PSRAM stack, it hands the call to a worker task
// with an internal stack and waits for the result:
//   "flashq": esp_partition_* (NVS, the HomeKit keystore, the history ring), raw reads,
//             esp_partition_mmap and esp_ota_* (firmware updates from the web page).
//   "radioq": the esp_wifi_* calls made outside the Wi-Fi task, and the two VHCI calls the
//             NimBLE host uses to talk to the Bluetooth controller.
// Two workers, so that a long flash erase (an update erases ~1.6 MB) never holds up Wi-Fi.
// A worker runs the real function on its own stack; a call made from a worker (for
// example NVS writes inside esp_wifi_set_config) runs inline there.
//   - esp_restart from a PSRAM stack hands over to a one-off internal-stack task (its
//     shutdown handlers write NVS and stop Wi-Fi; going through flashq could deadlock).
// Library tasks are moved without patching the libraries:
//   - xTaskCreatePinnedToCore is wrapped: HomeKit's "hap-loop" and esp-mqtt's "mqtt_task"
//     get PSRAM stacks.
//   - httpd_start is wrapped: both HTTP servers (the web page and HomeKit) get PSRAM stacks.
#include <string.h>
#include "esp_cpu.h"
#include "esp_flash.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_wps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "memwatch.h"
#include "sdkconfig.h"
#ifdef CONFIG_BT_ENABLED
#include "esp_bt.h"
#endif

static const char *TAG = "psram";

bool on_psram_stack(void) {
  return esp_ptr_external_ram((const void *)esp_cpu_get_sp());
}

// ------------------------------------------------------------------ workers

typedef struct call {
  void (*fn)(struct call *);
  uintptr_t a[6];
  uintptr_t r;
  TaskHandle_t caller;
} call_t;

static QueueHandle_t s_flashq, s_radioq;
static volatile uint32_t s_fwd_flash, s_fwd_radio;  // calls forwarded, for /api/tasks

static void worker(void *arg) {
  QueueHandle_t q = (QueueHandle_t)arg;
  call_t *c;
  for (;;) {
    if (xQueueReceive(q, &c, portMAX_DELAY) == pdTRUE) {
      c->fn(c);
      xTaskNotifyGive(c->caller);
    }
  }
}

// Runs the call here on an internal stack, or in the worker for a PSRAM stack. The call
// lives on the caller's (PSRAM) stack: only the worker reads it, with the cache on.
static uintptr_t go(QueueHandle_t q, call_t *c) {
  if (!q || !on_psram_stack() || xPortInIsrContext() ||
      xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
    c->fn(c);
    return c->r;
  }
  if (q == s_flashq) s_fwd_flash++;
  else s_fwd_radio++;
  c->caller = xTaskGetCurrentTaskHandle();
  xQueueSend(q, &c, portMAX_DELAY);
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  return c->r;
}

void psram_forwarded(uint32_t *flash, uint32_t *radio) {
  *flash = s_fwd_flash;
  *radio = s_fwd_radio;
}

// FWDn(queue, return type, name, argument types...): wraps name() with n arguments.
#define A(i, T) ((T)c->a[i])
#define FWD0(Q, RT, N)                                                    \
  RT __real_##N(void);                                                    \
  static void t_##N(call_t *c) { c->r = (uintptr_t)__real_##N(); }       \
  RT __wrap_##N(void) {                                                   \
    call_t c = {.fn = t_##N};                                             \
    return (RT)go(Q, &c);                                                 \
  }
#define FWD1(Q, RT, N, T0)                                                \
  RT __real_##N(T0);                                                      \
  static void t_##N(call_t *c) { c->r = (uintptr_t)__real_##N(A(0, T0)); } \
  RT __wrap_##N(T0 a0) {                                                  \
    call_t c = {.fn = t_##N, .a = {(uintptr_t)a0}};                       \
    return (RT)go(Q, &c);                                                 \
  }
#define FWD2(Q, RT, N, T0, T1)                                                       \
  RT __real_##N(T0, T1);                                                             \
  static void t_##N(call_t *c) { c->r = (uintptr_t)__real_##N(A(0, T0), A(1, T1)); } \
  RT __wrap_##N(T0 a0, T1 a1) {                                                      \
    call_t c = {.fn = t_##N, .a = {(uintptr_t)a0, (uintptr_t)a1}};                   \
    return (RT)go(Q, &c);                                                            \
  }
#define FWD3(Q, RT, N, T0, T1, T2)                                                             \
  RT __real_##N(T0, T1, T2);                                                                   \
  static void t_##N(call_t *c) { c->r = (uintptr_t)__real_##N(A(0, T0), A(1, T1), A(2, T2)); } \
  RT __wrap_##N(T0 a0, T1 a1, T2 a2) {                                                         \
    call_t c = {.fn = t_##N, .a = {(uintptr_t)a0, (uintptr_t)a1, (uintptr_t)a2}};              \
    return (RT)go(Q, &c);                                                                      \
  }
#define FWD4(Q, RT, N, T0, T1, T2, T3)                                                              \
  RT __real_##N(T0, T1, T2, T3);                                                                    \
  static void t_##N(call_t *c) {                                                                    \
    c->r = (uintptr_t)__real_##N(A(0, T0), A(1, T1), A(2, T2), A(3, T3));                           \
  }                                                                                                 \
  RT __wrap_##N(T0 a0, T1 a1, T2 a2, T3 a3) {                                                       \
    call_t c = {.fn = t_##N, .a = {(uintptr_t)a0, (uintptr_t)a1, (uintptr_t)a2, (uintptr_t)a3}};    \
    return (RT)go(Q, &c);                                                                           \
  }
#define FWD6(Q, RT, N, T0, T1, T2, T3, T4, T5)                                                     \
  RT __real_##N(T0, T1, T2, T3, T4, T5);                                                           \
  static void t_##N(call_t *c) {                                                                   \
    c->r = (uintptr_t)__real_##N(A(0, T0), A(1, T1), A(2, T2), A(3, T3), A(4, T4), A(5, T5));      \
  }                                                                                                \
  RT __wrap_##N(T0 a0, T1 a1, T2 a2, T3 a3, T4 a4, T5 a5) {                                        \
    call_t c = {.fn = t_##N,                                                                       \
                .a = {(uintptr_t)a0, (uintptr_t)a1, (uintptr_t)a2, (uintptr_t)a3, (uintptr_t)a4,   \
                      (uintptr_t)a5}};                                                             \
    return (RT)go(Q, &c);                                                                          \
  }

// ------------------------------------------------------------------ flash

typedef const esp_partition_t *part_t;
FWD4(s_flashq, esp_err_t, esp_partition_read, part_t, size_t, void *, size_t)
FWD4(s_flashq, esp_err_t, esp_partition_read_raw, part_t, size_t, void *, size_t)
FWD4(s_flashq, esp_err_t, esp_partition_write, part_t, size_t, const void *, size_t)
FWD4(s_flashq, esp_err_t, esp_partition_write_raw, part_t, size_t, const void *, size_t)
FWD3(s_flashq, esp_err_t, esp_partition_erase_range, part_t, size_t, size_t)
FWD6(s_flashq, esp_err_t, esp_partition_mmap, part_t, size_t, size_t, esp_partition_mmap_memory_t, const void **,
     esp_partition_mmap_handle_t *)
// esp_flash_read is not wrapped (esp_partition and the panic handler sit on top of it);
// direct raw reads use flash_read_safe() instead.
FWD4(s_flashq, esp_err_t, esp_flash_read_fwd, esp_flash_t *, void *, uint32_t, uint32_t)
esp_err_t __real_esp_flash_read_fwd(esp_flash_t *chip, void *dst, uint32_t addr, uint32_t len) {
  return esp_flash_read(chip, dst, addr, len);
}
esp_err_t flash_read_safe(uint32_t addr, void *dst, size_t len) {
  return __wrap_esp_flash_read_fwd(NULL, dst, addr, len);
}
FWD3(s_flashq, esp_err_t, esp_ota_begin, part_t, size_t, esp_ota_handle_t *)
FWD3(s_flashq, esp_err_t, esp_ota_write, esp_ota_handle_t, const void *, size_t)
FWD1(s_flashq, esp_err_t, esp_ota_end, esp_ota_handle_t)
FWD1(s_flashq, esp_err_t, esp_ota_abort, esp_ota_handle_t)
FWD1(s_flashq, esp_err_t, esp_ota_set_boot_partition, part_t)
FWD2(s_flashq, esp_err_t, esp_ota_get_partition_description, part_t, esp_app_desc_t *)

// ------------------------------------------------------------------ Wi-Fi

FWD1(s_radioq, esp_err_t, esp_wifi_init, const wifi_init_config_t *)
FWD0(s_radioq, esp_err_t, esp_wifi_start)
FWD0(s_radioq, esp_err_t, esp_wifi_stop)
FWD0(s_radioq, esp_err_t, esp_wifi_restore)
FWD0(s_radioq, esp_err_t, esp_wifi_connect)
FWD0(s_radioq, esp_err_t, esp_wifi_disconnect)
FWD0(s_radioq, esp_err_t, esp_wifi_clear_ap_list)
FWD1(s_radioq, esp_err_t, esp_wifi_set_mode, wifi_mode_t)
FWD1(s_radioq, esp_err_t, esp_wifi_get_mode, wifi_mode_t *)
FWD2(s_radioq, esp_err_t, esp_wifi_set_config, wifi_interface_t, wifi_config_t *)
FWD2(s_radioq, esp_err_t, esp_wifi_get_config, wifi_interface_t, wifi_config_t *)
FWD2(s_radioq, esp_err_t, esp_wifi_get_mac, wifi_interface_t, uint8_t *)
FWD1(s_radioq, esp_err_t, esp_wifi_set_storage, wifi_storage_t)
FWD1(s_radioq, esp_err_t, esp_wifi_set_ps, wifi_ps_type_t)
FWD2(s_radioq, esp_err_t, esp_wifi_scan_start, const wifi_scan_config_t *, bool)
FWD0(s_radioq, esp_err_t, esp_wifi_scan_stop)
FWD1(s_radioq, esp_err_t, esp_wifi_scan_get_ap_num, uint16_t *)
FWD2(s_radioq, esp_err_t, esp_wifi_scan_get_ap_records, uint16_t *, wifi_ap_record_t *)
FWD1(s_radioq, esp_err_t, esp_wifi_sta_get_ap_info, wifi_ap_record_t *)
FWD1(s_radioq, esp_err_t, esp_wifi_wps_enable, const esp_wps_config_t *)
FWD1(s_radioq, esp_err_t, esp_wifi_wps_start, int)
FWD0(s_radioq, esp_err_t, esp_wifi_wps_disable)

// ------------------------------------------------------------------ Bluetooth (VHCI)
// (The emulator build replaces the controller with pvhci_sim.c, which wraps these itself.)
#if defined(CONFIG_BT_ENABLED) && !defined(CONFIG_CGDN1_BT_PVHCI)

bool __real_esp_vhci_host_check_send_available(void);
static void t_vhci_avail(call_t *c) { c->r = __real_esp_vhci_host_check_send_available(); }
bool __wrap_esp_vhci_host_check_send_available(void) {
  call_t c = {.fn = t_vhci_avail};
  return go(s_radioq, &c) != 0;
}
void __real_esp_vhci_host_send_packet(uint8_t *data, uint16_t len);
static void t_vhci_send(call_t *c) { __real_esp_vhci_host_send_packet((uint8_t *)c->a[0], (uint16_t)c->a[1]); }
void __wrap_esp_vhci_host_send_packet(uint8_t *data, uint16_t len) {
  call_t c = {.fn = t_vhci_send, .a = {(uintptr_t)data, len}};
  go(s_radioq, &c);
}
#endif

// ------------------------------------------------------------------ restart

void __real_esp_restart(void);

static void restart_task(void *arg) {
  (void)arg;
  __real_esp_restart();
}

void __wrap_esp_restart(void) {
  if (on_psram_stack()) {
    xTaskCreate(restart_task, "restart", 4096, NULL, configMAX_PRIORITIES - 3, NULL);
    for (;;) {
      vTaskDelay(portMAX_DELAY);
    }
  }
  __real_esp_restart();
}

// ------------------------------------------------------------------ library tasks

BaseType_t __real_xTaskCreatePinnedToCore(TaskFunction_t fn, const char *const name, const uint32_t stack,
                                          void *const arg, UBaseType_t prio, TaskHandle_t *const out,
                                          const BaseType_t core);

static bool psram_name(const char *name) {
  return name && (!strcmp(name, "hap-loop") || !strcmp(name, "mqtt_task"));
}

BaseType_t __wrap_xTaskCreatePinnedToCore(TaskFunction_t fn, const char *const name, const uint32_t stack,
                                          void *const arg, UBaseType_t prio, TaskHandle_t *const out,
                                          const BaseType_t core) {
  if (psram_name(name) &&
      xTaskCreatePinnedToCoreWithCaps(fn, name, stack, arg, prio, out, core, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) ==
          pdPASS) {
    return pdPASS;
  }
  return __real_xTaskCreatePinnedToCore(fn, name, stack, arg, prio, out, core);
}

esp_err_t __real_httpd_start(httpd_handle_t *handle, const httpd_config_t *config);

// Both servers: the web page's (its Wi-Fi scan, settings and firmware update go through the
// workers above) and HomeKit's.
esp_err_t __wrap_httpd_start(httpd_handle_t *handle, const httpd_config_t *config) {
  if (config) {
    httpd_config_t c = *config;
    c.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    esp_err_t e = __real_httpd_start(handle, &c);
    if (e == ESP_OK) {
      return e;
    }
    ESP_LOGW(TAG, "http server on port %u: no PSRAM stack (%s)", config->server_port, esp_err_to_name(e));
  }
  return __real_httpd_start(handle, config);
}

// ------------------------------------------------------------------ start

void psram_tasks_start(void) {
  s_flashq = xQueueCreate(8, sizeof(call_t *));
  s_radioq = xQueueCreate(8, sizeof(call_t *));
  xTaskCreate(worker, "flashq", 4096, s_flashq, 10, NULL);
  xTaskCreate(worker, "radioq", 3072, s_radioq, 10, NULL);  // soak: ~700 B used
}
