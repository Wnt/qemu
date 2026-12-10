/*
 * QTest: the lance DMA's base address register on sun4m
 *
 * The lance has 24-bit addresses; the Ethernet channel of the DMA2
 * (ledma) adds the upper 8 bits of the 32-bit DVMA address from its
 * fourth register, E_BASE_ADDR, which "defaults to 0xff" (DMA2.txt).
 * QEMU reset it to 0. Solaris 2.6's le driver never writes it: it takes
 * the default, or what a boot PROM left there (the SS-20 PROM sets it
 * only when diag-switch? is true). With 0 and the IOMMU range of 64 MB
 * that Solaris sets on an SS-20, the lance's init block address
 * 0x00400000 misses the IOMMU page that Solaris mapped at 0xff400000,
 * the IOMMU reports an error at level 15, and the kernel overflows its
 * stack ("Trap 0x29 ... while interrupts disabled").
 *
 * The test checks the register after start and after a system reset,
 * that the ESP channel's fourth register stays 0, and has the lance
 * read an init block through the IOMMU with a 64 MB range: from the page
 * mapped at 0xff400000 by default, and an IOMMU error with the register
 * set to 0. Nothing runs on the CPU.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

typedef struct {
    const char *machine;
    uint64_t dma_base;          /* espdma; ledma at +0x10 */
    uint64_t le_base;
    uint64_t iommu_base;
} LedmaCase;

static const LedmaCase ss5 = {
    "SS-5", 0x78400000ULL, 0x78c00000ULL, 0x10000000ULL
};
static const LedmaCase ss20 = {
    "SS-20", 0xef0400000ULL, 0xef0c00000ULL, 0xfe0000000ULL
};
static const LedmaCase lx = {
    "LX", 0x78400000ULL, 0x78c00000ULL, 0x10000000ULL
};

#define ESPDMA_BASE_ADDR(c)     ((c)->dma_base + 0x0c)
#define LEDMA_BASE_ADDR(c)      ((c)->dma_base + 0x1c)
#define LEDMA_BASE_ADDR_RESET   0xff000000

/* The lance's data and address ports */
#define LE_RDP(c)               ((c)->le_base + 0)
#define LE_RAP(c)               ((c)->le_base + 2)
#define CSR0_INIT               0x0001
#define CSR0_IDON               0x0100

#define IOMMU_CTRL(c)           ((c)->iommu_base + 0x0000)
#define IOMMU_BASE(c)           ((c)->iommu_base + 0x0004)
#define IOMMU_AFSR(c)           ((c)->iommu_base + 0x1000)
#define IOMMU_AFAR(c)           ((c)->iommu_base + 0x1004)
#define IOMMU_CTRL_64M_ENAB     0x9     /* range 64 MB, enable */
#define IOMMU_AFSR_ERR          0x80000000
#define IOPTE_WRITE             0x4
#define IOPTE_VALID             0x2

/* The IOMMU table (64 KB for 64 MB), the init block and its DVMA address */
#define IOPT_PA                 0x100000
#define INITBLK_PA              0x200000
#define INITBLK_DVMA            0xff400000U
#define DVMA_START_64M          0xfc000000U
#define INITBLK_MODE            0x8003

static QTestState *start(const LedmaCase *c)
{
    return qtest_initf("-M %s -m 64 -nodefaults", c->machine);
}

static void test_reset_value(const void *opaque)
{
    const LedmaCase *c = opaque;
    QTestState *qts = start(c);

    g_assert_cmphex(qtest_readl(qts, LEDMA_BASE_ADDR(c)), ==,
                    LEDMA_BASE_ADDR_RESET);
    g_assert_cmphex(qtest_readl(qts, ESPDMA_BASE_ADDR(c)), ==, 0);

    /* writable, and back to the default after a reset */
    qtest_writel(qts, LEDMA_BASE_ADDR(c), 0);
    g_assert_cmphex(qtest_readl(qts, LEDMA_BASE_ADDR(c)), ==, 0);
    qtest_qmp_assert_success(qts, "{ 'execute': 'system_reset' }");
    qtest_qmp_eventwait(qts, "RESET");
    g_assert_cmphex(qtest_readl(qts, LEDMA_BASE_ADDR(c)), ==,
                    LEDMA_BASE_ADDR_RESET);

    qtest_quit(qts);
}

static void le_csr_write(QTestState *qts, const LedmaCase *c, int csr,
                         uint16_t val)
{
    qtest_writew(qts, LE_RAP(c), csr);
    qtest_writew(qts, LE_RDP(c), val);
}

static uint16_t le_csr_read(QTestState *qts, const LedmaCase *c, int csr)
{
    qtest_writew(qts, LE_RAP(c), csr);
    return qtest_readw(qts, LE_RDP(c));
}

/*
 * Map INITBLK_DVMA to INITBLK_PA with a 64 MB IOMMU range, put a 16-bit
 * init block there and let the lance read it from INITBLK_DVMA's lower
 * 24 bits. Returns the IOMMU's AFSR afterwards; *mode is the mode word
 * the lance took (CSR15).
 */
static uint32_t lance_init_through_iommu(QTestState *qts, const LedmaCase *c,
                                         uint16_t *mode)
{
    uint32_t idx = (INITBLK_DVMA - DVMA_START_64M) >> 12;
    int i;

    qtest_writel(qts, IOMMU_BASE(c), IOPT_PA >> 4);
    qtest_writel(qts, IOMMU_CTRL(c), IOMMU_CTRL_64M_ENAB);
    qtest_writel(qts, IOPT_PA + idx * 4,
                 (INITBLK_PA >> 4) | IOPTE_WRITE | IOPTE_VALID);
    /* AFSR and AFAR clear */
    qtest_readl(qts, IOMMU_AFSR(c));

    /* mode, then the MAC address, filter and ring pointers (zero) */
    qtest_writew(qts, INITBLK_PA, INITBLK_MODE);
    for (i = 2; i < 24; i += 2) {
        qtest_writew(qts, INITBLK_PA + i, 0);
    }

    le_csr_write(qts, c, 1, INITBLK_DVMA & 0xffff);
    le_csr_write(qts, c, 2, (INITBLK_DVMA >> 16) & 0xff);
    le_csr_write(qts, c, 0, CSR0_INIT);
    g_assert_cmphex(le_csr_read(qts, c, 0) & CSR0_IDON, ==, CSR0_IDON);
    *mode = le_csr_read(qts, c, 15);
    return qtest_readl(qts, IOMMU_AFSR(c));
}

static void test_lance_dvma(const void *opaque)
{
    const LedmaCase *c = opaque;
    QTestState *qts = start(c);
    uint16_t mode;
    uint32_t afsr;

    /* the default: the init block comes from 0xff400000 */
    afsr = lance_init_through_iommu(qts, c, &mode);
    g_assert_cmphex(afsr & IOMMU_AFSR_ERR, ==, 0);
    g_assert_cmphex(mode, ==, INITBLK_MODE);
    qtest_quit(qts);

    /* E_BASE_ADDR 0: the lance asks for 0x00400000, which isn't mapped */
    qts = start(c);
    qtest_writel(qts, LEDMA_BASE_ADDR(c), 0);
    afsr = lance_init_through_iommu(qts, c, &mode);
    g_assert_cmphex(afsr & IOMMU_AFSR_ERR, ==, IOMMU_AFSR_ERR);
    g_assert_cmphex(qtest_readl(qts, IOMMU_AFAR(c)), ==,
                    INITBLK_DVMA & 0x00ffffff);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_data_func("/sun4m/ledma/reset-value/ss5", &ss5,
                        test_reset_value);
    qtest_add_data_func("/sun4m/ledma/reset-value/ss20", &ss20,
                        test_reset_value);
    qtest_add_data_func("/sun4m/ledma/reset-value/lx", &lx,
                        test_reset_value);
    qtest_add_data_func("/sun4m/ledma/lance-dvma/ss5", &ss5,
                        test_lance_dvma);
    qtest_add_data_func("/sun4m/ledma/lance-dvma/ss20", &ss20,
                        test_lance_dvma);

    return g_test_run();
}
