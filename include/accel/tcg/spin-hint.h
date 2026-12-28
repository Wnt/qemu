/*
 * Known-spin hints: deterministic fast-forward of guest busy-wait loops
 * under -icount (see accel/tcg/spin-hint.c).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */
#ifndef ACCEL_TCG_SPIN_HINT_H
#define ACCEL_TCG_SPIN_HINT_H

#include "exec/vaddr.h"

typedef struct SpinHint SpinHint;

/*
 * Translation time: may the instruction at hint->pc carry the hint?
 * (e.g. the loop's code bytes are the expected ones).
 */
typedef bool SpinHintCheckFn(CPUState *cpu, const SpinHint *hint);

/*
 * Run time, in the vCPU thread, right before the instruction at hint->pc
 * executes; that instruction is the last of its TB, so icount_cpu_now()
 * counts it.  The function may account whole loop iterations with
 * icount_cpu_skip() if, and only if, executing them would leave the CPU
 * and memory state exactly as it is now.
 */
typedef void SpinHintRunFn(CPUState *cpu, const SpinHint *hint);

struct SpinHint {
    vaddr pc;           /* hinted instruction (the loop's backward branch) */
    vaddr lo, hi;       /* loop extent, inclusive (breakpoint check) */
    SpinHintCheckFn *check;
    SpinHintRunFn *run;
    void *opaque;
    const char *name;
};

/*
 * Register a hint (machine init, before the vCPU runs).  @hint must stay
 * valid for the life of the process.  Hints take effect only with -icount
 * in precise mode, without TCG plugins instrumenting the TB, without
 * -d exec, and their run function is skipped while a breakpoint lies in
 * [lo, hi], a watchpoint exists, the vCPU single-steps or an exit is
 * requested.
 */
void tcg_spin_hint_add(SpinHint *hint);

/* translator: the hint at @pc, if any (NULL otherwise) */
const SpinHint *tcg_spin_hint_find(vaddr pc);

#endif
