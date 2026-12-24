/*
 * Qingping Air Monitor Lite (CGDN1) board models.
 *
 * What is modelled (pins and addresses from the stock 4.8.5 image, see docs/hardware.md):
 *   OLED   SPI2 (HSPI) write-only, DC = GPIO2, RST = GPIO22, CS held low by firmware.
 *          lcd_id 1: 4-bit grey, "00 10" then 128 columns x 80 bytes (2 px/byte).
 *          other:    1-bit, per page "B0 <page> 00 11" then 128 bytes.
 *   I2C1   0x0C ATtiny814 touch strip: plain 2-byte read (position, flags), INT = GPIO32
 *          low while a finger is down or a release has not been read yet.
 *   I2C0   0x62 SCD40, 0x44 SHT4x, 0x12 PMSA003I (powered by GPIO13), 0x10 MFi chip.
 *   GPIO   36 back button (low = pressed), 34 USB present (low), 35 charging (low).
 *   LED    whatever drives GPIO25/21/19 (R/G/B): LEDC duty via the GPIO matrix, or the
 *          plain GPIO level.
 *   ADC1   SENS_SAR_MEAS_START1 (one-shot, RTC controller): channel 3 = battery via a 1:2
 *          divider (GPIO39), channel 7 = charge current sense (GPIO35). QEMU has no SAR
 *          ADC; without this a read spins forever on the done bit (the stock firmware's
 *          battery task does exactly that).
 * Everything else (power latch GPIO23, rails 13/18) is reported to the bridge, which
 * decides what "power off" means.
 *
 * Bridge protocol: one JSON object per line, both directions; see sim/bridge/README.md.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qemu/main-loop.h"
#include "qapi/error.h"
#include "qapi/qmp/qjson.h"
#include "qapi/qmp/qdict.h"
#include "qapi/qmp/qnum.h"
#include "qapi/qmp/qobject.h"
#include "chardev/char-fe.h"
#include "hw/qdev-core.h"
#include "hw/qdev-properties.h"
#include "hw/qdev-properties-system.h"
#include "hw/i2c/i2c.h"
#include "hw/ssi/ssi.h"
#include "hw/gpio/esp32_gpio.h"
#include "hw/misc/esp32_ledc.h"
#include "hw/misc/cgdn1_board.h"
#include "sysemu/runstate.h"
#include "exec/address-spaces.h"
#include <math.h>

#define PIN_OLED_DC     2
#define PIN_OLED_RST    22
#define PIN_TOUCH_INT   32
#define PIN_BUTTON      36
#define PIN_USB         34
#define PIN_CHARGE      35
#define PIN_RAIL_A      13
#define PIN_LED_R       25
#define PIN_LED_G       21
#define PIN_LED_B       19

#define OLED_W          160
#define OLED_H          128
#define GRAM_A_COLS     128
#define GRAM_A_COL_B    80
#define GRAM_B_PAGES    20
#define GRAM_B_COLS     256
#define FB_BYTES        (OLED_W * OLED_H / 2)

#define SENS_BASE       0x3ff48800
#define SENS_APB_BASE   0x60008800
#define SAR_MEAS_START1 0x54

#define LEDC_SIG_FIRST  71   /* LEDC_HS_SIG_OUT0_IDX; LS channels follow at 79 */
#define LEDC_SIG_LAST   86

OBJECT_DECLARE_SIMPLE_TYPE(Cgdn1Oled, CGDN1_OLED)
OBJECT_DECLARE_SIMPLE_TYPE(Cgdn1I2cDev, CGDN1_I2C)
OBJECT_DECLARE_SIMPLE_TYPE(Cgdn1Board, CGDN1_BOARD)

/* ===================================================================== OLED panel */

struct Cgdn1Oled {
    SSIPeripheral parent_obj;
    Cgdn1Board *board;
    uint8_t lcd_id;
    uint8_t gram_a[GRAM_A_COLS][GRAM_A_COL_B];
    uint8_t gram_b[GRAM_B_PAGES][GRAM_B_COLS];
    uint8_t col;
    uint16_t pos;
    uint8_t page;
    uint8_t arg_cmd;
    bool arg_pending;
    bool on, inverse, entire_on;
    uint8_t contrast;
    bool dirty;
    int64_t dirty_since_ms;
    int64_t last_write_ms;
    uint64_t cmd_count, data_count;
};

static void oled_mark_dirty(Cgdn1Oled *o)
{
    int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);
    if (!o->dirty) {
        o->dirty = true;
        o->dirty_since_ms = now;
    }
    o->last_write_ms = now;
}

/* ============================================================= I2C peripherals */

enum { DEV_TOUCH, DEV_SCD40, DEV_SHT4X, DEV_PMS, DEV_MFI };

struct Cgdn1I2cDev {
    I2CSlave parent_obj;
    Cgdn1Board *board;
    int kind;
    uint8_t cmd[8];
    int cmd_len;
    uint8_t resp[40];
    int resp_len;
    int resp_idx;
    bool receiving;
    /* SCD40 */
    bool periodic;
    int64_t last_read_ms;
};

/* ======================================================================== board */

struct Cgdn1Board {
    DeviceState parent_obj;
    CharBackend chr;
    Esp32SocState *soc;
    uint8_t lcd_id;
    Cgdn1Oled *oled;
    Cgdn1I2cDev *touch;
    GString *rx;
    QEMUTimer *ui_timer;
    QEMUBH *gpio_bh;
    bool connected;

    /* last pad levels from the GPIO model, and what was last sent */
    uint64_t levels, out, enable;
    uint64_t sent_levels;
    int led_sent[3];

    /* touch strip */
    uint8_t t_pos, t_dir;
    bool t_down, t_pending;

    /* environment: room values; the sensors sit next to heat sources */
    double co2, temp, rh, pm1, pm25, pm10;
    double heat_sht, heat_scd;

    /* battery and ADC1 */
    double vbat_mv, charge_ma;
    uint32_t sar_start1;
    MemoryRegion adc_mr, adc_apb_mr;
};

static void board_send(Cgdn1Board *b, const char *json)
{
    if (!b->connected) {
        return;
    }
    qemu_chr_fe_write_all(&b->chr, (const uint8_t *)json, strlen(json));
    qemu_chr_fe_write_all(&b->chr, (const uint8_t *)"\n", 1);
}

static bool pin_level(Cgdn1Board *b, int pin)
{
    return (esp32_gpio_levels(&b->soc->gpio) >> pin) & 1;
}

static void touch_update_int(Cgdn1Board *b)
{
    esp32_gpio_drive(&b->soc->gpio, PIN_TOUCH_INT, (b->t_down || b->t_pending) ? 0 : 1);
}

/* ------------------------------------------------------------------ OLED model */

/* CGDN1_OLED_TRACE=FILE: log the panel's SPI traffic, to compare what two firmwares send.
 * One line per command byte ("C AE") and one per run of data bytes ("D 128 1a2b3c4d", the
 * count and an FNV-1a hash of the run). */
static FILE *oled_trace_f;
static uint32_t oled_trace_n, oled_trace_h;

static void oled_trace_flush(void)
{
    if (oled_trace_f && oled_trace_n) {
        fprintf(oled_trace_f, "D %u %08x\n", oled_trace_n, oled_trace_h);
        oled_trace_n = 0;
    }
}

static void oled_trace_byte(bool data, uint8_t v)
{
    static int init;
    if (!init) {
        init = 1;
        const char *path = getenv("CGDN1_OLED_TRACE");
        if (path && *path) {
            oled_trace_f = fopen(path, "w");
        }
    }
    if (!oled_trace_f) {
        return;
    }
    if (data) {
        if (!oled_trace_n) {
            oled_trace_h = 2166136261u;
        }
        oled_trace_h = (oled_trace_h ^ v) * 16777619u;
        oled_trace_n++;
    } else {
        oled_trace_flush();
        fprintf(oled_trace_f, "C %02X\n", v);
        fflush(oled_trace_f);
    }
}

static void oled_reset_state(Cgdn1Oled *o)
{
    o->col = 0;
    o->pos = 0;
    o->page = 0;
    o->arg_pending = false;
    o->on = false;
    o->inverse = false;
    o->entire_on = false;
    o->contrast = 0x80;
    oled_mark_dirty(o);
}

static bool oled_cmd_takes_arg(uint8_t c)
{
    switch (c) {
    case 0x81: case 0xA8: case 0xA9: case 0xAD: case 0xB0:
    case 0xD3: case 0xD5: case 0xD9: case 0xDA: case 0xDB: case 0xDC:
        return true;
    default:
        return false;
    }
}

static void oled_command(Cgdn1Oled *o, uint8_t c)
{
    o->cmd_count++;
    if (o->arg_pending) {
        o->arg_pending = false;
        switch (o->arg_cmd) {
        case 0x81: o->contrast = c; oled_mark_dirty(o); break;
        case 0xB0: o->page = c % GRAM_B_PAGES; break;
        default: break;
        }
        return;
    }
    if (c <= 0x0F) {
        o->col = (o->col & 0xF0) | c;
        o->pos = 0;
    } else if (c <= 0x1F) {
        o->col = (o->col & 0x0F) | ((c & 0x0F) << 4);
        o->pos = 0;
    } else if (oled_cmd_takes_arg(c)) {
        o->arg_cmd = c;
        o->arg_pending = true;
    } else {
        switch (c) {
        case 0xAE: o->on = false; break;
        case 0xAF: o->on = true; break;
        case 0xA4: o->entire_on = false; break;
        case 0xA5: o->entire_on = true; break;
        case 0xA6: o->inverse = false; break;
        case 0xA7: o->inverse = true; break;
        default: return;   /* start line, segment remap, pump... no visible effect here */
        }
        oled_mark_dirty(o);
    }
}

static void oled_data(Cgdn1Oled *o, uint8_t v)
{
    o->data_count++;
    if (o->lcd_id == 1) {
        o->gram_a[o->col % GRAM_A_COLS][o->pos] = v;
        if (++o->pos >= GRAM_A_COL_B) {
            o->pos = 0;
            o->col = (o->col + 1) % GRAM_A_COLS;
        }
    } else {
        o->gram_b[o->page][o->col] = v;
        o->col++;  /* wraps at 256 */
    }
    oled_mark_dirty(o);
}

static uint32_t oled_transfer(SSIPeripheral *dev, uint32_t val)
{
    Cgdn1Oled *o = CGDN1_OLED(dev);
    bool dc = pin_level(o->board, PIN_OLED_DC);
    oled_trace_byte(dc, val & 0xff);
    if (dc) {
        oled_data(o, val & 0xff);
    } else {
        oled_command(o, val & 0xff);
    }
    return 0;  /* write-only bus */
}

/* Landscape 160x128, 4 bits per pixel, low nibble = even x (the firmware's layout). */
static void oled_render(Cgdn1Oled *o, uint8_t *fb)
{
    memset(fb, 0, FB_BYTES);
    for (int y = 0; y < OLED_H; y++) {
        for (int x = 0; x < OLED_W; x++) {
            uint8_t lvl;
            if (o->lcd_id == 1) {
                uint8_t byte = o->gram_a[y][x / 2];
                lvl = (x & 1) ? (byte >> 4) : (byte & 0x0F);
            } else {
                int col = 16 + (127 - y);
                lvl = ((o->gram_b[x / 8][col] >> (x % 8)) & 1) ? 15 : 0;
            }
            if (o->entire_on) {
                lvl = 15;
            }
            if (o->inverse) {
                lvl = 15 - lvl;
            }
            fb[y * (OLED_W / 2) + x / 2] |= lvl << ((x & 1) * 4);
        }
    }
}

static void oled_realize(SSIPeripheral *dev, Error **errp)
{
    oled_reset_state(CGDN1_OLED(dev));
}

static void oled_class_init(ObjectClass *klass, void *data)
{
    SSIPeripheralClass *k = SSI_PERIPHERAL_CLASS(klass);
    k->realize = oled_realize;
    k->transfer = oled_transfer;
    k->cs_polarity = SSI_CS_NONE;   /* CS is a plain GPIO held low by the firmware */
}

/* ----------------------------------------------------------- Sensirion helpers */

static uint8_t sensirion_crc(uint8_t a, uint8_t b)
{
    uint8_t crc = 0xFF;
    const uint8_t d[2] = {a, b};
    for (int i = 0; i < 2; i++) {
        crc ^= d[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

static void resp_word(Cgdn1I2cDev *d, uint16_t w)
{
    if (d->resp_len + 3 > (int)sizeof(d->resp)) {
        return;
    }
    d->resp[d->resp_len++] = w >> 8;
    d->resp[d->resp_len++] = w & 0xff;
    d->resp[d->resp_len++] = sensirion_crc(w >> 8, w & 0xff);
}

static double clampd(double v, double lo, double hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* Relative humidity of room air warmed to `t_in` (Magnus formula). */
static double rh_at(double rh_room, double t_room, double t_in)
{
    double ps_room = 6.112 * exp(17.62 * t_room / (243.12 + t_room));
    double ps_in = 6.112 * exp(17.62 * t_in / (243.12 + t_in));
    return clampd(rh_room * ps_room / ps_in, 0, 100);
}

static uint16_t temp_raw(double t)
{
    return (uint16_t)clampd((t + 45.0) * 65535.0 / 175.0, 0, 65535);
}

/* ------------------------------------------------------------- I2C behaviour */

static void scd40_command(Cgdn1I2cDev *d)
{
    Cgdn1Board *b = d->board;
    uint16_t c = (d->cmd[0] << 8) | d->cmd[1];
    int64_t now = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);
    double t_in = b->temp + b->heat_scd;

    d->resp_len = 0;
    switch (c) {
    case 0x21B1:               /* start_periodic_measurement */
    case 0x21AC:               /* start_low_power_periodic_measurement */
        d->periodic = true;
        d->last_read_ms = now;
        break;
    case 0x3F86:               /* stop_periodic_measurement */
        d->periodic = false;
        break;
    case 0xE4B8: {             /* get_data_ready_status */
        bool ready = d->periodic && now - d->last_read_ms >= 5000;
        resp_word(d, ready ? 0x8006 : 0x8000);
        break;
    }
    case 0xEC05:               /* read_measurement */
        resp_word(d, (uint16_t)clampd(b->co2, 0, 40000));
        resp_word(d, temp_raw(t_in));
        resp_word(d, (uint16_t)(rh_at(b->rh, b->temp, t_in) * 65535.0 / 100.0));
        /* The stock firmware reads 15 bytes here and checks the CRC of all five words
         * (it passes NULL for the last two). A real SCD40 so obviously answers past the
         * documented 9 bytes; what those words hold is unknown, so: two zero words. */
        resp_word(d, 0);
        resp_word(d, 0);
        d->last_read_ms = now;
        break;
    case 0x3682:               /* get_serial_number */
        resp_word(d, 0xC0DE);
        resp_word(d, 0x0CD1);
        resp_word(d, 0x0001);
        break;
    case 0x2318:               /* get_temperature_offset: 4 C */
        resp_word(d, (uint16_t)(4.0 * 65536.0 / 175.0));
        break;
    case 0x2322:               /* get_sensor_altitude */
        resp_word(d, 0);
        break;
    case 0x2313:               /* get_automatic_self_calibration_enabled */
        resp_word(d, 1);
        break;
    case 0x202F:               /* get_sensor_variant: SCD40 */
        resp_word(d, 0x0440);
        break;
    case 0x3639:               /* perform_self_test: OK */
        resp_word(d, 0);
        break;
    default:                   /* setters, persist, reinit, wake, power down */
        break;
    }
}

static void sht4x_command(Cgdn1I2cDev *d)
{
    Cgdn1Board *b = d->board;
    double t_in = b->temp + b->heat_sht;

    d->resp_len = 0;
    switch (d->cmd[0]) {
    case 0xFD: case 0xF6: case 0xE0:   /* measure, high/medium/low precision */
    case 0x39: case 0x32: case 0x2F: case 0x24: case 0x1E: case 0x15:  /* with heater */
        resp_word(d, temp_raw(t_in));
        resp_word(d, (uint16_t)clampd((rh_at(b->rh, b->temp, t_in) + 6.0) * 65535.0 / 125.0,
                                      0, 65535));
        break;
    case 0x89:                         /* serial number */
        resp_word(d, 0x5348);
        resp_word(d, 0x5434);
        break;
    default:                           /* 0x94 soft reset */
        break;
    }
}

static void pms_frame(Cgdn1I2cDev *d)
{
    Cgdn1Board *b = d->board;
    uint16_t w[13] = {
        (uint16_t)b->pm1, (uint16_t)b->pm25, (uint16_t)b->pm10,   /* CF=1 */
        (uint16_t)b->pm1, (uint16_t)b->pm25, (uint16_t)b->pm10,   /* atmospheric */
        (uint16_t)(b->pm25 * 60), (uint16_t)(b->pm25 * 18), (uint16_t)(b->pm25 * 4),
        (uint16_t)(b->pm25 * 0.6), (uint16_t)(b->pm10 * 0.1), (uint16_t)(b->pm10 * 0.03),
        0x9700,
    };
    uint16_t sum = 0;
    d->resp_len = 0;
    d->resp[d->resp_len++] = 0x42;
    d->resp[d->resp_len++] = 0x4D;
    d->resp[d->resp_len++] = 0x00;
    d->resp[d->resp_len++] = 0x1C;
    for (int i = 0; i < 13; i++) {
        d->resp[d->resp_len++] = w[i] >> 8;
        d->resp[d->resp_len++] = w[i] & 0xff;
    }
    for (int i = 0; i < 30; i++) {
        sum += d->resp[i];
    }
    d->resp[d->resp_len++] = sum >> 8;
    d->resp[d->resp_len++] = sum & 0xff;
}

static bool i2c_trace(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("CGDN1_I2C_TRACE") != NULL;
    }
    return on;
}

static int i2cdev_event(I2CSlave *s, enum i2c_event ev)
{
    Cgdn1I2cDev *d = CGDN1_I2C(s);
    Cgdn1Board *b = d->board;

    if (i2c_trace() && d->kind != DEV_TOUCH) {
        if (ev == I2C_FINISH && !d->receiving) {
            fprintf(stderr, "i2c %02x t=%" PRId64 " write", s->address,
                    qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL));
            for (int i = 0; i < d->cmd_len; i++) {
                fprintf(stderr, " %02x", d->cmd[i]);
            }
            fprintf(stderr, "\n");
        } else if (ev == I2C_FINISH && d->receiving) {
            fprintf(stderr, "i2c %02x read %d bytes (resp_len %d)\n", s->address, d->resp_idx,
                    d->resp_len);
        }
    }

    /* The PM sensor sits on the switched rail (GPIO13): unpowered, it does not ACK. */
    if (d->kind == DEV_PMS && (ev == I2C_START_SEND || ev == I2C_START_RECV) &&
        !pin_level(b, PIN_RAIL_A)) {
        return -1;
    }

    switch (ev) {
    case I2C_START_SEND:
        d->cmd_len = 0;
        d->receiving = false;
        break;
    case I2C_START_RECV:
        d->resp_idx = 0;
        d->receiving = true;
        if (d->kind == DEV_PMS) {
            pms_frame(d);
        }
        break;
    case I2C_FINISH:
        if (!d->receiving && d->cmd_len > 0) {
            if (d->kind == DEV_SCD40 && d->cmd_len >= 2) {
                scd40_command(d);
            } else if (d->kind == DEV_SHT4X) {
                sht4x_command(d);
            }
        }
        if (d->receiving && d->kind == DEV_TOUCH && d->resp_idx > 0) {
            /* The release has been read: INT goes back up. */
            if (!b->t_down) {
                b->t_pending = false;
                touch_update_int(b);
            }
        }
        d->receiving = false;
        break;
    default:
        break;
    }
    return 0;
}

static int i2cdev_send(I2CSlave *s, uint8_t data)
{
    Cgdn1I2cDev *d = CGDN1_I2C(s);
    if (d->cmd_len < (int)sizeof(d->cmd)) {
        d->cmd[d->cmd_len++] = data;
    }
    return 0;
}

static uint8_t i2cdev_recv(I2CSlave *s)
{
    Cgdn1I2cDev *d = CGDN1_I2C(s);
    Cgdn1Board *b = d->board;

    if (d->kind == DEV_TOUCH) {
        uint8_t v = (d->resp_idx % 2 == 0) ? b->t_pos
                  : (uint8_t)((b->t_down ? 0x80 : 0x00) | (b->t_dir & 0x0F));
        d->resp_idx++;
        return v;
    }
    if (d->resp_idx < d->resp_len) {
        return d->resp[d->resp_idx++];
    }
    d->resp_idx++;
    return 0xFF;
}

static void i2cdev_class_init(ObjectClass *klass, void *data)
{
    I2CSlaveClass *k = I2C_SLAVE_CLASS(klass);
    k->event = i2cdev_event;
    k->send = i2cdev_send;
    k->recv = i2cdev_recv;
}

static Cgdn1I2cDev *attach_i2c(Cgdn1Board *b, int bus_idx, uint8_t addr, int kind)
{
    I2CBus *bus = I2C_BUS(qdev_get_child_bus(DEVICE(&b->soc->i2c[bus_idx]), "i2c"));
    I2CSlave *slave = i2c_slave_new(TYPE_CGDN1_I2C, addr);
    Cgdn1I2cDev *d = CGDN1_I2C(slave);
    d->board = b;
    d->kind = kind;
    i2c_slave_realize_and_unref(slave, bus, &error_fatal);
    return d;
}

/* --------------------------------------------------------------------- ADC1 */

/* 12-bit raw for a pin voltage at 11 dB attenuation (about 150..3100 mV usable).
 * Approximate linear fit of the ESP32 ADC with the default 1100 mV reference. */
static uint16_t adc_raw_11db(double mv)
{
    return (uint16_t)clampd((mv - 142.0) * 4095.0 / 2963.0, 0, 4095);
}

static uint64_t adc_read(void *opaque, hwaddr addr, unsigned size)
{
    Cgdn1Board *b = opaque;
    return b->sar_start1;
}

static void adc_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    Cgdn1Board *b = opaque;
    const uint32_t result = (1u << 16) | 0xffffu;   /* done bit + 16-bit data */
    bool start = (value >> 17) & 1;
    bool was = (b->sar_start1 >> 17) & 1;
    uint32_t pads = (value >> 19) & 0xfff;           /* SAR1_EN_PAD: one bit per channel */
    uint32_t kept = b->sar_start1 & result;

    b->sar_start1 = ((uint32_t)value & ~(result | (1u << 17))) | (start ? (1u << 17) : 0);
    if (start && !was) {                             /* rising START: convert at once */
        uint16_t raw = 0;
        if (pads & (1 << 3)) {
            raw = adc_raw_11db(b->vbat_mv / 2.0);
        } else if (pads & (1 << 7)) {
            raw = (uint16_t)clampd(b->charge_ma * 4.0, 0, 4095);
        }
        b->sar_start1 |= (1u << 16) | raw;
    } else if (start) {
        b->sar_start1 |= kept;                       /* START held: result stays readable */
    }
}

static const MemoryRegionOps adc_ops = {
    .read = adc_read,
    .write = adc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

/* --------------------------------------------------------------- bridge I/O */

static void send_frame(Cgdn1Board *b)
{
    Cgdn1Oled *o = b->oled;
    uint8_t fb[FB_BYTES];
    oled_render(o, fb);
    gchar *b64 = g_base64_encode(fb, sizeof(fb));
    g_autofree gchar *msg = g_strdup_printf(
        "{\"t\":\"fb\",\"on\":%s,\"contrast\":%u,\"lcd_id\":%u,\"w\":%d,\"h\":%d,"
        "\"cmds\":%" PRIu64 ",\"bytes\":%" PRIu64 ",\"data\":\"%s\"}",
        o->on ? "true" : "false", o->contrast, o->lcd_id, OLED_W, OLED_H,
        o->cmd_count, o->data_count, b64);
    g_free(b64);
    board_send(b, msg);
    o->dirty = false;
}

/* LED channel brightness (0..100) of whatever drives `pin`. */
static int led_level(Cgdn1Board *b, int pin)
{
    uint32_t sig = esp32_gpio_out_signal(&b->soc->gpio, pin);
    bool enabled = (b->soc->gpio.c_enable >> pin) & 1;
    if (!enabled) {
        return 0;
    }
    if (sig >= LEDC_SIG_FIRST && sig <= LEDC_SIG_LAST) {
        return (int)(esp32_ledc_channel_permille(&b->soc->ledc, sig - LEDC_SIG_FIRST) / 10);
    }
    return ((b->soc->gpio.c_out >> pin) & 1) ? 100 : 0;
}

static void ui_tick(void *opaque)
{
    Cgdn1Board *b = opaque;
    int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);

    /* Send a frame once the panel has been quiet for a moment (avoids tearing), or on
     * every tick (~30 fps) during continuous drawing, so animations that redraw back to
     * back (our firmware's page slide: ~60 frames in 220 ms) show their steps instead of
     * collapsing into the last frame. A mid-frame snapshot mixes two neighbouring steps. */
    if (b->oled->dirty && (now - b->oled->last_write_ms > 8 ||
                           now - b->oled->dirty_since_ms > 30)) {
        send_frame(b);
    }

    const int pins[3] = {PIN_LED_R, PIN_LED_G, PIN_LED_B};
    int led[3];
    for (int i = 0; i < 3; i++) {
        led[i] = led_level(b, pins[i]);
    }
    if (memcmp(led, b->led_sent, sizeof(led)) != 0) {
        memcpy(b->led_sent, led, sizeof(led));
        g_autofree gchar *msg = g_strdup_printf("{\"t\":\"led\",\"r\":%d,\"g\":%d,\"b\":%d}",
                                                led[0], led[1], led[2]);
        board_send(b, msg);
    }
    timer_mod(b->ui_timer, now + 33);
}

static void gpio_bh(void *opaque)
{
    Cgdn1Board *b = opaque;
    if (b->levels == b->sent_levels) {
        return;
    }
    b->sent_levels = b->levels;
    g_autofree gchar *msg = g_strdup_printf(
        "{\"t\":\"gpio\",\"level\":\"%010" PRIx64 "\",\"out\":\"%010" PRIx64
        "\",\"en\":\"%010" PRIx64 "\"}", b->levels, b->out, b->enable);
    board_send(b, msg);
}

/* Runs in the vCPU thread (MMIO write): record, react to RST, defer the I/O. */
static void gpio_changed(void *opaque, uint64_t level, uint64_t out, uint64_t enable)
{
    Cgdn1Board *b = opaque;
    uint64_t fell = b->levels & ~level;
    b->levels = level;
    b->out = out;
    b->enable = enable;
    if (fell & (1ull << PIN_OLED_RST)) {
        oled_reset_state(b->oled);
    }
    qemu_bh_schedule(b->gpio_bh);
}

static double jnum(QDict *d, const char *key, double def)
{
    QObject *o = qdict_get(d, key);
    QNum *n = o ? qobject_to(QNum, o) : NULL;
    return n ? qnum_get_double(n) : def;
}

static void handle_message(Cgdn1Board *b, const char *line)
{
    Error *err = NULL;
    QObject *obj = qobject_from_json(line, &err);
    if (!obj) {
        error_free(err);
        return;
    }
    QDict *d = qobject_to(QDict, obj);
    const char *t = d ? qdict_get_try_str(d, "t") : NULL;
    if (!t) {
        qobject_unref(obj);
        return;
    }

    if (!strcmp(t, "touch")) {
        b->t_down = qdict_get_try_bool(d, "down", false);
        b->t_pos = (uint8_t)clampd(jnum(d, "pos", b->t_pos), 0, 255);
        b->t_dir = (uint8_t)jnum(d, "dir", 0);
        b->t_pending = true;
        touch_update_int(b);
    } else if (!strcmp(t, "button")) {
        esp32_gpio_drive(&b->soc->gpio, PIN_BUTTON, qdict_get_try_bool(d, "down", false) ? 0 : 1);
    } else if (!strcmp(t, "usb")) {
        bool on = qdict_get_try_bool(d, "on", true);
        bool charging = qdict_get_try_bool(d, "charging", false);
        esp32_gpio_drive(&b->soc->gpio, PIN_USB, on ? 0 : 1);
        esp32_gpio_drive(&b->soc->gpio, PIN_CHARGE, (on && charging) ? 0 : 1);
    } else if (!strcmp(t, "env")) {
        b->co2 = jnum(d, "co2", b->co2);
        b->temp = jnum(d, "temp", b->temp);
        b->rh = jnum(d, "rh", b->rh);
        b->pm1 = jnum(d, "pm1", b->pm1);
        b->pm25 = jnum(d, "pm25", b->pm25);
        b->pm10 = jnum(d, "pm10", b->pm10);
        b->heat_sht = jnum(d, "heat_sht", b->heat_sht);
        b->heat_scd = jnum(d, "heat_scd", b->heat_scd);
        b->vbat_mv = jnum(d, "vbat_mv", b->vbat_mv);
        b->charge_ma = jnum(d, "charge_ma", b->charge_ma);
    } else if (!strcmp(t, "frame")) {
        send_frame(b);
    } else if (!strcmp(t, "reset")) {
        qemu_system_reset_request(SHUTDOWN_CAUSE_HOST_UI);
    }
    qobject_unref(obj);
}

static int chr_can_read(void *opaque)
{
    return 4096;
}

static void chr_read(void *opaque, const uint8_t *buf, int size)
{
    Cgdn1Board *b = opaque;
    for (int i = 0; i < size; i++) {
        if (buf[i] == '\n') {
            handle_message(b, b->rx->str);
            g_string_truncate(b->rx, 0);
        } else if (b->rx->len < 65536) {
            g_string_append_c(b->rx, buf[i]);
        }
    }
}

static void chr_event(void *opaque, QEMUChrEvent ev)
{
    Cgdn1Board *b = opaque;
    if (ev == CHR_EVENT_OPENED) {
        b->connected = true;
        g_autofree gchar *hello = g_strdup_printf("{\"t\":\"hello\",\"lcd_id\":%u}", b->lcd_id);
        board_send(b, hello);
        b->sent_levels = ~b->levels;
        qemu_bh_schedule(b->gpio_bh);
        oled_mark_dirty(b->oled);
    } else if (ev == CHR_EVENT_CLOSED) {
        b->connected = false;
    }
}

static void board_realize(DeviceState *dev, Error **errp)
{
    Cgdn1Board *b = CGDN1_BOARD(dev);
    Esp32GpioState *gpio = &b->soc->gpio;

    b->rx = g_string_new(NULL);
    b->co2 = 650;
    b->temp = 22.5;
    b->rh = 45;
    b->pm1 = 3;
    b->pm25 = 6;
    b->pm10 = 8;
    b->heat_sht = 6.0;
    b->heat_scd = 5.4;
    b->t_pos = 0x8c;
    b->vbat_mv = 4050;
    b->charge_ma = 0;

    /* ADC1 one-shot register, over QEMU's unimplemented SENS block (both buses). */
    memory_region_init_io(&b->adc_mr, OBJECT(b), &adc_ops, b, "cgdn1.adc1", 4);
    memory_region_add_subregion_overlap(get_system_memory(), SENS_BASE + SAR_MEAS_START1,
                                        &b->adc_mr, 10);
    memory_region_init_io(&b->adc_apb_mr, OBJECT(b), &adc_ops, b, "cgdn1.adc1-apb", 4);
    memory_region_add_subregion_overlap(get_system_memory(), SENS_APB_BASE + SAR_MEAS_START1,
                                        &b->adc_apb_mr, 10);

    /* Board-driven inputs at rest: button up, USB in, not charging, touch idle. */
    esp32_gpio_drive(gpio, PIN_BUTTON, 1);
    esp32_gpio_drive(gpio, PIN_USB, 0);
    esp32_gpio_drive(gpio, PIN_CHARGE, 1);
    esp32_gpio_drive(gpio, PIN_TOUCH_INT, 1);
    b->levels = esp32_gpio_levels(gpio);

    /* OLED on SPI2 (HSPI). */
    BusState *spi_bus = qdev_get_child_bus(DEVICE(&b->soc->spi[2]), "spi");
    DeviceState *oled = qdev_new(TYPE_CGDN1_OLED);
    b->oled = CGDN1_OLED(oled);
    b->oled->board = b;
    b->oled->lcd_id = b->lcd_id;
    qdev_realize_and_unref(oled, spi_bus, &error_fatal);

    /* I2C1: touch strip. I2C0: sensors. */
    b->touch = attach_i2c(b, 1, 0x0C, DEV_TOUCH);
    attach_i2c(b, 0, 0x62, DEV_SCD40);
    attach_i2c(b, 0, 0x44, DEV_SHT4X);
    attach_i2c(b, 0, 0x12, DEV_PMS);
    attach_i2c(b, 0, 0x10, DEV_MFI);

    gpio->c_change_cb = gpio_changed;
    gpio->c_change_opaque = b;

    b->gpio_bh = qemu_bh_new(gpio_bh, b);
    b->ui_timer = timer_new_ms(QEMU_CLOCK_REALTIME, ui_tick, b);
    timer_mod(b->ui_timer, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + 33);

    qemu_chr_fe_set_handlers(&b->chr, chr_can_read, chr_read, chr_event, NULL, b, NULL, true);
}

static Property board_properties[] = {
    DEFINE_PROP_CHR("chardev", Cgdn1Board, chr),
    DEFINE_PROP_UINT8("lcd-id", Cgdn1Board, lcd_id, 1),
    DEFINE_PROP_END_OF_LIST(),
};

static void board_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    dc->realize = board_realize;
    device_class_set_props(dc, board_properties);
    dc->user_creatable = false;
}

void cgdn1_board_create(Esp32SocState *soc, Chardev *chr)
{
    DeviceState *dev = qdev_new(TYPE_CGDN1_BOARD);
    CGDN1_BOARD(dev)->soc = soc;
    qdev_prop_set_chr(dev, "chardev", chr);
    qdev_realize_and_unref(dev, NULL, &error_fatal);
}

static const TypeInfo cgdn1_types[] = {
    {
        .name = TYPE_CGDN1_OLED,
        .parent = TYPE_SSI_PERIPHERAL,
        .instance_size = sizeof(Cgdn1Oled),
        .class_init = oled_class_init,
    },
    {
        .name = TYPE_CGDN1_I2C,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(Cgdn1I2cDev),
        .class_init = i2cdev_class_init,
    },
    {
        .name = TYPE_CGDN1_BOARD,
        .parent = TYPE_DEVICE,
        .instance_size = sizeof(Cgdn1Board),
        .class_init = board_class_init,
    },
};

DEFINE_TYPES(cgdn1_types)
