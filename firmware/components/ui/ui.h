#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

// Runs the screen, the touch and button handling and the status light. Does not return.
// Power-on: starts the panel and shows the boot logo straight away (stock shows its logo the
// same way); ui_run() replaces it once the rest of start-up is done, after SPLASH_MIN_MS.
void ui_splash(void);
void ui_run(QueueHandle_t touch_q);

// Firmware update progress for the update screen: 0..100 while writing, -1 when it ended
// without installing (the screen closes). Safe to call from any task.
void ui_ota_progress(int pct);
// Iterations of the ui_run loop so far (it runs at least every 20 ms): a liveness check.
uint32_t ui_loop_count(void);

// HomeKit identify: blink the status light white.
void ui_identify(void);

// Starts the screensaver now (web page "Try it"), if the screen is on. Safe from any task.
void ui_saver_now(void);
