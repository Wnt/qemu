/*
 * QTest: SuperSPARC boot mode with the MMU enabled on sun4m
 *
 * On the SuperSPARC (Viking) the boot mode bit of the MMU control register
 * (bit 13) sends every instruction fetch to the boot PROM, whether the MMU
 * is enabled or not; data accesses are translated when it is. Sun's
 * SPARCserver 600MP boot PROM tests the MMU control register's bits in boot
 * mode, the MMU enable bit among them, and goes on fetching from the PROM.
 * QEMU translated the fetch once the MMU was on and stopped on the
 * instruction access fault ("Trap 0x01 while interrupts disabled").
 *
 * The test PROM sets up a context table whose context 0 maps virtual 0 to
 * RAM at 0x01000000, where the test writes a run of nops ending in code
 * that stores 0x5a at physical WRONG_PATH. With traps disabled the PROM
 * enables the MMU (keeping or clearing boot mode) and then stores 1 at
 * physical PROM_PATH through the MMU bypass ASI. A fetch that still comes
 * from the PROM stores 1; a translated fetch runs the code in RAM and
 * stores 0x5a. The microSPARC (SS-5) and a SuperSPARC without the
 * boot-mode-ifetch feature keep translating.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"

#define CTX_TABLE       0x2000ULL
#define CTX0_L1         0x3000ULL
#define PROM_PATH       0x1004u     /* markers (physical) */
#define WRONG_PATH      0x1008u
#define RAM_CODE        0x01000000ULL   /* what virtual 0 maps to */
#define PROM_WORDS      0x200
#define CODE            0x100           /* word index of the code */
#define STUB            0x200           /* word index of the RAM stub */
#define NOP             0x01000000

static char *write_prom(bool clear_bm)
{
    const uint32_t code[] = {
        0x07000004,             /* sethi %hi(0x1000), %g3 */
        0x8610e004,             /* or    %g3, 4, %g3         PROM_PATH */
        0x90102100,             /* mov   0x100, %o0 */
        0x92102200,             /* mov   0x200, %o1 */
        0xd2a20080,             /* sta   %o1, [%o0] 4        context table pointer */
        0x90102200,             /* mov   0x200, %o0 */
        0xc0a20080,             /* sta   %g0, [%o0] 4        context 0 */
        0x81882f80,             /* wr    %g0, 0xf80, %psr    S, PIL 15 */
        NOP,
        NOP,
        NOP,
        0xd4800080,             /* lda   [%g0] 4, %o2        MMU control register */
        0x17000008,             /* sethi %hi(0x2000), %o3    boot mode bit */
        clear_bm ? 0x942a800b   /* andn  %o2, %o3, %o2 */
                 : NOP,
        0x9412a001,             /* or    %o2, 1, %o2         MMU on */
        0xd4a00080,             /* sta   %o2, [%g0] 4 */
        NOP,
        NOP,
        NOP,
        0x88102001,             /* mov   1, %g4 */
        0xc8a0c400,             /* sta   %g4, [%g3] 0x20     from the PROM */
        0x10800000,             /* b     . */
        NOP,
    };
    uint32_t be[PROM_WORDS] = { 0 };
    char *path = NULL;
    int fd, i;

    /* Reset (trap 0): b 0x400 */
    be[0] = cpu_to_be32(0x10800000 | CODE);
    be[1] = cpu_to_be32(NOP);
    for (i = 0; i < ARRAY_SIZE(code); i++) {
        be[CODE + i] = cpu_to_be32(code[i]);
    }
    fd = g_file_open_tmp("sun4m-boot-mode-ifetch-prom-XXXXXX", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, be, sizeof(be)), ==, sizeof(be));
    close(fd);
    return path;
}

/*
 * Context 0 maps virtual 0 (16 MB) to RAM_CODE: nops from the code's
 * offset on, then a stub that stores 0x5a at WRONG_PATH and stops.
 */
static void write_tables(QTestState *qts)
{
    const uint32_t stub[] = {
        0x0f000004,             /* sethi %hi(0x1000), %g7 */
        0x8e11e008,             /* or    %g7, 8, %g7         WRONG_PATH */
        0x8810205a,             /* mov   0x5a, %g4 */
        0xc8a1c400,             /* sta   %g4, [%g7] 0x20     fetched from RAM */
        0x10800000,             /* b     . */
        NOP,
    };
    uint32_t be[STUB + ARRAY_SIZE(stub)];
    int i;

    for (i = 0; i < STUB; i++) {
        be[i] = cpu_to_be32(NOP);
    }
    for (i = 0; i < ARRAY_SIZE(stub); i++) {
        be[STUB + i] = cpu_to_be32(stub[i]);
    }
    qtest_memwrite(qts, RAM_CODE, be, sizeof(be));
    qtest_writel(qts, CTX_TABLE, (CTX0_L1 >> 4) | 1);
    qtest_writel(qts, CTX0_L1, (uint32_t)(RAM_CODE >> 4) | 0x0e);
}

typedef struct {
    const char *name;
    const char *machine;
    const char *cpu;
    bool clear_bm;
    bool from_prom;     /* expected: the fetch after MMU on is from the PROM */
} TestCase;

static void test_boot_mode_ifetch(const void *data)
{
    const TestCase *t = data;
    g_autofree char *prom = write_prom(t->clear_bm);
    gint64 end = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND;
    QTestState *qts = qtest_initf("-machine %s%s%s -accel tcg -m 64 "
                                  "-bios %s -S", t->machine,
                                  t->cpu ? " -cpu " : "",
                                  t->cpu ? t->cpu : "", prom);

    write_tables(qts);
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");

    while (qtest_readl(qts, PROM_PATH) == 0 &&
           qtest_readl(qts, WRONG_PATH) == 0) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(1000);
    }
    if (t->from_prom) {
        g_assert_cmpuint(qtest_readl(qts, PROM_PATH), ==, 1);
        g_assert_cmpuint(qtest_readl(qts, WRONG_PATH), ==, 0);
    } else {
        g_assert_cmpuint(qtest_readl(qts, WRONG_PATH), ==, 0x5a);
        g_assert_cmpuint(qtest_readl(qts, PROM_PATH), ==, 0);
    }
    qtest_quit(qts);
    unlink(prom);
}

int main(int argc, char **argv)
{
    static const TestCase cases[] = {
        { "ss10/boot-mode", "SS-10", NULL, false, true },
        { "ss20/boot-mode", "SS-20", "TI-SuperSparc-50", false, true },
        { "ss600mp/boot-mode", "SS-600MP", NULL, false, true },
        { "ss10/boot-mode-cleared", "SS-10", NULL, true, false },
        { "ss10/feature-off", "SS-10", "TI-SuperSparc-II,-boot-mode-ifetch",
          false, false },
        { "ss5/microsparc", "SS-5", NULL, false, false },
    };
    int i;

    g_test_init(&argc, &argv, NULL);

    if (qtest_has_accel("tcg")) {
        for (i = 0; i < ARRAY_SIZE(cases); i++) {
            g_autofree char *name =
                g_strdup_printf("sun4m-boot-mode-ifetch/%s", cases[i].name);
            qtest_add_data_func(name, &cases[i], test_boot_mode_ifetch);
        }
    }

    return g_test_run();
}
