#include "esp_attr.h"
#include "oled.h"

#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "gfx.h"

#define PIN_MOSI 4
#define PIN_SCLK 5
#define PIN_DC 2
#define PIN_CS 15
#define PIN_RST 22

// No DMA: transfers go through the 64-byte SPI buffer. Keeps the driver identical on
// the device and in QEMU (whose SPI model has no DMA), and a frame is only 10 KB.
#define SPI_CHUNK 64

static const char *TAG = "oled";

// Init streams from the stock oled_drive_write_init_command; the closing AF (display on)
// is sent after the first frame, as stock does.
static const uint8_t INIT_GREY[] = {
    0xAE, 0x20, 0x00, 0x81, 0xD0, 0xAD, 0x00, 0xA0, 0xC8, 0xA8, 0x7F, 0xD3, 0x10, 0xD5,
    0x07, 0xD9, 0x40, 0x40, 0x40, 0x05, 0x98, 0x00, 0xDB, 0x2B, 0xDA, 0xC0, 0xA4, 0xA6,
};
static const uint8_t INIT_MONO[] = {
    0xAE, 0x20, 0x81, 0xD0, 0xA0, 0xA6, 0xA9, 0x02, 0xAD, 0x80,
    0xC0, 0xD5, 0xF0, 0xD9, 0x13, 0xDB, 0x2B, 0xDC, 0x35, 0x30,
};

#define MONO_PAGES 20
#define MONO_PAGE_BYTES 128

static spi_device_handle_t s_dev;
static SemaphoreHandle_t s_lock;
static bool s_grey;
EXT_RAM_BSS_ATTR static uint8_t s_pages[MONO_PAGES * MONO_PAGE_BYTES];  // CPU-copied to SPI, no DMA

static void send(const uint8_t *data, size_t len, int dc) {
  gpio_set_level(PIN_DC, dc);
  while (len) {
    size_t n = len > SPI_CHUNK ? SPI_CHUNK : len;
    spi_transaction_t t = {.length = n * 8, .tx_buffer = data};
    spi_device_polling_transmit(s_dev, &t);
    data += n;
    len -= n;
  }
}

static void cmd(uint8_t c) {
  send(&c, 1, 0);
}

static void stream_grey(const uint8_t *fb) {
  cmd(0x00);
  cmd(0x10);
  for (int y = 0; y < GFX_H; y++) {
    send(fb + y * GFX_STRIDE, GFX_STRIDE, 1);  // a frame row is exactly one column
  }
}

static void stream_mono(const uint8_t *fb) {
  memset(s_pages, 0, sizeof(s_pages));
  for (int y = 0; y < GFX_H; y++) {
    const uint8_t *row = fb + y * GFX_STRIDE;
    for (int x = 0; x < GFX_W; x++) {
      uint8_t lvl = (row[x / 2] >> ((x & 1) * 4)) & 0x0F;
      if (lvl >= 4) {
        s_pages[(x / 8) * MONO_PAGE_BYTES + (127 - y)] |= (uint8_t)(1 << (x % 8));
      }
    }
  }
  for (int p = 0; p < MONO_PAGES; p++) {
    const uint8_t addr[] = {0xB0, (uint8_t)p, 0x00, 0x11};
    send(addr, sizeof(addr), 0);
    send(s_pages + p * MONO_PAGE_BYTES, MONO_PAGE_BYTES, 1);
  }
}

static esp_err_t add_device(int mhz) {
  if (mhz <= 0) mhz = s_grey ? 8 : 2;
  spi_device_interface_config_t dev = {
      .clock_speed_hz = mhz * 1000 * 1000,
      .mode = 0,
      .spics_io_num = -1,
      .queue_size = 1,
  };
  return spi_bus_add_device(SPI2_HOST, &dev, &s_dev);
}

void oled_set_clock_mhz(int mhz) {
  if (!s_dev) {
    return;
  }
  xSemaphoreTake(s_lock, portMAX_DELAY);
  spi_bus_remove_device(s_dev);
  s_dev = NULL;
  if (add_device(mhz) != ESP_OK) add_device(0);
  xSemaphoreGive(s_lock);
  ESP_LOGI(TAG, "SPI clock %d MHz", mhz > 0 ? mhz : s_grey ? 8 : 2);
}

esp_err_t oled_init(uint8_t lcd_id) {
  s_grey = (lcd_id == 1);
  s_lock = xSemaphoreCreateMutex();

  gpio_config_t io = {
      .pin_bit_mask = (1ULL << PIN_DC) | (1ULL << PIN_RST) | (1ULL << PIN_CS),
      .mode = GPIO_MODE_OUTPUT,
  };
  gpio_config(&io);
  gpio_set_level(PIN_CS, 0);  // held low for good: toggling it drops command arguments

  spi_bus_config_t bus = {
      .mosi_io_num = PIN_MOSI,
      .miso_io_num = -1,
      .sclk_io_num = PIN_SCLK,
      .quadwp_io_num = -1,
      .quadhd_io_num = -1,
      .max_transfer_sz = SPI_CHUNK,
  };
  esp_err_t e = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_DISABLED);
  if (e != ESP_OK) {
    ESP_LOGE(TAG, "spi bus: %s", esp_err_to_name(e));
    return e;
  }
  e = add_device(0);
  if (e != ESP_OK) {
    ESP_LOGE(TAG, "spi device: %s", esp_err_to_name(e));
    return e;
  }

  // Active-low reset pulse, as stock.
  gpio_set_level(PIN_DC, 0);
  gpio_set_level(PIN_RST, 1);
  vTaskDelay(pdMS_TO_TICKS(2));
  gpio_set_level(PIN_RST, 0);
  vTaskDelay(pdMS_TO_TICKS(5));
  gpio_set_level(PIN_RST, 1);
  vTaskDelay(pdMS_TO_TICKS(2));

  const uint8_t *init = s_grey ? INIT_GREY : INIT_MONO;
  size_t n = s_grey ? sizeof(INIT_GREY) : sizeof(INIT_MONO);
  for (size_t i = 0; i < n; i++) {
    cmd(init[i]);
  }
  uint8_t *blank = heap_caps_calloc(1, GFX_BYTES, MALLOC_CAP_SPIRAM);
  if (!blank) blank = calloc(1, GFX_BYTES);
  if (blank) {
    if (s_grey) {
      stream_grey(blank);
    } else {
      stream_mono(blank);
    }
    free(blank);
  }
  cmd(0xAF);
  ESP_LOGI(TAG, "panel %s (lcd_id %u)", s_grey ? "4-bit grey" : "1-bit", lcd_id);
  return ESP_OK;
}

void oled_show(const uint8_t *fb) {
  if (!s_dev) {
    return;
  }
  xSemaphoreTake(s_lock, portMAX_DELAY);
  if (s_grey) {
    stream_grey(fb);
  } else {
    stream_mono(fb);
  }
  xSemaphoreGive(s_lock);
}

void oled_set_on(bool on) {
  if (!s_dev) {
    return;
  }
  xSemaphoreTake(s_lock, portMAX_DELAY);
  cmd(on ? 0xAF : 0xAE);
  xSemaphoreGive(s_lock);
}

void oled_set_contrast(uint8_t c) {
  if (!s_dev) {
    return;
  }
  xSemaphoreTake(s_lock, portMAX_DELAY);
  const uint8_t b[2] = {0x81, c};
  send(b, 2, 0);
  xSemaphoreGive(s_lock);
}
