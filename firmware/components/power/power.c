#include "power.h"

#include "board.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "sensors.h"
#include "settings.h"

static const char *TAG = "power";

typedef enum { MODE_USB, MODE_BATTERY, MODE_SAVER, MODE_SAVER_CPU } mode_t_;

static volatile int s_mode = -1;

static const char *const NAMES[] = {"usb", "battery", "battery saver", "battery saver + CPU"};

const char *power_mode_name(void) {
  return s_mode < 0 ? "starting" : NAMES[s_mode];
}

static void apply(int m) {
  bool saving = m >= MODE_SAVER;
  bool cpu = m == MODE_SAVER_CPU;
  esp_pm_config_t pm = {
      .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
      .min_freq_mhz = cpu ? 80 : CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
      .light_sleep_enable = cpu,
  };
  esp_err_t e = esp_pm_configure(&pm);
  if (e != ESP_OK) {
    ESP_LOGW(TAG, "esp_pm_configure: %s", esp_err_to_name(e));
  }
  esp_wifi_set_ps(saving ? WIFI_PS_MAX_MODEM : WIFI_PS_MIN_MODEM);
  sensors_set_low_power(saving);
  ESP_LOGI(TAG, "mode: %s (CPU %d-%d MHz%s)", NAMES[m], pm.min_freq_mhz, pm.max_freq_mhz,
           pm.light_sleep_enable ? ", light sleep" : "");
}

static void tick(void *arg) {
  const settings_t *c = settings();
  int m = MODE_USB;
  if (!board_usb_present()) {
    m = !c->battery_saver ? MODE_BATTERY : c->cpu_saver ? MODE_SAVER_CPU : MODE_SAVER;
  }
  if (m != s_mode) {
    s_mode = m;
    apply(m);
  }
}

void power_start(void) {
  tick(NULL);
  static esp_timer_handle_t t;
  const esp_timer_create_args_t a = {.callback = tick, .name = "power"};
  ESP_ERROR_CHECK(esp_timer_create(&a, &t));
  ESP_ERROR_CHECK(esp_timer_start_periodic(t, 1000000));
}
