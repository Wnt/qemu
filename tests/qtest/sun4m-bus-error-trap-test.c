/*
 * QTest: the trap a bus error takes on sun4m
 *
 * A load or an instruction fetch from a physical address where nothing
 * answers is a bus error. The SuperSPARC (SS-10, SS-20) takes it as a data
 * or instruction access exception (trap 0x09 or 0x01) with the cause in
 * the SFSR (FT=5, access bus error); SunOS 4.1.3 relies on trap 0x09 when
 * it probes for devices. Stores and loads through the MMU bypass ASIs keep
 * the access error trap (0x29), and so does the microSPARC (SS-5) for all
 * of them.
 *
 * A tiny boot PROM turns the SRMMU on in context 0, which maps the PROM at
 * virtual 0, RAM at virtual 0x01000000 and an unassigned physical region at
 * virtual 0x0d000000, enables traps and makes one access there. Every trap
 * goes to a handler in RAM that stores the trap type, the SFSR and the
 * SFAR and stops.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"

#define VA_RAM          0x01000000u     /* virtual address of RAM */
#define VA_HOLE         0x0d000000u     /* virtual address of the hole */
#define FAULT_OFFSET    0x00080000u     /* the access, in the hole */
#define CTX_TABLE       0x2000ULL
#define CTX0_L1         0x3000ULL
#define TRAP_TABLE      0x4000u         /* offset of the trap table in RAM */
#define HANDLER         0x5000u         /* offset of the trap handler */
#define MARK_STAGE      0x1004u         /* offsets of the markers in RAM */
#define MARK_TRAP       0x1020u
#define MARK_SFSR       0x1024u
#define MARK_SFAR       0x1028u
#define PROM_WORDS      0x200
#define CODE            0x100           /* word index of the code */
#define NOP             0x01000000

#define TT_TFAULT       0x01            /* instruction access exception */
#define TT_DFAULT       0x09            /* data access exception */
#define TT_CODE_ACCESS  0x21            /* instruction access error */
#define TT_DATA_ACCESS  0x29            /* data access error */
#define SFSR_FT(x)      (((x) >> 2) & 7)
#define FT_BUS_ERROR    5

typedef enum {
    ACCESS_LOAD,        /* ld [VA_HOLE + FAULT_OFFSET] */
    ACCESS_STORE,       /* st [VA_HOLE + FAULT_OFFSET] */
    ACCESS_FETCH,       /* jmp VA_HOLE + FAULT_OFFSET */
    ACCESS_ASI_LOAD,    /* lda [addr] asi */
} AccessKind;

typedef struct {
    const char *name;
    const char *machine;
    const char *cpu;            /* extra -cpu option, or NULL */
    uint64_t prom_base;
    uint64_t hole;              /* physical address mapped at VA_HOLE */
    AccessKind kind;
    uint8_t asi;                /* ACCESS_ASI_LOAD: the ASI */
    uint32_t addr;              /* ACCESS_ASI_LOAD: the address */
    uint32_t tt;                /* the trap expected */
} TestCase;

static uint32_t sethi_o3(uint32_t addr)
{
    return 0x17000000 | (addr >> 10);           /* sethi %hi(addr), %o3 */
}

static char *write_prom(const TestCase *t)
{
    uint32_t access[2];
    const uint32_t setup[] = {
        0x03004010,             /* sethi %hi(0x01004000), %g1 */
        0x81986000,             /* wr    %g1, 0, %tbr        trap table */
        0x90102100,             /* mov   0x100, %o0 */
        0x92102200,             /* mov   0x200, %o1 */
        0xd2a20080,             /* sta   %o1, [%o0] 4        context table pointer */
        0x90102200,             /* mov   0x200, %o0 */
        0xc0a20080,             /* sta   %g0, [%o0] 4        context 0 */
        0x81902000,             /* wr    %g0, 0, %wim */
        0x81882f80,             /* wr    %g0, 0xf80, %psr    S, PIL 15 */
        NOP, NOP, NOP,
        0xd4800080,             /* lda   [%g0] 4, %o2        MMU control register */
        0x9412a001,             /* or    %o2, 1, %o2         MMU on */
        0xd4a00080,             /* sta   %o2, [%g0] 4 */
        0x81882fa0,             /* wr    %g0, 0xfa0, %psr    traps on */
        NOP, NOP, NOP,
        0x07004004,             /* sethi %hi(0x01001000), %g3 */
        0x88102001,             /* mov   1, %g4 */
        0xc820e004,             /* st    %g4, [%g3 + 4]      stage 1 */
    };
    const uint32_t end[] = {
        NOP,                    /* (delay slot) */
        0x88102002,             /* mov   2, %g4              no trap */
        0xc820e004,             /* st    %g4, [%g3 + 4]      stage 2 */
        0x10800000,             /* b     . */
        NOP,
    };
    uint32_t be[PROM_WORDS] = { 0 };
    char *path = NULL;
    int fd, i, n = CODE;

    switch (t->kind) {
    case ACCESS_LOAD:
        access[0] = sethi_o3(VA_HOLE + FAULT_OFFSET);
        access[1] = 0xd802e000;                 /* ld    [%o3], %o4 */
        break;
    case ACCESS_STORE:
        access[0] = sethi_o3(VA_HOLE + FAULT_OFFSET);
        access[1] = 0xc022e000;                 /* st    %g0, [%o3] */
        break;
    case ACCESS_FETCH:
        access[0] = sethi_o3(VA_HOLE + FAULT_OFFSET);
        access[1] = 0x81c2e000;                 /* jmp   %o3 */
        break;
    case ACCESS_ASI_LOAD:
        access[0] = sethi_o3(t->addr);
        access[1] = 0xd882c000 | (t->asi << 5); /* lda   [%o3] asi, %o4 */
        break;
    default:
        g_assert_not_reached();
    }

    /* Reset (trap 0): b 0x400 */
    be[0] = cpu_to_be32(0x10800000 | CODE);
    be[1] = cpu_to_be32(NOP);
    for (i = 0; i < ARRAY_SIZE(setup); i++) {
        be[n++] = cpu_to_be32(setup[i]);
    }
    for (i = 0; i < ARRAY_SIZE(access); i++) {
        be[n++] = cpu_to_be32(access[i]);
    }
    for (i = 0; i < ARRAY_SIZE(end); i++) {
        be[n++] = cpu_to_be32(end[i]);
    }
    fd = g_file_open_tmp("sun4m-bus-error-trap-prom-XXXXXX", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, be, sizeof(be)), ==, sizeof(be));
    close(fd);
    return path;
}

/*
 * The trap table at TRAP_TABLE branches to the handler at HANDLER, which
 * stores the SFSR, the SFAR and the trap type (last) and stops.
 */
static void write_trap_table(QTestState *qts)
{
    const uint32_t handler[] = {
        0x03004004,             /* sethi %hi(0x01001000), %g1 */
        0x85580000,             /* rd    %tbr, %g2 */
        0x8530a004,             /* srl   %g2, 4, %g2 */
        0x8408a0ff,             /* and   %g2, 0xff, %g2      trap type */
        0x86102300,             /* mov   0x300, %g3 */
        0xc880c080,             /* lda   [%g3] 4, %g4        SFSR */
        0x86102400,             /* mov   0x400, %g3 */
        0xca80c080,             /* lda   [%g3] 4, %g5        SFAR */
        0xc8206024,             /* st    %g4, [%g1 + 0x24] */
        0xca206028,             /* st    %g5, [%g1 + 0x28] */
        0xc4206020,             /* st    %g2, [%g1 + 0x20] */
        0x10800000,             /* b     . */
        NOP,
    };
    uint32_t be[256 * 4] = { 0 };
    int i;

    for (i = 0; i < 256; i++) {
        uint32_t disp = (HANDLER - (TRAP_TABLE + 16 * i)) / 4;

        be[4 * i] = cpu_to_be32(0x10800000 | disp);  /* b     handler */
        be[4 * i + 1] = cpu_to_be32(NOP);
    }
    qtest_memwrite(qts, TRAP_TABLE, be, sizeof(be));
    for (i = 0; i < ARRAY_SIZE(handler); i++) {
        qtest_writel(qts, HANDLER + 4 * i, handler[i]);
    }
}

static void write_tables(QTestState *qts, const TestCase *t)
{
    /* Context table: the PTD of context 0's level 1 table */
    qtest_writel(qts, CTX_TABLE, (CTX0_L1 >> 4) | 1);
    /* The PROM at 0 (16 MB, ACC 2 RX), RAM at VA_RAM (RWX) */
    qtest_writel(qts, CTX0_L1, (uint32_t)(t->prom_base >> 4) | 0x0a);
    qtest_writel(qts, CTX0_L1 + 4 * (VA_RAM >> 24), 0x0e);
    /* The hole at VA_HOLE (RWX) */
    qtest_writel(qts, CTX0_L1 + 4 * (VA_HOLE >> 24),
                 (uint32_t)(t->hole >> 4) | 0x0e);
    write_trap_table(qts);
}

static void test_bus_error_trap(const void *data)
{
    const TestCase *t = data;
    g_autofree char *prom = write_prom(t);
    g_autofree char *cpu = t->cpu ? g_strdup_printf("-cpu %s", t->cpu)
                                  : g_strdup("");
    gint64 end = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND;
    QTestState *qts = qtest_initf("-machine %s %s -accel tcg -m 64 "
                                  "-bios %s -S", t->machine, cpu, prom);
    uint32_t sfsr;

    write_tables(qts, t);
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");

    while (qtest_readl(qts, MARK_TRAP) == 0 &&
           qtest_readl(qts, MARK_STAGE) < 2) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(1000);
    }
    /* It got to the access, which trapped */
    g_assert_cmpuint(qtest_readl(qts, MARK_STAGE), ==, 1);
    g_assert_cmphex(qtest_readl(qts, MARK_TRAP), ==, t->tt);
    sfsr = qtest_readl(qts, MARK_SFSR);
    g_assert_cmpuint(SFSR_FT(sfsr), ==, FT_BUS_ERROR);
    if (t->kind != ACCESS_FETCH) {
        /* The SFAR holds the (low 32 bits of the) physical address */
        uint32_t pa = t->kind == ACCESS_ASI_LOAD
                      ? t->addr : (uint32_t)t->hole + FAULT_OFFSET;
        g_assert_cmphex(qtest_readl(qts, MARK_SFAR), ==, pa);
    }
    qtest_quit(qts);
    unlink(prom);
}

#define SS10_PROM       0xff0000000ULL
#define SS10_HOLE       0xd0d000000ULL  /* nothing there on an SS-10 */
#define SS5_PROM        0x70000000ULL
#define SS5_HOLE        0x2d000000ULL   /* nothing there on an SS-5 */

int main(int argc, char **argv)
{
    static const TestCase cases[] = {
        /* SuperSPARC: loads and fetches take an access exception */
        { "ss10/load", "SS-10", NULL, SS10_PROM, SS10_HOLE,
          ACCESS_LOAD, 0, 0, TT_DFAULT },
        { "ss10/fetch", "SS-10", NULL, SS10_PROM, SS10_HOLE,
          ACCESS_FETCH, 0, 0, TT_TFAULT },
        /* Stores and the MMU bypass ASIs keep the access error */
        { "ss10/store", "SS-10", NULL, SS10_PROM, SS10_HOLE,
          ACCESS_STORE, 0, 0, TT_DATA_ACCESS },
        { "ss10/asi-0x20-load", "SS-10", NULL, SS10_PROM, SS10_HOLE,
          ACCESS_ASI_LOAD, 0x20, 0x0d080000, TT_DATA_ACCESS },
        { "ss10/asi-0x2d-load", "SS-10", NULL, SS10_PROM, SS10_HOLE,
          ACCESS_ASI_LOAD, 0x2d, 0x0d080000, TT_DATA_ACCESS },
        /* The CPU property turns it off */
        { "ss10/load-feature-off", "SS-10",
          "TI-SuperSparc-II,-buserr-access-exc", SS10_PROM, SS10_HOLE,
          ACCESS_LOAD, 0, 0, TT_DATA_ACCESS },
        /* microSPARC-II: the access error as before */
        { "ss5/load", "SS-5", NULL, SS5_PROM, SS5_HOLE,
          ACCESS_LOAD, 0, 0, TT_DATA_ACCESS },
        { "ss5/fetch", "SS-5", NULL, SS5_PROM, SS5_HOLE,
          ACCESS_FETCH, 0, 0, TT_CODE_ACCESS },
        { "ss5/store", "SS-5", NULL, SS5_PROM, SS5_HOLE,
          ACCESS_STORE, 0, 0, TT_DATA_ACCESS },
        { "ss5/asi-0x20-load", "SS-5", NULL, SS5_PROM, SS5_HOLE,
          ACCESS_ASI_LOAD, 0x20, 0x2d080000, TT_DATA_ACCESS },
    };
    int i;

    g_test_init(&argc, &argv, NULL);

    if (qtest_has_accel("tcg")) {
        for (i = 0; i < ARRAY_SIZE(cases); i++) {
            g_autofree char *name =
                g_strdup_printf("sun4m-bus-error-trap/%s", cases[i].name);
            qtest_add_data_func(name, &cases[i], test_bus_error_trap);
        }
    }

    return g_test_run();
}
