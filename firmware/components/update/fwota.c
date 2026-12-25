#include "fwota.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "inflate.h"

static const char *TAG = "fwota";

#define IN_SZ 4096
#define HEAD_SZ 4096  // staged before the slot is touched, so the app descriptor is checked first
#define WIN_SZ 32768

typedef struct {
  const fwota_src_t *src;
  const esp_partition_t *part;
  uint8_t *in, *head, *win;
  size_t in_pos, in_n, consumed, head_n, out_total;
  uint32_t crc;
  int last_pct;
  bool read_failed, begun, shown;
  esp_ota_handle_t ota;
  esp_err_t err;
  char *why;
  size_t why_len;
} fw_t;

static void fail(fw_t *f, esp_err_t e, const char *msg) {
  if (f->err == ESP_OK) {
    f->err = e;
    snprintf(f->why, f->why_len, "%s", msg);
  }
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n) {
  static const uint32_t t[16] = {0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4,
                                 0x4db26158, 0x5005713c, 0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
                                 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c};
  crc = ~crc;
  while (n--) {
    crc ^= *p++;
    crc = (crc >> 4) ^ t[crc & 15];
    crc = (crc >> 4) ^ t[crc & 15];
  }
  return ~crc;
}

static bool fill(fw_t *f) {
  if (f->consumed >= f->src->in_len) return false;
  size_t want = f->src->in_len - f->consumed;
  if (want > IN_SZ) want = IN_SZ;
  int r = f->src->read(f->src->read_ctx, f->in, want);
  if (r <= 0) {
    f->read_failed = true;
    return false;
  }
  f->in_pos = 0;
  f->in_n = (size_t)r;
  f->consumed += (size_t)r;
  if (f->begun && f->src->progress) {
    int pct = (int)((uint64_t)f->consumed * 100 / f->src->in_len);
    if (pct != f->last_pct) {
      f->last_pct = pct;
      f->src->progress(pct);
    }
  }
  return true;
}

static int get_byte(void *c) {
  fw_t *f = c;
  if (f->in_pos == f->in_n && !fill(f)) return -1;
  return f->in[f->in_pos++];
}

static bool write_out(fw_t *f, const uint8_t *p, size_t n) {
  if (f->out_total + n > f->part->size) {
    fail(f, ESP_ERR_INVALID_SIZE, "the image is larger than the firmware slot");
    return false;
  }
  esp_err_t e = esp_ota_write(f->ota, p, n);
  if (e != ESP_OK) {
    char m[64];
    snprintf(m, sizeof(m), "write failed: %s", esp_err_to_name(e));
    fail(f, e, m);
    return false;
  }
  f->out_total += n;
  return true;
}

// The first HEAD_SZ bytes: check them, then open the slot.
static bool begin(fw_t *f) {
  const esp_app_desc_t *d = (const esp_app_desc_t *)(f->head + 32);
  if (f->head_n < 32 + sizeof(*d) || f->head[0] != 0xE9 || d->magic_word != ESP_APP_DESC_MAGIC_WORD) {
    fail(f, ESP_ERR_OTA_VALIDATE_FAILED, "not an ESP32 application image");
    return false;
  }
  char m[128] = "";
  if (f->src->accept && !f->src->accept(d, f->src->accept_ctx, m, sizeof(m))) {
    fail(f, ESP_ERR_NOT_SUPPORTED, m[0] ? m : "not firmware for this device");
    return false;
  }
  esp_err_t e = esp_ota_begin(f->part, OTA_WITH_SEQUENTIAL_WRITES, &f->ota);
  if (e != ESP_OK) {
    snprintf(m, sizeof(m), "cannot start the update: %s", esp_err_to_name(e));
    fail(f, e, m);
    return false;
  }
  f->begun = f->shown = true;
  ESP_LOGI(TAG, "image %.32s %.32s", d->project_name, d->version);
  if (f->src->progress) f->src->progress(0);
  size_t n = f->head_n;
  f->head_n = 0;
  return write_out(f, f->head, n);
}

static bool put(void *c, const uint8_t *p, size_t n) {
  fw_t *f = c;
  f->crc = crc32_update(f->crc, p, n);
  if (!f->begun) {
    size_t take = HEAD_SZ - f->head_n < n ? HEAD_SZ - f->head_n : n;
    memcpy(f->head + f->head_n, p, take);
    f->head_n += take;
    p += take;
    n -= take;
    if (f->head_n < HEAD_SZ) return true;
    if (!begin(f)) return false;
  }
  return n == 0 || write_out(f, p, n);
}

static bool skip_zstr(fw_t *f) {
  int c;
  while ((c = get_byte(f)) > 0) {
  }
  return c == 0;
}

static void gunzip(fw_t *f) {
  uint8_t h[10];
  h[0] = 0x1f, h[1] = 0x8b;
  for (int i = 2; i < 10; i++) {
    int c = get_byte(f);
    if (c < 0) return fail(f, ESP_ERR_OTA_VALIDATE_FAILED, "the gzip file is cut short");
    h[i] = (uint8_t)c;
  }
  if (h[2] != 8 || (h[3] & 0xe0)) return fail(f, ESP_ERR_OTA_VALIDATE_FAILED, "unsupported gzip file");
  bool ok = true;
  if (h[3] & 4) {  // FEXTRA
    int a = get_byte(f), b = get_byte(f);
    ok = a >= 0 && b >= 0;
    for (int n = a | b << 8; ok && n > 0; n--) ok = get_byte(f) >= 0;
  }
  if (ok && (h[3] & 8)) ok = skip_zstr(f);                        // FNAME
  if (ok && (h[3] & 16)) ok = skip_zstr(f);                       // FCOMMENT
  if (ok && (h[3] & 2)) ok = get_byte(f) >= 0 && get_byte(f) >= 0;  // FHCRC
  if (!ok) return fail(f, ESP_ERR_OTA_VALIDATE_FAILED, "the gzip file is cut short");
  f->win = heap_caps_malloc(WIN_SZ, MALLOC_CAP_SPIRAM);
  if (!f->win) return fail(f, ESP_ERR_NO_MEM, "out of memory");
  long n = inflate_raw(get_byte, f, put, f, f->win, WIN_SZ);
  if (n < 0) {
    if (n == INFLATE_BAD_DATA) fail(f, f->read_failed ? ESP_FAIL : ESP_ERR_OTA_VALIDATE_FAILED,
                                    f->read_failed ? "the transfer broke off" : "the gzip file is damaged");
    return;  // INFLATE_PUT_FAIL: put() already said why
  }
  uint8_t t[8];
  for (int i = 0; i < 8; i++) {
    int c = get_byte(f);
    if (c < 0) return fail(f, f->read_failed ? ESP_FAIL : ESP_ERR_OTA_VALIDATE_FAILED, "the gzip file is cut short");
    t[i] = (uint8_t)c;
  }
  uint32_t crc = t[0] | t[1] << 8 | t[2] << 16 | (uint32_t)t[3] << 24;
  uint32_t size = t[4] | t[5] << 8 | t[6] << 16 | (uint32_t)t[7] << 24;
  if (crc != f->crc || size != (uint32_t)n) fail(f, ESP_ERR_OTA_VALIDATE_FAILED, "the gzip file is damaged (checksum)");
}

static void plain(fw_t *f) {
  // The first buffer is already in; pass it and every later one straight on.
  do {
    if (!put(f, f->in + f->in_pos, f->in_n - f->in_pos)) return;
    f->in_pos = f->in_n;
  } while (fill(f));
  if (f->read_failed) fail(f, ESP_FAIL, "the transfer broke off");
}

esp_err_t fwota_install(const esp_partition_t *part, const fwota_src_t *src, char *why, size_t why_len) {
  fw_t f = {.src = src, .part = part, .last_pct = -1, .why = why, .why_len = why_len};
  why[0] = 0;
  f.in = heap_caps_malloc(IN_SZ, MALLOC_CAP_SPIRAM);
  f.head = heap_caps_malloc(HEAD_SZ, MALLOC_CAP_SPIRAM);
  if (!f.in || !f.head) {
    fail(&f, ESP_ERR_NO_MEM, "out of memory");
  } else if (!fill(&f)) {
    fail(&f, ESP_FAIL, "the transfer broke off");
  } else if (f.in_n >= 2 && f.in[0] == 0x1f && f.in[1] == 0x8b) {
    f.in_pos = 2;
    ESP_LOGI(TAG, "gzipped image, %u bytes", (unsigned)src->in_len);
    gunzip(&f);
  } else {
    plain(&f);
  }
  if (f.err == ESP_OK && !f.begun) begin(&f);  // an image smaller than HEAD_SZ
  if (f.err == ESP_OK) {
    esp_err_t e = esp_ota_end(f.ota);
    f.begun = false;
    if (e != ESP_OK) {
      fail(&f, ESP_ERR_OTA_VALIDATE_FAILED, "the image did not verify");
    } else if ((e = esp_ota_set_boot_partition(part)) != ESP_OK) {
      char m[64];
      snprintf(m, sizeof(m), "cannot select the new slot: %s", esp_err_to_name(e));
      fail(&f, e, m);
    } else {
      ESP_LOGI(TAG, "%u bytes in, %u bytes written to %s", (unsigned)f.consumed, (unsigned)f.out_total, part->label);
    }
  }
  if (f.begun) esp_ota_abort(f.ota);
  if (f.err != ESP_OK && f.shown && src->progress) src->progress(-1);
  heap_caps_free(f.in);
  heap_caps_free(f.head);
  heap_caps_free(f.win);
  return f.err;
}
