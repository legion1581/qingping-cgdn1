// Simulator only (CONFIG_CGDN1_BT_PVHCI): QEMU has no ESP32 Bluetooth controller. The
// controller and VHCI entry points NimBLE calls are wrapped (-Wl,--wrap, CMakeLists.txt) to
// move H4 HCI packets through the simulator's paravirtual HCI device instead
// (sim/qemu/overlay/hw/xtensa/cgdn1_pvhci.c), which hands them to BlueZ's btvirt. Never in a
// release build: on a real chip this address is no such device (sdkconfig.release).
#include <stdint.h>
#include "esp_bt.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define PV_BASE 0x3ff7e000
#define PV_REG(o) (*(volatile uint32_t *)(PV_BASE + (o)))
#define PV_TX_ADDR 0x00
#define PV_TX_LEN 0x04
#define PV_RX_LEN 0x08
#define PV_RX_ACK 0x0c
#define PV_RXWIN 0x100

static const esp_vhci_host_callback_t *s_cb;
static volatile esp_bt_controller_status_t s_status = ESP_BT_CONTROLLER_STATUS_IDLE;
static uint8_t s_rx[1100];

static void rx_task(void *arg) {
  for (;;) {
    uint32_t n = PV_REG(PV_RX_LEN);
    if (!n) {
      vTaskDelay(1);
      continue;
    }
    if (n > sizeof(s_rx)) n = sizeof(s_rx);
    volatile const uint8_t *w = (volatile const uint8_t *)(PV_BASE + PV_RXWIN);
    for (uint32_t i = 0; i < n; i++) s_rx[i] = w[i];
    PV_REG(PV_RX_ACK) = 1;
    if (s_cb && s_cb->notify_host_recv) s_cb->notify_host_recv(s_rx, (uint16_t)n);
  }
}

esp_err_t __wrap_esp_bt_controller_init(esp_bt_controller_config_t *cfg) {
  static bool task;
  if (!task) {
    task = true;
    xTaskCreate(rx_task, "pvhci", 3072, NULL, 19, NULL);
  }
  s_status = ESP_BT_CONTROLLER_STATUS_INITED;
  ESP_LOGW("pvhci", "simulator Bluetooth (paravirtual HCI)");
  return ESP_OK;
}
esp_err_t __wrap_esp_bt_controller_deinit(void) {
  s_status = ESP_BT_CONTROLLER_STATUS_IDLE;
  return ESP_OK;
}
esp_err_t __wrap_esp_bt_controller_enable(esp_bt_mode_t mode) {
  s_status = ESP_BT_CONTROLLER_STATUS_ENABLED;
  return ESP_OK;
}
esp_err_t __wrap_esp_bt_controller_disable(void) {
  s_status = ESP_BT_CONTROLLER_STATUS_INITED;
  return ESP_OK;
}
esp_bt_controller_status_t __wrap_esp_bt_controller_get_status(void) {
  return s_status;
}
bool __wrap_esp_vhci_host_check_send_available(void) {
  return true;
}
void __wrap_esp_vhci_host_send_packet(uint8_t *data, uint16_t len) {
  PV_REG(PV_TX_ADDR) = (uint32_t)data;
  PV_REG(PV_TX_LEN) = len;  // sends it (the device has copied the packet)
  // The real controller signals that it can take the next packet; NimBLE's VHCI transport
  // waits for that before every send.
  if (s_cb && s_cb->notify_host_send_available) s_cb->notify_host_send_available();
}
esp_err_t __wrap_esp_vhci_host_register_callback(const esp_vhci_host_callback_t *cb) {
  s_cb = cb;
  return ESP_OK;
}
