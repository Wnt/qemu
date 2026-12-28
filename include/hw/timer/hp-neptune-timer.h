/*
 * HP "neptune" SoC (Color LaserJet MFP M477) timer block.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_TIMER_HP_NEPTUNE_TIMER_H
#define HW_TIMER_HP_NEPTUNE_TIMER_H

#include "hw/core/sysbus.h"
#include "qemu/timer.h"
#include "qom/object.h"

#define TYPE_HP_NEPTUNE_TIMER "hp-neptune-timer"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneTimerState, HP_NEPTUNE_TIMER)

/*
 * Timers 0..5: BSP device ids 08 09 0a 68 8e bc. Timer 6 (0xE0220600) is
 * not in the device table: main's touch driver uses it directly as a
 * microsecond stopwatch.
 * Migrated in a subsection (older streams have
 * six timers).
 */
#define HPN_TIMER_NUM        7
#define HPN_TIMER_NUM_V1     6        /* timers in the main vmstate array */
#define HPN_TIMER_STRIDE     0x100
#define HPN_TIMER_MMIO_SIZE  0x1000

/*
 * Called when a timer with control bit 2 (reset on expiry) expires.
 * The board logs it; the device does not reset the machine unless the
 * "reset-on-request" property is set.
 */
typedef void HPNeptuneTimerResetHook(void *opaque, int timer, uint32_t load,
                                     uint32_t ctrl, uint32_t count);

typedef struct HPNTimer {
    HPNeptuneTimerState *s;
    QEMUTimer *qt;
    qemu_irq irq;
    int idx;

    uint32_t load;
    uint32_t ctrl;
    uint32_t kick;
    int64_t base_ns;        /* QEMU_CLOCK_VIRTUAL time of count 0 */
    uint32_t frozen;        /* count while stopped */
    uint32_t expired;       /* one-shot reached its load value */
} HPNTimer;

struct HPNeptuneTimerState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    HPNTimer t[HPN_TIMER_NUM];

    /* properties */
    uint32_t tb7_hz;
    bool reset_on_request;

    HPNeptuneTimerResetHook *reset_hook;
    void *reset_hook_opaque;

    uint32_t reset_requests;    /* migrated; QOM "reset-requests" */
};

void hp_neptune_timer_set_reset_hook(HPNeptuneTimerState *s,
                                     HPNeptuneTimerResetHook *hook,
                                     void *opaque);

/*
 * The counter register at block offset @off (timer n: n * 0x100 + 0x20) as
 * a guest read at QEMU_CLOCK_VIRTUAL time @ns would return it, and in
 * *@next_ns the first time after @ns at which a read can return another
 * value without a register write or the timer's expiry callback in between
 * (INT64_MAX: never).  Side-effect free; for the board's known-spin hints.
 * Returns false if @off is not a counter register.
 */
bool hp_neptune_timer_peek_count(HPNeptuneTimerState *s, hwaddr off,
                                 int64_t ns, uint32_t *val, int64_t *next_ns);

#endif
