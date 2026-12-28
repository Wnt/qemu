/*
 * HP "neptune" SoC (Color LaserJet MFP M477) fax-modem serial interface at
 * 0xE2900000 (4 KiB), and the fax chip behind it. The firmware supports
 * two: an "AOAO" modem and the
 * Conexant "Scorpio" fax modem. The
 * M477fdw has the Scorpio; its model, with the phone line, is in
 * hp-neptune-scorpio.c. This file is the serial master and the (absent)
 * AOAO modem's register file.
 *
 * The driver spins on +0x40 bit 0 with IRQs masked. Registers
 * are 32-bit, big-endian as the BE8 firmware sees them. V = seen in code,
 * I = inferred.
 *
 *  +0x00 CTRL   W   writing it with bit 8 set runs one transfer (V: every
 *                   value written has bit 8: 0x1aa / 0x12a modem read /
 *                   write, 0x1a6 / 0x126 LSD read / write). bit 7 = receive
 *                   a byte (set in both reads, V). bits 3:2 = frame format
 *                   (I): 2 = command byte (+0x20) then address and data
 *                   bytes (+0x24 bits 15:8 / 7:0), the modem's format; 1 =
 *                   command byte (+0x20) then one data byte (from +0x100
 *                   when sending), the LSD's format. bits 5 and 1 are always
 *                   set (I: clock phase / chip-select enable).
 *  +0x04 RXDATA R   bits 7:0 = byte received by the last transfer (V).
 *  +0x08 CS     RW  written 1 before every transfer (V; chip select or
 *                   start-of-frame, I). Storage.
 *  +0x14, +0x18 RW  clock divider / timing from BSP config (V: 0x13, 9).
 *                   Storage.
 *  +0x20 CMD    RW  first byte on the wire: modem 0xe0 = read, 0x40 =
 *                   write (V); LSD (reg << 1) | 0x80 if writing (V).
 *  +0x24 ADDR   RW  modem: register << 8 | data (V).
 *  +0x34 ?      RW  7 before every modem transfer (V; bits per byte - 1 or
 *                   chip select number, I). Storage.
 *  +0x40 STATUS R   bit 0 = transfer done (V: polled after CTRL). Transfers
 *                   complete at once, so it reads 1 except between a CTRL
 *                   write and its completion, which takes no time here.
 *                   Reset value 1 (idle).
 *  +0x100 TXDATA RW data byte sent after the LSD command byte (V); the
 *                   modem driver writes 0 here.
 *  others       RW  storage.
 * No interrupt is used by these accessors (they spin with IRQs masked).
 *
 * Chip register files: AOAO modem 256 x 8 bit,
 * reads return the last
 * value written; Scorpio 64 x 8 bit, see hp-neptune-scorpio.c.
 *
 * Which chip is fitted (V):
 * the "AOAO" modem is
 * present if its register 0xde reads 0x0b,
 * 0x8b, 0x94 or 0x9e; the Scorpio
 * is present if its registers 0x20..0x2c match its reset values.
 * Neither -> "Fax hardware is either missing or
 * not seated". Property "lsd-present" (default on) fits the Scorpio; off
 * leaves both chips absent (all registers read 0).
 *
 * Lines: qdev GPIO input "reset" (the chip's reset pin, 1 = asserted; see
 * the auto-reset property in hp-neptune-scorpio.c), sysbus IRQ 0 = the
 * chip's interrupt output.
 * QOM: "line" (write: host line commands, read: line state), "line-status",
 * counters; see hp-neptune-scorpio.c.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qapi/qapi-builtin-type-infos.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "qom/object.h"
#include "hw/misc/hp-neptune-scorpio.h"
#include "trace.h"

#define TYPE_HP_NEPTUNE_FAXSPI "hp-neptune-faxspi"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneFaxSpiState, HP_NEPTUNE_FAXSPI)

#define HPN_FAXSPI_MMIO_SIZE 0x1000
#define HPN_FAXSPI_NREGS     (HPN_FAXSPI_MMIO_SIZE / 4)

#define FS_CTRL     0x00
#define FS_RXDATA   0x04
#define FS_CMD      0x20
#define FS_ADDR     0x24
#define FS_STATUS   0x40
#define FS_TXDATA   0x100

#define FS_CTRL_GO      (1u << 8)
#define FS_CTRL_RX      (1u << 7)
#define FS_CTRL_FMT(v)  (((v) >> 2) & 3)
#define FS_FMT_MODEM    2
#define FS_FMT_LSD      1
#define FS_ST_DONE      1u

#define FS_MODEM_RD     0xe0
#define FS_MODEM_WR     0x40

struct HPNeptuneFaxSpiState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;

    uint32_t regs[HPN_FAXSPI_NREGS];   /* everything but RXDATA/STATUS */
    uint32_t rxdata;
    uint32_t status;
    uint8_t modem[256];
    HPNScorpio chip;
};

static void hpn_faxspi_xfer(HPNeptuneFaxSpiState *s, uint32_t ctrl)
{
    uint8_t cmd = s->regs[FS_CMD >> 2];
    uint32_t addr = s->regs[FS_ADDR >> 2];
    uint8_t reg, data;

    switch (FS_CTRL_FMT(ctrl)) {
    case FS_FMT_MODEM:
        reg = addr >> 8;
        data = addr;
        if (cmd == FS_MODEM_RD && (ctrl & FS_CTRL_RX)) {
            s->rxdata = s->modem[reg];
            trace_hpn_faxspi_modem_read(reg, s->rxdata);
        } else if (cmd == FS_MODEM_WR) {
            s->modem[reg] = data;
            trace_hpn_faxspi_modem_write(reg, data);
        } else {
            qemu_log_mask(LOG_UNIMP, "hp-neptune-faxspi: modem command "
                          "0x%02x ctrl 0x%x\n", cmd, ctrl);
        }
        break;
    case FS_FMT_LSD:
        reg = (cmd >> 1) & 0x3f;
        if (cmd & 0x80) {
            data = s->regs[FS_TXDATA >> 2];
            trace_hpn_faxspi_lsd_write(reg, data);
            hpn_scorpio_write(&s->chip, reg, data);
        } else if (ctrl & FS_CTRL_RX) {
            s->rxdata = hpn_scorpio_read(&s->chip, reg);
            trace_hpn_faxspi_lsd_read(reg, s->rxdata);
        }
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "hp-neptune-faxspi: frame format %u "
                      "(ctrl 0x%x)\n", FS_CTRL_FMT(ctrl), ctrl);
        break;
    }
    s->status |= FS_ST_DONE;
}

static uint64_t hpn_faxspi_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneFaxSpiState *s = opaque;

    switch (off) {
    case FS_RXDATA:
        return s->rxdata;
    case FS_STATUS:
        return s->status;
    default:
        return s->regs[off >> 2];
    }
}

static void hpn_faxspi_write(void *opaque, hwaddr off, uint64_t val,
                             unsigned size)
{
    HPNeptuneFaxSpiState *s = opaque;
    uint32_t v = val;

    switch (off) {
    case FS_RXDATA:
    case FS_STATUS:
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-faxspi: write to "
                      "read-only +0x%" HWADDR_PRIx " = 0x%x\n", off, v);
        break;
    case FS_CTRL:
        s->regs[0] = v;
        if (v & FS_CTRL_GO) {
            s->status &= ~FS_ST_DONE;
            hpn_faxspi_xfer(s, v);
        }
        break;
    default:
        s->regs[off >> 2] = v;
        break;
    }
}

static const MemoryRegionOps hpn_faxspi_ops = {
    .read = hpn_faxspi_read,
    .write = hpn_faxspi_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_faxspi_reset(DeviceState *dev)
{
    HPNeptuneFaxSpiState *s = HP_NEPTUNE_FAXSPI(dev);

    memset(s->regs, 0, sizeof(s->regs));
    memset(s->modem, 0, sizeof(s->modem));
    s->rxdata = 0;
    s->status = FS_ST_DONE;
    hpn_scorpio_reset(&s->chip);
}

static void hpn_faxspi_reset_pin(void *opaque, int n, int level)
{
    HPNeptuneFaxSpiState *s = opaque;

    hpn_scorpio_pin_reset(&s->chip, level);
}

static char *hpn_faxspi_get_line(Object *obj, Error **errp)
{
    return hpn_scorpio_line_status(&HP_NEPTUNE_FAXSPI(obj)->chip);
}

static void hpn_faxspi_set_line(Object *obj, const char *value, Error **errp)
{
    hpn_scorpio_line_cmd(&HP_NEPTUNE_FAXSPI(obj)->chip, value, errp);
}

static char *hpn_faxspi_get_dialled(Object *obj, Error **errp)
{
    return hpn_scorpio_dialled(&HP_NEPTUNE_FAXSPI(obj)->chip);
}

static char *hpn_faxspi_get_events(Object *obj, Error **errp)
{
    return hpn_scorpio_events(&HP_NEPTUNE_FAXSPI(obj)->chip);
}

static void hpn_faxspi_set_events(Object *obj, const char *value, Error **errp)
{
    hpn_scorpio_events_cmd(&HP_NEPTUNE_FAXSPI(obj)->chip, value, errp);
}

static char *hpn_faxspi_get_tx_data(Object *obj, Error **errp)
{
    return hpn_scorpio_tx_data(&HP_NEPTUNE_FAXSPI(obj)->chip);
}

static void hpn_faxspi_set_tx_data(Object *obj, const char *value,
                                   Error **errp)
{
    hpn_scorpio_tx_data_cmd(&HP_NEPTUNE_FAXSPI(obj)->chip, value, errp);
}

static bool hpn_faxspi_get_event_stop(Object *obj, Error **errp)
{
    return HP_NEPTUNE_FAXSPI(obj)->chip.event_stop;
}

static void hpn_faxspi_set_event_stop(Object *obj, bool value, Error **errp)
{
    HP_NEPTUNE_FAXSPI(obj)->chip.event_stop = value;
}

static void hpn_faxspi_get_hash(Object *obj, Visitor *v, const char *name,
                                void *opaque, Error **errp)
{
    uint64_t h = HP_NEPTUNE_FAXSPI(obj)->chip.trace_hash;

    visit_type_uint64(v, name, &h, errp);
}

static void hpn_faxspi_get_accesses(Object *obj, Visitor *v, const char *name,
                                    void *opaque, Error **errp)
{
    uint64_t n = HP_NEPTUNE_FAXSPI(obj)->chip.n_access;

    visit_type_uint64(v, name, &n, errp);
}

static const Property hpn_faxspi_props[] = {
    DEFINE_PROP_BOOL("lsd-present", HPNeptuneFaxSpiState, chip.present, true),
    HPN_SCORPIO_PROPS(HPNeptuneFaxSpiState, chip),
};

static void hpn_faxspi_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneFaxSpiState *s = HP_NEPTUNE_FAXSPI(dev);

    hpn_scorpio_realize(&s->chip, errp);
}

static void hpn_faxspi_init(Object *obj)
{
    HPNeptuneFaxSpiState *s = HP_NEPTUNE_FAXSPI(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_faxspi_ops, s,
                          TYPE_HP_NEPTUNE_FAXSPI, HPN_FAXSPI_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->chip.irq);
    qdev_init_gpio_in_named(DEVICE(obj), hpn_faxspi_reset_pin, "reset", 1);
    hpn_scorpio_init(&s->chip, obj);
    object_property_add_str(obj, "line", hpn_faxspi_get_line,
                            hpn_faxspi_set_line);
    object_property_set_description(obj, "line",
        "write: host phone-line command(s); read: line state");
    object_property_add_str(obj, "dialled", hpn_faxspi_get_dialled, NULL);
    object_property_set_description(obj, "dialled",
        "digits dialled since the unit last went off hook");
    object_property_add_str(obj, "events", hpn_faxspi_get_events,
                            hpn_faxspi_set_events);
    object_property_set_description(obj, "events",
        "read: line events not yet acknowledged, one 'SEQ NS text' per "
        "line; write 'ack SEQ'");
    object_property_add_str(obj, "tx-data", hpn_faxspi_get_tx_data,
                            hpn_faxspi_set_tx_data);
    object_property_set_description(obj, "tx-data",
        "read: bytes sent on a high-speed carrier without HDLC (hex); "
        "write 'drop N'");
    object_property_add_bool(obj, "event-stop", hpn_faxspi_get_event_stop,
                             hpn_faxspi_set_event_stop);
    object_property_set_description(obj, "event-stop",
        "stop the VM when a line event is logged (for a host terminal)");
    object_property_add(obj, "trace-hash", "uint64", &uint64_type_info,
                        hpn_faxspi_get_hash,
                        NULL, NULL, NULL);
    object_property_add(obj, "accesses", "uint64", &uint64_type_info,
                        hpn_faxspi_get_accesses,
                        NULL, NULL, NULL);
}

static int hpn_faxspi_post_load(void *opaque, int version_id)
{
    HPNeptuneFaxSpiState *s = opaque;

    hpn_scorpio_post_load(&s->chip);
    return 0;
}

static const VMStateDescription vmstate_hpn_faxspi = {
    .name = TYPE_HP_NEPTUNE_FAXSPI,
    .version_id = 2,
    .minimum_version_id = 2,
    .post_load = hpn_faxspi_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, HPNeptuneFaxSpiState, HPN_FAXSPI_NREGS),
        VMSTATE_UINT32(rxdata, HPNeptuneFaxSpiState),
        VMSTATE_UINT32(status, HPNeptuneFaxSpiState),
        VMSTATE_UINT8_ARRAY(modem, HPNeptuneFaxSpiState, 256),
        VMSTATE_STRUCT(chip, HPNeptuneFaxSpiState, 1, vmstate_hpn_scorpio,
                       HPNScorpio),
        VMSTATE_END_OF_LIST()
    },
};

static void hpn_faxspi_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_legacy_reset(dc, hpn_faxspi_reset);
    device_class_set_props(dc, hpn_faxspi_props);
    dc->realize = hpn_faxspi_realize;
    dc->vmsd = &vmstate_hpn_faxspi;
    dc->desc = "HP neptune fax serial interface + Scorpio fax modem";
}

static const TypeInfo hpn_faxspi_info = {
    .name = TYPE_HP_NEPTUNE_FAXSPI,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneFaxSpiState),
    .instance_init = hpn_faxspi_init,
    .class_init = hpn_faxspi_class_init,
};

static void hpn_faxspi_register_types(void)
{
    type_register_static(&hpn_faxspi_info);
}

type_init(hpn_faxspi_register_types)
