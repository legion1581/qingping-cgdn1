#include "sensors.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "levels.h"
#include "memwatch.h"
#include "settings.h"
#include "tcomp.h"

static const char *TAG = "sensors";

// The SHT4x sits next to the board's heat sources and reads high once warm. Stock's warm-up
// model (tcomp.c) estimates the room from the raw reading once a second; the user correction
// (settings) is added after it, as stock adds its own temperature_offset.

static i2c_master_dev_handle_t s_scd, s_sht, s_pms;
static SemaphoreHandle_t s_lock;
static sensors_t s_data;
static bool s_raw_ok;  // an SHT4x reading has arrived

// SCD40 maintenance requested from other tasks, executed by the sensor task.
static volatile int s_req;  // 0 none, 1 set ASC, 2 forced recalibration
static volatile bool s_req_asc;
static volatile bool s_low_power;  // wanted by the power component
static bool s_lp_active;           // what the sensors are running now

#define PM_SAMPLE_S 30  // PMSA003 needs ~30 s of fan for a settled reading

void sensors_set_low_power(bool on) {
  s_low_power = on;
}
static volatile uint16_t s_req_ppm;
static volatile esp_err_t s_req_result;
static SemaphoreHandle_t s_req_done;

static uint8_t crc8(const uint8_t *d, int n) {
  uint8_t crc = 0xFF;
  for (int i = 0; i < n; i++) {
    crc ^= d[i];
    for (int b = 0; b < 8; b++) {
      crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
    }
  }
  return crc;
}

// Reads `words` Sensirion words (2 bytes + CRC each) into out[]; false on a bad CRC.
static bool read_words(i2c_master_dev_handle_t dev, uint16_t *out, int words) {
  uint8_t b[18];
  if (i2c_master_receive(dev, b, words * 3, 50) != ESP_OK) {
    return false;
  }
  for (int i = 0; i < words; i++) {
    if (crc8(&b[i * 3], 2) != b[i * 3 + 2]) {
      return false;
    }
    out[i] = (uint16_t)((b[i * 3] << 8) | b[i * 3 + 1]);
  }
  return true;
}

static esp_err_t scd_cmd(uint16_t c) {
  uint8_t b[2] = {c >> 8, c & 0xff};
  return i2c_master_transmit(s_scd, b, 2, 50);
}

static void read_scd40(void) {
  uint16_t w[3];
  if (scd_cmd(0xE4B8) != ESP_OK) {  // get_data_ready_status
    return;
  }
  vTaskDelay(pdMS_TO_TICKS(2));
  if (!read_words(s_scd, w, 1) || (w[0] & 0x07FF) == 0) {
    return;
  }
  if (scd_cmd(0xEC05) != ESP_OK) {  // read_measurement
    return;
  }
  vTaskDelay(pdMS_TO_TICKS(2));
  if (!read_words(s_scd, w, 3)) {
    return;
  }
  xSemaphoreTake(s_lock, portMAX_DELAY);
  int co2 = (int)w[0] + settings()->co2_offset;
  s_data.co2_raw = w[0];
  s_data.co2 = (uint16_t)(co2 < 400 ? 400 : co2 > 9999 ? 9999 : co2);  // the display range
  int lim = settings()->co2_alert_ppm;
  if (!s_data.co2_alert && s_data.co2 >= lim) s_data.co2_alert = true;
  if (s_data.co2_alert && s_data.co2 < lim - 100) s_data.co2_alert = false;
  s_data.co2_ok = true;
  xSemaphoreGive(s_lock);
}

static void read_sht4x(void) {
  uint8_t c = 0xFD;  // measure, high precision
  uint16_t w[2];
  if (i2c_master_transmit(s_sht, &c, 1, 50) != ESP_OK) {
    return;
  }
  vTaskDelay(pdMS_TO_TICKS(10));
  if (!read_words(s_sht, w, 2)) {
    return;
  }
  float t_in = -45.0f + 175.0f * w[0] / 65535.0f;
  float rh_in = -6.0f + 125.0f * w[1] / 65535.0f;
  rh_in = fminf(fmaxf(rh_in, 0), 100);
  xSemaphoreTake(s_lock, portMAX_DELAY);
  s_data.temp_raw = t_in;
  s_data.rh_raw = rh_in;
  s_raw_ok = true;
  xSemaphoreGive(s_lock);
}

// Stock's charge state: 0 on battery, 1 charging, 2 charged on USB. Charged once the cell is
// above 4050 mV or the charger says so; charging again only at 3949 mV or below.
static int s_charge_state;
static volatile bool s_display_on = true;

void sensors_set_display(bool on) {
  s_display_on = on;
}

// One second of stock's temperature model, then its humidity correction for the same heat.
static void compensate(void) {
  xSemaphoreTake(s_lock, portMAX_DELAY);
  bool ok = s_raw_ok;
  float tr = s_data.temp_raw, rhr = s_data.rh_raw;
  int pct = s_data.battery_pct;
  xSemaphoreGive(s_lock);
  if (!ok) {
    return;
  }
  if (!tcomp_ready()) {
    tcomp_init(tr);
  }
  int state = s_charge_state;
  tcomp_step(tr, state, pct, s_display_on);
  float t = tcomp_temp();
  float x = tcomp_temp_no_charge();
  // Water content is the same inside and outside the case: rescale RH from the sensor's
  // temperature to the estimate (stock: Magnus numerator, 220.12 in the denominators, and
  // 0.9 above 55 %RH raw).
  double tr_d = tr;
  float rh = (float)(rhr * exp((tr_d - x) * 4283.78 / (x + 220.12) / (tr_d + 220.12)));
  if (rhr > 55.0f) {
    rh = (float)(rh * 0.9);
  }
  if (rh > 99.9f) {
    rh = 99.9f;
  }
  float tmax = state ? 40.0f : 50.0f;
  t = t < 0 ? 0 : (t > tmax ? tmax : t);
  t += settings()->temp_offset;
  rh += settings()->rh_offset;
  xSemaphoreTake(s_lock, portMAX_DELAY);
  s_data.temp = t < 0 ? 0 : t;
  s_data.rh = rh < 0 ? 0 : (rh > 99.9f ? 99.9f : rh);
  s_data.th_ok = true;
  xSemaphoreGive(s_lock);
}

void sensors_save_state(void) {
  xSemaphoreTake(s_lock, portMAX_DELAY);
  bool ok = s_raw_ok;
  float tr = s_data.temp_raw;
  xSemaphoreGive(s_lock);
  if (ok) {
    tcomp_save(tr);
  }
}

static void on_shutdown(void) {
  sensors_save_state();
}

static void read_pms(void) {
  uint8_t f[32];
  if (i2c_master_receive(s_pms, f, sizeof(f), 50) != ESP_OK || f[0] != 0x42 || f[1] != 0x4D) {
    return;
  }
  uint16_t sum = 0;
  for (int i = 0; i < 30; i++) {
    sum += f[i];
  }
  if (sum != (uint16_t)((f[30] << 8) | f[31])) {
    return;
  }
  xSemaphoreTake(s_lock, portMAX_DELAY);
  s_data.pm1 = (uint16_t)((f[10] << 8) | f[11]);  // atmospheric values
  s_data.pm25_raw = (uint16_t)((f[12] << 8) | f[13]);
  s_data.pm10_raw = (uint16_t)((f[14] << 8) | f[15]);
  s_data.pm25 = s_data.pm25_raw;
  s_data.pm10 = s_data.pm10_raw;
  if (settings()->pm25_cal) pm_calibrate(&s_data.pm25, &s_data.pm10);
  s_data.pm_ok = true;
  xSemaphoreGive(s_lock);
}

// Stock's battery percentage (4.8.5): one table for 0..100 % in 1 % steps, 4200 mV down to
// 2900 mV. Entries 62/63 are out of order in stock too (38 % never shows).
static const uint16_t BATT_TAB[101] = {
    4200, 4150, 4140, 4102, 4080, 4062, 4050, 4042, 4034, 4028, 4023, 4018, 4014, 4009, 4004, 3998, 3991,
    3982, 3973, 3963, 3951, 3940, 3929, 3916, 3914, 3907, 3892, 3882, 3872, 3861, 3852, 3844, 3834, 3826,
    3817, 3808, 3799, 3790, 3780, 3771, 3761, 3751, 3741, 3731, 3721, 3710, 3700, 3689, 3679, 3669, 3659,
    3649, 3639, 3630, 3622, 3613, 3605, 3598, 3590, 3583, 3577, 3570, 3565, 3566, 3556, 3550, 3544, 3537,
    3531, 3526, 3519, 3513, 3508, 3502, 3495, 3489, 3482, 3475, 3468, 3460, 3452, 3444, 3434, 3425, 3415,
    3403, 3392, 3380, 3366, 3353, 3342, 3330, 3319, 3308, 3295, 3281, 3266, 3243, 3213, 3100, 2900};

static int batt_lookup(int mv) {
  int p = 100;  // stock leaves its start value when nothing matches
  for (int k = 0; k < 100; k++) {
    if (BATT_TAB[k] >= mv && mv >= BATT_TAB[k + 1]) {
      p = 100 - k;  // the last match wins
    }
  }
  return p;
}

// Once a second, as stock: 5 samples 10 ms apart. The percentage only falls on battery and
// only rises on USB; the shown value follows it 1 % per 30 s for 20 min after a plug change.
static void read_battery(void) {
  static int min_pct = 100, max_pct = 0, shown = -1, since_plug = -1;
  static bool was_usb;
  static bool have;
  int sum = 0, n = 0;
  for (int i = 0; i < 5; i++) {
    int v = board_battery_mv();
    if (v > 0) {
      sum += v;
      n++;
    }
    if (i < 4) {
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
  bool usb = board_usb_present();
  bool chg_pin = board_charging();  // charger STAT low (only while on USB)
  if (have && usb != was_usb) {
    since_plug = 0;
    if (usb) {
      max_pct = 0;
    } else {
      min_pct = 100;
    }
  } else if (since_plug >= 0 && since_plug < 100000) {
    since_plug++;
  }
  was_usb = usb;
  int mv = n ? sum / n : 0;
  int pct = shown < 0 ? 100 : shown;
  if (mv > 0) {
    int p;
    if (!usb) {
      p = mv > 4199 ? 100 : (mv > 2900 ? batt_lookup(mv) : (mv > 2500 ? 0 : 100));
      min_pct = p < min_pct ? p : min_pct;
      p = min_pct;
    } else {
      p = mv > 4199 ? 100 : (mv <= 2900 ? 0 : batt_lookup(mv));
      max_pct = p > max_pct ? p : max_pct;
      p = max_pct;
    }
    int d = shown - p;
    if (shown < 0 || since_plug < 0 || since_plug >= 1200 || abs(d) <= 2 || abs(d) > 50) {
      shown = p;
    } else if (since_plug > 20 && since_plug % 30 == 0) {
      if (usb && shown < p) {
        shown++;
      } else if (!usb && shown > p) {
        shown--;
      }
    }
    pct = shown;
  }
  // charge state with stock's hysteresis
  if (!usb) {
    s_charge_state = 0;
  } else if (mv > 4050 || !chg_pin) {
    s_charge_state = 2;
  } else if (s_charge_state == 0 || mv <= 3949) {
    s_charge_state = 1;
  }
  // Charged on USB means full: the charger stops near 4.05 V, which the discharge curve reads as
  // ~95 %. Show 100 % then; after unplugging, the shown value walks down to the curve's.
  if (usb && s_charge_state == 2 && mv > 0) {
    shown = pct = 100;
  }
  have = true;
  xSemaphoreTake(s_lock, portMAX_DELAY);
  if (mv > 0) {
    // the reported voltage is smoothed: the cell sags under the PM fan and the radio
    s_data.battery_mv = s_data.battery_mv ? (s_data.battery_mv * 7 + mv) / 8 : mv;
    s_data.battery_pct = (uint8_t)pct;
  }
  s_data.usb = usb;
  s_data.charging = s_charge_state == 1;
  xSemaphoreGive(s_lock);
}

static esp_err_t scd_cmd_arg(uint16_t c, uint16_t arg) {
  uint8_t a[2] = {arg >> 8, arg & 0xff};
  uint8_t b[5] = {c >> 8, c & 0xff, a[0], a[1], crc8(a, 2)};
  return i2c_master_transmit(s_scd, b, sizeof(b), 50);
}

static void run_request(void) {
  esp_err_t r = ESP_OK;
  scd_cmd(0x3F86);  // stop periodic measurement
  vTaskDelay(pdMS_TO_TICKS(500));
  if (s_req == 1) {
    r = scd_cmd_arg(0x2416, s_req_asc ? 1 : 0);  // set_automatic_self_calibration_enabled
    vTaskDelay(pdMS_TO_TICKS(2));
    if (r == ESP_OK) {
      r = scd_cmd(0x3615);  // persist_settings (EEPROM)
      vTaskDelay(pdMS_TO_TICKS(800));
    }
    ESP_LOGI(TAG, "co2 auto calibration %s (%s)", s_req_asc ? "on" : "off", esp_err_to_name(r));
  } else if (s_req == 2) {
    uint16_t corr = 0xFFFF;
    r = scd_cmd_arg(0x362F, s_req_ppm);  // perform_forced_recalibration
    vTaskDelay(pdMS_TO_TICKS(400));
    if (r == ESP_OK && read_words(s_scd, &corr, 1) && corr != 0xFFFF) {
      ESP_LOGI(TAG, "co2 forced recalibration to %u ppm, correction %d ppm", s_req_ppm, (int)corr - 0x8000);
    } else {
      r = ESP_FAIL;
      ESP_LOGW(TAG, "co2 forced recalibration failed (needs 3 min of measurement first)");
    }
  }
  scd_cmd(s_lp_active ? 0x21AC : 0x21B1);  // start (low-power) periodic measurement again
  s_req_result = r;
  s_req = 0;
  xSemaphoreGive(s_req_done);
}

static void sensors_task(void *arg) {
  scd_cmd(0x3F86);  // stop a periodic measurement left running by a previous firmware
  vTaskDelay(pdMS_TO_TICKS(500));
  scd_cmd(0x21B1);  // start periodic measurement (one reading every 5 s)
  int tick = 0;
  int64_t last_s = -1;
  int pm_on_s = 0;     // seconds the PM fan has run in the current sample (low power)
  int pm_off_s = 0;    // seconds since the PM fan was stopped (low power)
  bool pm_fan = true;  // board_init leaves the fan running
  for (;;) {
    if (s_req) {
      run_request();
    }
    if (s_low_power != s_lp_active) {
      // SCD40: stop, then periodic (5 s) or low-power periodic (30 s, ~1/5 of the current)
      s_lp_active = s_low_power;
      scd_cmd(0x3F86);
      vTaskDelay(pdMS_TO_TICKS(500));
      scd_cmd(s_lp_active ? 0x21AC : 0x21B1);
      pm_on_s = pm_off_s = 0;
      if (!pm_fan) {
        board_pm_power(true);
        pm_fan = true;
      }
      ESP_LOGI(TAG, "%s", s_lp_active ? "low power: co2 every 30 s, pm sampled" : "full rate");
    }
    read_scd40();
    uint16_t itvl = settings()->pm_interval_s;
    bool pm_cycle = s_lp_active && itvl > PM_SAMPLE_S;
    if (tick % 2 == 0) {
      read_sht4x();
      if (!pm_cycle) {
        read_pms();
      }
    }
    if (pm_cycle) {
      if (pm_fan && ++pm_on_s >= PM_SAMPLE_S) {
        read_pms();  // settled: keep this reading until the next sample
        board_pm_power(false);
        pm_fan = false;
        pm_off_s = 0;
      } else if (!pm_fan && ++pm_off_s >= itvl - PM_SAMPLE_S) {
        board_pm_power(true);
        pm_fan = true;
        pm_on_s = 0;
      }
    } else if (!pm_fan) {
      board_pm_power(true);
      pm_fan = true;
    }
    read_battery();
    // stock's model counts seconds: catch up if this loop took longer (calibration requests)
    int64_t now_s = esp_timer_get_time() / 1000000;
    if (last_s < 0 || now_s - last_s > 120) {
      last_s = now_s - 1;
    }
    for (; last_s < now_s; last_s++) {
      compensate();
    }
    if (tick % 600 == 599) {
      sensors_save_state();  // also saved at switch-off and restart; this covers a crash
    }
    if (tick % 10 == 0) {
      sensors_t d;
      sensors_get(&d);
      int on, chg, dis, lcd, mode;
      tcomp_info(&on, &chg, &dis, &lcd, &mode);
      ESP_LOGI(TAG, "co2 %u ppm, %.1f C %.0f %% (raw %.1f C %.0f %%), pm2.5 %u pm10 %u, battery %d mV %u %%, "
               "model on %d chg %d dis %d lcd %d mode %d",
               d.co2, d.temp, d.rh, d.temp_raw, d.rh_raw, d.pm25, d.pm10, d.battery_mv, d.battery_pct, on, chg, dis,
               lcd, mode);
    }
    tick++;
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

static i2c_master_bus_handle_t s_bus;

static i2c_master_dev_handle_t add(i2c_master_bus_handle_t bus, uint8_t addr) {
  i2c_device_config_t cfg = {
      .dev_addr_length = I2C_ADDR_BIT_LEN_7,
      .device_address = addr,
      .scl_speed_hz = 20000,  // stock runs this bus at 20 kHz
  };
  i2c_master_dev_handle_t h;
  ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &cfg, &h));
  return h;
}

void sensors_set_asc(bool on) {
  if (!s_req_done) {
    return;
  }
  s_req_asc = on;
  s_req = 1;
  xSemaphoreTake(s_req_done, pdMS_TO_TICKS(5000));
}

esp_err_t sensors_force_calibration(uint16_t ppm) {
  if (!s_req_done) {
    return ESP_ERR_INVALID_STATE;
  }
  s_req_ppm = ppm;
  s_req = 2;
  if (xSemaphoreTake(s_req_done, pdMS_TO_TICKS(5000)) != pdTRUE) {
    return ESP_ERR_TIMEOUT;
  }
  return s_req_result;
}

void sensors_start(void) {
  s_lock = xSemaphoreCreateMutex();
  s_req_done = xSemaphoreCreateBinary();
  i2c_master_bus_config_t bus_cfg = {
      .i2c_port = I2C_NUM_0,
      .sda_io_num = PIN_I2C0_SDA,
      .scl_io_num = PIN_I2C0_SCL,
      .clk_source = I2C_CLK_SRC_DEFAULT,
      .glitch_ignore_cnt = 7,
      .flags.enable_internal_pullup = true,
  };
  i2c_master_bus_handle_t bus;
  ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &bus));
  s_bus = bus;
  s_scd = add(bus, 0x62);
  s_sht = add(bus, 0x44);
  s_pms = add(bus, 0x12);
  esp_register_shutdown_handler(on_shutdown);
  task_create_psram(sensors_task, "sensors", 4096, NULL, 4, NULL);  // NVS goes through flashq
}

void *sensors_i2c_bus(void) {
  return s_bus;
}

void sensors_get(sensors_t *out) {
  if (!s_lock) {  // before sensors_start(): no readings yet
    memset(out, 0, sizeof(*out));
    return;
  }
  xSemaphoreTake(s_lock, portMAX_DELAY);
  *out = s_data;
  xSemaphoreGive(s_lock);
}
