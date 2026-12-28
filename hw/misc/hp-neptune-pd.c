/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the copy image processor
 * behind the BSP's /dev/pd. V = known from the firmware and exercised in a run,
 * S = known from the firmware only, I = inferred.
 *
 * A copy hands it the scaler's output strip by strip: three channels,
 *
 * each a source and a destination DMA buffer
 * of the same size (S: both lengths are the job's word 9). BSP device
 * 0x98, base 0xE1C10000, IRQ source 0xb8.
 * Register map:
 *
 *  0xE1C01000  global control,
 *  0xE1C01004/8/C  parameters,
 *              0xE1C02000.. 256-entry tone LUT, 24 bits per entry;
 *
 *  0xE1C20000  shared block: +0x08 status,
 *              +0x0c clear, +0x10, +0x14, +0x24,
 *              +0x38, +0xe0 configuration;
 *  0xE1C30000 (ch0), 0xE1C40000 (ch1), 0xE1C50000 (ch2): per-channel
 *              filter configuration +0x408 status (reads 0), +0x40c clear,
 *              +0x410..+0x43c, tables +0x8000 and +0xc000 (512 words each);
 *  DMA channels 0xE1C10000 (ch0), 0xE1C40000 (ch1), 0xE1C50000 (ch2):
 *   +0x00 source address  +0x04 destination address
 *   +0x08 source bytes    +0x0c destination bytes   +0x10, +0x14 (0)
 *   +0x18 control: bit 0 = start (both buffers valid;
 *         first strip), bit 1 = source valid (a later strip), bit 2 =
 *         destination valid, bit 3 = more strips follow (cleared with the
 *         last source, V), bit 4 = abort, bit 5 = reset (both
 *         pulsed), bits 6..9 configuration. The model acts on the 0 -> 1
 *         edges of bits 0, 1, 2, 4, 5.
 *   +0x20 interrupt enable, bits as +0x24 (V: bits 1 and 2 are enabled)
 *   +0x24 status, write 1 to clear (S: the ISR): bit 1 = source buffer
 *         used up (the driver waits for it before the next strip), bit 2 =
 *         destination buffer full, bit 0 = job complete (the ISR treats it
 *         as destination done as well and marks the job finished), bit 5
 *         = posted like bit 0 without finishing (not raised).
 *   +0x38 bytes still to be written (S: after the last source the driver
 *         waits for bit 2 or bit 0; on bit 2, the previous destination
 *         full, it programs a destination of +0x38 bytes, V). The model has
 *         no latency: the bytes of the source not yet moved.
 *   +0x4c line bytes
 *  Everything else is storage.
 *
 * The driver clears status bits with a read-modify-write,
 * which on a write-1-to-clear register also clears
 * every other pending bit; the model therefore shows one event at a time
 * and raises the next only after the status has been cleared (I).
 * Events per strip: bit 1 (source used up), then bit 2 (destination full)
 * or, for the last source, bit 0 | bit 1 (bit 0 is not enabled, so it
 * rides on bit 1).
 *
 * Processing (I: nothing here was measured): the bytes go through the
 * tone LUT; the filter tables and the other parameters are not applied.
 * A strip takes (bytes / rate) of virtual time, at least 10 us.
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
#include "hw/misc/hp-neptune-pd.h"
#include "trace.h"

#define PD_NCH          3
#define PD_BLK          6               /* 64 KB blocks */
#define PD_WIN          0x800           /* bytes kept per window */
#define PD_NWIN         3               /* +0x0000, +0x8000, +0xc000 */
#define PD_BLKWORDS     (PD_WIN * PD_NWIN / 4)
#define PD_LUT_OFF      0x2000          /* in block 0, 256 words */

#define D_SRC           (0x00 / 4)
#define D_DST           (0x04 / 4)
#define D_SLEN          (0x08 / 4)
#define D_DLEN          (0x0c / 4)
#define D_CTRL          (0x18 / 4)
#define D_IEN           (0x20 / 4)
#define D_STAT          (0x24 / 4)
#define D_PEND          (0x38 / 4)
#define D_NREGS         (0x50 / 4)

#define C_START         0x01u
#define C_SRC           0x02u
#define C_DST           0x04u
#define C_MORE          0x08u
#define C_ABORT         0x10u
#define C_RESET         0x20u

#define S_DONE          0x01u
#define S_SRC           0x02u
#define S_DST           0x04u

typedef struct HPNPdChan {
    uint32_t d[D_NREGS];
    bool src_ok, dst_ok, last;
    uint32_t src_off, dst_off;          /* bytes used in the buffers */
    uint32_t queue;                     /* events not yet shown */
    bool busy;
    int64_t due;                        /* virtual ns: strip done / next event */
} HPNPdChan;

struct HPNeptunePdState {
    SysBusDevice parent_obj;

    MemoryRegion mem;
    qemu_irq irq;
    QEMUTimer *timer;
    bool irq_level;
    uint32_t store[PD_BLK][PD_BLKWORDS];
    uint8_t lut[256 * 4];
    HPNPdChan ch[PD_NCH];
    uint32_t lut_raw[256];

    uint32_t rate;

    uint32_t st_strips;
    uint32_t st_bytes;
    uint32_t st_jobs;
};

/* DMA channel block of an offset, or -1 */
static int pd_dma_chan(hwaddr a, unsigned *w)
{
    static const hwaddr base[PD_NCH] = { 0x10000, 0x40000, 0x50000 };

    for (int c = 0; c < PD_NCH; c++) {
        if (a >= base[c] && a < base[c] + D_NREGS * 4) {
            *w = (a - base[c]) >> 2;
            return c;
        }
    }
    return -1;
}

static uint32_t *pd_store(HPNeptunePdState *s, hwaddr a)
{
    unsigned blk = a >> 16, off = a & 0xffff, win;

    if (blk >= PD_BLK) {
        return NULL;
    }
    win = off >= 0xc000 ? 2 : off >= 0x8000 ? 1 : 0;
    off -= win == 2 ? 0xc000 : win == 1 ? 0x8000 : 0;
    if (off >= PD_WIN) {
        /* block 0 keeps its LUT in lut_raw; others are not kept */
        return NULL;
    }
    return &s->store[blk][(win * PD_WIN + off) >> 2];
}

static void pd_update_irq(HPNeptunePdState *s)
{
    bool lv = false;

    for (int c = 0; c < PD_NCH; c++) {
        lv |= (s->ch[c].d[D_STAT] & s->ch[c].d[D_IEN]) != 0;
    }
    if (lv != s->irq_level) {
        s->irq_level = lv;
        qemu_set_irq(s->irq, lv);
    }
}

static void pd_schedule(HPNeptunePdState *s)
{
    int64_t t = INT64_MAX;

    for (int c = 0; c < PD_NCH; c++) {
        HPNPdChan *p = &s->ch[c];

        if (p->busy || (p->queue && !p->d[D_STAT])) {
            t = MIN(t, p->due);
        }
    }
    if (t == INT64_MAX) {
        timer_del(s->timer);
    } else {
        timer_mod(s->timer, t);
    }
}

static int64_t pd_now(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

/* move bytes while both buffers are valid; queue the events */
static void pd_run(HPNeptunePdState *s, int c)
{
    HPNPdChan *p = &s->ch[c];
    uint32_t slen = p->d[D_SLEN], dlen = p->d[D_DLEN];
    uint32_t n;
    g_autofree uint8_t *buf = NULL;

    if (p->busy || !p->src_ok || !p->dst_ok) {
        return;
    }
    n = MIN(slen - MIN(p->src_off, slen), dlen - MIN(p->dst_off, dlen));
    if (n > (64u << 20)) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-pd: ch%d strip of %u "
                      "bytes refused\n", c, n);
        n = 0;
    }
    if (n) {
        buf = g_malloc(n);
        dma_memory_read(&address_space_memory, p->d[D_SRC] + p->src_off, buf,
                        n, MEMTXATTRS_UNSPECIFIED);
        for (uint32_t i = 0; i < n; i++) {
            buf[i] = s->lut[buf[i] * 4 + c];
        }
        dma_memory_write(&address_space_memory, p->d[D_DST] + p->dst_off, buf,
                         n, MEMTXATTRS_UNSPECIFIED);
        p->src_off += n;
        p->dst_off += n;
        s->st_bytes += n;
    }
    trace_hpn_pd_strip(c, p->d[D_SRC], p->d[D_DST], n, p->last);
    p->busy = true;
    p->due = pd_now() + MAX(10000, (int64_t)((uint64_t)n *
                                    NANOSECONDS_PER_SECOND / s->rate));
}

/* the strip's virtual time is over: decide what it signals */
static void pd_strip_done(HPNeptunePdState *s, int c)
{
    HPNPdChan *p = &s->ch[c];

    p->busy = false;
    s->st_strips++;
    if (p->src_off >= p->d[D_SLEN]) {
        p->src_ok = false;
        if (p->last) {
            p->queue |= S_DONE | S_SRC;
            p->dst_ok = false;
            s->st_jobs++;
            return;
        }
        p->queue |= S_SRC;
    }
    if (p->dst_off >= p->d[D_DLEN]) {
        p->dst_ok = false;
        p->queue |= S_DST << 8;         /* shown after the source event */
    }
    pd_run(s, c);
}

/* show the next queued event if the status is clear */
static void pd_post(HPNeptunePdState *s, int c)
{
    HPNPdChan *p = &s->ch[c];
    uint32_t ev;

    if (p->d[D_STAT] || !p->queue || p->due > pd_now()) {
        return;
    }
    ev = p->queue & 0xff ? p->queue & 0xff : p->queue >> 8;
    p->queue &= p->queue & 0xff ? ~0xffu : 0xffu;
    p->d[D_STAT] = ev;
    trace_hpn_pd_event(c, ev);
}

static void pd_timer(void *opaque)
{
    HPNeptunePdState *s = opaque;
    int64_t now = pd_now();

    for (int c = 0; c < PD_NCH; c++) {
        HPNPdChan *p = &s->ch[c];

        if (p->busy && p->due <= now) {
            pd_strip_done(s, c);
        }
        if (!p->busy) {
            pd_post(s, c);
        }
    }
    pd_update_irq(s);
    pd_schedule(s);
}

static void pd_ctrl(HPNeptunePdState *s, int c, uint32_t v)
{
    HPNPdChan *p = &s->ch[c];
    /* bits 0..2 are kicks and read back 0 (I: the driver sets them with a
     * read-modify-write and never clears them); 4 and 5 act on the edge */
    uint32_t rise = (v & ~p->d[D_CTRL]) | (v & (C_START | C_SRC | C_DST));

    p->d[D_CTRL] = v & ~(C_START | C_SRC | C_DST);
    if (rise & (C_RESET | C_ABORT)) {
        p->busy = false;
        p->src_ok = p->dst_ok = false;
        p->queue = 0;
        p->d[D_STAT] = 0;
        return;
    }
    if (rise & C_START) {
        p->src_ok = p->dst_ok = true;
        p->src_off = p->dst_off = 0;
        p->queue = 0;
    }
    if (rise & C_SRC) {
        p->src_ok = true;
        p->src_off = 0;
    }
    if (rise & C_DST) {
        p->dst_ok = true;
        p->dst_off = 0;
    }
    if (rise & (C_START | C_SRC)) {
        p->last = !(v & C_MORE);
    }
    pd_run(s, c);
}

static uint64_t pd_read(void *opaque, hwaddr a, unsigned size)
{
    HPNeptunePdState *s = opaque;
    unsigned w;
    int c = pd_dma_chan(a, &w);
    uint32_t v = 0, *st;

    if (c >= 0) {
        HPNPdChan *p = &s->ch[c];

        v = w != D_PEND ? p->d[w] :
            p->src_ok && p->d[D_SLEN] > p->src_off ? p->d[D_SLEN] - p->src_off
                                                    : 0;
    } else if (a >= PD_LUT_OFF && a < PD_LUT_OFF + 256 * 4) {
        v = s->lut_raw[(a - PD_LUT_OFF) >> 2];
    } else if ((st = pd_store(s, a))) {
        v = *st;
    }
    trace_hpn_pd_read(a, v);
    return v;
}

static void pd_write(void *opaque, hwaddr a, uint64_t val, unsigned size)
{
    HPNeptunePdState *s = opaque;
    unsigned w;
    int c = pd_dma_chan(a, &w);
    uint32_t v = val, *st;

    trace_hpn_pd_write(a, v);
    if (c >= 0) {
        switch (w) {
        case D_CTRL:
            pd_ctrl(s, c, v);
            break;
        case D_STAT:
            s->ch[c].d[D_STAT] &= ~v;
            if (!s->ch[c].d[D_STAT] && s->ch[c].queue) {
                s->ch[c].due = MAX(s->ch[c].due, pd_now() + 1000);
            }
            break;
        case D_PEND:
            break;
        default:
            s->ch[c].d[w] = v;
            break;
        }
    } else if (a >= PD_LUT_OFF && a < PD_LUT_OFF + 256 * 4) {
        unsigned i = (a - PD_LUT_OFF) >> 2;

        s->lut_raw[i] = v;
        for (int k = 0; k < PD_NCH; k++) {
            s->lut[i * 4 + k] = v >> (8 * k);
        }
    } else if ((st = pd_store(s, a))) {
        *st = v;
    }
    pd_update_irq(s);
    pd_schedule(s);
}

static const MemoryRegionOps pd_ops = {
    .read = pd_read,
    .write = pd_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void pd_init(Object *obj)
{
    HPNeptunePdState *s = HP_NEPTUNE_PD(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->mem, obj, &pd_ops, s, "hp-neptune-pd",
                          HPN_PD_SIZE);
    sysbus_init_mmio(sbd, &s->mem);
    sysbus_init_irq(sbd, &s->irq);
    object_property_add_uint32_ptr(obj, "stat-strips", &s->st_strips,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-bytes", &s->st_bytes,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-jobs", &s->st_jobs,
                                   OBJ_PROP_FLAG_READ);
}

static void pd_realize(DeviceState *dev, Error **errp)
{
    HPNeptunePdState *s = HP_NEPTUNE_PD(dev);

    if (!s->rate) {
        error_setg(errp, "hp-neptune-pd: rate must not be 0");
        return;
    }
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, pd_timer, s);
}

static void pd_reset(DeviceState *dev)
{
    HPNeptunePdState *s = HP_NEPTUNE_PD(dev);

    timer_del(s->timer);
    memset(s->store, 0, sizeof(s->store));
    memset(s->ch, 0, sizeof(s->ch));
    for (int i = 0; i < 256; i++) {
        s->lut_raw[i] = i * 0x010101u;
        for (int k = 0; k < 4; k++) {
            s->lut[i * 4 + k] = i;
        }
    }
    s->irq_level = false;
    qemu_set_irq(s->irq, 0);
    s->st_strips = s->st_bytes = s->st_jobs = 0;
}

static int pd_post_load(void *opaque, int version_id)
{
    HPNeptunePdState *s = opaque;

    for (int i = 0; i < 256; i++) {
        for (int k = 0; k < PD_NCH; k++) {
            s->lut[i * 4 + k] = s->lut_raw[i] >> (8 * k);
        }
    }
    return 0;
}

static const VMStateDescription vmstate_hpn_pd_chan = {
    .name = "hp-neptune-pd-chan",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(d, HPNPdChan, D_NREGS),
        VMSTATE_BOOL(src_ok, HPNPdChan),
        VMSTATE_BOOL(dst_ok, HPNPdChan),
        VMSTATE_BOOL(last, HPNPdChan),
        VMSTATE_UINT32(src_off, HPNPdChan),
        VMSTATE_UINT32(dst_off, HPNPdChan),
        VMSTATE_UINT32(queue, HPNPdChan),
        VMSTATE_BOOL(busy, HPNPdChan),
        VMSTATE_INT64(due, HPNPdChan),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn_pd = {
    .name = TYPE_HP_NEPTUNE_PD,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = pd_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_2DARRAY(store, HPNeptunePdState, PD_BLK, PD_BLKWORDS),
        VMSTATE_UINT32_ARRAY(lut_raw, HPNeptunePdState, 256),
        VMSTATE_STRUCT_ARRAY(ch, HPNeptunePdState, PD_NCH, 1,
                             vmstate_hpn_pd_chan, HPNPdChan),
        VMSTATE_BOOL(irq_level, HPNeptunePdState),
        VMSTATE_UINT32(st_strips, HPNeptunePdState),
        VMSTATE_UINT32(st_bytes, HPNeptunePdState),
        VMSTATE_UINT32(st_jobs, HPNeptunePdState),
        VMSTATE_TIMER_PTR(timer, HPNeptunePdState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property hpn_pd_props[] = {
    DEFINE_PROP_UINT32("rate", HPNeptunePdState, rate, 200000000),
};

static void hpn_pd_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = pd_realize;
    dc->vmsd = &vmstate_hpn_pd;
    device_class_set_legacy_reset(dc, pd_reset);
    device_class_set_props(dc, hpn_pd_props);
    dc->desc = "HP neptune copy image processor (/dev/pd)";
    dc->user_creatable = false;
}

static const TypeInfo hpn_pd_info = {
    .name = TYPE_HP_NEPTUNE_PD,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptunePdState),
    .instance_init = pd_init,
    .class_init = hpn_pd_class_init,
};

static void hpn_pd_register_types(void)
{
    type_register_static(&hpn_pd_info);
}

type_init(hpn_pd_register_types)
