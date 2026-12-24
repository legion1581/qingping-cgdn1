#pragma once

#include "hw/sysbus.h"
#include "hw/hw.h"
#include "hw/registerfields.h"

#define TYPE_ESP32_GPIO "esp32.gpio"
#define ESP32_GPIO(obj)             OBJECT_CHECK(Esp32GpioState, (obj), TYPE_ESP32_GPIO)
#define ESP32_GPIO_GET_CLASS(obj)   OBJECT_GET_CLASS(Esp32GpioClass, obj, TYPE_ESP32_GPIO)
#define ESP32_GPIO_CLASS(klass)     OBJECT_CLASS_CHECK(Esp32GpioClass, klass, TYPE_ESP32_GPIO)

REG32(GPIO_STRAP, 0x0038)

#define ESP32_STRAP_MODE_FLASH_BOOT 0x12
#define ESP32_STRAP_MODE_UART_BOOT  0x0f

#define ESP_GPIO_MAX_PINS 40

/* IO_MUX register bit definitions */
#define ESP_IOMUX_FUN_PD_BIT    7
#define ESP_IOMUX_FUN_PU_BIT    8

typedef struct Esp32GpioState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    MemoryRegion iomux;
    qemu_irq irq;
    uint32_t strap_mode;
    uint32_t strap_offset;

    /* GPIO output loopback state */
    uint32_t gpio_out;
    uint32_t gpio_enable;
    uint32_t gpio_pullup;   /* bitmask: pins with pull-up enabled */
    uint32_t out_off;       /* GPIO_OUT_REG offset */
    uint32_t out_w1ts_off;  /* GPIO_OUT_W1TS_REG offset */
    uint32_t out_w1tc_off;  /* GPIO_OUT_W1TC_REG offset */
    uint32_t enable_off;    /* GPIO_ENABLE_REG offset */
    uint32_t enable_w1ts_off;
    uint32_t enable_w1tc_off;
    uint32_t in_off;        /* GPIO_IN_REG offset */

    /* IO_MUX state */
    uint32_t iomux_regs[ESP_GPIO_MAX_PINS];
    uint32_t num_gpios;

    /*
     * CGDN1 overlay: full register model of the classic ESP32 GPIO block (40 pins,
     * OUT/OUT1, ENABLE/ENABLE1, IN/IN1, interrupt status and per-pin interrupt type,
     * GPIO matrix output selection), pins driven from outside the chip, and a
     * callback when the pad levels change. Enabled by `classic`; the newer chips keep
     * the offset-based loopback model above.
     */
    bool classic;
    uint64_t c_out;
    uint64_t c_enable;
    uint64_t c_ext_mask;   /* pins driven by the board model */
    uint64_t c_ext_level;
    uint64_t c_pullup;     /* from IO_MUX FUN_PU, mapped to GPIO numbers */
    uint64_t c_level;      /* last computed pad level */
    uint64_t c_status;     /* interrupt status */
    uint32_t c_pin[ESP_GPIO_MAX_PINS];
    uint32_t c_func_out_sel[ESP_GPIO_MAX_PINS];
    void (*c_change_cb)(void *opaque, uint64_t level, uint64_t out, uint64_t enable);
    void *c_change_opaque;
} Esp32GpioState;

/* Drive pin `pin` from outside at `level` (0/1); level < 0 releases it. */
void esp32_gpio_drive(Esp32GpioState *s, int pin, int level);
/* Current pad levels of all 40 pins (classic mode). */
uint64_t esp32_gpio_levels(Esp32GpioState *s);
/* GPIO matrix signal routed to output pin `pin` (256 = plain GPIO). */
uint32_t esp32_gpio_out_signal(Esp32GpioState *s, int pin);

typedef struct Esp32GpioClass {
    SysBusDeviceClass parent_class;
} Esp32GpioClass;
