/*
 * HP "neptune" SoC (Color LaserJet MFP M477) delta-row compression engine,
 * "/dev/delta" (BSP device 0x67, IRQ source 0x41 = controller line 14 on
 * board 0xf), 64 KiB of registers at 0xE1680000.
 *
 * Registers (offsets, 32-bit, big-endian as the BE8 firmware sees them;
 * V = seen in code, I = inferred):
 *   +0x0000  ?        written 0 before a compress job (V); storage
 *   +0x0004  GEOM     bits 16:0 row bytes (column 0), bits 29:17 rows,
 *                     bit 30 = compress (V)
 *   +0x000c  ?        0x3d0000 (V); storage
 *   +0x0010  CADDR    compressed side: output address (compress) or input
 *                     address (decompress) (V)
 *   +0x0014  CCOUNT   compressed side: capacity (compress, & ~0xf) or input
 *                     length; counts down, read at completion: the driver's
 *                     result size = written value - final value (V)
 *   +0x0018  ?        0 (V); storage
 *   +0x001c  CTRL     0x809 = start compress, 0x801 = start decompress (V);
 *                     bit 1 = abort (reset handshake writes CTRL | 2 and
 *                     waits for bit 14 = busy to clear) (V). Bit 0 is
 *                     cleared at completion (I).
 *   +0x0040  IEN      compress unit interrupt enable (3) (V)
 *   +0x0044  STATUS   W1C (7 written before a job); bit 0 = error (the ISR
 *                     dumps all registers to the trace port), bit 1 = done (I)
 *   +0x2004  CFG      bit 0 enable, bits 2:1 columns - 1, bit 3 = reverse
 *                     (job flag +0x21, not modelled), bits 31:4 bytes per
 *                     raw row (all columns) (V)
 *   +0x2008  COLW[4]  columns > 1: COLW[0] = the width in bytes common to
 *                     all columns, COLW[i >= 1] = the start byte of column
 *                     i (V)
 *   +0x2018  COLOUT[4] {address, length padded to 4} of each column's
 *                     stream, written at completion (V)
 *   +0x2040  PAD      2 bits per column: valid bytes in the last word
 *                     (0 = 4) (V: length -= 4 - v when v != 0)
 *   +0x2080  STATCFG  statistics option (only with config tag 0x1007d) (V)
 *   +0x20a0..+0x20bc  statistics, 16-bit halves (V read); not modelled: 0
 *   +0x2100  RADDR    raw side address: input (compress) / output (V)
 *   +0x2104  HSK      written 0x43f per job; the reset handshake sets bit 11
 *                     and waits for bit 14 = idle (V; was the mmio rule
 *                     "bitset 0xE1682104 0x4000")
 *   +0x8004  DGEOM    decompress geometry, as GEOM (V)
 *   +0x8040  DIEN     decompress unit interrupt enable (5) (V)
 *   +0x8044  DSTATUS  W1C (0x1f written); bit 0 error, bit 2 done (I)
 *   others in 0x0000-0x00ff, 0x2000-0x21ff, 0x8000-0x80ff, +0xc000:
 *   storage (the error dump reads them).
 *
 * Columns ("delta_column"): with N > 1 columns the raw row of CFG>>4 bytes
 * is cut into N overlapping columns of COLW[0] bytes starting at 0, COLW[1],...;
 * each column is
 * compressed as an independent stream (own seed row and cached byte). The
 * streams are stored one after the other at CADDR, each padded to a word
 * (I: the layout inside the buffer is not observable by the firmware, which
 * only uses COLOUT; consecutive placement keeps the driver's "size" =
 * capacity - CCOUNT covering every stream). The PDF band seen in
 * 64 rows of 0x500 bytes = columns [0, 0x290) and [0x270, 0x500).
 *
 * Not modelled: the reverse flag (CFG bit 3; logged), the statistics, the
 * hardware's own choice of commands (the firmware's software compressor is
 * the reference; any stream that decodes to the same raster is equally
 * valid to the decompressor). Timing: the job completes after
 * 10 us + ns-per-byte * rows * GEOM row bytes of QEMU_CLOCK_VIRTUAL; the
 * data are moved and CFG/COLW latched at completion (the driver writes CTRL
 * before CFG).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "qom/object.h"
#include "trace.h"
#include "hw/misc/hp-neptune-delta.h"

#define TYPE_HP_NEPTUNE_DELTA "hp-neptune-delta"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneDeltaState, HP_NEPTUNE_DELTA)

#define HPN_DELTA_MMIO_SIZE  0x10000
#define HPN_DELTA_MAXCOL     4
#define HPN_DELTA_MAXIN      (64 * 1024 * 1024)

/* register banks */
#define BANK0_N   64    /* 0x0000..0x00fc */
#define BANK2_N   128   /* 0x2000..0x21fc */
#define BANK8_N   64    /* 0x8000..0x80fc */

#define R_GEOM     0x0004
#define R_CADDR    0x0010
#define R_CCOUNT   0x0014
#define R_CTRL     0x001c
#define R_IEN      0x0040
#define R_STATUS   0x0044
#define R_CFG      0x2004
#define R_COLW     0x2008
#define R_COLOUT   0x2018
#define R_PAD      0x2040
#define R_RADDR    0x2100
#define R_HSK      0x2104
#define R_DGEOM    0x8004
#define R_DIEN     0x8040
#define R_DSTATUS  0x8044

#define CTRL_GO       0x1
#define CTRL_ABORT    0x2
#define CTRL_COMPRESS 0x8
#define CTRL_BUSY     0x4000
#define HSK_IDLE      0x4000
#define ST_ERR        0x1
#define ST_CDONE      0x2
#define ST_DDONE      0x4

enum { OP_IDLE = 0, OP_COMPRESS = 1, OP_DECOMPRESS = 2 };

struct HPNeptuneDeltaState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    QEMUTimer *timer;

    uint32_t bank0[BANK0_N];
    uint32_t bank2[BANK2_N];
    uint32_t bank8[BANK8_N];
    uint32_t regc000;
    uint32_t op;
    uint32_t jobs;

    uint32_t ns_per_byte;
};

/* ---------------------------------------------------------------- codec */

/*
 * The codec is not part of this tree. A build that has it puts
 * hp-neptune-delta-codec.c.inc next to this file; without it every job ends
 * with the error bit, and the print pipeline gets no object tags.
 */
#if __has_include("hp-neptune-delta-codec.c.inc")
#include "hp-neptune-delta-codec.c.inc"
#else
typedef struct DeltaOut {
    uint8_t *buf;
    size_t alloc, len, limit;
} DeltaOut;

typedef struct DeltaEnc {
    uint8_t last;   /* last byte of the previous command */
    uint8_t newb;   /* last "new" byte */
} DeltaEnc;

static void delta_enc_row(DeltaEnc *e, DeltaOut *o, const uint8_t *cur,
                          const uint8_t *seed, uint32_t w, uint32_t px)
{
    o->len = o->limit + 1;      /* does not fit: the job fails */
}

typedef struct DeltaDec {
    const uint8_t *in;
    size_t inlen, pos;
} DeltaDec;

static uint32_t delta_dec_cmd(DeltaDec *d, uint8_t *row, const uint8_t *seed,
                              uint32_t w, uint32_t x, uint8_t *last)
{
    return UINT32_MAX;
}

bool hpn_delta_unpack(const uint8_t *in, size_t len, uint8_t *out,
                      uint32_t w, uint32_t rows, uint32_t *rows_done)
{
    *rows_done = 0;
    return false;
}
#endif

/* ---------------------------------------------------------------- device */

static uint32_t *hpn_delta_reg(HPNeptuneDeltaState *s, hwaddr off)
{
    if (off < BANK0_N * 4) {
        return &s->bank0[off >> 2];
    }
    if (off >= 0x2000 && off < 0x2000 + BANK2_N * 4) {
        return &s->bank2[(off - 0x2000) >> 2];
    }
    if (off >= 0x8000 && off < 0x8000 + BANK8_N * 4) {
        return &s->bank8[(off - 0x8000) >> 2];
    }
    if (off == 0xc000) {
        return &s->regc000;
    }
    return NULL;
}

#define REG(s, off) (*hpn_delta_reg((s), (off)))

static void hpn_delta_update_irq(HPNeptuneDeltaState *s)
{
    bool level = (REG(s, R_STATUS) & REG(s, R_IEN) & 7) ||
                 (REG(s, R_DSTATUS) & REG(s, R_DIEN) & 0x1f);

    qemu_set_irq(s->irq, level);
}

static void hpn_delta_compress(HPNeptuneDeltaState *s)
{
    uint32_t geom = REG(s, R_GEOM), cfg = REG(s, R_CFG);
    uint32_t rows = (geom >> 17) & 0x1fff;
    uint32_t ncol = ((cfg >> 1) & 3) + 1;
    uint32_t stride = cfg >> 4;
    uint32_t src = REG(s, R_RADDR), dst = REG(s, R_CADDR);
    uint32_t cap = REG(s, R_CCOUNT);
    uint32_t w[HPN_DELTA_MAXCOL], xoff[HPN_DELTA_MAXCOL];
    DeltaOut out[HPN_DELTA_MAXCOL];
    DeltaEnc enc[HPN_DELTA_MAXCOL];
    uint8_t *cur, *prev;
    uint32_t i, r, end = 0, off = 0, pad = 0;
    bool err = false, geom_ok = true;

    if (cfg & 8) {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-delta: reverse mode (CFG bit 3) "
                      "not modelled, compressing forwards\n");
    }
    /* one common column width, column i >= 1 starts at COLW[i] */
    for (i = 0; i < ncol; i++) {
        w[i] = ncol == 1 ? stride : REG(s, R_COLW) & 0x1ffff;
        xoff[i] = i == 0 ? 0 : REG(s, R_COLW + 4 * i) & 0x1ffff;
        if ((i && xoff[i] <= xoff[i - 1]) || xoff[i] + w[i] > stride) {
            geom_ok = false;
        }
        end = MAX(end, xoff[i] + w[i]);
    }
    if (ncol == 1 && (geom & 0x1ffff) != stride) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-delta: GEOM row bytes 0x%x "
                      "!= CFG row bytes 0x%x\n", geom & 0x1ffff, stride);
    }
    if (!geom_ok || end != stride || stride == 0 || (uint64_t)rows * stride >
        HPN_DELTA_MAXIN) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-delta: bad geometry: "
                      "%u rows x 0x%x bytes, columns end 0x%x\n",
                      rows, stride, end);
        REG(s, R_STATUS) |= ST_ERR | ST_CDONE;
        return;
    }

    cur = g_malloc(stride);
    prev = g_malloc0(stride);       /* seed before row 0 */
    for (i = 0; i < ncol; i++) {
        out[i] = (DeltaOut) { .limit = (size_t)cap + 1 };
        enc[i].last = enc[i].newb = 0xff;
    }
    for (r = 0; r < rows; r++) {
        dma_memory_read(&address_space_memory, src + r * stride, cur, stride,
                        MEMTXATTRS_UNSPECIFIED);
        for (i = 0; i < ncol; i++) {
            delta_enc_row(&enc[i], &out[i], cur + xoff[i], prev + xoff[i],
                          w[i], 1);
        }
        memcpy(prev, cur, stride);
    }

    for (i = 0; i < HPN_DELTA_MAXCOL; i++) {
        REG(s, R_COLOUT + 8 * i) = 0;
        REG(s, R_COLOUT + 8 * i + 4) = 0;
    }
    for (i = 0; i < ncol; i++) {
        size_t len = out[i].len, plen = ROUND_UP(len, 4);
        static const uint8_t zero[4];

        if (off + plen > cap) {
            err = true;
        }
        if (!err) {
            dma_memory_write(&address_space_memory, dst + off, out[i].buf, len,
                             MEMTXATTRS_UNSPECIFIED);
            dma_memory_write(&address_space_memory, dst + off + len, zero,
                             plen - len, MEMTXATTRS_UNSPECIFIED);
        }
        REG(s, R_COLOUT + 8 * i) = dst + off;
        REG(s, R_COLOUT + 8 * i + 4) = plen;
        pad |= (len & 3) << (2 * i);
        trace_hpn_delta_column(i, w[i], dst + off, len);
        off += plen;
        g_free(out[i].buf);
    }
    REG(s, R_PAD) = pad;
    if (err) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-delta: output 0x%x bytes "
                      "exceeds capacity 0x%x\n", off, cap);
        REG(s, R_CCOUNT) = 0;
        REG(s, R_STATUS) |= ST_ERR;
    } else {
        REG(s, R_CCOUNT) = cap - off;
    }
    REG(s, R_STATUS) |= ST_CDONE;
    trace_hpn_delta_done(1, rows, stride, off, err);
    g_free(cur);
    g_free(prev);
}

static void hpn_delta_decompress(HPNeptuneDeltaState *s)
{
    uint32_t geom = REG(s, R_DGEOM);
    uint32_t rows = (geom >> 17) & 0x1fff, w = geom & 0x1ffff;
    uint32_t src = REG(s, R_CADDR), len = REG(s, R_CCOUNT);
    uint32_t dst = REG(s, R_RADDR);
    DeltaDec d = { 0 };
    uint8_t *in, *row, *seed, last = 0xff;
    uint32_t r = 0;
    bool err = false;

    if (w == 0 || len > HPN_DELTA_MAXIN) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-delta: bad decompress job "
                      "width 0x%x input 0x%x\n", w, len);
        REG(s, R_DSTATUS) |= ST_ERR | ST_DDONE;
        return;
    }
    in = g_malloc(len ? len : 1);
    dma_memory_read(&address_space_memory, src, in, len,
                    MEMTXATTRS_UNSPECIFIED);
    d.in = in;
    d.inlen = len;
    row = g_malloc(w);
    seed = g_malloc0(w);
    for (r = 0; r < rows && d.pos < d.inlen; r++) {
        uint32_t x = 0;

        while (x < w) {
            x = delta_dec_cmd(&d, row, seed, w, x, &last);
            if (x == UINT32_MAX) {
                err = true;
                break;
            }
        }
        if (err) {
            break;
        }
        dma_memory_write(&address_space_memory, dst + r * w, row, w,
                         MEMTXATTRS_UNSPECIFIED);
        memcpy(seed, row, w);
    }
    if (err) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-delta: malformed stream at "
                      "input byte 0x%zx (row %u)\n", d.pos, r);
    }
    REG(s, R_CCOUNT) = len - MIN(d.pos, (size_t)len);
    REG(s, R_COLOUT) = dst;
    REG(s, R_COLOUT + 4) = r * w;
    REG(s, R_PAD) = 0;
    REG(s, R_DSTATUS) |= ST_DDONE | (err ? ST_ERR : 0);
    trace_hpn_delta_done(0, r, w, (uint32_t)d.pos, err);
    g_free(in);
    g_free(row);
    g_free(seed);
}

static void hpn_delta_complete(void *opaque)
{
    HPNeptuneDeltaState *s = opaque;
    uint32_t op = s->op;

    s->op = OP_IDLE;
    REG(s, R_CTRL) &= ~CTRL_GO;
    if (op == OP_COMPRESS) {
        hpn_delta_compress(s);
    } else if (op == OP_DECOMPRESS) {
        hpn_delta_decompress(s);
    }
    hpn_delta_update_irq(s);
}

static void hpn_delta_start(HPNeptuneDeltaState *s, bool compress)
{
    /*
     * The driver writes CTRL before CFG and the column widths,
 * so everything else is latched at completion; the
     * duration only uses the geometry (column 0 for compress jobs).
     */
    uint32_t geom = REG(s, compress ? R_GEOM : R_DGEOM);
    uint64_t bytes = (uint64_t)((geom >> 17) & 0x1fff) * (geom & 0x1ffff);

    s->op = compress ? OP_COMPRESS : OP_DECOMPRESS;
    s->jobs++;
    trace_hpn_delta_start(compress, geom, REG(s, R_CFG), REG(s, R_RADDR),
                          REG(s, R_CADDR), REG(s, R_CCOUNT));
    timer_mod(s->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 10000 +
              bytes * s->ns_per_byte);
}

static uint64_t hpn_delta_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneDeltaState *s = opaque;
    uint32_t *p = hpn_delta_reg(s, off);
    uint32_t v;

    if (!p) {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-delta: read of +0x%" HWADDR_PRIx
                      "\n", off);
        return 0;
    }
    v = *p;
    switch (off) {
    case R_CTRL:
        v = (v & ~CTRL_BUSY) | (s->op != OP_IDLE ? CTRL_BUSY : 0);
        break;
    case R_HSK:
        v = (v & ~HSK_IDLE) | (s->op == OP_IDLE ? HSK_IDLE : 0);
        break;
    default:
        break;
    }
    trace_hpn_delta_read(off, v);
    return v;
}

static void hpn_delta_write(void *opaque, hwaddr off, uint64_t val,
                            unsigned size)
{
    HPNeptuneDeltaState *s = opaque;
    uint32_t *p = hpn_delta_reg(s, off);
    uint32_t v = val;

    trace_hpn_delta_write(off, v);
    if (!p) {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-delta: write of +0x%" HWADDR_PRIx
                      " = 0x%x\n", off, v);
        return;
    }
    switch (off) {
    case R_STATUS:
    case R_DSTATUS:
        *p &= ~v;
        hpn_delta_update_irq(s);
        return;
    case R_IEN:
    case R_DIEN:
        *p = v;
        hpn_delta_update_irq(s);
        return;
    case R_CTRL:
        *p = v & ~CTRL_BUSY;
        if (v & CTRL_ABORT) {
            if (s->op != OP_IDLE) {
                qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-delta: job "
                              "aborted\n");
                timer_del(s->timer);
                s->op = OP_IDLE;
            }
            *p &= ~CTRL_GO;
        } else if (v & CTRL_GO) {
            if (s->op != OP_IDLE) {
                qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-delta: start while "
                              "busy ignored\n");
            } else {
                hpn_delta_start(s, v & CTRL_COMPRESS);
            }
        }
        return;
    default:
        *p = v;
        return;
    }
}

static const MemoryRegionOps hpn_delta_ops = {
    .read = hpn_delta_read,
    .write = hpn_delta_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_delta_reset(DeviceState *dev)
{
    HPNeptuneDeltaState *s = HP_NEPTUNE_DELTA(dev);

    timer_del(s->timer);
    memset(s->bank0, 0, sizeof(s->bank0));
    memset(s->bank2, 0, sizeof(s->bank2));
    memset(s->bank8, 0, sizeof(s->bank8));
    s->regc000 = 0;
    s->op = OP_IDLE;
    s->jobs = 0;
    qemu_set_irq(s->irq, 0);
}

static void hpn_delta_init(Object *obj)
{
    HPNeptuneDeltaState *s = HP_NEPTUNE_DELTA(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_delta_ops, s,
                          TYPE_HP_NEPTUNE_DELTA, HPN_DELTA_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_delta_complete, s);
}

static const VMStateDescription vmstate_hpn_delta = {
    .name = TYPE_HP_NEPTUNE_DELTA,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(bank0, HPNeptuneDeltaState, BANK0_N),
        VMSTATE_UINT32_ARRAY(bank2, HPNeptuneDeltaState, BANK2_N),
        VMSTATE_UINT32_ARRAY(bank8, HPNeptuneDeltaState, BANK8_N),
        VMSTATE_UINT32(regc000, HPNeptuneDeltaState),
        VMSTATE_UINT32(op, HPNeptuneDeltaState),
        VMSTATE_UINT32(jobs, HPNeptuneDeltaState),
        VMSTATE_TIMER_PTR(timer, HPNeptuneDeltaState),
        VMSTATE_END_OF_LIST()
    },
};

static const Property hpn_delta_props[] = {
    DEFINE_PROP_UINT32("ns-per-byte", HPNeptuneDeltaState, ns_per_byte, 2),
};

static void hpn_delta_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_legacy_reset(dc, hpn_delta_reset);
    device_class_set_props(dc, hpn_delta_props);
    dc->vmsd = &vmstate_hpn_delta;
    dc->desc = "HP neptune delta-row compression engine (/dev/delta)";
}

static const TypeInfo hpn_delta_info = {
    .name = TYPE_HP_NEPTUNE_DELTA,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneDeltaState),
    .instance_init = hpn_delta_init,
    .class_init = hpn_delta_class_init,
};

static void hpn_delta_register_types(void)
{
    type_register_static(&hpn_delta_info);
}

type_init(hpn_delta_register_types)
