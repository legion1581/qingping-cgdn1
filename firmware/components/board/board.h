// CGDN1 board: pins, power, LED, button, the factory record.
// Pin map from the stock 4.8.5 image, confirmed on hardware by nemethhh/esphome-qingping-cgdn1
// and noxend/qingping-cgdn1 (see docs/hardware.md).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define PIN_POWER_LATCH 23  // must be high or the unit switches off on battery
#define PIN_RAIL_A 13       // peripheral rail; powers the PM sensor
#define PIN_RAIL_B 18       // high stops the PM sensor fan (noxend, on hardware)
#define PIN_BUTTON 36       // back button, low while pressed
#define PIN_USB 34          // low while USB power is present
#define PIN_CHARGE 35       // low while charging (on USB)
#define PIN_LED_R 25
#define PIN_LED_G 21
#define PIN_LED_B 19

#define PIN_I2C0_SDA 26  // sensors: SCD40 0x62, SHT4x 0x44, PMSA003I 0x12
#define PIN_I2C0_SCL 27
#define PIN_I2C1_SDA 12  // touch strip controller 0x0C
#define PIN_I2C1_SCL 14
#define PIN_TOUCH_INT 32  // low while the strip has data

void board_init(void);

uint8_t board_lcd_id(void);      // from the factory record; 1 = 4-bit grey panel
const char *board_serial(void);  // "" when the record is missing
bool board_has_factory_record(void);

bool board_usb_present(void);
bool board_charging(void);
bool board_button_pressed(void);

// Battery voltage (mV, ADC1 channel 3 = GPIO39 behind a 1:2 divider), one fresh reading.
int board_battery_mv(void);

void board_pm_power(bool on);
void board_led(uint8_t r, uint8_t g, uint8_t b);  // 0..255 each
// Fades the light to (r, g, b) over ms in the LED controller itself, so it stays smooth while
// the CPU is busy (flash writes). Values are linear light 0..255 (gamma-corrected here). Returns
// at once; a later board_led() or board_led_fade() waits for a running fade to end.
void board_led_fade(uint8_t r, uint8_t g, uint8_t b, int ms);

// Drops the power latch. On battery the unit switches off once the button is released;
// on USB it keeps running (the caller shows a dark "off" state instead).
void board_power_off(void);
