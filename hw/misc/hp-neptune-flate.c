/*
 * HP "neptune" SoC (Color LaserJet MFP M477) hardware Flate (zlib)
 * decompressor, "/dev/flate/" (BSP IRQ source 0xb9 = controller line 55 on
 * board 0xf), 256 KiB of registers at 0xE2A00000. A sibling of the Grafit
 * engine (hp-neptune-grafit.c): same top block at +0x10000, same input DMA
 * control word at +0x10088 and the same three per-component output units at
 * +0x30000/+0x34000/+0x38000.
 *
 *   users: PCLm FlateDecode strips
 *     when width * rows is a multiple of 32; the rows then go
 *     to the firmware, which reads the three planes byte by byte.
 *
 * Job:
 *   [0] mode, must be 0 (start refuses others)          (V)
 *   [1] pixels per row, < 0x2e01                         (V; 0x13ec seen)
 *   [2] rows, <= 0x200; [1]*[2] a multiple of 32         (V; 0x40 seen)
 *   [3] compressed input address (DDR alias 0x4xxxxxxx)  (V)
 *   [4] compressed input byte count                      (V; the strip's
 *       /Length)
 *   [5] [6] [7] output plane addresses, [6]/[7] only for 3 components (V)
 *   +0x20 byte: one-component job (planes 1 and 2 not programmed)    (V)
 *
 * Registers (offsets; 32-bit, big-endian as the BE8 firmware sees them;
 * V = verified in a run (this model drives the firmware through it),
 * S = static, from the driver code, I = inferred):
 *   +0x00000..  core bank, never touched by the driver: storage (S)
 *   +0x10000    soft reset: 0xffffffff then 0 at the end of the reset
 *               handshake (S); a non-zero write aborts a job in flight (I)
 *   +0x10004    CTRL: 0 / 2 while programming, then bit 0 = go, bit 1 = one
 *               component (S, V); go is cleared at completion (I)
 *   +0x10008    pixels per row [1] (S, V)
 *   +0x1000c    rows [2] (S, V)
 *   +0x10010    IEN: 0, then 0x2f01 | 6 (three components) or 0x2f01 (S, V)
 *   +0x10014    STATUS, W1C (0xffffffff before and after a job) (S, V).
 *               ISR: bits 11:8 and 13 = errors (S), bit 0 = done (S: missing
 *               -> error), bits 1 and 2 = planes 1 and 2 done (S: checked
 *               for three-component jobs), bit 4 = done for mode 1 (S; mode
 *               1 is never started). Error bit raised here: 8 (I)
 *   +0x1001c/20/24  plane addresses [5] [6] [7] (S, V)
 *   +0x10080    compressed input address [3] (S, V); at completion = start +
 *               bytes consumed (I)
 *   +0x10084    compressed byte count [4] (S, V); at completion the bytes not
 *               consumed (I; the ISR only reads it)
 *   +0x10088    input DMA control: 0x1000 then 0x1001 (S, V): bit 0 =
 *               enable (I: the job starts when this and CTRL bit 0 are both
 *               set; the driver writes this first), bit 1 = reset (S: |= 2,
 *               then bits 14 and 1 polled until clear, V: self-clearing
 *               here), bit 14 = busy (S, I)
 *   +0x30000/+0x34000/+0x38000  output units: word 0 = burst (low nibble
 *               0xf when the row is a multiple of 64 pixels, else 7) (S),
 *               bit 11 = flush request; the handshake sets it and waits for
 *               bits 14 and 15 both set (S, V: reported whenever no job
 *               runs), then clears it. Other words storage.
 *
 * Data (I):
 * the input is one zlib stream (a FlateDecode strip; a raw
 * deflate stream is accepted too), inflating to rows x pixels x components
 * bytes, components interleaved; component c of pixel i goes to plane c at
 * offset i (planes are rows x pixels bytes, no row padding). Short or
 * corrupt input: the rest of the planes is left as it was and STATUS bit 8
 * is raised with the done bits.
 *
 * Timing: completion 10 us + ns-per-byte * output bytes after the start, on
 * QEMU_CLOCK_VIRTUAL; the data are moved at completion.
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
#include <zlib.h>

#define TYPE_HP_NEPTUNE_FLATE "hp-neptune-flate"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneFlateState, HP_NEPTUNE_FLATE)

#define HPN_FLATE_MMIO_SIZE  0x40000
#define HPN_FLATE_MAXIN      (16 * 1024 * 1024)
#define HPN_FLATE_MAXPIX     0x2e00
#define HPN_FLATE_MAXROWS    0x200

#define BANK_CORE    0x00000
#define BANK_CORE_N  64
#define BANK_TOP     0x10000
#define BANK_TOP_N   64
#define BANK_OUT     0x30000     /* three units, 0x4000 apart */
#define BANK_OUT_N   16

#define R_RESET   0x10000
#define R_CTRL    0x10004
#define R_PIX     0x10008
#define R_ROWS    0x1000c
#define R_IEN     0x10010
#define R_STATUS  0x10014
#define R_PLANE   0x1001c
#define R_IADDR   0x10080
#define R_ICOUNT  0x10084
#define R_DMA     0x10088

#define CTRL_GO      0x1
#define CTRL_ONECOMP 0x2
#define DMA_EN       0x1
#define DMA_RESET    0x2
#define DMA_BUSY     0x4000
#define OUT_IDLE     0xc000
#define ST_DONE0     0x1
#define ST_DONE12    0x6
#define ST_ERR       0x100

struct HPNeptuneFlateState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    QEMUTimer *timer;

    uint32_t core[BANK_CORE_N];
    uint32_t top[BANK_TOP_N];
    uint32_t out[3][BANK_OUT_N];
    uint32_t busy;
    uint32_t jobs;

    uint32_t ns_per_byte;
};

static uint32_t *hpn_flate_reg(HPNeptuneFlateState *s, hwaddr off)
{
    if (off < BANK_CORE + BANK_CORE_N * 4) {
        return &s->core[off >> 2];
    }
    if (off >= BANK_TOP && off < BANK_TOP + BANK_TOP_N * 4) {
        return &s->top[(off - BANK_TOP) >> 2];
    }
    if (off >= BANK_OUT && off < BANK_OUT + 3 * 0x4000 &&
        (off & 0x3fff) < BANK_OUT_N * 4) {
        return &s->out[(off - BANK_OUT) >> 14][(off & 0x3fff) >> 2];
    }
    return NULL;
}

#define REG(s, off) (*hpn_flate_reg((s), (off)))

static void hpn_flate_update_irq(HPNeptuneFlateState *s)
{
    qemu_set_irq(s->irq, (REG(s, R_STATUS) & REG(s, R_IEN)) != 0);
}

static uint32_t hpn_flate_comps(HPNeptuneFlateState *s)
{
    return REG(s, R_CTRL) & CTRL_ONECOMP ? 1 : 3;
}

/* inflate src[0..len) into dst[0..cap); zlib first, raw deflate second */
static bool hpn_flate_inflate(const uint8_t *src, size_t len, uint8_t *dst,
                              size_t cap, size_t *produced, size_t *consumed)
{
    static const int wbits[2] = { 15, -15 };
    int i;

    *produced = 0;
    *consumed = 0;
    for (i = 0; i < 2; i++) {
        z_stream z = { 0 };
        int r;

        if (inflateInit2(&z, wbits[i]) != Z_OK) {
            return false;
        }
        z.next_in = (Bytef *)src;
        z.avail_in = len;
        z.next_out = dst;
        z.avail_out = cap;
        r = inflate(&z, Z_FINISH);
        *produced = cap - z.avail_out;
        *consumed = len - z.avail_in;
        inflateEnd(&z);
        if (*produced == cap) {
            return true;
        }
        if (r != Z_DATA_ERROR || *produced) {
            return false;
        }
    }
    return false;
}

static void hpn_flate_run(HPNeptuneFlateState *s)
{
    uint32_t pix = REG(s, R_PIX), rows = REG(s, R_ROWS);
    uint32_t comps = hpn_flate_comps(s);
    uint32_t iaddr = REG(s, R_IADDR), icount = REG(s, R_ICOUNT);
    size_t npix = (size_t)pix * rows, cap = npix * comps;
    size_t produced = 0, consumed = 0;
    uint8_t *in = NULL, *raw = NULL, *plane = NULL;
    bool ok = false;
    uint32_t c, st;

    if (pix == 0 || rows == 0 || pix > HPN_FLATE_MAXPIX ||
        rows > HPN_FLATE_MAXROWS || icount == 0 || icount > HPN_FLATE_MAXIN) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-flate: bad job (%u x %u, "
                      "%u bytes)\n", pix, rows, icount);
        goto done;
    }
    in = g_malloc(icount);
    raw = g_malloc(cap);
    plane = g_malloc(npix);
    dma_memory_read(&address_space_memory, iaddr, in, icount,
                    MEMTXATTRS_UNSPECIFIED);
    ok = hpn_flate_inflate(in, icount, raw, cap, &produced, &consumed);
    for (c = 0; c < comps; c++) {
        size_t i, n = produced > c ? (produced - c + comps - 1) / comps : 0;

        for (i = 0; i < n; i++) {
            plane[i] = raw[i * comps + c];
        }
        if (n) {
            dma_memory_write(&address_space_memory, REG(s, R_PLANE + 4 * c),
                             plane, n, MEMTXATTRS_UNSPECIFIED);
        }
    }
    REG(s, R_IADDR) = iaddr + consumed;
    REG(s, R_ICOUNT) = icount - consumed;
done:
    trace_hpn_flate_done(pix, rows, comps, icount, (uint32_t)consumed,
                         (uint32_t)produced, ok);
    st = ST_DONE0 | (comps == 3 ? ST_DONE12 : 0) | (ok ? 0 : ST_ERR);
    REG(s, R_STATUS) |= st;
    g_free(in);
    g_free(raw);
    g_free(plane);
}

static void hpn_flate_complete(void *opaque)
{
    HPNeptuneFlateState *s = opaque;

    if (!s->busy) {
        return;
    }
    s->busy = 0;
    hpn_flate_run(s);
    REG(s, R_CTRL) &= ~CTRL_GO;
    REG(s, R_DMA) &= ~DMA_EN;
    hpn_flate_update_irq(s);
}

static void hpn_flate_abort(HPNeptuneFlateState *s, const char *why)
{
    if (s->busy) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-flate: job aborted (%s)\n",
                      why);
        timer_del(s->timer);
        s->busy = 0;
    }
    REG(s, R_CTRL) &= ~CTRL_GO;
    REG(s, R_DMA) &= ~DMA_EN;
}

static void hpn_flate_try_start(HPNeptuneFlateState *s)
{
    uint64_t bytes;

    if (!(REG(s, R_CTRL) & CTRL_GO) || !(REG(s, R_DMA) & DMA_EN)) {
        return;
    }
    if (s->busy) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-flate: start while busy "
                      "ignored\n");
        return;
    }
    bytes = (uint64_t)REG(s, R_PIX) * REG(s, R_ROWS) * hpn_flate_comps(s);
    s->busy = 1;
    s->jobs++;
    trace_hpn_flate_start(REG(s, R_CTRL), REG(s, R_PIX), REG(s, R_ROWS),
                          REG(s, R_IADDR), REG(s, R_ICOUNT), REG(s, R_PLANE));
    timer_mod(s->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 10000 +
              MIN(bytes, (uint64_t)HPN_FLATE_MAXIN) * s->ns_per_byte);
}

static uint64_t hpn_flate_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneFlateState *s = opaque;
    uint32_t *p = hpn_flate_reg(s, off);
    uint32_t v;

    if (!p) {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-flate: read of +0x%" HWADDR_PRIx
                      "\n", off);
        return 0;
    }
    v = *p;
    if (off == R_DMA) {
        v = (v & ~DMA_BUSY) | (s->busy ? DMA_BUSY : 0);
    } else if (off >= BANK_OUT && (off & 0x3fff) == 0) {
        v = (v & ~OUT_IDLE) | (s->busy ? 0 : OUT_IDLE);
    }
    trace_hpn_flate_read(off, v);
    return v;
}

static void hpn_flate_write(void *opaque, hwaddr off, uint64_t val,
                            unsigned size)
{
    HPNeptuneFlateState *s = opaque;
    uint32_t *p = hpn_flate_reg(s, off);
    uint32_t v = val;

    trace_hpn_flate_write(off, v);
    if (!p) {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-flate: write of +0x%" HWADDR_PRIx
                      " = 0x%x\n", off, v);
        return;
    }
    switch (off) {
    case R_STATUS:
        *p &= ~v;
        hpn_flate_update_irq(s);
        return;
    case R_IEN:
        *p = v;
        hpn_flate_update_irq(s);
        return;
    case R_RESET:
        *p = v;
        if (v) {
            hpn_flate_abort(s, "soft reset");
        }
        return;
    case R_DMA:
        if (v & DMA_RESET) {
            *p = v & ~(DMA_RESET | DMA_BUSY | DMA_EN);
            hpn_flate_abort(s, "input DMA reset");
            return;
        }
        *p = v & ~DMA_BUSY;
        hpn_flate_try_start(s);
        return;
    case R_CTRL:
        *p = v;
        hpn_flate_try_start(s);
        return;
    default:
        if (off >= BANK_OUT && (off & 0x3fff) == 0) {
            *p = v & ~OUT_IDLE;
            return;
        }
        *p = v;
        return;
    }
}

static const MemoryRegionOps hpn_flate_ops = {
    .read = hpn_flate_read,
    .write = hpn_flate_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_flate_reset(DeviceState *dev)
{
    HPNeptuneFlateState *s = HP_NEPTUNE_FLATE(dev);

    timer_del(s->timer);
    memset(s->core, 0, sizeof(s->core));
    memset(s->top, 0, sizeof(s->top));
    memset(s->out, 0, sizeof(s->out));
    s->busy = 0;
    s->jobs = 0;
    qemu_set_irq(s->irq, 0);
}

static void hpn_flate_init(Object *obj)
{
    HPNeptuneFlateState *s = HP_NEPTUNE_FLATE(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_flate_ops, s,
                          TYPE_HP_NEPTUNE_FLATE, HPN_FLATE_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_flate_complete, s);
}

static const VMStateDescription vmstate_hpn_flate = {
    .name = TYPE_HP_NEPTUNE_FLATE,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(core, HPNeptuneFlateState, BANK_CORE_N),
        VMSTATE_UINT32_ARRAY(top, HPNeptuneFlateState, BANK_TOP_N),
        VMSTATE_UINT32_2DARRAY(out, HPNeptuneFlateState, 3, BANK_OUT_N),
        VMSTATE_UINT32(busy, HPNeptuneFlateState),
        VMSTATE_UINT32(jobs, HPNeptuneFlateState),
        VMSTATE_TIMER_PTR(timer, HPNeptuneFlateState),
        VMSTATE_END_OF_LIST()
    },
};

static const Property hpn_flate_props[] = {
    DEFINE_PROP_UINT32("ns-per-byte", HPNeptuneFlateState, ns_per_byte, 2),
};

static void hpn_flate_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_legacy_reset(dc, hpn_flate_reset);
    device_class_set_props(dc, hpn_flate_props);
    dc->vmsd = &vmstate_hpn_flate;
    dc->desc = "HP neptune hardware Flate decompressor (/dev/flate)";
}

static const TypeInfo hpn_flate_info = {
    .name = TYPE_HP_NEPTUNE_FLATE,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneFlateState),
    .instance_init = hpn_flate_init,
    .class_init = hpn_flate_class_init,
};

static void hpn_flate_register_types(void)
{
    type_register_static(&hpn_flate_info);
}

type_init(hpn_flate_register_types)
