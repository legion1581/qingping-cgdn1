/*
 * Paravirtual Bluetooth HCI for the ESP32 machine (CGDN1 simulator).
 *
 * QEMU does not emulate the ESP32 Bluetooth controller (radio + closed controller blob).
 * Instead, the guest's controller entry points (esp_bt_controller_init/enable/get_status,
 * esp_vhci_host_*) are replaced with a small shim (tools/pvhci/) that moves H4 HCI
 * packets through this device; the device hands them to a chardev, normally a socket of
 * BlueZ's btvirt, whose emulated controller shares a virtual radio with a controller
 * registered in the host kernel. The guest's Bluedroid host stack is unchanged.
 *
 * Registers (32-bit, base CGDN1_PVHCI_BASE):
 *   0x00 TX_ADDR  w  guest address of an H4 packet (type byte first)
 *   0x04 TX_LEN   w  its length; writing it sends the packet
 *   0x08 RX_LEN   r  length of the oldest received H4 packet, 0 if none
 *   0x0C RX_ACK   w  drop that packet
 *   0x14 CB       rw guest scratch word (the shim keeps its callback pointer here)
 *   0x18 STATE    rw guest scratch word (controller status)
 *   0x100..       r  the oldest received packet, byte addressable
 *
 * Espressif vendor-specific HCI commands (OGF 0x3F, e.g. 0xFD09 BLE advertising-report
 * flow control, which Bluedroid sends at start-up and waits on) are answered here with
 * Command Complete / success, as the ESP32 controller does; btvirt does not know them.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "chardev/char-fe.h"
#include "hw/qdev-core.h"
#include "hw/qdev-properties-system.h"
#include "hw/sysbus.h"
#include "exec/address-spaces.h"
#include "exec/cpu-common.h"
#include "hw/core/cpu.h"
#include "hw/misc/cgdn1_board.h"

#define TYPE_CGDN1_PVHCI "cgdn1.pvhci"
OBJECT_DECLARE_SIMPLE_TYPE(Cgdn1Pvhci, CGDN1_PVHCI)

#define CGDN1_PVHCI_BASE 0x3ff7e000
#define RX_WINDOW 0x100
#define MAX_PKT 1100

struct Cgdn1Pvhci {
    SysBusDevice parent_obj;
    MemoryRegion mr;
    CharBackend chr;
    uint32_t tx_addr;
    uint32_t cb, state;
    GQueue *rxq;          /* of GByteArray, each a whole H4 packet */
    GByteArray *rxbuf;    /* bytes not yet framed */
};

static void trace(const char *dir, const uint8_t *p, int n)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("CGDN1_BT_TRACE") != NULL;
    }
    if (!on) {
        return;
    }
    fprintf(stderr, "pvhci %s %3d:", dir, n);
    for (int i = 0; i < n && i < 24; i++) {
        fprintf(stderr, " %02x", p[i]);
    }
    fprintf(stderr, n > 24 ? " ...\n" : "\n");
}

/* Length of the H4 packet at the start of buf, 0 if incomplete, -1 if unknown type. */
static int h4_len(const uint8_t *b, int n)
{
    if (n < 1) {
        return 0;
    }
    switch (b[0]) {
    case 0x04: /* event: code, plen */
        return n >= 3 ? 3 + b[2] : 0;
    case 0x02: /* ACL: handle(2), len(2) */
        return n >= 5 ? 5 + (b[3] | (b[4] << 8)) : 0;
    case 0x03: /* SCO: handle(2), len(1) */
        return n >= 4 ? 4 + b[3] : 0;
    case 0x05: /* ISO: handle(2), len(2, 14 bits) */
        return n >= 5 ? 5 + ((b[3] | (b[4] << 8)) & 0x3fff) : 0;
    default:
        return -1;
    }
}

static void rx_frame(Cgdn1Pvhci *s)
{
    for (;;) {
        int len = h4_len(s->rxbuf->data, s->rxbuf->len);
        if (len < 0) {                 /* lost sync: drop a byte */
            g_byte_array_remove_index(s->rxbuf, 0);
            continue;
        }
        if (len == 0 || (int)s->rxbuf->len < len) {
            return;
        }
        GByteArray *pkt = g_byte_array_sized_new(len);
        g_byte_array_append(pkt, s->rxbuf->data, len);
        g_byte_array_remove_range(s->rxbuf, 0, len);
        if (len <= MAX_PKT) {
            trace("rx", pkt->data, pkt->len);
            g_queue_push_tail(s->rxq, pkt);
        } else {
            g_byte_array_unref(pkt);
        }
    }
}

/* Command Complete (status 0) for a command the device answers itself. */
static void local_command_complete(Cgdn1Pvhci *s, uint16_t opcode)
{
    const uint8_t ev[] = {0x04, 0x0e, 0x04, 0x01, opcode & 0xff, opcode >> 8, 0x00};
    GByteArray *pkt = g_byte_array_sized_new(sizeof(ev));
    g_byte_array_append(pkt, ev, sizeof(ev));
    trace("rx*", pkt->data, pkt->len);
    g_queue_push_tail(s->rxq, pkt);
}

static int chr_can_read(void *opaque)
{
    return 4096;
}

static void chr_read(void *opaque, const uint8_t *buf, int size)
{
    Cgdn1Pvhci *s = opaque;
    g_byte_array_append(s->rxbuf, buf, size);
    rx_frame(s);
}

static uint64_t pvhci_read(void *opaque, hwaddr addr, unsigned size)
{
    Cgdn1Pvhci *s = opaque;
    GByteArray *head = g_queue_peek_head(s->rxq);

    if (addr >= RX_WINDOW) {
        uint64_t v = 0;
        for (unsigned i = 0; i < size; i++) {
            hwaddr o = addr - RX_WINDOW + i;
            uint8_t byte = (head && o < head->len) ? head->data[o] : 0;
            v |= (uint64_t)byte << (8 * i);
        }
        return v;
    }
    switch (addr) {
    case 0x08: return head ? head->len : 0;
    case 0x14: return s->cb;
    case 0x18: return s->state;
    }
    return 0;
}

static void pvhci_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    Cgdn1Pvhci *s = opaque;

    switch (addr) {
    case 0x00:
        s->tx_addr = val;
        break;
    case 0x04: {
        uint32_t len = MIN((uint32_t)val, MAX_PKT);
        uint8_t pkt[MAX_PKT];
        /* Through CPU 0's view: the guest's buffers may be in PSRAM, which is mapped
         * only in the per-CPU address spaces (cache), not in system memory. */
        if (len && cpu_memory_rw_debug(first_cpu, s->tx_addr, pkt, len, false) == 0) {
            trace("tx", pkt, len);
            uint16_t opcode = len >= 3 ? (pkt[1] | (pkt[2] << 8)) : 0;
            if (pkt[0] == 0x01 && (opcode >> 10) == 0x3f) {
                local_command_complete(s, opcode);   /* vendor-specific: answer here */
            } else {
                qemu_chr_fe_write_all(&s->chr, pkt, len);
            }
        }
        break;
    }
    case 0x0c: {
        GByteArray *head = g_queue_pop_head(s->rxq);
        if (head) {
            g_byte_array_unref(head);
        }
        break;
    }
    case 0x14:
        s->cb = val;
        break;
    case 0x18:
        s->state = val;
        break;
    }
}

static const MemoryRegionOps pvhci_ops = {
    .read = pvhci_read,
    .write = pvhci_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

static void pvhci_realize(DeviceState *dev, Error **errp)
{
    Cgdn1Pvhci *s = CGDN1_PVHCI(dev);
    s->rxq = g_queue_new();
    s->rxbuf = g_byte_array_new();
    memory_region_init_io(&s->mr, OBJECT(dev), &pvhci_ops, s, TYPE_CGDN1_PVHCI, 0x1000);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->mr);
    qemu_chr_fe_set_handlers(&s->chr, chr_can_read, chr_read, NULL, NULL, s, NULL, true);
}

static Property pvhci_properties[] = {
    DEFINE_PROP_CHR("chardev", Cgdn1Pvhci, chr),
    DEFINE_PROP_END_OF_LIST(),
};

static void pvhci_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    dc->realize = pvhci_realize;
    dc->user_creatable = false;
    device_class_set_props(dc, pvhci_properties);
}

void cgdn1_pvhci_create(Chardev *chr)
{
    DeviceState *dev = qdev_new(TYPE_CGDN1_PVHCI);
    qdev_prop_set_chr(dev, "chardev", chr);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    /* Over the catch-all stub of the peripheral window; both bus addresses. */
    MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(dev), 0);
    memory_region_add_subregion_overlap(get_system_memory(), CGDN1_PVHCI_BASE, mr, 10);
}

static const TypeInfo pvhci_info = {
    .name = TYPE_CGDN1_PVHCI,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Cgdn1Pvhci),
    .class_init = pvhci_class_init,
};

static void pvhci_register_types(void)
{
    type_register_static(&pvhci_info);
}

type_init(pvhci_register_types)
