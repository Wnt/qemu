/*
 * HP "neptune" SoC (Color LaserJet MFP M477) timer block at 0xE0220000.
 *
 * Six timers at a stride of 0x100,
 * and
 * a seventh at 0xE0220600 that only main's touch-panel driver uses, as a
 * free-running microsecond counter for gesture timing.
 * Without it the counter read 0, so every touch move looked
 * instantaneous and was dropped (no drag or swipe).
 * Use: timer 0 = delay calibration and ThreadX tick,
 * timer 1 = an ISR, timer 2 = /dev/wdt/0 watchdog, timer 3 = short
 * busy waits; stage 2 uses timer 3 for its boot delay and timer 2 as a
 * 1 ms tick.
 *
 * Per-timer registers (32-bit, big-endian as the BE8 firmware sees them;
 * offsets from config tags 0x10084-0x10087, V):
 *
 *   +0x00 load      RW  terminal count
 *   +0x10 control   RW  bit 0 enable: a 0->1 edge restarts the count at 0
 * (V);
 *                       bit 1 periodic: at the terminal count the counter
 *                           restarts at 0 (V);
 *                           without it the counter stops at the load value
 * (I);
 *                       bit 2 reset on expiry: a reset request.
 *                           Here
 *                           it is counted, logged through the board hook
 *                           and does not reset unless "reset-on-request";
 *                       bits 6:4 timebase, the length of one count:
 *                           0 = 1 us (V)
 *                           1 = 10 us (V)
 *                           2 = 100 us (I: decade extrapolation)
 *                           3, 4, 5 = 1, 10, 100 ms (V)
 *                           6 = 1 s    (I: decade extrapolation)
 *                           7 = one cycle of a reference clock, property
 *                               "tb7-hz", default 24 MHz (I: used only by
 *                               stage 2's 0x5dc0-count wait after a
 *                               power-manager write; 24000 counts =
 *                               1 ms at 24 MHz)
 *   +0x20 counter   R   counts up from 0 in timebase units (V)
 *   +0x30 kick      RW  any write restarts the count at 0 (V: watchdog
 *                       writes "^= 0xff"; I: any write restarts); reads
 *                       back the last value written
 *
 * At the terminal count (count reaches load, load != 0) the timer's IRQ
 * line pulses, whatever bit 1 says (V).
 *
 * Time base: QEMU_CLOCK_VIRTUAL only (with -icount, instruction-driven);
 * no host time.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "system/runstate.h"
#include "hw/timer/hp-neptune-timer.h"
#include "trace.h"
#include "qemu/main-loop.h"
#include "exec/icount.h"

#define T_LOAD     0x00
#define T_CTRL     0x10
#define T_COUNT    0x20
#define T_KICK     0x30

#define CTRL_EN       (1u << 0)
#define CTRL_PERIODIC (1u << 1)
#define CTRL_RESET    (1u << 2)
#define CTRL_TB(c)    (((c) >> 4) & 7)

static int64_t hpn_now(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

/* one count = num / den ns */
static void hpn_tb_unit(HPNTimer *t, uint32_t ctrl, uint64_t *num,
                        uint64_t *den)
{
    static const uint64_t decade_ns[7] = {
        1000ull, 10000ull, 100000ull, 1000000ull, 10000000ull,
        100000000ull, 1000000000ull,
    };
    unsigned tb = CTRL_TB(ctrl);

    if (tb < 7) {
        *num = decade_ns[tb];
        *den = 1;
    } else {
        *num = 1000000000ull;
        *den = t->s->tb7_hz ? t->s->tb7_hz : 1;
    }
}

/* whole counts in @ns */
static uint64_t hpn_ns_to_counts(HPNTimer *t, uint32_t ctrl, int64_t ns)
{
    uint64_t num, den;

    if (ns <= 0) {
        return 0;
    }
    hpn_tb_unit(t, ctrl, &num, &den);
    if (den == 1) {
        /* the decade timebases: same result as muldiv64(), much cheaper */
        return (uint64_t)ns / num;
    }
    return muldiv64(ns, den, num);
}

/* first time (ns from count 0) at which the count is >= @counts */
static int64_t hpn_counts_to_ns(HPNTimer *t, uint32_t ctrl, uint64_t counts)
{
    uint64_t num, den;

    hpn_tb_unit(t, ctrl, &num, &den);
    return (counts * num + den - 1) / den;   /* counts <= 2^32, num <= 1e9 */
}

static uint32_t hpn_count(HPNTimer *t, int64_t now)
{
    uint64_t c;

    if (!(t->ctrl & CTRL_EN)) {
        return t->frozen;
    }
    /* qatomic: see hpn_timer_realize() (lockless reads) */
    if (qatomic_read(&t->expired)) {
        return t->load;
    }
    c = hpn_ns_to_counts(t, t->ctrl, now - qatomic_read(&t->base_ns));
    if (t->load) {
        if (t->ctrl & CTRL_PERIODIC) {
            c %= t->load;
        } else if (c >= t->load) {
            c = t->load;
        }
    }
    return (uint32_t)c;
}

static void hpn_schedule(HPNTimer *t)
{
    if (!(t->ctrl & CTRL_EN) || !t->load || t->expired) {
        timer_del(t->qt);
        return;
    }
    timer_mod(t->qt, t->base_ns + hpn_counts_to_ns(t, t->ctrl, t->load));
}

static void hpn_restart(HPNTimer *t, int64_t now)
{
    t->base_ns = now;
    t->expired = 0;
    t->frozen = 0;
    hpn_schedule(t);
}

static void hpn_reset_request(HPNTimer *t)
{
    HPNeptuneTimerState *s = t->s;

    s->reset_requests++;
    trace_hpn_timer_reset_request(t->idx, t->load, t->ctrl);
    if (s->reset_hook) {
        s->reset_hook(s->reset_hook_opaque, t->idx, t->load, t->ctrl,
                      t->load);
    } else {
        warn_report("hp-neptune-timer: timer %d reset request "
                    "(load 0x%x ctrl 0x%x)", t->idx, t->load, t->ctrl);
    }
    if (s->reset_on_request) {
        qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
    }
}

static void hpn_expire(void *opaque)
{
    HPNTimer *t = opaque;

    if (!(t->ctrl & CTRL_EN) || !t->load || t->expired) {
        return;
    }
    trace_hpn_timer_expire(t->idx, t->load, t->ctrl);
    if (t->ctrl & CTRL_PERIODIC) {
        qatomic_set(&t->base_ns,
                    t->base_ns + hpn_counts_to_ns(t, t->ctrl, t->load));
    } else {
        qatomic_set(&t->expired, 1);
    }
    hpn_schedule(t);
    qemu_irq_pulse(t->irq);
    if (t->ctrl & CTRL_RESET) {
        hpn_reset_request(t);
    }
}

static uint64_t hpn_timer_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneTimerState *s = opaque;
    unsigned idx = off / HPN_TIMER_STRIDE;
    hwaddr reg = off % HPN_TIMER_STRIDE;
    HPNTimer *t;
    uint32_t v = 0;

    if (idx >= HPN_TIMER_NUM) {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-timer: read of offset 0x%"
                      HWADDR_PRIx " (no timer %u)\n", off, idx);
        return 0;
    }
    t = &s->t[idx];
    switch (reg) {
    case T_LOAD:
        v = t->load;
        break;
    case T_CTRL:
        v = t->ctrl;
        break;
    case T_COUNT:
        v = hpn_count(t, hpn_now());
        break;
    case T_KICK:
        v = t->kick;
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "hp-neptune-timer: read of timer %u "
                      "offset 0x%" HWADDR_PRIx "\n", idx, reg);
        break;
    }
    trace_hpn_timer_read(idx, reg, v);
    return v;
}

bool hp_neptune_timer_peek_count(HPNeptuneTimerState *s, hwaddr off,
                                 int64_t ns, uint32_t *val, int64_t *next_ns)
{
    unsigned idx = off / HPN_TIMER_STRIDE;
    HPNTimer *t;
    uint64_t c;
    int64_t base;

    if (idx >= HPN_TIMER_NUM || off % HPN_TIMER_STRIDE != T_COUNT) {
        return false;
    }
    t = &s->t[idx];
    *val = hpn_count(t, ns);
    if (!(t->ctrl & CTRL_EN) || qatomic_read(&t->expired)) {
        *next_ns = INT64_MAX;               /* frozen, or one-shot at load */
        return true;
    }
    base = qatomic_read(&t->base_ns);
    c = hpn_ns_to_counts(t, t->ctrl, ns - base);
    if (t->load && !(t->ctrl & CTRL_PERIODIC) && c >= t->load) {
        *next_ns = INT64_MAX;               /* one-shot clamped at load */
        return true;
    }
    /*
     * The raw count c steps at base + counts_to_ns(c + 1) (the first ns
     * at which hpn_ns_to_counts() gives c + 1, also for timebase 7); the
     * value read (c, c % load, or (uint32_t)c) changes there too.
     */
    *next_ns = base + hpn_counts_to_ns(t, t->ctrl, c + 1);
    return true;
}

static void hpn_timer_write(void *opaque, hwaddr off, uint64_t value,
                            unsigned size)
{
    HPNeptuneTimerState *s = opaque;
    unsigned idx = off / HPN_TIMER_STRIDE;
    hwaddr reg = off % HPN_TIMER_STRIDE;
    uint32_t v = value;
    int64_t now;
    HPNTimer *t;

    /* reads may be lockless (hpn_timer_realize()); writes arm timers, IRQs */
    BQL_LOCK_GUARD();
    now = hpn_now();

    if (idx >= HPN_TIMER_NUM) {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-timer: write 0x%08x to offset "
                      "0x%" HWADDR_PRIx " (no timer %u)\n", v, off, idx);
        return;
    }
    t = &s->t[idx];
    trace_hpn_timer_write(idx, reg, v);
    switch (reg) {
    case T_LOAD:
        if (t->expired && v > t->load) {
            /* a one-shot that stopped at the old load counts on */
            t->expired = 0;
        }
        t->load = v;
        hpn_schedule(t);
        break;
    case T_CTRL: {
        uint32_t old = t->ctrl;

        if ((old & CTRL_EN) && !(v & CTRL_EN)) {
            t->frozen = hpn_count(t, now);
            t->ctrl = v;
            timer_del(t->qt);
        } else if (!(old & CTRL_EN) && (v & CTRL_EN)) {
            t->ctrl = v;
            hpn_restart(t, now);
        } else if (v & CTRL_EN) {
            /*
             * Still running: keep the count; on a timebase change re-base
             * it in the new units (I: never seen in firmware).
             */
            if (CTRL_TB(old) != CTRL_TB(v) && !t->expired) {
                uint32_t c = hpn_count(t, now);

                t->base_ns = now - hpn_counts_to_ns(t, v, c);
            }
            t->ctrl = v;
            hpn_schedule(t);
        } else {
            t->ctrl = v;
        }
        break;
    }
    case T_COUNT:
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-timer: write 0x%08x to "
                      "timer %u counter ignored\n", v, idx);
        break;
    case T_KICK:
        t->kick = v;
        if (t->ctrl & CTRL_EN) {
            hpn_restart(t, now);
        } else {
            t->frozen = 0;
            t->expired = 0;
        }
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "hp-neptune-timer: write 0x%08x to timer "
                      "%u offset 0x%" HWADDR_PRIx "\n", v, idx, reg);
        break;
    }
}

static const MemoryRegionOps hpn_timer_ops = {
    .read = hpn_timer_read,
    .write = hpn_timer_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

void hp_neptune_timer_set_reset_hook(HPNeptuneTimerState *s,
                                     HPNeptuneTimerResetHook *hook,
                                     void *opaque)
{
    s->reset_hook = hook;
    s->reset_hook_opaque = opaque;
}

static void hpn_timer_reset(DeviceState *dev)
{
    HPNeptuneTimerState *s = HP_NEPTUNE_TIMER(dev);

    for (int i = 0; i < HPN_TIMER_NUM; i++) {
        HPNTimer *t = &s->t[i];

        timer_del(t->qt);
        t->load = 0;
        t->ctrl = 0;
        t->kick = 0;
        t->base_ns = 0;
        t->frozen = 0;
        t->expired = 0;
    }
    /* reset_requests survives a reset on purpose: it is a run statistic */
}

static void hpn_timer_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneTimerState *s = HP_NEPTUNE_TIMER(dev);

    /*
     * Reads without the BQL (with -icount only).  Stage 2's busy-waits
     * read a counter in a tight loop; taking and dropping the BQL for
     * each read cost a third of their run time.
     *
     * A read only looks at timer state.  That state changes in writes
     * (same thread, under the BQL, see hpn_timer_write()), in reset and
     * migration (VM stopped), and in hpn_expire().  With -icount a virtual
     * timer expires at a vCPU slice boundary: the slice ends at the next
     * deadline, and a timer armed earlier during the slice kicks the vCPU
     * out of it.  hpn_expire() can only overlap a read executed by the
     * very last instruction of a slice, which already sees the clock at
     * the deadline; at that instant the count is the same before and
     * after hpn_expire() (a one-shot reads load either way, a periodic
     * timer 0), so the value read is deterministic.  The two fields
     * hpn_expire() changes are accessed with qatomic.  Without -icount
     * the BQL is kept.
     */
    if (icount_enabled()) {
        memory_region_enable_lockless_io(&s->iomem);
    }
}

static void hpn_timer_init(Object *obj)
{
    HPNeptuneTimerState *s = HP_NEPTUNE_TIMER(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_timer_ops, s,
                          TYPE_HP_NEPTUNE_TIMER, HPN_TIMER_MMIO_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
    for (int i = 0; i < HPN_TIMER_NUM; i++) {
        s->t[i].s = s;
        s->t[i].idx = i;
        s->t[i].qt = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_expire, &s->t[i]);
        sysbus_init_irq(sbd, &s->t[i].irq);
    }
    object_property_add_uint32_ptr(obj, "reset-requests", &s->reset_requests,
                                   OBJ_PROP_FLAG_READ);
}

static void hpn_timer_finalize(Object *obj)
{
    HPNeptuneTimerState *s = HP_NEPTUNE_TIMER(obj);

    for (int i = 0; i < HPN_TIMER_NUM; i++) {
        timer_free(s->t[i].qt);
    }
}

static const VMStateDescription vmstate_hpn_timer_one = {
    .name = TYPE_HP_NEPTUNE_TIMER "/timer",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(load, HPNTimer),
        VMSTATE_UINT32(ctrl, HPNTimer),
        VMSTATE_UINT32(kick, HPNTimer),
        VMSTATE_INT64(base_ns, HPNTimer),
        VMSTATE_UINT32(frozen, HPNTimer),
        VMSTATE_UINT32(expired, HPNTimer),
        VMSTATE_TIMER_PTR(qt, HPNTimer),
        VMSTATE_END_OF_LIST()
    }
};

static bool hpn_timer6_needed(void *opaque)
{
    HPNeptuneTimerState *s = opaque;
    HPNTimer *t = &s->t[HPN_TIMER_NUM_V1];

    return t->load || t->ctrl || t->kick || t->base_ns || t->frozen ||
           t->expired;
}

static const VMStateDescription vmstate_hpn_timer6 = {
    .name = TYPE_HP_NEPTUNE_TIMER "/timer6",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = hpn_timer6_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT_SUB_ARRAY(t, HPNeptuneTimerState, HPN_TIMER_NUM_V1, 1,
                                 1, vmstate_hpn_timer_one, HPNTimer),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn_timer = {
    .name = TYPE_HP_NEPTUNE_TIMER,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT_SUB_ARRAY(t, HPNeptuneTimerState, 0, HPN_TIMER_NUM_V1,
                                 1, vmstate_hpn_timer_one, HPNTimer),
        VMSTATE_UINT32(reset_requests, HPNeptuneTimerState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_hpn_timer6,
        NULL
    },
};

static const Property hpn_timer_properties[] = {
    DEFINE_PROP_UINT32("tb7-hz", HPNeptuneTimerState, tb7_hz, 24000000),
    DEFINE_PROP_BOOL("reset-on-request", HPNeptuneTimerState,
                     reset_on_request, false),
};

static void hpn_timer_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->vmsd = &vmstate_hpn_timer;
    dc->realize = hpn_timer_realize;
    device_class_set_legacy_reset(dc, hpn_timer_reset);
    device_class_set_props(dc, hpn_timer_properties);
    dc->desc = "HP neptune timer block";
}

static const TypeInfo hpn_timer_info = {
    .name = TYPE_HP_NEPTUNE_TIMER,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneTimerState),
    .instance_init = hpn_timer_init,
    .instance_finalize = hpn_timer_finalize,
    .class_init = hpn_timer_class_init,
};

static void hpn_timer_register_types(void)
{
    type_register_static(&hpn_timer_info);
}

type_init(hpn_timer_register_types)
