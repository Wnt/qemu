/*
 * QTest: the sun4m counter-timers' user timer mode and configuration bits
 *
 * Sun's SPARCserver 600MP boot PROM tests the board's counter-timers: it
 * writes all ones to the timer configuration register and expects a
 * user timer bit for each of the four CPU slots, and in user timer mode
 * it writes 0x7fffffffffffffff to the counter and expects the limit bit
 * (bit 31 of the MSW) once the counter wraps. QEMU kept only the bits
 * of the CPUs it has, and its user timer never expired from the limit.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define COUNTER_BASE    0xff1300000ULL  /* SS-10, SS-20, SS-600MP */
#define CPU0_MSW        (COUNTER_BASE + 0x0)    /* user mode: counter MSW */
#define CPU0_LSW        (COUNTER_BASE + 0x4)    /* user mode: counter LSW */
#define CPU0_RUN        (COUNTER_BASE + 0xc)    /* user mode: start/stop */
#define SYS_LIMIT       (COUNTER_BASE + 0x10000)
#define SYS_COUNTER     (COUNTER_BASE + 0x10004)
#define TIMER_CONFIG    (COUNTER_BASE + 0x10010)

#define TICK_NS         500
#define LIMIT_BIT       0x80000000u

static void test_config_bits(const void *data)
{
    const char *machine = data;
    QTestState *qts = qtest_initf("-machine %s", machine);

    qtest_writel(qts, TIMER_CONFIG, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, TIMER_CONFIG), ==, 0xf);
    qtest_writel(qts, TIMER_CONFIG, 0xa);
    g_assert_cmphex(qtest_readl(qts, TIMER_CONFIG), ==, 0xa);
    /* CPU 0 is still a processor counter: no user timer behind slot 0 */
    qtest_writel(qts, TIMER_CONFIG, 0);
    g_assert_cmphex(qtest_readl(qts, TIMER_CONFIG), ==, 0);
    qtest_quit(qts);
}

/* the 64-bit user counter, MSW first as the guest reads it with ldd */
static uint64_t user_count(QTestState *qts)
{
    uint64_t msw = qtest_readl(qts, CPU0_MSW);

    return msw << 32 | qtest_readl(qts, CPU0_LSW);
}

static void user_set(QTestState *qts, uint64_t v)
{
    qtest_writel(qts, CPU0_MSW, v >> 32);
    qtest_writel(qts, CPU0_LSW, (uint32_t)v);
}

static void test_user_limit(const void *data)
{
    const char *machine = data;
    QTestState *qts = qtest_initf("-machine %s", machine);

    qtest_writel(qts, TIMER_CONFIG, 1);         /* CPU 0: user timer */
    qtest_writel(qts, CPU0_RUN, 0);

    /* stopped, the counter reads back as written (bits 62-9) */
    user_set(qts, 0x0000000012345678ULL);
    g_assert_cmphex(user_count(qts), ==, 0x0000000012345600ULL);
    user_set(qts, 0xffffffffffffffffULL);
    g_assert_cmphex(user_count(qts), ==, 0x7ffffffffffffe00ULL);
    qtest_clock_step(qts, 10 * TICK_NS);
    g_assert_cmphex(user_count(qts), ==, 0x7ffffffffffffe00ULL);

    /* started at the limit: the limit bit is set and the counter wraps */
    qtest_writel(qts, CPU0_RUN, 1);
    qtest_clock_step(qts, TICK_NS);
    g_assert_cmphex(qtest_readl(qts, CPU0_MSW), ==, LIMIT_BIT);
    g_assert_cmpuint(qtest_readl(qts, CPU0_LSW), <=, 0x400);

    /* writing the counter clears the limit bit; it counts in 500 ns ticks */
    user_set(qts, 0x0000000100000000ULL);
    g_assert_cmphex(qtest_readl(qts, CPU0_MSW), ==, 1);
    qtest_clock_step(qts, 4 * TICK_NS);
    g_assert_cmphex(user_count(qts), ==, 0x0000000100000800ULL);

    /* three ticks below the limit: no limit bit until it is reached */
    user_set(qts, 0x7ffffffffffff800ULL);
    qtest_clock_step(qts, 2 * TICK_NS);
    g_assert_cmphex(user_count(qts), ==, 0x7ffffffffffffc00ULL);
    qtest_clock_step(qts, TICK_NS);
    g_assert_cmphex(qtest_readl(qts, CPU0_MSW), ==, LIMIT_BIT);
    qtest_quit(qts);
}

/* The system counter in counter mode is unchanged: limit, reached bit */
static void test_system_limit(const void *data)
{
    const char *machine = data;
    QTestState *qts = qtest_initf("-machine %s", machine);
    uint32_t count;

    qtest_writel(qts, SYS_LIMIT, 0x1000);       /* 8 ticks */
    qtest_clock_step(qts, 4 * TICK_NS);
    count = qtest_readl(qts, SYS_COUNTER);
    g_assert_cmphex(count & LIMIT_BIT, ==, 0);
    g_assert_cmphex(count, ==, 0x800);
    qtest_clock_step(qts, 4 * TICK_NS);
    g_assert_cmphex(qtest_readl(qts, SYS_COUNTER) & LIMIT_BIT, ==, LIMIT_BIT);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    static const char *machines[] = { "SS-600MP", "SS-10" };
    int i;

    g_test_init(&argc, &argv, NULL);

    for (i = 0; i < ARRAY_SIZE(machines); i++) {
        g_autofree char *config =
            g_strdup_printf("sun4m-slavio-timer/%s/config-bits", machines[i]);
        g_autofree char *user =
            g_strdup_printf("sun4m-slavio-timer/%s/user-limit", machines[i]);
        g_autofree char *sys =
            g_strdup_printf("sun4m-slavio-timer/%s/system-limit", machines[i]);

        qtest_add_data_func(config, machines[i], test_config_bits);
        qtest_add_data_func(user, machines[i], test_user_limit);
        qtest_add_data_func(sys, machines[i], test_system_limit);
    }

    return g_test_run();
}
