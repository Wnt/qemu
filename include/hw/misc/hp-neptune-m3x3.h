#ifndef HW_MISC_HP_NEPTUNE_M3X3_H
#define HW_MISC_HP_NEPTUNE_M3X3_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define HPN_M3X3_BASE       0xE1500000u   /* BSP device 0x3d, source 0x2b */
#define HPN_M3X3_SIZE       0x4000

#define TYPE_HP_NEPTUNE_M3X3 "hp-neptune-m3x3"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneM3x3State, HP_NEPTUNE_M3X3)

#endif
