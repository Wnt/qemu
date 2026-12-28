/*
 * HP "neptune" SoC (Color LaserJet MFP M477) "FX" strip decompressor of the
 * image/video pipeline, at 0xE2C00000 (core, 8 KiB) and its input DMA at
 * 0xE2C10000 (4 KiB): idle model. The block is reset and initialised once
 * at boot by the engine-video BSP;
 * during a page, TDMP command lists
 * feed it compressed strips through the input
 * DMA. Register names come from the firmware's own register-name table
 * and dump. Registers are 32-bit, big-endian
 * as the BE8 firmware sees them. V = seen in code, I = inferred.
 *
 * Core (0xE2C00000)
 *  +0x00   FXInitRam        W   any write initialises the decompressor's
 *                               internal RAM; done at once here, then
 *                               Status bit 5 reads 1 (V: written 0 and
 *                               polled; completion time I).
 *  +0x08   FXStartDecomp    RW  written 0 per strip (V). Storage.
 *  +0x10   FXSoftReset      RW  never written by the driver (V). Storage.
 *  +0x14   FXStatus         R   bit 5 = ready (RAM initialised; also waited
 *                               for by TDMP programs, V), bit 4 = busy
 *                               decompressing (TDMP programs wait while 1,
 *                               I). Reset 0; no strip is ever decompressed
 *                               here, so bit 4 stays 0.
 *  +0x20   FXAutoPostReset  RW  storage (only dumped, V).
 *  +0x24   FXIRQStatus      R/W1C  written 2 (V). Nothing raises it: 0.
 *  +0x1010 FXUncompressedHeightWidthMode RW  ((w*h >> 5) - 1) & 0x3ff |
 *                               (lines - 1) << 10 | (V). Storage.
 *  others                   RW  storage.
 * Input DMA (0xE2C10000)
 *  +0x0 Addr, +0x4 ByteCount, +0xc Desc  RW  storage (V: 0, 0, descriptor
 *                               pointer in RAM per strip).
 *  +0x8 Control             RW  bit 1 = reset (written 2, then bit 14
 *                               polled until 0, V; self-clearing here),
 *                               bit 14 = busy (I), 0x81001 = start a
 *                               descriptor chain (V). Starting is logged as
 *                               unimplemented and nothing is transferred.
 *
 * What printing a page needs beyond this (see the track-AD notes): the
 * descriptor-chain input DMA and the decompressor proper, the TDMP
 * sequencer (0xE0800000) executing its RAM programs, the reorder/Opal/BM
 * writers into the plane ring, the 8 video channels (0xE0A00000 +
 * n*0x1000) with their own descriptor DMA, and the video top level
 * (0xE0500000) with the engine's top-of-page (VideoNIRQ bit 4), beam-detect
 * and plane-done (bit 11) interrupts on BSP ids 0x4d / 0x64.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/core/sysbus.h"
#include "migration/vmstate.h"
#include "qom/object.h"
#include "trace.h"

#define TYPE_HP_NEPTUNE_FX "hp-neptune-fx"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneFxState, HP_NEPTUNE_FX)

#define HPN_FX_CORE_SIZE    0x2000
#define HPN_FX_DMA_SIZE     0x1000
#define HPN_FX_CORE_NREGS   (HPN_FX_CORE_SIZE / 4)
#define HPN_FX_DMA_NREGS    4

#define FX_INITRAM      0x00
#define FX_STATUS       0x14
#define FX_IRQSTATUS    0x24
#define FX_ST_READY     (1u << 5)

#define FXD_CONTROL     0x08
#define FXD_CTL_RESET   (1u << 1)
#define FXD_CTL_START   (1u << 0)

struct HPNeptuneFxState {
    SysBusDevice parent_obj;
    MemoryRegion core;
    MemoryRegion dma;

    uint32_t regs[HPN_FX_CORE_NREGS];
    uint32_t status;
    uint32_t irqstatus;
    uint32_t dregs[HPN_FX_DMA_NREGS];
};

static uint64_t hpn_fx_core_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneFxState *s = opaque;

    switch (off) {
    case FX_STATUS:
        return s->status;
    case FX_IRQSTATUS:
        return s->irqstatus;
    default:
        return s->regs[off >> 2];
    }
}

static void hpn_fx_core_write(void *opaque, hwaddr off, uint64_t val,
                              unsigned size)
{
    HPNeptuneFxState *s = opaque;
    uint32_t v = val;

    switch (off) {
    case FX_INITRAM:
        s->regs[0] = v;
        s->status |= FX_ST_READY;
        trace_hpn_fx_initram(v);
        break;
    case FX_STATUS:
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-fx: write to FXStatus "
                      "= 0x%x\n", v);
        break;
    case FX_IRQSTATUS:
        s->irqstatus &= ~v;
        break;
    default:
        s->regs[off >> 2] = v;
        break;
    }
}

static uint64_t hpn_fx_dma_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneFxState *s = opaque;

    return off < HPN_FX_DMA_NREGS * 4 ? s->dregs[off >> 2] : 0;
}

static void hpn_fx_dma_write(void *opaque, hwaddr off, uint64_t val,
                             unsigned size)
{
    HPNeptuneFxState *s = opaque;
    uint32_t v = val;

    if (off >= HPN_FX_DMA_NREGS * 4) {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-fx: DMA +0x%" HWADDR_PRIx
                      " = 0x%x\n", off, v);
        return;
    }
    if (off == FXD_CONTROL) {
        if (v & FXD_CTL_RESET) {
            v &= ~FXD_CTL_RESET;          /* self-clearing, never busy */
        }
        if (v & FXD_CTL_START) {
            qemu_log_mask(LOG_UNIMP, "hp-neptune-fx: input DMA start "
                          "(control 0x%x, desc 0x%x) not modelled\n",
                          v, s->dregs[3]);
            v &= ~FXD_CTL_START;
        }
    }
    s->dregs[off >> 2] = v;
}

static const MemoryRegionOps hpn_fx_core_ops = {
    .read = hpn_fx_core_read,
    .write = hpn_fx_core_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static const MemoryRegionOps hpn_fx_dma_ops = {
    .read = hpn_fx_dma_read,
    .write = hpn_fx_dma_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_fx_reset(DeviceState *dev)
{
    HPNeptuneFxState *s = HP_NEPTUNE_FX(dev);

    memset(s->regs, 0, sizeof(s->regs));
    memset(s->dregs, 0, sizeof(s->dregs));
    s->status = 0;
    s->irqstatus = 0;
}

static void hpn_fx_init(Object *obj)
{
    HPNeptuneFxState *s = HP_NEPTUNE_FX(obj);

    memory_region_init_io(&s->core, obj, &hpn_fx_core_ops, s,
                          TYPE_HP_NEPTUNE_FX, HPN_FX_CORE_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->core);
    memory_region_init_io(&s->dma, obj, &hpn_fx_dma_ops, s,
                          TYPE_HP_NEPTUNE_FX "-dma", HPN_FX_DMA_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->dma);
}

static const VMStateDescription vmstate_hpn_fx = {
    .name = TYPE_HP_NEPTUNE_FX,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, HPNeptuneFxState, HPN_FX_CORE_NREGS),
        VMSTATE_UINT32(status, HPNeptuneFxState),
        VMSTATE_UINT32(irqstatus, HPNeptuneFxState),
        VMSTATE_UINT32_ARRAY(dregs, HPNeptuneFxState, HPN_FX_DMA_NREGS),
        VMSTATE_END_OF_LIST()
    },
};

static void hpn_fx_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_legacy_reset(dc, hpn_fx_reset);
    dc->vmsd = &vmstate_hpn_fx;
    dc->desc = "HP neptune FX strip decompressor (idle)";
}

static const TypeInfo hpn_fx_info = {
    .name = TYPE_HP_NEPTUNE_FX,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneFxState),
    .instance_init = hpn_fx_init,
    .class_init = hpn_fx_class_init,
};

static void hpn_fx_register_types(void)
{
    type_register_static(&hpn_fx_info);
}

type_init(hpn_fx_register_types)
