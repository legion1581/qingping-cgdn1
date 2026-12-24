// Home Assistant Bluetooth proxy over the ESPHome native API (see btproxy.h).
//
// Protocol (plaintext): every frame is 0x00, varint payload length, varint message type, then
// the protobuf payload (esphome/components/api/api.proto). We answer as API 1.10, which reads
// the proxy's features from DeviceInfoResponse: passive scan, raw advertisements, scanner state
// and mode, and active connections with remote caching (Home Assistant keeps the GATT database
// and writes the CCCDs itself, as with ESPHome's v3 connections). Advertisements go out in
// batches of up to 16 every 100 ms, as ESPHome does.
//
// Threads: the API task (PSRAM stack) parses requests and queues GATT work for the NimBLE host
// task, which runs every ble_gap / ble_gattc call and sends the answers itself; s_tx serialises
// the two tasks' writes to the sockets.
#include "esp_attr.h"
#include "btproxy.h"

#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_bt.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "lwip/sockets.h"
#include "mdns.h"
#include "net.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "sensors.h"
#include "memwatch.h"
#include "settings.h"

static const char *TAG = "btproxy";

#define API_PORT 6053
#define API_MAJOR 1
#define API_MINOR 10
#define ESPHOME_VERSION "2024.12.0"  // the ESPHome release that spoke API 1.10
#define MAX_CLIENTS 3
#define RX_CAP 1024
#define BATCH 16
#define QUEUE_LEN 64
#define CLIENT_IDLE_MS 90000  // Home Assistant pings every 20 s

// BluetoothProxyFeature (esphome/components/bluetooth_proxy)
#define FEATURE_PASSIVE_SCAN (1u << 0)
#define FEATURE_ACTIVE_CONNECTIONS (1u << 1)
#define FEATURE_REMOTE_CACHING (1u << 2)
#define FEATURE_RAW_ADVERTISEMENTS (1u << 5)
#define FEATURE_STATE_AND_MODE (1u << 6)
#define FEATURES                                                                        \
  (FEATURE_PASSIVE_SCAN | FEATURE_ACTIVE_CONNECTIONS | FEATURE_REMOTE_CACHING |       \
   FEATURE_RAW_ADVERTISEMENTS | FEATURE_STATE_AND_MODE)
#define MAX_CONN CONFIG_BT_NIMBLE_MAX_CONNECTIONS
#define CONNECT_TIMEOUT_MS 20000
#define SUB_RAW (1u << 0)  // BLUETOOTH_PROXY_SUBSCRIPTION_FLAG_RAW_ADVERTISEMENTS

enum {
  MSG_HELLO_REQ = 1, MSG_HELLO_RESP = 2, MSG_AUTH_REQ = 3, MSG_AUTH_RESP = 4,
  MSG_DISCONNECT_REQ = 5, MSG_DISCONNECT_RESP = 6, MSG_PING_REQ = 7, MSG_PING_RESP = 8,
  MSG_DEVICE_INFO_REQ = 9, MSG_DEVICE_INFO_RESP = 10, MSG_LIST_ENTITIES_REQ = 11,
  MSG_LIST_ENTITIES_DONE = 19, MSG_SUB_BLE_ADV = 66, MSG_DEVICE_REQ = 68, MSG_DEVICE_CONN_RESP = 69,
  MSG_GATT_SERVICES_REQ = 70, MSG_GATT_SERVICES_RESP = 71, MSG_GATT_SERVICES_DONE = 72,
  MSG_GATT_READ_REQ = 73, MSG_GATT_READ_RESP = 74, MSG_GATT_WRITE_REQ = 75,
  MSG_GATT_READ_DESC_REQ = 76, MSG_GATT_WRITE_DESC_REQ = 77, MSG_GATT_NOTIFY_REQ = 78,
  MSG_GATT_NOTIFY_DATA = 79, MSG_CONN_FREE_REQ = 80, MSG_CONN_FREE_RESP = 81,
  MSG_GATT_ERROR = 82, MSG_GATT_WRITE_RESP = 83, MSG_GATT_NOTIFY_RESP = 84,
  MSG_UNSUB_BLE_ADV = 87, MSG_RAW_ADV_RESP = 93,
  MSG_SCANNER_STATE = 126, MSG_SCANNER_SET_MODE = 127,
  MSG_CAPABILITIES_REQ = 149, MSG_CAPABILITIES_RESP = 150,
};
enum { SCANNER_IDLE = 0, SCANNER_RUNNING = 2, SCANNER_STOPPED = 5 };

typedef struct {
  uint64_t addr;
  int8_t rssi;
  uint8_t type, len;
  uint8_t data[31];
} advert_t;

typedef struct {
  int fd;
  uint8_t *rx;
  size_t rn;
  bool hello;
  uint32_t sub;  // SubscribeBluetoothLEAdvertisementsRequest flags, 0 = not subscribed
  bool free_sub;  // SubscribeBluetoothConnectionsFreeRequest
  volatile bool dead;  // a send failed in the host task: the API task closes it
  int64_t last_ms;
} client_t;

static advert_t *s_q;
static uint16_t s_qhead, s_qcount;
static portMUX_TYPE s_qlock = portMUX_INITIALIZER_UNLOCKED;
static client_t s_cl[MAX_CLIENTS];
static volatile bool s_on, s_synced, s_scanning, s_active, s_paused;
static volatile uint32_t s_adverts, s_sent, s_dropped;
static uint8_t s_own_addr_type;
static char s_mac[18], s_btmac[18];

static SemaphoreHandle_t s_tx;  // socket writes (API task and NimBLE host task)

static int64_t now_ms(void) {
  return esp_timer_get_time() / 1000;
}

// ---- protobuf --------------------------------------------------------------------------

typedef struct {
  uint8_t *p;
  size_t n, cap;
} pb_t;

static void pb_byte(pb_t *b, uint8_t v) {
  if (b->n < b->cap) b->p[b->n] = v;
  b->n++;
}
static void pb_varint(pb_t *b, uint64_t v) {
  while (v >= 0x80) {
    pb_byte(b, (uint8_t)(v | 0x80));
    v >>= 7;
  }
  pb_byte(b, (uint8_t)v);
}
static void pb_key(pb_t *b, int field, int wt) {
  pb_varint(b, ((uint32_t)field << 3) | wt);
}
static void pb_uint(pb_t *b, int field, uint64_t v, bool force) {
  if (!v && !force) return;
  pb_key(b, field, 0);
  pb_varint(b, v);
}
static void pb_sint(pb_t *b, int field, int32_t v) {
  pb_key(b, field, 0);
  pb_varint(b, ((uint32_t)v << 1) ^ (uint32_t)(v >> 31));
}
static void pb_bytes(pb_t *b, int field, const void *d, size_t n) {
  pb_key(b, field, 2);
  pb_varint(b, n);
  for (size_t i = 0; i < n; i++) pb_byte(b, ((const uint8_t *)d)[i]);
}
static void pb_str(pb_t *b, int field, const char *s) {
  pb_bytes(b, field, s, strlen(s));
}

static bool rd_varint(const uint8_t **p, const uint8_t *end, uint64_t *v) {
  *v = 0;
  for (int sh = 0; *p < end && sh < 64; sh += 7) {
    uint8_t c = *(*p)++;
    *v |= (uint64_t)(c & 0x7f) << sh;
    if (!(c & 0x80)) return true;
  }
  return false;
}

// Top-level varint field `field` of a message, or `def`.
static uint64_t pb_get_uint(const uint8_t *p, size_t n, int field, uint64_t def) {
  const uint8_t *end = p + n;
  uint64_t key, v;
  while (p < end && rd_varint(&p, end, &key)) {
    int wt = key & 7;
    if (wt == 0) {
      if (!rd_varint(&p, end, &v)) break;
      if ((int)(key >> 3) == field) return v;
    } else if (wt == 2) {
      if (!rd_varint(&p, end, &v) || v > (uint64_t)(end - p)) break;
      p += v;
    } else if (wt == 5) {
      p += 4;
    } else if (wt == 1) {
      p += 8;
    } else {
      break;
    }
  }
  return def;
}

// Top-level length-delimited field `field` (bytes), or NULL.
static const uint8_t *pb_get_bytes(const uint8_t *p, size_t n, int field, size_t *len) {
  const uint8_t *end = p + n;
  uint64_t key, v;
  while (p < end && rd_varint(&p, end, &key)) {
    int wt = key & 7;
    if (wt == 0) {
      if (!rd_varint(&p, end, &v)) break;
    } else if (wt == 2) {
      if (!rd_varint(&p, end, &v) || v > (uint64_t)(end - p)) break;
      if ((int)(key >> 3) == field) {
        *len = (size_t)v;
        return p;
      }
      p += v;
    } else if (wt == 5) {
      p += 4;
    } else if (wt == 1) {
      p += 8;
    } else {
      break;
    }
  }
  *len = 0;
  return NULL;
}

// ---- sending ---------------------------------------------------------------------------

static void conn_client_gone(int client);

static void client_close(client_t *c, const char *why) {  // API task only
  if (c->fd < 0) return;
  ESP_LOGI(TAG, "client %d closed (%s)", c->fd, why);
  xSemaphoreTake(s_tx, portMAX_DELAY);
  close(c->fd);
  c->fd = -1;
  c->rn = 0;
  c->hello = false;
  c->sub = 0;
  c->free_sub = false;
  c->dead = false;
  xSemaphoreGive(s_tx);
  conn_client_gone(c - s_cl);  // its Bluetooth connections end with it, as in ESPHome
}

static bool send_all(client_t *c, const uint8_t *d, size_t n) {
  while (n) {
    int w = send(c->fd, d, n, 0);
    if (w <= 0) {
      c->dead = true;
      return false;
    }
    d += w;
    n -= w;
  }
  return true;
}

static bool send_msg(client_t *c, int type, const pb_t *m) {
  if (m && m->n > m->cap) {
    ESP_LOGW(TAG, "message %d too large (%u > %u), not sent", type, (unsigned)m->n, (unsigned)m->cap);
    return false;
  }
  uint8_t hdr[12];
  pb_t h = {hdr, 0, sizeof(hdr)};
  pb_byte(&h, 0x00);
  pb_varint(&h, m ? m->n : 0);
  pb_varint(&h, type);
  xSemaphoreTake(s_tx, portMAX_DELAY);
  bool ok = c->fd >= 0 && !c->dead && send_all(c, hdr, h.n) && (!m || !m->n || send_all(c, m->p, m->n));
  xSemaphoreGive(s_tx);
  return ok;
}

static void send_scanner_state(client_t *c) {
  uint8_t buf[16];
  pb_t m = {buf, 0, sizeof(buf)};
  pb_uint(&m, 1, s_scanning ? SCANNER_RUNNING : (s_paused ? SCANNER_STOPPED : SCANNER_IDLE), false);
  pb_uint(&m, 2, s_active, false);
  pb_uint(&m, 3, settings()->bt_active, false);
  send_msg(c, MSG_SCANNER_STATE, &m);
}

static void broadcast_scanner_state(void) {
  for (int i = 0; i < MAX_CLIENTS; i++) {
    if (s_cl[i].fd >= 0 && s_cl[i].sub) send_scanner_state(&s_cl[i]);
  }
}

static void send_device_info(client_t *c) {
  net_status_t ns;
  net_status(&ns);
  const esp_app_desc_t *app = esp_app_get_description();
  char built[32];
  snprintf(built, sizeof(built), "%s %s", app->date, app->time);
  uint8_t buf[400];
  pb_t m = {buf, 0, sizeof(buf)};
  pb_str(&m, 2, ns.host);
  pb_str(&m, 3, s_mac);
  pb_str(&m, 4, ESPHOME_VERSION);
  pb_str(&m, 5, built);
  pb_str(&m, 6, "CGDN1");
  pb_str(&m, 8, "Qingping.Air Monitor Lite");  // Home Assistant: manufacturer.model
  pb_str(&m, 9, app->version);
  pb_uint(&m, 10, 80, false);  // the settings page ("Visit" in Home Assistant)
  pb_str(&m, 12, "Qingping");
  pb_str(&m, 13, settings()->name);
  pb_uint(&m, 15, FEATURES, false);
  pb_str(&m, 18, s_btmac);
  send_msg(c, MSG_DEVICE_INFO_RESP, &m);
}

static void send_capabilities(client_t *c) {  // API 1.15 clients (we answer as 1.10)
  uint8_t in[40], buf[48];
  pb_t s = {in, 0, sizeof(in)};
  pb_uint(&s, 1, FEATURES, false);
  pb_str(&s, 2, s_btmac);
  pb_t m = {buf, 0, sizeof(buf)};
  pb_bytes(&m, 1, in, s.n);
  send_msg(c, MSG_CAPABILITIES_RESP, &m);
}

// ---- scanning --------------------------------------------------------------------------

static int gap_event(struct ble_gap_event *ev, void *arg) {
  if (ev->type == BLE_GAP_EVENT_DISC) {
    const struct ble_gap_disc_desc *d = &ev->disc;
    advert_t a = {0};
    for (int i = 5; i >= 0; i--) a.addr = (a.addr << 8) | d->addr.val[i];
    a.rssi = d->rssi;
    a.type = d->addr.type;
    a.len = d->length_data > sizeof(a.data) ? sizeof(a.data) : d->length_data;
    memcpy(a.data, d->data, a.len);
    s_adverts++;
    portENTER_CRITICAL(&s_qlock);
    if (s_qcount < QUEUE_LEN) {
      s_q[(s_qhead + s_qcount) % QUEUE_LEN] = a;
      s_qcount++;
    } else {
      s_dropped++;
    }
    portEXIT_CRITICAL(&s_qlock);
  } else if (ev->type == BLE_GAP_EVENT_DISC_COMPLETE) {
    s_scanning = false;  // the API task starts it again
  }
  return 0;
}

static int subscribers(void) {
  int n = 0;
  for (int i = 0; i < MAX_CLIENTS; i++) n += s_cl[i].fd >= 0 && s_cl[i].sub;
  return n;
}

// The wanted scan state, set by the API task; scan_apply() makes it so in the NimBLE host
// task, which may call into the Bluetooth controller (the API task has a PSRAM stack).
static volatile bool s_want, s_want_active, s_state_dirty;
static struct ble_npl_event s_scan_ev;
static volatile bool s_connecting;

static void scan_apply(struct ble_npl_event *ev) {
  (void)ev;
  if (!s_synced) return;
  bool want = s_want && !s_connecting;
  bool changed = false;
  if (s_scanning && (!want || s_active != s_want_active)) {
    ble_gap_disc_cancel();
    s_scanning = false;
    changed = true;
  }
  if (want && !s_scanning) {
    s_active = s_want_active;
    struct ble_gap_disc_params p = {
        .itvl = 512,    // 320 ms, as ESPHome
        .window = 48,   // 30 ms: leaves the shared radio to Wi-Fi most of the time
        .filter_policy = 0,
        .limited = 0,
        .passive = !s_active,
        .filter_duplicates = 0,  // Home Assistant wants every advertisement (RSSI)
    };
    int rc = ble_gap_disc(s_own_addr_type, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc == 0) {
      s_scanning = true;
      ESP_LOGI(TAG, "scanning (%s)", s_active ? "active" : "passive");
    } else {
      ESP_LOGW(TAG, "scan start: %d", rc);
    }
    changed = true;
  }
  if (changed) s_state_dirty = true;  // the API task tells the clients
}

// Scans while Home Assistant listens and there is power for it.
static void scan_update(void) {
  if (!s_synced) return;
  sensors_t d;
  sensors_get(&d);
  bool power = d.usb || settings()->bt_battery;
  s_paused = !power;
  bool want = power && subscribers() > 0;
  bool active = settings()->bt_active;
  if (want != s_scanning || (want && active != s_active) || want != s_want || active != s_want_active) {
    s_want = want;
    s_want_active = active;
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_scan_ev);
  }
  if (s_state_dirty) {
    s_state_dirty = false;
    broadcast_scanner_state();
  }
}

static void on_sync(void) {
  ble_hs_util_ensure_addr(0);
  ble_hs_id_infer_auto(0, &s_own_addr_type);
  s_synced = true;
  ESP_LOGI(TAG, "Bluetooth ready, %s", s_btmac);
}

static void on_reset(int reason) {
  s_synced = false;
  s_scanning = false;
  ESP_LOGW(TAG, "Bluetooth host reset (%d)", reason);
}

static void host_task(void *arg) {
  nimble_port_run();
  nimble_port_freertos_deinit();
}

// Sends what the queue holds to every subscribed client, BATCH per message.
static void flush_adverts(void) {
  advert_t batch[BATCH];
  for (;;) {
    int n = 0;
    portENTER_CRITICAL(&s_qlock);
    while (n < BATCH && s_qcount) {
      batch[n++] = s_q[s_qhead];
      s_qhead = (s_qhead + 1) % QUEUE_LEN;
      s_qcount--;
    }
    portEXIT_CRITICAL(&s_qlock);
    if (!n) return;
    EXT_RAM_BSS_ATTR static uint8_t buf[BATCH * 52];
    pb_t m = {buf, 0, sizeof(buf)};
    for (int i = 0; i < n; i++) {
      uint8_t in[48];
      pb_t a = {in, 0, sizeof(in)};
      pb_uint(&a, 1, batch[i].addr, true);
      pb_sint(&a, 2, batch[i].rssi);
      pb_uint(&a, 3, batch[i].type, false);
      pb_bytes(&a, 4, batch[i].data, batch[i].len);
      pb_bytes(&m, 1, in, a.n);
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
      client_t *c = &s_cl[i];
      if (c->fd >= 0 && (c->sub & SUB_RAW) && send_msg(c, MSG_RAW_ADV_RESP, &m)) s_sent += n;
    }
  }
}

// ---- active connections (GATT client) ----------------------------------------------------
//
// Everything below runs in the NimBLE host task, except conn_post() (API task).

enum { CS_FREE, CS_WAIT, CS_CONNECTING, CS_CONNECTED };
enum { OP_CONNECT, OP_DISCONNECT, OP_SERVICES, OP_READ, OP_WRITE, OP_WRITE_DESC, OP_NOTIFY, OP_CLIENT_GONE };

typedef struct {
  uint16_t start, end;
  ble_uuid_any_t uuid;
} svc_t;
typedef struct {
  uint16_t def, val, end;
  uint8_t props, svc;
  ble_uuid_any_t uuid;
} chr_t;
typedef struct {
  uint16_t handle, chr;
  ble_uuid_any_t uuid;
} dsc_t;

#define SVC_CAP 32
#define CHR_CAP 160
#define DSC_CAP 160

typedef struct {
  int state;
  uint64_t addr;
  uint8_t addr_type;
  uint16_t conn, mtu;
  int owner;          // client index that asked for it
  bool want_services; // GetServices arrived; answer once discovery is done
  int disc;           // 0 none, 1 services, 2 characteristics, 3 descriptors, 4 done
  int di;             // discovery cursor
  svc_t *svc;
  chr_t *chr;
  dsc_t *dsc;
  int nsvc, nchr, ndsc;
} conn_t;

typedef struct {
  uint8_t op, client, flag, atype;
  uint16_t handle, len;
  uint64_t addr;
  uint8_t *data;  // writes (PSRAM, freed by the host task)
} op_t;

typedef struct {  // one read / write procedure
  int slot;
  uint16_t handle, len;
  bool desc;
  uint8_t data[];
} proc_t;

#define OPQ_LEN 24
static conn_t s_conn[MAX_CONN];
static op_t s_opq[OPQ_LEN];
static uint8_t s_ophead, s_opcount;
static portMUX_TYPE s_oplock = portMUX_INITIALIZER_UNLOCKED;
static struct ble_npl_event s_op_ev;
// s_connecting (above): an LE create-connection is pending, so no scanning meanwhile
EXT_RAM_BSS_ATTR static uint8_t s_gbuf[4096];  // GATT answers (host task only)
EXT_RAM_BSS_ATTR static uint8_t s_gtmp[1024];
EXT_RAM_BSS_ATTR static uint8_t s_gsvc[3072];

static void conn_start_next(void);

// API task: queue work for the host task. false when the queue is full.
static bool conn_post(const op_t *o) {
  bool ok = false;
  portENTER_CRITICAL(&s_oplock);
  if (s_opcount < OPQ_LEN) {
    s_opq[(s_ophead + s_opcount) % OPQ_LEN] = *o;
    s_opcount++;
    ok = true;
  }
  portEXIT_CRITICAL(&s_oplock);
  if (ok) ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_op_ev);
  return ok;
}

static void conn_client_gone(int client) {
  op_t o = {.op = OP_CLIENT_GONE, .client = (uint8_t)client};
  if (s_on) conn_post(&o);
}

static client_t *owner(const conn_t *c) {
  client_t *cl = (c->owner >= 0 && c->owner < MAX_CLIENTS) ? &s_cl[c->owner] : NULL;
  return cl && cl->fd >= 0 && !cl->dead ? cl : NULL;
}

static conn_t *conn_find(uint64_t addr) {
  for (int i = 0; i < MAX_CONN; i++) {
    if (s_conn[i].state != CS_FREE && s_conn[i].addr == addr) return &s_conn[i];
  }
  return NULL;
}

static int att_err(int rc) {  // NimBLE status -> the GATT status ESPHome reports
  if (rc >= BLE_HS_ERR_ATT_BASE && rc < BLE_HS_ERR_ATT_BASE + 0x100) return rc - BLE_HS_ERR_ATT_BASE;
  if (rc >= BLE_HS_ERR_HCI_BASE && rc < BLE_HS_ERR_HCI_BASE + 0x100) return rc - BLE_HS_ERR_HCI_BASE;
  return rc == BLE_HS_ETIMEOUT ? 0x08 /* connection timeout */ : 0x85 /* ESP_GATT_ERROR */;
}

static void send_conn_free(void) {
  uint8_t buf[64];
  pb_t m = {buf, 0, sizeof(buf)};
  int used = 0;
  for (int i = 0; i < MAX_CONN; i++) used += s_conn[i].state != CS_FREE;
  pb_uint(&m, 1, MAX_CONN - used, true);
  pb_uint(&m, 2, MAX_CONN, true);
  for (int i = 0; i < MAX_CONN; i++) {
    if (s_conn[i].state != CS_FREE) pb_uint(&m, 3, s_conn[i].addr, true);
  }
  for (int i = 0; i < MAX_CLIENTS; i++) {
    if (s_cl[i].fd >= 0 && s_cl[i].free_sub) send_msg(&s_cl[i], MSG_CONN_FREE_RESP, &m);
  }
}

static void send_conn_state(conn_t *c, client_t *to, bool connected, int error) {
  uint8_t buf[32];
  pb_t m = {buf, 0, sizeof(buf)};
  pb_uint(&m, 1, c->addr, true);
  pb_uint(&m, 2, connected, false);
  pb_uint(&m, 3, connected ? c->mtu : 0, false);
  if (error) pb_uint(&m, 4, (uint32_t)error, false);  // int32: plain varint
  if (to) send_msg(to, MSG_DEVICE_CONN_RESP, &m);
}

static void send_gatt(conn_t *c, int type, uint16_t handle, const uint8_t *data, size_t n, int error) {
  client_t *to = owner(c);
  if (!to) return;
  pb_t m = {s_gbuf, 0, sizeof(s_gbuf)};
  pb_uint(&m, 1, c->addr, true);
  pb_uint(&m, 2, handle, false);
  if (type == MSG_GATT_ERROR) {
    pb_uint(&m, 3, (uint32_t)error, false);
  } else if (data) {
    pb_bytes(&m, 3, data, n);
  }
  send_msg(to, type, &m);
}

static void conn_free(conn_t *c) {
  heap_caps_free(c->svc);
  heap_caps_free(c->chr);
  heap_caps_free(c->dsc);
  memset(c, 0, sizeof(*c));
  c->state = CS_FREE;
  c->owner = -1;
  c->conn = BLE_HS_CONN_HANDLE_NONE;
}

static void conn_ended(conn_t *c, int error) {
  ESP_LOGI(TAG, "%012llx: disconnected (%d)", (unsigned long long)c->addr, error);
  send_conn_state(c, owner(c), false, error);
  conn_free(c);
  send_conn_free();
}

// ---- GATT database discovery

static void put_uuid(pb_t *m, int field, const ble_uuid_t *u) {
  uint64_t hi, lo;
  if (u->type == BLE_UUID_TYPE_128) {
    const uint8_t *v = BLE_UUID128(u)->value;  // little-endian
    hi = lo = 0;
    for (int i = 15; i >= 8; i--) hi = (hi << 8) | v[i];
    for (int i = 7; i >= 0; i--) lo = (lo << 8) | v[i];
  } else {
    uint32_t s = u->type == BLE_UUID_TYPE_16 ? BLE_UUID16(u)->value : BLE_UUID32(u)->value;
    hi = ((uint64_t)s << 32) | 0x00001000ull;  // 0000xxxx-0000-1000-8000-00805f9b34fb
    lo = 0x800000805f9b34fbull;
  }
  pb_uint(m, field, hi, true);
  pb_uint(m, field, lo, true);
}

static void send_services(conn_t *c) {
  client_t *to = owner(c);
  if (!to) return;
  for (int s = 0; s < c->nsvc; s++) {  // one service per message, as ESPHome
    pb_t m = {s_gbuf, 0, sizeof(s_gbuf)};
    pb_uint(&m, 1, c->addr, true);
    pb_t sv = {s_gsvc, 0, sizeof(s_gsvc)};
    put_uuid(&sv, 1, &c->svc[s].uuid.u);
    pb_uint(&sv, 2, c->svc[s].start, false);
    for (int k = 0; k < c->nchr; k++) {
      if (c->chr[k].svc != s) continue;
      pb_t ch = {s_gtmp, 0, sizeof(s_gtmp)};
      put_uuid(&ch, 1, &c->chr[k].uuid.u);
      pb_uint(&ch, 2, c->chr[k].val, false);
      pb_uint(&ch, 3, c->chr[k].props, false);
      for (int d = 0; d < c->ndsc; d++) {
        if (c->dsc[d].chr != k) continue;
        uint8_t db[40];
        pb_t ds = {db, 0, sizeof(db)};
        put_uuid(&ds, 1, &c->dsc[d].uuid.u);
        pb_uint(&ds, 2, c->dsc[d].handle, false);
        pb_bytes(&ch, 4, db, ds.n);
      }
      if (ch.n > ch.cap) continue;
      pb_bytes(&sv, 3, s_gtmp, ch.n);
    }
    if (sv.n > sv.cap) {
      ESP_LOGW(TAG, "service 0x%04x too large for one message, skipped", c->svc[s].start);
      continue;
    }
    pb_bytes(&m, 2, sv.p, sv.n);
    send_msg(to, MSG_GATT_SERVICES_RESP, &m);
  }
  uint8_t buf[16];
  pb_t d = {buf, 0, sizeof(buf)};
  pb_uint(&d, 1, c->addr, true);
  send_msg(to, MSG_GATT_SERVICES_DONE, &d);
}

static void disc_next(conn_t *c);

static void disc_failed(conn_t *c, int rc) {
  ESP_LOGW(TAG, "%012llx: discovery failed (%d)", (unsigned long long)c->addr, rc);
  c->disc = 0;
  if (c->want_services) {
    c->want_services = false;
    send_gatt(c, MSG_GATT_ERROR, 0, NULL, 0, att_err(rc));
  }
}

static int disc_svc_cb(uint16_t ch, const struct ble_gatt_error *e, const struct ble_gatt_svc *s, void *arg) {
  conn_t *c = arg;
  if (c->state != CS_CONNECTED || c->conn != ch) return 0;
  if (e->status == 0 && s) {
    if (c->nsvc < SVC_CAP) {
      c->svc[c->nsvc++] = (svc_t){s->start_handle, s->end_handle, s->uuid};
    }
  } else if (e->status == BLE_HS_EDONE) {
    c->disc = 2;
    c->di = 0;
    disc_next(c);
  } else {
    disc_failed(c, e->status);
  }
  return 0;
}

static int disc_chr_cb(uint16_t ch, const struct ble_gatt_error *e, const struct ble_gatt_chr *r, void *arg) {
  conn_t *c = arg;
  if (c->state != CS_CONNECTED || c->conn != ch) return 0;
  if (e->status == 0 && r) {
    if (c->nchr < CHR_CAP) {
      c->chr[c->nchr++] = (chr_t){r->def_handle, r->val_handle, 0, r->properties, (uint8_t)c->di, r->uuid};
    }
  } else if (e->status == BLE_HS_EDONE || e->status == BLE_HS_ATT_ERR(BLE_ATT_ERR_ATTR_NOT_FOUND)) {
    c->di++;
    disc_next(c);
  } else {
    disc_failed(c, e->status);
  }
  return 0;
}

static int disc_dsc_cb(uint16_t ch, const struct ble_gatt_error *e, uint16_t chr_val, const struct ble_gatt_dsc *d,
                       void *arg) {
  conn_t *c = arg;
  if (c->state != CS_CONNECTED || c->conn != ch) return 0;
  if (e->status == 0 && d) {
    if (c->ndsc < DSC_CAP) c->dsc[c->ndsc++] = (dsc_t){d->handle, (uint16_t)c->di, d->uuid};
  } else if (e->status == BLE_HS_EDONE || e->status == BLE_HS_ATT_ERR(BLE_ATT_ERR_ATTR_NOT_FOUND)) {
    c->di++;
    disc_next(c);
  } else {
    disc_failed(c, e->status);
  }
  return 0;
}

// Runs the next step of the discovery: services, then each service's characteristics, then
// each characteristic's descriptors (the handles between its value and the next declaration).
static void disc_next(conn_t *c) {
  int rc = 0;
  if (c->disc == 1) {
    rc = ble_gattc_disc_all_svcs(c->conn, disc_svc_cb, c);
  } else if (c->disc == 2) {
    if (c->di >= c->nsvc) {
      for (int k = 0; k < c->nchr; k++) {  // end of each characteristic
        uint16_t end = c->svc[c->chr[k].svc].end;
        if (k + 1 < c->nchr && c->chr[k + 1].svc == c->chr[k].svc) end = c->chr[k + 1].def - 1;
        c->chr[k].end = end;
      }
      c->disc = 3;
      c->di = 0;
      disc_next(c);
      return;
    }
    rc = ble_gattc_disc_all_chrs(c->conn, c->svc[c->di].start, c->svc[c->di].end, disc_chr_cb, c);
  } else if (c->disc == 3) {
    while (c->di < c->nchr && c->chr[c->di].end <= c->chr[c->di].val) c->di++;  // no room for descriptors
    if (c->di >= c->nchr) {
      c->disc = 4;
      ESP_LOGI(TAG, "%012llx: %d services, %d characteristics, %d descriptors", (unsigned long long)c->addr,
               c->nsvc, c->nchr, c->ndsc);
      if (c->want_services) {
        c->want_services = false;
        send_services(c);
      }
      return;
    }
    rc = ble_gattc_disc_all_dscs(c->conn, c->chr[c->di].val, c->chr[c->di].end, disc_dsc_cb, c);
  }
  if (rc) disc_failed(c, rc);
}

static void disc_start(conn_t *c) {
  if (c->disc == 4) {
    send_services(c);
    return;
  }
  c->want_services = true;
  if (c->disc) return;  // already running
  if (!c->svc) c->svc = heap_caps_calloc(SVC_CAP, sizeof(svc_t), MALLOC_CAP_SPIRAM);
  if (!c->chr) c->chr = heap_caps_calloc(CHR_CAP, sizeof(chr_t), MALLOC_CAP_SPIRAM);
  if (!c->dsc) c->dsc = heap_caps_calloc(DSC_CAP, sizeof(dsc_t), MALLOC_CAP_SPIRAM);
  if (!c->svc || !c->chr || !c->dsc) {
    disc_failed(c, BLE_HS_ENOMEM);
    return;
  }
  c->nsvc = c->nchr = c->ndsc = 0;
  c->disc = 1;
  disc_next(c);
}

// ---- reads, writes

static proc_t *proc_new(conn_t *c, uint16_t handle, size_t cap) {
  proc_t *p = heap_caps_malloc(sizeof(proc_t) + cap, MALLOC_CAP_SPIRAM);
  if (p) *p = (proc_t){.slot = c - s_conn, .handle = handle};
  return p;
}

static conn_t *proc_conn(proc_t *p, uint16_t ch) {
  conn_t *c = &s_conn[p->slot];
  return c->state == CS_CONNECTED && c->conn == ch ? c : NULL;
}

static int read_cb(uint16_t ch, const struct ble_gatt_error *e, struct ble_gatt_attr *a, void *arg) {
  proc_t *p = arg;
  conn_t *c = proc_conn(p, ch);
  if (e->status == 0 && a && a->om) {
    uint16_t n = OS_MBUF_PKTLEN(a->om);
    if (p->len + n > 512) n = 512 - p->len;
    os_mbuf_copydata(a->om, 0, n, p->data + p->len);
    p->len += n;
    return 0;
  }
  if (c) {
    if (e->status == BLE_HS_EDONE || e->status == 0) {
      send_gatt(c, MSG_GATT_READ_RESP, p->handle, p->data, p->len, 0);
    } else {
      send_gatt(c, MSG_GATT_ERROR, p->handle, NULL, 0, att_err(e->status));
    }
  }
  heap_caps_free(p);
  return 0;
}

static int write_cb(uint16_t ch, const struct ble_gatt_error *e, struct ble_gatt_attr *a, void *arg) {
  (void)a;
  proc_t *p = arg;
  conn_t *c = proc_conn(p, ch);
  if (c) {
    if (e->status == 0) {
      send_gatt(c, MSG_GATT_WRITE_RESP, p->handle, NULL, 0, 0);
    } else {
      send_gatt(c, MSG_GATT_ERROR, p->handle, NULL, 0, att_err(e->status));
    }
  }
  heap_caps_free(p);
  return 0;
}

// ---- connection events

static int mtu_cb(uint16_t ch, const struct ble_gatt_error *e, uint16_t mtu, void *arg) {
  conn_t *c = arg;
  if (c->state != CS_CONNECTED || c->conn != ch) return 0;
  if (e->status == 0) c->mtu = mtu;
  send_conn_state(c, owner(c), true, 0);  // ESPHome reports once the MTU is known
  return 0;
}

static int conn_event(struct ble_gap_event *ev, void *arg) {
  conn_t *c = arg;
  switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
      s_connecting = false;
      if (ev->connect.status == 0) {
        c->state = CS_CONNECTED;
        c->conn = ev->connect.conn_handle;
        c->mtu = BLE_ATT_MTU_DFLT;
        ESP_LOGI(TAG, "%012llx: connected", (unsigned long long)c->addr);
        if (ble_gattc_exchange_mtu(c->conn, mtu_cb, c) != 0) send_conn_state(c, owner(c), true, 0);
      } else {
        conn_ended(c, att_err(ev->connect.status));
      }
      conn_start_next();
      scan_apply(NULL);  // scanning resumes once no connection is being made
      return 0;
    case BLE_GAP_EVENT_MTU:
      if (c->state == CS_CONNECTED && ev->mtu.conn_handle == c->conn) c->mtu = ev->mtu.value;
      return 0;
    case BLE_GAP_EVENT_DISCONNECT:
      if (c->state != CS_FREE) conn_ended(c, att_err(ev->disconnect.reason));
      return 0;
    case BLE_GAP_EVENT_NOTIFY_RX:
      if (c->state == CS_CONNECTED && ev->notify_rx.om) {
        uint16_t n = OS_MBUF_PKTLEN(ev->notify_rx.om);
        if (n > sizeof(s_gtmp)) n = sizeof(s_gtmp);
        os_mbuf_copydata(ev->notify_rx.om, 0, n, s_gtmp);
        send_gatt(c, MSG_GATT_NOTIFY_DATA, ev->notify_rx.attr_handle, s_gtmp, n, 0);
      }
      return 0;
    default:
      return 0;
  }
}

// Starts the oldest waiting connection, one at a time (one LE create-connection at once).
static void conn_start_next(void) {
  if (s_connecting || !s_synced) return;
  for (int i = 0; i < MAX_CONN; i++) {
    conn_t *c = &s_conn[i];
    if (c->state != CS_WAIT) continue;
    if (s_scanning) {
      ble_gap_disc_cancel();
      s_scanning = false;
      s_state_dirty = true;
    }
    ble_addr_t peer = {.type = c->addr_type};
    for (int b = 0; b < 6; b++) peer.val[b] = (uint8_t)(c->addr >> (8 * b));
    int rc = ble_gap_connect(s_own_addr_type, &peer, CONNECT_TIMEOUT_MS, NULL, conn_event, c);
    if (rc == 0) {
      c->state = CS_CONNECTING;
      s_connecting = true;
      ESP_LOGI(TAG, "%012llx: connecting (address type %d)", (unsigned long long)c->addr, c->addr_type);
      return;
    }
    ESP_LOGW(TAG, "%012llx: connect: %d", (unsigned long long)c->addr, rc);
    conn_ended(c, att_err(rc));
  }
  scan_apply(NULL);
}

static void op_run(const op_t *o) {
  conn_t *c = o->op == OP_CLIENT_GONE ? NULL : conn_find(o->addr);
  client_t *from = &s_cl[o->client];
  switch (o->op) {
    case OP_CONNECT: {
      if (c) {  // already ours: report where it stands
        if (c->state == CS_CONNECTED) send_conn_state(c, from, true, 0);
        c->owner = o->client;
        break;
      }
      for (int i = 0; i < MAX_CONN && !c; i++) {
        if (s_conn[i].state == CS_FREE) c = &s_conn[i];
      }
      if (!c) {
        conn_t tmp = {.addr = o->addr};
        send_conn_state(&tmp, from, false, 0x09 /* connection limit exceeded */);
        break;
      }
      conn_free(c);
      c->state = CS_WAIT;
      c->addr = o->addr;
      c->addr_type = o->atype;
      c->owner = o->client;
      send_conn_free();
      conn_start_next();
      break;
    }
    case OP_DISCONNECT:
      if (!c) {
        conn_t tmp = {.addr = o->addr};
        send_conn_state(&tmp, from, false, 0);
      } else if (c->state == CS_CONNECTED) {
        ble_gap_terminate(c->conn, BLE_ERR_REM_USER_CONN_TERM);  // the event sends the answer
      } else if (c->state == CS_CONNECTING) {
        ble_gap_conn_cancel();  // -> CONNECT event with an error
      } else {
        conn_ended(c, 0);
      }
      break;
    case OP_CLIENT_GONE:
      for (int i = 0; i < MAX_CONN; i++) {
        conn_t *k = &s_conn[i];
        if (k->state == CS_FREE || k->owner != o->client) continue;
        k->owner = -1;
        if (k->state == CS_CONNECTED) {
          ble_gap_terminate(k->conn, BLE_ERR_REM_USER_CONN_TERM);
        } else if (k->state == CS_CONNECTING) {
          ble_gap_conn_cancel();
        } else {
          conn_ended(k, 0);
        }
      }
      break;
    default: {
      if (!c || c->state != CS_CONNECTED) {
        conn_t tmp = {.addr = o->addr, .owner = o->client};
        send_gatt(&tmp, MSG_GATT_ERROR, o->handle, NULL, 0, 0x85);
        break;
      }
      int rc = 0;
      if (o->op == OP_SERVICES) {
        disc_start(c);
      } else if (o->op == OP_NOTIFY) {  // HA writes the CCCD itself (remote caching)
        send_gatt(c, MSG_GATT_NOTIFY_RESP, o->handle, NULL, 0, 0);
      } else if (o->op == OP_READ) {
        proc_t *p = proc_new(c, o->handle, 512);
        rc = p ? ble_gattc_read_long(c->conn, o->handle, 0, read_cb, p) : BLE_HS_ENOMEM;
        if (rc && p) heap_caps_free(p);
      } else if (o->op == OP_WRITE && !o->flag) {  // without response
        rc = ble_gattc_write_no_rsp_flat(c->conn, o->handle, o->data, o->len);
      } else {  // write with response, or a descriptor
        proc_t *p = proc_new(c, o->handle, 0);
        if (!p) {
          rc = BLE_HS_ENOMEM;
        } else if (o->len <= c->mtu - 3) {
          rc = ble_gattc_write_flat(c->conn, o->handle, o->data, o->len, write_cb, p);
        } else {
          struct os_mbuf *om = ble_hs_mbuf_from_flat(o->data, o->len);
          rc = om ? ble_gattc_write_long(c->conn, o->handle, 0, om, write_cb, p) : BLE_HS_ENOMEM;
        }
        if (rc && p) heap_caps_free(p);
      }
      if (rc) send_gatt(c, MSG_GATT_ERROR, o->handle, NULL, 0, att_err(rc));
      break;
    }
  }
}

static void op_drain(struct ble_npl_event *ev) {
  (void)ev;
  for (;;) {
    op_t o = {0};
    portENTER_CRITICAL(&s_oplock);
    bool have = s_opcount > 0;
    if (have) {
      o = s_opq[s_ophead];
      s_ophead = (s_ophead + 1) % OPQ_LEN;
      s_opcount--;
    }
    portEXIT_CRITICAL(&s_oplock);
    if (!have) return;
    if (s_synced) op_run(&o);
    heap_caps_free(o.data);
  }
}

// API task: a Bluetooth connection request from Home Assistant.
static void conn_request(client_t *c, int type, const uint8_t *p, size_t n) {
  op_t o = {.client = (uint8_t)(c - s_cl), .addr = pb_get_uint(p, n, 1, 0)};
  size_t dl = 0;
  const uint8_t *d = NULL;
  switch (type) {
    case MSG_DEVICE_REQ: {
      int rt = (int)pb_get_uint(p, n, 2, 0);
      if (rt == 0 || rt == 4 || rt == 5) {  // CONNECT, CONNECT_V3_WITH_CACHE, CONNECT_V3_WITHOUT_CACHE
        o.op = OP_CONNECT;
        o.atype = pb_get_uint(p, n, 3, 0) ? (uint8_t)pb_get_uint(p, n, 4, 0) : 0;
      } else if (rt == 1) {
        o.op = OP_DISCONNECT;
      } else {  // pairing / cache clearing are not offered
        return;
      }
      break;
    }
    case MSG_GATT_SERVICES_REQ:
      o.op = OP_SERVICES;
      break;
    case MSG_GATT_READ_REQ:
    case MSG_GATT_READ_DESC_REQ:
      o.op = OP_READ;
      o.handle = pb_get_uint(p, n, 2, 0);
      break;
    case MSG_GATT_WRITE_REQ:
      o.op = OP_WRITE;
      o.handle = pb_get_uint(p, n, 2, 0);
      o.flag = pb_get_uint(p, n, 3, 0) != 0;
      d = pb_get_bytes(p, n, 4, &dl);
      break;
    case MSG_GATT_WRITE_DESC_REQ:
      o.op = OP_WRITE_DESC;
      o.flag = 1;
      o.handle = pb_get_uint(p, n, 2, 0);
      d = pb_get_bytes(p, n, 3, &dl);
      break;
    case MSG_GATT_NOTIFY_REQ:
      o.op = OP_NOTIFY;
      o.handle = pb_get_uint(p, n, 2, 0);
      break;
    default:
      return;
  }
  if (dl > 512) dl = 512;
  if (dl) {
    o.data = heap_caps_malloc(dl, MALLOC_CAP_SPIRAM);
    if (!o.data) return;
    memcpy(o.data, d, dl);
    o.len = dl;
  }
  if (!conn_post(&o)) {
    heap_caps_free(o.data);
    ESP_LOGW(TAG, "connection queue full");
  }
}

// ---- API connections -------------------------------------------------------------------

static void handle(client_t *c, int type, const uint8_t *p, size_t n) {
  uint8_t buf[64];
  pb_t m = {buf, 0, sizeof(buf)};
  switch (type) {
    case MSG_HELLO_REQ: {
      net_status_t ns;
      net_status(&ns);
      char info[48];
      snprintf(info, sizeof(info), "CGDN1 %s", esp_app_get_description()->version);
      pb_uint(&m, 1, API_MAJOR, false);
      pb_uint(&m, 2, API_MINOR, false);
      pb_str(&m, 3, info);
      pb_str(&m, 4, ns.host);
      c->hello = true;
      send_msg(c, MSG_HELLO_RESP, &m);
      break;
    }
    case MSG_AUTH_REQ:  // old clients; there is no password
      send_msg(c, MSG_AUTH_RESP, NULL);
      break;
    case MSG_DISCONNECT_REQ:
      send_msg(c, MSG_DISCONNECT_RESP, NULL);
      client_close(c, "client said goodbye");
      break;
    case MSG_PING_REQ:
      send_msg(c, MSG_PING_RESP, NULL);
      break;
    case MSG_DEVICE_INFO_REQ:
      send_device_info(c);
      break;
    case MSG_LIST_ENTITIES_REQ:  // no entities: the readings reach HA through HomeKit / MQTT
      send_msg(c, MSG_LIST_ENTITIES_DONE, NULL);
      break;
    case MSG_CAPABILITIES_REQ:
      send_capabilities(c);
      break;
    case MSG_SUB_BLE_ADV:
      c->sub = (uint32_t)pb_get_uint(p, n, 1, 0) | 0x80000000u;  // subscribed even with flags 0
      ESP_LOGI(TAG, "client %d subscribed to advertisements (flags %u)", c->fd,
               (unsigned)(c->sub & 0xffff));
      send_scanner_state(c);
      scan_update();
      break;
    case MSG_UNSUB_BLE_ADV:
      c->sub = 0;
      scan_update();
      break;
    case MSG_CONN_FREE_REQ: {
      c->free_sub = true;
      int used = 0;
      for (int i = 0; i < MAX_CONN; i++) used += s_conn[i].state != CS_FREE;
      pb_uint(&m, 1, s_on ? MAX_CONN - used : 0, true);
      pb_uint(&m, 2, s_on ? MAX_CONN : 0, true);
      send_msg(c, MSG_CONN_FREE_RESP, &m);  // later changes come from the host task
      break;
    }
    case MSG_DEVICE_REQ:
    case MSG_GATT_SERVICES_REQ:
    case MSG_GATT_READ_REQ:
    case MSG_GATT_READ_DESC_REQ:
    case MSG_GATT_WRITE_REQ:
    case MSG_GATT_WRITE_DESC_REQ:
    case MSG_GATT_NOTIFY_REQ:
      conn_request(c, type, p, n);
      break;
    case MSG_SCANNER_SET_MODE: {
      bool active = pb_get_uint(p, n, 1, 0) == 1;
      if (active != settings()->bt_active) {
        settings()->bt_active = active;
        settings_save();
        ESP_LOGI(TAG, "Home Assistant set %s scanning", active ? "active" : "passive");
      }
      scan_update();
      break;
    }
    default:  // subscriptions to states, logs, services, time: nothing to send
      break;
  }
}

static void client_read(client_t *c) {
  int r = recv(c->fd, c->rx + c->rn, RX_CAP - c->rn, 0);
  if (r <= 0) {
    client_close(c, r == 0 ? "closed by peer" : "receive error");
    return;
  }
  c->rn += r;
  c->last_ms = now_ms();
  for (;;) {
    if (!c->rn) return;
    if (c->rx[0] != 0x00) {  // 0x01 = Noise encryption, not offered
      client_close(c, "not a plaintext API frame (encryption key set in Home Assistant?)");
      return;
    }
    const uint8_t *p = c->rx + 1, *end = c->rx + c->rn;
    uint64_t len, type;
    if (!rd_varint(&p, end, &len) || !rd_varint(&p, end, &type)) return;  // incomplete
    if (len > RX_CAP - 12) {
      client_close(c, "message too large");
      return;
    }
    if ((uint64_t)(end - p) < len) return;
    handle(c, (int)type, p, (size_t)len);
    if (c->fd < 0) return;
    size_t used = (p - c->rx) + len;
    memmove(c->rx, c->rx + used, c->rn - used);
    c->rn -= used;
  }
}

static void api_task(void *arg) {
  int ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  int one = 1;
  setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(API_PORT)};
  if (bind(ls, (struct sockaddr *)&a, sizeof(a)) || listen(ls, 2)) {
    ESP_LOGE(TAG, "cannot listen on %d", API_PORT);
    vTaskDelete(NULL);
  }
  ESP_LOGI(TAG, "ESPHome API on port %d", API_PORT);
  int64_t last_check = 0;
  for (;;) {
    fd_set rf;
    FD_ZERO(&rf);
    FD_SET(ls, &rf);
    int mx = ls;
    for (int i = 0; i < MAX_CLIENTS; i++) {
      if (s_cl[i].fd >= 0) {
        FD_SET(s_cl[i].fd, &rf);
        if (s_cl[i].fd > mx) mx = s_cl[i].fd;
      }
    }
    struct timeval tv = {0, 100000};
    int r = select(mx + 1, &rf, NULL, NULL, &tv);
    if (r > 0 && FD_ISSET(ls, &rf)) {
      int fd = accept(ls, NULL, NULL);
      client_t *c = NULL;
      for (int i = 0; fd >= 0 && i < MAX_CLIENTS && !c; i++) {
        if (s_cl[i].fd < 0) c = &s_cl[i];
      }
      if (!c) {
        if (fd >= 0) close(fd);
      } else {
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        struct timeval st = {3, 0};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &st, sizeof(st));
        c->fd = fd;
        c->rn = 0;
        c->sub = 0;
        c->free_sub = false;
        c->dead = false;
        c->hello = false;
        c->last_ms = now_ms();
        ESP_LOGI(TAG, "client %d connected", fd);
      }
    }
    for (int i = 0; r > 0 && i < MAX_CLIENTS; i++) {
      if (s_cl[i].fd >= 0 && FD_ISSET(s_cl[i].fd, &rf)) client_read(&s_cl[i]);
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
      if (s_cl[i].fd >= 0 && s_cl[i].dead) client_close(&s_cl[i], "send failed");
    }
    flush_adverts();
    int64_t t = now_ms();
    if (t - last_check >= 1000) {
      last_check = t;
      for (int i = 0; i < MAX_CLIENTS; i++) {
        if (s_cl[i].fd >= 0 && t - s_cl[i].last_ms > CLIENT_IDLE_MS) client_close(&s_cl[i], "idle");
      }
      scan_update();
    }
  }
}

// ---- start -----------------------------------------------------------------------------

static void fmt_mac(char *out, const uint8_t *m) {
  sprintf(out, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static void mdns_add(void) {
  net_status_t ns;
  net_status(&ns);
  uint8_t m[6];
  esp_read_mac(m, ESP_MAC_WIFI_STA);
  char mac[13];
  sprintf(mac, "%02x%02x%02x%02x%02x%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
  mdns_txt_item_t txt[] = {
      {"friendly_name", settings()->name},
      {"version", ESPHOME_VERSION},
      {"mac", mac},
      {"platform", "ESP32"},
      {"board", "esp32dev"},
      {"network", "wifi"},
      {"project_name", "Qingping.Air Monitor Lite"},
      {"project_version", esp_app_get_description()->version},
  };
  esp_err_t e = mdns_service_add(ns.host, "_esphomelib", "_tcp", API_PORT, txt,
                                 sizeof(txt) / sizeof(txt[0]));
  if (e != ESP_OK) ESP_LOGW(TAG, "mdns: %s", esp_err_to_name(e));
}

void btproxy_start(void) {
  for (int i = 0; i < MAX_CLIENTS; i++) s_cl[i].fd = -1;
  for (int i = 0; i < MAX_CONN; i++) conn_free(&s_conn[i]);
  s_tx = xSemaphoreCreateMutex();
  if (!settings()->bt_proxy) {
    // Never used this boot: the controller's and the host's memory go to the heap.
    esp_bt_mem_release(ESP_BT_MODE_BTDM);
    return;
  }
  uint8_t m[6];
  esp_read_mac(m, ESP_MAC_WIFI_STA);
  fmt_mac(s_mac, m);
  esp_read_mac(m, ESP_MAC_BT);
  fmt_mac(s_btmac, m);
  s_q = heap_caps_calloc(QUEUE_LEN, sizeof(advert_t), MALLOC_CAP_SPIRAM);
  if (!s_q) s_q = calloc(QUEUE_LEN, sizeof(advert_t));
  for (int i = 0; i < MAX_CLIENTS; i++) {
    s_cl[i].rx = heap_caps_malloc(RX_CAP, MALLOC_CAP_SPIRAM);
    if (!s_cl[i].rx) s_cl[i].rx = malloc(RX_CAP);
  }
  esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);  // BLE only
  esp_err_t e = nimble_port_init();
  ble_npl_event_init(&s_scan_ev, scan_apply, NULL);
  ble_npl_event_init(&s_op_ev, op_drain, NULL);
  if (e != ESP_OK) {
    ESP_LOGE(TAG, "Bluetooth start failed: %s", esp_err_to_name(e));
    return;
  }
  ble_hs_cfg.sync_cb = on_sync;
  ble_hs_cfg.reset_cb = on_reset;
  nimble_port_freertos_init(host_task);
  s_on = true;
  mdns_add();
  task_create_psram(api_task, "btp_api", 5120, NULL, 4, NULL);  // scans start/stop in the NimBLE host task
}

void btproxy_apply(void) {
  // bt_active / bt_battery: the API task re-checks every second
}

void btproxy_status(btproxy_status_t *o) {
  memset(o, 0, sizeof(*o));
  o->on = s_on;
  o->scanning = s_scanning;
  o->active = s_active;
  o->paused = s_on && s_paused;
  for (int i = 0; i < MAX_CLIENTS; i++) {
    o->clients += s_cl[i].fd >= 0;
    o->subscribed += s_cl[i].fd >= 0 && s_cl[i].sub;
  }
  o->adverts = s_adverts;
  o->sent = s_sent;
  o->dropped = s_dropped;
  for (int i = 0; i < MAX_CONN; i++) o->connections += s_conn[i].state != CS_FREE;
}
