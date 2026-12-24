# Paravirtual Bluetooth controller shim (stock 4.8.5, simulator only)

QEMU emulates no ESP32 Bluetooth controller. This shim replaces the stock firmware's
controller entry points with code that moves H4 HCI packets through the simulator's
`cgdn1.pvhci` device (sim/qemu/overlay/hw/xtensa/cgdn1_pvhci.c) to BlueZ's `btvirt`.
The stock Bluedroid host stack and everything above it run unchanged.

Stock 4.8.5 (Sparrow_v1.0.2-264-g6c0ce49) addresses, found by matching an ESP-IDF v4.0.4
Bluedroid reference build (structure and call patterns, no symbols in stock):

| Address    | Stock function                       | Replaced by                          |
|------------|--------------------------------------|--------------------------------------|
| 0x401C26D8 | esp_vhci_host_check_send_available   | return true                          |
| 0x401C26E4 | esp_vhci_host_send_packet            | write packet address/length to device|
| 0x401C2708 | esp_vhci_host_register_callback      | keep the callback pointer            |
| 0x401C27BC | esp_bt_controller_init               | start the RX task (body = the shim)  |
| 0x401C298C | esp_bt_controller_enable             | status = ENABLED                     |
| 0x401C2B34 | esp_bt_controller_get_status         | status from the device               |
| 0x40095500 | xTaskCreatePinnedToCore (called)     |                                      |
| 0x400960F8 | vTaskDelay (called)                  |                                      |
| 0x3F43F1FD | "btController" (task name, reused)   |                                      |

`build.sh` assembles `shim.S` with `link.ld` (every piece at its stock address) and
writes `stock-4.8.5.json` ({address: hex bytes}), which `tools/stock_sim_patch.py` applies.
