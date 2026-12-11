/*
 * QTest: the memory controller version sun4m presents with more than 512 MB
 *
 * Bits 31:28 of the ECC memory controller's memory enable register name
 * the chip: 0 the SS-600MP's MCC, 1 the SS-10's EMC, 2 the SS-20's SMC.
 * Solaris counts memory above 512 MB as none behind the EMC and SMC,
 * which decode eight SIMM slots of 64 MB, so with more RAM the SS-10 and
 * SS-20 present the MCC under OpenBIOS; with 512 MB and less, and under
 * a Sun PROM, they keep their own chip.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define ECC_MER         0xf00000000ULL
#define MER_IMPL_SHIFT  28

static uint32_t mer_impl(const char *machine, int mb)
{
    QTestState *qts = qtest_initf("-machine %s -m %d", machine, mb);
    uint32_t impl = qtest_readl(qts, ECC_MER) >> MER_IMPL_SHIFT;

    qtest_quit(qts);
    return impl;
}

static void test_ss10(void)
{
    g_assert_cmpuint(mer_impl("SS-10", 256), ==, 1);
    g_assert_cmpuint(mer_impl("SS-10", 512), ==, 1);
    g_assert_cmpuint(mer_impl("SS-10", 576), ==, 0);
    g_assert_cmpuint(mer_impl("SS-10", 2048), ==, 0);
}

static void test_ss20(void)
{
    g_assert_cmpuint(mer_impl("SS-20", 256), ==, 2);
    g_assert_cmpuint(mer_impl("SS-20", 512), ==, 2);
    g_assert_cmpuint(mer_impl("SS-20", 576), ==, 0);
    g_assert_cmpuint(mer_impl("SS-20", 2048), ==, 0);
}

/* A Sun PROM (any firmware not named openbios*) keeps the SMC */
static void test_sun_prom(void)
{
    g_autofree char *path = NULL;
    GError *err = NULL;
    QTestState *qts;
    int fd;

    fd = g_file_open_tmp("sun4m-ecc-prom-XXXXXX", &path, &err);
    g_assert_no_error(err);
    g_assert_cmpint(write(fd, "\x10\x00\x00\x00", 4), ==, 4);
    close(fd);

    qts = qtest_initf("-machine SS-20 -m 1024 -bios %s", path);
    g_assert_cmpuint(qtest_readl(qts, ECC_MER) >> MER_IMPL_SHIFT, ==, 2);
    qtest_quit(qts);
    unlink(path);
}

static void test_ss600mp(void)
{
    g_assert_cmpuint(mer_impl("SS-600MP", 256), ==, 0);
}

/* The MCC keeps only its enable, interrupt and refresh bits in the MER */
static void test_mcc_mer(void)
{
    QTestState *qts = qtest_init("-machine SS-20 -m 1024");

    qtest_writel(qts, ECC_MER, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, ECC_MER), ==, 0x00000103);
    qtest_quit(qts);

    qts = qtest_init("-machine SS-20 -m 512");
    qtest_writel(qts, ECC_MER, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, ECC_MER), ==, 0x20000bff);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("sun4m-ecc/ss10", test_ss10);
    qtest_add_func("sun4m-ecc/ss20", test_ss20);
    qtest_add_func("sun4m-ecc/sun-prom", test_sun_prom);
    qtest_add_func("sun4m-ecc/ss600mp", test_ss600mp);
    qtest_add_func("sun4m-ecc/mcc-mer", test_mcc_mer);

    return g_test_run();
}
