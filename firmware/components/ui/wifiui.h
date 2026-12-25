// Joining a Wi-Fi network from the screen (Settings > Network > Join network): the networks
// found, strongest first; a secure one opens a keyboard played along the touch strip (slide to a
// character, lift to type it). Also "Set up with phone" (a QR code joins the setup access point,
// a second opens its page) and the router's WPS button. The saved network stays until the new
// one has connected. Runs in the ui task until done, then returns.
#pragma once

#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

void wifi_join(QueueHandle_t touch_q, uint8_t *fb, void (*show)(const uint8_t *fb));

// The HomeKit setup QR code and code, for the Home app (Settings > HomeKit > Show QR code, while
// not paired). Until a touch, two minutes, or the Home app has paired.
void homekit_qr(QueueHandle_t touch_q, uint8_t *fb, void (*show)(const uint8_t *fb));
