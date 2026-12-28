/*
 * HP "neptune" SoC (Color LaserJet MFP M477) external-interrupt latch,
 * two registers in the pad/GPIO block at 0xE02B00B0. the fax
 * modem's interrupt comes in here. Firmware addresses are.
 * V = seen in code, R = seen in an emulator run, I = inferred.
 *
 *  +0x0 ENABLE   RW  one bit per external interrupt (V).
 *  +0x4 PENDING  R/W1C  latched requests (V).
 * Registers are 32-bit, big-endian as the BE8 firmware sees them.
 *
 * The BSP numbers external interrupts as "GPIO pins" from 1: pin n is bit
 * n - 1 (R: enabling the modem interrupt, BSP resource 0x13, pin 0xc, sets
 * ENABLE bit 11). The summary request goes to the interrupt controller
 * (R: the BSP installs the dispatcher on controller line 31, source 0x46:
 * it writes 0xE020107C = 0x46 and 0xE020207C = a handler address on board 0xf).
 *
 * Model: 32 input lines (qdev GPIO in). A rising edge latches the PENDING
 * bit (I).
 * The output is high while PENDING & ENABLE is non-zero (I).
 * the firmware acknowledges with `PENDING |= bit`, i.e. it writes back
 * every bit it read: all pending requests are dropped, not only its own.
 * That is what the firmware does on a write-1-to-clear register and is
 * modelled as such.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "migration/vmstate.h"
#include "qom/object.h"
#include "trace.h"

#define TYPE_HP_NEPTUNE_EXTINT "hp-neptune-extint"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneExtIntState, HP_NEPTUNE_EXTINT)

#define XI_ENABLE   0x0
#define XI_PENDING  0x4

struct HPNeptuneExtIntState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    qemu_irq irq;

    uint32_t enable;
    uint32_t pending;
    uint32_t level;             /* input levels, for the edge detector */
};

static void hpn_extint_update(HPNeptuneExtIntState *s)
{
    qemu_set_irq(s->irq, (s->pending & s->enable) != 0);
}

static void hpn_extint_set(void *opaque, int n, int level)
{
    HPNeptuneExtIntState *s = opaque;
    uint32_t bit = 1u << n;

    if (level && !(s->level & bit)) {
        s->pending |= bit;
        trace_hpn_extint_latch(n, s->pending, s->enable);
    }
    s->level = level ? s->level | bit : s->level & ~bit;
    hpn_extint_update(s);
}

static uint64_t hpn_extint_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneExtIntState *s = opaque;

    return off == XI_ENABLE ? s->enable : s->pending;
}

static void hpn_extint_write(void *opaque, hwaddr off, uint64_t val,
                             unsigned size)
{
    HPNeptuneExtIntState *s = opaque;

    if (off == XI_ENABLE) {
        s->enable = val;
    } else {
        s->pending &= ~(uint32_t)val;
    }
    trace_hpn_extint_write(off, (uint32_t)val, s->pending, s->enable);
    hpn_extint_update(s);
}

static const MemoryRegionOps hpn_extint_ops = {
    .read = hpn_extint_read,
    .write = hpn_extint_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_extint_reset(DeviceState *dev)
{
    HPNeptuneExtIntState *s = HP_NEPTUNE_EXTINT(dev);

    s->enable = 0;
    s->pending = 0;
    s->level = 0;
}

static void hpn_extint_init(Object *obj)
{
    HPNeptuneExtIntState *s = HP_NEPTUNE_EXTINT(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_extint_ops, s,
                          TYPE_HP_NEPTUNE_EXTINT, 8);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    qdev_init_gpio_in(DEVICE(obj), hpn_extint_set, 32);
}

static const VMStateDescription vmstate_hpn_extint = {
    .name = TYPE_HP_NEPTUNE_EXTINT,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(enable, HPNeptuneExtIntState),
        VMSTATE_UINT32(pending, HPNeptuneExtIntState),
        VMSTATE_UINT32(level, HPNeptuneExtIntState),
        VMSTATE_END_OF_LIST()
    },
};

static void hpn_extint_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_legacy_reset(dc, hpn_extint_reset);
    dc->vmsd = &vmstate_hpn_extint;
    dc->desc = "HP neptune external-interrupt latch";
}

static const TypeInfo hpn_extint_info = {
    .name = TYPE_HP_NEPTUNE_EXTINT,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneExtIntState),
    .instance_init = hpn_extint_init,
    .class_init = hpn_extint_class_init,
};

static void hpn_extint_register_types(void)
{
    type_register_static(&hpn_extint_info);
}

type_init(hpn_extint_register_types)
