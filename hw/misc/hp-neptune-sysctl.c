/*
 * HP "neptune" SoC (Color LaserJet MFP M477) system-controller block at
 * 0xE1302000 (4 KiB): the OTP fuse macro with its power/sense/read/program
 * handshake at +0x00..+0x3f, and the serial register bus of the on-die
 * thermal sensor at +0x400..+0x40f. Every other word is plain storage (the
 * machine's MMIO logger echoed it before this model existed).
 *
 * Registers are 32-bit, big-endian as the BE8 firmware sees
 * them. V = seen in code, I = inferred.
 *
 * OTP / fuse macro
 *  +0x00 TRIM0  RW  bits 2:0 = speed bin.
 *                   Storage, reset 0 (= no adjustment).
 *  +0x04 TRIM1  RW  bits 19:15 = leakage class ("lcurrent", V). Storage,
 *                   reset 0.
 *  +0x14 CTRL   RW  bit 0 PWR: OTP supply on (power-up sets it, power-down
 *                   clears it, V). bit 1 CLK: manual clock, pulsed 1-0 while
 *                   waiting. bit 2 PROG
 *                   strobe, bit 3 READ strobe (V). bits 8:4 word address
 *                   (word 0x1f/0x1e/0x1d = fuse addresses 0x3e7/0x3c7/0x3a7
 *                   >> 5, V). bit 9 set before every access (V; enable, I).
 *                   bit 11 selects word 32 (address field 0, V). bit 12 =
 *                   program argument. bits 18:16
 *                   = 3 before every access (V; mode, I). bit 22 cleared at
 *                   power-down (V; meaning unknown).
 *  +0x18 PDATA  RW  data to program (V).
 *  +0x1c RDATA  R   word latched by the last READ strobe (V).
 *  +0x20 STATUS R   bit 22 READY: 4-phase handshake with the strobes. It
 *                   drops while READ or PROG is high and rises again after
 *                   the strobe is released.
 *                   Reads
 *                   and programs complete at once here, so READY is simply
 *                   !(READ | PROG).
 *                   bits 29:27 SENSE: nonzero once the OTP supply is up
 *                   (power-up waits for any of them, then for READY with
 *                   clock pulses; power-down waits for all three to read 0,
 *                   V). Here all three follow PWR at once (I: three
 *                   power-good/sense flags).
 *                   bits 1, 2, 3, 8, 12: fuse-derived straps (property
 *                   "straps", default
 *                   bit 12 only).
 *  READ  (V): mode 3, enable, address, READ=1, wait !READY, READ=0, wait
 *        READY, read RDATA. Works with the supply off (stage 2 reads words
 *        0x1f, 0x1e, 0x1d at reset before any power-up).
 *  PROG  (V): mode 3, enable, address, PDATA, bit 12, PROG=1, wait !READY,
 *        PROG=0, bit 12=0, wait READY. Burns PDATA's 1 bits into the word
 *        (OTP: bits only ever go 1) when PWR is on; ignored otherwise.
 *        Word 32 is never programmed.
 *        Fuses live in RAM (and vmstate) only; the image is not changed.
 * Fuse words (properties fuse-1d, fuse-1e, fuse-1f, fuse-20; others 0):
 * word 0x1f = 0xA500008A = family 0xA5, model 1, check nibble 0xA -> chip
 * id 0xa50001 = CF379A "MFP M477fdw"; words
 * 0x1e and 0x1d read 0 as with the former rule.
 *
 * Thermal sensor bus (V)
 *  +0x400 CMD   W   bits 4:0 opcode (0x1f = write, 0x1b = read), bits 12:5
 *                   sensor register, bits 18:13 transfer length in bits
 *                   (8, 16 or 32; the driver refuses > 32). Writing it runs
 *                   the transfer.
 *  +0x404 WDATA RW  data for a write transfer.
 *  +0x408 STAT  R   0 = idle, 1 = busy, 2 = done: the driver waits up to
 *                   200 reads for STAT != 0, then up to 200 for STAT != 1
 *                   (V). Transfers complete at once here: STAT reads 2 from
 *                   the first command on (I: the transient 1 is not seen).
 *  +0x40c RDATA R   data of the last read transfer.
 * Sensor registers (V):
 *   0x98 CTRL   bit 0 = enable; written 1 by the first temperature call
 *               (then up to 0x8f tick-spaced polls for the first result).
 *   0x99 TEMP   write (any value, the driver writes 0) = start a
 *               conversion and clear DONE; read: bit 0 = out of range
 *               (driver returns -99 / 199 C), bit 1 = DONE, bits 9:2 =
 *               temperature + 95 C. The driver writes 0x99 until DONE
 *               reads 0 (<= 100 tries), then polls once per OS tick (<= 35
 *               tries) until DONE is set, and returns (bits 9:2) - 95.
 *   others      storage.
 * A conversion takes "conv-ns" of virtual time (default 500 us, I) and
 * runs only while CTRL bit 0 is set; enabling it starts one. The reading
 * is the property "temp-c" (default 25 C -> 0x1e2 with DONE).
 *
 * Not modelled: what TRIM0/TRIM1 do to clocks or voltages, the OTP's
 * real timing (power ramp, sense clocks, program pulse width), anything
 * at +0xc04.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "hw/core/sysbus.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "qom/object.h"
#include "trace.h"

#define TYPE_HP_NEPTUNE_SYSCTL "hp-neptune-sysctl"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneSysctlState, HP_NEPTUNE_SYSCTL)

#define HPN_SYSCTL_MMIO_SIZE 0x1000
#define HPN_SYSCTL_NREGS     (HPN_SYSCTL_MMIO_SIZE / 4)

/* OTP */
#define OTP_CTRL        0x14
#define OTP_PDATA       0x18
#define OTP_RDATA       0x1c
#define OTP_STATUS      0x20
#define OTP_CTRL_PWR    (1u << 0)
#define OTP_CTRL_PROG   (1u << 2)
#define OTP_CTRL_READ   (1u << 3)
#define OTP_CTRL_WORD32 (1u << 11)
#define OTP_ST_READY    (1u << 22)
#define OTP_ST_SENSE    (7u << 27)
#define OTP_ST_STRAPS   0x0000110eu   /* bits a fuse strap may occupy */
#define OTP_NWORDS      33

/* thermal sensor bus */
#define TS_CMD          0x400
#define TS_WDATA        0x404
#define TS_STAT         0x408
#define TS_RDATA        0x40c
#define TS_OP_WRITE     0x1f
#define TS_OP_READ      0x1b
#define TS_STAT_DONE    2
#define TS_REG_CTRL     0x98
#define TS_REG_TEMP     0x99
#define TS_TEMP_OFFSET  95
#define TS_TEMP_OOR     (1u << 0)
#define TS_TEMP_DONE    (1u << 1)

struct HPNeptuneSysctlState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    QEMUTimer *conv_timer;

    /* properties */
    uint32_t fuse_1d, fuse_1e, fuse_1f, fuse_20;
    uint32_t straps;
    int32_t temp_c;
    uint32_t conv_ns;

    /* state */
    uint32_t regs[HPN_SYSCTL_NREGS];    /* storage for plain words */
    uint32_t fuse[OTP_NWORDS];
    uint32_t otp_ctrl;
    uint32_t otp_pdata;
    uint32_t otp_rdata;
    uint32_t ts_cmd;
    uint32_t ts_wdata;
    uint32_t ts_stat;
    uint32_t ts_rdata;
    uint32_t ts_reg[256];
    bool ts_converting;
};

static uint32_t hpn_otp_status(HPNeptuneSysctlState *s)
{
    uint32_t v = s->straps & OTP_ST_STRAPS;

    if (!(s->otp_ctrl & (OTP_CTRL_READ | OTP_CTRL_PROG))) {
        v |= OTP_ST_READY;
    }
    if (s->otp_ctrl & OTP_CTRL_PWR) {
        v |= OTP_ST_SENSE;
    }
    return v;
}

static unsigned hpn_otp_word(uint32_t ctrl)
{
    return (ctrl & OTP_CTRL_WORD32) ? 32 : (ctrl >> 4) & 0x1f;
}

static void hpn_otp_ctrl_write(HPNeptuneSysctlState *s, uint32_t v)
{
    uint32_t rise = v & ~s->otp_ctrl;
    unsigned w = hpn_otp_word(v);

    if ((v ^ s->otp_ctrl) & OTP_CTRL_PWR) {
        trace_hpn_sysctl_otp_power(v & OTP_CTRL_PWR);
    }
    s->otp_ctrl = v;
    if (rise & OTP_CTRL_READ) {
        s->otp_rdata = s->fuse[w];
        trace_hpn_sysctl_otp_read(w, s->otp_rdata);
    }
    if (rise & OTP_CTRL_PROG) {
        if (!(v & OTP_CTRL_PWR)) {
            qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-sysctl: OTP program "
                          "of word 0x%x with the supply off ignored\n", w);
        } else {
            s->fuse[w] |= s->otp_pdata;
            trace_hpn_sysctl_otp_program(w, s->otp_pdata, s->fuse[w]);
        }
    }
}

/* ---- thermal sensor ---- */

static uint32_t hpn_ts_reading(HPNeptuneSysctlState *s)
{
    int32_t code = s->temp_c + TS_TEMP_OFFSET;
    uint32_t v = 0;

    if (code < 0) {
        code = 0;
        v |= TS_TEMP_OOR;
    } else if (code > 0xff) {
        code = 0xff;
        v |= TS_TEMP_OOR;
    }
    return v | (uint32_t)code << 2;
}

static void hpn_ts_start(HPNeptuneSysctlState *s)
{
    s->ts_reg[TS_REG_TEMP] &= ~TS_TEMP_DONE;
    if (s->ts_reg[TS_REG_CTRL] & 1) {
        s->ts_converting = true;
        timer_mod(s->conv_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + s->conv_ns);
    } else {
        s->ts_converting = false;
        timer_del(s->conv_timer);
    }
}

static void hpn_ts_conv_done(void *opaque)
{
    HPNeptuneSysctlState *s = opaque;

    if (!s->ts_converting) {
        return;
    }
    s->ts_converting = false;
    s->ts_reg[TS_REG_TEMP] = hpn_ts_reading(s) | TS_TEMP_DONE;
    trace_hpn_sysctl_ts_conv(s->temp_c, s->ts_reg[TS_REG_TEMP]);
}

static void hpn_ts_cmd(HPNeptuneSysctlState *s, uint32_t cmd)
{
    unsigned op = cmd & 0x1f;
    unsigned reg = (cmd >> 5) & 0xff;
    unsigned bits = (cmd >> 13) & 0x3f;
    uint32_t mask = bits >= 32 ? 0xffffffffu : (1u << bits) - 1;

    s->ts_cmd = cmd;
    s->ts_stat = TS_STAT_DONE;
    switch (op) {
    case TS_OP_WRITE:
        trace_hpn_sysctl_ts_write(reg, s->ts_wdata & mask);
        if (reg == TS_REG_TEMP) {
            hpn_ts_start(s);
        } else {
            uint32_t old = s->ts_reg[reg];

            s->ts_reg[reg] = s->ts_wdata & mask;
            if (reg == TS_REG_CTRL && (s->ts_reg[reg] & ~old & 1)) {
                hpn_ts_start(s);
            } else if (reg == TS_REG_CTRL && !(s->ts_reg[reg] & 1)) {
                s->ts_converting = false;
                timer_del(s->conv_timer);
            }
        }
        break;
    case TS_OP_READ:
        s->ts_rdata = s->ts_reg[reg] & mask;
        trace_hpn_sysctl_ts_read(reg, s->ts_rdata);
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "hp-neptune-sysctl: sensor bus opcode "
                      "0x%x (cmd 0x%x)\n", op, cmd);
        break;
    }
}

/* ---- MMIO ---- */

static uint64_t hpn_sysctl_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneSysctlState *s = opaque;
    uint32_t v;

    switch (off) {
    case OTP_CTRL:
        v = s->otp_ctrl;
        break;
    case OTP_PDATA:
        v = s->otp_pdata;
        break;
    case OTP_RDATA:
        v = s->otp_rdata;
        break;
    case OTP_STATUS:
        v = hpn_otp_status(s);
        break;
    case TS_CMD:
        v = s->ts_cmd;
        break;
    case TS_WDATA:
        v = s->ts_wdata;
        break;
    case TS_STAT:
        v = s->ts_stat;
        break;
    case TS_RDATA:
        v = s->ts_rdata;
        break;
    default:
        v = s->regs[off >> 2];
        break;
    }
    return v;
}

static void hpn_sysctl_write(void *opaque, hwaddr off, uint64_t val,
                             unsigned size)
{
    HPNeptuneSysctlState *s = opaque;
    uint32_t v = val;

    switch (off) {
    case OTP_CTRL:
        hpn_otp_ctrl_write(s, v);
        break;
    case OTP_PDATA:
        s->otp_pdata = v;
        break;
    case OTP_RDATA:
    case OTP_STATUS:
    case TS_STAT:
    case TS_RDATA:
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-sysctl: write to "
                      "read-only +0x%" HWADDR_PRIx " = 0x%x\n", off, v);
        break;
    case TS_CMD:
        hpn_ts_cmd(s, v);
        break;
    case TS_WDATA:
        s->ts_wdata = v;
        break;
    default:
        s->regs[off >> 2] = v;
        break;
    }
}

static const MemoryRegionOps hpn_sysctl_ops = {
    .read = hpn_sysctl_read,
    .write = hpn_sysctl_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_sysctl_reset(DeviceState *dev)
{
    HPNeptuneSysctlState *s = HP_NEPTUNE_SYSCTL(dev);

    memset(s->regs, 0, sizeof(s->regs));
    memset(s->fuse, 0, sizeof(s->fuse));
    s->fuse[0x1d] = s->fuse_1d;
    s->fuse[0x1e] = s->fuse_1e;
    s->fuse[0x1f] = s->fuse_1f;
    s->fuse[0x20] = s->fuse_20;
    s->otp_ctrl = s->otp_pdata = s->otp_rdata = 0;
    s->ts_cmd = s->ts_wdata = s->ts_stat = s->ts_rdata = 0;
    memset(s->ts_reg, 0, sizeof(s->ts_reg));
    s->ts_converting = false;
    timer_del(s->conv_timer);
}

static void hpn_sysctl_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneSysctlState *s = HP_NEPTUNE_SYSCTL(dev);

    s->conv_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_ts_conv_done, s);
}

static void hpn_sysctl_init(Object *obj)
{
    HPNeptuneSysctlState *s = HP_NEPTUNE_SYSCTL(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_sysctl_ops, s,
                          TYPE_HP_NEPTUNE_SYSCTL, HPN_SYSCTL_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
}

static const VMStateDescription vmstate_hpn_sysctl = {
    .name = TYPE_HP_NEPTUNE_SYSCTL,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, HPNeptuneSysctlState, HPN_SYSCTL_NREGS),
        VMSTATE_UINT32_ARRAY(fuse, HPNeptuneSysctlState, OTP_NWORDS),
        VMSTATE_UINT32(otp_ctrl, HPNeptuneSysctlState),
        VMSTATE_UINT32(otp_pdata, HPNeptuneSysctlState),
        VMSTATE_UINT32(otp_rdata, HPNeptuneSysctlState),
        VMSTATE_UINT32(ts_cmd, HPNeptuneSysctlState),
        VMSTATE_UINT32(ts_wdata, HPNeptuneSysctlState),
        VMSTATE_UINT32(ts_stat, HPNeptuneSysctlState),
        VMSTATE_UINT32(ts_rdata, HPNeptuneSysctlState),
        VMSTATE_UINT32_ARRAY(ts_reg, HPNeptuneSysctlState, 256),
        VMSTATE_BOOL(ts_converting, HPNeptuneSysctlState),
        VMSTATE_TIMER_PTR(conv_timer, HPNeptuneSysctlState),
        VMSTATE_END_OF_LIST()
    },
};

static const Property hpn_sysctl_props[] = {
    DEFINE_PROP_UINT32("fuse-1d", HPNeptuneSysctlState, fuse_1d, 0),
    DEFINE_PROP_UINT32("fuse-1e", HPNeptuneSysctlState, fuse_1e, 0),
    DEFINE_PROP_UINT32("fuse-1f", HPNeptuneSysctlState, fuse_1f, 0xA500008A),
    DEFINE_PROP_UINT32("fuse-20", HPNeptuneSysctlState, fuse_20, 0),
    DEFINE_PROP_UINT32("straps", HPNeptuneSysctlState, straps, 0x00001000),
    DEFINE_PROP_INT32("temp-c", HPNeptuneSysctlState, temp_c, 25),
    DEFINE_PROP_UINT32("conv-ns", HPNeptuneSysctlState, conv_ns, 500000),
};

static void hpn_sysctl_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = hpn_sysctl_realize;
    device_class_set_legacy_reset(dc, hpn_sysctl_reset);
    device_class_set_props(dc, hpn_sysctl_props);
    dc->vmsd = &vmstate_hpn_sysctl;
    dc->desc = "HP neptune system controller: OTP fuses, thermal sensor";
}

static const TypeInfo hpn_sysctl_info = {
    .name = TYPE_HP_NEPTUNE_SYSCTL,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneSysctlState),
    .instance_init = hpn_sysctl_init,
    .class_init = hpn_sysctl_class_init,
};

static void hpn_sysctl_register_types(void)
{
    type_register_static(&hpn_sysctl_info);
}

type_init(hpn_sysctl_register_types)
