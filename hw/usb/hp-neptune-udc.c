/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * HP "neptune" SoC (Color LaserJet MFP M477) USB 2.0 device controller: the
 * printer's USB-B port. A Synopsys DesignWare USB 2.0 device controller
 * at 0xE0F00000 with HP's PHY/glue block at +0xF000.
 *
 * Layout (offsets from 0xE0F00000; V = seen in the firmware, I = inferred,
 * L = the Synopsys layout as in amd5536udc.h):
 *  +0x000 + 0x20 n  IN endpoint n (n < 16): ctl, sts, buffer size, max
 *                   packet, -, data descriptor pointer, -, confirm (L, V)
 *  +0x200 + 0x20 n  OUT endpoint n: ctl, sts, frame number, max packet /
 *                   buffer size (31:16, in words), setup descriptor pointer, data descriptor
 *                   pointer, -, confirm (L, V)
 *  +0x400 DEVCFG (V: 0x2c = RWKP | SP | PI, high speed)
 *  +0x404 DEVCTL (V: 0x3032c = BRLEN 3 | MODE (DMA) | BREN | BE | TDE | RDE)
 *  +0x408 DEVSTS (cfg / intf / alt, suspend, enum speed, frame number)
 *  +0x40c DEVINT W1C, +0x410 DEVINT mask (V: 0x30 = SOF and suspend off)
 *  +0x414 EPINT W1C (IN 0-15, OUT 16-31), +0x418 EPINT mask
 *  +0x504 + 4 k     UDC_CSR endpoint NE registers (number, dir, type,
 *                   config, interface, alt, max packet) (L, V)
 *  +0x800 / +0xc00  RX / TX FIFOs (slave mode; the firmware uses DMA mode,
 *                   accesses are logged and ignored)
 *  +0xF000 glue (PHY type 2 = BSP config 0x1010d): +0x00 PHY control (V:
 *                bits 3:0 command 5 / 0xa (4 / 0xd other PHY types), bit 4
 *                set on connect; polls bit 18 after 0xa (bit 17 after 4):
 *                PHY ready, both always read 1 here), +0x04 config (V:
 *                0x322), +0x08 status (V),
 *                +0x0c
 *                interrupt enable (V: bit 0 VBUS on, bit 1 VBUS off),
 *                +0x10 interrupt status, write 1 to clear (V),
 *                +0x24 line state (V: bits 7:6 polled in
 *                the early-suspend handler; reads 0 here); other words are
 *                storage. Glue interrupt: BSP device 0x5b, source 0x39; the
 *                core: device 0x2c,
 *                source 0x3a.
 *
 * DMA (DEVCTL MODE, RDE, TDE): packet-per-buffer descriptors (BF clear),
 * 16 bytes: status (BS 31:30 = host ready 0 / DMA busy 1 / DMA done 2 /
 * host busy 3, RX/TX status 29:28, L 27 = last in chain, byte count
 * 15:0), reserved, buffer pointer, next pointer; setup descriptor: status,
 * reserved, setup bytes 0-3, 4-7. With DEVCTL BE the descriptor words are
 * big-endian, as the BE8 firmware writes them natively. Buffers are byte
 * streams. Bus addresses are the CPU's (the RAM alias at 0x40000000).
 *
 * The bus side is transaction level and comes from a lockstep bridge:
 *
 *  - VBUS on/off sets glue status bit 9 (and the glue interrupt);
 *  - bus reset raises DEVINT UR, enumeration done (DEVINT ENUM, speed in
 *    DEVSTS) follows 100 us of virtual time later;
 *  - SET_ADDRESS, SET_CONFIGURATION and SET_INTERFACE are answered by the
 *    hardware (L): the address is taken, SET_CONFIGURATION/SET_INTERFACE
 *    update DEVSTS and raise DEVINT SC / SI; their status stage is ACKed
 *    once DEVCTL CSR_DONE was written when DEVCFG CSR_PRG is set, at once
 *    otherwise;
 *  - any other SETUP goes to the OUT EP0 setup descriptor (BS done, OUT
 *    status "setup", EPINT bit 16) and sets NAK on IN and OUT EP0;
 *  - OUT data fills host-ready descriptors of the OUT endpoint, one packet
 *    each (RXBYTES, BS done), from the endpoint's current descriptor; a
 *    descriptor with L ends the chain (the endpoint NAKs until the driver
 *    rearms it: desptr write, RRDY or CNAK); then OUT status "data" and
 *    the endpoint's EPINT bit. NAK set, or no host-ready descriptor (BNA),
 *    answers NAK;
 *  - an IN token is served from the chain armed by poll demand (ctl P):
 *    one packet per descriptor, until a short packet, the requested length
 *    or L (then TDC + EPINT). NAK set or nothing armed answers NAK and sets
 *    the IN-token status bit (sts IN) + EPINT, as the hardware reports IN
 *    tokens that found no data;
 *  - EP0 status stages with nothing armed: an OUT ZLP after an IN data
 *    stage and an IN ZLP after a hardware-handled request are ACKed by the
 *    hardware model (the driver never arms them, I).
 * Everything runs in the vCPU thread on QEMU_CLOCK_VIRTUAL: MMIO writes
 * that make an endpoint ready (CNAK, poll demand, RRDY, desptr, CSR_DONE,
 * soft connect) arm a kick exchange kick-ns later; the host's own polls
 * come at virtual times it chose. Under -icount a run is a pure function
 * of the guest and the host script. A lost peer stops QEMU with exit
 * status 9 (HPN_EXIT_USB_BRIDGE).
 *
 * Harness controls (QOM, /machine/udc; set only while the VM is stopped):
 *   poll-at  uint64 RW: arm a poll at this absolute virtual ns (0 cancels)
 *   vclock, exchanges, kicks, bytes-in, bytes-out  uint64 R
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
#include "qemu/error-report.h"
#include "system/runstate.h"
#include "exec/icount.h"
#include "chardev/char-fe.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "migration/vmstate.h"
#include "system/dma.h"
#include "hw/usb/hp-neptune-udc.h"
#include "trace.h"

#define HPN_EXIT_USB_BRIDGE     9   /* NAND 5/6, UART 7, UMAC 8 */

/* device registers */
#define R_DEVCFG        0x400
#define R_DEVCTL        0x404
#define R_DEVSTS        0x408
#define R_DEVINT        0x40c
#define R_DEVINT_MSK    0x410
#define R_EPINT         0x414
#define R_EPINT_MSK     0x418
#define R_NE0           0x500
#define R_GLUE          0xf000

#define DEVCFG_CSR_PRG  (1u << 17)
#define DEVCFG_SPD_MASK 0x3u

#define DEVCTL_RDE      (1u << 2)
#define DEVCTL_TDE      (1u << 3)
#define DEVCTL_BE       (1u << 5)
#define DEVCTL_MODE     (1u << 9)
#define DEVCTL_SD       (1u << 10)
#define DEVCTL_DEVNAK   (1u << 12)
#define DEVCTL_CSR_DONE (1u << 13)
#define DEVCTL_SRX_FLUSH (1u << 14)

#define DEVSTS_SUSP     (1u << 12)
#define DEVSTS_SPD_SHIFT 13
#define DEVSTS_SPD_FULL 1u
#define DEVSTS_SESSVLD  (1u << 17)
#define DEVSTS_TS_SHIFT 18

#define DEVINT_SC       (1u << 0)
#define DEVINT_SI       (1u << 1)
#define DEVINT_UR       (1u << 3)
#define DEVINT_US       (1u << 4)
#define DEVINT_ENUM     (1u << 6)
#define DEVINT_ALL      0xffu

#define EPCTL_S         (1u << 0)
#define EPCTL_F         (1u << 1)
#define EPCTL_SN        (1u << 2)
#define EPCTL_P         (1u << 3)
#define EPCTL_NAK       (1u << 6)
#define EPCTL_SNAK      (1u << 7)
#define EPCTL_CNAK      (1u << 8)
#define EPCTL_RRDY      (1u << 9)
#define EPCTL_SELFCLR   (EPCTL_F | EPCTL_P | EPCTL_SNAK | EPCTL_CNAK)

#define EPSTS_OUT_DATA  (1u << 4)
#define EPSTS_OUT_SETUP (2u << 4)
#define EPSTS_IN        (1u << 6)
#define EPSTS_BNA       (1u << 7)
#define EPSTS_HE        (1u << 9)
#define EPSTS_TDC       (1u << 10)
#define EPSTS_RXSZ_SHIFT 11
#define EPSTS_RXSZ_MASK 0x007ff800u
#define EPSTS_W1C       (0x30u | EPSTS_IN | EPSTS_BNA | EPSTS_HE | EPSTS_TDC | \
                         (1u << 8) | (1u << 23) | (1u << 24) | (1u << 25) | \
                         (1u << 27))

#define DS_BS_SHIFT     30
#define DS_BS_MASK      (3u << 30)
#define BS_HOST_READY   0u
#define BS_DMA_DONE     2u
#define DS_L            (1u << 27)
#define DS_COUNT        0xffffu

#define GLUE_PHY        0       /* word index: +0x00 */
#define GLUE_STATUS     2       /* +0x08 */
#define GLUE_INTEN      3       /* +0x0c: bit 0 VBUS on, bit 1 VBUS off */
#define GLUE_INTST      4       /* +0x10: W1C, same bits */
#define GLUE_PHY_READY  0x00060000u
#define GLUE_VBUS       (1u << 9)
#define GLUE_INT_ON     1u
#define GLUE_INT_OFF    2u

/* EP0 control state */
enum {
    CTL_IDLE = 0,
    CTL_SW,             /* request delivered to the driver */
    CTL_SW_IN_DONE,     /* IN data stage ended (short packet / length) */
    CTL_HW_STATUS,      /* hardware-handled request: IN ZLP status */
    CTL_HW_CSR,         /* SC / SI: status waits for CSR_DONE */
};

/* bridge */
#define REQ_HDR         24
#define RSP_HDR         16
#define BRIDGE_PAUSE    0x0001
#define XFER_MAX        65536
enum { R_ACK = 0, R_NAK, R_STALL, R_NODEV, R_ERROR };
#define ST_VBUS         1
#define ST_PULLUP       2
#define ST_CONFIGURED   4
#define ST_ENUM         8
#define ST_HS           16

#define ENUM_DELAY_NS   100000

/* ------------------------------------------------------------------ */

static void hpn_udc_update_irq(HPNeptuneUDCState *s)
{
    bool lvl = (s->devint & ~s->devint_msk & DEVINT_ALL) ||
               (s->epint & ~s->epint_msk);

    qemu_set_irq(s->irq, lvl);
    qemu_set_irq(s->irq_glue, !!(s->glue_int & s->glue[GLUE_INTEN]));
}

static uint32_t hpn_udc_ld(HPNeptuneUDCState *s, dma_addr_t a)
{
    uint8_t b[4];

    dma_memory_read(&address_space_memory, a, b, 4, MEMTXATTRS_UNSPECIFIED);
    return (s->devctl & DEVCTL_BE) ? ldl_be_p(b) : ldl_le_p(b);
}

static void hpn_udc_st(HPNeptuneUDCState *s, dma_addr_t a, uint32_t v)
{
    uint8_t b[4];

    if (s->devctl & DEVCTL_BE) {
        stl_be_p(b, v);
    } else {
        stl_le_p(b, v);
    }
    dma_memory_write(&address_space_memory, a, b, 4, MEMTXATTRS_UNSPECIFIED);
}

static unsigned hpn_udc_mps(HPNeptuneUDCEp *e, unsigned n)
{
    unsigned m = e->mps & 0x7ff;

    return m ? m : (n == 0 ? 64 : 512);
}

static bool hpn_udc_pullup(HPNeptuneUDCState *s)
{
    return s->vbus && !(s->devctl & DEVCTL_SD) &&
           (s->devctl & (DEVCTL_RDE | DEVCTL_TDE));
}

static uint32_t hpn_udc_bus_state(HPNeptuneUDCState *s)
{
    uint32_t st = 0;

    if (s->vbus) {
        st |= ST_VBUS;
    }
    if (hpn_udc_pullup(s)) {
        st |= ST_PULLUP;
    }
    if (s->devsts & 0xf) {
        st |= ST_CONFIGURED;
    }
    if (s->enum_at < 0) {
        st |= ST_ENUM;
    }
    if (s->high_speed) {
        st |= ST_HS;
    }
    return st;
}

static void hpn_udc_ep_int(HPNeptuneUDCState *s, bool in, unsigned n)
{
    s->epint |= 1u << (n + (in ? 0 : 16));
}

/* ------------------------------------------------------------------ */
/* data path                                                           */

static dma_addr_t hpn_udc_cur(HPNeptuneUDCEp *e)
{
    return e->cur ? e->cur : e->desptr;
}

/* OUT data (one transaction, split in packets). Returns status, *acc. */
static int hpn_udc_out(HPNeptuneUDCState *s, unsigned n, const uint8_t *d,
                       uint32_t len, uint32_t *acc)
{
    HPNeptuneUDCEp *e = &s->out[n];
    unsigned mps = hpn_udc_mps(e, n);
    uint32_t off = 0, last = 0;
    bool any = false;

    *acc = 0;
    if (e->ctl & EPCTL_S) {
        return R_STALL;
    }
    if (n == 0 && len == 0 && s->ctl_state == CTL_SW_IN_DONE &&
        (e->ctl & EPCTL_NAK || !(s->devctl & DEVCTL_RDE) ||
         (hpn_udc_ld(s, hpn_udc_cur(e)) >> DS_BS_SHIFT) != BS_HOST_READY)) {
        /* status stage of a control read: the hardware ACKs it (I) */
        s->ctl_state = CTL_IDLE;
        trace_hpn_udc_ctl("status OUT ZLP acked by hardware", 0);
        return R_ACK;
    }
    if ((e->ctl & EPCTL_NAK) || (s->devctl & DEVCTL_DEVNAK) ||
        !(s->devctl & DEVCTL_RDE) || !hpn_udc_cur(e)) {
        return R_NAK;
    }
    do {
        dma_addr_t da = hpn_udc_cur(e);
        uint32_t st = hpn_udc_ld(s, da);
        uint32_t plen = MIN(len - off, mps);
        uint32_t buf, size;

        if ((st >> DS_BS_SHIFT) != BS_HOST_READY) {
            e->sts |= EPSTS_BNA;
            hpn_udc_ep_int(s, false, n);
            trace_hpn_udc_bna(0, n, (uint32_t)da, st);
            break;
        }
        buf = hpn_udc_ld(s, da + 8);
        /* OUT buffer size in 32-bit words (V: 0x800200 = 512 bytes, HS) */
        size = (e->mps >> 16) ? (e->mps >> 16) * 4 : mps;
        if (plen > size) {
            qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-udc: OUT ep%u packet of "
                          "%u bytes > buffer %u\n", n, plen, size);
            plen = size;
        }
        if (plen) {
            dma_memory_write(&address_space_memory, buf, d + off, plen,
                             MEMTXATTRS_UNSPECIFIED);
        }
        hpn_udc_st(s, da, (BS_DMA_DONE << DS_BS_SHIFT) | (st & DS_L) | plen);
        trace_hpn_udc_out_desc(n, (uint32_t)da, buf, plen, st);
        off += plen;
        last = plen;
        any = true;
        if (st & DS_L) {
            e->cur = 0;
            e->ctl |= EPCTL_NAK;     /* chain done: NAK until rearmed */
            break;
        }
        e->cur = hpn_udc_ld(s, da + 12);
        if (plen < mps) {
            break;
        }
    } while (off < len);
    if (!any) {
        hpn_udc_update_irq(s);
        return R_NAK;
    }
    e->sts = (e->sts & ~(0x30u | EPSTS_RXSZ_MASK)) | EPSTS_OUT_DATA |
             (last << EPSTS_RXSZ_SHIFT);
    hpn_udc_ep_int(s, false, n);
    hpn_udc_update_irq(s);
    *acc = off;
    s->bytes_out += off;
    if (n == 0 && s->ctl_state == CTL_SW_IN_DONE && len == 0) {
        s->ctl_state = CTL_IDLE;
    }
    return R_ACK;
}

/* IN token(s): up to max bytes into out[]; returns status, *got. */
static int hpn_udc_in(HPNeptuneUDCState *s, unsigned n, uint8_t *o,
                      uint32_t max, uint32_t *got)
{
    HPNeptuneUDCEp *e = &s->in[n];
    unsigned mps = hpn_udc_mps(e, n);
    uint32_t off = 0;
    bool any = false;

    *got = 0;
    if (e->ctl & EPCTL_S) {
        return R_STALL;
    }
    if (n == 0 && (s->ctl_state == CTL_HW_STATUS ||
                   (s->ctl_state == CTL_HW_CSR &&
                    (!(s->devcfg & DEVCFG_CSR_PRG) ||
                     (s->devctl & DEVCTL_CSR_DONE))))) {
        s->ctl_state = CTL_IDLE;
        s->devctl &= ~DEVCTL_CSR_DONE;
        trace_hpn_udc_ctl("status IN ZLP acked by hardware", 0);
        return R_ACK;
    }
    if (n == 0 && s->ctl_state == CTL_HW_CSR) {
        return R_NAK;
    }
    if ((e->ctl & EPCTL_NAK) || (s->devctl & DEVCTL_DEVNAK) ||
        !e->in_armed || !(s->devctl & DEVCTL_TDE)) {
        e->sts |= EPSTS_IN;
        hpn_udc_ep_int(s, true, n);
        hpn_udc_update_irq(s);
        return R_NAK;
    }
    for (;;) {
        dma_addr_t da = hpn_udc_cur(e);
        uint32_t st = hpn_udc_ld(s, da);
        uint32_t plen, buf;

        if ((st >> DS_BS_SHIFT) != BS_HOST_READY) {
            e->sts |= EPSTS_BNA;
            e->in_armed = 0;
            e->cur = 0;
            hpn_udc_ep_int(s, true, n);
            trace_hpn_udc_bna(1, n, (uint32_t)da, st);
            break;
        }
        /* a descriptor may hold several packets (count > max packet) */
        {
            uint32_t count = st & DS_COUNT, rem, room = max - off;

            if (e->in_off > count) {
                e->in_off = 0;
            }
            rem = count - e->in_off;
            plen = rem;
            if (plen > room) {
                plen = room - room % mps;   /* whole packets only */
                if (!plen) {
                    break;
                }
            }
            buf = hpn_udc_ld(s, da + 8);
            if (plen) {
                dma_memory_read(&address_space_memory, buf + e->in_off, o + off,
                                plen, MEMTXATTRS_UNSPECIFIED);
            }
            trace_hpn_udc_in_desc(n, (uint32_t)da, buf, plen, st);
            off += plen;
            any = true;
            if (plen < rem) {
                e->in_off += plen;
                break;              /* request full, descriptor not done */
            }
            e->in_off = 0;
            plen = count;           /* the descriptor's last packet decides */
            if (count % mps == 0 && count) {
                plen = mps;
            } else {
                plen = count % mps;
            }
        }
        hpn_udc_st(s, da, (BS_DMA_DONE << DS_BS_SHIFT) | (st & (DS_L | DS_COUNT)));
        if (st & DS_L) {
            e->in_armed = 0;
            e->cur = 0;
            e->sts |= EPSTS_TDC;
            hpn_udc_ep_int(s, true, n);
            break;
        }
        e->cur = hpn_udc_ld(s, da + 12);
        if (plen < mps || off >= max) {
            break;
        }
    }
    hpn_udc_update_irq(s);
    if (!any) {
        return R_NAK;
    }
    *got = off;
    s->bytes_in += off;
    if (n == 0 && s->ctl_state == CTL_SW) {
        s->ctl_state = CTL_SW_IN_DONE;
    }
    return R_ACK;
}

static int hpn_udc_setup(HPNeptuneUDCState *s, unsigned n, const uint8_t *p)
{
    HPNeptuneUDCEp *o = &s->out[n];
    uint8_t bm = p[0], req = p[1];
    uint16_t val = lduw_le_p(p + 2), idx = lduw_le_p(p + 4);
    dma_addr_t da;
    uint32_t st;

    s->in[n].ctl &= ~EPCTL_S;
    o->ctl &= ~EPCTL_S;
    trace_hpn_udc_setup(n, bm, req, val, idx, lduw_le_p(p + 6));
    if (n == 0 && bm == 0x00 && req == 5) {             /* SET_ADDRESS */
        s->address = val & 0x7f;
        s->ctl_state = CTL_HW_STATUS;
        return R_ACK;
    }
    if (n == 0 && bm == 0x00 && req == 9) {             /* SET_CONFIGURATION */
        s->devsts = (s->devsts & ~0xfu) | (val & 0xf);
        s->devint |= DEVINT_SC;
        s->devctl &= ~DEVCTL_CSR_DONE;
        s->ctl_state = CTL_HW_CSR;
        hpn_udc_update_irq(s);
        return R_ACK;
    }
    if (n == 0 && bm == 0x01 && req == 11) {            /* SET_INTERFACE */
        s->devsts = (s->devsts & ~0xff0u) | ((idx & 0xf) << 4) |
                    ((val & 0xf) << 8);
        s->devint |= DEVINT_SI;
        s->devctl &= ~DEVCTL_CSR_DONE;
        s->ctl_state = CTL_HW_CSR;
        hpn_udc_update_irq(s);
        return R_ACK;
    }
    /* to the driver through the setup descriptor */
    da = o->subptr;
    if (!(s->devctl & DEVCTL_RDE) || !da) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-udc: SETUP with no setup "
                      "descriptor\n");
        return R_ERROR;
    }
    st = hpn_udc_ld(s, da);
    if ((st >> DS_BS_SHIFT) != BS_HOST_READY) {
        o->sts |= EPSTS_BNA;
        trace_hpn_udc_bna(0, n, (uint32_t)da, st);
    }
    /* the setup bytes as they come off the wire */
    dma_memory_write(&address_space_memory, da + 8, p, 8,
                     MEMTXATTRS_UNSPECIFIED);
    hpn_udc_st(s, da, (BS_DMA_DONE << DS_BS_SHIFT) |
               ((s->devsts & 0xfffu) << 16));
    o->sts = (o->sts & ~(0x30u | EPSTS_RXSZ_MASK)) | EPSTS_OUT_SETUP |
             (8u << EPSTS_RXSZ_SHIFT);
    s->in[n].ctl |= EPCTL_NAK;
    o->ctl |= EPCTL_NAK;
    s->in[n].in_armed = 0;
    s->in[n].cur = 0;
    s->in[n].in_off = 0;
    s->ctl_state = CTL_SW;
    hpn_udc_ep_int(s, false, n);
    hpn_udc_update_irq(s);
    return R_ACK;
}

static void hpn_udc_enum_cb(void *opaque)
{
    HPNeptuneUDCState *s = opaque;

    s->enum_at = -1;
    s->devsts = (s->devsts & ~(3u << DEVSTS_SPD_SHIFT)) |
                ((s->high_speed ? 0 : DEVSTS_SPD_FULL) << DEVSTS_SPD_SHIFT);
    s->devint |= DEVINT_ENUM;
    hpn_udc_update_irq(s);
}

static void hpn_udc_bus_reset(HPNeptuneUDCState *s, bool high_speed)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    s->address = 0;
    s->ctl_state = CTL_IDLE;
    s->high_speed = high_speed && !(s->devcfg & DEVCFG_SPD_MASK);
    s->devsts &= ~(0xfffu | DEVSTS_SUSP);
    s->devint |= DEVINT_UR;
    s->enum_at = now + ENUM_DELAY_NS;
    timer_mod(s->enum_timer, s->enum_at);
    hpn_udc_update_irq(s);
}

static void hpn_udc_set_vbus(HPNeptuneUDCState *s, bool on)
{
    if (s->vbus != on) {
        s->vbus = on;
        s->glue_int |= on ? GLUE_INT_ON : GLUE_INT_OFF;
    }
    if (on) {
        s->glue[GLUE_STATUS] |= GLUE_VBUS;
        s->devsts |= DEVSTS_SESSVLD;
    } else {
        s->glue[GLUE_STATUS] &= ~GLUE_VBUS;
        s->devsts &= ~(DEVSTS_SESSVLD | 0xfffu);
        s->enum_at = 0;
        timer_del(s->enum_timer);
        s->devint |= DEVINT_US;
    }
    hpn_udc_update_irq(s);
}

/* ------------------------------------------------------------------ */
/* lockstep bridge                                                     */

static void hpn_udc_bridge_lost(HPNeptuneUDCState *s, const char *what)
{
    if (!s->bridge_dead) {
        error_report("hp-neptune-udc: USB host bridge %s; stopping", what);
        s->bridge_dead = true;
        qemu_system_shutdown_request_with_code(SHUTDOWN_CAUSE_HOST_ERROR,
                                               HPN_EXIT_USB_BRIDGE);
    }
}

static bool hpn_udc_bridged(HPNeptuneUDCState *s)
{
    return qemu_chr_fe_backend_connected(&s->bridge);
}

static void hpn_udc_pause(void)
{
    if (icount_enabled()) {
        vm_stop(RUN_STATE_PAUSED);
    } else {
        qemu_system_vmstop_request_prepare();
        qemu_system_vmstop_request(RUN_STATE_PAUSED);
    }
}

static void hpn_udc_arm_poll(HPNeptuneUDCState *s, int64_t at, int64_t now)
{
    if (!at) {
        s->poll_at = 0;
        timer_del(s->poll_timer);
        return;
    }
    s->poll_at = MAX(at, now + 1);
    timer_mod(s->poll_timer, s->poll_at);
}

static void hpn_udc_ready_bits(HPNeptuneUDCState *s, uint16_t *ir,
                               uint16_t *or)
{
    *ir = *or = 0;
    for (unsigned n = 0; n < HPN_UDC_NEPS; n++) {
        if (s->in[n].in_armed && !(s->in[n].ctl & EPCTL_NAK)) {
            *ir |= 1u << n;
        }
        if (!(s->out[n].ctl & EPCTL_NAK) && hpn_udc_cur(&s->out[n]) &&
            (s->devctl & DEVCTL_RDE) &&
            (hpn_udc_ld(s, hpn_udc_cur(&s->out[n])) >> DS_BS_SHIFT) ==
            BS_HOST_READY) {
            *or |= 1u << n;
        }
    }
}

static bool hpn_udc_send(HPNeptuneUDCState *s, char kind, int status,
                         const uint8_t *data, uint32_t len, uint32_t aux,
                         int64_t now)
{
    uint8_t h[REQ_HDR];
    uint16_t ir, or;

    hpn_udc_ready_bits(s, &ir, &or);
    h[0] = kind;
    h[1] = status;
    stw_be_p(h + 2, hpn_udc_bus_state(s));
    stl_be_p(h + 4, len);
    stq_be_p(h + 8, now);
    stw_be_p(h + 16, ir);
    stw_be_p(h + 18, or);
    stl_be_p(h + 20, aux);
    if (qemu_chr_fe_write_all(&s->bridge, h, REQ_HDR) != REQ_HDR ||
        (len && qemu_chr_fe_write_all(&s->bridge, data, len) != len)) {
        hpn_udc_bridge_lost(s, "write failed");
        return false;
    }
    return true;
}

static void hpn_udc_exchange(HPNeptuneUDCState *s, char kind)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    g_autofree uint8_t *buf = g_malloc(XFER_MAX);
    uint8_t r[RSP_HDR];
    int64_t next = 0;
    unsigned flags = 0;
    int status = 0;
    uint32_t rlen = 0, aux = 0;

    if (s->bridge_dead || s->in_exchange) {
        return;
    }
    s->in_exchange = true;
    s->exchanges++;
    for (;;) {
        char cmd;
        unsigned ep;
        uint32_t len;

        if (!hpn_udc_send(s, kind, status, buf, rlen, aux, now)) {
            break;
        }
        if (qemu_chr_fe_read_all(&s->bridge, r, RSP_HDR) != RSP_HDR) {
            hpn_udc_bridge_lost(s, "closed");
            break;
        }
        next = ldq_be_p(r);
        cmd = r[8];
        ep = r[9];
        flags |= lduw_be_p(r + 10);
        len = ldl_be_p(r + 12);
        if (len > XFER_MAX || ep >= HPN_UDC_NEPS) {
            hpn_udc_bridge_lost(s, "sent a bad command");
            break;
        }
        if ((cmd == 'S' || cmd == 'O') && len &&
            qemu_chr_fe_read_all(&s->bridge, buf, len) != len) {
            hpn_udc_bridge_lost(s, "closed");
            break;
        }
        trace_hpn_udc_cmd(s->exchanges, cmd ? cmd : '-', ep, len, next, now);
        if (!cmd) {
            break;
        }
        kind = 'R';
        rlen = aux = 0;
        if (cmd == 'V') {
            hpn_udc_set_vbus(s, ep != 0);
            status = R_ACK;
            continue;
        }
        if (!s->vbus) {
            status = R_NODEV;
            continue;
        }
        if (cmd == 'B') {
            if (!hpn_udc_pullup(s)) {
                status = R_NODEV;
                continue;
            }
            hpn_udc_bus_reset(s, ep == 0);
            status = R_ACK;
            continue;
        }
        if (!hpn_udc_pullup(s) || s->enum_at >= 0) {
            status = R_NODEV;        /* not connected or still in reset */
            continue;
        }
        switch (cmd) {
        case 'S':
            status = len == 8 ? hpn_udc_setup(s, ep, buf) : R_ERROR;
            aux = len == 8 ? 8 : 0;
            break;
        case 'O':
            status = hpn_udc_out(s, ep, buf, len, &aux);
            break;
        case 'I':
            status = hpn_udc_in(s, ep, buf, MIN(len, XFER_MAX), &rlen);
            break;
        default:
            status = R_ERROR;
        }
    }
    s->in_exchange = false;
    if (!s->bridge_dead) {
        hpn_udc_arm_poll(s, next, now);
        if (flags & BRIDGE_PAUSE) {
            hpn_udc_pause();
        }
    }
}

static void hpn_udc_poll_cb(void *opaque)
{
    HPNeptuneUDCState *s = opaque;
    char kind = s->poll_at < 0 ? 'K' : 'P';

    s->poll_at = 0;
    if (hpn_udc_bridged(s)) {
        hpn_udc_exchange(s, kind);
    }
}

/* the guest made an endpoint ready: a kick exchange kick-ns from now */
static void hpn_udc_kick(HPNeptuneUDCState *s)
{
    int64_t now, at;

    if (!hpn_udc_bridged(s) || s->bridge_dead) {
        return;
    }
    now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    at = now + s->kick_ns;
    s->kicks++;
    /* poll_at < 0 encodes "kick pending at -poll_at" */
    if (s->poll_at > 0 && s->poll_at <= at) {
        return;             /* an earlier poll serves */
    }
    if (s->poll_at < 0 && -s->poll_at <= at) {
        return;
    }
    s->poll_at = -at;
    timer_mod(s->poll_timer, at);
}

/* ------------------------------------------------------------------ */
/* registers                                                           */

static uint64_t hpn_udc_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneUDCState *s = opaque;
    uint32_t v = 0;

    if (off < 0x400) {
        bool in = off < 0x200;
        HPNeptuneUDCEp *e = in ? &s->in[(off >> 5) & 15]
                               : &s->out[((off - 0x200) >> 5) & 15];
        switch (off & 0x1c) {
        case 0x00: v = e->ctl; break;
        case 0x04: v = e->sts; break;
        case 0x08: v = in ? e->buf : (e->buf & ~0x7ffu) | (s->frame & 0x7ff);
                   break;
        case 0x0c: v = e->mps; break;
        case 0x10: v = e->subptr; break;
        case 0x14: v = e->desptr; break;
        case 0x18: v = e->rsvd; break;
        case 0x1c: v = e->confirm; break;
        }
    } else if (off >= R_GLUE && off < R_GLUE + 4 * HPN_UDC_NGLUE) {
        unsigned w = (off - R_GLUE) >> 2;

        v = w == GLUE_INTST ? s->glue_int : s->glue[w];
        if (w == GLUE_PHY) {
            v |= GLUE_PHY_READY;
        }
    } else {
        switch (off) {
        case R_DEVCFG: v = s->devcfg; break;
        case R_DEVCTL: v = s->devctl; break;
        case R_DEVSTS:
            v = (s->devsts & ~(0x3fffu << DEVSTS_TS_SHIFT)) |
                ((s->frame & 0x3fff) << DEVSTS_TS_SHIFT);
            break;
        case R_DEVINT: v = s->devint; break;
        case R_DEVINT_MSK: v = s->devint_msk; break;
        case R_EPINT: v = s->epint; break;
        case R_EPINT_MSK: v = s->epint_msk; break;
        default:
            if (off >= R_NE0 && off < R_NE0 + 4 * HPN_UDC_NNE) {
                v = s->ne[(off - R_NE0) >> 2];
            } else {
                qemu_log_mask(LOG_UNIMP, "hp-neptune-udc: read 0x%" HWADDR_PRIx
                              "\n", off);
            }
        }
    }
    trace_hpn_udc_read(off, v);
    return v;
}

static void hpn_udc_ep_ctl(HPNeptuneUDCState *s, bool in, unsigned n,
                           uint32_t v)
{
    HPNeptuneUDCEp *e = in ? &s->in[n] : &s->out[n];
    uint32_t nak = e->ctl & EPCTL_NAK;
    bool kick = false;

    if (v & EPCTL_SNAK) {
        nak = EPCTL_NAK;
    }
    if (v & EPCTL_CNAK) {
        nak = 0;
        kick = true;
    }
    if (v & EPCTL_F) {
        if (in) {
            e->in_armed = 0;
            e->cur = 0;
            e->in_off = 0;
        }
    }
    if (in && (v & EPCTL_P)) {
        e->in_armed = 1;
        e->cur = 0;
        e->in_off = 0;
        kick = true;
    }
    if (!in && (v & EPCTL_RRDY) && !(e->ctl & EPCTL_RRDY)) {
        kick = true;
    }
    e->ctl = (v & ~(EPCTL_SELFCLR | EPCTL_NAK)) | nak;
    if (kick) {
        hpn_udc_kick(s);
    }
}

static void hpn_udc_write(void *opaque, hwaddr off, uint64_t val,
                          unsigned size)
{
    HPNeptuneUDCState *s = opaque;
    uint32_t v = val;

    trace_hpn_udc_write(off, v);
    if (off < 0x400) {
        bool in = off < 0x200;
        unsigned n = ((in ? off : off - 0x200) >> 5) & 15;
        HPNeptuneUDCEp *e = in ? &s->in[n] : &s->out[n];

        switch (off & 0x1c) {
        case 0x00: hpn_udc_ep_ctl(s, in, n, v); break;
        case 0x04:
            e->sts &= ~(v & EPSTS_W1C);
            break;
        case 0x08: e->buf = v; break;
        case 0x0c: e->mps = v; break;
        case 0x10: e->subptr = v; break;
        case 0x14:
            e->desptr = v;
            e->cur = 0;
            if (!in) {
                hpn_udc_kick(s);
            }
            break;
        case 0x18: e->rsvd = v; break;
        case 0x1c: e->confirm = v; break;
        }
        hpn_udc_update_irq(s);
        return;
    }
    if (off >= R_GLUE && off < R_GLUE + 4 * HPN_UDC_NGLUE) {
        unsigned w = (off - R_GLUE) >> 2;

        if (w == GLUE_INTST) {
            s->glue_int &= ~v;      /* W1C (V)*/
        } else if (w == GLUE_STATUS) {
            /* read-only status (VBUS) */
        } else {
            s->glue[w] = v;
        }
        if (w == GLUE_PHY || w == GLUE_INTEN) {
            hpn_udc_kick(s);
        }
        hpn_udc_update_irq(s);
        return;
    }
    switch (off) {
    case R_DEVCFG:
        s->devcfg = v & ~(1u << 31);     /* SOFTRESET self-clears */
        break;
    case R_DEVCTL: {
        uint32_t old = s->devctl;

        s->devctl = v & ~DEVCTL_SRX_FLUSH;
        if ((v & DEVCTL_CSR_DONE) || ((old ^ v) & (DEVCTL_SD | DEVCTL_RDE |
                                                    DEVCTL_TDE))) {
            hpn_udc_kick(s);
        }
        break;
    }
    case R_DEVINT: s->devint &= ~v; break;
    case R_DEVINT_MSK: s->devint_msk = v; break;
    case R_EPINT: s->epint &= ~v; break;
    case R_EPINT_MSK: s->epint_msk = v; break;
    default:
        if (off >= R_NE0 && off < R_NE0 + 4 * HPN_UDC_NNE) {
            s->ne[(off - R_NE0) >> 2] = v;
        } else {
            qemu_log_mask(LOG_UNIMP, "hp-neptune-udc: write 0x%" HWADDR_PRIx
                          " <- 0x%08x\n", off, v);
        }
    }
    hpn_udc_update_irq(s);
}

static const MemoryRegionOps hpn_udc_ops = {
    .read = hpn_udc_read,
    .write = hpn_udc_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

/* ------------------------------------------------------------------ */

static void hpn_udc_reset(DeviceState *dev)
{
    HPNeptuneUDCState *s = HP_NEPTUNE_UDC(dev);

    memset(s->in, 0, sizeof(s->in));
    memset(s->out, 0, sizeof(s->out));
    for (unsigned n = 0; n < HPN_UDC_NEPS; n++) {
        s->in[n].ctl = s->out[n].ctl = EPCTL_NAK;
    }
    s->devcfg = s->devctl = s->devsts = 0;
    s->devint = s->epint = 0;
    s->devint_msk = 0xffffffff;
    s->epint_msk = 0xffffffff;
    s->devctl = DEVCTL_SD;
    memset(s->ne, 0, sizeof(s->ne));
    memset(s->glue, 0, sizeof(s->glue));
    s->glue_int = 0;
    s->vbus = false;
    s->high_speed = true;
    s->address = 0;
    s->ctl_state = CTL_IDLE;
    s->enum_at = 0;
    s->frame = 0;
    s->poll_at = 0;
    timer_del(s->poll_timer);
    timer_del(s->enum_timer);
    if (s->vbus_default) {
        s->vbus = true;
        s->glue[GLUE_STATUS] = GLUE_VBUS;
        s->devsts |= DEVSTS_SESSVLD;
    }
    qemu_set_irq(s->irq, 0);
    qemu_set_irq(s->irq_glue, 0);
}

static void hpn_udc_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneUDCState *s = HP_NEPTUNE_UDC(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    memory_region_init_io(&s->iomem, OBJECT(dev), &hpn_udc_ops, s,
                          TYPE_HP_NEPTUNE_UDC, HPN_UDC_MMIO_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);
    sysbus_init_irq(sbd, &s->irq_glue);
    s->poll_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_udc_poll_cb, s);
    s->enum_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_udc_enum_cb, s);
}

static void hpn_udc_unrealize(DeviceState *dev)
{
    HPNeptuneUDCState *s = HP_NEPTUNE_UDC(dev);

    timer_free(s->poll_timer);
    timer_free(s->enum_timer);
}

static int hpn_udc_post_load(void *opaque, int version_id)
{
    HPNeptuneUDCState *s = opaque;

    if (s->poll_at) {
        timer_mod(s->poll_timer, s->poll_at < 0 ? -s->poll_at : s->poll_at);
    } else {
        timer_del(s->poll_timer);
    }
    if (s->enum_at > 0) {
        timer_mod(s->enum_timer, s->enum_at);
    } else {
        timer_del(s->enum_timer);
    }
    return 0;
}

static const VMStateDescription vmstate_hpn_udc_ep = {
    .name = TYPE_HP_NEPTUNE_UDC "/ep",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(ctl, HPNeptuneUDCEp),
        VMSTATE_UINT32(sts, HPNeptuneUDCEp),
        VMSTATE_UINT32(buf, HPNeptuneUDCEp),
        VMSTATE_UINT32(mps, HPNeptuneUDCEp),
        VMSTATE_UINT32(subptr, HPNeptuneUDCEp),
        VMSTATE_UINT32(desptr, HPNeptuneUDCEp),
        VMSTATE_UINT32(rsvd, HPNeptuneUDCEp),
        VMSTATE_UINT32(confirm, HPNeptuneUDCEp),
        VMSTATE_UINT32(cur, HPNeptuneUDCEp),
        VMSTATE_UINT32(in_armed, HPNeptuneUDCEp),
        VMSTATE_UINT32(in_off, HPNeptuneUDCEp),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn_udc = {
    .name = TYPE_HP_NEPTUNE_UDC,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = hpn_udc_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT_ARRAY(in, HPNeptuneUDCState, HPN_UDC_NEPS, 1,
                             vmstate_hpn_udc_ep, HPNeptuneUDCEp),
        VMSTATE_STRUCT_ARRAY(out, HPNeptuneUDCState, HPN_UDC_NEPS, 1,
                             vmstate_hpn_udc_ep, HPNeptuneUDCEp),
        VMSTATE_UINT32(devcfg, HPNeptuneUDCState),
        VMSTATE_UINT32(devctl, HPNeptuneUDCState),
        VMSTATE_UINT32(devsts, HPNeptuneUDCState),
        VMSTATE_UINT32(devint, HPNeptuneUDCState),
        VMSTATE_UINT32(devint_msk, HPNeptuneUDCState),
        VMSTATE_UINT32(epint, HPNeptuneUDCState),
        VMSTATE_UINT32(epint_msk, HPNeptuneUDCState),
        VMSTATE_UINT32_ARRAY(ne, HPNeptuneUDCState, HPN_UDC_NNE),
        VMSTATE_UINT32_ARRAY(glue, HPNeptuneUDCState, HPN_UDC_NGLUE),
        VMSTATE_UINT32(glue_int, HPNeptuneUDCState),
        VMSTATE_BOOL(vbus, HPNeptuneUDCState),
        VMSTATE_BOOL(high_speed, HPNeptuneUDCState),
        VMSTATE_UINT32(address, HPNeptuneUDCState),
        VMSTATE_UINT32(ctl_state, HPNeptuneUDCState),
        VMSTATE_INT64(enum_at, HPNeptuneUDCState),
        VMSTATE_UINT32(frame, HPNeptuneUDCState),
        VMSTATE_INT64(poll_at, HPNeptuneUDCState),
        VMSTATE_END_OF_LIST()
    }
};

static void hpn_udc_get_u64(Object *obj, Visitor *v, const char *name,
                            void *opaque, Error **errp)
{
    HPNeptuneUDCState *s = HP_NEPTUNE_UDC(obj);
    uint64_t x = 0;

    if (!strcmp(name, "vclock")) {
        x = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    } else if (!strcmp(name, "poll-at")) {
        x = s->poll_at < 0 ? -s->poll_at : s->poll_at;
    } else if (!strcmp(name, "exchanges")) {
        x = s->exchanges;
    } else if (!strcmp(name, "kicks")) {
        x = s->kicks;
    } else if (!strcmp(name, "bytes-in")) {
        x = s->bytes_in;
    } else if (!strcmp(name, "bytes-out")) {
        x = s->bytes_out;
    }
    visit_type_uint64(v, name, &x, errp);
}

static void hpn_udc_set_poll_at(Object *obj, Visitor *v, const char *name,
                                void *opaque, Error **errp)
{
    HPNeptuneUDCState *s = HP_NEPTUNE_UDC(obj);
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint64_t at;

    if (!visit_type_uint64(v, name, &at, errp)) {
        return;
    }
    if (at && (int64_t)at <= now) {
        error_setg(errp, "hp-neptune-udc: poll-at %" PRIu64 " is not in the "
                   "future (vclock %" PRId64 ")", at, now);
        return;
    }
    hpn_udc_arm_poll(s, at, now);
}

static const Property hpn_udc_properties[] = {
    DEFINE_PROP_CHR("bridge", HPNeptuneUDCState, bridge),
    DEFINE_PROP_UINT32("kick-ns", HPNeptuneUDCState, kick_ns, 1000),
    DEFINE_PROP_BOOL("vbus", HPNeptuneUDCState, vbus_default, false),
};

static void hpn_udc_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    static const char *const ro[] = {
        "vclock", "exchanges", "kicks", "bytes-in", "bytes-out",
    };

    set_bit(DEVICE_CATEGORY_USB, dc->categories);
    dc->desc = "HP neptune USB 2.0 device controller (Synopsys UDC20)";
    dc->realize = hpn_udc_realize;
    dc->unrealize = hpn_udc_unrealize;
    dc->vmsd = &vmstate_hpn_udc;
    device_class_set_legacy_reset(dc, hpn_udc_reset);
    device_class_set_props(dc, hpn_udc_properties);
    object_class_property_add(klass, "poll-at", "uint64", &uint64_type_info,
                         hpn_udc_get_u64,
                              hpn_udc_set_poll_at, NULL, NULL);
    for (int i = 0; i < ARRAY_SIZE(ro); i++) {
        object_class_property_add(klass, ro[i], "uint64", &uint64_type_info,
                         hpn_udc_get_u64,
                                  NULL, NULL, NULL);
    }
}

static const TypeInfo hpn_udc_types[] = {
    {
        .name = TYPE_HP_NEPTUNE_UDC,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(HPNeptuneUDCState),
        .class_init = hpn_udc_class_init,
    },
};

DEFINE_TYPES(hpn_udc_types)
