/*
 * HP "neptune" SoC (Color LaserJet MFP M477) vectored interrupt controller
 * at 0xE0200000 (device id 0x0b in the firmware's BSP table).
 *
 * Register map (offsets; 32-bit, big-endian as the BE8 firmware sees them).
 * Names are the firmware's own. V = seen
 * in firmware code, I = inferred; addresses are unless
 * "stage 2".
 *
 *   0x000/0x004 Enable0/1     RW  one bit per line (V)
 *   0x010/0x014 Pending0/1    R   latched status, independent of Enable
 * (V)
 *                             W   write 1 to clear (I: stage 2 writes
 *                                 0xffffffff to both at init)
 *   0x020/0x024 Ack0/1        W   write 1 to clear (V).
 *                                 Reads 0 (I: stage 2
 *                                 does "ldr; orr #4; str" on Ack0,
 *                                 which must not ack unrelated lines)
 *   0x030/0x034 Post0/1       W   write 1 to set pending (I).
 *                                 Reads 0
 *   0x040 IRQ vector          R   handler register of the highest-priority
 *                                 pending, enabled line routed to IRQ
 * (V).
 *                                 No side effect (I: every
 *                                 ISR acks explicitly). With nothing pending
 *                                 it returns the handler of the last line it
 *                                 answered (initially line 0), never a
 *                                 hard-wired 0
 *   0x044 InterruptActive     R   line number of the last 0x40 answer (I)
 *   0x048 FIQ vector          R   as 0x40 for lines routed to FIQ (V)
 *   0x04c ActiveFIQ           R   as 0x44 for FIQ
 *   0x050 InterruptThreshold  RW  a line goes to IRQ if prio >= threshold.
 *                                 Reset 0 (property). Evidence: stage 2
 *                                 enables lines 2 and 4 and never writes a
 *                                 priority, so a
 *                                 priority-0 line must fire after reset
 *   0x054 ThresholdFIQ        RW  a line goes to FIQ instead if
 *                                 prio >= this. Reset 0x100 = no FIQ
 *                                 (property). Evidence: stage 2 has no FIQ
 *                                 vector user (no 0xe0200048 literal), so
 *                                 its priority-0 lines must reach IRQ.
 *                                 Which lines the hardware sends to FIQ:
 *                                 see "FIQ" below
 *   0x058/0x05c Combine0/1    RW  storage only (never accessed)
 *   0x1000+4n   priority      RW  bits 7:0; higher value = more urgent (I).
 *                                 Ties: lower line
 *   0x2000+4n   handler       RW  32 bits, reset 0 (V)
 *
 * Accesses in 0x1100-0x1fff / 0x2100-0x2fff are ignored and logged: the
 * firmware's unregister routine uses a 16-byte stride
 * (0x1000 + 16n), a firmware bug; those within range alias line 4n.
 *
 * FIQ. On a real M477 the
 * memory controller's write monitor (line 25 on board 0xf, priority 0x65 =
 * 101) arrives as FIQ: the crash log's first address is the LR that only the
 * firmware's FIQ entry saves, and its
 * backtrace is the interrupted thread's, which the logger gets by reading
 * r11 in SVC mode (banked away only in FIQ mode). Both threshold registers
 * read 0 there, so the model's "prio >= ThresholdFIQ" is not the hardware's
 * rule. The firmware's board table has the priorities 100..103 and 120..127
 * for the print video blocks, the write monitor and the fatal bus-error
 * lines and nothing between 97 and 99: probably "priority >= 100 is FIQ"
 * (I). The model applies that only where it is measured: property
 * "fiq-lines" (bit n = line n is always FIQ), which the machine sets for the
 * write monitor's line. -global hp-neptune-intc.fiq-threshold=0x64 gives
 * the probable full rule; it changes how the print video interrupts preempt
 * and has not been run through the print suites.
 *
 * Inputs: 64 GPIO lines. A rising edge latches Pending; a line that is
 * still high when acked stays pending (level sources such as the UART).
 * Outputs: sysbus IRQ 0 = CPU IRQ, 1 = CPU FIQ (level).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "hw/intc/hp-neptune-intc.h"
#include "trace.h"

#define R_ENABLE0     0x000
#define R_ENABLE1     0x004
#define R_PENDING0    0x010
#define R_PENDING1    0x014
#define R_ACK0        0x020
#define R_ACK1        0x024
#define R_POST0       0x030
#define R_POST1       0x034
#define R_IRQ_VECTOR  0x040
#define R_IRQ_ACTIVE  0x044
#define R_FIQ_VECTOR  0x048
#define R_FIQ_ACTIVE  0x04c
#define R_THRESHOLD   0x050
#define R_THRESH_FIQ  0x054
#define R_COMBINE0    0x058
#define R_COMBINE1    0x05c
#define R_PRIO_BASE   0x1000
#define R_HND_BASE    0x2000

#define HPN_INTC_NONE (-1)

static bool hpn_intc_line_active(HPNeptuneIntcState *s, int n)
{
    return (s->pending[n / 32] & s->enable[n / 32]) & (1u << (n % 32));
}

/*
 * Best line routed to FIQ (fiq = true) or IRQ: highest priority, then
 * lowest line number. HPN_INTC_NONE if there is none.
 */
static int hpn_intc_best(HPNeptuneIntcState *s, bool fiq)
{
    int best = HPN_INTC_NONE;
    uint32_t best_prio = 0;

    for (int n = 0; n < HPN_INTC_LINES; n++) {
        uint32_t p;

        if (!hpn_intc_line_active(s, n)) {
            continue;
        }
        p = s->prio[n];
        if (p >= s->fiq_threshold || ((s->fiq_lines >> n) & 1)) {
            if (!fiq) {
                continue;
            }
        } else if (fiq || p < s->irq_threshold) {
            continue;
        }
        if (best == HPN_INTC_NONE || p > best_prio) {
            best = n;
            best_prio = p;
        }
    }
    return best;
}

static void hpn_intc_update(HPNeptuneIntcState *s)
{
    int irq = hpn_intc_best(s, false);
    int fiq = hpn_intc_best(s, true);

    trace_hpn_intc_update(s->pending[0], s->pending[1], s->enable[0],
                          s->enable[1], irq, fiq);
    qemu_set_irq(s->out_irq, irq != HPN_INTC_NONE);
    qemu_set_irq(s->out_fiq, fiq != HPN_INTC_NONE);
}

static void hpn_intc_set_irq(void *opaque, int n, int level)
{
    HPNeptuneIntcState *s = opaque;
    uint32_t bit = 1u << (n % 32);
    int b = n / 32;

    trace_hpn_intc_input(n, level);
    if (level) {
        if (!(s->level[b] & bit)) {
            s->pending[b] |= bit;       /* rising edge latches */
        }
        s->level[b] |= bit;
    } else {
        s->level[b] &= ~bit;
    }
    hpn_intc_update(s);
}

static void hpn_intc_clear(HPNeptuneIntcState *s, int b, uint32_t v)
{
    /* W1C; a line whose input is still high stays pending */
    s->pending[b] &= ~(v & ~s->level[b]);
}

static uint32_t hpn_intc_vector(HPNeptuneIntcState *s, bool fiq)
{
    int n = hpn_intc_best(s, fiq);
    uint32_t *active = fiq ? &s->active_fiq : &s->active_irq;

    if (n != HPN_INTC_NONE) {
        *active = n;
    }
    return s->handler[*active % HPN_INTC_LINES];
}

static uint64_t hpn_intc_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneIntcState *s = opaque;
    uint32_t v = 0;

    switch (off) {
    case R_ENABLE0:
    case R_ENABLE1:
        v = s->enable[(off - R_ENABLE0) / 4];
        break;
    case R_PENDING0:
    case R_PENDING1:
        v = s->pending[(off - R_PENDING0) / 4];
        break;
    case R_ACK0:
    case R_ACK1:
    case R_POST0:
    case R_POST1:
        v = 0;
        break;
    case R_IRQ_VECTOR:
        v = hpn_intc_vector(s, false);
        break;
    case R_IRQ_ACTIVE:
        v = s->active_irq;
        break;
    case R_FIQ_VECTOR:
        v = hpn_intc_vector(s, true);
        break;
    case R_FIQ_ACTIVE:
        v = s->active_fiq;
        break;
    case R_THRESHOLD:
        v = s->irq_threshold;
        break;
    case R_THRESH_FIQ:
        v = s->fiq_threshold;
        break;
    case R_COMBINE0:
    case R_COMBINE1:
        v = s->combine[(off - R_COMBINE0) / 4];
        break;
    default:
        if (off >= R_PRIO_BASE && off < R_PRIO_BASE + 4 * HPN_INTC_LINES) {
            v = s->prio[(off - R_PRIO_BASE) / 4];
        } else if (off >= R_HND_BASE &&
                   off < R_HND_BASE + 4 * HPN_INTC_LINES) {
            v = s->handler[(off - R_HND_BASE) / 4];
        } else {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "hp-neptune-intc: read of unknown offset 0x%"
                          HWADDR_PRIx "\n", off);
        }
        break;
    }
    trace_hpn_intc_read(off, v);
    return v;
}

static void hpn_intc_write(void *opaque, hwaddr off, uint64_t value,
                           unsigned size)
{
    HPNeptuneIntcState *s = opaque;
    uint32_t v = value;

    trace_hpn_intc_write(off, v);
    switch (off) {
    case R_ENABLE0:
    case R_ENABLE1:
        s->enable[(off - R_ENABLE0) / 4] = v;
        break;
    case R_PENDING0:
    case R_PENDING1:
        hpn_intc_clear(s, (off - R_PENDING0) / 4, v);
        break;
    case R_ACK0:
    case R_ACK1:
        hpn_intc_clear(s, (off - R_ACK0) / 4, v);
        break;
    case R_POST0:
    case R_POST1:
        s->pending[(off - R_POST0) / 4] |= v;
        break;
    case R_THRESHOLD:
        s->irq_threshold = v;
        break;
    case R_THRESH_FIQ:
        s->fiq_threshold = v;
        break;
    case R_COMBINE0:
    case R_COMBINE1:
        s->combine[(off - R_COMBINE0) / 4] = v;
        break;
    case R_IRQ_VECTOR:
    case R_IRQ_ACTIVE:
    case R_FIQ_VECTOR:
    case R_FIQ_ACTIVE:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "hp-neptune-intc: write 0x%08x to read-only offset 0x%"
                      HWADDR_PRIx "\n", v, off);
        return;
    default:
        if (off >= R_PRIO_BASE && off < R_PRIO_BASE + 4 * HPN_INTC_LINES) {
            s->prio[(off - R_PRIO_BASE) / 4] = v & 0xff;
        } else if (off >= R_HND_BASE &&
                   off < R_HND_BASE + 4 * HPN_INTC_LINES) {
            s->handler[(off - R_HND_BASE) / 4] = v;
            return;
        } else {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "hp-neptune-intc: write 0x%08x to unknown offset 0x%"
                          HWADDR_PRIx "%s\n", v, off,
                          (off >= R_PRIO_BASE && off < R_HND_BASE + 0x1000) ?
                          " (16-byte stride?)" : "");
            return;
        }
        break;
    }
    hpn_intc_update(s);
}

static const MemoryRegionOps hpn_intc_ops = {
    .read = hpn_intc_read,
    .write = hpn_intc_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_intc_reset(DeviceState *dev)
{
    HPNeptuneIntcState *s = HP_NEPTUNE_INTC(dev);

    memset(s->enable, 0, sizeof(s->enable));
    memset(s->pending, 0, sizeof(s->pending));
    memset(s->combine, 0, sizeof(s->combine));
    memset(s->prio, 0, sizeof(s->prio));
    memset(s->handler, 0, sizeof(s->handler));
    /* input levels are driven by the sources; keep them */
    s->irq_threshold = s->irq_threshold_reset;
    s->fiq_threshold = s->fiq_threshold_reset;
    s->active_irq = 0;
    s->active_fiq = 0;
    hpn_intc_update(s);
}

static void hpn_intc_init(Object *obj)
{
    HPNeptuneIntcState *s = HP_NEPTUNE_INTC(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_intc_ops, s,
                          TYPE_HP_NEPTUNE_INTC, HPN_INTC_MMIO_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->out_irq);
    sysbus_init_irq(sbd, &s->out_fiq);
    qdev_init_gpio_in(DEVICE(obj), hpn_intc_set_irq, HPN_INTC_LINES);
}

static const VMStateDescription vmstate_hpn_intc = {
    .name = TYPE_HP_NEPTUNE_INTC,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(enable, HPNeptuneIntcState, HPN_INTC_BANKS),
        VMSTATE_UINT32_ARRAY(pending, HPNeptuneIntcState, HPN_INTC_BANKS),
        VMSTATE_UINT32_ARRAY(level, HPNeptuneIntcState, HPN_INTC_BANKS),
        VMSTATE_UINT32_ARRAY(combine, HPNeptuneIntcState, HPN_INTC_BANKS),
        VMSTATE_UINT32(irq_threshold, HPNeptuneIntcState),
        VMSTATE_UINT32(fiq_threshold, HPNeptuneIntcState),
        VMSTATE_UINT32_ARRAY(prio, HPNeptuneIntcState, HPN_INTC_LINES),
        VMSTATE_UINT32_ARRAY(handler, HPNeptuneIntcState, HPN_INTC_LINES),
        VMSTATE_UINT32(active_irq, HPNeptuneIntcState),
        VMSTATE_UINT32(active_fiq, HPNeptuneIntcState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property hpn_intc_properties[] = {
    DEFINE_PROP_UINT32("irq-threshold", HPNeptuneIntcState,
                       irq_threshold_reset, 0),
    DEFINE_PROP_UINT32("fiq-threshold", HPNeptuneIntcState,
                       fiq_threshold_reset, 0x100),
    DEFINE_PROP_UINT64("fiq-lines", HPNeptuneIntcState, fiq_lines, 0),
};

static void hpn_intc_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->vmsd = &vmstate_hpn_intc;
    device_class_set_legacy_reset(dc, hpn_intc_reset);
    device_class_set_props(dc, hpn_intc_properties);
    dc->desc = "HP neptune vectored interrupt controller";
}

static const TypeInfo hpn_intc_info = {
    .name = TYPE_HP_NEPTUNE_INTC,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneIntcState),
    .instance_init = hpn_intc_init,
    .class_init = hpn_intc_class_init,
};

static void hpn_intc_register_types(void)
{
    type_register_static(&hpn_intc_info);
}

type_init(hpn_intc_register_types)
