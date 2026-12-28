/*
 * HP "neptune" SoC (Color LaserJet MFP M477) vectored interrupt controller.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_INTC_HP_NEPTUNE_INTC_H
#define HW_INTC_HP_NEPTUNE_INTC_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_HP_NEPTUNE_INTC "hp-neptune-intc"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneIntcState, HP_NEPTUNE_INTC)

#define HPN_INTC_LINES      64
#define HPN_INTC_BANKS      (HPN_INTC_LINES / 32)
#define HPN_INTC_MMIO_SIZE  0x3000

/* sysbus IRQ outputs */
#define HPN_INTC_OUT_IRQ    0
#define HPN_INTC_OUT_FIQ    1

struct HPNeptuneIntcState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq out_irq;
    qemu_irq out_fiq;

    /* properties: reset values of the never-written threshold registers */
    uint32_t irq_threshold_reset;
    uint32_t fiq_threshold_reset;
    uint64_t fiq_lines;                 /* lines always routed to FIQ */

    /* guest-visible state */
    uint32_t enable[HPN_INTC_BANKS];
    uint32_t pending[HPN_INTC_BANKS];
    uint32_t level[HPN_INTC_BANKS];     /* current input levels */
    uint32_t combine[HPN_INTC_BANKS];   /* +0x58/+0x5c, storage only */
    uint32_t irq_threshold;
    uint32_t fiq_threshold;
    uint32_t prio[HPN_INTC_LINES];
    uint32_t handler[HPN_INTC_LINES];
    uint32_t active_irq;                /* line of the last +0x40 answer */
    uint32_t active_fiq;                /* line of the last +0x48 answer */
};

#endif
