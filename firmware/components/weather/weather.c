#include "weather.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "memwatch.h"
#include "net.h"
#include "settings.h"
#include "weather_icons.h"

static const char *TAG = "weather";

#define PERIOD_S (15 * 60)
#define RETRY_S 60

static SemaphoreHandle_t s_lock, s_kick;
static weather_t s_w;

void weather_get(weather_t *out) {
  if (!s_lock) {
    memset(out, 0, sizeof(*out));
    return;
  }
  xSemaphoreTake(s_lock, portMAX_DELAY);
  *out = s_w;
  xSemaphoreGive(s_lock);
}

void weather_refresh(void) {
  if (!s_kick) return;
  xSemaphoreTake(s_lock, portMAX_DELAY);
  memset(&s_w, 0, sizeof(s_w));  // the location may have changed
  xSemaphoreGive(s_lock);
  xSemaphoreGive(s_kick);
}

const char *weather_text(int code) {
  switch (code) {
    case 0: return "Clear";
    case 1: return "Mainly clear";
    case 2: return "Partly cloudy";
    case 3: return "Overcast";
    case 45: case 48: return "Fog";
    case 51: case 53: case 55: return "Drizzle";
    case 56: case 57: return "Freezing drizzle";
    case 61: return "Light rain";
    case 63: return "Rain";
    case 65: return "Heavy rain";
    case 66: case 67: return "Freezing rain";
    case 71: return "Light snow";
    case 73: return "Snow";
    case 75: return "Heavy snow";
    case 77: return "Snow grains";
    case 80: case 81: return "Showers";
    case 82: return "Heavy showers";
    case 85: case 86: return "Snow showers";
    case 95: return "Thunderstorm";
    case 96: case 99: return "Thunderstorm, hail";
    default: return "Unknown";
  }
}

int weather_icon(int code, bool day) {
  if (code == 0) return day ? WX_SUN : WX_MOON;
  if (code == 1 || code == 2) return day ? WX_PARTLY_DAY : WX_PARTLY_NIGHT;
  if (code == 3) return WX_CLOUD;
  if (code == 45 || code == 48) return WX_FOG;
  if (code >= 51 && code <= 57) return WX_DRIZZLE;
  if ((code >= 61 && code <= 67) || (code >= 80 && code <= 82)) return WX_RAIN;
  if ((code >= 71 && code <= 77) || code == 85 || code == 86) return WX_SNOW;
  if (code >= 95) return WX_THUNDER;
  return WX_CLOUD;
}

static void fail(const char *why) {
  xSemaphoreTake(s_lock, portMAX_DELAY);
  strlcpy(s_w.error, why, sizeof(s_w.error));
  xSemaphoreGive(s_lock);
  ESP_LOGW(TAG, "%s", why);
}

static bool fetch(void) {
  const settings_t *c = settings();
  char url[200];
  snprintf(url, sizeof(url),
           "http://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
           "&current=temperature_2m,relative_humidity_2m,weather_code,is_day,wind_speed_10m",
           (double)c->wx_lat, (double)c->wx_lon);
  esp_http_client_config_t cfg = {.url = url, .timeout_ms = 10000, .buffer_size = 1024};
  esp_http_client_handle_t h = esp_http_client_init(&cfg);
  if (!h) {
    fail("no memory for the request");
    return false;
  }
  char body[1024];
  int n = -1, status = 0;
  if (esp_http_client_open(h, 0) == ESP_OK) {
    esp_http_client_fetch_headers(h);
    status = esp_http_client_get_status_code(h);
    n = esp_http_client_read_response(h, body, sizeof(body) - 1);
  }
  esp_http_client_close(h);
  esp_http_client_cleanup(h);
  if (n <= 0 || status != 200) {
    char why[48];
    snprintf(why, sizeof(why), n < 0 ? "no connection to open-meteo.com" : "open-meteo.com: HTTP %d", status);
    fail(why);
    return false;
  }
  body[n] = 0;
  cJSON *j = cJSON_Parse(body), *cur = cJSON_GetObjectItem(j, "current");
  cJSON *t = cJSON_GetObjectItem(cur, "temperature_2m"), *rh = cJSON_GetObjectItem(cur, "relative_humidity_2m");
  cJSON *code = cJSON_GetObjectItem(cur, "weather_code"), *day = cJSON_GetObjectItem(cur, "is_day");
  cJSON *wind = cJSON_GetObjectItem(cur, "wind_speed_10m");
  bool ok = cJSON_IsNumber(t) && cJSON_IsNumber(code);
  if (ok) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_w.ok = true;
    s_w.temp = (float)t->valuedouble;
    s_w.rh = cJSON_IsNumber(rh) ? rh->valueint : -1;
    s_w.wind = cJSON_IsNumber(wind) ? (float)wind->valuedouble : -1;
    s_w.code = code->valueint;
    s_w.day = !cJSON_IsNumber(day) || day->valueint;
    s_w.updated = time(NULL);
    s_w.error[0] = 0;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "%.1f C, %d %%, %s (%d)%s", t->valuedouble, s_w.rh, weather_text(s_w.code), s_w.code,
             s_w.day ? "" : ", night");
  } else {
    fail("unexpected answer from open-meteo.com");
  }
  cJSON_Delete(j);
  return ok;
}

static void weather_task(void *arg) {
  for (;;) {
    const settings_t *c = settings();
    int wait = PERIOD_S;
    if (c->weather_on && c->wx_place[0]) {
      net_status_t n;
      net_status(&n);
      if (!n.sta_up) {
        wait = RETRY_S;
      } else if (!fetch()) {
        wait = RETRY_S;
      }
    }
    xSemaphoreTake(s_kick, pdMS_TO_TICKS(wait * 1000));
  }
}

void weather_start(void) {
  s_lock = xSemaphoreCreateMutex();
  s_kick = xSemaphoreCreateBinary();
  task_create_psram(weather_task, "weather", 6144, NULL, 2, NULL);  // no flash or Wi-Fi driver calls
}
