/*
 * ESP32 LED PWM controller (LEDC).
 *
 * Upstream Espressif model: duty -> LED intensity. CGDN1 overlay adds what firmware that
 * fades its LEDs needs (the stock CGDN1 firmware blocks in ledc_fade_start(WAIT_DONE)
 * without it): the per-channel HPOINT / DUTY / CONF1 / DUTY_R registers, hardware fades
 * (DUTY_START with duty_num/duty_cycle/duty_scale, timed from the channel's timer
 * frequency), the duty-change-end interrupts (INT_RAW/ST/ENA/CLR) and an IRQ line.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */
#include "qemu/osdep.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/misc/esp32_ledc.h"

#define ESP32_LEDC_REGS_SIZE (A_LEDC_CONF_REG + 4)

#define CH_STRIDE        0x14
#define CH_REGS_END      (A_LEDC_LSCH7_CONF0_REG + CH_STRIDE)
#define CONF1_DUTY_START (1u << 31)
#define CONF1_DUTY_INC   (1u << 30)

/* Timer of a channel: HS channels 0..7 use HS timers 0..3, LS channels LS timers (4..7). */
static int ch_timer(Esp32LEDCState *s, int ch)
{
    int sel = s->channel_conf0_reg[ch] & 3;
    return ch < 8 ? sel : 4 + sel;
}

static uint32_t ch_res_bits(Esp32LEDCState *s, int ch)
{
    return s->duty_res[ch_timer(s, ch)];
}

static uint32_t ch_max(Esp32LEDCState *s, int ch)
{
    uint32_t res = ch_res_bits(s, ch);
    return res ? (1u << res) : 1024;
}

/* PWM frequency of the channel's timer: source / (div_num / 256) / 2^res. Timer conf:
 * duty_res [3:0], div_num [22:5] (10.8 fixed point), tick_sel bit 25 (1 = 80 MHz APB,
 * 0 = 1 MHz REF_TICK; for the low-speed timers, 1 = the 80 MHz slow clock). */
static double ch_pwm_hz(Esp32LEDCState *s, int ch)
{
    uint32_t conf = s->timer_conf_reg[ch_timer(s, ch)];
    double div = ((conf >> 5) & 0x3ffff) / 256.0;
    double src = (conf & (1u << 25)) ? 80e6 : 1e6;
    if (div < 1.0) {
        return 5000.0;
    }
    return src / div / (double)ch_max(s, ch);
}

static uint32_t ch_duty_now(Esp32LEDCState *s, int ch)
{
    if (!s->fade[ch].active || s->fade[ch].dur_ns <= 0) {
        return s->duty_reg[ch] >> 4;
    }
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    double t = (double)(now - s->fade[ch].start_ns) / (double)s->fade[ch].dur_ns;
    t = t < 0 ? 0 : (t > 1 ? 1 : t);
    return (uint32_t)(s->fade[ch].from + ((double)s->fade[ch].to - s->fade[ch].from) * t);
}

uint32_t esp32_ledc_channel_permille(Esp32LEDCState *s, int ch)
{
    if (ch < 0 || ch >= ESP32_LEDC_CHANNEL_CNT) {
        return 0;
    }
    uint32_t max = ch_max(s, ch);
    uint32_t d = ch_duty_now(s, ch);
    return d >= max ? 1000 : (uint32_t)(1000ull * d / max);
}

static void update_irq(Esp32LEDCState *s)
{
    qemu_set_irq(s->irq, (s->int_raw & s->int_ena) != 0);
}

static void set_led(Esp32LEDCState *s, int ch, uint32_t duty)
{
    uint32_t max = ch_max(s, ch);
    led_set_intensity(&s->led[ch], duty >= max ? 100 : 100 * duty / max);
}

/* Duty change finished: HS channel n -> bit 8+n, LS channel n -> bit 16+n. */
static void duty_change_end(Esp32LEDCState *s, int ch)
{
    s->int_raw |= 1u << (8 + ch);
    update_irq(s);
}

static void fade_done(void *opaque)
{
    Esp32LEDCState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    for (int ch = 0; ch < ESP32_LEDC_CHANNEL_CNT; ch++) {
        if (s->fade[ch].active && now >= s->fade[ch].start_ns + s->fade[ch].dur_ns) {
            s->fade[ch].active = false;
            s->duty_reg[ch] = s->fade[ch].to << 4;
            set_led(s, ch, s->fade[ch].to);
            duty_change_end(s, ch);
        }
    }
}

/* DUTY_START: apply the duty, or run the programmed fade from it. */
static void start_duty(Esp32LEDCState *s, int ch)
{
    uint32_t c1 = s->conf1_reg[ch];
    uint32_t num = (c1 >> 20) & 0x3ff;
    uint32_t cycle = (c1 >> 10) & 0x3ff;
    uint32_t scale = c1 & 0x3ff;
    uint32_t from = s->duty_reg[ch] >> 4;
    uint32_t max = ch_max(s, ch);

    if (num == 0 || scale == 0) {
        s->fade[ch].active = false;
        set_led(s, ch, from);
        duty_change_end(s, ch);
        return;
    }
    int64_t delta = (int64_t)num * scale;
    int64_t to = (c1 & CONF1_DUTY_INC) ? (int64_t)from + delta : (int64_t)from - delta;
    to = to < 0 ? 0 : (to > max ? max : to);
    double secs = (double)num * (cycle ? cycle : 1) / ch_pwm_hz(s, ch);

    s->fade[ch].from = from;
    s->fade[ch].to = (uint32_t)to;
    s->fade[ch].start_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->fade[ch].dur_ns = (int64_t)(secs * 1e9);
    s->fade[ch].active = true;
    timer_mod(s->fade[ch].timer, s->fade[ch].start_ns + s->fade[ch].dur_ns);
}

static uint64_t esp32_ledc_read(void *opaque, hwaddr addr, unsigned int size)
{
    Esp32LEDCState *s = ESP32_LEDC(opaque);

    if (addr < CH_REGS_END) {
        int ch = addr / CH_STRIDE;
        switch (addr % CH_STRIDE) {
        case 0x00: return s->channel_conf0_reg[ch];
        case 0x04: return s->hpoint_reg[ch];
        case 0x08: return s->duty_reg[ch];
        case 0x0c: return s->conf1_reg[ch] & ~CONF1_DUTY_START;
        case 0x10: return ch_duty_now(s, ch) << 4;   /* DUTY_R: the duty being output */
        }
        return 0;
    }
    switch (addr) {
    case A_LEDC_HSTIMER0_CONF_REG ... A_LEDC_LSTIMER3_CONF_REG:
        if (((addr - A_LEDC_HSTIMER0_CONF_REG) % 8) == 0) {
            return s->timer_conf_reg[(addr - A_LEDC_HSTIMER0_CONF_REG) / 0x8];
        }
        return 0;
    case A_LEDC_INT_RAW_REG:
        return s->int_raw;
    case A_LEDC_INT_ST_REG:
        return s->int_raw & s->int_ena;
    case A_LEDC_INT_ENA_REG:
        return s->int_ena;
    case A_LEDC_CONF_REG:
        return s->conf_reg;
    }
    return 0;
}

static void esp32_ledc_write(void *opaque, hwaddr addr,
                             uint64_t value, unsigned int size)
{
    Esp32LEDCState *s = ESP32_LEDC(opaque);

    if (addr < CH_REGS_END) {
        int ch = addr / CH_STRIDE;
        switch (addr % CH_STRIDE) {
        case 0x00:
            s->channel_conf0_reg[ch] = value;
            break;
        case 0x04:
            s->hpoint_reg[ch] = value;
            break;
        case 0x08:
            s->duty_reg[ch] = value & 0x1ffffff;
            if (!s->fade[ch].active) {
                set_led(s, ch, s->duty_reg[ch] >> 4);   /* as upstream: visible at once */
            }
            break;
        case 0x0c:
            s->conf1_reg[ch] = value;
            if (value & CONF1_DUTY_START) {
                start_duty(s, ch);
            }
            break;
        }
        return;
    }
    switch (addr) {
    case A_LEDC_HSTIMER0_CONF_REG ... A_LEDC_LSTIMER3_CONF_REG:
        if (((addr - A_LEDC_HSTIMER0_CONF_REG) % 8) == 0) {
            int t = (addr - A_LEDC_HSTIMER0_CONF_REG) / 0x8;
            if ((value & 0xf) != 0) {
                s->duty_res[t] = value & 0xf;
            }
            s->timer_conf_reg[t] = value;
        }
        break;
    case A_LEDC_INT_ENA_REG:
        s->int_ena = value;
        update_irq(s);
        break;
    case A_LEDC_INT_CLR_REG:
        s->int_raw &= ~value;
        update_irq(s);
        break;
    case A_LEDC_CONF_REG:
        s->conf_reg = value;
        break;
    }
}

static const MemoryRegionOps esp32_ledc_ops = {
    .read = esp32_ledc_read,
    .write = esp32_ledc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void esp32_ledc_realize(DeviceState *dev, Error **errp)
{
    Esp32LEDCState *s = ESP32_LEDC(dev);
    for (int i = 0; i < ESP32_LEDC_CHANNEL_CNT; i++) {
        qdev_realize(DEVICE(&s->led[i]), NULL, &error_fatal);
        s->fade[i].timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, fade_done, s);
    }
}

static void esp32_ledc_init(Object *obj)
{
    Esp32LEDCState *s = ESP32_LEDC(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);
    memory_region_init_io(&s->iomem, obj, &esp32_ledc_ops, s,
                          TYPE_ESP32_LEDC, ESP32_LEDC_REGS_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);
    for (int i = 0; i < ESP32_LEDC_CHANNEL_CNT; i++) {
        object_initialize_child(obj, g_strdup_printf("led%d", i + 1), &s->led[i], TYPE_LED);
        s->led[i].color = (char *)"blue";
    }
}

static void esp32_ledc_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    dc->realize = esp32_ledc_realize;
}

static const TypeInfo esp32_ledc_info = {
    .name = TYPE_ESP32_LEDC,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Esp32LEDCState),
    .instance_init = esp32_ledc_init,
    .class_init = esp32_ledc_class_init
};

static void esp32_ledc_register_types(void)
{
    type_register_static(&esp32_ledc_info);
}

type_init(esp32_ledc_register_types)
