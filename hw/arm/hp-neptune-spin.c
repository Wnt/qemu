/*
 * HP "neptune" (Color LaserJet MFP M477): busy-wait loops of the
 * firmware, fast-forwarded under -icount (accel/tcg/spin-hint.c).
 *
 * The loops come from a text file (machine property spin-table), one per
 * line, '#' starts a comment; no file, no hints.  All values describe the
 * firmware in use:
 *     NAME idle|poll ADDRESS words=HEX,.. rv=REG[,REG] rb=REG
 *          [rhs=rREG|VALUE reads=N[,N]]     (the last two for poll)
 *
 * Each entry is one loop, identified by its address and its exact code
 * words (checked when its backward branch is translated, so other code at
 * that address, another build or a patched image never matches; the whole
 * loop lies in the branch's page, so a write to it retranslates and
 * re-checks).  The hint runs before the backward branch; it skips k whole
 * iterations only if the current state is a fixed point of the loop body:
 *
 *   idle   scheduler idle loop, IRQs enabled:
 *              L: ldr rT,[rP]; cmp rT,#0; beq L
 *          fixed point: rT = 0, NZCV = cmp(0,0) = 0110, [rP] in RAM (just
 *          read as 0 by this iteration; only an interrupt handler or a
 *          device can change it, and neither can run before the end of
 *          the icount slice).  k = left / 3.
 *
 *   poll   delay loops on an hp-neptune-timer counter (base rB, +0x20):
 *              L: ldr rV,[rB,#0x20]; [ldr rV2,[rB,#0x20]; cmp rV,rV2;
 *                 movne rV,#0;] [ldr rR,=lit;] cmp rV,rhs; blo L
 *          fixed point for counter value v: every rV = v, NZCV =
 *          cmp(v, rhs), branch taken (v < rhs).  The next iterations read
 *          the counter at known instruction offsets from the branch; if
 *          the first such read returns v, every read before the counter's
 *          next step (hp_neptune_timer_peek_count) returns v too and
 *          leaves the state as it is.  k = the iterations whose reads all
 *          come before that step, at most left / period.
 *
 * Both decline while an interrupt is deliverable (the real run would take
 * it at the next TB boundary).  Reads are exact under -icount: an MMIO
 * access is always the last instruction of its TB, so it sees the clock
 * as of its own instruction (raw icount including itself).
 *
 * Guest execution is unchanged; only the host time spent in these loops
 * shrinks.  Machine property spin-skip=off disables it (A/B proofs).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/cutils.h"
#include "qapi/error.h"
#include "hw/core/cpu.h"
#include "exec/icount.h"
#include "exec/target_page.h"
#include "accel/tcg/spin-hint.h"
#include "target/arm/cpu.h"
#include "hw/arm/hp-neptune-spin.h"

#define HPN_TIMER_PA      0xE0220000u
#define HPN_TIMER_PA_SIZE 0x1000u

typedef enum { HPN_SPIN_IDLE, HPN_SPIN_POLL } HPNSpinKind;

#define HPN_SPIN_MAXW 8

typedef struct HPNSpinLoop {
    char *name;
    HPNSpinKind kind;
    uint32_t lo;                    /* first loop instruction (branch target) */
    unsigned nwords;                /* loop length = period in instructions */
    uint32_t words[HPN_SPIN_MAXW];  /* the loop's instruction words */
    /* idle: rv[0] = rT, rb = rP.  poll: rv = registers holding the value */
    int rv[2];
    int nrv;
    int rb;                         /* poll: timer base register */
    int rhs_reg;                    /* poll: compare rhs register, or -1 */
    uint32_t rhs_imm;               /* poll: compare rhs immediate */
    unsigned reads[2];              /* poll: read offsets after the branch */
    unsigned nreads;
} HPNSpinLoop;

static HPNeptuneTimerState *hpn_spin_timer;
static uint64_t hpn_spin_ram_size;

/* translation time: are the loop's code words the expected ones? */
static bool hpn_spin_check(CPUState *cs, const SpinHint *hint)
{
    const HPNSpinLoop *l = hint->opaque;
    uint8_t buf[4 * HPN_SPIN_MAXW];

    if (cpu_memory_rw_debug(cs, l->lo, buf, 4 * l->nwords, false) != 0) {
        return false;
    }
    for (unsigned i = 0; i < l->nwords; i++) {
        /* BE8: instructions are little-endian */
        if (ldl_le_p(buf + 4 * i) != l->words[i]) {
            return false;
        }
    }
    return true;
}

/* would the CPU take an interrupt at the next TB boundary? */
static bool hpn_spin_irq_deliverable(CPUState *cs)
{
    CPUARMState *env = cpu_env(cs);
    int req = qatomic_read(&cs->interrupt_request);

    if (req & ~(CPU_INTERRUPT_HARD | CPU_INTERRUPT_FIQ)) {
        return true;                    /* anything else: be conservative */
    }
    if ((req & CPU_INTERRUPT_HARD) && !(env->daif & PSTATE_I)) {
        return true;
    }
    if ((req & CPU_INTERRUPT_FIQ) && !(env->daif & PSTATE_F)) {
        return true;
    }
    return false;
}

/* NZCV of "cmp a, b" exactly as env holds them */
static bool hpn_spin_flags_are_cmp(CPUARMState *env, uint32_t a, uint32_t b)
{
    uint32_t r = a - b;
    bool n = r >> 31, z = r == 0, c = a >= b;
    bool v = ((a ^ b) & (a ^ r)) >> 31;

    return ((uint32_t)env->NF >> 31) == n && (env->ZF == 0) == z &&
           env->CF == c && ((uint32_t)env->VF >> 31) == v;
}

static bool hpn_spin_va_to_pa(CPUState *cs, uint32_t va, hwaddr *pa)
{
    TranslateForDebugResult r;

    if (!cpu_translate_for_debug(cs, va, &r)) {
        return false;
    }
    *pa = r.physaddr;
    return true;
}

static void hpn_spin_idle(CPUState *cs, const HPNSpinLoop *l)
{
    CPUARMState *env = cpu_env(cs);
    uint32_t p = env->regs[l->rb];
    hwaddr pa;
    int64_t k;

    if (env->regs[l->rv[0]] != 0 || !hpn_spin_flags_are_cmp(env, 0, 0) ||
        hpn_spin_irq_deliverable(cs)) {
        return;
    }
    /* the word read must be plain RAM (or its alias), never MMIO */
    if (!hpn_spin_va_to_pa(cs, p, &pa) ||
        !((pa < hpn_spin_ram_size) ||
          (pa >= 0x40000000 && pa - 0x40000000 < hpn_spin_ram_size)) ||
        (p & 3)) {
        return;
    }
    k = icount_cpu_left(cs) / l->nwords;
    if (k > 0) {
        icount_cpu_skip(cs, k * l->nwords);
    }
}

static void hpn_spin_poll(CPUState *cs, const HPNSpinLoop *l)
{
    CPUARMState *env = cpu_env(cs);
    uint32_t v = env->regs[l->rv[0]];
    uint32_t rhs = l->rhs_reg >= 0 ? env->regs[l->rhs_reg] : l->rhs_imm;
    uint32_t va = env->regs[l->rb] + 0x20, now_v;
    int64_t now, left, first, last, next, rmax, k;
    hwaddr pa;

    for (int i = 1; i < l->nrv; i++) {
        if (env->regs[l->rv[i]] != v) {
            return;
        }
    }
    /* steady state: the flags of "cmp v, rhs", and blo taken (C clear) */
    if (!hpn_spin_flags_are_cmp(env, v, rhs) || env->CF ||
        hpn_spin_irq_deliverable(cs)) {
        return;
    }
    if (!hpn_spin_va_to_pa(cs, va, &pa) || pa < HPN_TIMER_PA ||
        pa - HPN_TIMER_PA >= HPN_TIMER_PA_SIZE) {
        return;
    }
    now = icount_cpu_now(cs);
    left = icount_cpu_left(cs);
    first = now + l->reads[0];
    if (!hp_neptune_timer_peek_count(hpn_spin_timer, pa - HPN_TIMER_PA,
                                     icount_cpu_ns_at(first), &now_v,
                                     &next) || now_v != v) {
        return;
    }
    k = left / l->nwords;
    if (next != INT64_MAX) {
        /* last read of iteration j is at now + (j - 1) * N + reads[last] */
        last = now + l->reads[l->nreads - 1];
        rmax = icount_cpu_last_before(next);
        if (rmax < last) {
            return;
        }
        k = MIN(k, (rmax - last) / l->nwords + 1);
    }
    if (k > 0) {
        icount_cpu_skip(cs, k * l->nwords);
    }
}

static void hpn_spin_run(CPUState *cs, const SpinHint *hint)
{
    const HPNSpinLoop *l = hint->opaque;

    if (l->kind == HPN_SPIN_IDLE) {
        hpn_spin_idle(cs, l);
    } else {
        hpn_spin_poll(cs, l);
    }
}

/* comma-separated numbers of @base into @out; returns how many, 0 = error */
static unsigned hpn_spin_list(const char *str, int base, uint32_t *out,
                              unsigned max)
{
    g_auto(GStrv) v = g_strsplit(str, ",", -1);
    unsigned n = 0;

    for (; v[n]; n++) {
        unsigned int x;

        if (n == max || qemu_strtoui(v[n], NULL, base, &x) < 0) {
            return 0;
        }
        out[n] = x;
    }
    return n;
}

static bool hpn_spin_parse(char *line, HPNSpinLoop *l)
{
    g_auto(GStrv) t = g_strsplit_set(g_strstrip(line), " \t", -1);
    bool have_rhs = false;

    if (g_strv_length(t) < 3 || hpn_spin_list(t[2], 0, &l->lo, 1) != 1) {
        return false;
    }
    if (!strcmp(t[1], "idle")) {
        l->kind = HPN_SPIN_IDLE;
    } else if (!strcmp(t[1], "poll")) {
        l->kind = HPN_SPIN_POLL;
    } else {
        return false;
    }
    l->rb = l->rhs_reg = -1;
    for (int i = 3; t[i]; i++) {
        const char *p;
        uint32_t x[2];

        if (!*t[i]) {
            continue;
        } else if (strstart(t[i], "words=", &p)) {
            l->nwords = hpn_spin_list(p, 16, l->words, HPN_SPIN_MAXW);
        } else if (strstart(t[i], "rv=", &p)) {
            l->nrv = hpn_spin_list(p, 0, x, 2);
            for (int j = 0; j < l->nrv; j++) {
                l->rv[j] = x[j];
            }
        } else if (strstart(t[i], "rb=", &p) && hpn_spin_list(p, 0, x, 1)) {
            l->rb = x[0];
        } else if (strstart(t[i], "rhs=r", &p) && hpn_spin_list(p, 0, x, 1)) {
            l->rhs_reg = x[0];
            have_rhs = true;
        } else if (strstart(t[i], "rhs=", &p) &&
                   hpn_spin_list(p, 0, &l->rhs_imm, 1)) {
            have_rhs = true;
        } else if (strstart(t[i], "reads=", &p)) {
            l->nreads = hpn_spin_list(p, 0, x, 2);
            for (int j = 0; j < l->nreads; j++) {
                l->reads[j] = x[j];
            }
        } else {
            return false;
        }
    }
    for (int j = 0; j < l->nrv; j++) {
        if (l->rv[j] < 0 || l->rv[j] > 14) {
            return false;
        }
    }
    /* the loop must lie in its branch's page (see the comment above) */
    if (!l->nwords || (l->lo & 3) || !l->nrv || l->rb < 0 || l->rb > 14 ||
        l->rhs_reg > 14 ||
        ((l->lo ^ (l->lo + 4 * (l->nwords - 1))) & TARGET_PAGE_MASK)) {
        return false;
    }
    if (l->kind == HPN_SPIN_POLL && (!have_rhs || !l->nreads)) {
        return false;
    }
    l->name = g_strdup(t[0]);
    return true;
}

bool hp_neptune_spin_register(HPNeptuneTimerState *timer, uint64_t ram_size,
                              const char *path, Error **errp)
{
    g_autofree char *text = NULL;
    g_auto(GStrv) lines = NULL;
    GError *gerr = NULL;

    if (!g_file_get_contents(path, &text, NULL, &gerr)) {
        error_setg(errp, "cannot read spin-table '%s': %s", path,
                   gerr->message);
        g_error_free(gerr);
        return false;
    }
    hpn_spin_timer = timer;
    hpn_spin_ram_size = ram_size;
    lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        HPNSpinLoop *l;
        SpinHint *h;

        g_strstrip(lines[i]);
        if (!*lines[i] || *lines[i] == '#') {
            continue;
        }
        l = g_new0(HPNSpinLoop, 1);
        if (!hpn_spin_parse(lines[i], l)) {
            g_free(l);
            error_setg(errp, "spin-table '%s': line %d is not valid", path,
                       i + 1);
            return false;
        }
        /* both live as long as the machine */
        h = g_new0(SpinHint, 1);
        h->pc = l->lo + 4 * (l->nwords - 1);
        h->lo = l->lo;
        h->hi = h->pc;
        h->check = hpn_spin_check;
        h->run = hpn_spin_run;
        h->opaque = l;
        h->name = l->name;
        tcg_spin_hint_add(h);
    }
    return true;
}
