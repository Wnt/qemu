/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the scanner's pixel control
 * blocks and scan pipe DMA, with the CIS sensor and the original on the
 * glass behind them (hw/misc/hp-neptune-scanpipe.c).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_MISC_HP_NEPTUNE_SCANPIPE_H
#define HW_MISC_HP_NEPTUNE_SCANPIPE_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define HPN_SCANPIPE_SPC_BASE   0xE2800000u   /* pixel control S1, S2 +0x100 */
#define HPN_SCANPIPE_SPC_SIZE   0x200
#define HPN_SCANPIPE_IN_BASE    0xE2500000u   /* pipe input channel */
#define HPN_SCANPIPE_COEF_BASE  0xE2510000u   /* coefficient DMA */
#define HPN_SCANPIPE_OUT_BASE   0xE2550000u   /* pipe output channel */
#define HPN_SCANPIPE_CH_SIZE    0x100
#define HPN_SCANPIPE_LUTIN_BASE 0xE2520000u   /* CSC pipe input LUT (CI) */
#define HPN_SCANPIPE_CSC_BASE   0xE2530000u   /* CSC pipe matrix */
#define HPN_SCANPIPE_LUTOUT_BASE 0xE2540000u  /* CSC pipe output LUT */

/* sysbus IRQ outputs */
#define HPN_SCANPIPE_IRQ_PIPE   0   /* BSP device 0xb2, source 0xa0 */
#define HPN_SCANPIPE_IRQ_SPC1   1   /* BSP device 0xa0, source 0xa7 */
#define HPN_SCANPIPE_IRQ_SPC2   2   /* BSP device 0x90, source 0x9a */

#define TYPE_HP_NEPTUNE_SCANPIPE "hp-neptune-scanpipe"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneScanPipeState, HP_NEPTUNE_SCANPIPE)

#endif
