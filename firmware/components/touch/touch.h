// Touch strip: ATtiny814 at 0x0C on I2C1 (SDA 12, SCL 14, 400 kHz), INT on GPIO32 (low while
// it has data). A plain 2-byte read returns the finger position (about 0x09 at the right end
// to 0xE1 at the left end) and a flags byte (bit 7 = finger down, low nibble = direction
// 0x08 toward the left / 0x04 toward the right).
// Gestures are decoded here, as stock does (measured on stock 4.8.5 in the simulator): a
// moving finger is a drag the page follows (TOUCH_DRAG once, then touch_travel()), ended by
// TOUCH_RELEASE with its travel and speed; a still touch is a tap (< 25 units) on release.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

typedef enum {
  TOUCH_TAP,      // still touch, on release
  TOUCH_DRAG,     // the finger started moving (sent once); follow it with touch_travel()
  TOUCH_RELEASE,  // a drag ended: travel and speed
  TOUCH_LONG,  // still finger held 0.7 s (sent once, while still held)
  TOUCH_HOLD,  // still finger held 7 s (stock: hold an end to reset the network)
} touch_kind_t;

typedef struct {
  touch_kind_t kind;
  uint8_t zone;    // where the finger went down: 0 right end, 1 middle, 2 left end
  uint8_t pos;     // where the finger went down
  int16_t travel;  // release: last - first position (+ = toward the left end)
  int16_t speed;   // release: position change over the last 100 ms (+ = toward the left end)
} touch_event_t;

// Starts the reader task; events are posted to `q` (touch_event_t items).
void touch_start(QueueHandle_t q);

// While a drag is on: true, and the finger's travel from where it went down (+ = toward the
// left end). False once the finger is up.
bool touch_travel(int *travel);

// True while a finger is on the strip (as the reader saw it, every 10 ms): for games.
bool touch_down(void);
// Finger landings counted by the reader: a game compares it between frames so no press is lost.
uint32_t touch_presses(void);
// Last raw reading, for diagnostics.
void touch_last(uint8_t *pos, uint8_t *flags);
