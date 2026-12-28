/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the 3x3 colour matrix
 * engine behind the BSP's /dev/mult3x3_2.
 * V = known from the firmware and exercised in a run,
 * S = known from the firmware only, I = inferred.
 *
 * A colour copy hands it the scaler's R, G, B output strip by strip and
 * gets three converted planes back (V: 2464 x 45 lines per strip,
 * in place). BSP device 0x3d, base 0xE1500000, IRQ source 0x2b.
 * The driver keeps
 * the register base.
 *
 * Register map (offsets from the base; 32-bit big-endian words; one
 * register per 0x100):
 *  +0x000, +0x100, +0x200  source planes in0, in1, in2 (V).
 *  +0x300, +0x400, +0x500  destination planes out0, out1, out2 (V).
 *  +0x600  bytes per plane (V: 0x1b120 = 110880 for a copy strip). +0xd00
 *         is written with the same count (V); storage.
 *  +0x700  control (V): bit 0 = start, bits 31:24 = mode;
 *         the ISR writes 0x200
 *         (when status bit 9 is set), 0x400 and then 0 (S); the firmware
 *         writes 0 to stop.
 *  +0x800  status:
 *         bit 10 =
 *         job done, bit 9 = error (never raised here). Writing the bit to
 *         +0x700 clears it (I).
 *  +0x804, +0x808  levels the flush the firmware polls for 0 (S): read 0.
 *  +0x900, +0xa00, +0xb00  offsets added to out0..2, -256..255 (V).
 *  +0xc00  mode select.
 *  +0x3000..+0x3800  the matrix, row-major: +0x3000 + 0x100 * (3 * k + j)
 *         = weight of in j in out k, signed, 4096 = 1.0.
 * Arithmetic (I):
 * out_k = clamp((sum_j w_kj in_j) / 4096
 * + offset_k, 0, 255), negative sums giving 0. Mode 0x74 writes out0 only
 * (I).
 *
 * The job takes bytes / `rate` (default 200 MB/s, at least 10 us) of
 * virtual time; the data are moved at start. The IRQ line is status bits
 * 10:9 (level). Host interface: QOM stat-jobs, stat-bytes (ro).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "hw/misc/hp-neptune-m3x3.h"
#include "trace.h"

#define M_NREGS         16              /* +0x000..+0xf00, one per 0x100 */
#define R_IN0           0x0
#define R_OUT0          0x3
#define R_COUNT         0x6
#define R_CTRL          0x7
#define R_STATUS        0x8
#define R_OFF0          0x9
#define R_MODE          0xc
#define M_COEF          0x3000
#define M_NCOEF         9

#define ST_ERR          0x200u
#define ST_DONE         0x400u
#define MAX_BYTES       (16u << 20)

struct HPNeptuneM3x3State {
    SysBusDevice parent_obj;

    MemoryRegion mem;
    qemu_irq irq;
    QEMUTimer *timer;
    uint32_t r[M_NREGS];
    uint32_t coef[M_NCOEF];
    bool busy;
    bool irq_level;
    int64_t due;

    uint32_t rate;

    uint32_t st_jobs;
    uint32_t st_bytes;
};

static void m3_update_irq(HPNeptuneM3x3State *s)
{
    bool lv = (s->r[R_STATUS] & (ST_DONE | ST_ERR)) != 0;

    if (lv != s->irq_level) {
        s->irq_level = lv;
        qemu_set_irq(s->irq, lv);
    }
}

static uint8_t m3_pixel(const int32_t *w, int32_t off, const uint8_t *x)
{
    int64_t acc = (int64_t)w[0] * x[0] + (int64_t)w[1] * x[1] +
                  (int64_t)w[2] * x[2] + (int64_t)off * 4096;

    if (acc <= 0) {
        return 0;
    }
    acc >>= 12;
    return acc > 255 ? 255 : acc;
}

static void m3_start(HPNeptuneM3x3State *s, uint32_t mode)
{
    uint32_t n = s->r[R_COUNT];
    int nout = mode == 0x74 ? 1 : 3;
    int32_t w[M_NCOEF], off[3];
    g_autofree uint8_t *in = NULL, *out = NULL;

    s->st_jobs++;
    if (s->r[R_MODE] & 3 || (mode != 0 && mode != 0x74)) {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-m3x3: mode 0x%x select 0x%x "
                      "not modelled, no data moved\n", mode, s->r[R_MODE]);
        n = 0;
    } else if (n > MAX_BYTES) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-m3x3: %u bytes refused\n",
                      n);
        n = 0;
    }
    if (n) {
        for (int i = 0; i < M_NCOEF; i++) {
            w[i] = sextract32(s->coef[i], 0, 14);
        }
        for (int k = 0; k < 3; k++) {
            off[k] = sextract32(s->r[R_OFF0 + k], 0, 9);
        }
        in = g_malloc((size_t)n * 3);
        out = g_malloc((size_t)n * 3);
        for (int j = 0; j < 3; j++) {
            dma_memory_read(&address_space_memory, s->r[R_IN0 + j],
                            in + (size_t)j * n, n, MEMTXATTRS_UNSPECIFIED);
        }
        for (uint32_t i = 0; i < n; i++) {
            uint8_t x[3] = { in[i], in[n + i], in[2 * (size_t)n + i] };

            for (int k = 0; k < nout; k++) {
                out[(size_t)k * n + i] = m3_pixel(w + 3 * k, off[k], x);
            }
        }
        for (int k = 0; k < nout; k++) {
            dma_memory_write(&address_space_memory, s->r[R_OUT0 + k],
                             out + (size_t)k * n, n, MEMTXATTRS_UNSPECIFIED);
        }
        s->st_bytes += n;
    }
    trace_hpn_m3x3_job(mode, s->r[R_IN0], s->r[R_OUT0], n);
    s->busy = true;
    s->due = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
             MAX(10000, (int64_t)((uint64_t)n * NANOSECONDS_PER_SECOND /
                                  s->rate));
    timer_mod(s->timer, s->due);
}

static void m3_timer(void *opaque)
{
    HPNeptuneM3x3State *s = opaque;

    if (!s->busy) {
        return;
    }
    s->busy = false;
    s->r[R_STATUS] |= ST_DONE;
    trace_hpn_m3x3_done(s->r[R_STATUS]);
    m3_update_irq(s);
}

static void m3_ctrl(HPNeptuneM3x3State *s, uint32_t v)
{
    s->r[R_STATUS] &= ~(v & (ST_DONE | ST_ERR));
    if (v == 0 && s->busy) {                    /* stop */
        s->busy = false;
        timer_del(s->timer);
    }
    if ((v & 1) && !s->busy) {
        m3_start(s, v >> 24);
    }
    s->r[R_CTRL] = v;
    m3_update_irq(s);
}

static uint64_t m3_read(void *opaque, hwaddr a, unsigned size)
{
    HPNeptuneM3x3State *s = opaque;
    uint32_t v = 0;

    if (a >= M_COEF && a < M_COEF + M_NCOEF * 0x100 && !(a & 0xff)) {
        v = s->coef[(a - M_COEF) >> 8];
    } else if (a < M_NREGS * 0x100 && !(a & 0xff)) {
        v = s->r[a >> 8];
    } else if (a != 0x804 && a != 0x808) {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-m3x3: read +0x%" HWADDR_PRIx
                      "\n", a);
    }
    trace_hpn_m3x3_read(a, v);
    return v;
}

static void m3_write(void *opaque, hwaddr a, uint64_t val, unsigned size)
{
    HPNeptuneM3x3State *s = opaque;
    uint32_t v = val;

    trace_hpn_m3x3_write(a, v);
    if (a >= M_COEF && a < M_COEF + M_NCOEF * 0x100 && !(a & 0xff)) {
        s->coef[(a - M_COEF) >> 8] = v;
    } else if (a == R_CTRL * 0x100) {
        m3_ctrl(s, v);
    } else if (a == R_STATUS * 0x100) {
        /* read-only */
    } else if (a < M_NREGS * 0x100 && !(a & 0xff)) {
        s->r[a >> 8] = v;
    } else {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-m3x3: write +0x%" HWADDR_PRIx
                      " = 0x%x\n", a, v);
    }
}

static const MemoryRegionOps m3_ops = {
    .read = m3_read,
    .write = m3_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void m3_init(Object *obj)
{
    HPNeptuneM3x3State *s = HP_NEPTUNE_M3X3(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->mem, obj, &m3_ops, s, "hp-neptune-m3x3",
                          HPN_M3X3_SIZE);
    sysbus_init_mmio(sbd, &s->mem);
    sysbus_init_irq(sbd, &s->irq);
    object_property_add_uint32_ptr(obj, "stat-jobs", &s->st_jobs,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-bytes", &s->st_bytes,
                                   OBJ_PROP_FLAG_READ);
}

static void m3_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneM3x3State *s = HP_NEPTUNE_M3X3(dev);

    if (!s->rate) {
        error_setg(errp, "hp-neptune-m3x3: rate must not be 0");
        return;
    }
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, m3_timer, s);
}

static void m3_reset(DeviceState *dev)
{
    HPNeptuneM3x3State *s = HP_NEPTUNE_M3X3(dev);

    timer_del(s->timer);
    memset(s->r, 0, sizeof(s->r));
    memset(s->coef, 0, sizeof(s->coef));
    s->busy = false;
    s->due = 0;
    s->irq_level = false;
    qemu_set_irq(s->irq, 0);
    s->st_jobs = s->st_bytes = 0;
}

static const VMStateDescription vmstate_hpn_m3x3 = {
    .name = TYPE_HP_NEPTUNE_M3X3,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(r, HPNeptuneM3x3State, M_NREGS),
        VMSTATE_UINT32_ARRAY(coef, HPNeptuneM3x3State, M_NCOEF),
        VMSTATE_BOOL(busy, HPNeptuneM3x3State),
        VMSTATE_BOOL(irq_level, HPNeptuneM3x3State),
        VMSTATE_INT64(due, HPNeptuneM3x3State),
        VMSTATE_UINT32(st_jobs, HPNeptuneM3x3State),
        VMSTATE_UINT32(st_bytes, HPNeptuneM3x3State),
        VMSTATE_TIMER_PTR(timer, HPNeptuneM3x3State),
        VMSTATE_END_OF_LIST()
    }
};

static const Property hpn_m3x3_props[] = {
    DEFINE_PROP_UINT32("rate", HPNeptuneM3x3State, rate, 200000000),
};

static void hpn_m3x3_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = m3_realize;
    dc->vmsd = &vmstate_hpn_m3x3;
    device_class_set_legacy_reset(dc, m3_reset);
    device_class_set_props(dc, hpn_m3x3_props);
    dc->desc = "HP neptune 3x3 colour matrix engine (/dev/mult3x3_2)";
    dc->user_creatable = false;
}

static const TypeInfo hpn_m3x3_info = {
    .name = TYPE_HP_NEPTUNE_M3X3,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneM3x3State),
    .instance_init = m3_init,
    .class_init = hpn_m3x3_class_init,
};

static void hpn_m3x3_register_types(void)
{
    type_register_static(&hpn_m3x3_info);
}

type_init(hpn_m3x3_register_types)
