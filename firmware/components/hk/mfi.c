// Apple Authentication Coprocessor (MFi chip, I2C0 address 0x10) for HomeKit pair setup.
//
// The open esp-homekit-sdk leaves MFi authentication out: its pair setup answers M4 through a
// stub (made weak by firmware/patches/esp-homekit-sdk-mfi-weak.patch) and advertises no
// authentication, so the Home app warns "Uncertified Accessory". Stock 4.8.5 uses the chip on
// the board. This file does what the MFi SDK variant does, after Apple's open-source HomeKit
// ADK (HAP/HAPMFiHWAuth.c, HAP/HAPPairingPairSetup.c, Apache 2.0):
//   - at start: read the chip's protocol version and self-test status; if it is a 3.0 (or
//     2.0C) coprocessor with certificate and key, advertise pairing feature flag ff=1;
//   - pair setup M4 with method "pair setup with auth": challenge = HKDF-SHA512(K,
//     "MFi-Pair-Setup-Salt", "MFi-Pair-Setup-Info", 32 bytes); the chip signs SHA-256 of it
//     (3.0) or SHA-1 (2.0C); M4 then carries kTLVType_EncryptedData = ChaCha20-Poly1305
//     (session key, nonce "PS-Msg04") of {Signature, Certificate}.
#include "mfi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/md.h"
#include "mbedtls/sha1.h"
#include "mbedtls/sha256.h"
#include "sensors.h"

#include <sodium/crypto_aead_chacha20poly1305.h>
#include <esp_hap_database.h>
#include <esp_hap_main.h>
#include <esp_hap_pair_common.h>
#include <esp_hap_pair_setup.h>

static const char *TAG = "mfi";

#define CP_ADDR 0x10
#define REG_DEVICE_VERSION 0x00
#define REG_PROTOCOL_MAJOR 0x02
#define REG_PROTOCOL_MINOR 0x03
#define REG_ERROR 0x05
#define REG_AUTH_CONTROL 0x10
#define REG_RESPONSE_LEN 0x11
#define REG_RESPONSE 0x12
#define REG_CHALLENGE_LEN 0x20
#define REG_CHALLENGE 0x21
#define REG_CERT_LEN 0x30
#define REG_CERT_PART1 0x31
#define REG_SELF_TEST 0x40

#define CERT_MAX 1280

// The chip does not answer (NACK) while asleep or busy (an ECDSA signature takes a while): retry
// for up to this long, as the ADK's platform layer does (1000 tries).
#define CP_RETRY_MS 2000

static i2c_master_dev_handle_t s_dev;
static int s_major;  // 3 (CP 3.0) or 2 (2.0C) once found, 0 = none
static mfi_state_t s_state = MFI_OFF;
static char s_chip[64];  // what was found at start
static char s_last[96];  // result of the last signature request
static int s_retries;    // NACK retries in the current request (diagnostics)

static esp_err_t cp_write(const uint8_t *buf, size_t n) {
  esp_err_t err = ESP_FAIL;
  int64_t end = esp_timer_get_time() + CP_RETRY_MS * 1000LL;
  do {
    err = i2c_master_transmit(s_dev, buf, n, 100);
    if (err == ESP_OK) return ESP_OK;
    s_retries++;
    vTaskDelay(1);
  } while (esp_timer_get_time() < end);
  return err;
}

static esp_err_t cp_read(uint8_t reg, uint8_t *out, size_t n) {
  esp_err_t err = cp_write(&reg, 1);
  if (err != ESP_OK) return err;
  int64_t end = esp_timer_get_time() + CP_RETRY_MS * 1000LL;
  do {
    err = i2c_master_receive(s_dev, out, n, 200);
    if (err == ESP_OK) return ESP_OK;
    s_retries++;
    vTaskDelay(1);
  } while (esp_timer_get_time() < end);
  return err;
}

#define FAIL(...)                                    \
  do {                                               \
    snprintf(s_last, sizeof(s_last), __VA_ARGS__);   \
    ESP_LOGE(TAG, "%s", s_last);                     \
    return -1;                                       \
  } while (0)

// HKDF-SHA512 (RFC 5869) for one output block (n <= 64).
static void hkdf_sha512(const char *salt, const uint8_t *ikm, size_t ikm_len, const char *info, uint8_t *out,
                        size_t n) {
  const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA512);
  uint8_t prk[64], t[64];
  mbedtls_md_hmac(md, (const uint8_t *)salt, strlen(salt), ikm, ikm_len, prk);
  mbedtls_md_context_t c;
  mbedtls_md_init(&c);
  mbedtls_md_setup(&c, md, 1);
  mbedtls_md_hmac_starts(&c, prk, sizeof(prk));
  mbedtls_md_hmac_update(&c, (const uint8_t *)info, strlen(info));
  const uint8_t one = 1;
  mbedtls_md_hmac_update(&c, &one, 1);
  mbedtls_md_hmac_finish(&c, t);
  mbedtls_md_free(&c);
  memcpy(out, t, n);
}

mfi_state_t mfi_init(bool enable) {
  if (!enable) {
    s_state = MFI_OFF;
    return s_state;
  }
  i2c_master_bus_handle_t bus = sensors_i2c_bus();
  if (!bus) {
    s_state = MFI_NONE;
    return s_state;
  }
  i2c_device_config_t cfg = {
      .dev_addr_length = I2C_ADDR_BIT_LEN_7,
      .device_address = CP_ADDR,
      .scl_speed_hz = 20000,  // the bus speed stock uses
  };
  if (i2c_master_bus_add_device(bus, &cfg, &s_dev) != ESP_OK) {
    s_state = MFI_NONE;
    return s_state;
  }
  uint8_t ver = 0, major = 0, minor = 0, err = 0, st = 0;
  if (cp_read(REG_DEVICE_VERSION, &ver, 1) != ESP_OK || cp_read(REG_PROTOCOL_MAJOR, &major, 1) != ESP_OK ||
      cp_read(REG_PROTOCOL_MINOR, &minor, 1) != ESP_OK) {
    ESP_LOGW(TAG, "no authentication coprocessor answering at 0x%02x", CP_ADDR);
    s_state = MFI_NONE;
    return s_state;
  }
  if (major == 2) {  // 2.0C: start the certificate / key self test first
    const uint8_t run[2] = {REG_SELF_TEST, 0x01};
    cp_write(run, sizeof(run));
  }
  cp_read(REG_SELF_TEST, &st, 1);
  cp_read(REG_ERROR, &err, 1);
  ESP_LOGI(TAG, "coprocessor: device version 0x%02x, protocol %u.%u, self test 0x%02x, error 0x%02x", ver, major,
           minor, st, err);
  snprintf(s_chip, sizeof(s_chip), "device 0x%02x, protocol %u.%u, self test 0x%02x, error 0x%02x", ver, major, minor,
           st, err);
  if ((major != 2 && major != 3) || !(st & 0x80) || !(st & 0x40)) {
    s_state = MFI_NONE;  // e.g. the simulator: answers, but all zeros
    return s_state;
  }
  s_major = major;
  hap_priv.features |= HAP_FF_HARDWARE_AUTH;  // mDNS "ff=1": the Home app asks for MFi auth
  s_state = MFI_READY;
  return s_state;
}

mfi_state_t mfi_state(void) {
  return s_state;
}

const char *mfi_chip_info(void) {
  return s_chip;
}

const char *mfi_last_result(void) {
  return s_last;
}

static int cp_certificate(uint8_t *out, size_t max) {
  uint8_t b[2];
  esp_err_t e;
  if ((e = cp_read(REG_CERT_LEN, b, 2)) != ESP_OK) FAIL("certificate length read: %s", esp_err_to_name(e));
  int len = (b[0] << 8) | b[1];
  if (len <= 0 || (size_t)len > max || (s_major == 3 && (len < 607 || len > 609))) FAIL("certificate length %d", len);
  for (int off = 0, part = 0; off < len; part++) {
    int n = len - off > 128 ? 128 : len - off;
    if ((e = cp_read(REG_CERT_PART1 + part, out + off, n)) != ESP_OK)
      FAIL("certificate part %d read: %s", part + 1, esp_err_to_name(e));
    off += n;
  }
  return len;
}

static int cp_sign(const uint8_t *challenge, size_t n, uint8_t *sig, size_t max) {
  esp_err_t e;
  uint8_t err = 0;
  cp_read(REG_ERROR, &err, 1);  // reading clears it (the ADK does this first too)
  if (s_major == 3) {
    uint8_t w[1 + 32] = {REG_CHALLENGE};
    mbedtls_sha256(challenge, n, w + 1, 0);
    if ((e = cp_write(w, sizeof(w))) != ESP_OK) FAIL("challenge write: %s", esp_err_to_name(e));
  } else {
    const uint8_t l[3] = {REG_CHALLENGE_LEN, 0, 20};
    uint8_t w[1 + 20] = {REG_CHALLENGE};
    mbedtls_sha1(challenge, n, w + 1);
    const uint8_t rl[3] = {REG_RESPONSE_LEN, 0, 0x80};
    if (cp_write(l, sizeof(l)) != ESP_OK || cp_write(w, sizeof(w)) != ESP_OK || cp_write(rl, sizeof(rl)) != ESP_OK)
      FAIL("2.0C challenge write failed");
  }
  const uint8_t start[2] = {REG_AUTH_CONTROL, 0x01};  // PROC_CONTROL: generate the signature
  if ((e = cp_write(start, sizeof(start))) != ESP_OK) FAIL("start write: %s", esp_err_to_name(e));
  uint8_t st = 0;
  if ((e = cp_read(REG_AUTH_CONTROL, &st, 1)) != ESP_OK) FAIL("status read: %s", esp_err_to_name(e));
  if (st != 0x10) {
    err = 0;
    cp_read(REG_ERROR, &err, 1);
    FAIL("signature status 0x%02x (error 0x%02x)", st, err);
  }
  uint8_t b[2];
  if ((e = cp_read(REG_RESPONSE_LEN, b, 2)) != ESP_OK) FAIL("signature length read: %s", esp_err_to_name(e));
  int len = (b[0] << 8) | b[1];
  if (len <= 0 || (size_t)len > max || (s_major == 3 && len != 64)) FAIL("signature length %d", len);
  if ((e = cp_read(REG_RESPONSE, sig, len)) != ESP_OK) FAIL("signature read: %s", esp_err_to_name(e));
  if ((e = cp_read(REG_ERROR, &err, 1)) != ESP_OK || err) FAIL("after signing: error 0x%02x (%s)", err, esp_err_to_name(e));
  return len;
}

// Called by the SDK's pair setup after building M4 (State, Proof) in tlv_data.
int hap_pair_setup_manage_mfi_auth(pair_setup_ctx_t *ps_ctx, hap_tlv_data_t *tlv_data, hap_tlv_error_t *tlv_error) {
  if (ps_ctx->method != HAP_METHOD_PAIR_SETUP) {  // method 0: the controller asked for no MFi auth
    ESP_LOGW(TAG, "pair setup without MFi authentication (method %u)", ps_ctx->method);
    return ESP_OK;
  }
  if (s_state != MFI_READY) {
    snprintf(s_last, sizeof(s_last), "asked for, but no coprocessor");
    ESP_LOGE(TAG, "pair setup with MFi authentication asked for, but no coprocessor");
    *tlv_error = kTLVError_Unknown;
    return HAP_FAIL;
  }
  int64_t t0 = esp_timer_get_time();
  s_retries = 0;
  // Sub-TLV: Signature (<= 128 + 2) and Certificate (<= CERT_MAX + 3 * 6), then the 16-byte tag.
  const size_t cap = 2 + 128 + CERT_MAX + 6 * 6 + 16;
  uint8_t *sub = malloc(cap), *cert = malloc(CERT_MAX);
  int ret = HAP_FAIL;
  *tlv_error = kTLVError_Unknown;
  if (!sub || !cert) {
    snprintf(s_last, sizeof(s_last), "out of memory");
    goto out;
  }

  uint8_t challenge[32], sig[128];
  hkdf_sha512("MFi-Pair-Setup-Salt", (const uint8_t *)ps_ctx->shared_secret, ps_ctx->secret_len,
              "MFi-Pair-Setup-Info", challenge, sizeof(challenge));
  int sig_len = cp_sign(challenge, sizeof(challenge), sig, sizeof(sig));
  int cert_len = sig_len > 0 ? cp_certificate(cert, CERT_MAX) : -1;
  if (sig_len <= 0 || cert_len <= 0) {
    size_t l = strlen(s_last);
    snprintf(s_last + l, sizeof(s_last) - l, " (%lld ms, %d retries)", (long long)((esp_timer_get_time() - t0) / 1000),
             s_retries);
    goto out;
  }
  hap_tlv_data_t st = {.bufptr = sub, .bufsize = (int)cap - 16, .curlen = 0};
  if (add_tlv(&st, kTLVType_Signature, sig_len, sig) < 0 || add_tlv(&st, kTLVType_Certificate, cert_len, cert) < 0) {
    snprintf(s_last, sizeof(s_last), "sub-TLV too large");
    goto out;
  }
  uint8_t nonce[12] = {0};
  memcpy(nonce + 4, PS_NONCE1, 8);  // "PS-Msg04"
  unsigned long long tag_len = 16;
  crypto_aead_chacha20poly1305_ietf_encrypt_detached(sub, sub + st.curlen, &tag_len, sub, st.curlen, NULL, 0,
                                                     NULL, nonce, ps_ctx->session_key);
  if (add_tlv(tlv_data, kTLVType_EncryptedData, st.curlen + 16, sub) < 0) {
    snprintf(s_last, sizeof(s_last), "M4 does not fit the response buffer (%d of %d B used)", tlv_data->curlen,
             tlv_data->bufsize);
    ESP_LOGE(TAG, "%s", s_last);
    goto out;
  }
  snprintf(s_last, sizeof(s_last), "OK: signature %d B, certificate %d B (%lld ms, %d retries)", sig_len, cert_len,
           (long long)((esp_timer_get_time() - t0) / 1000), s_retries);
  ESP_LOGI(TAG, "pair setup M4: %s", s_last);
  ret = ESP_OK;
out:
  free(sub);
  free(cert);
  return ret;
}
