/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the BSP image scaler
 * (/dev/scale, hw/misc/hp-neptune-scaler.c).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_MISC_HP_NEPTUNE_SCALER_H
#define HW_MISC_HP_NEPTUNE_SCALER_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define HPN_SCALER0_BASE        0xE0C00000u   /* BSP device 0x21, source 0x12 */
#define HPN_SCALER1_BASE        0xE0C80000u   /* BSP device 0x22, source 0x13 */
#define HPN_SCALER_SIZE         0x10000
#define HPN_SCALER_NINST        2

#define TYPE_HP_NEPTUNE_SCALER "hp-neptune-scaler"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneScalerState, HP_NEPTUNE_SCALER)

#endif
