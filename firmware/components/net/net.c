#include "memwatch.h"
#include "net.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mdns.h"
#include "settings.h"

static const char *TAG = "net";

#define SETUP_FALLBACK_S 180  // no connection for this long: bring the setup AP up alongside
#define AP_IP "192.168.4.1"

static esp_netif_t *s_sta, *s_ap;
static SemaphoreHandle_t s_lock;
static volatile bool s_up, s_ap_on, s_setup_forced, s_started, s_connecting;
static char s_ip[16];
static volatile uint8_t s_ap_clients;
static volatile int8_t s_rssi;  // refreshed each second by the supervisor (net_status callers stay out of the Wi-Fi driver)
static char s_host[40];
static char s_ap_ssid[33];
static int64_t s_last_up_ms;
static TaskHandle_t s_dns_task;
static TaskHandle_t s_sup_task;  // net_setup_mode() wakes it to apply the mode

// Joining another network from the screen (net_try / net_wps_start): tried with its own
// credentials; saved only once it connects, otherwise the saved network comes back.
#define TRY_MS 25000
#define WPS_MS 120000
static volatile int s_try;  // net_try_t
static volatile bool s_restore;  // the supervisor puts the saved network back
static char s_try_ssid[33], s_try_pass[65];
static int64_t s_try_until;
static volatile int s_try_fails;
static volatile uint16_t s_try_reason;  // last disconnect reason while trying
static int s_backoff_s = 2;
static int64_t s_next_try;

static const char *cur_ssid(void) {
  return s_try == NET_TRY_BUSY ? s_try_ssid : settings()->ssid;
}

static int64_t now_ms(void) {
  return esp_timer_get_time() / 1000;
}

// --------------------------------------------------------------------- captive DNS

// Answers every A query with the access point address, so phones open the setup page.
static void dns_task(void *arg) {
  int s = socket(AF_INET, SOCK_DGRAM, 0);
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY)};
  if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
    ESP_LOGE(TAG, "captive dns: bind failed");
    if (s >= 0) {
      close(s);
    }
    s_dns_task = NULL;
    vTaskDelete(NULL);
  }
  struct timeval tv = {.tv_sec = 1};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  uint8_t buf[512];
  while (s_ap_on) {
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    int n = recvfrom(s, buf, sizeof(buf) - 16, 0, (struct sockaddr *)&from, &fl);
    if (n < 12 || (buf[2] & 0x80)) {
      continue;  // timeout, too short, or a response
    }
    // Skip the question name to its end (QNAME, QTYPE, QCLASS).
    int p = 12;
    while (p < n && buf[p]) {
      p += buf[p] + 1;
    }
    p += 5;
    if (p > n) {
      continue;
    }
    buf[2] = 0x81;  // response, recursion desired
    buf[3] = 0x80;  // recursion available, no error
    buf[6] = 0;     // one answer
    buf[7] = 1;
    buf[8] = buf[9] = buf[10] = buf[11] = 0;
    const uint8_t ans[] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 168, 4, 1};
    memcpy(&buf[p], ans, sizeof(ans));
    sendto(s, buf, p + sizeof(ans), 0, (struct sockaddr *)&from, fl);
  }
  close(s);
  s_dns_task = NULL;
  vTaskDelete(NULL);
}

// --------------------------------------------------------------------- modes

static void apply_mode(void) {
  if (s_try == NET_TRY_WPS) {
    return;  // WPS runs in station mode alone
  }
  bool have_net = cur_ssid()[0] != 0;
  bool want_ap = s_setup_forced || !have_net ||
                 (!s_up && now_ms() - s_last_up_ms > SETUP_FALLBACK_S * 1000LL);
  wifi_mode_t mode = want_ap ? (have_net ? WIFI_MODE_APSTA : WIFI_MODE_AP) : WIFI_MODE_STA;
  wifi_mode_t cur;
  if (esp_wifi_get_mode(&cur) == ESP_OK && cur == mode && s_ap_on == want_ap) {
    return;
  }
  ESP_LOGI(TAG, "mode %s", mode == WIFI_MODE_AP ? "setup AP" : mode == WIFI_MODE_APSTA ? "station + setup AP" : "station");
  esp_wifi_set_mode(mode);
  if (want_ap) {
    wifi_config_t ap = {.ap = {.channel = 1, .max_connection = 2, .authmode = WIFI_AUTH_OPEN}};
    strlcpy((char *)ap.ap.ssid, s_ap_ssid, sizeof(ap.ap.ssid));
    ap.ap.ssid_len = strlen(s_ap_ssid);
    esp_wifi_set_config(WIFI_IF_AP, &ap);
  }
  s_ap_on = want_ap;
  if (want_ap && !s_dns_task) {
    xTaskCreate(dns_task, "captive_dns", 3072, NULL, 3, &s_dns_task);
  }
}

static void set_sta_config(void) {
  const settings_t *c = settings();
  bool t = s_try == NET_TRY_BUSY;
  const char *pass = t ? s_try_pass : c->pass;
  wifi_config_t wc = {0};
  strlcpy((char *)wc.sta.ssid, t ? s_try_ssid : c->ssid, sizeof(wc.sta.ssid));
  strlcpy((char *)wc.sta.password, pass, sizeof(wc.sta.password));
  wc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
  wc.sta.pmf_cfg.capable = true;
  esp_wifi_set_config(WIFI_IF_STA, &wc);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
    if (cur_ssid()[0]) {
      s_connecting = esp_wifi_connect() == ESP_OK;
    }
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    s_connecting = false;
    bool was = s_up;
    s_up = false;
    s_ip[0] = 0;
    uint16_t why = ((const wifi_event_sta_disconnected_t *)data)->reason;
    if (s_try == NET_TRY_BUSY && why != WIFI_REASON_ASSOC_LEAVE) {  // not our own disconnect
      s_try_reason = why;
      s_try_fails++;
      ESP_LOGI(TAG, "joining %s: reason %u", s_try_ssid, s_try_reason);
    }
    if (was) {
      ESP_LOGW(TAG, "disconnected from %s", cur_ssid());
      s_last_up_ms = now_ms();  // the fallback timer counts from losing the network
    }
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_WPS_ER_SUCCESS && s_try == NET_TRY_WPS) {
    // Runs in the event task (internal stack): the driver calls are made here directly.
    const wifi_event_sta_wps_er_success_t *e = data;
    if (e && e->ap_cred_cnt) {
      memcpy(s_try_ssid, e->ap_cred[0].ssid, 32);
      s_try_ssid[32] = 0;
      memcpy(s_try_pass, e->ap_cred[0].passphrase, 64);
      s_try_pass[64] = 0;
    } else {
      wifi_config_t wc;
      esp_wifi_get_config(WIFI_IF_STA, &wc);
      memcpy(s_try_ssid, wc.sta.ssid, 32);
      s_try_ssid[32] = 0;
      memcpy(s_try_pass, wc.sta.password, 64);
      s_try_pass[64] = 0;
    }
    esp_wifi_wps_disable();
    ESP_LOGI(TAG, "wps: got the network %s", s_try_ssid);
    s_try_fails = 0;
    s_try_until = now_ms() + TRY_MS;
    s_try = NET_TRY_BUSY;
    set_sta_config();
    s_connecting = esp_wifi_connect() == ESP_OK;
  } else if (base == WIFI_EVENT && s_try == NET_TRY_WPS &&
             (id == WIFI_EVENT_STA_WPS_ER_FAILED || id == WIFI_EVENT_STA_WPS_ER_TIMEOUT ||
              id == WIFI_EVENT_STA_WPS_ER_PBC_OVERLAP)) {
    esp_wifi_wps_disable();
    s_try_reason = id == WIFI_EVENT_STA_WPS_ER_TIMEOUT ? NET_WPS_TIMEOUT
                   : id == WIFI_EVENT_STA_WPS_ER_PBC_OVERLAP ? NET_WPS_OVERLAP : NET_WPS_FAILED;
    ESP_LOGW(TAG, "wps: %s", id == WIFI_EVENT_STA_WPS_ER_TIMEOUT ? "no router answered" :
                                 id == WIFI_EVENT_STA_WPS_ER_PBC_OVERLAP ? "more than one router" : "failed");
    s_try = NET_TRY_FAIL;
    s_restore = true;
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    const ip_event_got_ip_t *e = data;
    snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
    s_up = true;
    s_connecting = false;
    s_last_up_ms = now_ms();
    ESP_LOGI(TAG, "connected to %s, ip %s", cur_ssid(), s_ip);
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
    s_ap_clients++;
    ESP_LOGI(TAG, "a client joined the setup access point");
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STADISCONNECTED) {
    if (s_ap_clients) s_ap_clients--;
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STOP) {
    s_ap_clients = 0;
  }
}

// Retries the station with a backoff and switches the setup AP on and off.
static void back_to_saved(void) {
  esp_wifi_disconnect();
  s_connecting = false;
  s_up = false;
  s_ip[0] = 0;
  s_last_up_ms = now_ms();
  s_backoff_s = 2;
  s_next_try = 0;
  set_sta_config();
}

static void supervisor_task(void *arg) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_try == NET_TRY_BUSY && s_up) {  // the new network works: keep it
      settings_t *c = settings();
      strlcpy(c->ssid, s_try_ssid, sizeof(c->ssid));
      strlcpy(c->pass, s_try_pass, sizeof(c->pass));
      s_try = NET_TRY_OK;
      settings_save();
      s_setup_forced = false;
      ESP_LOGI(TAG, "saved the network %s", c->ssid);
    } else if (s_try == NET_TRY_BUSY && (now_ms() > s_try_until || s_try_fails >= 3)) {
      ESP_LOGW(TAG, "could not join %s (reason %u): back to %s", s_try_ssid, s_try_reason,
               settings()->ssid[0] ? settings()->ssid : "the setup access point");
      s_try = NET_TRY_FAIL;
      s_restore = true;
    } else if (s_try == NET_TRY_WPS && now_ms() > s_try_until + 5000) {
      esp_wifi_wps_disable();  // the driver's own timeout should have come first
      s_try_reason = NET_WPS_TIMEOUT;
      s_try = NET_TRY_FAIL;
      s_restore = true;
    }
    if (s_restore) {
      s_restore = false;
      back_to_saved();
    }
    if (s_up) {
      s_backoff_s = 2;
    } else if (s_try != NET_TRY_WPS && cur_ssid()[0] && !s_connecting && now_ms() >= s_next_try) {
      s_connecting = esp_wifi_connect() == ESP_OK;  // one attempt at a time
      s_next_try = now_ms() + s_backoff_s * 1000LL;
      s_backoff_s = s_backoff_s < 30 ? s_backoff_s * 2 : 30;
    }
    apply_mode();
    wifi_ap_record_t ap;
    s_rssi = s_up && esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
    xSemaphoreGive(s_lock);
  }
}

// --------------------------------------------------------------------- public

void net_init(void) {
  s_lock = xSemaphoreCreateMutex();
  snprintf(s_ap_ssid, sizeof(s_ap_ssid), "AirMonitor-%s", settings_suffix());
  if (settings()->host[0]) {  // the web page only stores a valid name (a-z, 0-9, inner "-")
    strlcpy(s_host, settings()->host, sizeof(s_host));
  } else {
    snprintf(s_host, sizeof(s_host), "airmonitor-%s", settings_suffix());
  }
  for (char *p = s_host; *p; p++) {
    *p = (char)tolower((unsigned char)*p);
  }
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  s_sta = esp_netif_create_default_wifi_sta();
  s_ap = esp_netif_create_default_wifi_ap();
  esp_netif_set_hostname(s_sta, s_host);
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));
  esp_wifi_set_storage(WIFI_STORAGE_RAM);  // the network lives in our settings, not IDF's keys
  esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
  esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
}

void net_mdns_setup(void) {
  esp_err_t err = mdns_init();  // already done by HomeKit when it runs: that is fine
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    ESP_LOGW(TAG, "mdns: %s", esp_err_to_name(err));
    return;
  }
  mdns_hostname_set(s_host);
  mdns_instance_name_set(settings()->name);
  mdns_service_add(settings()->name, "_http", "_tcp", 80, NULL, 0);
  ESP_LOGI(TAG, "mdns: http://%s.local/", s_host);
}

void net_start(void) {
  s_last_up_ms = now_ms();
  esp_wifi_set_mode(WIFI_MODE_STA);
  set_sta_config();
  apply_mode();
  ESP_ERROR_CHECK(esp_wifi_start());
  esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
  sntp.start = true;
  esp_netif_sntp_init(&sntp);
  s_started = true;
  task_create_psram(supervisor_task, "net_sup", 3584, NULL, 3, &s_sup_task);  // Wi-Fi calls go through radioq
  if (settings()->ssid[0]) {
    ESP_LOGI(TAG, "joining %s", settings()->ssid);
  } else {
    ESP_LOGI(TAG, "no network configured: setup access point %s, http://" AP_IP "/", s_ap_ssid);
  }
}

// Ends a try or WPS (lock held): the saved network comes back.
static void net_try_cancel_locked(void) {
  if (s_try == NET_TRY_WPS) {
    esp_wifi_wps_disable();
  }
  if (s_try == NET_TRY_BUSY || s_try == NET_TRY_WPS) {
    s_try = NET_TRY_IDLE;
    back_to_saved();
    apply_mode();
  }
}

void net_try(const char *ssid, const char *pass) {
  xSemaphoreTake(s_lock, portMAX_DELAY);
  net_try_cancel_locked();
  strlcpy(s_try_ssid, ssid, sizeof(s_try_ssid));
  strlcpy(s_try_pass, pass ? pass : "", sizeof(s_try_pass));
  s_try_fails = 0;
  s_try_reason = 0;
  s_try_until = now_ms() + TRY_MS;
  s_try = NET_TRY_BUSY;
  ESP_LOGI(TAG, "trying %s", s_try_ssid);
  back_to_saved();  // with the try set, this sets the new network
  apply_mode();
  s_connecting = esp_wifi_connect() == ESP_OK;
  xSemaphoreGive(s_lock);
}

esp_err_t net_wps_start(void) {
  xSemaphoreTake(s_lock, portMAX_DELAY);
  net_try_cancel_locked();
  esp_wifi_disconnect();
  s_connecting = false;
  s_up = false;
  s_ip[0] = 0;
  s_try = NET_TRY_WPS;  // apply_mode leaves the mode alone from here
  s_try_reason = 0;
  s_try_until = now_ms() + WPS_MS;
  s_ap_on = false;      // WPS needs the station alone (the captive DNS task ends with it)
  esp_wifi_set_mode(WIFI_MODE_STA);
  esp_wps_config_t cfg = WPS_CONFIG_INIT_DEFAULT(WPS_TYPE_PBC);
  esp_err_t err = esp_wifi_wps_enable(&cfg);
  if (err == ESP_OK) {
    err = esp_wifi_wps_start(0);
  }
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "wps: %s", esp_err_to_name(err));
    esp_wifi_wps_disable();
    s_try_reason = NET_WPS_FAILED;
    s_try = NET_TRY_FAIL;
    back_to_saved();
    apply_mode();
  } else {
    ESP_LOGI(TAG, "wps: waiting for the router's button");
  }
  xSemaphoreGive(s_lock);
  return err;
}

void net_try_cancel(void) {
  xSemaphoreTake(s_lock, portMAX_DELAY);
  net_try_cancel_locked();
  s_try = NET_TRY_IDLE;
  xSemaphoreGive(s_lock);
}

void net_try_done(void) {
  if (s_try == NET_TRY_OK || s_try == NET_TRY_FAIL) {
    s_try = NET_TRY_IDLE;
  }
}

net_try_t net_try_state(uint16_t *reason) {
  if (reason) {
    *reason = s_try_reason;
  }
  return (net_try_t)s_try;
}

const char *net_try_ssid(void) {
  return s_try_ssid;
}

void net_reconnect(void) {
  xSemaphoreTake(s_lock, portMAX_DELAY);
  if (s_try == NET_TRY_BUSY || s_try == NET_TRY_WPS) {
    net_try_cancel_locked();
  }
  esp_wifi_disconnect();
  s_connecting = false;
  s_up = false;
  s_ip[0] = 0;
  s_last_up_ms = now_ms();
  set_sta_config();
  apply_mode();
  if (settings()->ssid[0]) {
    s_connecting = esp_wifi_connect() == ESP_OK;
  }
  xSemaphoreGive(s_lock);
}

// The supervisor applies it (within a moment): callers such as the UI have PSRAM stacks
// and must stay out of the Wi-Fi driver.
void net_setup_mode(bool on) {
  s_setup_forced = on;
  if (s_sup_task) {
    xTaskNotifyGive(s_sup_task);
  }
}

void net_status(net_status_t *o) {
  memset(o, 0, sizeof(*o));
  o->sta_up = s_up;
  o->ap_on = s_ap_on;
  strlcpy(o->ip, s_ip, sizeof(o->ip));
  strlcpy(o->ssid, settings()->ssid, sizeof(o->ssid));
  strlcpy(o->ap_ssid, s_ap_ssid, sizeof(o->ap_ssid));
  strlcpy(o->host, s_host, sizeof(o->host));
  o->rssi = s_up ? s_rssi : 0;
  o->ap_clients = s_ap_on ? s_ap_clients : 0;
}

bool net_up(void) {
  return s_up;
}

const char *net_ip(void) {
  return s_ip;
}

static void json_str(char *dst, size_t len, const char *s) {
  size_t o = 0;
  for (; *s && o + 7 < len; s++) {
    unsigned char ch = (unsigned char)*s;
    if (ch == '"' || ch == '\\') {
      dst[o++] = '\\';
      dst[o++] = (char)ch;
    } else if (ch < 0x20) {
      o += snprintf(dst + o, len - o, "\\u%04x", ch);
    } else {
      dst[o++] = (char)ch;
    }
  }
  dst[o] = 0;
}

// A blocking scan into recs (n in: room, out: found). Holds the lock so the supervisor does not
// start a connection meanwhile (the driver refuses to scan while the station is connecting).
static esp_err_t scan(wifi_ap_record_t *recs, uint16_t *n) {
  if (!s_started || s_try == NET_TRY_WPS) {
    return ESP_ERR_INVALID_STATE;
  }
  xSemaphoreTake(s_lock, portMAX_DELAY);
  wifi_mode_t mode;
  esp_wifi_get_mode(&mode);
  if (mode == WIFI_MODE_AP) {
    esp_wifi_set_mode(WIFI_MODE_APSTA);  // scanning needs the station interface
  }
  wifi_scan_config_t sc = {0};
  esp_err_t err = esp_wifi_scan_start(&sc, true);
  if (err == ESP_ERR_WIFI_STATE && !s_up) {  // mid-connect: stop that attempt, scan, retry later
    esp_wifi_disconnect();
    s_connecting = false;
    err = esp_wifi_scan_start(&sc, true);
  }
  if (err == ESP_OK) {
    esp_wifi_scan_get_ap_records(n, recs);
  } else {
    *n = 0;
  }
  xSemaphoreGive(s_lock);
  return err;
}

int net_scan(net_ap_t *out, int max) {
  uint16_t n = 20;
  wifi_ap_record_t *recs = malloc(n * sizeof(*recs));
  if (!recs) {
    return -1;
  }
  if (scan(recs, &n) != ESP_OK) {
    free(recs);
    return -1;
  }
  int k = 0;
  for (int i = 0; i < n; i++) {
    const char *s = (const char *)recs[i].ssid;
    if (!s[0]) {
      continue;  // hidden
    }
    int j = 0;
    while (j < k && strcmp(out[j].ssid, s)) j++;
    if (j < k) {  // the same network from another access point: keep the stronger
      if (recs[i].rssi > out[j].rssi) out[j].rssi = recs[i].rssi;
      continue;
    }
    if (k == max) {
      continue;
    }
    strlcpy(out[k].ssid, s, sizeof(out[k].ssid));
    out[k].rssi = recs[i].rssi;
    out[k].secure = recs[i].authmode != WIFI_AUTH_OPEN;
    k++;
  }
  free(recs);
  for (int i = 1; i < k; i++) {  // strongest first
    for (int j = i; j > 0 && out[j].rssi > out[j - 1].rssi; j--) {
      net_ap_t t = out[j];
      out[j] = out[j - 1];
      out[j - 1] = t;
    }
  }
  return k;
}

esp_err_t net_scan_json(char *buf, size_t len) {
  uint16_t n = 20;
  wifi_ap_record_t *recs = malloc(n * sizeof(*recs));
  if (!recs) {
    return ESP_ERR_NO_MEM;
  }
  esp_err_t err = scan(recs, &n);
  if (err != ESP_OK) {
    free(recs);
    return err;
  }
  size_t o = snprintf(buf, len, "[");
  for (int i = 0; i < n && o + 96 < len; i++) {
    char ssid[70];
    json_str(ssid, sizeof(ssid), (const char *)recs[i].ssid);
    if (!ssid[0]) {
      continue;
    }
    o += snprintf(buf + o, len - o, "%s{\"ssid\":\"%s\",\"rssi\":%d,\"secure\":%s}", o > 1 ? "," : "",
                  ssid, recs[i].rssi, recs[i].authmode == WIFI_AUTH_OPEN ? "false" : "true");
  }
  snprintf(buf + o, len - o, "]");
  free(recs);
  return ESP_OK;
}
