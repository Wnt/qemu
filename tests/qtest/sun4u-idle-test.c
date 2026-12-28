/*
 * QTest: halting the CPU in the idle loop of a guest kernel on sun4u
 *
 * A boot PROM runs a loop laid out as the idle loop of NetBSD, OpenBSD,
 * Solaris 10, Tribblix (illumos built with gcc), Solaris 7 and 8 or
 * FreeBSD 12 (at TL 1, as its kernel runs) on sun4u, and counts its rounds
 * in RAM in the function the loop calls. With the word that says there is
 * work at 0, interrupts enabled at level 0 and none pending, QEMU halts
 * the CPU at that call; with no interrupt to come, the count stops. It must
 * keep going with idle-halt=off, with work, with interrupts disabled and
 * at interrupt level 15. With a tick interrupt every millisecond, each
 * tick must wake the CPU, its handler must run and the loop must go on
 * after it, with far fewer rounds than with idle-halt=off.
 *
 * Linux's arch_cpu_idle() (as Linux 7.3, 6.1 and 7.0 lay it out) is
 * called with interrupts disabled at level 14: the CPU must halt there,
 * not with need_resched() set, interrupts enabled or at level 15, and
 * the tick must wake it at level 14 and be taken when the loop enables
 * interrupts.
 *
 * Linux 3.2's cpu_idle() (Debian 7) spins with interrupts enabled at
 * level 0, as the BSDs do: the CPU must halt there, not at level 14 or
 * 15, not with need_resched() set or interrupts disabled.
 *
 * A tick that fires between QEMU's last check for a pending interrupt and
 * the halt must not be slept through: QEMU writes the trace of the halt
 * (sparc64_idle) between the two, to a FIFO the test has filled, so the
 * CPU stops there with no interrupt pending until the test reads the
 * FIFO, and a tick fires meanwhile. At level 14 (Linux) it raises no
 * interrupt request, only clears the halted state.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"

/*
 * RAM: the word that says there is work (NetBSD's ci_want_resched,
 * OpenBSD's spc_whichqs), the loop's rounds, the ticks, the trap marker,
 * Solaris's CPU structure with its cpu_disp pointer, the disp_t with
 * disp_nrunnable, and the pointer to the idle_cpu function
 */
#define RAM_WORD        0x800ULL
#define RAM_ROUNDS      0x808ULL
#define RAM_TICKS       0x810ULL
#define RAM_TRAP        0x818ULL
#define RAM_NRUNNABLE   0x824ULL        /* disp_t at RAM_WORD, + 0x24 */
#define RAM_CPU         0x840ULL        /* cpu_disp at + 0 */
#define RAM_IDLE_CPU    0x848ULL
#define RAM_TI          0x860ULL        /* Linux's thread_info: %g6 */
#define RAM_TI_FLAGS    0x868ULL        /* its flags, TIF_NEED_RESCHED 8 */
#define RAM_TLB_TYPE    0x870ULL        /* Linux's tlb_type: 1, spitfire */
#define UNMAPPED        0x4000ULL       /* with the D-MMU on: no mapping */

/* PROM: reset at + 0x20, code at + 0x400, trap table at + 0x8000 */
#define PROM_BASE_HI    0x1fff0000      /* << 12 = 0x1fff0000000 */
#define CODE            (0x400 / 4)
#define LOOP            (CODE + 0x40)
#define FUNC            (CODE + 0x1f0)  /* the called functions */
#define TBA             (0x8000 / 4)
#define TT_TICK         0x4e            /* interrupt level 14 */
#define PROM_WORDS      (TBA + 0x400 * 8)   /* the TL 0 and TL>0 tables */

#define NOP             0x01000000

enum { NETBSD, OPENBSD, SOLARIS, TRIBBLIX, SOLARIS7, FREEBSD, LINUX32, LINUX73,
       LINUX61, LINUX70 };

#define IS_LINUX(k)     ((k) >= LINUX73)

static uint32_t call_to(int from, int to)
{
    return 0x40000000 | ((to - from) & 0x3fffffff);
}

/* Bicc with cond, from word index from to to */
static uint32_t bcc_to(int cond, int from, int to)
{
    return (cond << 25) | (2 << 22) | ((to - from) & 0x3fffff);
}

/* BPcc on %xcc with cond, predicted taken */
static uint32_t bpcc_xcc_to(int cond, int from, int to)
{
    return (cond << 25) | (1 << 22) | (2 << 20) | (1 << 19) |
           ((to - from) & 0x7ffff);
}

/* BPcc on %icc with cond, predicted not taken */
static uint32_t bpcc_icc_to(int cond, int from, int to)
{
    return (cond << 25) | (1 << 22) | ((to - from) & 0x7ffff);
}

/* BPcc on %xcc with cond, predicted not taken */
static uint32_t bpcc_xcc_pn_to(int cond, int from, int to)
{
    return (cond << 25) | (1 << 22) | (2 << 20) | ((to - from) & 0x7ffff);
}

/* brnz %o0 */
static uint32_t brnz_o0_to(int from, int to)
{
    int d = to - from;

    return (5 << 25) | (3 << 22) | (8 << 14) |
           (((d >> 14) & 3) << 20) | (d & 0x3fff);
}

/* brz %g1 */
static uint32_t brz_g1_to(int from, int to)
{
    int d = to - from;

    return (1 << 25) | (3 << 22) | (1 << 14) |
           (((d >> 14) & 3) << 20) | (d & 0x3fff);
}

#define BA      8
#define BNE     9
#define BE      1

typedef struct IdleCase {
    const char *name;
    const char *machine;
    uint32_t word;      /* the word that says there is work */
    uint32_t pstate;
    uint32_t pil;
    bool tick;          /* a tick interrupt every millisecond */
    bool halts;
    bool tl_up;         /* the loop one trap level above its kernel's */
    bool unmapped;      /* the D-MMU on and the word at an unmapped address */
} IdleCase;

/* The trap level a kernel idles at: FreeBSD's kernel runs at TL 1 */
static int kernel_tl(int k)
{
    return k == FREEBSD;
}

#define PS_PEF_PRIV_IE  0x16
#define PS_PEF_PRIV     0x14

/*
 * The sun4v branch of Linux's arch_cpu_idle() at p[0], from word index
 * at; never taken here (tlb_type is 1). Returns its length.
 */
static int write_linux_sun4v(uint32_t *p, int at, bool pil14)
{
    int n = 0;

    p[n++] = 0x91902000;                /* wrpr %g0, 0, %pil */
    p[n++] = 0x83518000;                /* rdpr %pstate, %g1 */
    p[n++] = 0x82286002;                /* andn %g1, 2, %g1 */
    p[n++] = 0x8d904000;                /* wrpr %g1, %pstate */
    p[n++] = 0xc259a008;                /* ldx [%g6 + 8], %g1 */
    p[n++] = 0x80886008;                /* btst 8, %g1 */
    p[n] = bpcc_xcc_pn_to(BNE, at + n, at + n + 4); n++;
    p[n++] = NOP;
    p[n] = call_to(at + n, FUNC + 3); n++;      /* sun4v_cpu_yield */
    p[n++] = NOP;
    p[n++] = 0x83518000;                /* rdpr %pstate, %g1 */
    p[n++] = 0x82106002;                /* or %g1, 2, %g1 */
    p[n++] = 0x8d904000;                /* wrpr %g1, %pstate */
    if (pil14) {
        p[n++] = 0x9190200e;            /* wrpr %g0, 14, %pil */
    }
    p[n++] = 0x81cfe008;                /* return %i7 + 8 */
    p[n++] = NOP;
    return n;
}

/*
 * Linux's idle loop at LOOP: interrupts disabled at pil (14, as
 * local_irq_disable() does), arch_cpu_idle() at ACI, interrupts enabled
 * (the tick is taken here). arch_cpu_idle() calls FUNC on sun4u, which
 * counts the round; FUNC + 3 stands in for touch_softlockup_watchdog()
 * and sun4v_cpu_yield().
 */
static int write_linux(uint32_t *p, int k, uint32_t pil)
{
    const int aci = 8;                  /* arch_cpu_idle() at LOOP + 8 */
    uint32_t *a = p + aci;
    int at = LOOP + aci;
    int n = 0, t;

    p[n++] = 0x91902000 | pil;          /* top: wrpr %g0, pil, %pil */
    p[n] = call_to(LOOP + n, at); n++;
    p[n++] = NOP;
    p[n++] = 0x91902000;                /* wrpr %g0, 0, %pil */
    p[n] = bcc_to(BA, LOOP + n, LOOP); n++;
    p[n++] = NOP;

    n = 0;
    a[n++] = 0x9de3bf50;                /* save %sp, -176, %sp */
    a[n++] = 0x03000002;                /* sethi %hi(0x800), %g1 */
    a[n++] = 0xc2006070;                /* ld [%g1 + 0x70], %g1 tlb_type */
    a[n++] = 0x80a06003;                /* cmp %g1, 3 (hypervisor) */
    switch (k) {
    case LINUX73:
        /* be sun4v; nop; call arch_touch_nmi_watchdog; restore */
        a[n] = bpcc_icc_to(BE, at + n, at + n + 4); n++;
        a[n++] = NOP;
        a[n] = call_to(at + n, FUNC); n++;
        a[n++] = 0x81e80000;            /* restore */
        n += write_linux_sun4v(a + n, at + n, true);
        break;
    case LINUX61:
        /*
         * be,pn sun4v; nop; call arch_touch_nmi_watchdog; nop;
         * call touch_softlockup_watchdog; nop; enable interrupts; return
         */
        t = n;
        n += 2;
        a[n] = call_to(at + n, FUNC); n++;
        a[n++] = NOP;
        a[n] = call_to(at + n, FUNC + 3); n++;
        a[n++] = NOP;
        a[n++] = 0x91902000;            /* wrpr %g0, 0, %pil */
        a[n++] = 0x81cfe008;            /* return %i7 + 8 */
        a[n++] = NOP;
        a[t] = bpcc_icc_to(BE, at + t, at + n);
        a[t + 1] = NOP;
        n += write_linux_sun4v(a + n, at + n, false);
        break;
    case LINUX70:
        /*
         * bne,pn sun4u; nop; the sun4v branch; sun4u: call
         * arch_touch_nmi_watchdog; nop; call touch_softlockup_watchdog;
         * nop; return
         */
        t = n;
        n += 2;
        n += write_linux_sun4v(a + n, at + n, true);
        a[t] = bpcc_icc_to(BNE, at + t, at + n);
        a[t + 1] = NOP;
        a[n] = call_to(at + n, FUNC); n++;
        a[n++] = NOP;
        a[n] = call_to(at + n, FUNC + 3); n++;
        a[n++] = NOP;
        a[n++] = 0x81cfe008;            /* return %i7 + 8 */
        a[n++] = NOP;
        break;
    }
    return aci + n;
}

/*
 * Linux 3.2's cpu_idle() at LOOP, as gcc 4.6 lays out Debian 7's kernel,
 * at the interrupt level the PROM set (0 in Linux): FUNC stands in for
 * touch_nmi_watchdog() and counts the round, and for schedule() when
 * need_resched() is set; FUNC + 3 for clear_bit() in the sun4v branch
 */
static int write_linux32(uint32_t *p)
{
    int n = 0;

    p[n++] = 0xc259a008;                /* top: ldx [%g6 + 8], %g1 */
    p[n++] = 0x82086008;                /* and %g1, 8, %g1 */
    p[n] = brz_g1_to(LOOP + n, LOOP + 8); n++;
    p[n++] = 0x92100006;                /*  mov %g6, %o1 */
    p[n] = call_to(LOOP + n, FUNC); n++;         /* schedule() */
    p[n++] = NOP;
    p[n] = bcc_to(BA, LOOP + n, LOOP); n++;
    p[n++] = NOP;
    p[n++] = 0x03000002;                /* sethi %hi(0x800), %g1 */
    p[n++] = 0xc2006070;                /* ld [%g1 + 0x70], %g1 tlb_type */
    p[n++] = 0x80a06003;                /* cmp %g1, 3 (hypervisor) */
    p[n] = bpcc_icc_to(BE, LOOP + n, LOOP + n + 6); n++;     /* be,pn */
    p[n++] = 0x9010200e;                /*  mov 14, %o0 */
    p[n] = call_to(LOOP + n, FUNC); n++;         /* touch_nmi_watchdog */
    p[n++] = NOP;
    p[n] = bpcc_xcc_to(BA, LOOP + n, LOOP); n++;
    p[n++] = NOP;
    p[n] = call_to(LOOP + n, FUNC + 3); n++;     /* sun4v: clear_bit */
    p[n++] = 0x92026008;                /*  add %o1, 8, %o1 */
    p[n] = bcc_to(BA, LOOP + n, LOOP); n++;
    p[n++] = NOP;
    return n;
}

/* Lay the loop of kernel k out at LOOP; returns its length */
static int write_loop(uint32_t *p, int k, uint32_t pil)
{
    int n = 0;

    if (IS_LINUX(k)) {
        return write_linux(p, k, pil);
    }
    if (k == LINUX32) {
        return write_linux32(p);
    }

    switch (k) {
    case NETBSD:
        /*
         * NetBSD 11 idle_loop(): runnable_p() at FUNC + 3 returns 0;
         * cpu_idle() at FUNC counts the round
         */
        p[n] = call_to(LOOP + n, FUNC + 3); n++;     /* top: */
        p[n++] = NOP;
        p[n] = brnz_o0_to(LOOP + n, LOOP + 14); n++;
        p[n++] = NOP;
        p[n] = call_to(LOOP + n, FUNC); n++;         /* cpu_idle */
        p[n++] = NOP;
        p[n] = call_to(LOOP + n, FUNC + 3); n++;
        p[n++] = NOP;
        p[n] = brnz_o0_to(LOOP + n, LOOP + 14); n++;
        p[n++] = NOP;
        p[n++] = 0xc2052000;            /* ld [%l4], %g1 want_resched */
        p[n++] = 0x80a06000;            /* cmp %g1, 0 */
        p[n] = bcc_to(BE, LOOP + n, LOOP); n++;
        p[n++] = NOP;
        break;
    case OPENBSD:
        /* sched_idle(): cpu_idle_cycle() at FUNC counts the round */
        p[n++] = 0xc4052000;            /* top: ld [%l4], %g2 whichqs */
        p[n++] = 0x80a0a000;            /* cmp %g2, 0 */
        p[n] = bcc_to(BNE, LOOP + n, LOOP + 8); n++;
        p[n++] = NOP;
        p[n] = call_to(LOOP + n, FUNC); n++;
        p[n++] = NOP;
        p[n] = bcc_to(BA, LOOP + n, LOOP); n++;
        p[n++] = NOP;
        break;
    case SOLARIS:
        /*
         * Solaris 10 idle(): %l3 = CPU, cpu_disp at + 0 points to the
         * disp_t at RAM_WORD; idle_cpu points to FUNC
         */
        p[n++] = 0xd05ce000;            /* top: ldx [%l3], %o0 */
        p[n++] = 0xca022024;            /* ld [%o0 + 0x24], %g5 */
        p[n++] = 0x80a16000;            /* cmp %g5, 0 */
        p[n] = bcc_to(BNE, LOOP + n, LOOP + 10); n++;
        p[n++] = 0x15000002;            /*  sethi %hi(0x800), %o2 */
        p[n++] = 0xd25aa048;            /* ldx [%o2 + 0x48], %o1 */
        p[n++] = 0x9fc24000;            /* call %o1 */
        p[n++] = NOP;
        p[n] = bcc_to(BA, LOOP + n, LOOP); n++;
        p[n++] = NOP;
        break;
    case TRIBBLIX:
        /*
         * illumos idle() as gcc lays it out: the load of disp_nrunnable
         * overwrites the cpu_disp pointer; %l1 = &idle_cpu
         */
        p[n++] = 0xc25ce000;            /* top: ldx [%l3], %g1 */
        p[n++] = 0xc2006024;            /* ld [%g1 + 0x24], %g1 */
        p[n++] = 0x80a06000;            /* cmp %g1, 0 */
        p[n] = bcc_to(BNE, LOOP + n, LOOP + 10); n++;
        p[n++] = NOP;
        p[n++] = 0xc25c6000;            /* ldx [%l1], %g1 */
        p[n++] = 0x9fc06000;            /* call %g1 + 0 (the other form) */
        p[n++] = NOP;
        p[n] = bpcc_xcc_to(BA, LOOP + n, LOOP); n++;    /* ba,pt %xcc */
        p[n++] = NOP;
        break;
    case SOLARIS7:
        /*
         * Solaris 7 and 8 idle(): disp_nrunnable at %l4 + 0x24 in the CPU
         * structure; with work, swtch() (FUNC) counts the round
         */
        p[n++] = 0xc8052024;            /* top: ld [%l4 + 0x24], %g4 */
        p[n++] = 0x80a12000;            /* cmp %g4, 0 */
        p[n] = bpcc_icc_to(BE, LOOP + n, LOOP + 8); n++;    /* be,pn */
        p[n++] = 0x09000002;            /*  sethi %hi(0x800), %g4 */
        p[n] = call_to(LOOP + n, FUNC); n++;         /* swtch */
        p[n++] = NOP;
        p[n] = bcc_to(BA, LOOP + n, LOOP); n++;
        p[n++] = NOP;
        p[n++] = 0xe0592048;            /* idle: ldx [%g4 + 0x48], %l0 */
        p[n++] = 0x9fc40000;            /* call %l0 */
        p[n++] = NOP;
        p[n] = bcc_to(BA, LOOP + n, LOOP); n++;
        p[n++] = NOP;
        break;
    case FREEBSD:
        /*
         * FreeBSD 12 sched_idletd(): the tdq at %l4, tdq_load at + 0,
         * tdq_cpu_idle at + 0x8c; with work, b top goes through out:,
         * which counts the round. cpu_idle() at FUNC counts it too. The
         * CPU halts at the first idle call (no poll first), so a round is
         * counted before the loop: the test waits for one.
         */
        p[n] = call_to(LOOP + n, FUNC); n++;
        p[n++] = NOP;
        p[n] = bcc_to(BA, LOOP + n, LOOP + 6); n++;
        p[n++] = NOP;
        p[n] = call_to(LOOP + n, FUNC); n++;         /* out: */
        p[n++] = NOP;
        p[n++] = 0x82102001;            /* top: mov 1, %g1 */
        p[n++] = 0xc225208c;            /* st %g1, [%l4 + 0x8c] */
        p[n++] = 0x8143e00f;            /* membar #Sync-ish (0xf) */
        p[n++] = 0xc2052000;            /* ld [%l4], %g1 tdq_load */
        p[n++] = 0x80a06000;            /* cmp %g1, 0 */
        p[n] = bpcc_icc_to(BE, LOOP + n, LOOP + 16); n++;   /* be,pn */
        p[n++] = 0x852c2002;            /*  sll %l0, 2, %g2 */
        p[n++] = 0xc025208c;            /* clr [%l4 + 0x8c] */
        p[n] = bpcc_xcc_to(BA, LOOP + n, LOOP + 4); n++;    /* b top */
        p[n++] = NOP;
        p[n++] = 0x86102800;            /* idle: mov 0x800, %g3 */
        p[n++] = 0xc200e010;            /* ld [%g3 + 0x10], %g1 */
        p[n++] = 0x80a08001;            /* cmp %g2, %g1 */
        p[n++] = 0x90102000;            /* clr %o0 */
        p[n++] = 0x9166a001;            /* movg %xcc, 1, %o0 */
        p[n] = call_to(LOOP + n, FUNC); n++;         /* cpu_idle */
        p[n++] = 0x913a2000;            /*  sra %o0, 0, %o0 */
        p[n++] = 0xc025208c;            /* clr [%l4 + 0x8c] */
        p[n] = bcc_to(BA, LOOP + n, LOOP + 6); n++;
        p[n++] = NOP;
        break;
    }
    /* out: the loop found work; count the round and go round again */
    p[n] = call_to(LOOP + n, FUNC); n++;
    p[n++] = NOP;
    p[n] = bcc_to(BA, LOOP + n, LOOP); n++;
    p[n++] = NOP;
    return n;
}

static char *write_prom(int k, const IdleCase *t)
{
    const uint32_t arm_tick[] = {
        0x83410000,     /* rd    %tick, %g1 */
        0x05000061,     /* sethi %hi(100000), %g2   ~1 ms at 100 MHz */
        0x82004002,     /* add   %g1, %g2, %g1 */
        0x83287001,     /* sllx  %g1, 1, %g1 */
        0x83307001,     /* srlx  %g1, 1, %g1        INT_DIS off */
        0xaf806000,     /* wr    %g1, 0, %tick_cmpr */
    };
    uint32_t *be = g_new0(uint32_t, PROM_WORDS);
    uint32_t code[64];
    char *path = NULL;
    int fd, i, j, n = 0;

    /* Power-on reset at + 0x20: ba CODE */
    be[8] = bcc_to(BA, 8, CODE);
    be[9] = NOP;

    code[n++] = 0x03000000 | (PROM_BASE_HI >> 10);  /* sethi %hi(..), %g1 */
    code[n++] = 0x8328700c;                         /* sllx %g1, 12, %g1 */
    code[n++] = 0x05000020;                         /* sethi %hi(0x8000), %g2 */
    code[n++] = 0x84004002;                         /* add %g1, %g2, %g2 */
    code[n++] = 0x8b90a000;                         /* wrpr %g2, %tba */
    code[n++] = 0x86106000 | (FUNC * 4);            /* or %g1, FUNC, %g3 */
    code[n++] = 0xc6702848;                         /* stx %g3, [0x848] */
    code[n++] = 0x88102000 | t->word;               /* mov word, %g4 */
    code[n++] = 0xc8202800;                         /* st %g4, [0x800] */
    code[n++] = 0xc8202824;                         /* st %g4, [0x824] */
    code[n++] = 0x8a102800;                         /* mov 0x800, %g5 */
    code[n++] = 0xca702840;                         /* stx %g5, [0x840] */
    code[n++] = 0xa8102800;                         /* mov 0x800, %l4 */
    code[n++] = 0xa6102840;                         /* mov 0x840, %l3 */
    code[n++] = 0xa2102848;                         /* mov 0x848, %l1 */
    code[n++] = 0xaa102001;                         /* mov 1, %l5 */
    /* Linux: thread_info flags, tlb_type; register windows */
    code[n++] = 0x8f292003;                         /* sll %g4, 3, %g7 */
    code[n++] = 0xce702868;                         /* stx %g7, [0x868] */
    code[n++] = 0x8e102001;                         /* mov 1, %g7 */
    code[n++] = 0xce202870;                         /* st %g7, [0x870] */
    code[n++] = 0x95902006;                         /* wrpr %g0, 6, %cansave */
    code[n++] = 0x97902000;                         /* wrpr %g0, 0, %canrestore */
    code[n++] = 0x9b902000;                         /* wrpr %g0, 0, %otherwin */
    code[n++] = 0x99902007;                         /* wrpr %g0, 7, %cleanwin */
    if (t->tick) {
        for (i = 0; i < ARRAY_SIZE(arm_tick); i++) {
            code[n++] = arm_tick[i];
        }
    }
    if (t->unmapped) {
        /*
         * Page 0 mapped 1:1 for the kernel in a locked D-TLB entry, the
         * D-MMU on, and the word in the page at UNMAPPED
         */
        code[n++] = 0x82102030;                     /* mov 0x30, %g1 */
        code[n++] = 0xc0f04b00;                     /* stxa %g0, [%g1] 0x58 */
        code[n++] = 0x84102001;                     /* mov 1, %g2 */
        code[n++] = 0x8528b03f;                     /* sllx %g2, 63, %g2 */
        code[n++] = 0x8410a046;                     /* or %g2, 0x46, %g2 */
        code[n++] = 0xc4f00b80;                     /* stxa %g2, [%g0] 0x5c */
        code[n++] = 0x86102008;                     /* mov 8, %g3 */
        code[n++] = 0xc6f008a0;                     /* stxa %g3, [%g0] 0x45 */
        code[n++] = 0x29000000 | (UNMAPPED >> 10);  /* sethi %hi(..), %l4 */
        code[n++] = 0xac102001;                     /* mov 1, %l6 */
    }
    code[n++] = 0x8f902000 | (kernel_tl(k) + t->tl_up); /* wrpr %g0, tl, %tl */
    code[n++] = 0x91902000 | t->pil;                /* wrpr %g0, pil, %pil */
    /* Then %g6 (thread_info) in the normal globals, with PSTATE.AG off */
    code[n++] = 0x8d902000 | t->pstate;             /* wrpr .., %pstate */
    code[n] = bcc_to(BA, CODE + n, LOOP); n++;
    code[n++] = 0x8c102860;                         /*  mov 0x860, %g6 */
    g_assert_cmpint(n, <=, ARRAY_SIZE(code));
    for (i = 0; i < n; i++) {
        be[CODE + i] = code[i];
    }

    n = write_loop(be + LOOP, k, t->pil);
    g_assert_cmpint(LOOP + n, <=, FUNC);

    /* FUNC: count the round; FUNC + 3: return 0 (runnable_p) */
    be[FUNC] = 0xea702808;                          /* stx %l5, [0x808] */
    be[FUNC + 1] = 0x81c3e008;                      /* retl */
    be[FUNC + 2] = 0xaa056001;                      /*  inc %l5 */
    be[FUNC + 3] = 0x81c3e008;                      /* retl */
    be[FUNC + 4] = 0x90102000;                      /*  mov 0, %o0 */
    if (t->unmapped) {
        /* runnable_p: 0 before the idle call, 1 after: no load of the word */
        be[FUNC + 3] = 0xac1da001;                  /* xor %l6, 1, %l6 */
        be[FUNC + 4] = 0x81c3e008;                  /* retl */
        be[FUNC + 5] = 0x90100016;                  /*  mov %l6, %o0 */
    }

    /*
     * Trap tables at TL 0 and TL>0: store the trap type (+ 0x200 at TL>0)
     * at RAM_TRAP and stop
     */
    for (i = 0; i < 0x400; i++) {
        be[TBA + 8 * i] = 0x84102000 | i;           /* mov tt, %g2 */
        be[TBA + 8 * i + 1] = 0xc4702818;           /* stx %g2, [0x818] */
        be[TBA + 8 * i + 2] = 0x10800000;           /* b . */
        be[TBA + 8 * i + 3] = NOP;
    }
    /*
     * The tick, taken at TL 0 or (FreeBSD) TL 1: count it, clear TICK_INT,
     * arm the next, retry
     */
    for (j = 0; j < 2; j++) {
        i = TBA + 8 * (TT_TICK + 0x200 * j);
        be[i++] = 0xc2582810;                       /* ldx [0x810], %g1 */
        be[i++] = 0x82006001;                       /* inc %g1 */
        be[i++] = 0xc2702810;                       /* stx %g1, [0x810] */
        be[i++] = 0xab802001;                       /* wr 1, %clear_softint */
        for (n = 0; n < ARRAY_SIZE(arm_tick); n++) {
            be[i++] = arm_tick[n];
        }
        be[i++] = 0x83f00000;                       /* retry */
    }

    for (i = 0; i < PROM_WORDS; i++) {
        be[i] = cpu_to_be32(be[i]);
    }
    fd = g_file_open_tmp("sun4u-idle-prom-XXXXXX", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, be, PROM_WORDS * 4), ==, PROM_WORDS * 4);
    close(fd);
    g_free(be);
    return path;
}

typedef struct IdleTest {
    int kernel;
    const IdleCase *c;
} IdleTest;

/* The rounds and ticks of 300 ms, once the loop has started */
static void run(int kernel, const IdleCase *c, const char *machine,
                uint64_t *rounds, uint64_t *ticks)
{
    g_autofree char *prom = write_prom(kernel, c);
    gint64 end = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND;
    QTestState *qts = qtest_initf("-machine %s -accel tcg -nodefaults "
                                  "-bios %s", machine, prom);
    uint64_t r0, k0;

    while (qtest_readq(qts, RAM_ROUNDS) == 0) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(1000);
    }
    g_usleep(300 * 1000);
    r0 = qtest_readq(qts, RAM_ROUNDS);
    k0 = qtest_readq(qts, RAM_TICKS);
    g_usleep(300 * 1000);
    *rounds = qtest_readq(qts, RAM_ROUNDS) - r0;
    *ticks = qtest_readq(qts, RAM_TICKS) - k0;
    g_assert_cmphex(qtest_readq(qts, RAM_TRAP), ==, 0);
    qtest_quit(qts);
    unlink(prom);
    g_test_message("%s: %" PRIu64 " rounds, %" PRIu64 " ticks in 300 ms",
                   machine, *rounds, *ticks);
}

static void test_idle(const void *data)
{
    const IdleTest *t = data;
    uint64_t rounds, ticks, spin, spin_ticks;

    run(t->kernel, t->c, t->c->machine, &rounds, &ticks);
    if (t->c->tick) {
        /*
         * ~300 ticks in 300 ms: each wakes the CPU, its handler runs and
         * the loop goes on, spinning 100 us before it halts again. Spinning
         * all the time, as with idle-halt=off, it runs many more rounds.
         */
        run(t->kernel, t->c, "sun4u,idle-halt=off", &spin, &spin_ticks);
        g_assert_cmpuint(ticks, >, 50);
        g_assert_cmpuint(spin_ticks, >, 50);
        g_assert_cmpuint(rounds, >, 0);
        g_assert_cmpuint(rounds * 3, <, spin);
    } else if (t->c->halts) {
        g_assert_cmpuint(rounds, ==, 0);
    } else {
        g_assert_cmpuint(rounds, >, 0);
    }
}

/*
 * NetBSD's loop with ci_want_resched at an address that has no mapping,
 * and work after each call to cpu_idle(), so that the loop never loads
 * the word itself. At the call QEMU looks at the word and finds no
 * mapping: it must leave the loop alone, and leave nothing of its look
 * behind. The guest takes no D-MMU miss, also not when the CPU next
 * leaves its loop for something other than an interrupt (a stop).
 */
static void test_probe_miss(void)
{
    static const IdleCase c = {
        "probe-miss", "sun4u", 0, PS_PEF_PRIV_IE, 0, false, false, false, true
    };
    g_autofree char *prom = write_prom(NETBSD, &c);
    gint64 end = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND;
    QTestState *qts = qtest_initf("-machine sun4u -accel tcg -nodefaults "
                                  "-bios %s", prom);
    uint64_t rounds;
    int i;

    while (qtest_readq(qts, RAM_ROUNDS) == 0) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(1000);
    }
    for (i = 0; i < 5; i++) {
        qtest_qmp_assert_success(qts, "{'execute': 'stop'}");
        qtest_qmp_eventwait(qts, "STOP");
        rounds = qtest_readq(qts, RAM_ROUNDS);
        qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
        qtest_qmp_eventwait(qts, "RESUME");
        g_usleep(20 * 1000);
        g_assert_cmphex(qtest_readq(qts, RAM_TRAP), ==, 0);
        g_assert_cmpuint(qtest_readq(qts, RAM_ROUNDS), >, rounds);
    }
    qtest_quit(qts);
    unlink(prom);
}

#ifndef _WIN32
/* Read what QEMU has written to the FIFO */
static void drain(int fd)
{
    char buf[4096];

    while (read(fd, buf, sizeof(buf)) > 0) {
        /* nothing */
    }
}

/*
 * The tick case with the CPU held between the helper's check and the
 * halt until a tick has fired there: it must take the tick and go on,
 * waking for each tick after it.
 */
static void test_tick_race(const void *data)
{
    const IdleTest *t = data;
    g_autofree char *prom = write_prom(t->kernel, t->c);
    g_autofree char *dir = g_dir_make_tmp("sun4u-idle-XXXXXX", NULL);
    g_autofree char *fifo = g_build_filename(dir, "trace", NULL);
    gint64 end = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND;
    char buf[4096] = { 0 };
    QTestState *qts;
    uint64_t r0, k0, rounds, ticks;
    bool held;
    int fd, i;

    g_assert_nonnull(dir);
    g_assert_cmpint(mkfifo(fifo, 0600), ==, 0);
    fd = open(fifo, O_RDWR | O_NONBLOCK);
    g_assert_cmpint(fd, >=, 0);
    /* Full: the first write of the trace waits for the test to read */
    while (write(fd, buf, sizeof(buf)) > 0) {
        /* nothing */
    }
    while (write(fd, buf, 1) > 0) {
        /* nothing */
    }

    qts = qtest_initf("-machine %s -accel tcg -nodefaults -bios %s "
                      "-trace sparc64_idle -D %s", t->c->machine, prom, fifo);
    while (qtest_readq(qts, RAM_ROUNDS) == 0) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(1000);
    }
    /*
     * Held: no round and no tick for 50 ms, in which the tick (every
     * millisecond) fires
     */
    end = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    r0 = qtest_readq(qts, RAM_ROUNDS);
    k0 = qtest_readq(qts, RAM_TICKS);
    do {
        g_usleep(50 * 1000);
        rounds = qtest_readq(qts, RAM_ROUNDS);
        ticks = qtest_readq(qts, RAM_TICKS);
        held = rounds == r0 && ticks == k0;
        r0 = rounds;
        k0 = ticks;
    } while (!held && g_get_monotonic_time() < end);

    /* Let it go on, and count the ticks it takes after that */
    for (i = 0; i < 300; i++) {
        drain(fd);
        g_usleep(1000);
    }
    r0 = qtest_readq(qts, RAM_ROUNDS);
    k0 = qtest_readq(qts, RAM_TICKS);
    for (i = 0; i < 300; i++) {
        drain(fd);
        g_usleep(1000);
    }
    rounds = qtest_readq(qts, RAM_ROUNDS) - r0;
    ticks = qtest_readq(qts, RAM_TICKS) - k0;
    g_assert_cmphex(qtest_readq(qts, RAM_TRAP), ==, 0);
    drain(fd);
    close(fd);
    qtest_quit(qts);
    unlink(fifo);
    rmdir(dir);
    unlink(prom);
    g_test_message("held %d, then %" PRIu64 " rounds, %" PRIu64
                   " ticks in 300 ms", held, rounds, ticks);

    if (!held) {
        /* The trace didn't wait (QEMU built without the log backend) */
        g_test_skip("the trace of sparc64_idle did not hold the CPU");
        return;
    }
    g_assert_cmpuint(ticks, >, 50);
    g_assert_cmpuint(rounds, >, 0);
}
#endif

int main(int argc, char **argv)
{
    static const char *const kernels[] = {
        "netbsd", "openbsd", "solaris", "tribblix", "solaris7", "freebsd",
        "linux-3.2", "linux-7.3", "linux-6.1", "linux-7.0"
    };
    static const IdleCase cases[] = {
        { "idle", "sun4u", 0, PS_PEF_PRIV_IE, 0, false, true },
        { "off", "sun4u,idle-halt=off", 0, PS_PEF_PRIV_IE, 0, false, false },
        { "work", "sun4u", 1, PS_PEF_PRIV_IE, 0, false, false },
        { "noint", "sun4u", 0, PS_PEF_PRIV, 0, false, false },
        { "pil15", "sun4u", 0, PS_PEF_PRIV_IE, 15, false, false },
        { "tick", "sun4u", 0, PS_PEF_PRIV_IE, 0, true, true },
        /* not one trap level above where the kernel idles (TL 1, or 2) */
        { "tl-up", "sun4u", 0, PS_PEF_PRIV_IE, 0, false, false, true },
    };
    /*
     * Linux: pil is what the idle loop disables interrupts to (14); work
     * is TIF_NEED_RESCHED. The loop must not halt with interrupts enabled
     * (pil 0) or at pil 15. With the tick, the tick wakes the CPU at pil
     * 14 and is taken when the loop enables interrupts.
     */
    static const IdleCase linux_cases[] = {
        { "idle", "sun4u", 0, PS_PEF_PRIV_IE, 14, false, true },
        { "off", "sun4u,idle-halt=off", 0, PS_PEF_PRIV_IE, 14, false, false },
        { "work", "sun4u", 1, PS_PEF_PRIV_IE, 14, false, false },
        { "noint", "sun4u", 0, PS_PEF_PRIV, 14, false, false },
        { "pil0", "sun4u", 0, PS_PEF_PRIV_IE, 0, false, false },
        { "pil15", "sun4u", 0, PS_PEF_PRIV_IE, 15, false, false },
        { "tick", "sun4u", 0, PS_PEF_PRIV_IE, 14, true, true },
    };
    /*
     * Linux 3.2 runs its idle loop at pil 0, as the BSDs do; work is
     * TIF_NEED_RESCHED. Not at pil 14, where later kernels halt.
     */
    static const IdleCase linux32_cases[] = {
        { "idle", "sun4u", 0, PS_PEF_PRIV_IE, 0, false, true },
        { "off", "sun4u,idle-halt=off", 0, PS_PEF_PRIV_IE, 0, false, false },
        { "work", "sun4u", 1, PS_PEF_PRIV_IE, 0, false, false },
        { "noint", "sun4u", 0, PS_PEF_PRIV, 0, false, false },
        { "pil14", "sun4u", 0, PS_PEF_PRIV_IE, 14, false, false },
        { "pil15", "sun4u", 0, PS_PEF_PRIV_IE, 15, false, false },
        { "tick", "sun4u", 0, PS_PEF_PRIV_IE, 0, true, true },
    };
    static IdleTest tests[ARRAY_SIZE(kernels) * ARRAY_SIZE(linux_cases)];
    static IdleTest race_tests[ARRAY_SIZE(kernels)];
    int k, i, n = 0;

    g_test_init(&argc, &argv, NULL);

    if (qtest_has_accel("tcg")) {
        for (k = 0; k < ARRAY_SIZE(kernels); k++) {
            const IdleCase *c = IS_LINUX(k) ? linux_cases :
                                k == LINUX32 ? linux32_cases : cases;
            int nc = IS_LINUX(k) ? ARRAY_SIZE(linux_cases) :
                     k == LINUX32 ? ARRAY_SIZE(linux32_cases) :
                     ARRAY_SIZE(cases);

            for (i = 0; i < nc; i++) {
                IdleTest *t = &tests[n++];
                g_autofree char *name = g_strdup_printf("sun4u-idle/%s/%s",
                                                        kernels[k],
                                                        c[i].name);
                t->kernel = k;
                t->c = &c[i];
                qtest_add_data_func(name, t, test_idle);
#ifndef _WIN32
                if (c[i].tick) {
                    g_autofree char *race = g_strdup_printf(
                        "sun4u-idle/%s/tick-race", kernels[k]);

                    race_tests[k] = *t;
                    qtest_add_data_func(race, &race_tests[k], test_tick_race);
                }
#endif
            }
        }
        qtest_add_func("sun4u-idle/netbsd/probe-miss", test_probe_miss);
    }

    return g_test_run();
}
