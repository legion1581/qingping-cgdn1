#include "esp_attr.h"
#include "web.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <inttypes.h>
#include "esp_psram.h"
#include "board.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hist.h"
#include "weather.h"
#include "btproxy.h"
#include "hk.h"
#include "levels.h"
#include "logbuf.h"
#include "mq.h"
#include "mbedtls/base64.h"
#include "net.h"
#include "power.h"
#include "sensors.h"
#include "saver.h"
#include "settings.h"
#include "memwatch.h"
#include "fwota.h"
#include "update.h"

static const char *TAG = "web";

extern const char page_gz_start[] asm("_binary_index_html_gz_start");  // CMakeLists.txt
extern const char page_gz_end[] asm("_binary_index_html_gz_end");

#define BODY_MAX 2048

// --------------------------------------------------------------------- helpers

static bool authorized(httpd_req_t *req) {
  const char *pass = settings()->admin_pass;
  if (!pass[0]) {
    return true;
  }
  char hdr[160];
  if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) == ESP_OK &&
      strncmp(hdr, "Basic ", 6) == 0) {
    unsigned char dec[128];
    size_t n = 0;
    if (mbedtls_base64_decode(dec, sizeof(dec) - 1, &n, (const unsigned char *)hdr + 6, strlen(hdr + 6)) == 0) {
      dec[n] = 0;
      char expect[48];
      snprintf(expect, sizeof(expect), "admin:%s", pass);
      if (strcmp((char *)dec, expect) == 0) {
        return true;
      }
    }
  }
  httpd_resp_set_status(req, "401 Unauthorized");
  httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"Air Monitor\"");
  httpd_resp_sendstr(req, "authorization required");
  return false;
}

static esp_err_t send_json(httpd_req_t *req, cJSON *j) {
  char *s = cJSON_PrintUnformatted(j);
  cJSON_Delete(j);
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  esp_err_t err = httpd_resp_sendstr(req, s ? s : "{}");
  free(s);
  return err;
}

static esp_err_t send_ok(httpd_req_t *req, const char *msg) {
  cJSON *j = cJSON_CreateObject();
  cJSON_AddBoolToObject(j, "ok", true);
  if (msg) {
    cJSON_AddStringToObject(j, "message", msg);
  }
  return send_json(req, j);
}

static esp_err_t send_err(httpd_req_t *req, const char *status, const char *msg) {
  httpd_resp_set_status(req, status);
  cJSON *j = cJSON_CreateObject();
  cJSON_AddBoolToObject(j, "ok", false);
  cJSON_AddStringToObject(j, "message", msg);
  return send_json(req, j);
}

static void restart_task(void *arg) {
  vTaskDelay(pdMS_TO_TICKS(1000));
  esp_restart();
}

static void restart_soon(void) {
  xTaskCreate(restart_task, "restart", 2048, NULL, 5, NULL);
}

// --------------------------------------------------------------------- page

static esp_err_t page_get(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  httpd_resp_set_hdr(req, "Content-Encoding", "gzip");  // every browser unpacks it
  return httpd_resp_send(req, page_gz_start, page_gz_end - page_gz_start);
}

// Captive portal: anything unknown goes to the page.
static esp_err_t not_found(httpd_req_t *req, httpd_err_code_t err) {
  httpd_resp_set_status(req, "302 Found");
  httpd_resp_set_hdr(req, "Location", "/");
  httpd_resp_sendstr(req, "");
  return ESP_OK;
}

// --------------------------------------------------------------------- state

static void add_metric(cJSON *o, const char *key, metric_t m, bool ok, float v, float raw) {
  cJSON *x = cJSON_AddObjectToObject(o, key);
  if (!ok) {
    cJSON_AddNullToObject(x, "value");
    return;
  }
  // Round as doubles: a float widened to double prints as 21.799999237...
  cJSON_AddNumberToObject(x, "value", round((double)v * 10.0) / 10.0);
  cJSON_AddNumberToObject(x, "raw", round((double)raw * 10.0) / 10.0);
  cJSON_AddStringToObject(x, "colour", level_colour_name(level_colour(m, v)));
  const char *w = level_word(m, v);
  if (w) {
    cJSON_AddStringToObject(x, "level", w);
  }
}

// Length of the firmware image in a slot, from its segment headers (as the bootloader reads
// it): header, segments, checksum padded to 16 bytes, the appended SHA-256. Read once.
static uint32_t image_size(const esp_partition_t *p) {
  static uint32_t size, addr;
  if (size && addr == p->address) return size;
  uint8_t h[24];
  if (flash_read_safe(p->address, h, sizeof h) != ESP_OK || h[0] != 0xE9) return 0;
  uint32_t off = sizeof h;
  for (int s = 0; s < h[1]; s++) {
    uint32_t seg[2];  // load address, length
    if (flash_read_safe(p->address + off, seg, sizeof seg) != ESP_OK || seg[1] > p->size) return 0;
    off += sizeof seg + seg[1];
  }
  off = (off | 15) + 1;  // the checksum ends a 16-byte block
  if (h[23]) off += 32;  // hash appended
  if (off > p->size) return 0;
  addr = p->address;
  size = off;
  return size;
}

static esp_err_t state_get(httpd_req_t *req) {
  sensors_t d;
  sensors_get(&d);
  cJSON *j = cJSON_CreateObject();
  cJSON_AddStringToObject(j, "name", settings()->name);
  cJSON *r = cJSON_AddObjectToObject(j, "readings");
  add_metric(r, "pm25", METRIC_PM25, d.pm_ok, d.pm25, d.pm25_raw);
  add_metric(r, "pm10", METRIC_PM10, d.pm_ok, d.pm10, d.pm10_raw);
  add_metric(r, "co2", METRIC_CO2, d.co2_ok, d.co2, d.co2_raw);
  add_metric(r, "temp", METRIC_TEMP, d.th_ok, roundf(d.temp * 10) / 10, roundf(d.temp_raw * 10) / 10);
  add_metric(r, "rh", METRIC_RH, d.th_ok, roundf(d.rh), roundf(d.rh_raw));
  if (d.pm_ok) {
    cJSON_AddNumberToObject(r, "pm1", d.pm1);
  }

  cJSON *p = cJSON_AddObjectToObject(j, "power");
  cJSON_AddNumberToObject(p, "battery_mv", d.battery_mv);
  cJSON_AddNumberToObject(p, "battery_pct", d.battery_pct);
  cJSON_AddBoolToObject(p, "usb", d.usb);
  cJSON_AddStringToObject(p, "power_mode", power_mode_name());
  cJSON_AddBoolToObject(p, "charging", d.charging);

  net_status_t n;
  net_status(&n);
  cJSON *w = cJSON_AddObjectToObject(j, "wifi");
  cJSON_AddBoolToObject(w, "connected", n.sta_up);
  cJSON_AddStringToObject(w, "ssid", n.ssid);
  cJSON_AddStringToObject(w, "ip", n.ip);
  cJSON_AddNumberToObject(w, "rssi", n.rssi);
  cJSON_AddBoolToObject(w, "setup_ap", n.ap_on);
  cJSON_AddStringToObject(w, "ap_ssid", n.ap_ssid);
  cJSON_AddStringToObject(w, "host", n.host);

  hk_status_t h;
  hk_status(&h);
  mq_status_t mqs;
  mq_status(&mqs);
  cJSON *mq = cJSON_AddObjectToObject(j, "mqtt");
  cJSON_AddBoolToObject(mq, "on", mqs.on);
  cJSON_AddBoolToObject(mq, "connected", mqs.connected);
  cJSON_AddStringToObject(mq, "base", mqs.base);
  btproxy_status_t bs;
  btproxy_status(&bs);
  cJSON *bt = cJSON_AddObjectToObject(j, "bt");
  cJSON_AddBoolToObject(bt, "on", bs.on);
  cJSON_AddBoolToObject(bt, "scanning", bs.scanning);
  cJSON_AddBoolToObject(bt, "active", bs.active);
  cJSON_AddBoolToObject(bt, "paused", bs.paused);
  cJSON_AddNumberToObject(bt, "clients", bs.clients);
  cJSON_AddNumberToObject(bt, "subscribed", bs.subscribed);
  cJSON_AddNumberToObject(bt, "adverts", bs.adverts);
  cJSON_AddNumberToObject(bt, "sent", bs.sent);
  cJSON_AddNumberToObject(bt, "dropped", bs.dropped);
  cJSON_AddNumberToObject(bt, "connections", bs.connections);
  cJSON *k = cJSON_AddObjectToObject(j, "homekit");
  cJSON_AddBoolToObject(k, "running", h.running);
  cJSON_AddNumberToObject(k, "paired", h.paired);
  cJSON_AddBoolToObject(k, "factory_setup", h.factory_setup);
  cJSON_AddStringToObject(k, "code", h.code);
  cJSON_AddStringToObject(k, "setup_id", h.setup_id);
  cJSON_AddStringToObject(k, "payload", h.payload);
  cJSON_AddStringToObject(k, "auth", h.auth == MFI_READY ? "chip" : h.auth == MFI_NONE ? "none" : "off");
  cJSON_AddStringToObject(k, "auth_chip", mfi_chip_info());
  cJSON_AddStringToObject(k, "auth_last", mfi_last_result());

  {
    const settings_t *c = settings();
    weather_t w;
    weather_get(&w);
    cJSON *x = cJSON_AddObjectToObject(j, "weather");
    cJSON_AddBoolToObject(x, "on", c->weather_on);
    cJSON_AddStringToObject(x, "place", c->wx_place);
    cJSON_AddBoolToObject(x, "ok", w.ok);
    if (w.ok) {
      cJSON_AddNumberToObject(x, "temp", round(w.temp * 10.0) / 10.0);
      if (w.rh >= 0) cJSON_AddNumberToObject(x, "rh", w.rh);
      if (w.wind >= 0) cJSON_AddNumberToObject(x, "wind", round(w.wind * 10.0) / 10.0);
      cJSON_AddNumberToObject(x, "code", w.code);
      cJSON_AddStringToObject(x, "text", weather_text(w.code));
      cJSON_AddBoolToObject(x, "day", w.day);
      cJSON_AddNumberToObject(x, "updated", (double)w.updated);
    }
    cJSON_AddStringToObject(x, "error", w.error);
  }

  const esp_app_desc_t *app = esp_app_get_description();
  const esp_partition_t *run = esp_ota_get_running_partition();
  cJSON *f = cJSON_AddObjectToObject(j, "firmware");
  cJSON_AddStringToObject(f, "version", app->version);
  cJSON_AddStringToObject(f, "built", app->date);
  cJSON_AddStringToObject(f, "idf", esp_get_idf_version());
  cJSON_AddStringToObject(f, "partition", run ? run->label : "?");
  cJSON_AddStringToObject(f, "serial", board_serial());
  cJSON_AddNumberToObject(f, "uptime_s", (double)(esp_timer_get_time() / 1000000));
  cJSON_AddNumberToObject(f, "history_hours", hist_hours_stored());
  {
    update_status_t u;
    update_status(&u);
    cJSON *o = cJSON_AddObjectToObject(f, "update");
    cJSON_AddBoolToObject(o, "checking", u.checking);
    cJSON_AddBoolToObject(o, "installing", u.installing);
    cJSON_AddBoolToObject(o, "available", u.available);
    cJSON_AddNumberToObject(o, "progress", u.progress);
    cJSON_AddNumberToObject(o, "checked_at", (double)u.checked_at);
    cJSON_AddStringToObject(o, "latest", u.latest);
    cJSON_AddStringToObject(o, "notes", u.notes);
    cJSON_AddStringToObject(o, "error", u.error);
  }
  {
    time_t now = time(NULL);
    if (now > 1735689600) {
      struct tm lt;
      char b[32];
      localtime_r(&now, &lt);
      strftime(b, sizeof b, "%Y-%m-%d %H:%M %Z", &lt);
      cJSON_AddStringToObject(f, "local_time", b);
    }
  }
  cJSON_AddNumberToObject(f, "heap_internal", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  cJSON_AddNumberToObject(f, "heap_psram", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  cJSON_AddNumberToObject(f, "heap_internal_total", heap_caps_get_total_size(MALLOC_CAP_INTERNAL));
  cJSON_AddNumberToObject(f, "heap_psram_total", heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
  const esp_partition_t *slot = esp_ota_get_running_partition();
  if (slot) {
    cJSON_AddNumberToObject(f, "fw_slot", slot->size);
    cJSON_AddNumberToObject(f, "fw_size", image_size(slot));
  }
  return send_json(req, j);
}

// --------------------------------------------------------------------- tasks

// CPU use is measured between requests (the page polls every 5 s), so it shows current load
// rather than the average since boot; the first request after boot gets the average. Two
// reference snapshots: a request that comes less than a second after the newer one (a reload,
// a second open page) measures against the older one, so the window is never under a second.
#define TASKS_MAX 48
#define WINDOW_MIN_US 1000000

typedef struct {
  size_t n;
  configRUN_TIME_COUNTER_TYPE total;
  struct {
    UBaseType_t num;
    configRUN_TIME_COUNTER_TYPE run;
  } t[TASKS_MAX];
} snap_t;

EXT_RAM_BSS_ATTR static snap_t s_snap[2];  // [0] newer, [1] older; n == 0 = empty

static const char *task_state(eTaskState st) {
  switch (st) {
    case eRunning: return "running";
    case eReady: return "ready";
    case eBlocked: return "blocked";
    case eSuspended: return "suspended";
    case eDeleted: return "deleted";
    default: return "?";
  }
}

static configRUN_TIME_COUNTER_TYPE snap_run(const snap_t *sn, UBaseType_t num) {
  for (size_t i = 0; i < sn->n; i++) {
    if (sn->t[i].num == num) {
      return sn->t[i].run;
    }
  }
  return 0;
}

// The buffered log (components/logbuf), oldest first, as plain text.
static esp_err_t log_get(httpd_req_t *req) {
  if (!authorized(req)) {
    return ESP_OK;
  }
  size_t cap = logbuf_size();
  char *buf = cap ? heap_caps_malloc(cap, MALLOC_CAP_SPIRAM) : NULL;
  if (cap && !buf) buf = malloc(cap);
  if (!buf) {
    return send_err(req, "500 Internal Server Error", cap ? "out of memory" : "no log buffer");
  }
  size_t n = logbuf_read(buf, cap);
  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  esp_err_t err = httpd_resp_send(req, buf, n);
  free(buf);
  return err;
}

// --------------------------------------------------------------------- levels + history

static const char *const LEVEL_KEYS[METRIC_COUNT] = {"pm25", "pm10", "co2", "temp", "rh"};

// The level bands of every reading, for the page's information sheets.
static esp_err_t levels_get(httpd_req_t *req) {
  cJSON *j = cJSON_CreateObject();
  for (int m = 0; m < METRIC_COUNT; m++) {
    level_band_t b[8];
    int n = level_bands((metric_t)m, b, 8);
    cJSON *a = cJSON_AddArrayToObject(j, LEVEL_KEYS[m]);
    for (int i = 0; i < n; i++) {
      cJSON *o = cJSON_CreateObject();
      if (isnan(b[i].from)) cJSON_AddNullToObject(o, "from");
      else cJSON_AddNumberToObject(o, "from", round((double)b[i].from * 10.0) / 10.0);
      if (isnan(b[i].to)) cJSON_AddNullToObject(o, "to");
      else cJSON_AddNumberToObject(o, "to", round((double)b[i].to * 10.0) / 10.0);
      cJSON_AddStringToObject(o, "word", b[i].word);
      cJSON_AddStringToObject(o, "colour", level_colour_name(b[i].colour));
      cJSON_AddItemToArray(a, o);
    }
  }
  return send_json(req, j);
}

static void put_series(httpd_req_t *req, char *buf, const char *name, const int16_t *v, const uint16_t *n, int cnt) {
  int len = snprintf(buf, 32, ",\"%s\":[", name);
  for (int i = 0; i < cnt; i++) {
    len += n[i] ? snprintf(buf + len, 16, "%s%d", i ? "," : "", v[i]) : snprintf(buf + len, 16, "%snull", i ? "," : "");
    if (len > 900) {
      httpd_resp_send_chunk(req, buf, len);
      len = 0;
    }
  }
  buf[len++] = ']';
  httpd_resp_send_chunk(req, buf, len);
}

// GET /api/history?m=temp|rh|co2|pm25|pm10|pm1: hourly mean, min and max for 31 days, oldest
// first, values times `div`; the last hour is the one in progress.
static esp_err_t history_get(httpd_req_t *req) {
  char q[32] = "", key[8] = "";
  httpd_req_get_url_query_str(req, q, sizeof(q));
  httpd_query_key_value(q, "m", key, sizeof(key));
  int m = hist_metric(key);
  if (m < 0) {
    return send_err(req, "400 Bad Request", "m: temp, rh, co2, pm25, pm10 or pm1");
  }
  size_t sz = HIST_HOURS * (3 * sizeof(int16_t) + sizeof(uint16_t));
  uint8_t *mem = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM);
  if (!mem) mem = malloc(sz);
  char *buf = malloc(1024);
  if (!mem || !buf) {
    free(mem);
    free(buf);
    return send_err(req, "500 Internal Server Error", "out of memory");
  }
  int16_t *mean = (int16_t *)mem, *mn = mean + HIST_HOURS, *mx = mn + HIST_HOURS;
  uint16_t *n = (uint16_t *)(mx + HIST_HOURS);
  uint32_t end = 0;
  int cnt = (int)hist_get(m, &end, mean, mn, mx, n);
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  int len = snprintf(buf, 1024, "{\"m\":\"%s\",\"div\":%d,\"step\":3600,\"end\":%lu,\"now\":%lld", key,
                     hist_scale(m), (unsigned long)end * 3600UL, (long long)time(NULL));
  httpd_resp_send_chunk(req, buf, len);
  put_series(req, buf, "mean", mean, n, cnt);
  put_series(req, buf, "min", mn, n, cnt);
  put_series(req, buf, "max", mx, n, cnt);
  httpd_resp_send_chunk(req, "}", 1);
  httpd_resp_send_chunk(req, NULL, 0);
  free(mem);
  free(buf);
  return ESP_OK;
}

// GET /history.csv: every stored hour of every reading, one row an hour, for spreadsheets and
// scripts. The hour's start in local time first (spreadsheets read it as a date), then in UTC.
static esp_err_t history_csv_get(httpd_req_t *req) {
  static const char *const KEYS[HIST_METRICS] = {"temp", "rh", "co2", "pm25", "pm10", "pm1"};
  typedef struct {
    int16_t mean[HIST_HOURS], mn[HIST_HOURS], mx[HIST_HOURS];
    uint16_t n[HIST_HOURS];
    uint32_t end;
    int cnt, scale;
  } series_t;
  series_t *d = heap_caps_calloc(HIST_METRICS, sizeof(series_t), MALLOC_CAP_SPIRAM);
  char *buf = malloc(1024);
  if (!d || !buf) {
    free(d);
    free(buf);
    return send_err(req, "500 Internal Server Error", "out of memory");
  }
  uint32_t end = 0;
  for (int m = 0; m < HIST_METRICS; m++) {
    int k = hist_metric(KEYS[m]);
    d[m].cnt = (int)hist_get(k, &d[m].end, d[m].mean, d[m].mn, d[m].mx, d[m].n);
    d[m].scale = hist_scale(k);
    if (d[m].cnt && d[m].end > end) end = d[m].end;
  }
  time_t now = time(NULL);
  struct tm tm;
  localtime_r(&now, &tm);
  char day[16], disp[72];
  strftime(day, sizeof(day), "%Y-%m-%d", &tm);
  snprintf(disp, sizeof(disp), "attachment; filename=\"cgdn1-history-%s.csv\"", day);
  httpd_resp_set_type(req, "text/csv; charset=utf-8");
  httpd_resp_set_hdr(req, "Content-Disposition", disp);
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  int len = snprintf(buf, 1024, "local_time,utc_time");
  for (int m = 0; m < HIST_METRICS; m++) {
    len += snprintf(buf + len, 1024 - len, ",%s_mean,%s_min,%s_max", KEYS[m], KEYS[m], KEYS[m]);
  }
  len += snprintf(buf + len, 1024 - len, "\r\n");
  esp_err_t err = ESP_OK;
  for (uint32_t hour = end > HIST_HOURS ? end - HIST_HOURS : 0; hour < end && err == ESP_OK; hour++) {
    // each series by its own end: the hour may turn over between two of the reads above
    int at[HIST_METRICS];
    bool any = false;
    for (int m = 0; m < HIST_METRICS; m++) {
      int i = d[m].cnt - (int)(d[m].end - hour);
      at[m] = i >= 0 && i < d[m].cnt && d[m].n[i] ? i : -1;
      if (at[m] >= 0) any = true;
    }
    if (!any) continue;
    time_t t = (time_t)hour * 3600;
    localtime_r(&t, &tm);
    len += strftime(buf + len, 1024 - len, "%Y-%m-%d %H:%M:%S", &tm);
    gmtime_r(&t, &tm);
    len += strftime(buf + len, 1024 - len, ",%Y-%m-%dT%H:%M:%SZ", &tm);
    for (int m = 0; m < HIST_METRICS; m++) {
      int i = at[m];
      if (i < 0) {
        len += snprintf(buf + len, 1024 - len, ",,,");
      } else if (d[m].scale == 1) {
        len += snprintf(buf + len, 1024 - len, ",%d,%d,%d", d[m].mean[i], d[m].mn[i], d[m].mx[i]);
      } else {
        double k = d[m].scale;
        len += snprintf(buf + len, 1024 - len, ",%.1f,%.1f,%.1f", d[m].mean[i] / k, d[m].mn[i] / k, d[m].mx[i] / k);
      }
    }
    len += snprintf(buf + len, 1024 - len, "\r\n");
    if (len > 700) {  // a row is under 200 characters
      err = httpd_resp_send_chunk(req, buf, len);
      len = 0;
    }
  }
  if (err == ESP_OK && len) err = httpd_resp_send_chunk(req, buf, len);
  if (err == ESP_OK) err = httpd_resp_send_chunk(req, NULL, 0);
  free(d);
  free(buf);
  return err;
}

static esp_err_t history_clear_post(httpd_req_t *req) {
  if (!authorized(req)) {
    return ESP_OK;
  }
  hist_clear();
  return send_ok(req, "history cleared");
}

static esp_err_t tasks_get(httpd_req_t *req) {
  UBaseType_t cap = uxTaskGetNumberOfTasks() + 4;
  TaskStatus_t *ts = malloc(cap * sizeof(*ts));
  if (!ts) {
    return send_err(req, "500 Internal Server Error", "out of memory");
  }
  configRUN_TIME_COUNTER_TYPE total = 0;
  UBaseType_t n = uxTaskGetSystemState(ts, cap, &total);

  const snap_t *ref = &s_snap[0];
  if (ref->n && total - ref->total < WINDOW_MIN_US) {
    ref = &s_snap[1];
  }
  static const snap_t empty;
  if (!ref->n) {
    ref = &empty;  // since boot
  }
  bool since_boot = ref == &empty;
  configRUN_TIME_COUNTER_TYPE span = total - ref->total;
  // The counter runs per core; a fully busy chip accumulates 2 x wall time.
  double denom = (double)span * portNUM_PROCESSORS;

  cJSON *j = cJSON_CreateObject();
  cJSON_AddNumberToObject(j, "window_s", round((double)span / 1e5) / 10.0);
  cJSON_AddBoolToObject(j, "since_boot", since_boot);
  cJSON_AddNumberToObject(j, "cores", portNUM_PROCESSORS);
  cJSON *arr = cJSON_AddArrayToObject(j, "tasks");
  for (UBaseType_t i = 0; i < n; i++) {
    cJSON *t = cJSON_CreateObject();
    cJSON_AddStringToObject(t, "name", ts[i].pcTaskName);
    cJSON_AddStringToObject(t, "state", task_state(ts[i].eCurrentState));
    cJSON_AddNumberToObject(t, "prio", ts[i].uxCurrentPriority);
    if (ts[i].xCoreID == tskNO_AFFINITY) {
      cJSON_AddNullToObject(t, "core");
    } else {
      cJSON_AddNumberToObject(t, "core", ts[i].xCoreID);
    }
    // On ESP-IDF a stack word is a byte, so the high-water mark is in bytes.
    cJSON_AddNumberToObject(t, "stack_free", ts[i].usStackHighWaterMark);
    cJSON_AddBoolToObject(t, "stack_psram", esp_ptr_external_ram(ts[i].pxStackBase));
    configRUN_TIME_COUNTER_TYPE used = ts[i].ulRunTimeCounter - snap_run(ref, ts[i].xTaskNumber);
    cJSON_AddNumberToObject(t, "cpu", denom > 0 ? round(used * 1000.0 / denom) / 10.0 : 0);
    cJSON_AddItemToArray(arr, t);
  }

  // Shift the snapshots only once the newer one is a second old.
  if (!s_snap[0].n || total - s_snap[0].total >= WINDOW_MIN_US) {
    s_snap[1] = s_snap[0];
    snap_t *sn = &s_snap[0];
    sn->n = 0;
    sn->total = total;
    for (UBaseType_t i = 0; i < n && i < TASKS_MAX; i++) {
      sn->t[sn->n].num = ts[i].xTaskNumber;
      sn->t[sn->n].run = ts[i].ulRunTimeCounter;
      sn->n++;
    }
  }
  free(ts);

  cJSON *h = cJSON_AddObjectToObject(j, "heap");
  cJSON_AddNumberToObject(h, "internal_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  cJSON_AddNumberToObject(h, "internal_min", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));  // sum of per-region lows
  cJSON_AddNumberToObject(h, "internal_low", memwatch_low());  // the lowest level really reached
  uint32_t fwd_flash, fwd_radio;
  psram_forwarded(&fwd_flash, &fwd_radio);
  cJSON_AddNumberToObject(h, "fwd_flash", fwd_flash);  // calls PSRAM-stack tasks handed to flashq
  cJSON_AddNumberToObject(h, "fwd_radio", fwd_radio);  // ... and to radioq
  cJSON_AddNumberToObject(h, "internal_largest", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  cJSON_AddNumberToObject(h, "psram_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  cJSON_AddNumberToObject(h, "psram_min", heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
  {
    uint32_t pid = 0, phys = 0;
    esp_psram_cgdn1_info(&pid, &phys);
    char ids[12];
    snprintf(ids, sizeof ids, "%08" PRIx32, pid);
    cJSON_AddStringToObject(h, "psram_id", ids);
    cJSON_AddNumberToObject(h, "psram_phys", phys);
    cJSON_AddNumberToObject(h, "psram_heap", heap_caps_get_total_size(MALLOC_CAP_SPIRAM));  // the mapped part
  }
  {
    memwatch_event_t ev[MEMWATCH_EVENTS];
    int k = memwatch_events(ev, MEMWATCH_EVENTS);
    cJSON *lows = cJSON_AddArrayToObject(h, "lows");  // each new internal low under 20 KB
    for (int i = 0; i < k; i++) {
      cJSON *e = cJSON_CreateObject();
      cJSON_AddNumberToObject(e, "uptime_s", ev[i].uptime_s);
      cJSON_AddNumberToObject(e, "free", ev[i].free);
      cJSON_AddNumberToObject(e, "size", ev[i].size);
      cJSON_AddNumberToObject(e, "caps", ev[i].caps);
      cJSON_AddStringToObject(e, "task", ev[i].task);
      cJSON_AddItemToArray(lows, e);
    }
  }
  return send_json(req, j);
}

// --------------------------------------------------------------------- config

// A host name we can use as "<name>.local" and in DHCP: 1-32 of a-z, 0-9, "-" not at the ends.
// Empty = the default airmonitor-<suffix>.
static bool host_ok(const char *s) {
  size_t n = strlen(s);
  if (n == 0) return true;
  if (n > 32 || s[0] == '-' || s[n - 1] == '-') return false;
  for (size_t i = 0; i < n; i++) {
    if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '-')) return false;
  }
  return true;
}

static esp_err_t config_get(httpd_req_t *req) {
  if (!authorized(req)) {
    return ESP_OK;
  }
  const settings_t *c = settings();
  cJSON *j = cJSON_CreateObject();
  cJSON_AddStringToObject(j, "name", c->name);
  cJSON_AddStringToObject(j, "ssid", c->ssid);
  cJSON_AddStringToObject(j, "host", c->host);
  cJSON_AddBoolToObject(j, "has_pass", c->pass[0] != 0);
  cJSON_AddBoolToObject(j, "has_admin_pass", c->admin_pass[0] != 0);
  cJSON_AddNumberToObject(j, "temp_offset", c->temp_offset);
  cJSON_AddNumberToObject(j, "rh_offset", c->rh_offset);
  cJSON_AddNumberToObject(j, "co2_offset", c->co2_offset);
  cJSON_AddBoolToObject(j, "pm25_cal", c->pm25_cal);
  cJSON_AddBoolToObject(j, "temp_f", c->temp_f);
  cJSON_AddBoolToObject(j, "led_on", c->led_on);
  cJSON_AddNumberToObject(j, "led_level", c->led_level);
  cJSON_AddNumberToObject(j, "contrast", c->contrast);
  cJSON_AddNumberToObject(j, "digit_font", c->digit_font);
  cJSON_AddBoolToObject(j, "co2_asc", c->co2_asc);
  cJSON_AddBoolToObject(j, "saver_on", c->saver_on);
  cJSON_AddNumberToObject(j, "screensaver_s", c->screensaver_s);
  cJSON_AddNumberToObject(j, "saver_style", c->saver_style);
  cJSON_AddNumberToObject(j, "display_off_s", c->display_off_s);
  cJSON_AddBoolToObject(j, "homekit", c->homekit);
  cJSON_AddBoolToObject(j, "hk_mfi", c->hk_mfi);
  cJSON_AddBoolToObject(j, "battery_saver", c->battery_saver);
  cJSON_AddBoolToObject(j, "cpu_saver", c->cpu_saver);
  cJSON_AddNumberToObject(j, "pm_interval_s", c->pm_interval_s);
  cJSON_AddBoolToObject(j, "weather_on", c->weather_on);
  cJSON_AddNumberToObject(j, "weather_lat", c->wx_lat);
  cJSON_AddNumberToObject(j, "weather_lon", c->wx_lon);
  cJSON_AddStringToObject(j, "weather_place", c->wx_place);
  cJSON_AddStringToObject(j, "tz", c->tz);
  cJSON_AddStringToObject(j, "tz_name", c->tz_name);
  cJSON_AddBoolToObject(j, "night_on", c->night_on);
  cJSON_AddNumberToObject(j, "night_from", c->night_from);
  cJSON_AddNumberToObject(j, "night_to", c->night_to);
  cJSON_AddNumberToObject(j, "night_mode", c->night_mode);
  cJSON_AddBoolToObject(j, "night_led_off", c->night_led_off);
  cJSON_AddNumberToObject(j, "pm_std", c->pm_std);
  cJSON_AddBoolToObject(j, "co2_alert_on", c->co2_alert_on);
  cJSON_AddNumberToObject(j, "co2_alert_ppm", c->co2_alert_ppm);
  cJSON_AddBoolToObject(j, "clock_page", c->clock_page);
  cJSON_AddNumberToObject(j, "tile_big", c->tile_big);
  cJSON_AddNumberToObject(j, "oled_mhz", c->oled_mhz);
  cJSON_AddBoolToObject(j, "clock_24h", c->clock_24h);
  cJSON_AddBoolToObject(j, "rotate_on", c->rotate_on);
  cJSON_AddNumberToObject(j, "rotate_s", c->rotate_s);
  cJSON_AddBoolToObject(j, "bt_proxy", c->bt_proxy);
  cJSON_AddBoolToObject(j, "upd_auto", c->upd_auto);
  cJSON_AddBoolToObject(j, "bt_active", c->bt_active);
  cJSON_AddBoolToObject(j, "bt_battery", c->bt_battery);
  cJSON_AddNumberToObject(j, "power_off_s", c->power_off_s);
  cJSON_AddBoolToObject(j, "mqtt_on", c->mqtt_on);
  cJSON_AddStringToObject(j, "mqtt_uri", c->mqtt_uri);
  cJSON_AddStringToObject(j, "mqtt_user", c->mqtt_user);
  cJSON_AddBoolToObject(j, "has_mqtt_pass", c->mqtt_pass[0] != 0);
  cJSON_AddStringToObject(j, "mqtt_topic", c->mqtt_topic);
  cJSON_AddBoolToObject(j, "mqtt_ha", c->mqtt_ha);
  cJSON_AddNumberToObject(j, "mqtt_interval_s", c->mqtt_interval_s);
  return send_json(req, j);
}

static int read_body(httpd_req_t *req, char *buf, size_t len) {
  if (req->content_len >= len) {
    return -1;
  }
  int got = 0;
  while (got < (int)req->content_len) {
    int r = httpd_req_recv(req, buf + got, req->content_len - got);
    if (r <= 0) {
      return -1;
    }
    got += r;
  }
  buf[got] = 0;
  return got;
}

static double clampd(double v, double lo, double hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

static esp_err_t config_post(httpd_req_t *req) {
  if (!authorized(req)) {
    return ESP_OK;
  }
  char *body = malloc(BODY_MAX);
  if (!body || read_body(req, body, BODY_MAX) < 0) {
    free(body);
    return send_err(req, "400 Bad Request", "body too large or unreadable");
  }
  cJSON *j = cJSON_Parse(body);
  free(body);
  if (!cJSON_IsObject(j)) {
    cJSON_Delete(j);
    return send_err(req, "400 Bad Request", "expected a JSON object");
  }
  settings_t *c = settings();
  bool net_changed = false, restart = false, asc_changed = false;
  cJSON *v;
#define STR(key, field)                                                       \
  if ((v = cJSON_GetObjectItem(j, key)) && cJSON_IsString(v)) {               \
    strlcpy(c->field, v->valuestring, sizeof(c->field));                      \
  }
#define NUM(key, field, lo, hi, type)                                         \
  if ((v = cJSON_GetObjectItem(j, key)) && cJSON_IsNumber(v)) {               \
    c->field = (type)clampd(v->valuedouble, lo, hi);                          \
  }
#define BOOL(key, field)                                                      \
  if ((v = cJSON_GetObjectItem(j, key)) && cJSON_IsBool(v)) {                 \
    c->field = cJSON_IsTrue(v);                                               \
  }
  if ((v = cJSON_GetObjectItem(j, "name")) && cJSON_IsString(v) && v->valuestring[0] &&
      strcmp(v->valuestring, c->name)) {
    strlcpy(c->name, v->valuestring, sizeof(c->name));
    restart = true;  // HomeKit and mDNS take the name at start
  }
  if ((v = cJSON_GetObjectItem(j, "ssid")) && cJSON_IsString(v) && strcmp(v->valuestring, c->ssid)) {
    strlcpy(c->ssid, v->valuestring, sizeof(c->ssid));
    net_changed = true;
  }
  if ((v = cJSON_GetObjectItem(j, "pass")) && cJSON_IsString(v)) {  // only sent when changed
    strlcpy(c->pass, v->valuestring, sizeof(c->pass));
    net_changed = true;
  }
  if ((v = cJSON_GetObjectItem(j, "host")) && cJSON_IsString(v) && strcmp(v->valuestring, c->host)) {
    if (!host_ok(v->valuestring)) {
      cJSON_Delete(j);
      return send_err(req, "400 Bad Request", "host name: 1-32 of a-z, 0-9 and \"-\" (not at either end)");
    }
    strlcpy(c->host, v->valuestring, sizeof(c->host));
    restart = true;  // DHCP and mDNS take the name at start
  }
  STR("admin_pass", admin_pass);
  // MQTT: any of these restarts the client (no device restart)
  bool mqtt_changed = false;
#define MQ(x)                                                                 \
  if (cJSON_GetObjectItem(j, x)) mqtt_changed = true;
  MQ("mqtt_on") MQ("mqtt_uri") MQ("mqtt_user") MQ("mqtt_pass") MQ("mqtt_topic") MQ("mqtt_ha") MQ("mqtt_interval_s")
#undef MQ
  BOOL("mqtt_on", mqtt_on);
  STR("mqtt_uri", mqtt_uri);
  STR("mqtt_user", mqtt_user);
  STR("mqtt_pass", mqtt_pass);
  STR("mqtt_topic", mqtt_topic);
  BOOL("mqtt_ha", mqtt_ha);
  NUM("mqtt_interval_s", mqtt_interval_s, 5, 3600, uint16_t);
  NUM("temp_offset", temp_offset, -20, 20, float);
  NUM("rh_offset", rh_offset, -50, 50, float);
  NUM("co2_offset", co2_offset, -2000, 2000, int16_t);
  BOOL("pm25_cal", pm25_cal);
  BOOL("temp_f", temp_f);
  BOOL("led_on", led_on);
  NUM("led_level", led_level, 1, 100, uint8_t);
  NUM("contrast", contrast, 1, 255, uint8_t);
  NUM("digit_font", digit_font, 0, 4, uint8_t);  // 0 stock, 1..DIGIT_FONT_COUNT (stockui)
  if ((v = cJSON_GetObjectItem(j, "co2_asc")) && cJSON_IsBool(v) && cJSON_IsTrue(v) != c->co2_asc) {
    c->co2_asc = cJSON_IsTrue(v);
    asc_changed = true;
  }
  BOOL("saver_on", saver_on);
  NUM("screensaver_s", screensaver_s, 0, 65535, uint16_t);
  NUM("saver_style", saver_style, 0, SAVER_STYLES - 1, uint8_t);
  if (c->saver_style == SAVER_REMOVED) c->saver_style = 0;
  NUM("display_off_s", display_off_s, 0, 65535, uint16_t);
  BOOL("battery_saver", battery_saver);
  BOOL("cpu_saver", cpu_saver);
  NUM("pm_interval_s", pm_interval_s, 0, 65535, uint16_t);
  NUM("power_off_s", power_off_s, 0, 65535, uint16_t);
  bool wx_changed = cJSON_GetObjectItem(j, "weather_on") || cJSON_GetObjectItem(j, "weather_lat") ||
                    cJSON_GetObjectItem(j, "weather_lon") || cJSON_GetObjectItem(j, "weather_place");
  BOOL("weather_on", weather_on);
  NUM("weather_lat", wx_lat, -90, 90, float);
  NUM("weather_lon", wx_lon, -180, 180, float);
  STR("weather_place", wx_place);
  bool tz_changed = cJSON_GetObjectItem(j, "tz") != NULL;
  STR("tz", tz);
  STR("tz_name", tz_name);
  BOOL("night_on", night_on);
  NUM("night_from", night_from, 0, 1439, uint16_t);
  NUM("night_to", night_to, 0, 1439, uint16_t);
  NUM("night_mode", night_mode, 0, 1, uint8_t);
  BOOL("night_led_off", night_led_off);
  BOOL("upd_auto", upd_auto);
  NUM("pm_std", pm_std, 0, 2, uint8_t);
  BOOL("co2_alert_on", co2_alert_on);
  NUM("co2_alert_ppm", co2_alert_ppm, 500, 5000, uint16_t);
  BOOL("clock_page", clock_page);
  NUM("tile_big", tile_big, 0, 4, uint8_t);
  NUM("oled_mhz", oled_mhz, 0, 10, uint8_t);
  BOOL("clock_24h", clock_24h);
  BOOL("rotate_on", rotate_on);
  NUM("rotate_s", rotate_s, 3, 3600, uint16_t);
  bool bt_changed = false;
  if ((v = cJSON_GetObjectItem(j, "bt_active")) && cJSON_IsBool(v) && cJSON_IsTrue(v) != c->bt_active) {
    c->bt_active = cJSON_IsTrue(v);
    bt_changed = true;
  }
  if ((v = cJSON_GetObjectItem(j, "bt_battery")) && cJSON_IsBool(v) && cJSON_IsTrue(v) != c->bt_battery) {
    c->bt_battery = cJSON_IsTrue(v);
    bt_changed = true;
  }
  if ((v = cJSON_GetObjectItem(j, "bt_proxy")) && cJSON_IsBool(v) && cJSON_IsTrue(v) != c->bt_proxy) {
    c->bt_proxy = cJSON_IsTrue(v);  // the controller's memory is only reserved at start
    restart = true;
  }
  if ((v = cJSON_GetObjectItem(j, "homekit")) && cJSON_IsBool(v) && cJSON_IsTrue(v) != c->homekit) {
    c->homekit = cJSON_IsTrue(v);
    restart = true;
  }
  if ((v = cJSON_GetObjectItem(j, "hk_mfi")) && cJSON_IsBool(v) && cJSON_IsTrue(v) != c->hk_mfi) {
    c->hk_mfi = cJSON_IsTrue(v);
    restart = true;
  }
  cJSON_Delete(j);
  esp_err_t err = settings_save();
  if (err != ESP_OK) {
    return send_err(req, "500 Internal Server Error", esp_err_to_name(err));
  }
  if (asc_changed) {
    sensors_set_asc(c->co2_asc);
  }
  if (mqtt_changed) {
    mq_apply();
  }
  if (wx_changed) {
    weather_refresh();
  }
  if (tz_changed) {
    settings_apply_tz();
  }
  levels_set_pm_standard(c->pm_std);
  if (bt_changed) {
    btproxy_apply();
  }
  if (net_changed && !restart) {
    net_reconnect();
  }
  if (restart) {
    restart_soon();
    return send_ok(req, "saved, restarting");
  }
  return send_ok(req, net_changed ? "saved, reconnecting Wi-Fi" : "saved");
}

static esp_err_t scan_get(httpd_req_t *req) {
  if (!authorized(req)) {
    return ESP_OK;
  }
  char *buf = malloc(3072);
  if (!buf) {
    return send_err(req, "500 Internal Server Error", "no memory");
  }
  esp_err_t err = net_scan_json(buf, 3072);
  if (err != ESP_OK) {
    free(buf);
    return send_err(req, "503 Service Unavailable", esp_err_to_name(err));
  }
  httpd_resp_set_type(req, "application/json");
  httpd_resp_sendstr(req, buf);
  free(buf);
  return ESP_OK;
}

// --------------------------------------------------------------------- actions

static esp_err_t reboot_post(httpd_req_t *req) {
  if (!authorized(req)) {
    return ESP_OK;
  }
  restart_soon();
  return send_ok(req, "restarting");
}

static esp_err_t update_check_post(httpd_req_t *req) {
  if (!authorized(req)) {
    return ESP_OK;
  }
  update_check_now();
  return send_ok(req, "checking");
}

static esp_err_t update_install_post(httpd_req_t *req) {
  if (!authorized(req)) {
    return ESP_OK;
  }
  if (!update_install()) {
    return send_err(req, "409 Conflict", "no update available");
  }
  return send_ok(req, "installing");
}

static void (*s_saver_now)(void);

extern const uint8_t saver_bin_start[] asm("_binary_saver_previews_bin_start");
extern const uint8_t saver_bin_end[] asm("_binary_saver_previews_bin_end");

static esp_err_t saver_bin_get(httpd_req_t *req) {  // the settings page's screensaver previews
  httpd_resp_set_type(req, "application/octet-stream");
  httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
  return httpd_resp_send(req, (const char *)saver_bin_start, saver_bin_end - saver_bin_start);
}

static esp_err_t saver_post(httpd_req_t *req) {
  if (!authorized(req)) {
    return ESP_OK;
  }
  if (s_saver_now) s_saver_now();
  return send_ok(req, "screensaver on; touch the strip to end it");
}

static esp_err_t hk_reset_post(httpd_req_t *req) {
  if (!authorized(req)) {
    return ESP_OK;
  }
  hk_reset_pairings();
  return send_ok(req, "HomeKit pairings removed; the accessory restarts");
}

static esp_err_t co2_cal_post(httpd_req_t *req) {
  if (!authorized(req)) {
    return ESP_OK;
  }
  char q[32], val[8];
  int ppm = 420;
  if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
      httpd_query_key_value(q, "ppm", val, sizeof(val)) == ESP_OK) {
    ppm = atoi(val);
  }
  if (ppm < 400 || ppm > 2000) {
    return send_err(req, "400 Bad Request", "ppm must be 400..2000");
  }
  esp_err_t err = sensors_force_calibration((uint16_t)ppm);
  return err == ESP_OK ? send_ok(req, "CO2 sensor calibrated")
                       : send_err(req, "500 Internal Server Error", "calibration failed (run 3 min in fresh air first)");
}

// The image goes to the other OTA slot (on a converted unit that is where the previous
// firmware, e.g. stock, sat). esp_ota_end() checks the image before it is made bootable.
// Images this device may install: our firmware, and the flash reader (backup). Anything else
// (another product's ESP32 app) would boot with the wrong pins and partitions and, with no
// rollback in the stock bootloader, could need the case opened. ?force=1 overrides.
static bool ota_project_allowed(const char *name) {
  return strcmp(name, "cgdn1") == 0 || strcmp(name, "cgdn1_reader") == 0;
}

// A stalled client must not hold the server (it runs one request at a time): give up after
// this many receive timeouts in a row (recv_wait_timeout each).
#define OTA_MAX_STALLS 3

static void (*s_ota_progress)(int pct);  // the screen's update bar; -1 = ended, nothing installed

static void ota_progress(int pct) {
  if (s_ota_progress) s_ota_progress(pct);
}

typedef struct {
  httpd_req_t *req;
  bool forced, stalled;
} ota_up_t;

static int ota_read(void *ctx, void *buf, size_t max) {
  ota_up_t *u = ctx;
  for (int stalls = 0;;) {
    int n = httpd_req_recv(u->req, buf, max);
    if (n == HTTPD_SOCK_ERR_TIMEOUT && ++stalls < OTA_MAX_STALLS) continue;
    u->stalled = n == HTTPD_SOCK_ERR_TIMEOUT;
    return n;
  }
}

static bool ota_accept(const esp_app_desc_t *d, void *ctx, char *why, size_t n) {
  ota_up_t *u = ctx;
  if (u->forced || ota_project_allowed(d->project_name)) return true;
  snprintf(why, n, "image is \"%.32s\", not firmware for this device (add ?force=1 to override)", d->project_name);
  return false;
}

static void ota_progress_log(int pct) {
  static int last = -1;
  if (pct >= 0 && pct / 10 != last / 10) ESP_LOGI(TAG, "OTA %d %%", pct);
  last = pct;
  ota_progress(pct);
}

static esp_err_t ota_post(httpd_req_t *req) {
  if (!authorized(req)) {
    return ESP_OK;
  }
  char q[32] = "", force[4] = "";
  bool forced = httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
                httpd_query_key_value(q, "force", force, sizeof(force)) == ESP_OK && strcmp(force, "1") == 0;
  const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
  if (!part) {
    return send_err(req, "500 Internal Server Error", "no OTA partition");
  }
  if (req->content_len < 1024 || req->content_len > part->size) {
    return send_err(req, "400 Bad Request", "image size out of range");
  }
  ESP_LOGI(TAG, "OTA: %u bytes -> %s @0x%lx", (unsigned)req->content_len, part->label, (unsigned long)part->address);
  ota_up_t up = {.req = req, .forced = forced};
  fwota_src_t src = {.read = ota_read, .read_ctx = &up, .in_len = req->content_len, .accept = ota_accept,
                     .accept_ctx = &up, .progress = ota_progress_log};
  char why[128];
  esp_err_t err = fwota_install(part, &src, why, sizeof(why));
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "OTA aborted: %s", why);
    if (err == ESP_FAIL && up.stalled) snprintf(why, sizeof(why), "upload stalled");
    bool client_fault = err == ESP_ERR_OTA_VALIDATE_FAILED || err == ESP_ERR_NOT_SUPPORTED || err == ESP_ERR_INVALID_SIZE;
    return send_err(req, client_fault ? "400 Bad Request" : "500 Internal Server Error", why);
  }
  esp_app_desc_t desc;
  char msg[160];
  if (esp_ota_get_partition_description(part, &desc) == ESP_OK) {
    snprintf(msg, sizeof(msg), "installed %s %s in %s, restarting", desc.project_name, desc.version, part->label);
  } else {
    snprintf(msg, sizeof(msg), "installed in %s, restarting", part->label);
  }
  ESP_LOGI(TAG, "%s", msg);
  restart_soon();
  return send_ok(req, msg);
}

// --------------------------------------------------------------------- start

void web_start(void (*ota_progress_cb)(int pct), void (*saver_cb)(void)) {
  s_ota_progress = ota_progress_cb;
  s_saver_now = saver_cb;
  httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
  cfg.server_port = 80;
  cfg.ctrl_port = 32768;
  cfg.max_open_sockets = 4;
  cfg.max_uri_handlers = 20;
  cfg.stack_size = 7168;  // PSRAM stack; a gzipped update unpacks in this task
  cfg.lru_purge_enable = true;
  cfg.recv_wait_timeout = 10;
  httpd_handle_t s;
  if (httpd_start(&s, &cfg) != ESP_OK) {
    ESP_LOGE(TAG, "http server failed to start");
    return;
  }
  const httpd_uri_t uris[] = {
      {.uri = "/", .method = HTTP_GET, .handler = page_get},
      {.uri = "/api/state", .method = HTTP_GET, .handler = state_get},
      {.uri = "/api/tasks", .method = HTTP_GET, .handler = tasks_get},
      {.uri = "/api/log", .method = HTTP_GET, .handler = log_get},
      {.uri = "/api/config", .method = HTTP_GET, .handler = config_get},
      {.uri = "/api/config", .method = HTTP_POST, .handler = config_post},
      {.uri = "/api/scan", .method = HTTP_GET, .handler = scan_get},
      {.uri = "/api/ota", .method = HTTP_POST, .handler = ota_post},
      {.uri = "/api/reboot", .method = HTTP_POST, .handler = reboot_post},
      {.uri = "/api/update/check", .method = HTTP_POST, .handler = update_check_post},
      {.uri = "/api/update/install", .method = HTTP_POST, .handler = update_install_post},
      {.uri = "/api/saver", .method = HTTP_POST, .handler = saver_post},
      {.uri = "/saver.bin", .method = HTTP_GET, .handler = saver_bin_get},
      {.uri = "/api/homekit/reset", .method = HTTP_POST, .handler = hk_reset_post},
      {.uri = "/api/co2/calibrate", .method = HTTP_POST, .handler = co2_cal_post},
      {.uri = "/api/levels", .method = HTTP_GET, .handler = levels_get},
      {.uri = "/api/history", .method = HTTP_GET, .handler = history_get},
      {.uri = "/history.csv", .method = HTTP_GET, .handler = history_csv_get},
      {.uri = "/api/history/clear", .method = HTTP_POST, .handler = history_clear_post},
  };
  for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
    httpd_register_uri_handler(s, &uris[i]);
  }
  httpd_register_err_handler(s, HTTPD_404_NOT_FOUND, not_found);
  ESP_LOGI(TAG, "config page on port 80");
}
