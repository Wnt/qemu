/*
 * HP "neptune" SoC: PL310-style L2 cache controller stub at 0xE8002000.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */
#ifndef HW_MISC_HP_NEPTUNE_L2C_H
#define HW_MISC_HP_NEPTUNE_L2C_H

#include "hw/arm/hp-neptune-io.h"
#include "hw/arm/hp-neptune-cache.h"

#define TYPE_HP_NEPTUNE_L2C "hp-neptune-l2c"
#define HPN_L2C_BASE        0xE8002000u
#define HPN_L2C_SIZE        0x1000
#define HPN_LINEBUF_BASE    0xE4020000u   /* print-video line buffers */
#define HPN_LINEBUF_SIZE    0x20000

/* the catch-all whose word state a pre-stub snapshot holds for 0xE8002000 */
void hpn_l2c_set_io(DeviceState *dev, HPNeptuneIOState *io);
/* the cache model that hears the L2C's maintenance operations */
void hpn_l2c_set_cache(DeviceState *dev, HPNeptuneCache *cache);
/* a register's current word (after the catch-all take-over) */
uint32_t hpn_l2c_peek(DeviceState *dev, uint32_t off);

#endif
