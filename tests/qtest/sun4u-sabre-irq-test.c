/*
 * QTest: one interrupt request at a time from the sabre on sun4u
 *
 * The sabre turns an interrupt line into a request (an interrupt vector)
 * for the CPU and keeps one request at a time: the next one is made when
 * the guest clears the current one in its clear register. A PCI interrupt
 * raised while another request was outstanding replaced it, so the guest's
 * clear of the first request no longer matched and was ignored. The CPU
 * takes one vector at a time and drops one sent while it is busy, so the
 * replacing request could get lost too; the sabre then waited forever for
 * a clear and every other interrupt (IDE, serial console) stayed blocked.
 * OpenBSD 8.0 hung like that with wd0 timeouts, the network (sunhme on
 * pciB, a PCI interrupt) racing the IDE controller (an OBIO interrupt).
 *
 * A slot's interrupt-map register written without the valid bit (the guest
 * disabling the interrupt) dropped the outstanding request only when
 * its ino was the slot's number, not when it was one of the slot's inos.
 * A guest doesn't clear the request of an interrupt it has disabled, so
 * the sabre then waited for that clear forever and held back every other
 * interrupt.
 *
 * The sabre's interrupt lines are driven from the test, and its requests
 * go to the test instead of the CPU.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#define SABRE_CONFIG    0x1fe00000000ULL    /* sabre registers (big-endian) */
#define IMR_ENABLED     0x80000000

/* ino 0x20: the IDE controller, an OBIO interrupt */
#define INO_HDD         0x20
#define OBIO_IMR_HDD    (SABRE_CONFIG + 0x1004)
#define OBIO_CLR_HDD    (SABRE_CONFIG + 0x1804)
/* ino 0x2b: the serial console, an OBIO interrupt */
#define INO_SER         0x2b
#define OBIO_IMR_SER    (SABRE_CONFIG + 0x1000 + 0xb * 8 + 4)
#define OBIO_CLR_SER    (SABRE_CONFIG + 0x1800 + 0xb * 8 + 4)
/* ino 0x10: INTA of slot 0 of pciB (bus B, slot 0), where the NIC goes */
#define INO_NIC         0x10
#define PCI_IMR_SLOT4   (SABRE_CONFIG + 0xc00 + 4 * 8 + 4)
#define PCI_CLR_NIC     (SABRE_CONFIG + 0x1400 + INO_NIC * 8 + 4)
/* ino 0x14: INTA of slot 1 of pciB */
#define INO_PCI2        0x14
#define PCI_IMR_SLOT5   (SABRE_CONFIG + 0xc00 + 5 * 8 + 4)
#define PCI_CLR_PCI2    (SABRE_CONFIG + 0x1400 + INO_PCI2 * 8 + 4)
/* ino 4: INTA of slot 1 of pciA, ino number 4 like the NIC's slot */
#define INO_SLOT1       0x04
#define PCI_IMR_SLOT1   (SABRE_CONFIG + 0xc00 + 1 * 8 + 4)
#define PCI_CLR_SLOT1   (SABRE_CONFIG + 0x1400 + INO_SLOT1 * 8 + 4)

static const char *find_sabre(QTestState *qts)
{
    static char path[64];
    int i;

    for (i = 0; i < 64; i++) {
        QDict *rsp;
        bool found;

        snprintf(path, sizeof(path), "/machine/unattached/device[%d]", i);
        rsp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': "
                        "{ 'path': %s, 'property': 'type' } }", path);
        found = qdict_haskey(rsp, "return") &&
                !strcmp(qdict_get_str(rsp, "return"), "sabre");
        qobject_unref(rsp);
        if (found) {
            return path;
        }
    }
    g_assert_not_reached();
}

static const char *sabre;

static QTestState *setup(void)
{
    QTestState *qts = qtest_init("-machine sun4u -nodefaults");

    sabre = find_sabre(qts);
    qtest_irq_intercept_out_named(qts, sabre, "ivec-irq");
    /* What the guest sets up: the interrupts mapped and enabled */
    qtest_writel(qts, OBIO_IMR_HDD, IMR_ENABLED);
    qtest_writel(qts, OBIO_IMR_SER, IMR_ENABLED);
    qtest_writel(qts, PCI_IMR_SLOT4, IMR_ENABLED);
    qtest_writel(qts, PCI_IMR_SLOT5, IMR_ENABLED);
    return qts;
}

static void line(QTestState *qts, int ino, int level)
{
    qtest_set_irq_in(qts, sabre, "pbm-irq", ino, level);
}

static bool requested(QTestState *qts, int ino)
{
    return qtest_get_irq(qts, ino);
}

/*
 * The guest handles a request: the device drops its line (the driver reads
 * its status), then the guest clears the request.
 */
static void handle(QTestState *qts, int ino, uint64_t clr)
{
    line(qts, ino, 0);
    qtest_writel(qts, clr, 0);
    g_assert_false(requested(qts, ino));
}

/* A PCI interrupt while an OBIO request is outstanding */
static void test_pci_waits_for_obio(void)
{
    QTestState *qts = setup();

    line(qts, INO_HDD, 1);
    g_assert_true(requested(qts, INO_HDD));

    /* The NIC's interrupt waits; the IDE request stays */
    line(qts, INO_NIC, 1);
    g_assert_false(requested(qts, INO_NIC));
    g_assert_true(requested(qts, INO_HDD));

    /* Clearing the IDE request brings the NIC's */
    handle(qts, INO_HDD, OBIO_CLR_HDD);
    g_assert_true(requested(qts, INO_NIC));

    /* and clearing that one lets the next IDE interrupt through */
    handle(qts, INO_NIC, PCI_CLR_NIC);
    line(qts, INO_HDD, 1);
    g_assert_true(requested(qts, INO_HDD));
    handle(qts, INO_HDD, OBIO_CLR_HDD);

    qtest_quit(qts);
}

/* A PCI interrupt while another PCI request is outstanding */
static void test_pci_waits_for_pci(void)
{
    QTestState *qts = setup();

    line(qts, INO_PCI2, 1);
    g_assert_true(requested(qts, INO_PCI2));
    line(qts, INO_NIC, 1);
    g_assert_false(requested(qts, INO_NIC));

    handle(qts, INO_PCI2, PCI_CLR_PCI2);
    g_assert_true(requested(qts, INO_NIC));
    handle(qts, INO_NIC, PCI_CLR_NIC);

    qtest_quit(qts);
}

/*
 * The hang: the IDE and the NIC both waiting for the guest, and the serial
 * console's interrupt still has to get through once they are handled.
 */
static void test_console_after_both(void)
{
    QTestState *qts = setup();

    line(qts, INO_HDD, 1);
    line(qts, INO_NIC, 1);
    line(qts, INO_SER, 1);
    g_assert_true(requested(qts, INO_HDD));
    g_assert_false(requested(qts, INO_NIC));
    g_assert_false(requested(qts, INO_SER));

    handle(qts, INO_HDD, OBIO_CLR_HDD);
    g_assert_true(requested(qts, INO_NIC));
    g_assert_false(requested(qts, INO_SER));

    handle(qts, INO_NIC, PCI_CLR_NIC);
    g_assert_true(requested(qts, INO_SER));
    handle(qts, INO_SER, OBIO_CLR_SER);

    qtest_quit(qts);
}

/*
 * The guest disables the NIC's interrupt (its slot's interrupt-map register
 * without the valid bit) while the NIC's request is outstanding: the
 * request goes, and the IDE interrupt gets through without a clear of it.
 */
static void test_pci_disable_drops_request(void)
{
    QTestState *qts = setup();

    line(qts, INO_NIC, 1);
    g_assert_true(requested(qts, INO_NIC));
    line(qts, INO_HDD, 1);
    g_assert_false(requested(qts, INO_HDD));

    qtest_writel(qts, PCI_IMR_SLOT4, 0);
    g_assert_false(requested(qts, INO_NIC));
    g_assert_true(requested(qts, INO_HDD));
    handle(qts, INO_HDD, OBIO_CLR_HDD);

    /* The NIC's line is still up: enabled again, it is requested */
    qtest_writel(qts, PCI_IMR_SLOT4, IMR_ENABLED);
    g_assert_true(requested(qts, INO_NIC));
    handle(qts, INO_NIC, PCI_CLR_NIC);

    qtest_quit(qts);
}

/*
 * Disabling another slot's interrupt leaves the request alone, also that of
 * ino 4 (slot 1) when slot 4 is disabled
 */
static void test_pci_disable_other_slot(void)
{
    QTestState *qts = setup();

    line(qts, INO_PCI2, 1);
    g_assert_true(requested(qts, INO_PCI2));
    qtest_writel(qts, PCI_IMR_SLOT4, 0);
    g_assert_true(requested(qts, INO_PCI2));
    handle(qts, INO_PCI2, PCI_CLR_PCI2);

    /* The request stays when the device drops its line, until cleared */
    qtest_writel(qts, PCI_IMR_SLOT1, IMR_ENABLED);
    line(qts, INO_SLOT1, 1);
    line(qts, INO_SLOT1, 0);
    g_assert_true(requested(qts, INO_SLOT1));
    qtest_writel(qts, PCI_IMR_SLOT4, 0);
    g_assert_true(requested(qts, INO_SLOT1));
    handle(qts, INO_SLOT1, PCI_CLR_SLOT1);

    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("sun4u-sabre-irq/pci-waits-for-obio",
                   test_pci_waits_for_obio);
    qtest_add_func("sun4u-sabre-irq/pci-waits-for-pci",
                   test_pci_waits_for_pci);
    qtest_add_func("sun4u-sabre-irq/console-after-both",
                   test_console_after_both);
    qtest_add_func("sun4u-sabre-irq/pci-disable-drops-request",
                   test_pci_disable_drops_request);
    qtest_add_func("sun4u-sabre-irq/pci-disable-other-slot",
                   test_pci_disable_other_slot);

    return g_test_run();
}
