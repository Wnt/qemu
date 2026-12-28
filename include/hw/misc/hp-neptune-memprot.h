/*
 * HP "neptune" SoC: the memory controller's region write monitor
 * (0xE0400044, 0xE0400300-0xE04006FF). See hw/misc/hp-neptune-memprot.c.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */
#ifndef HW_MISC_HP_NEPTUNE_MEMPROT_H
#define HW_MISC_HP_NEPTUNE_MEMPROT_H

#include "hw/arm/hp-neptune-io.h"
#include "hw/arm/hp-neptune-cache.h"

#define TYPE_HP_NEPTUNE_MEMPROT   "hp-neptune-memprot"
#define HPN_MEMPROT_SUMMARY_BASE  0xE0400044u
#define HPN_MEMPROT_PORTS_BASE    0xE0400300u
#define HPN_MEMPROT_MMIO_SUMMARY  0
#define HPN_MEMPROT_MMIO_PORTS    1
#define HPN_SRC_MEMPROT           0x071   /* BSP device 0x78, line 25 on 0xf */

/* before realize: the catch-all, the cache model and the DRAM region */
void hpn_memprot_setup(DeviceState *dev, HPNeptuneIOState *io,
                       HPNeptuneCache *cache, MemoryRegion *ram);

#endif
