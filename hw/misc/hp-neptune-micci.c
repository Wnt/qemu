/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the MICCI2 serial register
 * bus and the chips on it, at register level.
 * V = known from the firmware or in a
 * run, I = inferred.
 *
 * ---- Controller (TYPE_HP_NEPTUNE_MICCI2) --------------------------------
 * Two channels: ch0 at 0xE2402400 (BSP device 0x84, IRQ source 0xa2 =
 * line 47 on board 0xf), ch1 at 0xE2402800 (device 0x85, source 0xa3 =
 * line 48).
 * Stage 2 drives the same block in polling mode.
 * Every access is a 32-bit word.
 * Big-endian as the BE8 guest
 * sees it. Per channel (offsets from the channel base):
 *  +0x04  control. 0x24000000 at init (V). Bit 29 = reset busy: reads 0.
 *         Bit 13 is set by the driver
 *         when +0xBA bit 1 is seen (V; FIFO/error recovery, I). Storage.
 *  +0x08, +0x0C, +0xF0  clock/timing from BSP config (V). Storage; the
 *         transfer time is the property xfer-ns, not derived from them.
 *  +0x14..+0x9E  DMA/FIFO descriptors and 16 slot registers (audio
 *         streaming). Storage, not modelled.
 *  +0xB8  bits 15:0 interrupt enable, bits 31:16 status (read-only here).
 *         Status bit 6 = transfer done (V: the driver enables bit 6 before
 *         an interrupt-mode command, the ISR gives the semaphore on it).
 *         Status bits 7..9 = DMA channel events (V: ISR callbacks), bits
 *         0..4 errors (V: stage 2 checks 0xE24028B8 bits 16..20), bit 1
 *         = FIFO error (V: triggers control bit 13): never set here.
 *  +0xBC  bits 31:16 interrupt acknowledge, write 1 to clear (V: ISR writes
 *         the handled bits to +0xBE; stage 2 writes 0xffffffff). Bits 15:0
 *         storage.
 *  +0xC8  bits 15:0 command: addr<<13 | reg<<6 | read<<5 | cs<<4 | 0xF (V:
 *         the firmware builds ((cs&1)|2|(reg|addr<<7)<<2)<<4|0xF). Writing
 *         a command with low nibble 0xF starts a transfer. Reads back as
 *         written.
 *  +0xCC  bits 15:0 data: written before a write command, the result of a
 *         read command (V). Bit 31 = busy (V).
 *         Bits 30:16 read 0.
 * A transfer takes xfer-ns of virtual time (default 2000 ns, I: a 32-bit
 * frame at ~16 MHz serial clock): busy is set at the command write, and at
 * the end the chip at (channel, cs, addr) is read or written, busy clears,
 * status bit 6 sets and the channel's IRQ is raised if enabled (level,
 * enable & status). xfer-ns=0 completes inside the command write. No chip
 * at that place: reads give 0, writes are dropped, the transfer completes
 * (I) and stat-nodev counts it.
 * Without this model the catch-all logger echoed writes: each of the
 * driver's interrupt-mode transfers waited out its 200 M-instruction
 * semaphore timeout (200 ms of virtual time), device 5 read 0xACDC.
 *
 * Chips:
 *   0 = (0,0,3) Bolt AFE side 1, 1 = (0,1,3) Bolt AFE side 2,
 *   2 = (1,1,3), 3 = (0,1,2), 4 = (0,0,2) (no client seen: absent here),
 *   5 = (1,0,3) the companion chip "device 5".
 *
 * ---- Device 5 (TYPE_HP_NEPTUNE_DEV5), channel 1, cs 0, addr 3 -----------
 * 128 x 16-bit registers, storage unless listed. Clients (V): /dev/rtc,
 *
 * boot config the firmware,
 * audio amp,
 * scanner motor set-up the firmware,
 * stage 2's GPIO/jumper code.
 *  0x00  chip id, read-only, 0x8016 (property chip-id). The RTC accepts
 *        0x8015..0x8016 (V: id - 0x8015 < 2); the scanner servo set-up
 *        retries 10 times for exactly 0x8016 (V, postcode 0x1af81401).
 *  0x0C  control: 0x8000 written by boot config and motor set-up; bit 7 =
 *        audio amplifier shutdown (V).
 *        Storage; bit-7 edges are counted
 *        (stat-amp-on) and traced.
 *  0x0F  status: bits 4:3 = 0b10 = motor supply good (V: the firmware
 *        polls (v & 0x18) == 0x10 up to 370 times, 1 s apart (sleep
 *        ms_to_ticks(1000), holding the servo semaphore obj+0xd4), before
 *        every servo move the firmware; I: meaning). Reads 0x0010 with
 *        property motor-supply=on, else
 *        0x0000. With the
 *        supply "good" the servo driver starts moves
 *        and arms the scan_util motor watchdog.
 *        The moves themselves are made by
 *        hp-neptune-scanmotor: with
 *        the supply on, the 11 boot home moves finish in about 6 s of
 *        virtual time and the watchdog never fires (V). Off: each move gives
 *        up after 370 s of virtual time (postcode 0x1af81703) and only then
 *        releases the servo semaphore that sysapp's reboot tail waits for:
 * a reset requested during a check waits for its
 *        end. The boot home sequence retries 11 moves, then
 *        stops. Default off: after the home moves the scanner task polls
 *        self-clearing bits of the scan pixel-control block at 0xE2800000,
 * which needs MMIO rules or a model.
 *  0x04  motor watchdog kick: 4 written every PWM updates; bit 0
 *        = tripped (V). Storage.
 *  0x05  motor watchdog config: 0x4007, | 0x8000 = enabled (V). Storage;
 *        the watchdog itself is not modelled (the firmware's software timer
 *        is what asserts).
 *  0x1C  boot config: 0x8001 / 0x8005 (V, config key 0x101ea). Storage.
 *  0x40, 0x46, 0x52..0x54, 0x5C  motor driver set-up (V).
 *        Storage (H-bridge / PWM enables, I).
 *  0x41, 0x45  motor bridges, ADF (0x41) and flatbed (0x45): 0x1000 /
 *        0x2000 = direction, bits 11:0 = duty (PWM >> 3), 0 = off (V).
 *        Storage; each write is passed to the
 *        linked mechanism (hpn_scanmotor_drive), as 0 while 0x0F reports
 *        no supply.
 *  0x4F  amplifier config (0x81 at audio init, V). Storage.
 *  0x50  amplifier volume (0x1f idle, 0x8f playing, V). Storage, traced.
 *  0x55  stage-2 straps: bit 7 = debug jumper, active low (V: REPORT
 *        section 14, spec section 2). Reads 0x0080 (jumper absent, as on a
 *        production unit) unless property debug-jumper=on (bit 7 = 0).
 *        Never on by default.
 *  0x60  RTC control: bits 15:14 cleared by the driver after each read, bit
 *        14 pulsed after an oscillator fault (V). Storage.
 *  0x61  RTC commit: writing 0xACDC loads 0x62..0x68 into the clock (V).
 *  0x62..0x68  RTC time, BCD: seconds, minutes, hour (bits 5:0; bit 7 =
 *        century 21xx, bit 6 = century enable), weekday 1..7 (Sunday = 1),
 *        date, month, year (V). A read of
 *        0x62 latches the running time; 0x63..0x68 read the latch. Writes
 *        are staged until the commit. The weekday must be right, or
 *        the firmware resets the clock to 2000-01-01 (BE).
 *  0x72  RTC fault: bit 1 = oscillator failed (I), bit 0 = acknowledge (V).
 *        Reads 0 (the clock runs).
 *  0x73  0x2000 written at RTC init (V). Storage.
 * The clock is virtual time only: t = time-s (seconds since 2000-01-01,
 * default 0) + virtual ns since realize; never host time. Persistence
 * (for scripts): QOM time-ns (read) and regs-now (read: 0x60..0x73 as 80
 * hex digits); restore with -global hp-neptune-dev5.time-s=S and
 * -global hp-neptune-dev5.regs=HEX.
 *
 * ---- Bolt AFE (TYPE_HP_NEPTUNE_BOLT), channel 0, cs 0 / 1, addr 3 -------
 * Register names from the firmware's own table at
 * main ({name pointer, register} pairs, V), e.g. 0x00 CHIP_ID,
 * 0x01 IC_SUPER_STATUS, 0x03 FORCE_RESET, 0x09 OSC_TRAINING, 0x0F
 * PT_LOCKOUT, 0x2F VLED_CP, 0x30 ILLUM_STATUS, 0x32/0x36/0x3A
 * LED_STATE1..3_CNTL, 0x33/0x37/0x3B ..._ON, 0x34/0x38/0x3C ..._OFF,
 * 0x50 GPIO_CFG, 0x52 RES_SEL, 0x60 ANALOG_CFG, 0x61..0x63 CH1..3_PGA,
 * 0x7D IC_REVISION. 128 x 16 bit, storage unless listed:
 *  0x00  CHIP_ID, read-only 0x800D (V).
 *  0x03  FORCE_RESET: 0x279A (V) returns every register to its reset value
 *        (I; the firmware rewrites all it uses afterwards).
 *  0x09  OSC_TRAINING: bit 13 = locked, read-only (V).
 *        It
 *        reads 1 from lock-ns (default 100 us) after the last write.
 *  0x0F  PT_LOCKOUT: bit 7 reads 1 (V).
 *  0x52  RES_SEL: bit 8 = start/busy, reads 0 (V).
 * Calibration (V):
 * LED_STATEn_CNTL bits 8:0 = LED drive per colour (the 9-bit "LED
 * voltage"), _ON/_OFF = exposure window per colour, CHn_PGA = analog
 * (dark) offset bits 15:8 | PGA gain bits 7:0 (V),
 * VLED_CP = LED
 * supply. They store what is written and are shown by QOM "calibration";
 * the scan pipe's sensor model (hp-neptune-scanpipe.c) reads them through
 * "regs-now". Not modelled: the pixel/LVDS data path, test patterns,
 * sleep modes.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qapi/qapi-builtin-type-infos.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "hw/misc/hp-neptune-micci.h"
#include "hw/misc/hp-neptune-scanmotor.h"
#include "trace.h"

/* ======================================================================= */
/* Controller                                                              */
/* ======================================================================= */

#define MC_CTRL     (0x04 / 4)
#define MC_IRQ      (0xB8 / 4)      /* 15:0 enable, 31:16 status */
#define MC_ACK      (0xBC / 4)      /* 31:16 W1C */
#define MC_CMD      (0xC8 / 4)
#define MC_DATA     (0xCC / 4)
#define MC_DONE     0x40u
#define MC_BUSY     0x80000000u
#define MC_RESET_BUSY 0x20000000u

#define CMD_CS(c)   (((c) >> 4) & 1)
#define CMD_RD(c)   (((c) >> 5) & 1)
#define CMD_REG(c)  (((c) >> 6) & 0x7f)
#define CMD_ADDR(c) (((c) >> 13) & 7)

void hpn_micci2_attach(HPNeptuneMicci2State *s, HPNeptuneMicciDev *d)
{
    assert(s->ndevs < HPN_MICCI2_MAX_DEVS);
    s->devs[s->ndevs++] = d;
}

static HPNeptuneMicciDev *hpn_micci2_find(HPNeptuneMicci2State *s, int ch,
                                          uint16_t cmd)
{
    for (int i = 0; i < s->ndevs; i++) {
        HPNeptuneMicciDev *d = s->devs[i];

        if (d->channel == ch && d->cs == CMD_CS(cmd) &&
            d->addr == CMD_ADDR(cmd)) {
            return d;
        }
    }
    return NULL;
}

static void hpn_micci2_update(HPNeptuneMicci2State *s, int ch)
{
    uint32_t w = s->regs[ch][MC_IRQ];

    qemu_set_irq(s->irq[ch], !!(w & (w >> 16) & 0xffff));
}

static void hpn_micci2_complete(HPNeptuneMicci2State *s, int ch)
{
    uint16_t cmd = s->pend_cmd[ch];
    HPNeptuneMicciDev *d = hpn_micci2_find(s, ch, cmd);
    HPNeptuneMicciDevClass *dc = d ? HP_NEPTUNE_MICCI_DEV_GET_CLASS(d) : NULL;
    uint16_t v;

    if (!d) {
        s->st_nodev++;
    }
    if (CMD_RD(cmd)) {
        v = d ? dc->read(d, CMD_REG(cmd)) : 0;
        s->regs[ch][MC_DATA] = v;
    } else {
        v = s->pend_data[ch];
        if (d) {
            dc->write(d, CMD_REG(cmd), v);
        }
    }
    trace_hpn_micci2_xfer(ch, CMD_CS(cmd), CMD_ADDR(cmd), CMD_REG(cmd),
                          CMD_RD(cmd), v, d != NULL);
    s->busy[ch] = false;
    s->st_xfers[ch]++;
    s->regs[ch][MC_IRQ] |= MC_DONE << 16;
    if (s->regs[ch][MC_IRQ] & MC_DONE) {
        s->st_irqs++;
    }
    hpn_micci2_update(s, ch);
}

static void hpn_micci2_timer(void *opaque)
{
    HPNeptuneMicci2State *s = opaque;

    /* both channels share this callback; finish whichever is due */
    for (int ch = 0; ch < HPN_MICCI2_NCH; ch++) {
        if (s->busy[ch] && !timer_pending(s->timer[ch])) {
            hpn_micci2_complete(s, ch);
        }
    }
}

static void hpn_micci2_start(HPNeptuneMicci2State *s, int ch, uint16_t cmd)
{
    if (s->busy[ch]) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-micci2: ch%d command "
                      "0x%04x while busy (dropped)\n", ch, cmd);
        return;
    }
    s->pend_cmd[ch] = cmd;
    s->pend_data[ch] = s->regs[ch][MC_DATA] & 0xffff;
    if (s->regs[ch][MC_IRQ] & MC_DONE) {
        s->st_irq_xfers++;
    } else {
        s->st_polled_xfers++;
    }
    s->busy[ch] = true;
    if (!s->xfer_ns) {
        hpn_micci2_complete(s, ch);
        return;
    }
    timer_mod(s->timer[ch],
              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + s->xfer_ns);
}

static uint64_t hpn_micci2_read(HPNeptuneMicci2State *s, int ch, hwaddr off)
{
    unsigned i = off >> 2;
    uint32_t v = s->regs[ch][i];

    switch (i) {
    case MC_CTRL:
        v &= ~MC_RESET_BUSY;
        break;
    case MC_DATA:
        v &= 0xffff;
        if (s->busy[ch]) {
            v |= MC_BUSY;
            s->st_busy_polls++;
        }
        break;
    }
    return v;
}

static void hpn_micci2_write(HPNeptuneMicci2State *s, int ch, hwaddr off,
                             uint32_t v)
{
    unsigned i = off >> 2;

    switch (i) {
    case MC_IRQ:                /* enable (low); status (high) read-only */
        s->regs[ch][i] = (s->regs[ch][i] & 0xffff0000u) | (v & 0xffff);
        hpn_micci2_update(s, ch);
        break;
    case MC_ACK:                /* high half: W1C of the status */
        s->regs[ch][MC_IRQ] &= ~(v & 0xffff0000u);
        s->regs[ch][i] = v & 0xffff;
        hpn_micci2_update(s, ch);
        break;
    case MC_CMD:
        s->regs[ch][i] = v;
        if ((v & 0xf) == 0xf) {
            hpn_micci2_start(s, ch, v & 0xffff);
        }
        break;
    case MC_DATA:
        s->regs[ch][i] = v & 0xffff;
        break;
    default:
        if (i >= 0x14 / 4 && i < 0xa0 / 4 && v) {
            qemu_log_mask(LOG_UNIMP, "hp-neptune-micci2: ch%d DMA/slot "
                          "+0x%02x = 0x%x (not modelled)\n", ch,
                          (unsigned)off, v);
        }
        s->regs[ch][i] = v;
        break;
    }
}

static uint64_t hpn_micci2_ch0_read(void *opaque, hwaddr off, unsigned size)
{
    return hpn_micci2_read(opaque, 0, off);
}

static uint64_t hpn_micci2_ch1_read(void *opaque, hwaddr off, unsigned size)
{
    return hpn_micci2_read(opaque, 1, off);
}

static void hpn_micci2_ch0_write(void *opaque, hwaddr off, uint64_t v,
                                 unsigned size)
{
    hpn_micci2_write(opaque, 0, off, v);
}

static void hpn_micci2_ch1_write(void *opaque, hwaddr off, uint64_t v,
                                 unsigned size)
{
    hpn_micci2_write(opaque, 1, off, v);
}

static const MemoryRegionOps hpn_micci2_ops[HPN_MICCI2_NCH] = {
    {
        .read = hpn_micci2_ch0_read,
        .write = hpn_micci2_ch0_write,
        .endianness = DEVICE_BIG_ENDIAN,
        .valid = { .min_access_size = 4, .max_access_size = 4 },
        .impl = { .min_access_size = 4, .max_access_size = 4 },
    }, {
        .read = hpn_micci2_ch1_read,
        .write = hpn_micci2_ch1_write,
        .endianness = DEVICE_BIG_ENDIAN,
        .valid = { .min_access_size = 4, .max_access_size = 4 },
        .impl = { .min_access_size = 4, .max_access_size = 4 },
    },
};

static void hpn_micci2_init(Object *obj)
{
    HPNeptuneMicci2State *s = HP_NEPTUNE_MICCI2(obj);
    static const char *const names[HPN_MICCI2_NCH] = {
        "hp-neptune-micci2.ch0", "hp-neptune-micci2.ch1"
    };

    for (int ch = 0; ch < HPN_MICCI2_NCH; ch++) {
        memory_region_init_io(&s->iomem[ch], obj, &hpn_micci2_ops[ch], s,
                              names[ch], HPN_MICCI2_CH_SIZE);
        sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem[ch]);
        sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq[ch]);
    }
    object_property_add_uint32_ptr(obj, "stat-xfers-ch0", &s->st_xfers[0],
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-xfers-ch1", &s->st_xfers[1],
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-irq-xfers", &s->st_irq_xfers,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-polled-xfers",
                                   &s->st_polled_xfers, OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-nodev", &s->st_nodev,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-busy-polls",
                                   &s->st_busy_polls, OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-irqs", &s->st_irqs,
                                   OBJ_PROP_FLAG_READ);
}

static void hpn_micci2_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneMicci2State *s = HP_NEPTUNE_MICCI2(dev);

    for (int ch = 0; ch < HPN_MICCI2_NCH; ch++) {
        s->timer[ch] = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_micci2_timer, s);
    }
}

static void hpn_micci2_reset(DeviceState *dev)
{
    HPNeptuneMicci2State *s = HP_NEPTUNE_MICCI2(dev);

    for (int ch = 0; ch < HPN_MICCI2_NCH; ch++) {
        timer_del(s->timer[ch]);
        memset(s->regs[ch], 0, sizeof(s->regs[ch]));
        s->busy[ch] = false;
        s->pend_cmd[ch] = 0;
        s->pend_data[ch] = 0;
        s->st_xfers[ch] = 0;
    }
    s->st_irq_xfers = s->st_polled_xfers = s->st_nodev = 0;
    s->st_busy_polls = s->st_irqs = 0;
    /* the chips hang off no qbus: reset them with the controller */
    for (int i = 0; i < s->ndevs; i++) {
        HP_NEPTUNE_MICCI_DEV_GET_CLASS(s->devs[i])->reset(s->devs[i]);
    }
}

static const VMStateDescription vmstate_hpn_micci2 = {
    .name = TYPE_HP_NEPTUNE_MICCI2,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_2DARRAY(regs, HPNeptuneMicci2State, HPN_MICCI2_NCH,
                               HPN_MICCI2_CH_SIZE / 4),
        VMSTATE_UINT16_ARRAY(pend_cmd, HPNeptuneMicci2State, HPN_MICCI2_NCH),
        VMSTATE_UINT16_ARRAY(pend_data, HPNeptuneMicci2State,
                             HPN_MICCI2_NCH),
        VMSTATE_BOOL_ARRAY(busy, HPNeptuneMicci2State, HPN_MICCI2_NCH),
        VMSTATE_TIMER_PTR_ARRAY(timer, HPNeptuneMicci2State, HPN_MICCI2_NCH),
        VMSTATE_UINT32_ARRAY(st_xfers, HPNeptuneMicci2State, HPN_MICCI2_NCH),
        VMSTATE_UINT32(st_irq_xfers, HPNeptuneMicci2State),
        VMSTATE_UINT32(st_polled_xfers, HPNeptuneMicci2State),
        VMSTATE_UINT32(st_nodev, HPNeptuneMicci2State),
        VMSTATE_UINT32(st_busy_polls, HPNeptuneMicci2State),
        VMSTATE_UINT32(st_irqs, HPNeptuneMicci2State),
        VMSTATE_END_OF_LIST()
    }
};

static const Property hpn_micci2_props[] = {
    DEFINE_PROP_UINT32("xfer-ns", HPNeptuneMicci2State, xfer_ns, 2000),
};

static void hpn_micci2_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = hpn_micci2_realize;
    dc->vmsd = &vmstate_hpn_micci2;
    device_class_set_legacy_reset(dc, hpn_micci2_reset);
    device_class_set_props(dc, hpn_micci2_props);
    dc->desc = "HP neptune MICCI2 serial register bus (2 channels)";
}

/* ======================================================================= */
/* Chip base class                                                         */
/* ======================================================================= */

static const Property hpn_micci_dev_props[] = {
    DEFINE_PROP_UINT8("channel", HPNeptuneMicciDev, channel, 0),
    DEFINE_PROP_UINT8("cs", HPNeptuneMicciDev, cs, 0),
    DEFINE_PROP_UINT8("addr", HPNeptuneMicciDev, addr, 3),
};

static void hpn_micci_dev_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_props(dc, hpn_micci_dev_props);
    dc->user_creatable = false;
}

/* ======================================================================= */
/* Device 5: companion chip                                                */
/* ======================================================================= */

OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneDev5State, HP_NEPTUNE_DEV5)

#define D5_ID       0x00
#define D5_CTRL     0x0C
#define D5_STATUS   0x0F
#define D5_DRV_ADF  0x41        /* ADF motor bridge: direction | duty */
#define D5_DRV_FB   0x45        /* flatbed motor bridge */
#define D5_AMPCFG   0x4F
#define D5_VOLUME   0x50
#define D5_STRAPS   0x55
#define D5_RTC_CTL  0x60
#define D5_RTC_GO   0x61
#define D5_RTC_SEC  0x62
#define D5_RTC_YEAR 0x68
#define D5_RTC_FLT  0x72
#define D5_RTC_LO   0x60        /* persisted range 0x60..0x73 */
#define D5_RTC_N    20
#define D5_RTC_KEY  0xACDC
#define D5_AMP_OFF  0x0080      /* D5_CTRL bit 7 */
#define D5_JUMPER   0x0080      /* D5_STRAPS bit 7, active low */

struct HPNeptuneDev5State {
    HPNeptuneMicciDev parent_obj;

    uint16_t chip_id;           /* property */
    bool debug_jumper;          /* property: jumper fitted (bit 7 = 0) */
    bool motor_supply;          /* property: 0x0F reports supply good */
    HPNeptuneScanMotorState *mech;  /* link: the motors' mechanism */
    int64_t time_s;             /* property: clock at power-on */
    char *regs_hex;             /* property: 0x60..0x73 at power-off */

    uint16_t regs[HPN_MICCI_NREGS];
    uint16_t latch[7];          /* 0x62..0x68 latched at a 0x62 read */
    int64_t t_ns;               /* clock (ns since 2000-01-01) at anchor */
    int64_t anchor_v;           /* QEMU_CLOCK_VIRTUAL at the anchor */
    uint32_t st_amp_on;         /* amplifier enabled (0x0C bit 7 1->0) */
    uint32_t st_rtc_sets;       /* clock set by the firmware */
};

static uint8_t bcd(unsigned v)
{
    return ((v / 10) << 4) | (v % 10);
}

static unsigned unbcd(uint16_t v)
{
    return ((v >> 4) & 0xf) * 10 + (v & 0xf);
}

/* days since 2000-01-01 <-> civil date (H. Hinnant's algorithms) */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    int64_t era;
    unsigned yoe, doy, doe;

    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (unsigned)(y - era * 400);
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468 - 10957;
}

static void civil_from_days(int64_t z, int64_t *y, unsigned *m, unsigned *d)
{
    int64_t era;
    unsigned doe, yoe, doy, mp;

    z += 719468 + 10957;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (int64_t)yoe + era * 400 + (*m <= 2);
}

static int64_t dev5_now(HPNeptuneDev5State *s)
{
    return s->t_ns + (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->anchor_v);
}

static void dev5_set_clock(HPNeptuneDev5State *s, int64_t t_ns)
{
    s->t_ns = t_ns;
    s->anchor_v = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

/* clock -> registers 0x62..0x68 (r[0..6]) */
static void dev5_time_regs(HPNeptuneDev5State *s, int64_t t, uint16_t *r)
{
    int64_t secs = t >= 0 ? t / NANOSECONDS_PER_SECOND :
                   -((-t + NANOSECONDS_PER_SECOND - 1) /
                     NANOSECONDS_PER_SECOND);
    int64_t days = secs >= 0 ? secs / 86400 : -((-secs + 86399) / 86400);
    int64_t sod = secs - days * 86400, y, yy;
    unsigned m, d;

    civil_from_days(days, &y, &m, &d);
    yy = y < 2000 ? 0 : y - 2000;
    r[0] = bcd(sod % 60);
    r[1] = bcd((sod / 60) % 60);
    r[2] = bcd(sod / 3600) | ((yy / 100) & 1 ? 0x80 : 0) |
           (s->regs[0x64] & 0x40);                  /* century enable */
    r[3] = ((days + 6) % 7 + 7) % 7 + 1;            /* 2000-01-01 = Sat 7 */
    r[4] = bcd(d);
    r[5] = bcd(m);
    r[6] = bcd(yy % 100);
}

/* staged registers 0x62..0x68 -> clock */
static int64_t dev5_regs_time(const uint16_t *r)
{
    unsigned mon = unbcd(r[5] & 0x1f), day = unbcd(r[4] & 0x3f);
    int64_t y = 2000 + unbcd(r[6] & 0xff) + ((r[2] & 0x80) ? 100 : 0);
    int64_t days;

    mon = mon < 1 ? 1 : mon > 12 ? 12 : mon;
    days = days_from_civil(y, mon, 1) + (day ? day - 1 : 0);
    return (days * 86400 + unbcd(r[2] & 0x3f) * 3600 +
            unbcd(r[1] & 0x7f) * 60 + unbcd(r[0] & 0x7f)) *
           NANOSECONDS_PER_SECOND;
}

static uint16_t dev5_read(HPNeptuneMicciDev *d, unsigned reg)
{
    HPNeptuneDev5State *s = HP_NEPTUNE_DEV5(d);
    uint16_t v;

    switch (reg) {
    case D5_ID:
        v = s->chip_id;
        break;
    case D5_STATUS:
        v = s->motor_supply ? 0x0010 : 0x0000;
        break;
    case D5_STRAPS:
        v = (s->regs[reg] & ~D5_JUMPER) |
            (s->debug_jumper ? 0 : D5_JUMPER);
        break;
    case D5_RTC_FLT:
        v = s->regs[reg] & ~3;
        break;
    case D5_RTC_SEC ... D5_RTC_YEAR:
        if (reg == D5_RTC_SEC) {
            dev5_time_regs(s, dev5_now(s), s->latch);
        }
        v = s->latch[reg - D5_RTC_SEC];
        break;
    default:
        v = s->regs[reg];
        break;
    }
    trace_hpn_dev5_read(reg, v);
    return v;
}

static void dev5_write(HPNeptuneMicciDev *d, unsigned reg, uint16_t v)
{
    HPNeptuneDev5State *s = HP_NEPTUNE_DEV5(d);
    uint16_t old = s->regs[reg];

    trace_hpn_dev5_write(reg, v);
    s->regs[reg] = v;
    switch (reg) {
    case D5_CTRL:
        if ((old & D5_AMP_OFF) && !(v & D5_AMP_OFF)) {
            s->st_amp_on++;
        }
        if ((old ^ v) & D5_AMP_OFF) {
            trace_hpn_dev5_amp(!(v & D5_AMP_OFF), s->regs[D5_VOLUME]);
        }
        break;
    case D5_DRV_FB:
    case D5_DRV_ADF:
        /* without the supply the bridge output moves nothing */
        if (s->mech) {
            hpn_scanmotor_drive(s->mech, reg == D5_DRV_FB ?
                                HPN_SCANMOTOR_FB : HPN_SCANMOTOR_ADF,
                                s->motor_supply ? v : 0);
        }
        break;
    case D5_RTC_GO:
        if (v == D5_RTC_KEY) {
            dev5_set_clock(s, dev5_regs_time(&s->regs[D5_RTC_SEC]));
            s->st_rtc_sets++;
            trace_hpn_dev5_rtc_set(dev5_now(s) / NANOSECONDS_PER_SECOND);
        }
        break;
    }
}

static void dev5_reset(HPNeptuneMicciDev *d)
{
    HPNeptuneDev5State *s = HP_NEPTUNE_DEV5(d);

    /* control registers only: the battery-backed clock keeps running */
    memset(s->regs, 0, D5_RTC_LO * sizeof(s->regs[0]));
    memset(&s->regs[D5_RTC_LO + D5_RTC_N], 0,
           (HPN_MICCI_NREGS - D5_RTC_LO - D5_RTC_N) * sizeof(s->regs[0]));
    s->st_amp_on = 0;
    if (s->mech) {
        hpn_scanmotor_drive(s->mech, HPN_SCANMOTOR_FB, 0);
        hpn_scanmotor_drive(s->mech, HPN_SCANMOTOR_ADF, 0);
    }
}

static void dev5_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneDev5State *s = HP_NEPTUNE_DEV5(dev);

    memset(s->regs, 0, sizeof(s->regs));
    memset(s->latch, 0, sizeof(s->latch));
    if (s->regs_hex && *s->regs_hex) {
        if (strlen(s->regs_hex) != 4 * D5_RTC_N) {
            error_setg(errp, "hp-neptune-dev5: regs must be %d hex digits "
                       "(registers 0x60..0x73)", 4 * D5_RTC_N);
            return;
        }
        for (int i = 0; i < D5_RTC_N; i++) {
            char b[5];
            char *end;

            memcpy(b, s->regs_hex + 4 * i, 4);
            b[4] = 0;
            s->regs[D5_RTC_LO + i] = strtoul(b, &end, 16);
            if (*end) {
                error_setg(errp, "hp-neptune-dev5: bad hex in regs");
                return;
            }
        }
    }
    s->t_ns = s->time_s * NANOSECONDS_PER_SECOND;
    s->anchor_v = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static void dev5_get_time_ns(Object *obj, Visitor *v, const char *name,
                             void *opaque, Error **errp)
{
    int64_t t = dev5_now(HP_NEPTUNE_DEV5(obj));

    visit_type_int64(v, name, &t, errp);
}

static char *dev5_get_regs_now(Object *obj, Error **errp)
{
    HPNeptuneDev5State *s = HP_NEPTUNE_DEV5(obj);
    GString *g = g_string_new(NULL);
    uint16_t r[7];

    dev5_time_regs(s, dev5_now(s), r);
    for (int i = 0; i < D5_RTC_N; i++) {
        unsigned reg = D5_RTC_LO + i;
        uint16_t v = s->regs[reg];

        if (reg >= D5_RTC_SEC && reg <= D5_RTC_YEAR) {
            v = r[reg - D5_RTC_SEC];
        }
        g_string_append_printf(g, "%04x", v);
    }
    return g_string_free(g, false);
}

static void dev5_init(Object *obj)
{
    HPNeptuneDev5State *s = HP_NEPTUNE_DEV5(obj);

    object_property_add(obj, "time-ns", "int64", &int64_type_info,
                        dev5_get_time_ns, NULL,
                        NULL, NULL);
    object_property_add_str(obj, "regs-now", dev5_get_regs_now, NULL);
    object_property_add_uint32_ptr(obj, "stat-amp-on", &s->st_amp_on,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-rtc-sets", &s->st_rtc_sets,
                                   OBJ_PROP_FLAG_READ);
}

static const VMStateDescription vmstate_hpn_dev5 = {
    .name = TYPE_HP_NEPTUNE_DEV5,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT16_ARRAY(regs, HPNeptuneDev5State, HPN_MICCI_NREGS),
        VMSTATE_UINT16_ARRAY(latch, HPNeptuneDev5State, 7),
        VMSTATE_INT64(t_ns, HPNeptuneDev5State),
        VMSTATE_INT64(anchor_v, HPNeptuneDev5State),
        VMSTATE_UINT32(st_amp_on, HPNeptuneDev5State),
        VMSTATE_UINT32(st_rtc_sets, HPNeptuneDev5State),
        VMSTATE_END_OF_LIST()
    }
};

static const Property hpn_dev5_props[] = {
    DEFINE_PROP_UINT16("chip-id", HPNeptuneDev5State, chip_id, 0x8016),
    DEFINE_PROP_BOOL("debug-jumper", HPNeptuneDev5State, debug_jumper, false),
    DEFINE_PROP_BOOL("motor-supply", HPNeptuneDev5State, motor_supply, true),
    DEFINE_PROP_LINK("scanmotor", HPNeptuneDev5State, mech,
                     TYPE_HP_NEPTUNE_SCANMOTOR, HPNeptuneScanMotorState *),
    DEFINE_PROP_INT64("time-s", HPNeptuneDev5State, time_s, 0),
    DEFINE_PROP_STRING("regs", HPNeptuneDev5State, regs_hex),
};

static void hpn_dev5_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    HPNeptuneMicciDevClass *mc = HP_NEPTUNE_MICCI_DEV_CLASS(oc);

    dc->realize = dev5_realize;
    dc->vmsd = &vmstate_hpn_dev5;
    device_class_set_props(dc, hpn_dev5_props);
    dc->desc = "HP neptune MICCI2 device 5 (RTC, amp, boot config, motors)";
    mc->read = dev5_read;
    mc->write = dev5_write;
    mc->reset = dev5_reset;
}

/* ======================================================================= */
/* Bolt analog front end                                                   */
/* ======================================================================= */

OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneBoltState, HP_NEPTUNE_BOLT)

#define BOLT_CHIP_ID      0x00
#define BOLT_FORCE_RESET  0x03
#define BOLT_OSC_TRAINING 0x09
#define BOLT_PT_LOCKOUT   0x0F
#define BOLT_VLED_CP      0x2F
#define BOLT_RES_SEL      0x52
#define BOLT_CH1_PGA      0x61
#define BOLT_RESET_KEY    0x279A
#define BOLT_LOCKED       0x2000      /* OSC_TRAINING bit 13 */
#define BOLT_LOCKOUT_DONE 0x0080      /* PT_LOCKOUT bit 7 */
#define BOLT_RES_BUSY     0x0100      /* RES_SEL bit 8 */

struct HPNeptuneBoltState {
    HPNeptuneMicciDev parent_obj;

    uint16_t chip_id;           /* property */
    uint32_t lock_ns;           /* property */

    uint16_t regs[HPN_MICCI_NREGS];
    int64_t osc_written_v;      /* QEMU_CLOCK_VIRTUAL of the last 0x09 write */
    uint32_t st_writes;
    uint32_t st_resets;
};

static uint16_t bolt_read(HPNeptuneMicciDev *d, unsigned reg)
{
    HPNeptuneBoltState *s = HP_NEPTUNE_BOLT(d);
    uint16_t v = s->regs[reg];

    switch (reg) {
    case BOLT_CHIP_ID:
        v = s->chip_id;
        break;
    case BOLT_OSC_TRAINING:
        v &= ~BOLT_LOCKED;
        if (s->osc_written_v >= 0 &&
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->osc_written_v >=
            s->lock_ns) {
            v |= BOLT_LOCKED;
        }
        break;
    case BOLT_PT_LOCKOUT:
        v |= BOLT_LOCKOUT_DONE;
        break;
    case BOLT_RES_SEL:
        v &= ~BOLT_RES_BUSY;
        break;
    }
    trace_hpn_bolt_read(d->cs, reg, v);
    return v;
}

static void bolt_reset_regs(HPNeptuneBoltState *s)
{
    memset(s->regs, 0, sizeof(s->regs));
    s->osc_written_v = -1;
}

static void bolt_write(HPNeptuneMicciDev *d, unsigned reg, uint16_t v)
{
    HPNeptuneBoltState *s = HP_NEPTUNE_BOLT(d);

    trace_hpn_bolt_write(d->cs, reg, v);
    s->st_writes++;
    switch (reg) {
    case BOLT_CHIP_ID:
        return;
    case BOLT_FORCE_RESET:
        if (v == BOLT_RESET_KEY) {
            bolt_reset_regs(s);
            s->st_resets++;
            return;
        }
        break;
    case BOLT_OSC_TRAINING:
        s->osc_written_v = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        v &= ~BOLT_LOCKED;
        break;
    }
    s->regs[reg] = v;
}

static void bolt_reset(HPNeptuneMicciDev *d)
{
    HPNeptuneBoltState *s = HP_NEPTUNE_BOLT(d);

    bolt_reset_regs(s);
    s->st_writes = 0;
    s->st_resets = 0;
}

static void bolt_realize(DeviceState *dev, Error **errp)
{
    bolt_reset(HP_NEPTUNE_MICCI_DEV(dev));
}

static char *bolt_get_calibration(Object *obj, Error **errp)
{
    HPNeptuneBoltState *s = HP_NEPTUNE_BOLT(obj);
    const uint16_t *r = s->regs;
    GString *g = g_string_new(NULL);

    for (int c = 0; c < 3; c++) {
        unsigned led = 0x32 + 4 * c;
        uint16_t pga = r[BOLT_CH1_PGA + c];

        g_string_append_printf(g, "%sch%d: led_drive=%u exp_on=%u "
                               "exp_off=%u offset=%u gain=%u",
                               c ? "; " : "", c + 1, r[led] & 0x1ff,
                               r[led + 1], r[led + 2], pga >> 8, pga & 0xff);
    }
    g_string_append_printf(g, "; vled_cp=0x%04x analog_cfg=0x%04x",
                           r[BOLT_VLED_CP], r[0x60]);
    return g_string_free(g, false);
}

static char *bolt_get_regs(Object *obj, Error **errp)
{
    HPNeptuneBoltState *s = HP_NEPTUNE_BOLT(obj);
    GString *g = g_string_new(NULL);

    for (int i = 0; i < HPN_MICCI_NREGS; i++) {
        g_string_append_printf(g, "%04x", s->regs[i]);
    }
    return g_string_free(g, false);
}

static void bolt_init(Object *obj)
{
    HPNeptuneBoltState *s = HP_NEPTUNE_BOLT(obj);

    object_property_add_str(obj, "calibration", bolt_get_calibration, NULL);
    object_property_add_str(obj, "regs-now", bolt_get_regs, NULL);
    object_property_add_uint32_ptr(obj, "stat-writes", &s->st_writes,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-resets", &s->st_resets,
                                   OBJ_PROP_FLAG_READ);
}

static const VMStateDescription vmstate_hpn_bolt = {
    .name = TYPE_HP_NEPTUNE_BOLT,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT16_ARRAY(regs, HPNeptuneBoltState, HPN_MICCI_NREGS),
        VMSTATE_INT64(osc_written_v, HPNeptuneBoltState),
        VMSTATE_UINT32(st_writes, HPNeptuneBoltState),
        VMSTATE_UINT32(st_resets, HPNeptuneBoltState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property hpn_bolt_props[] = {
    DEFINE_PROP_UINT16("chip-id", HPNeptuneBoltState, chip_id, 0x800D),
    DEFINE_PROP_UINT32("lock-ns", HPNeptuneBoltState, lock_ns, 100000),
};

static void hpn_bolt_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    HPNeptuneMicciDevClass *mc = HP_NEPTUNE_MICCI_DEV_CLASS(oc);

    dc->realize = bolt_realize;
    dc->vmsd = &vmstate_hpn_bolt;
    device_class_set_props(dc, hpn_bolt_props);
    dc->desc = "HP neptune Bolt CIS analog front end (MICCI2)";
    mc->read = bolt_read;
    mc->write = bolt_write;
    mc->reset = bolt_reset;
}

static const TypeInfo hpn_micci_types[] = {
    {
        .name = TYPE_HP_NEPTUNE_MICCI2,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(HPNeptuneMicci2State),
        .instance_init = hpn_micci2_init,
        .class_init = hpn_micci2_class_init,
    }, {
        .name = TYPE_HP_NEPTUNE_MICCI_DEV,
        .parent = TYPE_DEVICE,
        .abstract = true,
        .instance_size = sizeof(HPNeptuneMicciDev),
        .class_size = sizeof(HPNeptuneMicciDevClass),
        .class_init = hpn_micci_dev_class_init,
    }, {
        .name = TYPE_HP_NEPTUNE_DEV5,
        .parent = TYPE_HP_NEPTUNE_MICCI_DEV,
        .instance_size = sizeof(HPNeptuneDev5State),
        .instance_init = dev5_init,
        .class_init = hpn_dev5_class_init,
    }, {
        .name = TYPE_HP_NEPTUNE_BOLT,
        .parent = TYPE_HP_NEPTUNE_MICCI_DEV,
        .instance_size = sizeof(HPNeptuneBoltState),
        .instance_init = bolt_init,
        .class_init = hpn_bolt_class_init,
    },
};

DEFINE_TYPES(hpn_micci_types)
