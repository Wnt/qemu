/*
 * QTest: the deferred fp_exception trap on sun4m
 *
 * The sparc32 FPUs defer fp_exception. An FPop that raises an IEEE 754
 * exception enabled in FSR.TEM does not write its destination and moves
 * the FPU to fp_exception_pending; the integer unit carries on, and the
 * next floating-point instruction (FPop, FBfcc, FP load or store, STFSR)
 * takes the trap, with the FPop in the floating-point queue. If that
 * instruction has a trap of higher priority, it takes that one instead:
 * a misaligned FP store takes mem_address_not_aligned, and the exception
 * stays pending for the FP instruction after it. The boot PROM of the
 * SPARCstation LX tests exactly that in its POST.
 *
 * A boot PROM enables the FPU and the traps, loads 1.0, 0.0 and 3.0 into
 * %f1, %f2 and %f3 and TEM into the FSR, runs an FPop into %f3, two
 * integer instructions, the FP instruction under test and an STFSR. The
 * trap handler notes a mem_address_not_aligned trap and returns past the
 * instruction. For any other trap it stores the trap type, %l1 and %l2,
 * the FSR, drains the queue with STDFQ if qne is set, stores the FSR
 * again and %f3, and stops.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"

/* RAM: markers and data (the PROM runs with the MMU off) */
#define RAM_STAGE       0x1004ULL
#define RAM_TRAP        0x1020ULL       /* trap type, stored last */
#define RAM_PC          0x1024ULL       /* %l1 */
#define RAM_NPC         0x1028ULL       /* %l2 */
#define RAM_FSR         0x102cULL       /* FSR at the trap (or at the end) */
#define RAM_FQ_ADDR     0x1030ULL       /* the entry STDFQ stores */
#define RAM_FQ_INSN     0x1034ULL
#define RAM_FSR2        0x1038ULL       /* FSR after STDFQ */
#define RAM_F3          0x103cULL       /* %f3 */
#define RAM_ALIGN_TRAP  0x1060ULL       /* a mem_address_not_aligned trap */
#define RAM_ALIGN_PC    0x1064ULL
#define PROM_WORDS      0x200
#define CODE            0x100           /* word index of the code */
#define HANDLER         0x180           /* word index of the trap handler */
#define NOP             0x01000000

/* The words of the code */
#define FPOP            25              /* the FPop */
#define NEXT            28              /* the instruction under test */
#define SECOND          30              /* the STFSR after it */

#define FDIVS_1_2_3     0x87a049a2      /* fdivs %f1, %f2, %f3 (1 / 0) */
#define FDIVS_1_1_3     0x87a049a1      /* fdivs %f1, %f1, %f3 (1 / 1) */
#define TEM_ALL         0x0f800000      /* NVM OFM UFM DZM NXM */

#define TT_UNALIGNED    0x07
#define TT_FP_EXCP      0x08
#define FSR_FTT(x)      (((x) >> 14) & 7)
#define FTT_IEEE        1
#define FSR_QNE         (1u << 13)
#define FSR_CEXC(x)     ((x) & 0x1f)
#define FSR_AEXC(x)     (((x) >> 5) & 0x1f)
#define EXC_DZ          0x02

typedef struct TestCase {
    const char *name;
    uint32_t fpop;
    uint32_t tem;
    uint32_t next;
    uint32_t tt;                /* the trap taken, 0: none */
    bool unaligned;             /* NEXT is misaligned */
} TestCase;

static const TestCase cases[] = {
    /*
     * A misaligned FP store or load: its own trap wins, and the STFSR
     * after it takes the fp_exception
     */
    { "misaligned-st", FDIVS_1_2_3, TEM_ALL,
      0xc7206041, TT_FP_EXCP, true },   /* st    %f3, [%g1 + 0x41] */
    { "misaligned-ld", FDIVS_1_2_3, TEM_ALL,
      0xcb006041, TT_FP_EXCP, true },   /* ld    [%g1 + 0x41], %f5 */
    /* V8 wants doubleword alignment for STDF */
    { "misaligned-std", FDIVS_1_2_3, TEM_ALL,
      0xc5386044, TT_FP_EXCP, true },   /* std   %f2, [%g1 + 0x44] */
    /* Any other FP instruction takes the deferred fp_exception */
    { "aligned-st", FDIVS_1_2_3, TEM_ALL,
      0xc7206058, TT_FP_EXCP },     /* st    %f3, [%g1 + 0x58] */
    { "fpop", FDIVS_1_2_3, TEM_ALL,
      0x89a04821, TT_FP_EXCP },     /* fadds %f1, %f1, %f4 */
    { "fmovs", FDIVS_1_2_3, TEM_ALL,
      0x89a00021, TT_FP_EXCP },     /* fmovs %f1, %f4 */
    { "ld", FDIVS_1_2_3, TEM_ALL,
      0xcb006040, TT_FP_EXCP },     /* ld    [%g1 + 0x40], %f5 */
    { "stfsr", FDIVS_1_2_3, TEM_ALL,
      0xc128605c, TT_FP_EXCP },     /* st    %fsr, [%g1 + 0x5c] */
    { "fbfcc", FDIVS_1_2_3, TEM_ALL,
      0x11800002, TT_FP_EXCP },     /* fba   .+8 */
    /* No exception, or a masked one: no trap, as before */
    { "no-exception", FDIVS_1_1_3, TEM_ALL,
      0xc7206058, 0 },
    { "masked", FDIVS_1_2_3, 0,
      0xc7206058, 0 },
    { "misaligned-no-exception", FDIVS_1_1_3, TEM_ALL,
      0xc7206041, 0, true },
};

static const char *const machines[] = { "SS-5", "SS-10", "LX" };

static char *write_prom(const TestCase *t)
{
    const uint32_t code[] = {
        0x05000004,             /*  0 sethi %hi(0x1000), %g2 */
        0x8410afa0,             /*  1 or    %g2, 0xfa0, %g2 */
        0x8188a000,             /*  2 wr    %g2, %psr   EF, PIL 15, S, ET */
        0x81902000,             /*  3 wr    %g0, 0, %wim         for rett */
        NOP, NOP,               /*  4 */
        0x03000004,             /*  6 sethi %hi(0x1000), %g1 */
        0x050fe000,             /*  7 sethi %hi(0x3f800000), %g2   1.0 */
        0xc4206040,             /*  8 st    %g2, [%g1 + 0x40] */
        0xc0206044,             /*  9 st    %g0, [%g1 + 0x44] */
        0x07101000,             /* 10 sethi %hi(0x40400000), %g3   3.0 */
        0xc6206048,             /* 11 st    %g3, [%g1 + 0x48] */
        0x09000000 | (t->tem >> 10), /* 12 sethi %hi(tem), %g4 */
        0xc820604c,             /* 13 st    %g4, [%g1 + 0x4c] */
        0xc3006040,             /* 14 ld    [%g1 + 0x40], %f1 */
        0xc5006044,             /* 15 ld    [%g1 + 0x44], %f2 */
        0xc7006048,             /* 16 ld    [%g1 + 0x48], %f3 */
        0xc108604c,             /* 17 ld    [%g1 + 0x4c], %fsr */
        NOP, NOP, NOP,          /* 18 */
        0x8a102001,             /* 21 mov   1, %g5 */
        0xca206004,             /* 22 st    %g5, [%g1 + 4]      stage 1 */
        NOP, NOP,               /* 23 */
        t->fpop,                /* 25 FPOP */
        0x8a102002,             /* 26 mov   2, %g5 */
        0xca206004,             /* 27 st    %g5, [%g1 + 4]      stage 2 */
        t->next,                /* 28 NEXT */
        NOP,                    /* 29 (delay slot of fba) */
        0xc128605c,             /* 30 st    %fsr, [%g1 + 0x5c]  SECOND */
        0x8a102003,             /* 31 mov   3, %g5 */
        0xca206004,             /* 32 st    %g5, [%g1 + 4]      stage 3 */
        0xc720603c,             /* 33 st    %f3, [%g1 + 0x3c] */
        0xc128602c,             /* 34 st    %fsr, [%g1 + 0x2c] */
        0x10800000,             /* 35 b     . */
        NOP,
    };
    const uint32_t handler[] = {
        0x03000004,             /* sethi %hi(0x1000), %g1 */
        0xa734e004,             /* srl   %l3, 4, %l3 */
        0xa60ce0ff,             /* and   %l3, 0xff, %l3      trap type */
        0x80a4e007,             /* cmp   %l3, 7 */
        0x12800006,             /* bne   1f */
        NOP,
        0xe2206064,             /* st    %l1, [%g1 + 0x64] */
        0xe6206060,             /* st    %l3, [%g1 + 0x60] */
        0x81c4a000,             /* jmp   %l2                 skip it */
        0x81cca004,             /* rett  %l2 + 4 */
        0xe2206024,             /* 1: st %l1, [%g1 + 0x24] */
        0xe4206028,             /* st    %l2, [%g1 + 0x28] */
        0xc128602c,             /* st    %fsr, [%g1 + 0x2c] */
        0xc400602c,             /* ld    [%g1 + 0x2c], %g2 */
        0x07000008,             /* sethi %hi(0x2000), %g3    qne */
        0x80888003,             /* andcc %g2, %g3, %g0 */
        0x02800004,             /* be    2f */
        NOP,
        0xc1306030,             /* std   %fq, [%g1 + 0x30] */
        0xc1286038,             /* st    %fsr, [%g1 + 0x38] */
        0xc720603c,             /* 2: st %f3, [%g1 + 0x3c] */
        0xe6206020,             /* st    %l3, [%g1 + 0x20] */
        0x10800000,             /* b     . */
        NOP,
    };
    uint32_t be[PROM_WORDS] = { 0 };
    char *path = NULL;
    int fd, i;

    G_STATIC_ASSERT(ARRAY_SIZE(code) <= HANDLER - CODE);
    g_assert(code[FPOP] == t->fpop && code[NEXT] == t->next &&
             code[SECOND] == 0xc128605c);

    /* Reset (trap 0): b CODE */
    be[0] = cpu_to_be32(0x10800000 | CODE);
    be[1] = cpu_to_be32(NOP);
    /* Trap i: rd %tbr, %l3; b HANDLER */
    for (i = 1; i < CODE / 4; i++) {
        be[4 * i] = cpu_to_be32(0xa7580000);
        be[4 * i + 1] = cpu_to_be32(0x10800000 | (HANDLER - (4 * i + 1)));
        be[4 * i + 2] = cpu_to_be32(NOP);
    }
    for (i = 0; i < ARRAY_SIZE(code); i++) {
        be[CODE + i] = cpu_to_be32(code[i]);
    }
    for (i = 0; i < ARRAY_SIZE(handler); i++) {
        be[HANDLER + i] = cpu_to_be32(handler[i]);
    }
    fd = g_file_open_tmp("sun4m-fp-deferred-trap-prom-XXXXXX", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, be, sizeof(be)), ==, sizeof(be));
    close(fd);
    return path;
}

typedef struct TestData {
    const char *machine;
    const TestCase *t;
} TestData;

static void test_fp_deferred_trap(const void *data)
{
    const TestData *d = data;
    const TestCase *t = d->t;
    g_autofree char *prom = write_prom(t);
    gint64 end = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND;
    QTestState *qts = qtest_initf("-machine %s -accel tcg -m 64 -bios %s",
                                  d->machine, prom);
    uint32_t fsr, trap_pc;

    while (qtest_readl(qts, RAM_TRAP) == 0 &&
           qtest_readl(qts, RAM_STAGE) < 3) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readl(qts, RAM_TRAP), ==, t->tt);
    fsr = qtest_readl(qts, RAM_FSR);
    if (t->unaligned) {
        /* The misaligned access took mem_address_not_aligned */
        g_assert_cmphex(qtest_readl(qts, RAM_ALIGN_TRAP), ==, TT_UNALIGNED);
        g_assert_cmphex(qtest_readl(qts, RAM_ALIGN_PC), ==, 0x400 + 4 * NEXT);
    } else {
        g_assert_cmphex(qtest_readl(qts, RAM_ALIGN_TRAP), ==, 0);
    }

    if (t->tt == 0) {
        g_assert_cmpuint(qtest_readl(qts, RAM_STAGE), ==, 3);
        g_assert_cmpuint(FSR_FTT(fsr), ==, 0);
        g_assert_cmphex(fsr & FSR_QNE, ==, 0);
        if (t->tem) {
            /* 1.0 / 1.0 */
            g_assert_cmphex(qtest_readl(qts, RAM_F3), ==, 0x3f800000);
            g_assert_cmphex(FSR_CEXC(fsr), ==, 0);
        } else {
            /* Masked division by zero: +inf, cexc and aexc dz */
            g_assert_cmphex(qtest_readl(qts, RAM_F3), ==, 0x7f800000);
            g_assert_cmphex(FSR_CEXC(fsr), ==, EXC_DZ);
            g_assert_cmphex(FSR_AEXC(fsr), ==, EXC_DZ);
        }
    } else {
        /* The integer instructions after the FPop ran */
        g_assert_cmpuint(qtest_readl(qts, RAM_STAGE), ==, 2);
        /*
         * The trap is taken on the next FP instruction, or on the one
         * after a misaligned access
         */
        trap_pc = 0x400 + 4 * (t->unaligned ? SECOND : NEXT);
        g_assert_cmphex(qtest_readl(qts, RAM_PC), ==, trap_pc);
        g_assert_cmphex(qtest_readl(qts, RAM_NPC), ==, trap_pc + 4);
        /* IEEE exception, division by zero, the FQ not empty */
        g_assert_cmpuint(FSR_FTT(fsr), ==, FTT_IEEE);
        g_assert_cmphex(FSR_CEXC(fsr), ==, EXC_DZ);
        g_assert_cmphex(FSR_AEXC(fsr), ==, 0);
        g_assert_cmphex(fsr & FSR_QNE, ==, FSR_QNE);
        /* The FQ holds the FPop; STDFQ empties it */
        g_assert_cmphex(qtest_readl(qts, RAM_FQ_ADDR), ==, 0x400 + 4 * FPOP);
        g_assert_cmphex(qtest_readl(qts, RAM_FQ_INSN), ==, t->fpop);
        g_assert_cmphex(qtest_readl(qts, RAM_FSR2) & FSR_QNE, ==, 0);
        /* The FPop did not write its destination */
        g_assert_cmphex(qtest_readl(qts, RAM_F3), ==, 0x40400000);
    }
    qtest_quit(qts);
    unlink(prom);
}

int main(int argc, char **argv)
{
    static TestData data[ARRAY_SIZE(machines) * ARRAY_SIZE(cases)];
    int i, j, n = 0;

    g_test_init(&argc, &argv, NULL);

    if (qtest_has_accel("tcg")) {
        for (i = 0; i < ARRAY_SIZE(machines); i++) {
            for (j = 0; j < ARRAY_SIZE(cases); j++) {
                g_autofree char *name =
                    g_strdup_printf("sun4m-fp-deferred-trap/%s/%s",
                                    machines[i], cases[j].name);

                data[n].machine = machines[i];
                data[n].t = &cases[j];
                qtest_add_data_func(name, &data[n], test_fp_deferred_trap);
                n++;
            }
        }
    }

    return g_test_run();
}
