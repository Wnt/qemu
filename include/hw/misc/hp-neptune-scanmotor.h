/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the scanner's servo block
 * (sample timers, encoder counters, ADF paper sensors) and the mechanism
 * behind it (hw/misc/hp-neptune-scanmotor.c).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_MISC_HP_NEPTUNE_SCANMOTOR_H
#define HW_MISC_HP_NEPTUNE_SCANMOTOR_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define HPN_SCANMOTOR_SENS_BASE  0xE2400040u   /* sensors + their IRQ */
#define HPN_SCANMOTOR_SENS_SIZE  0x20
#define HPN_SCANMOTOR_MOT_BASE   0xE2402180u   /* channel A, B at +0x80 */
#define HPN_SCANMOTOR_MOT_SIZE   0x100

#define HPN_SCANMOTOR_FB   0     /* channel A: flatbed carriage */
#define HPN_SCANMOTOR_ADF  1     /* channel B: ADF feed */

#define TYPE_HP_NEPTUNE_SCANMOTOR "hp-neptune-scanmotor"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneScanMotorState, HP_NEPTUNE_SCANMOTOR)

/*
 * The motor drivers sit in MICCI2 device 5 (registers 0x45 flatbed, 0x41
 * ADF): it reports every write here. v = direction bits 13:12 | duty 8:0;
 * 0 = bridge off. Device 5 passes 0 while the motor supply is not good.
 */
void hpn_scanmotor_drive(HPNeptuneScanMotorState *s, int axis, uint16_t v);

#endif
