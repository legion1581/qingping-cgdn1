/*
 * Qingping Air Monitor Lite (CGDN1) board models for the ESP32 machine.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */
#pragma once

#include "hw/xtensa/esp32.h"
#include "chardev/char.h"

#define TYPE_CGDN1_BOARD "cgdn1.board"
#define TYPE_CGDN1_OLED  "cgdn1.oled"
#define TYPE_CGDN1_I2C   "cgdn1.i2c-dev"

/*
 * Attach the CGDN1 peripherals to the SoC and connect them to the board bridge over
 * `chr` (newline-delimited JSON). Called by the esp32 machine when a chardev with id
 * "cgdn1" exists, e.g. -chardev socket,id=cgdn1,host=127.0.0.1,port=7801
 */
void cgdn1_board_create(Esp32SocState *soc, Chardev *chr);

/* Paravirtual Bluetooth HCI (cgdn1_pvhci.c) over chardev `chr` (H4), created when a
 * chardev with id "bt" exists, e.g. -chardev socket,id=bt,path=/tmp/bt-server-bredrle */
void cgdn1_pvhci_create(Chardev *chr);
