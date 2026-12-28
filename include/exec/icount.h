/*
 * icount - Instruction Counter API
 * CPU timers state API
 *
 * Copyright 2020 SUSE LLC
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef EXEC_ICOUNT_H
#define EXEC_ICOUNT_H

/**
 * ICountMode: icount enablement state:
 *
 * @ICOUNT_DISABLED: Disabled - Do not count executed instructions.
 * @ICOUNT_PRECISE: Enabled - Fixed conversion of insn to ns via "shift" option
 * @ICOUNT_ADAPTATIVE: Enabled - Runtime adaptive algorithm to compute shift
 */
typedef enum {
    ICOUNT_DISABLED = 0,
    ICOUNT_PRECISE,
    ICOUNT_ADAPTATIVE,
} ICountMode;

#ifdef CONFIG_TCG
extern ICountMode use_icount;
#define icount_enabled() (use_icount)
#else
#define icount_enabled() ICOUNT_DISABLED
#endif

/* Protect the CONFIG_USER_ONLY test vs poisoning. */
#if defined(COMPILING_PER_TARGET) || defined(COMPILING_SYSTEM_VS_USER)
# ifdef CONFIG_USER_ONLY
#  undef  icount_enabled
#  define icount_enabled() ICOUNT_DISABLED
# endif
#endif

/*
 * Update the icount with the executed instructions. Called by
 * cpus-tcg vCPU thread so the main-loop can see time has moved forward.
 */
void icount_update(CPUState *cpu);

/* get raw icount value */
int64_t icount_get_raw(void);

/* return the virtual CPU time in ns, based on the instruction counter. */
int64_t icount_get(void);
/*
 * convert an instruction counter value to ns, based on the icount shift.
 * This shift is set as a fixed value with the icount "shift" option
 * (precise mode), or it is constantly approximated and corrected at
 * runtime in adaptive mode.
 */
int64_t icount_to_ns(int64_t icount);

/**
 * icount_configure: configure the icount options, including "shift"
 * @opts: Options to parse
 * @errp: pointer to a NULL-initialized error object
 *
 * Return: true on success, else false setting @errp with error
 */
bool icount_configure(QemuOpts *opts, Error **errp);

/* used by tcg vcpu thread to calc icount budget */
int64_t icount_round(int64_t count);

/*
 * Wait states, for a machine that asks for them (the Apple Lisa): no other
 * machine's timing changes.
 *
 * icount_enable_wait_states: called by the machine's init.
 * icount_add_wait: the CPU waits @ns for a device: move the virtual clock
 * on by @ns and make the CPU work out its budget again, so the timers that
 * come due fire on time.  Nothing without icount, or unless enabled.
 */
void icount_enable_wait_states(void);
void icount_add_wait(int64_t ns);

/*
 * Deterministic fast-forward of a known guest busy-wait (accel/tcg/spin-hint.c),
 * for the vCPU thread inside a TB, with -icount in precise mode only:
 *   icount_cpu_now(): instructions executed including the whole current TB
 *     (raw icount as an MMIO read by the TB's last instruction sees it);
 *   icount_cpu_left(): instructions left in the current slice, i.e. before
 *     the next QEMU_CLOCK_VIRTUAL deadline or replay event;
 *   icount_cpu_skip(): account @n (<= left) more executed instructions;
 *   icount_cpu_ns_at(): QEMU_CLOCK_VIRTUAL in ns at raw icount @raw;
 *   icount_cpu_last_before(): the largest raw icount whose clock is < @ns.
 */
int64_t icount_cpu_now(CPUState *cpu);
int64_t icount_cpu_left(CPUState *cpu);
void icount_cpu_skip(CPUState *cpu, int64_t n);
int64_t icount_cpu_ns_at(int64_t raw);
int64_t icount_cpu_last_before(int64_t ns);

/* if the CPUs are idle, start accounting real time to virtual clock. */
void icount_start_warp_timer(void);
/* sleep=off: warp from the vCPU thread while all vCPUs are idle */
bool icount_warp_idle_vcpu(void);
/* sleep=on,pace=R: pace the idle clock from the vCPU thread */
bool icount_pace_enabled(void);
bool icount_pace_ready(void);
bool icount_pace_idle_vcpu(void);
/* rr vCPU thread, BQL held: a slice runs (no main-loop warp meanwhile) */
void icount_set_vcpu_in_slice(bool in_slice);
void icount_account_warp_timer(void);
void icount_notify_exit(void);

#endif /* EXEC_ICOUNT_H */
