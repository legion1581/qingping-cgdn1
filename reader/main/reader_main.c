// CGDN1 flash reader.
//
// A throwaway app that the stock firmware's own OTA (MQTT type "23") writes into the inactive
// slot. It boots there, joins Wi-Fi, reads the whole 4 MB SPI flash and streams it to a PC, so
// a converted unit can be fully backed up without opening the case.
//
// It never leaves the unit stuck in the reader. Once the PC has confirmed the dump (CRC
// checked, file written), or after CONFIG_CGDN1_READER_GIVE_UP_S (15 min) without a confirmed dump (wrong Wi-Fi,
// receiver not running), it points otadata back at the other slot, the stock firmware that
// installed it, and restarts. That otadata record is its only flash write, made after the
// dump has been read.
//
// Wire format to the receiver (tools/dump_receiver.py), little-endian:
//   "CGDN1DMP"            8 bytes magic
//   version(1)=1  pad(3)
//   flash_size(4) = N
//   N bytes                raw flash, offset 0..N (bootloader, both app slots, nvs, factory_nvs,
//                          nvs_keys, minvs, factory record)
//   crc32(4)               zlib CRC-32 of the N bytes, for an independent integrity check
// The receiver answers "OK" once its CRC matches and the file is on disk.
#include <string.h>

#include "esp_event.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_rom_gpio.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "hal/gpio_hal.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"
#include "soc/gpio_reg.h"
#include "soc/gpio_sig_map.h"

#define PIN_POWER_LATCH 23
#define PIN_LED_R 25
#define PIN_LED_G 21
#define CHUNK 4096
#define READER_GIVE_UP_S CONFIG_CGDN1_READER_GIVE_UP_S

static const char *TAG = "reader";
static EventGroupHandle_t s_wifi;
#define GOT_IP BIT0

// Hold the power latch before IDF init finishes, so a unit on battery does not switch off
// mid-dump (on USB power it stays on regardless). Same early constructor as the main firmware.
static void __attribute__((constructor)) reader_latch_early(void) {
  esp_rom_gpio_pad_select_gpio(PIN_POWER_LATCH);
  esp_rom_gpio_connect_out_signal(PIN_POWER_LATCH, SIG_GPIO_OUT_IDX, false, false);
  REG_WRITE(GPIO_OUT_W1TS_REG, 1u << PIN_POWER_LATCH);
  REG_WRITE(GPIO_ENABLE_W1TS_REG, 1u << PIN_POWER_LATCH);
}

static void led(int pin, int on) {
  esp_rom_gpio_pad_select_gpio(pin);
  esp_rom_gpio_connect_out_signal(pin, SIG_GPIO_OUT_IDX, false, false);
  REG_WRITE(GPIO_ENABLE_W1TS_REG, 1u << pin);
  REG_WRITE(on ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, 1u << pin);
}

static uint32_t crc32_step(uint32_t crc, const uint8_t *p, size_t n) {
  static const uint32_t t[16] = {  // nibble table, reflected poly 0xEDB88320 (zlib CRC-32)
      0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158,
      0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4,
      0xA00AE278, 0xBDBDF21C};
  for (size_t i = 0; i < n; i++) {
    crc ^= p[i];
    crc = (crc >> 4) ^ t[crc & 0xF];
    crc = (crc >> 4) ^ t[crc & 0xF];
  }
  return crc;
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
    esp_wifi_connect();
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    ESP_LOGW(TAG, "disconnected, retrying");
    esp_wifi_connect();
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    const ip_event_got_ip_t *e = data;
    ESP_LOGI(TAG, "got ip " IPSTR, IP2STR(&e->ip_info.ip));
    xEventGroupSetBits(s_wifi, GOT_IP);
  }
}

static void wifi_up(void) {
  s_wifi = xEventGroupCreate();
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  esp_netif_create_default_wifi_sta();
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));
  esp_wifi_set_storage(WIFI_STORAGE_RAM);  // never write Wi-Fi state into the stock nvs
  esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
  esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
  wifi_config_t wc = {0};
  strlcpy((char *)wc.sta.ssid, CONFIG_CGDN1_READER_WIFI_SSID, sizeof(wc.sta.ssid));
  strlcpy((char *)wc.sta.password, CONFIG_CGDN1_READER_WIFI_PASSWORD, sizeof(wc.sta.password));
  wc.sta.threshold.authmode =
      strlen(CONFIG_CGDN1_READER_WIFI_PASSWORD) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
  ESP_ERROR_CHECK(esp_wifi_start());
  ESP_LOGI(TAG, "joining %s", CONFIG_CGDN1_READER_WIFI_SSID);
}

// send() everything or return -1.
static int send_all(int s, const void *buf, size_t n) {
  const uint8_t *p = buf;
  while (n) {
    int w = send(s, p, n, 0);
    if (w <= 0) {
      return -1;
    }
    p += w;
    n -= w;
  }
  return 0;
}

// One attempt: connect, send header + flash + crc. Returns 0 on success.
static int dump_once(void) {
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(CONFIG_CGDN1_READER_PORT)};
  inet_pton(AF_INET, CONFIG_CGDN1_READER_HOST, &a.sin_addr);
  int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0) {
    return -1;
  }
  if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
    ESP_LOGW(TAG, "connect %s:%d failed (errno %d)", CONFIG_CGDN1_READER_HOST,
             CONFIG_CGDN1_READER_PORT, errno);
    close(s);
    return -1;
  }
  const uint32_t size = CONFIG_CGDN1_READER_FLASH_SIZE;
  uint8_t hdr[16] = {'C', 'G', 'D', 'N', '1', 'D', 'M', 'P', 1, 0, 0, 0};
  memcpy(hdr + 12, &size, 4);
  if (send_all(s, hdr, sizeof(hdr))) {
    close(s);
    return -1;
  }
  static uint8_t buf[CHUNK];
  uint32_t crc = 0xFFFFFFFF;
  for (uint32_t off = 0; off < size; off += CHUNK) {
    uint32_t n = size - off < CHUNK ? size - off : CHUNK;
    esp_err_t e = esp_flash_read(NULL, buf, off, n);  // NULL = default chip, raw physical read
    if (e != ESP_OK) {
      ESP_LOGE(TAG, "flash read at 0x%06lx failed: %s", (unsigned long)off, esp_err_to_name(e));
      close(s);
      return -1;
    }
    if (send_all(s, buf, n)) {
      ESP_LOGW(TAG, "send failed at 0x%06lx", (unsigned long)off);
      close(s);
      return -1;
    }
    crc = crc32_step(crc, buf, n);
    if ((off & 0x3FFFF) == 0) {
      ESP_LOGI(TAG, "sent 0x%06lx / 0x%06lx", (unsigned long)off, (unsigned long)size);
    }
  }
  crc ^= 0xFFFFFFFF;
  if (send_all(s, &crc, 4)) {
    close(s);
    return -1;
  }
  ESP_LOGI(TAG, "dump sent, %lu bytes, crc32 %08lx; waiting for the receiver",
           (unsigned long)size, (unsigned long)crc);
  // Half-close so the peer sees the end, then wait for its "OK" (CRC matched, file written).
  shutdown(s, SHUT_WR);
  struct timeval tv = {.tv_sec = 30};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  char reply[8] = {0};
  int got = 0;
  for (int r; got < (int)sizeof(reply) - 1 &&
              (r = recv(s, reply + got, sizeof(reply) - 1 - got, 0)) > 0;) {
    got += r;
  }
  close(s);
  if (strncmp(reply, "OK", 2) != 0) {
    ESP_LOGW(TAG, "receiver did not confirm the dump");
    return -1;
  }
  ESP_LOGI(TAG, "receiver confirmed the dump");
  return 0;
}

static int64_t elapsed_s(void) { return esp_timer_get_time() / 1000000; }

// Boot the other slot (the stock firmware that installed us) and restart.
static void back_to_stock(void) {
  const esp_partition_t *stock = esp_ota_get_next_update_partition(NULL);
  esp_err_t e = stock ? esp_ota_set_boot_partition(stock) : ESP_ERR_NOT_FOUND;
  if (e != ESP_OK) {
    // The other slot does not hold a valid image: stay here rather than brick the boot.
    ESP_LOGE(TAG, "cannot boot the other slot: %s; staying in the reader", esp_err_to_name(e));
    for (;;) {
      led(PIN_LED_R, 1);
      vTaskDelay(pdMS_TO_TICKS(1000));
    }
  }
  ESP_LOGI(TAG, "restarting into %s", stock->label);
  vTaskDelay(pdMS_TO_TICKS(500));
  esp_restart();
}

void app_main(void) {
  uint8_t mac[6] = {0};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  ESP_LOGI(TAG, "CGDN1 flash reader, Wi-Fi MAC %02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2],
           mac[3], mac[4], mac[5]);
  led(PIN_LED_G, 1);  // green on: working
  wifi_up();
  if (!(xEventGroupWaitBits(s_wifi, GOT_IP, pdFALSE, pdTRUE, pdMS_TO_TICKS(READER_GIVE_UP_S * 1000)) &
        GOT_IP)) {
    ESP_LOGE(TAG, "no Wi-Fi after %d s; giving up", READER_GIVE_UP_S);
    back_to_stock();
  }
  while (dump_once() != 0) {
    if (elapsed_s() > READER_GIVE_UP_S) {
      ESP_LOGE(TAG, "no confirmed dump after %d s; giving up", READER_GIVE_UP_S);
      back_to_stock();
    }
    led(PIN_LED_R, 1);  // red: last attempt failed; keep retrying (receiver may not be up yet)
    vTaskDelay(pdMS_TO_TICKS(2000));
    led(PIN_LED_R, 0);
  }
  // Done: blink green for a few seconds so it is obvious on the device, then back to stock.
  for (int i = 0; i < 6; i++) {
    led(PIN_LED_G, 0);
    vTaskDelay(pdMS_TO_TICKS(300));
    led(PIN_LED_G, 1);
    vTaskDelay(pdMS_TO_TICKS(300));
  }
  back_to_stock();
}
