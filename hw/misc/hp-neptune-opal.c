/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the Opal print-pipeline
 * register block at 0xE4000000 (video hardware between the band
 * decompressors and the laser video channels).
 *
 * Register names from the firmware's own register table:
 *   +0x00000  TonerAccumReset/Config0/1, TonerAccum{0,1,2}{DensitySumHi,
 *             DensitySumLo,HorzEdgeCount,PixelCoverage,VertEdgeCount},
 *             TonerAccumCenterDataBypass             (toner accumulators)
 *   +0x04000  TonerAccumNextColumn, OpalEdgeDetect*  (edge detection)
 *   +0x08000  AHTLinescreenEven/Odd, AHTHitone tables up to +0x0E3FF,
 *   +0x0E800  AHTPosition/Config0/1/FastRestConfig/RoundingSeed,
 *             AHTLinescreen{0,1,2}Config*, *VertState, *HorizontalState
 *             (adaptive halftoning: screen tables and per-column state)
 *   +0x10000  LineBuffTDMPState, +0x103E8 JD* (sharpen / jaggie filter)
 *   +0x40000  Scale* (scaler), +0x42000 OpalInterpSRAMData / TT* (strip
 *             timer), +0x44000 JDMaxPixel, Trap*, +0x44400 trap tables
 *   +0x80000  OpalInterp* control, +0x81000 OpalInterp LUTs / SRAM
 *   +0xA0000  OpalJumpMgr* / OpalInterpJumpConfig
 * (The line buffers +0x20000..+0x3FFFF are hp-neptune-l2c "linebuf"; the
 * CSC tables at 0xE4100000 belong to hp-neptune-video.)
 *
 * The firmware programs this block only through the TDMP sequencer: for
 * every strip of every colour plane a TDMP program loads the screen tables
 * and configuration (op 0x14 copies from DDR) and saves the per-column
 * state and the accumulators back to DDR (word reads), about 0.7 million
 * accesses per printed page. Served by the catch-all, each was an MMIO log
 * line (~75 MB of qemu.log per page; the CPU sat in its idle loop
 * meanwhile).
 *
 * Model: a quiet big-endian word store over the windows the firmware uses,
 * reading back what was last written, exactly what the catch-all's default
 * "echo" rule answered, so guest-visible behaviour and icount are unchanged.
 * Not modelled (I): the accumulators do not accumulate (no pixel stream
 * passes through this model; the video model converts the bands itself),
 * so TonerAccum* read back what the TDMP program restored into them.
 *
 * Snapshots made before this device existed hold these words in the
 * catch-all (hp-neptune-io): such a stream has no section for this device,
 * so on the first access the words are taken over (hp_neptune_io_peek), as
 * hp-neptune-l2c does.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "qapi/error.h"
#include "migration/vmstate.h"
#include "qom/object.h"
#include "hw/misc/hp-neptune-opal.h"

OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneOpalState, HP_NEPTUNE_OPAL)

/* windows (offset from 0xE4000000, bytes): every address the firmware touches */
static const struct { uint32_t off, size; const char *name; } hpn_opal_win[HPN_OPAL_NWIN] = {
    { 0x00000, 0x11000, "hp-neptune-opal.accum-aht-jd" },
    { 0x40000, 0x05000, "hp-neptune-opal.scale-tt-trap" },
    { 0x80000, 0x03000, "hp-neptune-opal.interp" },
    { 0xA0000, 0x01000, "hp-neptune-opal.jump" },
};

#define HPN_OPAL_WORDS ((0x11000 + 0x5000 + 0x3000 + 0x1000) / 4)

typedef struct HPNeptuneOpalWin {
    struct HPNeptuneOpalState *s;
    uint32_t first;             /* index of the window's first word in regs */
    uint32_t off;
} HPNeptuneOpalWin;

struct HPNeptuneOpalState {
    SysBusDevice parent_obj;
    MemoryRegion iomem[HPN_OPAL_NWIN];
    HPNeptuneOpalWin win[HPN_OPAL_NWIN];
    HPNeptuneIOState *io;
    uint32_t nregs;
    uint32_t *regs;
    bool synced;                /* state is ours (not in the catch-all) */
    uint32_t aht_writes;        /* not migrated: see hpn_opal_aht_writes() */
    uint32_t aht_resets;        /* not migrated: see hpn_opal_aht_resets() */
};

void hpn_opal_set_io(DeviceState *dev, HPNeptuneIOState *io)
{
    HP_NEPTUNE_OPAL(dev)->io = io;
}

static void hpn_opal_sync(HPNeptuneOpalState *s)
{
    if (s->synced) {
        return;
    }
    s->synced = true;
    if (!s->io) {
        return;
    }
    for (int w = 0; w < HPN_OPAL_NWIN; w++) {
        for (uint32_t i = 0; i < hpn_opal_win[w].size / 4; i++) {
            uint32_t v;

            if (hp_neptune_io_peek(s->io, HPN_OPAL_BASE + hpn_opal_win[w].off + 4 * i, &v)) {
                s->regs[s->win[w].first + i] = v;
            }
        }
    }
}

static uint64_t hpn_opal_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneOpalWin *w = opaque;
    HPNeptuneOpalState *s = w->s;
    uint32_t v;

    hpn_opal_sync(s);
    v = s->regs[w->first + (off >> 2)];
    if (size < 4) {
        v = (v >> ((4 - size - (off & 3)) * 8)) & ((1u << (size * 8)) - 1);
    }
    return v;
}

static void hpn_opal_write(void *opaque, hwaddr off, uint64_t val, unsigned size)
{
    HPNeptuneOpalWin *w = opaque;
    HPNeptuneOpalState *s = w->s;
    uint32_t *r;
    unsigned sh;
    uint32_t m;

    hpn_opal_sync(s);
    if (w->off == 0 && off >= 0x8000 && off < 0xe400) {
        s->aht_writes++;
    }
    if (w->off == 0 && off == 0xe800 && (val >> (size * 8 - 1)) & 1) {
        s->aht_resets++;            /* AHTConfig0 bit 31 written as 1 */
    }
    r = &s->regs[w->first + (off >> 2)];
    if (size == 4) {
        *r = val;
        return;
    }
    sh = (4 - size - (off & 3)) * 8;
    m = ((1u << (size * 8)) - 1) << sh;
    *r = (*r & ~m) | (((uint32_t)val << sh) & m);
}

const uint32_t *hpn_opal_words(DeviceState *dev, uint32_t addr,
                               uint32_t nwords)
{
    HPNeptuneOpalState *s = HP_NEPTUNE_OPAL(dev);
    uint32_t off = addr - HPN_OPAL_BASE;

    hpn_opal_sync(s);
    for (int w = 0; w < HPN_OPAL_NWIN; w++) {
        if (!(off & 3) && off >= hpn_opal_win[w].off &&
            off - hpn_opal_win[w].off + 4 * (uint64_t)nwords <=
            hpn_opal_win[w].size) {
            return &s->regs[s->win[w].first +
                            (off - hpn_opal_win[w].off) / 4];
        }
    }
    return NULL;
}

uint32_t hpn_opal_aht_writes(DeviceState *dev)
{
    return HP_NEPTUNE_OPAL(dev)->aht_writes;
}

uint32_t hpn_opal_aht_resets(DeviceState *dev)
{
    return HP_NEPTUNE_OPAL(dev)->aht_resets;
}

static const MemoryRegionOps hpn_opal_ops = {
    .read = hpn_opal_read,
    .write = hpn_opal_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
};

static void hpn_opal_reset(DeviceState *dev)
{
    HPNeptuneOpalState *s = HP_NEPTUNE_OPAL(dev);

    memset(s->regs, 0, s->nregs * 4);
}

static int hpn_opal_pre_load(void *opaque)
{
    HP_NEPTUNE_OPAL(opaque)->synced = true;
    return 0;
}

static int hpn_opal_pre_save(void *opaque)
{
    hpn_opal_sync(opaque);
    return 0;
}

static const VMStateDescription vmstate_hpn_opal = {
    .name = TYPE_HP_NEPTUNE_OPAL,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_load = hpn_opal_pre_load,
    .pre_save = hpn_opal_pre_save,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(nregs, HPNeptuneOpalState),
        VMSTATE_VARRAY_UINT32_ALLOC(regs, HPNeptuneOpalState, nregs, 0,
                                    vmstate_info_uint32, uint32_t),
        VMSTATE_END_OF_LIST()
    }
};

static void hpn_opal_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneOpalState *s = HP_NEPTUNE_OPAL(dev);
    uint32_t first = 0;

    s->nregs = HPN_OPAL_WORDS;
    s->regs = g_new0(uint32_t, s->nregs);
    s->synced = false;          /* see hp-neptune-l2c: take over on first access */
    for (int w = 0; w < HPN_OPAL_NWIN; w++) {
        s->win[w] = (HPNeptuneOpalWin){ .s = s, .first = first, .off = hpn_opal_win[w].off };
        memory_region_init_io(&s->iomem[w], OBJECT(dev), &hpn_opal_ops, &s->win[w],
                              hpn_opal_win[w].name, hpn_opal_win[w].size);
        sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->iomem[w]);
        first += hpn_opal_win[w].size / 4;
    }
}

static void hpn_opal_unrealize(DeviceState *dev)
{
    g_free(HP_NEPTUNE_OPAL(dev)->regs);
}

static void hpn_opal_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_legacy_reset(dc, hpn_opal_reset);
    dc->realize = hpn_opal_realize;
    dc->unrealize = hpn_opal_unrealize;
    dc->vmsd = &vmstate_hpn_opal;
    dc->desc = "HP neptune Opal print-pipeline registers (accumulators, AHT, JD, scaler, trap, interpolator)";
}

static const TypeInfo hpn_opal_info = {
    .name = TYPE_HP_NEPTUNE_OPAL,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneOpalState),
    .class_init = hpn_opal_class_init,
};

static void hpn_opal_register_types(void)
{
    type_register_static(&hpn_opal_info);
}

type_init(hpn_opal_register_types)

uint32_t hpn_opal_window_base(int w)
{
    return HPN_OPAL_BASE + hpn_opal_win[w].off;
}
