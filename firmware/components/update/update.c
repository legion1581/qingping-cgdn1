// Firmware updates from GitHub releases: see update.h.
#include "update.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "memwatch.h"
#include "net.h"
#include "sdkconfig.h"
#include "settings.h"

static const char *TAG = "update";

#define API_URL "https://api.github.com/repos/" CONFIG_CGDN1_UPDATE_REPO "/releases/latest"
#define FIRST_CHECK_S 120
#define CHECK_EVERY_S (24 * 3600)
#define RETRY_S (3600)          // a failed daily check tries again in an hour
#define JSON_MAX (96 * 1024)    // the release's JSON (notes + asset list)
#define BIT_CHECK 1
#define BIT_INSTALL 2

static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;
static update_status_t s_st = {.progress = -1};
static char s_url[512];  // the asset to install
static void (*s_progress_cb)(int pct);

static void set_error(const char *fmt, const char *arg) {
  xSemaphoreTake(s_lock, portMAX_DELAY);
  snprintf(s_st.error, sizeof(s_st.error), fmt, arg ? arg : "");
  xSemaphoreGive(s_lock);
  ESP_LOGW(TAG, "%s", s_st.error);
}

// "v0.2.34" / "0.2.34" -> comparable number; -1 if it does not parse
static long long version_num(const char *v) {
  if (*v == 'v' || *v == 'V') v++;
  long long n = 0;
  for (int part = 0; part < 3; part++) {
    char *end;
    long x = strtol(v, &end, 10);
    if (end == v || x < 0 || x > 99999) return -1;
    n = n * 100000 + x;
    v = end;
    if (part < 2) {
      if (*v != '.') return -1;
      v++;
    }
  }
  return n;
}

static esp_http_client_handle_t client(const char *url, int rx, int tx) {
  esp_http_client_config_t cfg = {
      .url = url,
      .timeout_ms = 15000,
      .buffer_size = rx,
      .buffer_size_tx = tx,
      .crt_bundle_attach = esp_crt_bundle_attach,
      .user_agent = "cgdn1-firmware",
      .keep_alive_enable = false,
  };
  return esp_http_client_init(&cfg);
}

// Opens url and follows redirects (GitHub's download links go to a signed storage URL).
// Returns the HTTP status of the final response, with its headers read; <0 on error.
static int open_following(esp_http_client_handle_t h, int64_t *len) {
  for (int hop = 0; hop < 6; hop++) {
    esp_err_t e = esp_http_client_open(h, 0);
    if (e != ESP_OK) {
      ESP_LOGW(TAG, "open: %s", esp_err_to_name(e));
      return -1;
    }
    *len = esp_http_client_fetch_headers(h);
    int st = esp_http_client_get_status_code(h);
    if (st == 301 || st == 302 || st == 303 || st == 307 || st == 308) {
      char skip[256];
      while (esp_http_client_read(h, skip, sizeof(skip)) > 0) {
      }
      if (esp_http_client_set_redirection(h) != ESP_OK) return -1;
      esp_http_client_close(h);
      continue;
    }
    return st;
  }
  return -1;
}

static void check(void) {
  xSemaphoreTake(s_lock, portMAX_DELAY);
  s_st.checking = true;
  s_st.error[0] = 0;
  xSemaphoreGive(s_lock);
  net_status_t n;
  net_status(&n);
  char *buf = NULL;
  cJSON *j = NULL;
  esp_http_client_handle_t h = NULL;
  if (!n.sta_up) {
    set_error("no Wi-Fi connection%s", NULL);
    goto out;
  }
  buf = heap_caps_malloc(JSON_MAX + 1, MALLOC_CAP_SPIRAM);
  h = client(API_URL, 2048, 1024);
  if (!buf || !h) {
    set_error("out of memory%s", NULL);
    goto out;
  }
  esp_http_client_set_header(h, "Accept", "application/vnd.github+json");
  int64_t len;
  int st = open_following(h, &len);
  if (st != 200) {
    char s[16];
    snprintf(s, sizeof(s), "%d", st);
    set_error(st == 404 ? "no release found (HTTP %s)" : st < 0 ? "could not reach GitHub%s" : "GitHub answered HTTP %s",
              st < 0 ? "" : s);
    goto out;
  }
  int got = 0, r;
  while (got < JSON_MAX && (r = esp_http_client_read(h, buf + got, JSON_MAX - got)) > 0) got += r;
  buf[got] = 0;
  j = cJSON_Parse(buf);
  const cJSON *tag = j ? cJSON_GetObjectItem(j, "tag_name") : NULL;
  if (!cJSON_IsString(tag)) {
    set_error("unexpected answer from GitHub%s", NULL);
    goto out;
  }
  const char *url = NULL;
  const cJSON *assets = cJSON_GetObjectItem(j, "assets"), *a;
  cJSON_ArrayForEach(a, assets) {
    const cJSON *nm = cJSON_GetObjectItem(a, "name"), *u = cJSON_GetObjectItem(a, "browser_download_url");
    size_t l = cJSON_IsString(nm) ? strlen(nm->valuestring) : 0;
    // cgdn1-<version>.bin; not the .ota.bin (stock's CRC trailer, for installing from stock)
    if (l > 10 && !strncmp(nm->valuestring, "cgdn1-", 6) && !strcmp(nm->valuestring + l - 4, ".bin") &&
        (l < 8 || strcmp(nm->valuestring + l - 8, ".ota.bin")) && cJSON_IsString(u)) {
      url = u->valuestring;
      break;
    }
  }
  const char *running = esp_app_get_description()->version;
  long long latest = version_num(tag->valuestring), cur = version_num(running);
  const cJSON *body = cJSON_GetObjectItem(j, "body");
  xSemaphoreTake(s_lock, portMAX_DELAY);
  snprintf(s_st.latest, sizeof(s_st.latest), "%s", tag->valuestring + (tag->valuestring[0] == 'v'));
  snprintf(s_st.notes, sizeof(s_st.notes), "%s", cJSON_IsString(body) ? body->valuestring : "");
  s_st.available = latest > 0 && cur > 0 && latest > cur && url && strlen(url) < sizeof(s_url);
  if (s_st.available) snprintf(s_url, sizeof(s_url), "%s", url);
  s_st.checked_at = time(NULL);
  xSemaphoreGive(s_lock);
  if (!url) set_error("release %s has no firmware file", tag->valuestring);
  ESP_LOGI(TAG, "latest release %s, running %s: %s", tag->valuestring, running,
           s_st.available ? "update available" : "up to date");
out:
  if (j) cJSON_Delete(j);
  if (h) esp_http_client_cleanup(h);
  free(buf);
  xSemaphoreTake(s_lock, portMAX_DELAY);
  s_st.checking = false;
  xSemaphoreGive(s_lock);
}

static void progress(int pct) {
  xSemaphoreTake(s_lock, portMAX_DELAY);
  s_st.progress = pct;
  xSemaphoreGive(s_lock);
  if (s_progress_cb) s_progress_cb(pct);
}

static void install(void) {
  char url[sizeof(s_url)];
  xSemaphoreTake(s_lock, portMAX_DELAY);
  snprintf(url, sizeof(url), "%s", s_url);
  s_st.installing = true;
  s_st.error[0] = 0;
  xSemaphoreGive(s_lock);
  const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
  esp_http_client_handle_t h = client(url, 4096, 2048);
  char *buf = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
  esp_ota_handle_t ota = 0;
  bool begun = false, shown = false;
  if (!part || !h || !buf) {
    set_error("out of memory%s", NULL);
    goto out;
  }
  int64_t len;
  int st = open_following(h, &len);
  if (st != 200 || len < 1024 || len > (int64_t)part->size) {
    char s[24];
    snprintf(s, sizeof(s), "%d, %lld bytes", st, (long long)len);
    set_error("download failed (HTTP %s)", s);
    goto out;
  }
  ESP_LOGI(TAG, "downloading %lld bytes -> %s", (long long)len, part->label);
  int64_t done = 0;
  int last = -1;
  while (done < len) {
    int want = len - done < 4096 ? (int)(len - done) : 4096, got = 0, r = 0;
    while (got < want && (r = esp_http_client_read(h, buf + got, want - got)) > 0) {
      got += r;
      if (begun) break;  // after the header, write whatever arrived
    }
    if (got <= 0) {
      set_error("download interrupted%s", NULL);
      goto out;
    }
    if (!begun) {
      // ESP32 app image: 24-byte header, 8-byte segment header, then esp_app_desc_t
      const esp_app_desc_t *d = (const esp_app_desc_t *)(buf + 32);
      if (got < 32 + (int)sizeof(*d) || (uint8_t)buf[0] != 0xE9 || d->magic_word != ESP_APP_DESC_MAGIC_WORD ||
          strcmp(d->project_name, "cgdn1") != 0) {
        set_error("the release file is not firmware for this device%s", NULL);
        goto out;
      }
      esp_err_t e = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota);
      if (e != ESP_OK) {
        set_error("cannot start the update: %s", esp_err_to_name(e));
        goto out;
      }
      begun = shown = true;
      ESP_LOGI(TAG, "installing %.32s %.32s", d->project_name, d->version);
      progress(0);
    }
    esp_err_t e = esp_ota_write(ota, buf, got);
    if (e != ESP_OK) {
      set_error("write failed: %s", esp_err_to_name(e));
      goto out;
    }
    done += got;
    int pct = (int)(done * 100 / len);
    if (pct != last) {
      last = pct;
      progress(pct);
    }
  }
  esp_err_t e = esp_ota_end(ota);
  begun = false;
  if (e != ESP_OK || (e = esp_ota_set_boot_partition(part)) != ESP_OK) {
    set_error("the downloaded image did not verify: %s", esp_err_to_name(e));
    goto out;
  }
  ESP_LOGI(TAG, "installed in %s, restarting", part->label);
  esp_http_client_cleanup(h);
  free(buf);
  vTaskDelay(pdMS_TO_TICKS(1500));
  esp_restart();
out:
  if (begun) esp_ota_abort(ota);
  if (shown) progress(-1);
  if (h) esp_http_client_cleanup(h);
  free(buf);
  xSemaphoreTake(s_lock, portMAX_DELAY);
  s_st.installing = false;
  s_st.progress = -1;
  xSemaphoreGive(s_lock);
}

static void task(void *arg) {
  (void)arg;
  int64_t next = FIRST_CHECK_S;  // seconds from now to the next automatic check
  for (;;) {
    uint32_t bits = 0;
    xTaskNotifyWait(0, UINT32_MAX, &bits, pdMS_TO_TICKS((uint32_t)next * 1000));
    if (bits & BIT_INSTALL) {
      install();
    } else if (bits & BIT_CHECK) {
      check();
    } else if (settings()->upd_auto) {
      check();
      next = s_st.error[0] ? RETRY_S : CHECK_EVERY_S;
      continue;
    }
    if (next > CHECK_EVERY_S) next = CHECK_EVERY_S;
  }
}

void update_start(void (*progress_cb)(int pct)) {
  s_progress_cb = progress_cb;
  s_lock = xSemaphoreCreateMutex();
  // PSRAM stack: its TLS and flash work go through lwIP/mbedTLS and the flash worker
  task_create_psram(task, "update", 8192, NULL, 2, &s_task);
}

void update_check_now(void) {
  if (s_task && !s_st.checking && !s_st.installing) xTaskNotify(s_task, BIT_CHECK, eSetBits);
}

bool update_install(void) {
  if (!s_task || !s_st.available || s_st.installing || s_st.checking) return false;
  xTaskNotify(s_task, BIT_INSTALL, eSetBits);
  return true;
}

void update_status(update_status_t *out) {
  if (!s_lock) {
    *out = (update_status_t){.progress = -1};
    return;
  }
  xSemaphoreTake(s_lock, portMAX_DELAY);
  *out = s_st;
  xSemaphoreGive(s_lock);
}
