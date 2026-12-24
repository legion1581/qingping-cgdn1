#include "mq.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "memwatch.h"
#include "mqtt_client.h"
#include "net.h"
#include "sensors.h"
#include "settings.h"

static const char *TAG = "mq";

static esp_mqtt_client_handle_t s_cli;
static SemaphoreHandle_t s_kick;
static volatile bool s_reconf = true, s_connected, s_announce;
static char s_base[80], s_uid[20], s_status_topic[96], s_state_topic[96];

static void kick(void) {
  if (s_kick) xSemaphoreGive(s_kick);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
  switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
      ESP_LOGI(TAG, "connected, base topic %s", s_base);
      s_connected = true;
      s_announce = true;  // status, discovery and state, from our task
      kick();
      break;
    case MQTT_EVENT_DISCONNECTED:
      if (s_connected) ESP_LOGW(TAG, "disconnected");
      s_connected = false;
      break;
    case MQTT_EVENT_ERROR: {
      esp_mqtt_event_handle_t e = data;
      if (e->error_handle && e->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
        ESP_LOGW(TAG, "broker refused the connection (code %d)", e->error_handle->connect_return_code);
      }
      break;
    }
    default:
      break;
  }
}

// One Home Assistant discovery message. `cls` / `unit` may be NULL.
static void discover(const char *comp, const char *key, const char *name, const char *cls, const char *unit,
                     const char *tpl, bool diag) {
  cJSON *j = cJSON_CreateObject();
  char b[96];
  cJSON_AddStringToObject(j, "name", name);
  snprintf(b, sizeof(b), "%s_%s", s_uid, key);
  cJSON_AddStringToObject(j, "unique_id", b);
  cJSON_AddStringToObject(j, "object_id", b);
  cJSON_AddStringToObject(j, "state_topic", s_state_topic);
  cJSON_AddStringToObject(j, "value_template", tpl);
  cJSON_AddStringToObject(j, "availability_topic", s_status_topic);
  if (cls) cJSON_AddStringToObject(j, "device_class", cls);
  if (unit) cJSON_AddStringToObject(j, "unit_of_measurement", unit);
  if (!strcmp(comp, "sensor")) cJSON_AddStringToObject(j, "state_class", "measurement");
  if (diag) cJSON_AddStringToObject(j, "entity_category", "diagnostic");
  cJSON *d = cJSON_AddObjectToObject(j, "device");
  cJSON_AddItemToObject(d, "identifiers", cJSON_CreateStringArray((const char *[]){s_uid}, 1));
  {  // the Wi-Fi MAC: Home Assistant puts the Bluetooth proxy (ESPHome) on the same device
    uint8_t m[6];
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    char mac[18];
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    cJSON *conn = cJSON_AddArrayToObject(d, "connections");
    cJSON_AddItemToArray(conn, cJSON_CreateStringArray((const char *[]){"mac", mac}, 2));
  }
  cJSON_AddStringToObject(d, "name", settings()->name);
  cJSON_AddStringToObject(d, "manufacturer", "Qingping");
  cJSON_AddStringToObject(d, "model", "Air Monitor Lite (CGDN1)");
  cJSON_AddStringToObject(d, "sw_version", esp_app_get_description()->version);
  net_status_t n;
  net_status(&n);
  snprintf(b, sizeof(b), "http://%s.local/", n.host);
  cJSON_AddStringToObject(d, "configuration_url", b);
  char *s = cJSON_PrintUnformatted(j);
  cJSON_Delete(j);
  if (s) {
    char topic[128];
    snprintf(topic, sizeof(topic), "homeassistant/%s/%s/%s/config", comp, s_uid, key);
    esp_mqtt_client_publish(s_cli, topic, s, 0, 1, 1);
    cJSON_free(s);
  }
}

static void announce(void) {
  esp_mqtt_client_publish(s_cli, s_status_topic, "online", 0, 1, 1);
  if (!settings()->mqtt_ha) return;
  discover("sensor", "temperature", "Temperature", "temperature", "°C", "{{ value_json.temperature }}", false);
  discover("sensor", "humidity", "Humidity", "humidity", "%", "{{ value_json.humidity }}", false);
  discover("sensor", "co2", "CO2", "carbon_dioxide", "ppm", "{{ value_json.co2 }}", false);
  discover("sensor", "pm25", "PM2.5", "pm25", "µg/m³", "{{ value_json.pm25 }}", false);
  discover("sensor", "pm10", "PM10", "pm10", "µg/m³", "{{ value_json.pm10 }}", false);
  discover("sensor", "pm1", "PM1", "pm1", "µg/m³", "{{ value_json.pm1 }}", false);
  discover("sensor", "battery", "Battery", "battery", "%", "{{ value_json.battery }}", false);
  discover("binary_sensor", "charging", "Charging", "battery_charging", NULL,
           "{{ 'ON' if value_json.charging else 'OFF' }}", false);
  discover("binary_sensor", "co2_alert", "CO2 alert", "problem", NULL,
           "{{ 'ON' if value_json.co2_alert else 'OFF' }}", false);
  discover("sensor", "rssi", "Wi-Fi signal", "signal_strength", "dBm", "{{ value_json.rssi }}", true);
}

static void publish_state(void) {
  sensors_t d;
  sensors_get(&d);
  cJSON *j = cJSON_CreateObject();
  if (d.th_ok) {
    cJSON_AddNumberToObject(j, "temperature", roundf(d.temp * 10) / 10);
    cJSON_AddNumberToObject(j, "humidity", roundf(d.rh));
  }
  if (d.co2_ok) {
    cJSON_AddNumberToObject(j, "co2", d.co2);
    cJSON_AddBoolToObject(j, "co2_alert", d.co2_alert);
  }
  if (d.pm_ok) {
    cJSON_AddNumberToObject(j, "pm1", d.pm1);
    cJSON_AddNumberToObject(j, "pm25", d.pm25);
    cJSON_AddNumberToObject(j, "pm10", d.pm10);
  }
  if (d.battery_mv) {
    cJSON_AddNumberToObject(j, "battery", d.battery_pct);
    cJSON_AddBoolToObject(j, "charging", d.charging);
    cJSON_AddBoolToObject(j, "usb", d.usb);
  }
  net_status_t ns;
  net_status(&ns);
  if (ns.rssi) cJSON_AddNumberToObject(j, "rssi", ns.rssi);
  char *s = cJSON_PrintUnformatted(j);
  cJSON_Delete(j);
  if (s) {
    esp_mqtt_client_publish(s_cli, s_state_topic, s, 0, 0, 1);
    cJSON_free(s);
  }
}

static void stop_client(void) {
  if (!s_cli) return;
  if (s_connected) esp_mqtt_client_publish(s_cli, s_status_topic, "offline", 0, 1, 1);
  esp_mqtt_client_stop(s_cli);
  esp_mqtt_client_destroy(s_cli);
  s_cli = NULL;
  s_connected = false;
}

static void start_client(void) {
  const settings_t *c = settings();
  net_status_t n;
  net_status(&n);
  if (c->mqtt_topic[0]) {
    strlcpy(s_base, c->mqtt_topic, sizeof(s_base));
    size_t l = strlen(s_base);
    while (l && s_base[l - 1] == '/') s_base[--l] = 0;
  } else {
    snprintf(s_base, sizeof(s_base), "qingping/%s", n.host);
  }
  snprintf(s_status_topic, sizeof(s_status_topic), "%s/status", s_base);
  snprintf(s_state_topic, sizeof(s_state_topic), "%s/state", s_base);
  esp_mqtt_client_config_t cfg = {
      .broker.address.uri = c->mqtt_uri,
      .credentials.username = c->mqtt_user[0] ? c->mqtt_user : NULL,
      .credentials.authentication.password = c->mqtt_pass[0] ? c->mqtt_pass : NULL,
      .credentials.client_id = s_uid,
      .session.last_will = {.topic = s_status_topic, .msg = "offline", .qos = 1, .retain = 1},
      .session.keepalive = 60,
      .network.reconnect_timeout_ms = 10000,
      .buffer.size = 1024,
      .task.stack_size = 4096,
  };
  s_cli = esp_mqtt_client_init(&cfg);
  if (!s_cli) {
    ESP_LOGE(TAG, "client init failed (broker URI \"%s\"?)", c->mqtt_uri);
    return;
  }
  esp_mqtt_client_register_event(s_cli, ESP_EVENT_ANY_ID, on_event, NULL);
  esp_mqtt_client_start(s_cli);
  ESP_LOGI(TAG, "connecting to %s", c->mqtt_uri);
}

static void task(void *arg) {
  TickType_t last = 0;
  for (;;) {
    const settings_t *c = settings();
    uint32_t period = (c->mqtt_interval_s ? c->mqtt_interval_s : 30) * 1000;
    xSemaphoreTake(s_kick, pdMS_TO_TICKS(s_reconf ? 2000 : period));
    if (s_reconf) {
      net_status_t n;
      net_status(&n);
      if (!n.sta_up) continue;  // wait for Wi-Fi: esp-mqtt would only spin
      s_reconf = false;
      stop_client();
      if (c->mqtt_on && c->mqtt_uri[0]) start_client();
      last = 0;
      continue;
    }
    if (!s_cli || !s_connected) continue;
    if (s_announce) {
      s_announce = false;
      announce();
      last = 0;
    }
    TickType_t now = xTaskGetTickCount();
    if (!last || now - last >= pdMS_TO_TICKS(period) - pdMS_TO_TICKS(500)) {
      publish_state();
      last = now ? now : 1;
    }
  }
}

void mq_start(void) {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(s_uid, sizeof(s_uid), "cgdn1_%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  s_kick = xSemaphoreCreateBinary();
  task_create_psram(task, "mq", 5120, NULL, 3, NULL);  // no flash or Wi-Fi driver calls
}

void mq_apply(void) {
  s_reconf = true;
  kick();
}

void mq_status(mq_status_t *out) {
  out->on = settings()->mqtt_on && settings()->mqtt_uri[0];
  out->connected = s_connected;
  strlcpy(out->base, out->on ? s_base : "", sizeof(out->base));
}
