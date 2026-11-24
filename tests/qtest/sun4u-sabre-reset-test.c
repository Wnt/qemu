/*
 * QTest: the sabre's PCI control/status registers after a reset on sun4u
 *
 * The sabre kept its PCI control/status registers across a system reset,
 * with what the guest had last written there. Solaris writes its error
 * bits back to clear them; after a reboot (the firmware resets the
 * machine) the next boot read them as set and warned "pcipsy0: SERR
 * asserted on pci bus". A reset must leave them as a power-on does.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define SABRE_CONFIG    0x1fe00000000ULL    /* sabre registers (big-endian) */
#define PCI_CONTROL     (SABRE_CONFIG + 0x2000)
#define PCI_CONTROL_END (SABRE_CONFIG + 0x2030)

static void test_pci_control_reset(void)
{
    QTestState *qts = qtest_init("-machine sun4u -nodefaults");
    uint64_t addr;

    /* As at power-on */
    for (addr = PCI_CONTROL; addr < PCI_CONTROL_END; addr += 4) {
        g_assert_cmphex(qtest_readl(qts, addr), ==, 0);
    }

    /* What a guest writes: error bits and its own settings */
    for (addr = PCI_CONTROL; addr < PCI_CONTROL_END; addr += 4) {
        qtest_writel(qts, addr, 0xffffffff);
        g_assert_cmphex(qtest_readl(qts, addr), ==, 0xffffffff);
    }

    qtest_system_reset(qts);

    for (addr = PCI_CONTROL; addr < PCI_CONTROL_END; addr += 4) {
        g_assert_cmphex(qtest_readl(qts, addr), ==, 0);
    }

    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sun4u/sabre/pci-control-reset", test_pci_control_reset);
    return g_test_run();
}
