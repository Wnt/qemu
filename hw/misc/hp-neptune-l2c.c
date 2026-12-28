/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the Cortex-A9's L2 cache
 * controller (ARM PL310 / L2C-310 register layout) at 0xE8002000 = the A9
 * private region (CBAR 0xE8000000) + 0x2000.
 *
 * QEMU has no caches, so the stub only has to answer like the controller:
 * every register reads back its last written value, and the
 * background maintenance operations are complete at once (the poll bits of
 * Cache Sync +0x730 bit 0 and of the by-way operations +0x77C/+0x7BC/+0x7FC
 * bits 15:0 read 0). That is exactly what the bring-up rule set gave
 * (rule file: default echo + "bitclr ADDR MASK 0" for
 * those four words), so guest-visible behaviour and icount are unchanged;
 * the difference is that the catch-all no longer logs an MMIO line per
 * access: the by-line operations
 * wrote ~450 MB of log per rendered page.
 *
 * Snapshots made before this device existed carry the controller's words
 * in the catch-all (hp-neptune-io) state. Such a snapshot has no section
 * for this device, so on the first access after it is restored the stub
 * copies those words over (Control +0x100 = 1 decides whether the firmware
 * does the per-line L2 maintenance at all).
 *
 * With l2c=off the same device is a plain unlogged word store: the board
 * uses one for the print-video line buffers at 0xE4020000-0xE403FFFF
 * (LineBuff0Low/High, LineBuff1Low/High, ... in the video RE register
 * names), which the TDMP sequencer's copy op 0x14 fills per strip: another
 * ~500 MB of catch-all log per page. The video model decodes the strips
 * from DDR itself, so nothing reads them back but the guest.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "qapi/error.h"
#include "migration/vmstate.h"
#include "qom/object.h"
#include "hw/core/qdev-properties.h"
#include "exec/cpu-store-hook.h"
#include "hw/misc/hp-neptune-l2c.h"

OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneL2CState, HP_NEPTUNE_L2C)

#define L2C_SYNC        0x730
#define L2C_INV_WAY     0x77c
#define L2C_CLEAN_WAY   0x7bc
#define L2C_CLINV_WAY   0x7fc

struct HPNeptuneL2CState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    HPNeptuneIOState *io;
    HPNeptuneCache *cache;      /* the L2C only: where its operations go */
    uint32_t base;              /* bus address (for the catch-all take-over) */
    uint32_t nregs;             /* words */
    bool busy_bits;             /* the L2C's poll bits (hp-neptune-l2c only) */
    uint32_t *regs;
    bool synced;                /* state is ours (not in the catch-all) */
};

void hpn_l2c_set_io(DeviceState *dev, HPNeptuneIOState *io)
{
    HP_NEPTUNE_L2C(dev)->io = io;
}

void hpn_l2c_set_cache(DeviceState *dev, HPNeptuneCache *cache)
{
    HP_NEPTUNE_L2C(dev)->cache = cache;
}

static void hpn_l2c_sync(HPNeptuneL2CState *s)
{
    if (s->synced) {
        return;
    }
    s->synced = true;
    if (!s->io) {
        return;
    }
    for (uint32_t i = 0; i < s->nregs; i++) {
        uint32_t v;

        if (hp_neptune_io_peek(s->io, s->base + 4 * i, &v)) {
            s->regs[i] = v;
        }
    }
}

uint32_t hpn_l2c_peek(DeviceState *dev, uint32_t off)
{
    HPNeptuneL2CState *s = HP_NEPTUNE_L2C(dev);

    hpn_l2c_sync(s);
    return off / 4 < s->nregs ? s->regs[off / 4] : 0;
}

static uint64_t hpn_l2c_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneL2CState *s = opaque;
    uint32_t v;

    hpn_l2c_sync(s);
    v = s->regs[off >> 2];
    switch (s->busy_bits ? off & ~3 : 0) {
    case L2C_SYNC:
        v &= ~1u;
        break;
    case L2C_INV_WAY:
    case L2C_CLEAN_WAY:
    case L2C_CLINV_WAY:
        v &= ~0xffffu;
        break;
    }
    if (size < 4) {
        v = (v >> ((4 - size - (off & 3)) * 8)) & ((1u << (size * 8)) - 1);
    }
    return v;
}

static void hpn_l2c_write(void *opaque, hwaddr off, uint64_t val,
                          unsigned size)
{
    HPNeptuneL2CState *s = opaque;
    unsigned sh;
    uint32_t m;

    hpn_l2c_sync(s);
    if (size == 4) {
        s->regs[off >> 2] = val;
        if (s->cache) {
            /* maintenance operations and the enable bit, for the models
             * that care when a line reaches the bus (hp-neptune-cache.c) */
            hpn_cache_l2_op(s->cache, off, val);
        }
        return;
    }
    sh = (4 - size - (off & 3)) * 8;
    m = ((1u << (size * 8)) - 1) << sh;
    s->regs[off >> 2] = (s->regs[off >> 2] & ~m) | (((uint32_t)val << sh) & m);
}

/* an operation on one line that nobody waits for: only a word stored */
static bool hpn_l2c_store_quiet(const MemoryRegion *mr, hwaddr off)
{
    HPNeptuneL2CState *s = mr->opaque;

    return s->cache && s->synced &&
           (off == 0x7b0 || off == 0x7f0 || off == 0x770 || off == L2C_SYNC) &&
           hpn_cache_idle(s->cache);
}

static const MemoryRegionOps hpn_l2c_ops = {
    .read = hpn_l2c_read,
    .write = hpn_l2c_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
};

static bool hpn_store_quiet(const MemoryRegion *mr, hwaddr off)
{
    return mr->ops == &hpn_l2c_ops && hpn_l2c_store_quiet(mr, off);
}

static void hpn_l2c_reset(DeviceState *dev)
{
    HPNeptuneL2CState *s = HP_NEPTUNE_L2C(dev);

    memset(s->regs, 0, s->nregs * 4);
}

static int hpn_l2c_pre_load(void *opaque)
{
    HP_NEPTUNE_L2C(opaque)->synced = true;
    return 0;
}

static int hpn_l2c_pre_save(void *opaque)
{
    hpn_l2c_sync(opaque);
    return 0;
}

static const VMStateDescription vmstate_hpn_l2c = {
    .name = TYPE_HP_NEPTUNE_L2C,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_load = hpn_l2c_pre_load,
    .pre_save = hpn_l2c_pre_save,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(nregs, HPNeptuneL2CState),
        VMSTATE_VARRAY_UINT32_ALLOC(regs, HPNeptuneL2CState, nregs, 0,
                                    vmstate_info_uint32, uint32_t),
        VMSTATE_END_OF_LIST()
    }
};

static void hpn_l2c_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneL2CState *s = HP_NEPTUNE_L2C(dev);
    uint32_t size = s->nregs * 4;

    if (!s->nregs || s->nregs > 0x100000) {
        error_setg(errp, "hp-neptune-l2c: bad size");
        return;
    }
    s->regs = g_new0(uint32_t, s->nregs);
    tcg_mmio_store_quiet = hpn_store_quiet;
    /*
     * Take the words over from the catch-all on the first access unless an
     * incoming migration stream carries this device (pre_load). On a fresh
     * machine the catch-all never sees these addresses: nothing to take.
     */
    s->synced = false;
    memory_region_init_io(&s->iomem, OBJECT(dev), &hpn_l2c_ops, s,
                          s->busy_bits ? "hp-neptune-l2c" : "hp-neptune-sram",
                          size);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->iomem);
}

static void hpn_l2c_unrealize(DeviceState *dev)
{
    g_free(HP_NEPTUNE_L2C(dev)->regs);
}

static const Property hpn_l2c_props[] = {
    DEFINE_PROP_UINT32("base", HPNeptuneL2CState, base, HPN_L2C_BASE),
    DEFINE_PROP_UINT32("words", HPNeptuneL2CState, nregs, HPN_L2C_SIZE / 4),
    DEFINE_PROP_BOOL("l2c", HPNeptuneL2CState, busy_bits, true),
};

static void hpn_l2c_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_legacy_reset(dc, hpn_l2c_reset);
    dc->realize = hpn_l2c_realize;
    dc->unrealize = hpn_l2c_unrealize;
    device_class_set_props(dc, hpn_l2c_props);
    dc->vmsd = &vmstate_hpn_l2c;
    dc->desc = "HP neptune quiet register/SRAM block (L2C stub, line buffers)";
}

static const TypeInfo hpn_l2c_info = {
    .name = TYPE_HP_NEPTUNE_L2C,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneL2CState),
    .class_init = hpn_l2c_class_init,
};

static void hpn_l2c_register_types(void)
{
    type_register_static(&hpn_l2c_info);
}

type_init(hpn_l2c_register_types)
