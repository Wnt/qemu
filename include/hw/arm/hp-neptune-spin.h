/*
 * HP "neptune": busy-wait loops of the firmware (hp-neptune-spin.c).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */
#ifndef HW_ARM_HP_NEPTUNE_SPIN_H
#define HW_ARM_HP_NEPTUNE_SPIN_H

#include "hw/timer/hp-neptune-timer.h"

/* register the loops listed in @path as TCG spin hints (once, at init) */
bool hp_neptune_spin_register(HPNeptuneTimerState *timer, uint64_t ram_size,
                              const char *path, Error **errp);

#endif
