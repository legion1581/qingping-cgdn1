#include "hk.h"
#include "memwatch.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hap.h"
#include "hap_apple_chars.h"
#include "hap_apple_servs.h"
#include "levels.h"
#include "mbedtls/sha512.h"
#include "mu_srp.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sensors.h"
#include "settings.h"

static const char *TAG = "hk";

#define LOW_BATTERY_PCT 15

static hk_status_t s_st;
static void (*s_identify)(void);
static hap_char_t *c_temp, *c_rh, *c_co2_det, *c_co2, *c_co2_peak, *c_aq, *c_pm25, *c_pm10;
static hap_char_t *c_batt, *c_charging, *c_low;
static char s_name[32], s_serial[24], s_fw[16];

// --------------------------------------------------------------------- setup info

// True if factory_nvs carries the unit's HomeKit setup info (stock's hap_setup namespace).
// A blank partition is left alone (initialising NVS there would write page headers).
static bool factory_setup_present(void) {
  const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "factory_nvs");
  if (!p) {
    return false;
  }
  uint32_t head;
  if (esp_partition_read(p, 0, &head, sizeof(head)) != ESP_OK || head == 0xFFFFFFFF) {
    return false;
  }
  if (nvs_flash_init_partition("factory_nvs") != ESP_OK) {
    return false;
  }
  nvs_handle_t h;
  if (nvs_open_from_partition("factory_nvs", "hap_setup", NVS_READONLY, &h) != ESP_OK) {
    return false;
  }
  size_t n = 0;
  bool ok = nvs_get_blob(h, "setup_salt", NULL, &n) == ESP_OK && n > 0 &&
            nvs_get_blob(h, "setup_verifier", NULL, &n) == ESP_OK && n > 0;
  size_t idn = sizeof(s_st.setup_id);
  if (nvs_get_blob(h, "setup_id", s_st.setup_id, &idn) != ESP_OK) {
    s_st.setup_id[0] = 0;
  }
  s_st.setup_id[sizeof(s_st.setup_id) - 1] = 0;
  nvs_close(h);
  return ok;
}

static void set_payload(void) {
  s_st.payload[0] = 0;
  char *p = esp_hap_get_setup_payload(s_st.code, s_st.setup_id, false, HAP_CID_SENSOR);
  if (p) {
    strlcpy(s_st.payload, p, sizeof(s_st.payload));
    free(p);
  }
}

// HAP pair-setup SRP-6a (3072-bit group, SHA-512, user "Pair-Setup"), as esp-homekit-sdk's
// mu_srp: x = H(salt | H("Pair-Setup:" code)), verifier v = g^x mod N.
// 1 = `code` gives the stored verifier, 0 = it does not, -1 = cannot tell.
static int factory_code_matches(const char *code) {
  nvs_handle_t h;
  if (nvs_open_from_partition("factory_nvs", "hap_setup", NVS_READONLY, &h) != ESP_OK) {
    return -1;
  }
  uint8_t salt[64], ver[512];
  size_t ns = sizeof(salt), nv = sizeof(ver);
  esp_err_t e1 = nvs_get_blob(h, "setup_salt", salt, &ns), e2 = nvs_get_blob(h, "setup_verifier", ver, &nv);
  nvs_close(h);
  if (e1 != ESP_OK || e2 != ESP_OK) {
    return -1;
  }
  uint8_t d[64], buf[sizeof(salt) + 64];
  char up[32];
  snprintf(up, sizeof(up), "Pair-Setup:%s", code);
  mbedtls_sha512((const uint8_t *)up, strlen(up), d, 0);
  memcpy(buf, salt, ns);
  memcpy(buf + ns, d, sizeof(d));
  mbedtls_sha512(buf, ns + sizeof(d), d, 0);

  int r = -1;
  mu_srp_handle_t hd = {0};
  if (mu_srp_init(&hd, MU_NG_3072) < 0) {
    return -1;
  }
  mu_bn_t *x = mu_bn_new_from_bin((char *)d, sizeof(d)), *v = mu_bn_new(),
          *stored = mu_bn_new_from_bin((char *)ver, (int)nv);
  if (x && v && stored) {
    mu_bn_a_exp_b_mod_c(v, hd.g, x, hd.n, hd.ctx);
    int la = 0, lb = 0;  // compare as numbers (to_bin drops leading zero bytes on both)
    char *a = mu_bn_to_bin(v, &la), *b = mu_bn_to_bin(stored, &lb);
    if (a && b) {
      r = la == lb && memcmp(a, b, la) == 0;
    }
    free(a);
    free(b);
  }
  if (x) mu_bn_free(x);
  if (v) mu_bn_free(v);
  if (stored) mu_bn_free(stored);
  mu_srp_free(&hd);
  return r;
}

// Stock keeps the label code in plain text next to the setup info: nvs namespace "cleargrass",
// setup_code = "12345678" (and setup_payload, its X-HM:// URI with the WAC flag). Checked against
// the factory verifier, then kept as hk_label.
static int set_label_code(const char *in);

static void stock_code(void) {
  nvs_handle_t h;
  char code[16] = {0};
  size_t len = sizeof(code);
  if (nvs_open("cleargrass", NVS_READONLY, &h) != ESP_OK) {
    return;
  }
  esp_err_t e = nvs_get_str(h, "setup_code", code, &len);
  nvs_close(h);
  if (e != ESP_OK) {
    return;
  }
  int r = set_label_code(code);
  ESP_LOGI(TAG, "stock's stored setup code: %s", r == 1 ? "matches the factory setup info, using it" : "does not match");
}

static int set_label_code(const char *in) {
  if (!s_st.factory_setup) {
    return -1;
  }
  char d[9];
  int n = 0;
  for (const char *p = in; *p; p++) {
    if (*p >= '0' && *p <= '9') {
      if (n == 8) return 0;
      d[n++] = *p;
    } else if (*p != '-' && *p != ' ') {
      return 0;
    }
  }
  if (n != 8) {
    return 0;
  }
  char code[12];
  snprintf(code, sizeof(code), "%.3s-%.2s-%.3s", d, d + 3, d + 5);
  int64_t t0 = esp_timer_get_time();
  int r = factory_code_matches(code);
  ESP_LOGI(TAG, "label code check: %s (%lld ms)", r == 1 ? "matches" : r == 0 ? "no match" : "not possible",
           (long long)((esp_timer_get_time() - t0) / 1000));
  if (r == 1) {
    settings_set_str("hk_label", code);
    strlcpy(s_st.code, code, sizeof(s_st.code));
    set_payload();
  }
  return r;
}

static bool code_allowed(const char *d) {
  // HAP spec: no trivial codes (all same digit, 12345678, 87654321).
  bool same = true;
  for (int i = 1; i < 8; i++) {
    same &= d[i] == d[0];
  }
  return !same && strcmp(d, "12345678") && strcmp(d, "87654321");
}

static void generated_setup(void) {
  char code[12] = {0}, sid[5] = {0};
  if (settings_get_str("hk_code", code, sizeof(code)) != ESP_OK ||
      settings_get_str("hk_sid", sid, sizeof(sid)) != ESP_OK || strlen(code) != 10 || strlen(sid) != 4) {
    char d[9];
    do {
      for (int i = 0; i < 8; i++) {
        d[i] = (char)('0' + esp_random() % 10);
      }
      d[8] = 0;
    } while (!code_allowed(d));
    snprintf(code, sizeof(code), "%.3s-%.2s-%.3s", d, d + 3, d + 5);
    static const char al[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    for (int i = 0; i < 4; i++) {
      sid[i] = al[esp_random() % 36];
    }
    sid[4] = 0;
    settings_set_str("hk_code", code);
    settings_set_str("hk_sid", sid);
    ESP_LOGI(TAG, "generated setup code %s, setup id %s", code, sid);
  }
  strlcpy(s_st.code, code, sizeof(s_st.code));
  strlcpy(s_st.setup_id, sid, sizeof(s_st.setup_id));
  hap_set_setup_code(s_st.code);
  hap_set_setup_id(s_st.setup_id);
  set_payload();
}

// --------------------------------------------------------------------- updates

static void set_f(hap_char_t *c, float v) {
  hap_val_t val = {.f = v};
  hap_char_update_val(c, &val);
}

static void set_u(hap_char_t *c, uint32_t v) {
  hap_val_t val = {.u = v};
  hap_char_update_val(c, &val);
}

// Pushes changed readings to HomeKit (it notifies subscribed controllers).
static void update_task(void *arg) {
  float peak = 0;
  bool detected = false;
  float last[8];
  for (int i = 0; i < 8; i++) {
    last[i] = NAN;
  }
#define CHANGED(i, v) (isnan(last[i]) || fabsf(last[i] - (v)) > 1e-3f ? (last[i] = (v), true) : false)
  for (;;) {
    sensors_t d;
    sensors_get(&d);
    if (d.th_ok) {
      float t = roundf(d.temp * 10) / 10, h = roundf(d.rh);
      if (CHANGED(0, t)) set_f(c_temp, t);
      if (CHANGED(1, h)) set_f(c_rh, h);
    }
    if (d.co2_ok) {
      float co2 = d.co2;
      if (co2 > peak) peak = co2;
      detected = d.co2_alert;  // settings co2_alert_ppm (sensors)
      if (CHANGED(2, co2)) set_f(c_co2, co2);
      if (CHANGED(3, peak)) set_f(c_co2_peak, peak);
      if (CHANGED(4, detected)) set_u(c_co2_det, detected);
    }
    if (d.pm_ok) {
      if (CHANGED(5, (float)d.pm25)) {
        set_f(c_pm25, d.pm25);
        set_u(c_aq, level_hap_air_quality(d.pm25));
      }
      if (CHANGED(6, (float)d.pm10)) set_f(c_pm10, d.pm10);
    }
    if (d.battery_mv) {
      set_u(c_batt, d.battery_pct);
      set_u(c_charging, d.charging ? 1 : 0);
      set_u(c_low, !d.usb && d.battery_pct < LOW_BATTERY_PCT);
    }
    s_st.paired = hap_get_paired_controller_count();
    vTaskDelay(pdMS_TO_TICKS(5000));
  }
}

static int identify(hap_acc_t *acc) {
  ESP_LOGI(TAG, "identify");
  if (s_identify) {
    s_identify();
  }
  return HAP_SUCCESS;
}

static void on_hap_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
  switch (id) {
    case HAP_EVENT_CTRL_PAIRED: ESP_LOGI(TAG, "controller paired"); break;
    case HAP_EVENT_CTRL_UNPAIRED: ESP_LOGI(TAG, "controller removed"); break;
    case HAP_EVENT_CTRL_CONNECTED: ESP_LOGI(TAG, "controller connected"); break;
    case HAP_EVENT_PAIRING_STARTED: ESP_LOGI(TAG, "pairing started"); break;
    case HAP_EVENT_PAIRING_ABORTED: ESP_LOGW(TAG, "pairing aborted"); break;
    default: break;
  }
  s_st.paired = hap_get_paired_controller_count();
}

// --------------------------------------------------------------------- start

void hk_start(void (*identify_cb)(void)) {
  s_identify = identify_cb;
  if (!settings()->homekit) {
    ESP_LOGI(TAG, "HomeKit off");
    return;
  }
  hap_set_debug_level(HAP_DEBUG_LEVEL_WARN);
  if (hap_init(HAP_TRANSPORT_WIFI) != HAP_SUCCESS) {
    ESP_LOGE(TAG, "hap_init failed");
    return;
  }

  strlcpy(s_name, settings()->name, sizeof(s_name));
  if (board_has_factory_record() && board_serial()[0]) {
    strlcpy(s_serial, board_serial(), sizeof(s_serial));
  } else {
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_serial, sizeof(s_serial), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  }
  // HAP wants x[.y[.z]]: the app version without any suffix.
  strlcpy(s_fw, esp_app_get_description()->version, sizeof(s_fw));
  s_fw[strspn(s_fw, "0123456789.")] = 0;
  hap_acc_cfg_t cfg = {
      .name = s_name,
      .manufacturer = "Qingping Technology (Beijing) Co., Ltd.",  // as stock
      .model = "CGDN1",
      .serial_num = s_serial,
      .fw_rev = s_fw[0] ? s_fw : "0.1.0",
      .hw_rev = NULL,
      .pv = "1.1.0",
      .identify_routine = identify,
      .cid = HAP_CID_SENSOR,
  };
  hap_acc_t *acc = hap_acc_create(&cfg);
  uint8_t product_data[] = {'C', 'G', 'D', 'N', '1', 'C', 'F', 'W'};
  hap_acc_add_product_data(acc, product_data, sizeof(product_data));

  hap_serv_t *s;
  s = hap_serv_temperature_sensor_create(20);
  c_temp = hap_serv_get_char_by_uuid(s, HAP_CHAR_UUID_CURRENT_TEMPERATURE);
  hap_acc_add_serv(acc, s);

  s = hap_serv_humidity_sensor_create(50);
  c_rh = hap_serv_get_char_by_uuid(s, HAP_CHAR_UUID_CURRENT_RELATIVE_HUMIDITY);
  hap_acc_add_serv(acc, s);

  s = hap_serv_carbon_dioxide_sensor_create(0);
  c_co2_det = hap_serv_get_char_by_uuid(s, HAP_CHAR_UUID_CARBON_DIOXIDE_DETECTED);
  c_co2 = hap_char_carbon_dioxide_level_create(400);
  c_co2_peak = hap_char_carbon_dioxide_peak_level_create(400);
  hap_serv_add_char(s, c_co2);
  hap_serv_add_char(s, c_co2_peak);
  hap_acc_add_serv(acc, s);

  s = hap_serv_air_quality_sensor_create(0);
  c_aq = hap_serv_get_char_by_uuid(s, HAP_CHAR_UUID_AIR_QUALITY);
  c_pm25 = hap_char_pm_2_5_density_create(0);
  c_pm10 = hap_char_pm_10_density_create(0);
  hap_serv_add_char(s, c_pm25);
  hap_serv_add_char(s, c_pm10);
  hap_acc_add_serv(acc, s);

  s = hap_serv_battery_service_create(100, 0, 0);
  c_batt = hap_serv_get_char_by_uuid(s, HAP_CHAR_UUID_BATTERY_LEVEL);
  c_charging = hap_serv_get_char_by_uuid(s, HAP_CHAR_UUID_CHARGING_STATE);
  c_low = hap_serv_get_char_by_uuid(s, HAP_CHAR_UUID_STATUS_LOW_BATTERY);
  hap_acc_add_serv(acc, s);

  hap_add_accessory(acc);

  s_st.factory_setup = factory_setup_present();
  if (s_st.factory_setup) {
    ESP_LOGI(TAG, "using the unit's factory HomeKit setup info (setup id %s)", s_st.setup_id);
    char code[12] = {0};  // the label code, once checked (stock_code)
    esp_err_t e = settings_get_str("hk_label", code, sizeof(code));
    if (e == ESP_OK && strlen(code) == 10) {
      strlcpy(s_st.code, code, sizeof(s_st.code));
      set_payload();
    } else if (e == ESP_ERR_NVS_NOT_FOUND) {
      stock_code();  // not known yet: stock may have stored it
    }
  } else {
    generated_setup();
    ESP_LOGI(TAG, "setup code %s, %s", s_st.code, s_st.payload);
  }

  s_st.auth = mfi_init(settings()->hk_mfi);
  ESP_LOGI(TAG, "pair setup authentication: %s",
           s_st.auth == MFI_READY ? "MFi coprocessor" : s_st.auth == MFI_NONE ? "none (no coprocessor)" : "off");
  esp_event_handler_register(HAP_EVENT, ESP_EVENT_ANY_ID, on_hap_event, NULL);
  if (hap_start() != HAP_SUCCESS) {
    ESP_LOGE(TAG, "hap_start failed");
    return;
  }
  s_st.running = true;
  s_st.paired = hap_get_paired_controller_count();
  ESP_LOGI(TAG, "HomeKit accessory \"%s\" up, %d paired controller(s)", s_name, s_st.paired);
  task_create_psram(update_task, "hk_update", 4096, NULL, 3, NULL);  // no flash or Wi-Fi driver calls
}

void hk_status(hk_status_t *out) {
  *out = s_st;
}

void hk_reset_pairings(void) {
  if (s_st.running) {
    ESP_LOGW(TAG, "resetting HomeKit pairings");
    hap_reset_pairings();
  }
}
