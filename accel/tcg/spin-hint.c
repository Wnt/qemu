/*
 * Known-spin hints: deterministic fast-forward of guest busy-wait loops.
 *
 * A guest that waits by spinning (an idle loop testing a variable that only
 * an interrupt changes, a delay loop polling a timer counter) executes
 * millions of identical loop iterations under -icount.  A board can
 * register a hint on the backward branch of such a loop.  The translator
 * then emits a helper call before that instruction and ends the TB after
 * it; the board's run function looks at the CPU state and, when the state
 * is a fixed point of the loop body (one more iteration would leave every
 * register, flag and memory location as it is, given the values the
 * iteration will read), accounts k further iterations with
 * icount_cpu_skip() instead of executing them, k bounded by
 * icount_cpu_left(), i.e. by the next QEMU_CLOCK_VIRTUAL deadline or
 * replay event.  Nothing can interrupt the loop before that point: device
 * timers fire only at the end of the icount slice, and the run function
 * declines when an interrupt is deliverable or an exit is requested.
 * Executing the iterations and skipping them therefore end in the same
 * state at the same instruction count; guest execution is unchanged.
 *
 * Generic code here: registry, the translator hook, the helper with the
 * checks that would make skipping observable from the host side
 * (breakpoints in the loop, watchpoints, single-step, plugins, -d exec).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "hw/core/cpu.h"
#include "exec/cpu-common.h"
#include "exec/icount.h"
#include "exec/helper-proto-common.h"
#include "accel/tcg/spin-hint.h"

#define SPIN_HINT_MAX 64

static SpinHint *spin_hints[SPIN_HINT_MAX];
static unsigned spin_hint_count;

void tcg_spin_hint_add(SpinHint *hint)
{
    g_assert(spin_hint_count < SPIN_HINT_MAX);
    g_assert(hint->lo <= hint->pc && hint->pc <= hint->hi);
    spin_hints[spin_hint_count] = hint;
    qatomic_set(&spin_hint_count, spin_hint_count + 1);
}

const SpinHint *tcg_spin_hint_find(vaddr pc)
{
    unsigned n = qatomic_read(&spin_hint_count);

    if (likely(n == 0) || icount_enabled() != ICOUNT_PRECISE ||
        qemu_loglevel_mask(CPU_LOG_EXEC)) {
        return NULL;
    }
    for (unsigned i = 0; i < n; i++) {
        if (spin_hints[i]->pc == pc) {
            return spin_hints[i];
        }
    }
    return NULL;
}

void HELPER(spin_hint)(CPUArchState *env, void *opaque)
{
    CPUState *cpu = env_cpu(env);
    const SpinHint *hint = opaque;
    CPUBreakpoint *bp;

    if (cpu_single_stepping(cpu) ||
        qatomic_read(&cpu->neg.icount_decr.u16.high) ||
        !QTAILQ_EMPTY(&cpu->watchpoints) ||
        qemu_loglevel_mask(CPU_LOG_EXEC)) {
        return;
    }
    QTAILQ_FOREACH(bp, &cpu->breakpoints, entry) {
        if (bp->pc >= hint->lo && bp->pc <= hint->hi) {
            return;
        }
    }
    hint->run(cpu, hint);
}
