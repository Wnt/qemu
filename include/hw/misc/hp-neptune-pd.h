/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the copy image processor
 * behind the BSP's /dev/pd (hw/misc/hp-neptune-pd.c).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_MISC_HP_NEPTUNE_PD_H
#define HW_MISC_HP_NEPTUNE_PD_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define HPN_PD_BASE         0xE1C00000u   /* BSP device 0x98 (+0x10000), source 0xb8 */
#define HPN_PD_SIZE         0x60000

#define TYPE_HP_NEPTUNE_PD "hp-neptune-pd"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptunePdState, HP_NEPTUNE_PD)

#endif
