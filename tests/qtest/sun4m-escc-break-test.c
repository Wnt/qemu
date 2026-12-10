/*
 * QTest: a break on a serial line of the sun4m ESCC
 *
 * A break sets the Break/Abort bit of RR0 and, with the external/status
 * interrupt enabled, latches that interrupt. The bit must go back to 0
 * when the break ends, with a second interrupt and the NUL character a
 * real SCC leaves in the receiver: Solaris and SunOS enter the PROM at the
 * end of a break on the console, and Linux waits for the end in its
 * interrupt handler. RR3 and the vector in RR2 of channel B must name the
 * external/status interrupt, and the guest's Reset Ext/Status Interrupts
 * command must take it away.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

/* SPARCstation 5: ttyb is channel B, ttya channel A, a register every 2 bytes */
#define ESCC            0x71100000ULL
#define TTYB_CTRL       (ESCC + 0)
#define TTYB_DATA       (ESCC + 2)
#define TTYA_CTRL       (ESCC + 4)
#define TTYA_DATA       (ESCC + 6)

/* The pending interrupts of the machine, and the one of this chip */
#define INTCTL_PENDING  0x71e10000ULL
#define SERIAL_IRQ      (1 << 15)

#define WR0_RES_EXT_INT 0x10
#define WR1_EXT_INT     0x01
#define WR1_RXINTALL    0x10
#define WR3_RX8_EN      0xc1
#define WR4_X16_1STOP   0x44
#define WR5_TX8_EN      0x68
#define WR9_RESET_A     0x80
#define WR15_BRK_IE     0x80

#define RR0_RXAV        0x01
#define RR0_BRK         0x80

#define RR3_EXTINTB     0x01
#define RR3_EXTINTA     0x08
#define RR3_RXINTA      0x20

/* RR2 of channel B with the status in bits 1 to 3 */
#define RR2_EXTINTB     0x02
#define RR2_EXTINTA     0x0a
#define RR2_RXINTA      0x0c
#define RR2_NOINT       0x06

/* One character at 9600 baud (10 bits) is 1.04 ms */
#define CHAR_TIME_NS    1100000

static uint8_t rreg(QTestState *qts, uint64_t ctrl, uint8_t reg)
{
    qtest_writeb(qts, ctrl, reg);
    return qtest_readb(qts, ctrl);
}

static void wreg(QTestState *qts, uint64_t ctrl, uint8_t reg, uint8_t val)
{
    qtest_writeb(qts, ctrl, reg);
    qtest_writeb(qts, ctrl, val);
}

static bool irq(QTestState *qts)
{
    return qtest_readl(qts, INTCTL_PENDING) & SERIAL_IRQ;
}

static QTestState *start(void)
{
    return qtest_init("-machine SS-5 -display none "
                      "-chardev null,id=ttya -chardev null,id=ttyb "
                      "-serial chardev:ttya -serial chardev:ttyb");
}

/* 9600 baud 8N1 with the receiver on, as Solaris sets up a console port */
static void setup(QTestState *qts, uint64_t ctrl, uint8_t wr1, uint8_t wr15)
{
    wreg(qts, ctrl, 4, WR4_X16_1STOP);
    wreg(qts, ctrl, 12, 14);
    wreg(qts, ctrl, 13, 0);
    wreg(qts, ctrl, 3, WR3_RX8_EN);
    wreg(qts, ctrl, 5, WR5_TX8_EN);
    wreg(qts, ctrl, 15, wr15);
    wreg(qts, ctrl, 1, wr1);
}

static void send_break(QTestState *qts, const char *id)
{
    qtest_qmp_assert_success(qts,
        "{ 'execute': 'chardev-send-break', 'arguments': { 'id': %s } }", id);
}

/*
 * The break and its end are two interrupts. The end waits for the guest to
 * reset the interrupt of the start, however long the guest takes.
 */
static void test_start_and_end(void)
{
    QTestState *qts = start();

    setup(qts, TTYA_CTRL, WR1_EXT_INT | WR1_RXINTALL, WR15_BRK_IE);
    g_assert_false(irq(qts));
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 0) & (RR0_BRK | RR0_RXAV), ==, 0);

    send_break(qts, "ttya");
    g_assert_true(irq(qts));
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 0) & (RR0_BRK | RR0_RXAV), ==,
                    RR0_BRK);
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 3), ==, RR3_EXTINTA);
    g_assert_cmphex(rreg(qts, TTYB_CTRL, 2), ==, RR2_EXTINTA);

    /* Not serviced yet: the start stays latched past the character time */
    qtest_clock_step(qts, 10 * CHAR_TIME_NS);
    g_assert_true(irq(qts));
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 0) & (RR0_BRK | RR0_RXAV), ==,
                    RR0_BRK);

    /* The guest resets it: the break ends, with a NUL in the receiver */
    wreg(qts, TTYA_CTRL, 0, WR0_RES_EXT_INT);
    g_assert_true(irq(qts));
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 0) & (RR0_BRK | RR0_RXAV), ==,
                    RR0_RXAV);
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 3), ==, RR3_RXINTA | RR3_EXTINTA);
    /* Receive goes first */
    g_assert_cmphex(rreg(qts, TTYB_CTRL, 2), ==, RR2_RXINTA);
    g_assert_cmphex(qtest_readb(qts, TTYA_DATA), ==, 0);
    g_assert_cmphex(rreg(qts, TTYB_CTRL, 2), ==, RR2_EXTINTA);
    g_assert_true(irq(qts));

    /* The end is reset too: nothing is left, and the line is down */
    wreg(qts, TTYA_CTRL, 0, WR0_RES_EXT_INT);
    g_assert_false(irq(qts));
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 3), ==, 0);
    g_assert_cmphex(rreg(qts, TTYB_CTRL, 2), ==, RR2_NOINT);
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 0) & (RR0_BRK | RR0_RXAV), ==, 0);

    /* A second break works the same */
    send_break(qts, "ttya");
    g_assert_true(irq(qts));
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 0) & RR0_BRK, ==, RR0_BRK);

    qtest_quit(qts);
}

/*
 * The guest services the start at once, before the break has lasted a
 * character time (Linux then reads RR0 until the bit is 0): the end comes
 * after that time, as an interrupt of its own.
 */
static void test_end_after_char_time(void)
{
    QTestState *qts = start();

    setup(qts, TTYA_CTRL, WR1_EXT_INT | WR1_RXINTALL, WR15_BRK_IE);
    send_break(qts, "ttya");
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 0) & RR0_BRK, ==, RR0_BRK);
    wreg(qts, TTYA_CTRL, 0, WR0_RES_EXT_INT);

    /* Still in the break: the bit follows the line, nothing is pending */
    g_assert_false(irq(qts));
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 0) & (RR0_BRK | RR0_RXAV), ==,
                    RR0_BRK);
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 3), ==, 0);

    qtest_clock_step(qts, CHAR_TIME_NS);
    g_assert_true(irq(qts));
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 0) & (RR0_BRK | RR0_RXAV), ==,
                    RR0_RXAV);
    g_assert_cmphex(qtest_readb(qts, TTYA_DATA), ==, 0);
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 3), ==, RR3_EXTINTA);
    wreg(qts, TTYA_CTRL, 0, WR0_RES_EXT_INT);
    g_assert_false(irq(qts));

    qtest_quit(qts);
}

/*
 * A guest that polls (the firmware) has no interrupt enabled: RR0 shows the
 * break while it lasts and the line stays down. It used to stay raised for
 * as long as WR15's break bit was set, and the break never ended.
 */
static void test_polled(void)
{
    QTestState *qts = start();

    setup(qts, TTYA_CTRL, 0, WR15_BRK_IE);
    send_break(qts, "ttya");
    g_assert_false(irq(qts));
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 0) & (RR0_BRK | RR0_RXAV), ==,
                    RR0_BRK);
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 3), ==, 0);

    qtest_clock_step(qts, CHAR_TIME_NS);
    g_assert_false(irq(qts));
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 0) & (RR0_BRK | RR0_RXAV), ==,
                    RR0_RXAV);
    g_assert_cmphex(qtest_readb(qts, TTYA_DATA), ==, 0);

    qtest_quit(qts);
}

/* Channel B, with no receive interrupt enabled */
static void test_channel_b(void)
{
    QTestState *qts = start();

    setup(qts, TTYB_CTRL, WR1_EXT_INT, WR15_BRK_IE);
    send_break(qts, "ttyb");
    g_assert_true(irq(qts));
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 3), ==, RR3_EXTINTB);
    g_assert_cmphex(rreg(qts, TTYB_CTRL, 2), ==, RR2_EXTINTB);
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 0) & RR0_BRK, ==, 0);

    wreg(qts, TTYB_CTRL, 0, WR0_RES_EXT_INT);
    qtest_clock_step(qts, CHAR_TIME_NS);
    /* The end, without receive interrupts: only the external/status one */
    g_assert_cmphex(rreg(qts, TTYB_CTRL, 0) & (RR0_BRK | RR0_RXAV), ==,
                    RR0_RXAV);
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 3), ==, RR3_EXTINTB);
    wreg(qts, TTYB_CTRL, 0, WR0_RES_EXT_INT);
    g_assert_false(irq(qts));
    g_assert_cmphex(rreg(qts, TTYB_CTRL, 2), ==, RR2_NOINT);

    qtest_quit(qts);
}

/* A channel reset ends what the break left pending */
static void test_channel_reset(void)
{
    QTestState *qts = start();

    setup(qts, TTYA_CTRL, WR1_EXT_INT | WR1_RXINTALL, WR15_BRK_IE);
    send_break(qts, "ttya");
    g_assert_true(irq(qts));
    wreg(qts, TTYA_CTRL, 9, WR9_RESET_A);
    g_assert_false(irq(qts));
    qtest_clock_step(qts, CHAR_TIME_NS);
    g_assert_false(irq(qts));
    g_assert_cmphex(rreg(qts, TTYA_CTRL, 0) & RR0_BRK, ==, 0);

    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/sun4m/escc-break/start-and-end", test_start_and_end);
    qtest_add_func("/sun4m/escc-break/end-after-char-time",
                   test_end_after_char_time);
    qtest_add_func("/sun4m/escc-break/polled", test_polled);
    qtest_add_func("/sun4m/escc-break/channel-b", test_channel_b);
    qtest_add_func("/sun4m/escc-break/channel-reset", test_channel_reset);

    return g_test_run();
}
