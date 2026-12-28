/*
 * HP "neptune" SoC (Color LaserJet MFP M477) GPIO bank at 0xE02D0000
 * (256 bytes) with the board's fax-card detect line on pin 0.
 *
 * Main's board-feature check the firmware looks the product
 * (chip id 0xa50001 = CF379A, M477fdw) up in a table of expected board
 * features; feature 7 is checked by the firmware with a pad test on this
 * bank, pin 0, and the result is cached.
 * sysapp's start-up the firmware shows
 * "Fax hardware is either missing or not seated. Press [OK] to continue."
 * for a feature the product expects but the check does not find
 * and waits for the OK
 * key without a timeout; before that, sysapp never reaches its message
 * loop the firmware (resets from SNMP, the panel and LEDM are queued but
 * not carried out). Only the firmware touches this bank (every access of
 * a boot logged by the hp-neptune-io catch-all, which used to answer it
 * with storage).
 *
 * The test (V = seen in code / logs, I = inferred), bit b = 1 << pin:
 *   +0x40 &= ~b; +0x20 |= b; +0x10 &= ~b        drive the pad low
 *   wait 2500 loop iterations (~5 us)
 *   +0x20 &= ~b; +0x30 &= ~(b << 16); +0x30 |= b  release, pull config A
 *   wait ~5 us; read +0x00 bit: expected 0      (row field +0xc)
 *   wait 250000 iterations (~0.5 ms); read: expected 1          (+0x10)
 *   +0x20 |= b; +0x10 |= b; wait; +0x20 &= ~b;
 *   +0x30 &= ~b; +0x30 |= b << 16                 release from high, pull B
 *   wait ~5 us; read: expected 1 (+0x14); wait ~0.5 ms; read: any (+0x18)
 *   restore +0x20, +0x30, +0x40.
 * So with the card seated the line, released after being driven low, is
 * still low ~5 us later and high ~0.5 ms later: an external pull-up with
 * an RC settling time between the two samples (I), i.e. the card pulls the
 * detect line up. Without the card (or with any floating pad) the line
 * follows the internal pull and the 0 -> 1 step never happens.
 *
 * Registers (32-bit, big-endian as the BE8 firmware sees them):
 *  +0x00 IN    R   pad levels (writes ignored)
 *  +0x10 OUT   RW  output data
 *  +0x20 OE    RW  output enable (1 = the SoC drives the pad)
 *  +0x30 PULL  RW  bits 15:0 pull-down enable, bits 31:16 pull-up enable
 *                  (I: from the two expected readings; only used here)
 *  +0x40 FUNC  RW  pad function select (cleared by the test; storage)
 *  others      RW  storage
 * Pad model: a driven pad reads OUT. A released pad with an external
 * pull-up (property ext-pullup, default 0x1 = the fax card on pin 0) reads
 * the level it was released at until ext-settle-ns (default 50 us) of
 * QEMU_CLOCK_VIRTUAL have passed, then 1. Other released pads read 1 with
 * a pull-up, 0 with a pull-down (pull-up wins if both), else keep their
 * last level. Only virtual time is used: under -icount a read is a pure
 * function of the guest's instruction stream.
 * Properties: ext-pullup (uint32, pins with the external pull-up; 0 = no
 * fax card), ext-settle-ns (uint32).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "hw/core/sysbus.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "qom/object.h"
#include "trace.h"

#define TYPE_HP_NEPTUNE_GPIO "hp-neptune-gpio"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneGpioState, HP_NEPTUNE_GPIO)

#define HPN_GPIO_SIZE   0x100
#define HPN_GPIO_NREGS  (HPN_GPIO_SIZE / 4)
#define HPN_GPIO_PINS   16

#define R_IN    0x00
#define R_OUT   0x10
#define R_OE    0x20
#define R_PULL  0x30

struct HPNeptuneGpioState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;

    uint32_t regs[HPN_GPIO_NREGS];
    uint32_t level;                     /* last level of each pad */
    int64_t released_at[HPN_GPIO_PINS]; /* virtual ns; -1 = never */

    uint32_t ext_pullup;
    uint32_t ext_settle_ns;
};

static uint32_t hpn_gpio_pads(HPNeptuneGpioState *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint32_t oe = s->regs[R_OE >> 2], pull = s->regs[R_PULL >> 2];
    uint32_t v = 0;

    for (unsigned p = 0; p < HPN_GPIO_PINS; p++) {
        uint32_t b = 1u << p, lv;

        if (oe & b) {
            lv = !!(s->regs[R_OUT >> 2] & b);
        } else if (s->ext_pullup & b) {
            lv = (s->released_at[p] >= 0 &&
                  now - s->released_at[p] < s->ext_settle_ns) ?
                 !!(s->level & b) : 1;
        } else if (pull & (b << 16)) {
            lv = 1;
        } else if (pull & b) {
            lv = 0;
        } else {
            lv = !!(s->level & b);
        }
        v |= lv << p;
    }
    return v;
}

static uint64_t hpn_gpio_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneGpioState *s = opaque;
    uint32_t v = off == R_IN ? hpn_gpio_pads(s) : s->regs[off >> 2];

    trace_hpn_gpio_read(off, v);
    return v;
}

static void hpn_gpio_write(void *opaque, hwaddr off, uint64_t val,
                           unsigned size)
{
    HPNeptuneGpioState *s = opaque;
    uint32_t v = val;

    trace_hpn_gpio_write(off, v);
    if (off == R_IN) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-gpio: write 0x%x to the "
                      "input register ignored\n", v);
        return;
    }
    if (off == R_OE || off == R_OUT) {
        /* pads keep the level they had when the SoC stops driving them */
        uint32_t pads = hpn_gpio_pads(s);
        uint32_t old_oe = s->regs[R_OE >> 2];
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

        s->level = pads;
        s->regs[off >> 2] = v;
        for (unsigned p = 0; p < HPN_GPIO_PINS; p++) {
            uint32_t b = 1u << p;

            if ((old_oe & b) && !(s->regs[R_OE >> 2] & b)) {
                s->released_at[p] = now;
            }
        }
        return;
    }
    if (off == R_PULL) {
        s->level = hpn_gpio_pads(s);
    }
    s->regs[off >> 2] = v;
}

static const MemoryRegionOps hpn_gpio_ops = {
    .read = hpn_gpio_read,
    .write = hpn_gpio_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_gpio_reset(DeviceState *dev)
{
    HPNeptuneGpioState *s = HP_NEPTUNE_GPIO(dev);

    memset(s->regs, 0, sizeof(s->regs));
    s->level = 0;
    for (unsigned p = 0; p < HPN_GPIO_PINS; p++) {
        s->released_at[p] = -1;
    }
}

static void hpn_gpio_init(Object *obj)
{
    HPNeptuneGpioState *s = HP_NEPTUNE_GPIO(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_gpio_ops, s,
                          TYPE_HP_NEPTUNE_GPIO, HPN_GPIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
}

static const VMStateDescription vmstate_hpn_gpio = {
    .name = TYPE_HP_NEPTUNE_GPIO,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, HPNeptuneGpioState, HPN_GPIO_NREGS),
        VMSTATE_UINT32(level, HPNeptuneGpioState),
        VMSTATE_INT64_ARRAY(released_at, HPNeptuneGpioState, HPN_GPIO_PINS),
        VMSTATE_END_OF_LIST()
    },
};

static const Property hpn_gpio_properties[] = {
    /* board: the fax card's detect line on pin 0, pulled up on the card */
    DEFINE_PROP_UINT32("ext-pullup", HPNeptuneGpioState, ext_pullup, 0x1),
    DEFINE_PROP_UINT32("ext-settle-ns", HPNeptuneGpioState, ext_settle_ns,
                       50000),
};

static void hpn_gpio_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_legacy_reset(dc, hpn_gpio_reset);
    device_class_set_props(dc, hpn_gpio_properties);
    dc->vmsd = &vmstate_hpn_gpio;
    dc->desc = "HP neptune GPIO bank 0xE02D0000 (fax-card detect)";
}

static const TypeInfo hpn_gpio_info = {
    .name = TYPE_HP_NEPTUNE_GPIO,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneGpioState),
    .instance_init = hpn_gpio_init,
    .class_init = hpn_gpio_class_init,
};

static void hpn_gpio_register_types(void)
{
    type_register_static(&hpn_gpio_info);
}

type_init(hpn_gpio_register_types)
