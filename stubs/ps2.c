/* SPDX-License-Identifier: GPL-2.0-or-later */
/* kh-ramabs is built for every target, also for those without a PS/2 mouse */
#include "qemu/osdep.h"
#include "hw/input/ps2.h"

void ps2_queue(PS2State *s, int b)
{
}

int ps2_queue_empty(PS2State *s)
{
    return 1;
}
