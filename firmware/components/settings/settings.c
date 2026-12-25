#include "esp_attr.h"
#include "settings.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "nvs.h"
#include "levels.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "settings";
#define NS "cgdn1"

EXT_RAM_BSS_ATTR static settings_t s_cfg;  // PSRAM: never read with the cache off
static char s_suffix[5];

static void defaults(settings_t *c) {
  memset(c, 0, sizeof(*c));
  strlcpy(c->name, "Qingping Air Monitor Lite", sizeof(c->name));  // stock's HomeKit / BLE name
  // Development default: the simulator's emulated network. Empty in a release build.
  strlcpy(c->ssid, CONFIG_CGDN1_WIFI_SSID, sizeof(c->ssid));
  strlcpy(c->pass, CONFIG_CGDN1_WIFI_PASSWORD, sizeof(c->pass));
  c->temp_offset = 0;  // added to stock's warm-up model (before 0.2.19: 6, subtracted)
  c->rh_offset = 0;
  c->co2_offset = 0;
  c->pm25_cal = true;
  c->temp_f = false;
  c->led_on = true;
  c->led_level = 100;
  c->contrast = 0xD0;
  c->co2_asc = true;
  c->saver_on = true;
  c->screensaver_s = 120;
  c->saver_style = 0;
  c->sb_hide_s = 30;
  c->display_off_s = 600;
  c->homekit = true;
  c->hk_mfi = true;
  c->mqtt_ha = true;
  c->mqtt_interval_s = 30;
  c->battery_saver = true;
  c->cpu_saver = false;  // experimental until tried on the real unit
  c->pm_interval_s = 300;
  c->power_off_s = 1800;   // stock: power off after 30 min idle on battery
  c->night_from = 22 * 60;
  c->night_to = 7 * 60;
  c->night_mode = 0;
  c->night_led_off = true;
  c->co2_alert_on = true;
  c->co2_alert_ppm = 2000;  // stock's red level; HomeKit "CO2 detected" used this before
  c->clock_24h = true;
  c->upd_auto = true;
  c->rotate_s = 10;
}

static void get_str(nvs_handle_t h, const char *k, char *dst, size_t n) {
  size_t len = n;
  char tmp[80];
  if (len > sizeof(tmp)) {
    len = sizeof(tmp);
  }
  if (nvs_get_str(h, k, tmp, &len) == ESP_OK) {
    strlcpy(dst, tmp, n);
  }
}

static void get_u8(nvs_handle_t h, const char *k, uint8_t *dst) {
  uint8_t v;
  if (nvs_get_u8(h, k, &v) == ESP_OK) {
    *dst = v;
  }
}

static void get_bool(nvs_handle_t h, const char *k, bool *dst) {
  uint8_t v;
  if (nvs_get_u8(h, k, &v) == ESP_OK) {
    *dst = v != 0;
  }
}

esp_err_t settings_init(void) {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(s_suffix, sizeof(s_suffix), "%02X%02X", mac[4], mac[5]);
  defaults(&s_cfg);

  // The stock `nvs` was written by IDF 4.0.3; IDF 5 reads that format. It also holds the stock
  // firmware's own settings, which it still needs if the unit goes back to stock, so it is never
  // reformatted here: if it will not open (full or corrupt), run on defaults instead.
  esp_err_t err = nvs_flash_init();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "nvs init: %s, running on defaults", esp_err_to_name(err));
    return err;
  }

  nvs_handle_t h;
  if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
    get_str(h, "name", s_cfg.name, sizeof(s_cfg.name));
    char old[32];
    snprintf(old, sizeof(old), "Air Monitor %s", s_suffix);
    if (strcmp(s_cfg.name, old) == 0) {  // our default up to 0.2.15: now stock's name
      strlcpy(s_cfg.name, "Qingping Air Monitor Lite", sizeof(s_cfg.name));
    }
    get_str(h, "ssid", s_cfg.ssid, sizeof(s_cfg.ssid));
    get_str(h, "pass", s_cfg.pass, sizeof(s_cfg.pass));
    get_str(h, "admin", s_cfg.admin_pass, sizeof(s_cfg.admin_pass));
    get_str(h, "host", s_cfg.host, sizeof(s_cfg.host));
    get_str(h, "mq_uri", s_cfg.mqtt_uri, sizeof(s_cfg.mqtt_uri));
    get_str(h, "mq_user", s_cfg.mqtt_user, sizeof(s_cfg.mqtt_user));
    get_str(h, "mq_pass", s_cfg.mqtt_pass, sizeof(s_cfg.mqtt_pass));
    get_str(h, "mq_topic", s_cfg.mqtt_topic, sizeof(s_cfg.mqtt_topic));
    get_bool(h, "mq_on", &s_cfg.mqtt_on);
    get_bool(h, "mq_ha", &s_cfg.mqtt_ha);
    uint16_t mqi;
    if (nvs_get_u16(h, "mq_int", &mqi) == ESP_OK) s_cfg.mqtt_interval_s = mqi;
    int32_t toff;
    if (nvs_get_i32(h, "tcorr_c100", &toff) == ESP_OK) {
      s_cfg.temp_offset = toff / 100.0f;
    }
    int32_t i32;
    if (nvs_get_i32(h, "rhoff_c100", &i32) == ESP_OK) {
      s_cfg.rh_offset = i32 / 100.0f;
    }
    int16_t i16;
    if (nvs_get_i16(h, "co2_off", &i16) == ESP_OK) {
      s_cfg.co2_offset = i16;
    }
    get_bool(h, "pm25_cal", &s_cfg.pm25_cal);
    get_bool(h, "temp_f", &s_cfg.temp_f);
    get_bool(h, "led_on", &s_cfg.led_on);
    get_u8(h, "led_lvl", &s_cfg.led_level);
    get_u8(h, "contrast", &s_cfg.contrast);
    get_u8(h, "dfont", &s_cfg.digit_font);
    get_bool(h, "co2_asc", &s_cfg.co2_asc);
    uint16_t u16;
    if (nvs_get_u16(h, "saver_s", &u16) == ESP_OK) {
      s_cfg.screensaver_s = u16;
    }
    uint8_t u8;
    if (nvs_get_u8(h, "sv_on", &u8) == ESP_OK) {
      s_cfg.saver_on = u8;
    } else if (s_cfg.screensaver_s == 0) {  // before the switch, 0 s meant off
      s_cfg.saver_on = false;
      s_cfg.screensaver_s = 120;
    }
    if (nvs_get_u8(h, "sv_sty", &u8) == ESP_OK) {
      s_cfg.saver_style = u8;
    } else if (nvs_get_u8(h, "sv_style", &u8) == ESP_OK) {  // before 0.2.20: 4 Life, 5 Still
      s_cfg.saver_style = u8 == 4 ? 3 : u8 == 5 ? 4 : u8;
    }
    if (nvs_get_u16(h, "dispoff_s", &u16) == ESP_OK) {
      s_cfg.display_off_s = u16;
    }
    get_bool(h, "homekit", &s_cfg.homekit);
    get_bool(h, "hk_mfi", &s_cfg.hk_mfi);
    get_bool(h, "bsaver", &s_cfg.battery_saver);
    get_bool(h, "cpusaver", &s_cfg.cpu_saver);
    if (nvs_get_u16(h, "pm_itvl", &u16) == ESP_OK) {
      s_cfg.pm_interval_s = u16;
    }
    if (nvs_get_u16(h, "poweroff_s", &u16) == ESP_OK) {
      s_cfg.power_off_s = u16;
    }
    get_bool(h, "wx_on", &s_cfg.weather_on);
    if (nvs_get_i32(h, "wx_lat", &i32) == ESP_OK) s_cfg.wx_lat = i32 / 1e5f;
    if (nvs_get_i32(h, "wx_lon", &i32) == ESP_OK) s_cfg.wx_lon = i32 / 1e5f;
    get_str(h, "wx_place", s_cfg.wx_place, sizeof(s_cfg.wx_place));
    get_str(h, "tz", s_cfg.tz, sizeof(s_cfg.tz));
    get_str(h, "tz_name", s_cfg.tz_name, sizeof(s_cfg.tz_name));
    get_bool(h, "nt_on", &s_cfg.night_on);
    if (nvs_get_u16(h, "nt_from", &u16) == ESP_OK) s_cfg.night_from = u16;
    if (nvs_get_u16(h, "nt_to", &u16) == ESP_OK) s_cfg.night_to = u16;
    get_u8(h, "nt_mode", &s_cfg.night_mode);
    get_bool(h, "nt_led", &s_cfg.night_led_off);
    get_u8(h, "pm_std", &s_cfg.pm_std);
    get_bool(h, "co2a_on", &s_cfg.co2_alert_on);
    if (nvs_get_u16(h, "co2a_ppm", &u16) == ESP_OK) s_cfg.co2_alert_ppm = u16;
    get_bool(h, "clk_page", &s_cfg.clock_page);
    get_u8(h, "theme", &s_cfg.theme);
    get_u8(h, "oled_mhz", &s_cfg.oled_mhz);
    get_bool(h, "sb_hide", &s_cfg.sb_hide);
    if (nvs_get_u16(h, "sb_hide_s", &u16) == ESP_OK) s_cfg.sb_hide_s = u16;
    if (s_cfg.theme > 1) s_cfg.theme = 0;
    if (s_cfg.saver_style == 2) s_cfg.saver_style = 0;  // Overview went in 0.2.37
    get_bool(h, "clk_24", &s_cfg.clock_24h);
    get_bool(h, "rot_on", &s_cfg.rotate_on);
    get_bool(h, "btp_on", &s_cfg.bt_proxy);
    get_bool(h, "btp_act", &s_cfg.bt_active);
    get_bool(h, "btp_bat", &s_cfg.bt_battery);
    get_bool(h, "upd_auto", &s_cfg.upd_auto);
    if (nvs_get_u16(h, "rot_s", &u16) == ESP_OK) s_cfg.rotate_s = u16;
    nvs_close(h);
  }
  nvs_stats_t st;
  if (nvs_get_stats(NULL, &st) == ESP_OK) {
    ESP_LOGI(TAG, "nvs: %u used, %u free entries", (unsigned)st.used_entries, (unsigned)st.free_entries);
  }
  ESP_LOGI(TAG, "name \"%s\", network \"%s\"", s_cfg.name, s_cfg.ssid);
  settings_apply_tz();
  levels_set_pm_standard(s_cfg.pm_std);
  return ESP_OK;
}

void settings_apply_tz(void) {
  setenv("TZ", s_cfg.tz[0] ? s_cfg.tz : "UTC0", 1);
  tzset();
}

settings_t *settings(void) {
  return &s_cfg;
}

esp_err_t settings_save(void) {
  nvs_handle_t h;
  esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
  if (err != ESP_OK) {
    return err;
  }
  nvs_set_str(h, "name", s_cfg.name);
  nvs_set_str(h, "mq_uri", s_cfg.mqtt_uri);
  nvs_set_str(h, "mq_user", s_cfg.mqtt_user);
  nvs_set_str(h, "mq_pass", s_cfg.mqtt_pass);
  nvs_set_str(h, "mq_topic", s_cfg.mqtt_topic);
  nvs_set_u8(h, "mq_on", s_cfg.mqtt_on);
  nvs_set_u8(h, "mq_ha", s_cfg.mqtt_ha);
  nvs_set_u16(h, "mq_int", s_cfg.mqtt_interval_s);
  nvs_set_str(h, "ssid", s_cfg.ssid);
  nvs_set_str(h, "pass", s_cfg.pass);
  nvs_set_str(h, "admin", s_cfg.admin_pass);
  nvs_set_str(h, "host", s_cfg.host);
  nvs_set_i32(h, "tcorr_c100", (int32_t)(s_cfg.temp_offset * 100.0f + (s_cfg.temp_offset >= 0 ? 0.5f : -0.5f)));
  nvs_set_i32(h, "rhoff_c100", (int32_t)(s_cfg.rh_offset * 100.0f + (s_cfg.rh_offset >= 0 ? 0.5f : -0.5f)));
  nvs_set_i16(h, "co2_off", s_cfg.co2_offset);
  nvs_set_u8(h, "pm25_cal", s_cfg.pm25_cal);
  nvs_set_u8(h, "temp_f", s_cfg.temp_f);
  nvs_set_u8(h, "led_on", s_cfg.led_on);
  nvs_set_u8(h, "led_lvl", s_cfg.led_level);
  nvs_set_u8(h, "contrast", s_cfg.contrast);
  nvs_set_u8(h, "dfont", s_cfg.digit_font);
  nvs_set_u8(h, "co2_asc", s_cfg.co2_asc);
  nvs_set_u16(h, "saver_s", s_cfg.screensaver_s);
  nvs_set_u8(h, "sv_on", s_cfg.saver_on);
  nvs_set_u8(h, "sv_sty", s_cfg.saver_style);
  nvs_set_u16(h, "dispoff_s", s_cfg.display_off_s);
  nvs_set_u8(h, "homekit", s_cfg.homekit);
  nvs_set_u8(h, "hk_mfi", s_cfg.hk_mfi);
  nvs_set_u8(h, "bsaver", s_cfg.battery_saver);
  nvs_set_u8(h, "cpusaver", s_cfg.cpu_saver);
  nvs_set_u16(h, "pm_itvl", s_cfg.pm_interval_s);
  nvs_set_u8(h, "wx_on", s_cfg.weather_on);
  nvs_set_i32(h, "wx_lat", (int32_t)lroundf(s_cfg.wx_lat * 1e5f));
  nvs_set_i32(h, "wx_lon", (int32_t)lroundf(s_cfg.wx_lon * 1e5f));
  nvs_set_str(h, "wx_place", s_cfg.wx_place);
  nvs_set_str(h, "tz", s_cfg.tz);
  nvs_set_str(h, "tz_name", s_cfg.tz_name);
  nvs_set_u8(h, "nt_on", s_cfg.night_on);
  nvs_set_u16(h, "nt_from", s_cfg.night_from);
  nvs_set_u16(h, "nt_to", s_cfg.night_to);
  nvs_set_u8(h, "nt_mode", s_cfg.night_mode);
  nvs_set_u8(h, "nt_led", s_cfg.night_led_off);
  nvs_set_u8(h, "pm_std", s_cfg.pm_std);
  nvs_set_u8(h, "co2a_on", s_cfg.co2_alert_on);
  nvs_set_u16(h, "co2a_ppm", s_cfg.co2_alert_ppm);
  nvs_set_u8(h, "clk_page", s_cfg.clock_page);
  nvs_set_u8(h, "theme", s_cfg.theme);
  nvs_set_u8(h, "oled_mhz", s_cfg.oled_mhz);
  nvs_set_u8(h, "sb_hide", s_cfg.sb_hide);
  nvs_set_u16(h, "sb_hide_s", s_cfg.sb_hide_s);
  nvs_set_u8(h, "clk_24", s_cfg.clock_24h);
  nvs_set_u8(h, "rot_on", s_cfg.rotate_on);
  nvs_set_u8(h, "btp_on", s_cfg.bt_proxy);
  nvs_set_u8(h, "btp_act", s_cfg.bt_active);
  nvs_set_u8(h, "btp_bat", s_cfg.bt_battery);
  nvs_set_u8(h, "upd_auto", s_cfg.upd_auto);
  nvs_set_u16(h, "rot_s", s_cfg.rotate_s);
  nvs_set_u16(h, "poweroff_s", s_cfg.power_off_s);
  err = nvs_commit(h);
  nvs_close(h);
  ESP_LOGI(TAG, "saved (%s)", esp_err_to_name(err));
  return err;
}

const char *settings_suffix(void) {
  return s_suffix;
}

esp_err_t settings_get_str(const char *key, char *out, size_t len) {
  nvs_handle_t h;
  esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
  if (err != ESP_OK) {
    return err;
  }
  err = nvs_get_str(h, key, out, &len);
  nvs_close(h);
  return err;
}

esp_err_t settings_set_str(const char *key, const char *val) {
  nvs_handle_t h;
  esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
  if (err != ESP_OK) {
    return err;
  }
  err = nvs_set_str(h, key, val);
  if (err == ESP_OK) {
    err = nvs_commit(h);
  }
  nvs_close(h);
  return err;
}
