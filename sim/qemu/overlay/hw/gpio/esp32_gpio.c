/*
 * ESP32 GPIO emulation
 *
 * Copyright (c) 2019 Espressif Systems (Shanghai) Co. Ltd.
 * CGDN1 overlay (classic ESP32 register model): qingping_cgdn1 project.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "hw/hw.h"
#include "hw/sysbus.h"
#include "hw/registerfields.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "hw/gpio/esp32_gpio.h"

/* ---------------------------------------------------------------------------------
 * Classic ESP32 register map (ESP-IDF soc/esp32/include/soc/gpio_struct.h)
 * ------------------------------------------------------------------------------- */
#define C_OUT           0x04
#define C_OUT_W1TS      0x08
#define C_OUT_W1TC      0x0c
#define C_OUT1          0x10
#define C_OUT1_W1TS     0x14
#define C_OUT1_W1TC     0x18
#define C_ENABLE        0x20
#define C_ENABLE_W1TS   0x24
#define C_ENABLE_W1TC   0x28
#define C_ENABLE1       0x2c
#define C_ENABLE1_W1TS  0x30
#define C_ENABLE1_W1TC  0x34
#define C_IN            0x3c
#define C_IN1           0x40
#define C_STATUS        0x44
#define C_STATUS_W1TS   0x48
#define C_STATUS_W1TC   0x4c
#define C_STATUS1       0x50
#define C_STATUS1_W1TS  0x54
#define C_STATUS1_W1TC  0x58
#define C_ACPU_INT      0x60
#define C_PCPU_INT      0x68
#define C_ACPU_INT1     0x74
#define C_PCPU_INT1     0x7c
#define C_PIN0          0x88
#define C_FUNC_OUT_SEL0 0x530

#define PIN_INT_TYPE(v)  (((v) >> 7) & 0x7)
#define PIN_INT_ENA(v)   (((v) >> 13) & 0x1f)
#define INT_ENA_APP      0x01
#define INT_ENA_PRO      0x04

#define LO32(v)  ((uint32_t)(v))
#define HI8(v)   ((uint32_t)(((v) >> 32) & 0xff))
#define ALL_PINS ((1ull << 40) - 1)

/* IO_MUX register offset -> GPIO number (ESP32 io_mux_reg.h), -1 = none */
static const int8_t classic_iomux_pin[] = {
    -1, 36, 37, 38, 39, 34, 35, 32, 33, 25, 26, 27, 14, 12, 13, 15,
     2,  0,  4, 16, 17,  9, 10, 11,  6,  7,  8,  5, 18, 19, 20, 21,
    22,  3,  1, 23, 24,
};

static uint64_t classic_pad_levels(Esp32GpioState *s)
{
    uint64_t driven_out = s->c_out & s->c_enable;
    uint64_t idle = s->c_pullup & ~s->c_enable;
    uint64_t lvl = driven_out | idle;
    return ((lvl & ~s->c_ext_mask) | (s->c_ext_level & s->c_ext_mask)) & ALL_PINS;
}

static uint64_t classic_int_mask(Esp32GpioState *s, uint8_t ena_bits)
{
    uint64_t m = 0;
    for (int pin = 0; pin < ESP_GPIO_MAX_PINS; pin++) {
        if (PIN_INT_ENA(s->c_pin[pin]) & ena_bits) {
            m |= 1ull << pin;
        }
    }
    return m;
}

static void classic_update_irq(Esp32GpioState *s)
{
    uint64_t pending = s->c_status & classic_int_mask(s, INT_ENA_PRO | INT_ENA_APP);
    qemu_set_irq(s->irq, pending != 0);
}

/* Recompute pad levels, latch edge/level interrupts, notify the board on change. */
static void classic_update(Esp32GpioState *s)
{
    uint64_t old = s->c_level;
    uint64_t lvl = classic_pad_levels(s);
    uint64_t rise = ~old & lvl;
    uint64_t fall = old & ~lvl;
    s->c_level = lvl;

    for (int pin = 0; pin < ESP_GPIO_MAX_PINS; pin++) {
        uint64_t bit = 1ull << pin;
        bool hit = false;
        switch (PIN_INT_TYPE(s->c_pin[pin])) {
        case 1: hit = rise & bit; break;
        case 2: hit = fall & bit; break;
        case 3: hit = (rise | fall) & bit; break;
        case 4: hit = !(lvl & bit); break;
        case 5: hit = lvl & bit; break;
        default: break;
        }
        if (hit) {
            s->c_status |= bit;
        }
    }
    classic_update_irq(s);

    if (s->c_change_cb && (old != lvl)) {
        s->c_change_cb(s->c_change_opaque, lvl, s->c_out, s->c_enable);
    }
}

static uint64_t classic_read(Esp32GpioState *s, hwaddr addr)
{
    if (addr >= C_PIN0 && addr < C_PIN0 + 4 * ESP_GPIO_MAX_PINS) {
        return s->c_pin[(addr - C_PIN0) / 4];
    }
    if (addr >= C_FUNC_OUT_SEL0 && addr < C_FUNC_OUT_SEL0 + 4 * ESP_GPIO_MAX_PINS) {
        return s->c_func_out_sel[(addr - C_FUNC_OUT_SEL0) / 4];
    }
    switch (addr) {
    case A_GPIO_STRAP: return s->strap_mode;
    case C_OUT:        return LO32(s->c_out);
    case C_OUT1:       return HI8(s->c_out);
    case C_ENABLE:     return LO32(s->c_enable);
    case C_ENABLE1:    return HI8(s->c_enable);
    case C_IN:         return LO32(s->c_level);
    case C_IN1:        return HI8(s->c_level);
    case C_STATUS:     return LO32(s->c_status);
    case C_STATUS1:    return HI8(s->c_status);
    case C_PCPU_INT:   return LO32(s->c_status & classic_int_mask(s, INT_ENA_PRO));
    case C_PCPU_INT1:  return HI8(s->c_status & classic_int_mask(s, INT_ENA_PRO));
    case C_ACPU_INT:   return LO32(s->c_status & classic_int_mask(s, INT_ENA_APP));
    case C_ACPU_INT1:  return HI8(s->c_status & classic_int_mask(s, INT_ENA_APP));
    default:           return 0;
    }
}

static void classic_write(Esp32GpioState *s, hwaddr addr, uint32_t v)
{
    const uint64_t lo = v, hi = (uint64_t)(v & 0xff) << 32;

    if (addr >= C_PIN0 && addr < C_PIN0 + 4 * ESP_GPIO_MAX_PINS) {
        s->c_pin[(addr - C_PIN0) / 4] = v;
        classic_update(s);
        return;
    }
    if (addr >= C_FUNC_OUT_SEL0 && addr < C_FUNC_OUT_SEL0 + 4 * ESP_GPIO_MAX_PINS) {
        s->c_func_out_sel[(addr - C_FUNC_OUT_SEL0) / 4] = v;
        return;
    }
    switch (addr) {
    case C_OUT:          s->c_out = (s->c_out & ~0xffffffffull) | lo; break;
    case C_OUT_W1TS:     s->c_out |= lo; break;
    case C_OUT_W1TC:     s->c_out &= ~lo; break;
    case C_OUT1:         s->c_out = (s->c_out & 0xffffffffull) | hi; break;
    case C_OUT1_W1TS:    s->c_out |= hi; break;
    case C_OUT1_W1TC:    s->c_out &= ~hi; break;
    case C_ENABLE:       s->c_enable = (s->c_enable & ~0xffffffffull) | lo; break;
    case C_ENABLE_W1TS:  s->c_enable |= lo; break;
    case C_ENABLE_W1TC:  s->c_enable &= ~lo; break;
    case C_ENABLE1:      s->c_enable = (s->c_enable & 0xffffffffull) | hi; break;
    case C_ENABLE1_W1TS: s->c_enable |= hi; break;
    case C_ENABLE1_W1TC: s->c_enable &= ~hi; break;
    case C_STATUS:       s->c_status = (s->c_status & ~0xffffffffull) | lo; break;
    case C_STATUS_W1TS:  s->c_status |= lo; break;
    case C_STATUS_W1TC:  s->c_status &= ~lo; break;
    case C_STATUS1:      s->c_status = (s->c_status & 0xffffffffull) | hi; break;
    case C_STATUS1_W1TS: s->c_status |= hi; break;
    case C_STATUS1_W1TC: s->c_status &= ~hi; break;
    default: return;
    }
    /* Output edges latch here; a cleared level interrupt re-latches at once if the
     * level still holds (classic_update evaluates level types every time). */
    classic_update(s);
}

void esp32_gpio_drive(Esp32GpioState *s, int pin, int level)
{
    if (pin < 0 || pin >= ESP_GPIO_MAX_PINS) {
        return;
    }
    uint64_t bit = 1ull << pin;
    if (level < 0) {
        s->c_ext_mask &= ~bit;
    } else {
        s->c_ext_mask |= bit;
        s->c_ext_level = level ? (s->c_ext_level | bit) : (s->c_ext_level & ~bit);
    }
    classic_update(s);
}

uint64_t esp32_gpio_levels(Esp32GpioState *s)
{
    return s->c_level;
}

uint32_t esp32_gpio_out_signal(Esp32GpioState *s, int pin)
{
    if (pin < 0 || pin >= ESP_GPIO_MAX_PINS) {
        return 256;
    }
    return s->c_func_out_sel[pin] & 0x1ff;
}

/* --------------------------------------------------------------------------------- */

static uint64_t esp32_gpio_read(void *opaque, hwaddr addr, unsigned int size)
{
    Esp32GpioState *s = ESP32_GPIO(opaque);
    uint64_t r = 0;

    if (s->classic) {
        return classic_read(s, addr);
    }

    if (addr == s->strap_offset) {
        r = s->strap_mode;
    } else if (s->out_off && addr == s->out_off) {
        r = s->gpio_out;
    } else if (s->enable_off && addr == s->enable_off) {
        r = s->gpio_enable;
    } else if (s->in_off && addr == s->in_off) {
        /* Output-enabled pins loop back; undriven pins reflect pull-up state */
        r = (s->gpio_out & s->gpio_enable) |
            (s->gpio_pullup & ~s->gpio_enable);
    }

    return r;
}

static void esp32_gpio_write(void *opaque, hwaddr addr,
                       uint64_t value, unsigned int size)
{
    Esp32GpioState *s = ESP32_GPIO(opaque);

    if (s->classic) {
        classic_write(s, addr, (uint32_t)value);
        return;
    }

    if (s->out_off && addr == s->out_off) {
        s->gpio_out = (uint32_t)value;
    } else if (s->out_w1ts_off && addr == s->out_w1ts_off) {
        s->gpio_out |= (uint32_t)value;
    } else if (s->out_w1tc_off && addr == s->out_w1tc_off) {
        s->gpio_out &= ~(uint32_t)value;
    } else if (s->enable_off && addr == s->enable_off) {
        s->gpio_enable = (uint32_t)value;
    } else if (s->enable_w1ts_off && addr == s->enable_w1ts_off) {
        s->gpio_enable |= (uint32_t)value;
    } else if (s->enable_w1tc_off && addr == s->enable_w1tc_off) {
        s->gpio_enable &= ~(uint32_t)value;
    }
}

static const MemoryRegionOps gpio_ops = {
    .read =  esp32_gpio_read,
    .write = esp32_gpio_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static uint64_t esp32_iomux_read(void *opaque, hwaddr addr, unsigned int size)
{
    Esp32GpioState *s = ESP32_GPIO(opaque);
    int pin = addr / 4;
    if (pin < s->num_gpios || (s->classic && pin < ESP_GPIO_MAX_PINS)) {
        return s->iomux_regs[pin];
    }
    return 0;
}

static void esp32_iomux_write(void *opaque, hwaddr addr,
                              uint64_t value, unsigned int size)
{
    Esp32GpioState *s = ESP32_GPIO(opaque);
    int pin = addr / 4;

    if (s->classic) {
        /* Classic IO_MUX registers are not in GPIO order: map them. */
        if (pin < ESP_GPIO_MAX_PINS) {
            s->iomux_regs[pin] = (uint32_t)value;
        }
        if (pin < ARRAY_SIZE(classic_iomux_pin) && classic_iomux_pin[pin] >= 0) {
            uint64_t bit = 1ull << classic_iomux_pin[pin];
            if (value & (1 << ESP_IOMUX_FUN_PU_BIT)) {
                s->c_pullup |= bit;
            } else {
                s->c_pullup &= ~bit;
            }
            classic_update(s);
        }
        return;
    }

    if (pin < s->num_gpios) {
        s->iomux_regs[pin] = (uint32_t)value;
        if (value & (1 << ESP_IOMUX_FUN_PU_BIT)) {
            s->gpio_pullup |= (1u << pin);
        } else {
            s->gpio_pullup &= ~(1u << pin);
        }
    }
}

static const MemoryRegionOps iomux_ops = {
    .read  = esp32_iomux_read,
    .write = esp32_iomux_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void esp32_gpio_reset_hold(Object *obj, ResetType type)
{
    Esp32GpioState *s = ESP32_GPIO(obj);

    if (s->classic) {
        /* Chip reset: outputs off, interrupts off. Board-driven inputs stay. */
        s->c_out = 0;
        s->c_enable = 0;
        s->c_status = 0;
        memset(s->c_pin, 0, sizeof(s->c_pin));
        for (int i = 0; i < ESP_GPIO_MAX_PINS; i++) {
            s->c_func_out_sel[i] = 256;
        }
        classic_update(s);
    }
}

static void esp32_gpio_realize(DeviceState *dev, Error **errp)
{
}

static void esp32_gpio_init(Object *obj)
{
    Esp32GpioState *s = ESP32_GPIO(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    /* Set the default value for the strap_mode property */
    object_property_set_int(obj, "strap_mode", ESP32_STRAP_MODE_FLASH_BOOT, &error_fatal);
    s->strap_offset = A_GPIO_STRAP;
    for (int i = 0; i < ESP_GPIO_MAX_PINS; i++) {
        s->c_func_out_sel[i] = 256;
    }

    memory_region_init_io(&s->iomem, obj, &gpio_ops, s,
                          TYPE_ESP32_GPIO, 0x1000);
    sysbus_init_mmio(sbd, &s->iomem);

    memory_region_init_io(&s->iomux, obj, &iomux_ops, s,
                          TYPE_ESP32_GPIO ".iomux", 0x200);
    sysbus_init_mmio(sbd, &s->iomux);

    sysbus_init_irq(sbd, &s->irq);
}

static Property esp32_gpio_properties[] = {
    /* The strap_mode needs to be explicitly set in the instance init, thus, set
     * the default value to 0. */
    DEFINE_PROP_UINT32("strap_mode", Esp32GpioState, strap_mode, 0),
    DEFINE_PROP_END_OF_LIST(),
};

static void esp32_gpio_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    rc->phases.hold = esp32_gpio_reset_hold;
    dc->realize = esp32_gpio_realize;
    device_class_set_props(dc, esp32_gpio_properties);
}

static const TypeInfo esp32_gpio_info = {
    .name = TYPE_ESP32_GPIO,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Esp32GpioState),
    .instance_init = esp32_gpio_init,
    .class_init = esp32_gpio_class_init,
    .class_size = sizeof(Esp32GpioClass),
};

static void esp32_gpio_register_types(void)
{
    type_register_static(&esp32_gpio_info);
}

type_init(esp32_gpio_register_types)
