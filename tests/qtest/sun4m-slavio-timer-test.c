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
 * The PROM also reads a running counter twice with a few instructions
 * between and wants the second value greater, which holds on the board,
 * where a read takes longer than the 500 ns tick. A QEMU read takes no
 * virtual time: a read with no tick since the last one returns one tick
 * more, at most 16 ticks ahead of the clock, never less than the read
 * before, and not on counters with a short limit. Only the SS-600MP has
 * that; on the other machines (SS-10 here) a read returns the counter as
 * it is. The qtest clock stands still between steps, so every repeated
 * read here is in the same tick.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define COUNTER_BASE    0xff1300000ULL  /* SS-10, SS-20, SS-600MP */
#define CPU0_MSW        (COUNTER_BASE + 0x0)    /* user mode: counter MSW */
#define CPU0_LSW        (COUNTER_BASE + 0x4)    /* user mode: counter LSW */
#define CPU0_RUN        (COUNTER_BASE + 0xc)    /* user mode: start/stop */
#define CPU0_COUNTER    (COUNTER_BASE + 0x4)    /* counter mode: counter */
#define CPU0_NORST      (COUNTER_BASE + 0x8)    /* limit, no counter reset */
#define SYS_LIMIT       (COUNTER_BASE + 0x10000)
#define SYS_COUNTER     (COUNTER_BASE + 0x10004)
#define TIMER_CONFIG    (COUNTER_BASE + 0x10010)

#define TICK_NS         500
#define TICK            0x200   /* one tick in the counter (bits 31-9) */
#define READ_AHEAD      16      /* ticks a read may run ahead of the clock */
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

/*
 * The switch to user timer mode starts the counter at 0, whatever the
 * processor counter had counted, and so does the wrap at the limit.
 */
static void test_user_switch(const void *data)
{
    const char *machine = data;
    QTestState *qts = qtest_initf("-machine %s", machine);

    qtest_clock_step(qts, 100 * TICK_NS);
    qtest_writel(qts, TIMER_CONFIG, 1);         /* CPU 0: user timer */
    g_assert_cmphex(user_count(qts), ==, 0);
    qtest_clock_step(qts, 4 * TICK_NS);
    g_assert_cmphex(user_count(qts), ==, 4 * TICK);

    /* one tick below the limit: two ticks later it has wrapped to 0 */
    user_set(qts, 0x7ffffffffffffc00ULL);
    qtest_clock_step(qts, 2 * TICK_NS);
    g_assert_cmphex(user_count(qts), ==, (uint64_t)LIMIT_BIT << 32 | TICK);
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

/* Repeated reads of the free-running system counter: one tick more each */
static void test_read_ahead_system(const void *data)
{
    const char *machine = data;
    QTestState *qts = qtest_initf("-machine %s", machine);
    uint32_t first, prev, v;
    int i;

    qtest_writel(qts, SYS_LIMIT, 0);            /* free-run, counter reset */
    qtest_clock_step(qts, 100 * TICK_NS);
    first = qtest_readl(qts, SYS_COUNTER);
    g_assert_cmphex(first, ==, 100 * TICK);     /* the first read: the clock */
    g_assert_cmphex(qtest_readl(qts, SYS_COUNTER), ==, first + TICK);

    /* up to READ_AHEAD ticks ahead, then it holds */
    prev = first + TICK;
    for (i = 0; i < 2 * READ_AHEAD; i++) {
        v = qtest_readl(qts, SYS_COUNTER);
        g_assert_cmphex(v, >=, prev);
        g_assert_cmphex(v, <=, first + READ_AHEAD * TICK);
        prev = v;
    }
    g_assert_cmphex(prev, ==, first + READ_AHEAD * TICK);

    /* the clock catches up: the counter as it is, never less */
    qtest_clock_step(qts, 4 * TICK_NS);
    g_assert_cmphex(qtest_readl(qts, SYS_COUNTER), ==,
                    first + (READ_AHEAD + 1) * TICK);
    qtest_clock_step(qts, 1000 * TICK_NS);
    g_assert_cmphex(qtest_readl(qts, SYS_COUNTER), ==, first + 1004 * TICK);

    /* a limit write resets the counter: no read ahead of the reset */
    qtest_writel(qts, SYS_LIMIT, 0);
    g_assert_cmphex(qtest_readl(qts, SYS_COUNTER), ==, 0);
    qtest_quit(qts);
}

/* As the PROM does it: read, write the limit without a reset, read */
static void test_read_ahead_processor(const void *data)
{
    const char *machine = data;
    QTestState *qts = qtest_initf("-machine %s", machine);
    uint32_t a, b;

    qtest_clock_step(qts, 10 * TICK_NS);
    a = qtest_readl(qts, CPU0_COUNTER);
    b = qtest_readl(qts, CPU0_COUNTER);
    g_assert_cmphex(b, ==, a + TICK);
    qtest_writel(qts, CPU0_NORST, 0x7ffffe00);
    g_assert_cmphex(qtest_readl(qts, CPU0_COUNTER), ==, b + TICK);
    qtest_quit(qts);
}

/*
 * The user timer read with ldd (MSW, then LSW) moves on once per pair;
 * stopped, it holds.
 */
static void test_read_ahead_user(const void *data)
{
    const char *machine = data;
    QTestState *qts = qtest_initf("-machine %s", machine);
    uint64_t a;

    qtest_writel(qts, TIMER_CONFIG, 1);         /* CPU 0: user timer */
    qtest_writel(qts, CPU0_RUN, 0);
    user_set(qts, 0x0000000100000000ULL);
    g_assert_cmphex(user_count(qts), ==, 0x0000000100000000ULL);
    g_assert_cmphex(user_count(qts), ==, 0x0000000100000000ULL);

    qtest_writel(qts, CPU0_RUN, 1);
    qtest_clock_step(qts, 4 * TICK_NS);
    a = user_count(qts);
    g_assert_cmphex(a, ==, 0x0000000100000000ULL + 4 * TICK);
    g_assert_cmphex(user_count(qts), ==, a + TICK);
    g_assert_cmphex(user_count(qts), ==, a + 2 * TICK);
    /* the LSW alone moves on too */
    g_assert_cmphex(qtest_readl(qts, CPU0_LSW), ==, (uint32_t)a + 3 * TICK);

    /* stopped: it holds what was read last */
    qtest_writel(qts, CPU0_RUN, 0);
    g_assert_cmphex(user_count(qts), ==, a + 3 * TICK);
    g_assert_cmphex(user_count(qts), ==, a + 3 * TICK);
    qtest_quit(qts);
}

/* Not on the SS-10: two reads in the same tick return the same value */
static void test_no_read_ahead(void)
{
    QTestState *qts = qtest_init("-machine SS-10");
    uint32_t v;
    uint64_t u;

    qtest_writel(qts, SYS_LIMIT, 0);
    qtest_clock_step(qts, 100 * TICK_NS);
    v = qtest_readl(qts, SYS_COUNTER);
    g_assert_cmphex(v, ==, 100 * TICK);
    g_assert_cmphex(qtest_readl(qts, SYS_COUNTER), ==, v);
    v = qtest_readl(qts, CPU0_COUNTER);
    g_assert_cmphex(qtest_readl(qts, CPU0_COUNTER), ==, v);

    qtest_writel(qts, TIMER_CONFIG, 1);         /* CPU 0: user timer */
    qtest_writel(qts, CPU0_RUN, 1);
    user_set(qts, 0x0000000100000000ULL);
    qtest_clock_step(qts, 4 * TICK_NS);
    u = user_count(qts);
    g_assert_cmphex(u, ==, 0x0000000100000000ULL + 4 * TICK);
    g_assert_cmphex(user_count(qts), ==, u);
    qtest_quit(qts);
}

/* A counter with a short limit: no read ahead, a wrap stays a wrap */
static void test_read_ahead_short_limit(const void *data)
{
    const char *machine = data;
    QTestState *qts = qtest_initf("-machine %s", machine);
    uint32_t a;

    qtest_writel(qts, SYS_LIMIT, 0x8000);       /* 64 ticks: too short */
    qtest_clock_step(qts, 4 * TICK_NS);
    a = qtest_readl(qts, SYS_COUNTER);
    g_assert_cmphex(a, ==, 4 * TICK);
    g_assert_cmphex(qtest_readl(qts, SYS_COUNTER), ==, a);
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
        g_autofree char *mode =
            g_strdup_printf("sun4m-slavio-timer/%s/user-switch", machines[i]);
        g_autofree char *sys =
            g_strdup_printf("sun4m-slavio-timer/%s/system-limit", machines[i]);

        qtest_add_data_func(config, machines[i], test_config_bits);
        qtest_add_data_func(user, machines[i], test_user_limit);
        qtest_add_data_func(mode, machines[i], test_user_switch);
        qtest_add_data_func(sys, machines[i], test_system_limit);
    }

    /* the read-ahead is the SS-600MP's */
    qtest_add_data_func("sun4m-slavio-timer/SS-600MP/read-ahead-system",
                        "SS-600MP", test_read_ahead_system);
    qtest_add_data_func("sun4m-slavio-timer/SS-600MP/read-ahead-processor",
                        "SS-600MP", test_read_ahead_processor);
    qtest_add_data_func("sun4m-slavio-timer/SS-600MP/read-ahead-user",
                        "SS-600MP", test_read_ahead_user);
    qtest_add_data_func("sun4m-slavio-timer/SS-600MP/read-ahead-short-limit",
                        "SS-600MP", test_read_ahead_short_limit);
    qtest_add_func("sun4m-slavio-timer/SS-10/no-read-ahead",
                   test_no_read_ahead);

    return g_test_run();
}
