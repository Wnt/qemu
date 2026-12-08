/*
 * The DBRI's registers on the sun4m machines QEMU gives one (SS-20 and
 * SPARCstation LX), without its serial pipes or a codec behind them.
 *
 * The DBRI (an ISDN and audio controller with a CS4215 codec on the board)
 * is an SBus master that fetches its commands from a queue in memory: the
 * driver writes the queue's DVMA address to REG8, and the chip works
 * through it until a WAIT command, where it stops with REG8 on the WAIT.
 * To add commands the driver writes them over the WAIT, ends them with a
 * new WAIT and sets REG0's P bit, and the chip goes on from REG8.
 *
 * This model does that much and nothing else: it walks the queue through
 * the IOMMU, steps over each command by its length, follows JUMP and stops
 * at WAIT. It moves no data and raises no interrupts, and the PIO pins in
 * REG2, through which drivers look for a codec, read low. Drivers see a
 * chip that takes their commands and find no codec.
 *
 * Before, the registers read 0. Solaris 2.6's driver then found REG8
 * "bad" at its first command and reset the chip in a routine that walks
 * all its pipes, the ISDN ones too; under the SS-20 PROM, which gives the
 * node "isdn-disabled", those pipes were never set up and the routine
 * dereferenced a null pointer (BAD TRAP in module dbri, panic).
 *
 * Copyright (c) 2026 Hans Christian Winther-Sorensen <hc@wsh.no>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "hw/core/qdev-properties.h"
#include "hw/sparc/sun4m_iommu.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/module.h"
#include "system/dma.h"
#include "trace.h"
#include "qom/object.h"

#define TYPE_SUN4M_DBRI "sun-DBRI"
OBJECT_DECLARE_SIMPLE_TYPE(DBRIState, SUN4M_DBRI)

#define DBRI_REG_SIZE   0x100
#define DBRI_NREGS      (DBRI_REG_SIZE / 4)

#define DBRI_REG0       0       /* status and control */
#define DBRI_REG2       2       /* parallel I/O pins */
#define DBRI_REG8       8       /* command queue pointer */

#define DBRI_R0_RESET   (1u << 0)   /* soft reset, clears itself */
#define DBRI_R0_PROGRAM (1u << 15)  /* (re)start at REG8, clears itself */

#define DBRI_R2_PIO     0xfu        /* pin levels; the enables above them */

/* opcodes in bits 31-28 of a command's first word */
#define DBRI_CMD_WAIT   0x0
#define DBRI_CMD_JUMP   0x2

/* a queue that never reaches a WAIT is given up after this many commands */
#define DBRI_MAX_CMDS   1024

struct DBRIState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    IOMMUState *iommu;
    uint32_t regs[DBRI_NREGS];
};

/* words per command, by opcode (the DBRI data sheet's command list) */
static const uint8_t dbri_cmd_words[16] = {
    [0x0] = 1,  /* WAIT */
    [0x1] = 1,  /* PAUSE */
    [0x2] = 2,  /* JUMP, address */
    [0x3] = 2,  /* IIQ, interrupt queue address */
    [0x4] = 1,  /* REX */
    [0x5] = 2,  /* SDP, buffer address */
    [0x6] = 1,  /* CDP */
    [0x7] = 3,  /* DTS, input and output time slot */
    [0x8] = 2,  /* SSP, data */
    [0x9] = 1,  /* CHI */
    [0xa] = 1,  /* NT */
    [0xb] = 1,  /* TE */
    [0xc] = 1,  /* CDEC */
    [0xd] = 2,  /* TEST, data */
    [0xe] = 1,  /* CDM */
    [0xf] = 1,  /* reserved */
};

static AddressSpace *dbri_dma_as(DBRIState *s)
{
    return s->iommu ? &s->iommu->iommu_as : &address_space_memory;
}

/* Work through the command queue from REG8 up to a WAIT. */
static void dbri_run_queue(DBRIState *s)
{
    uint32_t addr = s->regs[DBRI_REG8];
    unsigned n;

    for (n = 0; n < DBRI_MAX_CMDS; n++) {
        uint32_t cmd[3];
        unsigned op, words;

        if (dma_memory_read(dbri_dma_as(s), addr, cmd, 4,
                            MEMTXATTRS_UNSPECIFIED) != MEMTX_OK) {
            trace_sun4m_dbri_dma_error(addr);
            break;
        }
        cmd[0] = be32_to_cpu(cmd[0]);
        op = cmd[0] >> 28;
        words = dbri_cmd_words[op];
        trace_sun4m_dbri_command(addr, cmd[0]);
        if (op == DBRI_CMD_WAIT) {
            /* REG8 stays on the WAIT, which the driver overwrites */
            s->regs[DBRI_REG8] = addr;
            return;
        }
        if (op == DBRI_CMD_JUMP) {
            if (dma_memory_read(dbri_dma_as(s), addr + 4, &cmd[1], 4,
                                MEMTXATTRS_UNSPECIFIED) != MEMTX_OK) {
                trace_sun4m_dbri_dma_error(addr + 4);
                break;
            }
            addr = be32_to_cpu(cmd[1]);
            continue;
        }
        addr += words * 4;
    }
    /* no WAIT (or a DMA error): stop where it got to */
    s->regs[DBRI_REG8] = addr;
}

static void dbri_reset_regs(DBRIState *s)
{
    memset(s->regs, 0, sizeof(s->regs));
}

static uint64_t dbri_read(void *opaque, hwaddr addr, unsigned size)
{
    DBRIState *s = opaque;
    uint32_t val = s->regs[addr >> 2];

    if ((addr >> 2) == DBRI_REG2) {
        /* nothing on the pins: they read low */
        val &= ~DBRI_R2_PIO;
    }

    trace_sun4m_dbri_read(addr, val);
    return val;
}

static void dbri_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    DBRIState *s = opaque;
    unsigned reg = addr >> 2;

    trace_sun4m_dbri_write(addr, val);
    switch (reg) {
    case DBRI_REG0:
        if (val & DBRI_R0_RESET) {
            dbri_reset_regs(s);
            return;
        }
        s->regs[reg] = val & ~DBRI_R0_PROGRAM;
        if (val & DBRI_R0_PROGRAM) {
            dbri_run_queue(s);
        }
        break;
    case DBRI_REG8:
        s->regs[reg] = val;
        dbri_run_queue(s);
        break;
    default:
        s->regs[reg] = val;
        break;
    }
}

static const MemoryRegionOps dbri_ops = {
    .read = dbri_read,
    .write = dbri_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = {
        .min_access_size = 4,
        .max_access_size = 4,
    },
};

static void dbri_reset(DeviceState *dev)
{
    dbri_reset_regs(SUN4M_DBRI(dev));
}

static void dbri_init(Object *obj)
{
    DBRIState *s = SUN4M_DBRI(obj);

    memory_region_init_io(&s->iomem, obj, &dbri_ops, s, "sun-DBRI",
                          DBRI_REG_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    object_property_add_link(obj, "iommu", TYPE_SUN4M_IOMMU,
                             (Object **)&s->iommu,
                             qdev_prop_allow_set_link_before_realize, 0);
}

static const VMStateDescription vmstate_dbri = {
    .name = "sun-DBRI",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, DBRIState, DBRI_NREGS),
        VMSTATE_END_OF_LIST()
    }
};

static void dbri_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    device_class_set_legacy_reset(dc, dbri_reset);
    dc->vmsd = &vmstate_dbri;
    dc->user_creatable = false;
}

static const TypeInfo dbri_info = {
    .name          = TYPE_SUN4M_DBRI,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(DBRIState),
    .instance_init = dbri_init,
    .class_init    = dbri_class_init,
};

static void dbri_register_types(void)
{
    type_register_static(&dbri_info);
}

type_init(dbri_register_types)
