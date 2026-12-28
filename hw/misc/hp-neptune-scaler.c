/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the BSP image scaler,
 * /dev/scale. V = known from the firmware and exercised in a run,
 * S = known from the firmware only, I = inferred.
 *
 * Two instances:
 * instance 0 = BSP device 0x21, base 0xE0C00000, IRQ source 0x12;
 * instance 1 = device 0x22, base 0xE0C80000, source 0x13.
 *
 * The job, as the ioctl gives it:
 *   [2] horizontal scale, 16.16 (out / in, at most 0x7ff00)
 *   [3] vertical scale, 16.16
 *   [4] input pixels per line (<= 0x1400)   [5] output pixels (< 0x2000)
 *   [6] source address    [7] destination address (cache-line aligned)
 *   [8] source size in words   [9] destination size in words
 *   byte 0x28 -> +0x2c, byte 0x29 = bits per pixel (1, 2, 4, 8)
 * Lines in = [8] * 4 / ([4] * bpp / 8); the firmware requires both line
 * sizes to be multiples of 16 bytes and the destination to hold the
 * output lines; it computes the output size itself after completion,
 *
 * so the hardware only
 * has to write the lines and say it is done.
 *
 * Registers (per instance, big-endian words):
 *  +0x00  status, read-only (S: the ISR reads it): bit 3 = job done,
 *         bit 4 = job failed (the firmware asserts). Cleared by go and by
 *         the reset bit.
 *  +0x04  control (S): bit 0 = reset/hold (the driver pulses it; while 1
 *         a job does not run, status reads 0); bit 1 = CPU access to the
 *         line RAM (set around the context save/restore of +0x8000);
 *         bit 3 = run enable (I: set before go, cleared by the ISR; the
 *         interrupt is status bit 3 while bit 3 is set); bits 5:4 and 7:6
 *         = log2 of the bits per pixel (both written from the same job
 *         byte; the model reads 5:4); bits 2, 8..11 storage (cleared at
 *         init, not used by the job path).
 *  +0x08  bits 10:0: the vertical phase, 3.8 fixed point (I).
 *         The model updates it at the end of a job.
 *  +0x0c  source address          +0x10  source size, words (20:0)
 *  +0x14  input pixels (11:0)     +0x18  destination address
 *  +0x1c  destination size, words (20:0)
 *  +0x20  output pixels (12:0)
 *  +0x24  vertical scale, 3.8 (job [3] >> 8)
 *  +0x28  horizontal scale, 3.12 (job [2] >> 4)
 *  +0x2c  bits 7:0 from the job (storage; I: an edge or filter mode)
 *  +0x30  go: any write starts the job
 *  +0x34, +0x38  write-only storage (S: accessors exist, no caller seen)
 *  +0x8000..+0xcffc  line RAM: 0x1400 entries, 16 bits in each word.
 * The model keeps the last input
 *         line there (8-bit pixels; I).
 *
 * Scaling (I: nothing here was measured): nearest neighbour both ways.
 * Output pixel x samples input pixel x * 4096 / hscale (clamped); the
 * vertical phase accumulates vscale per input line and each whole 256
 * emits an output line made from that input line, so the line count
 * matches the firmware's formula. Pixels are packed MSB first at 1, 2
 * and 4 bits. The job takes virtual time (bytes moved / `rate`, at
 * least 10 us), then status bit 3 and the interrupt.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "hw/misc/hp-neptune-scaler.h"
#include "trace.h"

#define SC_REGS         (0x40 / 4)
#define SC_LRAM_OFF     0x8000
#define SC_LRAM_N       0x1400

#define R_STAT          (0x00 / 4)
#define R_CTRL          (0x04 / 4)
#define R_PHASE         (0x08 / 4)
#define R_SRC           (0x0c / 4)
#define R_SRCW          (0x10 / 4)
#define R_INW           (0x14 / 4)
#define R_DST           (0x18 / 4)
#define R_DSTW          (0x1c / 4)
#define R_OUTW          (0x20 / 4)
#define R_VSC           (0x24 / 4)
#define R_HSC           (0x28 / 4)
#define R_MODE          (0x2c / 4)
#define R_GO            (0x30 / 4)

#define ST_DONE         0x08u
#define ST_ERR          0x10u
#define CT_RESET        0x01u
#define CT_RAM          0x02u
#define CT_RUN          0x08u

#define SC_MAX_BYTES    (8u << 20)      /* 21-bit word counts */

typedef struct HPNScalerInst {
    uint32_t regs[SC_REGS];
    uint16_t lram[SC_LRAM_N];
    bool busy;
    int64_t done_at;
} HPNScalerInst;

struct HPNeptuneScalerState {
    SysBusDevice parent_obj;

    MemoryRegion mem[HPN_SCALER_NINST];
    qemu_irq irq[HPN_SCALER_NINST];
    QEMUTimer *timer;
    bool irq_level[HPN_SCALER_NINST];
    HPNScalerInst in[HPN_SCALER_NINST];

    uint32_t rate;                      /* bytes per virtual second */

    uint32_t st_jobs;
    uint32_t st_lines_in;
    uint32_t st_lines_out;
    uint32_t st_errors;
};

static void sc_update_irq(HPNeptuneScalerState *s)
{
    for (int i = 0; i < HPN_SCALER_NINST; i++) {
        HPNScalerInst *p = &s->in[i];
        bool lv = (p->regs[R_STAT] & ST_DONE) && (p->regs[R_CTRL] & CT_RUN) &&
                  !(p->regs[R_CTRL] & CT_RESET);

        if (lv != s->irq_level[i]) {
            s->irq_level[i] = lv;
            qemu_set_irq(s->irq[i], lv);
        }
    }
}

static void sc_schedule(HPNeptuneScalerState *s)
{
    int64_t t = INT64_MAX;

    for (int i = 0; i < HPN_SCALER_NINST; i++) {
        if (s->in[i].busy) {
            t = MIN(t, s->in[i].done_at);
        }
    }
    if (t == INT64_MAX) {
        timer_del(s->timer);
    } else {
        timer_mod(s->timer, t);
    }
}

static inline unsigned sc_getpx(const uint8_t *line, uint32_t x, unsigned bpp)
{
    if (bpp == 8) {
        return line[x];
    }
    uint32_t bit = x * bpp;
    unsigned sh = 8 - bpp - (bit & 7);

    return (line[bit >> 3] >> sh) & ((1u << bpp) - 1);
}

static inline void sc_putpx(uint8_t *line, uint32_t x, unsigned bpp,
                            unsigned v)
{
    if (bpp == 8) {
        line[x] = v;
        return;
    }
    uint32_t bit = x * bpp;
    unsigned sh = 8 - bpp - (bit & 7);
    uint8_t m = ((1u << bpp) - 1) << sh;

    line[bit >> 3] = (line[bit >> 3] & ~m) | ((v << sh) & m);
}

/*
 * Run the job of instance i now (the result is written at go; the status
 * and the interrupt follow after the job's virtual duration).
 */
static void sc_go(HPNeptuneScalerState *s, int i)
{
    HPNScalerInst *p = &s->in[i];
    unsigned bpp = 1u << ((p->regs[R_CTRL] >> 4) & 3);
    uint32_t inw = p->regs[R_INW] & 0xfff;
    uint32_t outw = p->regs[R_OUTW] & 0x1fff;
    uint32_t srcb = (p->regs[R_SRCW] & 0x1fffff) * 4;
    uint32_t dstb = (p->regs[R_DSTW] & 0x1fffff) * 4;
    uint32_t vs = p->regs[R_VSC] & 0x7ff;
    uint32_t hs = p->regs[R_HSC] & 0x7fff;
    uint32_t sl = inw * bpp / 8, dl = outw * bpp / 8;
    uint32_t nin, cap, nout = 0;
    int32_t acc;
    uint32_t phase = p->regs[R_PHASE] & 0x7ff;
    g_autofree uint8_t *src = NULL;
    g_autofree uint8_t *dst = NULL;
    g_autofree uint32_t *xmap = NULL;
    bool err = false;
    uint64_t moved;

    s->st_jobs++;
    p->regs[R_STAT] = 0;
    if (!sl || !dl || !vs || !hs || srcb > SC_MAX_BYTES ||
        dstb > SC_MAX_BYTES) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-scaler%d: bad job: in %u "
                      "out %u px, bpp %u, src %u dst %u bytes, scale "
                      "0x%x/0x%x\n", i, inw, outw, bpp, srcb, dstb, hs, vs);
        err = true;
        nin = 0;
        moved = 0;
        goto out;
    }
    nin = srcb / sl;
    cap = dstb / dl;
    /* a line ends inside a byte when inw * bpp is no multiple of 8: the last
     * pixels of the last line are then in the byte after it */
    src = g_malloc0((size_t)nin * sl + 1);
    dst = g_malloc0((size_t)cap * dl + 1);
    if (dma_memory_read(&address_space_memory, p->regs[R_SRC], src,
                        (size_t)nin * sl, MEMTXATTRS_UNSPECIFIED)) {
        err = true;
    }
    xmap = g_new(uint32_t, outw);
    for (uint32_t x = 0; x < outw; x++) {
        uint64_t sx = (uint64_t)x * 4096 / hs;

        xmap[x] = sx < inw ? sx : inw - 1;
    }
    /* phase: 0x100 = a new session (I: see the header) */
    acc = vs <= 256 ? (int32_t)phase - 256 : 256 - (int32_t)phase;
    for (uint32_t y = 0; y < nin && !err; y++) {
        const uint8_t *line = src + (size_t)y * sl;

        acc += vs;
        while (acc >= 256) {
            acc -= 256;
            if (nout < cap) {
                uint8_t *o = dst + (size_t)nout * dl;

                for (uint32_t x = 0; x < outw; x++) {
                    sc_putpx(o, x, bpp, sc_getpx(line, xmap[x], bpp));
                }
                nout++;
            } else {
                qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-scaler%d: "
                              "destination full after %u lines\n", i, nout);
                err = true;
                break;
            }
        }
    }
    if (nin && !err) {
        const uint8_t *last = src + (size_t)(nin - 1) * sl;

        for (uint32_t x = 0; x < SC_LRAM_N && x < inw; x++) {
            p->lram[x] = sc_getpx(last, x, bpp);
        }
    }
    if (nout && dma_memory_write(&address_space_memory, p->regs[R_DST], dst,
                                 (size_t)nout * dl, MEMTXATTRS_UNSPECIFIED)) {
        err = true;
    }
    if (acc < 0) {
        acc = 0;
    }
    p->regs[R_PHASE] = (p->regs[R_PHASE] & ~0x7ffu) |
                       ((vs <= 256 ? acc + 256 : 256 - acc) & 0x7ff);
    moved = (uint64_t)nin * sl + (uint64_t)nout * dl;
out:
    s->st_lines_in += nin;
    s->st_lines_out += nout;
    if (err) {
        s->st_errors++;
    }
    trace_hpn_scaler_job(i, inw, outw, bpp, nin, nout, err);
    trace_hpn_scaler_jobx(i, hs, vs, phase, p->regs[R_SRC], p->regs[R_DST]);
    p->busy = true;
    p->done_at = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                 MAX(10000, (int64_t)(moved * NANOSECONDS_PER_SECOND /
                                      s->rate));
    p->regs[R_STAT] = err ? ST_ERR : 0;    /* DONE comes with the timer */
    sc_schedule(s);
}

static void sc_timer(void *opaque)
{
    HPNeptuneScalerState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    for (int i = 0; i < HPN_SCALER_NINST; i++) {
        HPNScalerInst *p = &s->in[i];

        if (p->busy && p->done_at <= now) {
            p->busy = false;
            p->regs[R_STAT] |= ST_DONE;
            trace_hpn_scaler_done(i, p->regs[R_STAT]);
        }
    }
    sc_update_irq(s);
    sc_schedule(s);
}

static uint64_t sc_read(HPNeptuneScalerState *s, int i, hwaddr a)
{
    HPNScalerInst *p = &s->in[i];
    uint32_t v = 0;

    if (a >= SC_LRAM_OFF && a < SC_LRAM_OFF + SC_LRAM_N * 4) {
        v = p->lram[(a - SC_LRAM_OFF) >> 2];
    } else if (a < SC_REGS * 4) {
        switch (a >> 2) {
        case R_STAT:
            v = (p->regs[R_CTRL] & CT_RESET) ? 0 : p->regs[R_STAT];
            break;
        case R_GO:
            v = 0;
            break;
        default:
            v = p->regs[a >> 2];
            break;
        }
    }
    trace_hpn_scaler_read(i, a, v);
    return v;
}

static void sc_write(HPNeptuneScalerState *s, int i, hwaddr a, uint32_t v)
{
    HPNScalerInst *p = &s->in[i];

    trace_hpn_scaler_write(i, a, v);
    if (a >= SC_LRAM_OFF && a < SC_LRAM_OFF + SC_LRAM_N * 4) {
        p->lram[(a - SC_LRAM_OFF) >> 2] = v;
        return;
    }
    if (a >= SC_REGS * 4) {
        return;
    }
    switch (a >> 2) {
    case R_STAT:
        break;
    case R_CTRL:
        p->regs[R_CTRL] = v;
        if (v & CT_RESET) {
            /* abort a job in flight; the phase register survives (S) */
            p->busy = false;
            p->regs[R_STAT] = 0;
            sc_schedule(s);
        }
        break;
    case R_GO:
        if (p->regs[R_CTRL] & CT_RESET) {
            qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-scaler%d: go while "
                          "held in reset\n", i);
            break;
        }
        sc_go(s, i);
        break;
    default:
        p->regs[a >> 2] = v;
        break;
    }
    sc_update_irq(s);
}

#define SC_OPS(n)                                                           \
static uint64_t sc_read##n(void *o, hwaddr a, unsigned sz)                  \
{                                                                           \
    return sc_read(o, n, a);                                                \
}                                                                           \
static void sc_write##n(void *o, hwaddr a, uint64_t v, unsigned sz)         \
{                                                                           \
    sc_write(o, n, a, v);                                                   \
}                                                                           \
static const MemoryRegionOps sc_ops##n = {                                  \
    .read = sc_read##n,                                                     \
    .write = sc_write##n,                                                   \
    .endianness = DEVICE_BIG_ENDIAN,                                        \
    .valid = { .min_access_size = 4, .max_access_size = 4 },                \
};

SC_OPS(0)
SC_OPS(1)

static void sc_init(Object *obj)
{
    HPNeptuneScalerState *s = HP_NEPTUNE_SCALER(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);
    static const MemoryRegionOps *ops[HPN_SCALER_NINST] = {
        &sc_ops0, &sc_ops1
    };

    for (int i = 0; i < HPN_SCALER_NINST; i++) {
        g_autofree char *name = g_strdup_printf("hp-neptune-scaler%d", i);

        memory_region_init_io(&s->mem[i], obj, ops[i], s, name,
                              HPN_SCALER_SIZE);
        sysbus_init_mmio(sbd, &s->mem[i]);
        sysbus_init_irq(sbd, &s->irq[i]);
    }
    object_property_add_uint32_ptr(obj, "stat-jobs", &s->st_jobs,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-lines-in", &s->st_lines_in,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-lines-out", &s->st_lines_out,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-errors", &s->st_errors,
                                   OBJ_PROP_FLAG_READ);
}

static void sc_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneScalerState *s = HP_NEPTUNE_SCALER(dev);

    if (!s->rate) {
        error_setg(errp, "hp-neptune-scaler: rate must not be 0");
        return;
    }
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sc_timer, s);
}

static void sc_reset(DeviceState *dev)
{
    HPNeptuneScalerState *s = HP_NEPTUNE_SCALER(dev);

    timer_del(s->timer);
    memset(s->in, 0, sizeof(s->in));
    for (int i = 0; i < HPN_SCALER_NINST; i++) {
        s->in[i].regs[R_PHASE] = 0x100;
        s->irq_level[i] = false;
        qemu_set_irq(s->irq[i], 0);
    }
    s->st_jobs = s->st_lines_in = s->st_lines_out = s->st_errors = 0;
}

static const VMStateDescription vmstate_hpn_scaler_inst = {
    .name = "hp-neptune-scaler-inst",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, HPNScalerInst, SC_REGS),
        VMSTATE_UINT16_ARRAY(lram, HPNScalerInst, SC_LRAM_N),
        VMSTATE_BOOL(busy, HPNScalerInst),
        VMSTATE_INT64(done_at, HPNScalerInst),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn_scaler = {
    .name = TYPE_HP_NEPTUNE_SCALER,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT_ARRAY(in, HPNeptuneScalerState, HPN_SCALER_NINST, 1,
                             vmstate_hpn_scaler_inst, HPNScalerInst),
        VMSTATE_BOOL_ARRAY(irq_level, HPNeptuneScalerState, HPN_SCALER_NINST),
        VMSTATE_UINT32(st_jobs, HPNeptuneScalerState),
        VMSTATE_UINT32(st_lines_in, HPNeptuneScalerState),
        VMSTATE_UINT32(st_lines_out, HPNeptuneScalerState),
        VMSTATE_UINT32(st_errors, HPNeptuneScalerState),
        VMSTATE_TIMER_PTR(timer, HPNeptuneScalerState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property hpn_scaler_props[] = {
    DEFINE_PROP_UINT32("rate", HPNeptuneScalerState, rate, 200000000),
};

static void hpn_scaler_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = sc_realize;
    dc->vmsd = &vmstate_hpn_scaler;
    device_class_set_legacy_reset(dc, sc_reset);
    device_class_set_props(dc, hpn_scaler_props);
    dc->desc = "HP neptune BSP image scaler (/dev/scale)";
    dc->user_creatable = false;
}

static const TypeInfo hpn_scaler_info = {
    .name = TYPE_HP_NEPTUNE_SCALER,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneScalerState),
    .instance_init = sc_init,
    .class_init = hpn_scaler_class_init,
};

static void hpn_scaler_register_types(void)
{
    type_register_static(&hpn_scaler_info);
}

type_init(hpn_scaler_register_types)
