#pragma once
// Writes a firmware image into an OTA slot from a byte stream: the plain .bin,
// or the same image gzipped (.bin.gz, about a third smaller to download). The
// gzip is unpacked on the fly; the slot always receives the plain image, which
// the bootloader checks as before.
#include <stdbool.h>
#include <stddef.h>

#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_partition.h"

// Reads up to max bytes; returns the count, or <= 0 on failure.
typedef int (*fwota_read_fn)(void *ctx, void *buf, size_t max);
// Decides whether the image may go in; fills why when it may not.
typedef bool (*fwota_accept_fn)(const esp_app_desc_t *d, void *ctx, char *why, size_t why_len);

typedef struct {
  fwota_read_fn read;
  void *read_ctx;
  size_t in_len;  // bytes the stream delivers (the file as sent)
  fwota_accept_fn accept;
  void *accept_ctx;
  void (*progress)(int pct);  // 0 once the image is accepted, then by input read
} fwota_src_t;

// Installs and selects the image for the next boot. Errors:
//   ESP_ERR_OTA_VALIDATE_FAILED: not firmware, a broken gzip, or the image did not verify
//   ESP_ERR_NOT_SUPPORTED: accept() refused it
//   ESP_ERR_INVALID_SIZE: does not fit the slot
//   ESP_FAIL: the stream broke off
// why gets a sentence for the user in every case.
esp_err_t fwota_install(const esp_partition_t *part, const fwota_src_t *src, char *why, size_t why_len);
