/*
 * HP "neptune" SoC (Color LaserJet MFP M477) "move" DMA engine at
 * 0xE0900000 (/dev/move, BSP device 0x62, IRQ source 0x40).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_DMA_HP_NEPTUNE_MOVE_H
#define HW_DMA_HP_NEPTUNE_MOVE_H

#include "hw/core/sysbus.h"
#include "qemu/timer.h"
#include "qom/object.h"

#define TYPE_HP_NEPTUNE_MOVE "hp-neptune-move"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneMoveState, HP_NEPTUNE_MOVE)

#define HPN_MOVE_MMIO_SIZE  0x100
#define HPN_MOVE_NREGS      (HPN_MOVE_MMIO_SIZE / 4)

struct HPNeptuneMoveState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    QEMUTimer *timer;

    /* properties */
    uint32_t bytes_per_us;  /* transfer rate (virtual time), 0 = instant */
    uint32_t setup_ns;      /* fixed start-up latency per transfer */

    /* register file, index = offset / 4 (see hp-neptune-move.c) */
    uint32_t regs[HPN_MOVE_NREGS];

    /* transfer in flight (latched at start) */
    bool busy;
    bool fill;
    uint8_t pattern;
    uint32_t src;
    uint32_t dst;
    uint32_t len;
    uint32_t done_status;   /* IS bits set at completion */
};

#endif
