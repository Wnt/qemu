/*
 * HP "neptune" SoC (Color LaserJet MFP M477) Ethernet MAC at 0xE1D00000,
 *
 * its MDIO port and the internal PHY.
 *
 * The block is HP's UMAC, the same IP as in the HPE GXP (iLO 5) BMC whose
 * Linux driver (gxp-umac, gxp-umac-mdio) names the registers. Everything
 * below was checked against the M477 firmware.
 * V = seen in firmware code, G = GXP driver name/semantics, I = inferred.
 * 32-bit registers, big-endian as the BE8 firmware sees them.
 *
 *  +0x00 CONFIG     RW  bit 12 TXEN, bit 11 RXEN (V),
 *                       bit 10 GTX clock + bit 2 gigabit
 * (V), bit 9 10/100
 *                       clock (V |= 0x200), bit 0 full duplex (V),
 *                       bits 31:30 set at init (V, meaning unknown), bit 27
 *                       set in deep sleep (V). Storage apart
 *                       from TXEN/RXEN.
 *  +0x04 RING_PTR   RW  bits 30:16 hardware TX ring index, bits 14:0 RX
 *                       (G); the sleep code clears either half to restart a
 *                       ring (V). Written base
 *                       registers also restart their ring at 0 (I).
 *  +0x08 PROMPT     W   kick: hardware rescans both rings. Main writes 1
 *                       after queuing a TX frame (V), 0 after
 *                       giving an RX descriptor back (V); GXP
 *                       writes 0 for both.
 *  +0x0C CLEAR_ST   W   written 1 at init and after a ring-pointer reset
 *                       (V); no modelled effect.
 *  +0x10 CKSUM_CFG  RW  0 (V); storage, no checksum offload.
 *  +0x14 RING_SIZE  RW  bits 31:24 TX entries/4 - 1, 23:16 RX entries/4 - 1
 * (V); bits
 *                       15:0 read the last RX frame size (G).
 *  +0x18/1C/20 MAC  RW  station address bits 47:32 / 31:16 / 15:0 as BE
 *                       halfwords of the 6 bytes (V); reset value
 *                       from the "mac" property.
 *  +0x24/+0x28 HASH RW  multicast hash, bit (h & 31) of +0x24 if h & 32
 *                       else of +0x28, h = firmware hash the firmware (V);
 *                       all-ones = all multicast (V).
 *  +0x2C STATUS     R   bit 15 RX stopped, bit 16 TX stopped: main polls
 *                       bit 15 after clearing RXEN (V), the
 *                       sleep code bit 16 after clearing TXEN (V).
 *                       Modelled as !RXEN / !TXEN.
 *  +0x30 INTERRUPT  RW  status bits 0 TX done, 2 RX frame (V),
 *                       4, 6, 7 (V: counted as errors,
 *                       never raised here) are write-1-to-clear (V).
 *                       Enables: bit 1 TX, bit 3 RX (G), bit 5 for 4/6/7
 *                       (I); main enables 0x2a (V). Other bits
 *                       (16, 17: sleep) are storage. IRQ = level.
 *  +0x4C RX_RING    RW  RX descriptor ring base (V)
 *  +0x50 TX_RING    RW  TX descriptor ring base (V; G)
 *  +0x54 DMA_CFG    RW  0x11 (V); storage
 *  +0x80 MII        RW  bit 9 busy/start, bit 8 read, bits 20:16 PHY
 *                       address, 4:0 register (V);
 *                       bits 15 and 12 are set by the
 *                       firmware, meaning unknown (storage). A write with
 *                       bit 9 set runs the transaction at once, so bit 9
 *                       reads 0 (stage 2 polls it).
 *  +0x84 MII_DATA   RW  data, bits 15:0 (V)
 *  +0x8C MII_DIV    RW  MDC divider (V); storage
 *  others in 0x00-0xFF  storage (0x44, 0x5c, 0x60, 0x74, 0xd0-0xdc, 0xf0,
 *                       0xf4: written by main / the sleep code, no effect).
 *
 * Descriptors:
 * +0 u32 buffer address,
 * +4 u16 status, +6 u16 count, all big-endian (the GXP driver's LE layout
 * has the same field order). Status bit 15 = owned by hardware. TX: the
 * firmware sets count = frame length and status = 0x8000; the hardware
 * sends, clears status (bits 12:11 collisions, 10, 14:13, 9 are error/
 * status flags the firmware counts; 0 here) and keeps count (the firmware
 * treats count 0 as not yet done). RX: the firmware gives a 0x600-byte
 * buffer with status 0x8000; the hardware writes the frame plus its 4-byte
 * FCS, sets count
 * = length + 4 (bits 10:0) and status = 0 (error bits 13, 7, 12:11 clear).
 * The ring wraps after RING_SIZE entries. Short frames are padded to 60
 * bytes; frames longer than the buffer are dropped.
 *
 * PHY (MDIO address "phy-addr", default 1, V): IEEE registers 0-10 and 15,
 * Clause-22 MMD access through regs 13/14 (main reads 7.0x3d, writes
 * 7.0x3c: EEE; MMD 7 is storage, 7.0x3d reads 0 = no EEE partner), reg
 * 0x10 bits 13:8 select the page for regs 0x11-0x1f (V), which
 * are storage. BMCR reset (bit 15) restores defaults; power down (bit 11)
 * drops the link (stage 2 sets it, main's init clears it); restart AN
 * (bit 9) self-clears and autonegotiation completes at once. The link is
 * up when not powered down and the NIC link is up (QEMU "set_link").
 * The partner offers 10/100 half/full and, with "gigabit" (default on),
 * 1000BASE-T full; main resolves 1000/full from reg 10 bit 11 and its own
 * reg 9 bit 9. Other PHY addresses read
 * 0xffff. No PHY interrupt; main polls BMSR bit 2 every 500 ms.
 *
 * No host time is used: MDIO, autonegotiation and DMA are instantaneous.
 * Without a netdev, TX frames are dropped and the link still reads up.
 *
 * Lockstep network bridge (property bridge=<chardev id>, e.g. -chardev
 * socket,id=nb,path=S -global hp-neptune-umac.bridge=nb). A netdev
 * (slirp, tap, socket) delivers frames in host time, which breaks -icount
 * determinism. With the bridge the wire is a framed, blocking
 * request/response protocol with a peer that plays the rest of the
 * network, and every
 * received frame enters at a defined virtual time:
 *   request  (QEMU -> peer), 16-byte header + frame, all big-endian:
 *            u8 kind ('T' = the guest sent the frame that follows, 'P' =
 *            a poll the peer or the harness asked for), u8 link (PHY link
 *            up), u16 rx_free (RX descriptors owned by the hardware from
 *            the current index, 0 while RX is off or the link is down),
 *            u32 frame length (0 for 'P'), u64 QEMU_CLOCK_VIRTUAL ns now;
 *            then the frame (no FCS);
 *   response (peer -> QEMU): u64 next poll (absolute virtual ns; 0 = none;
 *            a time not in the future means 1 ns from now), u16 frame
 *            count, u16 flags (bit 0: pause the VM after this exchange),
 *            then per frame u32 length (<= 2048) and the frame (no FCS).
 * The exchange runs synchronously in the vCPU thread: inside the PROMPT
 * (or CONFIG TXEN) write for 'T', in the poll timer for 'P'. Frames in a
 * response are written to the RX ring at once, in order, through the same
 * path as netdev frames (address filter, padding, FCS, RX interrupt); a
 * frame that finds no free descriptor is dropped and counted (the peer
 * should send at most rx_free). The response's next-poll time replaces any
 * pending poll. Nothing depends on host time, so under -icount a run is a
 * pure function of the guest and the peer. The pending poll time is
 * migrated (subsection, only present while a poll is pending), so the
 * peer's state must be saved next to a snapshot and restored with it.
 * With the bridge, frames are not passed to a netdev.
 * Harness controls (QOM, /machine/umac; set only while the VM is stopped):
 *   poll-at   uint64 RW: arm a poll at this absolute virtual ns (0 cancels)
 *   vclock    uint64 R:  QEMU_CLOCK_VIRTUAL ns now
 *   exchanges, bridge-rx, bridge-tx, bridge-rx-dropped  uint64 R: counters
 * Pause (flag bit 0): vm_stop(RUN_STATE_PAUSED) in the vCPU thread, so
 * under -icount the VM stops right after the instruction (MMIO write) or
 * at the slice boundary (poll timer) of that exchange: an exact
 * instruction count. Without -icount the stop is requested from the main
 * loop (not exact). A lost peer (write error, EOF, a frame longer than
 * 2048) stops QEMU with exit status 8 (HPN_EXIT_NET_BRIDGE).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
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
#include "net/net.h"
#include "hw/net/hp-neptune-umac.h"
#include "trace.h"
#include <zlib.h>

#define R_CONFIG        0x00
#define R_RING_PTR      0x04
#define R_PROMPT        0x08
#define R_CLEAR_ST      0x0c
#define R_RING_SIZE     0x14
#define R_MAC_HI        0x18
#define R_MAC_MID       0x1c
#define R_MAC_LO        0x20
#define R_HASH_HI       0x24
#define R_HASH_LO       0x28
#define R_STATUS        0x2c
#define R_INT           0x30
#define R_RX_RING       0x4c
#define R_TX_RING       0x50
#define R_MII           0x80
#define R_MII_DATA      0x84

#define CFG_TXEN        (1u << 12)
#define CFG_RXEN        (1u << 11)

#define ST_RX_STOPPED   (1u << 15)
#define ST_TX_STOPPED   (1u << 16)

#define INT_TX          (1u << 0)
#define INT_TX_EN       (1u << 1)
#define INT_RX          (1u << 2)
#define INT_RX_EN       (1u << 3)
#define INT_OTHER       0xd0u           /* bits 4, 6, 7 */
#define INT_OTHER_EN    (1u << 5)
#define INT_W1C         (INT_TX | INT_RX | INT_OTHER)

#define MII_BUSY        (1u << 9)
#define MII_READ        (1u << 8)

#define DESC_OWN        0x8000u
#define DESC_SIZE       16
#define RX_BUF_DEFAULT  0x600
#define FRAME_MAX       2048
#define FRAME_MIN       60

#define HPN_EXIT_NET_BRIDGE     8   /* UART bridge 7, NAND 5/6 */
#define BRIDGE_HDR      16
#define BRIDGE_RSP      12
#define BRIDGE_PAUSE    0x0001

/* PHY registers */
#define BMCR_RESET      0x8000
#define BMCR_ANEN       0x1000
#define BMCR_PDOWN      0x0800
#define BMCR_ANRESTART  0x0200
#define BMCR_DEFAULT    0x1140          /* AN on, full duplex, 1000 */
#define BMSR_BASE       0x7949          /* 100/10 HD/FD, ext status, ... */
#define BMSR_ANDONE     0x0020
#define BMSR_LINK       0x0004
#define ANAR_DEFAULT    0x01e1
#define LPA_ALL         0x45e1          /* ACK, 100/10 HD/FD, CSMA */
#define CTRL1000_DEFAULT 0x0300
#define STAT1000_LP_FD  0x0800
#define STAT1000_LP_HD  0x0400
#define STAT1000_RX_OK  0x3000
#define ESTATUS_1000T   0x3000

static inline uint32_t R(HPNeptuneUMacState *s, hwaddr off)
{
    return s->regs[off >> 2];
}

static unsigned hpn_umac_ring_len(HPNeptuneUMacState *s, bool tx)
{
    uint32_t v = R(s, R_RING_SIZE);

    return ((tx ? v >> 24 : v >> 16) & 0xff) * 4 + 4;
}

static void hpn_umac_update_irq(HPNeptuneUMacState *s)
{
    uint32_t v = R(s, R_INT);
    bool level = ((v & INT_TX) && (v & INT_TX_EN)) ||
                 ((v & INT_RX) && (v & INT_RX_EN)) ||
                 ((v & INT_OTHER) && (v & INT_OTHER_EN));

    trace_hpn_umac_irq(v, level);
    qemu_set_irq(s->irq, level);
}

/* ------------------------------------------------------------------ */
/* PHY                                                                 */

static bool hpn_phy_link(HPNeptuneUMacState *s)
{
    return !(s->phy_std[0] & BMCR_PDOWN) &&
           !qemu_get_queue(s->nic)->link_down;
}

static bool hpn_phy_an_done(HPNeptuneUMacState *s)
{
    return hpn_phy_link(s) && (s->phy_std[0] & BMCR_ANEN);
}

static void hpn_phy_reset(HPNeptuneUMacState *s)
{
    memset(s->phy_std, 0, sizeof(s->phy_std));
    s->phy_std[0] = BMCR_DEFAULT;
    s->phy_std[4] = ANAR_DEFAULT;
    s->phy_std[9] = CTRL1000_DEFAULT;
    s->phy_r10 = 0;
    s->mmd_ctrl = 0;
    s->mmd_addr = 0;
}

static uint16_t *hpn_phy_paged(HPNeptuneUMacState *s, unsigned reg)
{
    unsigned page = (s->phy_r10 >> 8) & (HPN_PHY_PAGES - 1);

    return &s->phy_paged[page * HPN_PHY_PAGED_REGS + (reg - 0x11)];
}

/* MMD data access through reg 14; post-increment for functions 2 and 3 */
static uint16_t hpn_phy_mmd(HPNeptuneUMacState *s, bool wr, uint16_t v)
{
    unsigned devad = s->mmd_ctrl & 0x1f;
    unsigned addr = s->mmd_addr;
    uint16_t r = 0;

    if (devad == 7 && addr < HPN_PHY_MMD7_REGS) {
        if (wr) {
            /* 7.0x3d: link partner EEE ability, read-only */
            if (addr != 0x3d) {
                s->mmd7[addr] = v;
            }
        } else {
            r = s->mmd7[addr];
        }
    }
    if ((s->mmd_ctrl >> 14) >= 2) {
        s->mmd_addr++;
    }
    return r;
}

static uint16_t hpn_phy_read(HPNeptuneUMacState *s, unsigned reg)
{
    bool an = hpn_phy_an_done(s);

    switch (reg) {
    case 0x00:
        return s->phy_std[0];
    case 0x01:
        return BMSR_BASE | (hpn_phy_link(s) ? BMSR_LINK : 0) |
               (an ? BMSR_ANDONE : 0);
    case 0x02:
        return s->phy_id >> 16;
    case 0x03:
        return s->phy_id & 0xffff;
    case 0x04:
    case 0x09:
        return s->phy_std[reg];
    case 0x05:
        return an ? LPA_ALL : 0;
    case 0x06:
        return an ? 0x0001 : 0;         /* partner AN able */
    case 0x0a:
        if (!an) {
            return 0;
        }
        return STAT1000_RX_OK |
               (s->gigabit ? STAT1000_LP_FD | STAT1000_LP_HD : 0);
    case 0x0d:
        return s->mmd_ctrl;
    case 0x0e:
        if ((s->mmd_ctrl >> 14) == 0) {
            return s->mmd_addr;
        }
        return hpn_phy_mmd(s, false, 0);
    case 0x0f:
        return ESTATUS_1000T;
    case 0x10:
        return s->phy_r10;
    case 0x11 ... 0x1f:
        return *hpn_phy_paged(s, reg);
    default:
        return 0;
    }
}

static void hpn_phy_write(HPNeptuneUMacState *s, unsigned reg, uint16_t v)
{
    switch (reg) {
    case 0x00:
        if (v & BMCR_RESET) {
            hpn_phy_reset(s);
        } else {
            /* restart AN self-clears: negotiation is instantaneous */
            s->phy_std[0] = v & ~BMCR_ANRESTART;
        }
        break;
    case 0x04:
    case 0x09:
        s->phy_std[reg] = v;
        break;
    case 0x0d:
        s->mmd_ctrl = v;
        break;
    case 0x0e:
        if ((s->mmd_ctrl >> 14) == 0) {
            s->mmd_addr = v;
        } else {
            hpn_phy_mmd(s, true, v);
        }
        break;
    case 0x10:
        s->phy_r10 = v;
        break;
    case 0x11 ... 0x1f:
        *hpn_phy_paged(s, reg) = v;
        break;
    default:
        /* read-only status/ID registers */
        break;
    }
}

static void hpn_umac_mdio(HPNeptuneUMacState *s)
{
    uint32_t ctl = R(s, R_MII);
    unsigned phy = (ctl >> 16) & 0x1f;
    unsigned reg = ctl & 0x1f;
    bool present = phy == s->phy_addr;

    if (ctl & MII_READ) {
        uint16_t v = present ? hpn_phy_read(s, reg) : 0xffff;

        s->regs[R_MII_DATA >> 2] = v;
        trace_hpn_umac_mdio_read(phy, reg, (s->phy_r10 >> 8) & 0x3f, v);
    } else {
        uint16_t v = R(s, R_MII_DATA);

        trace_hpn_umac_mdio_write(phy, reg, (s->phy_r10 >> 8) & 0x3f, v);
        if (present) {
            hpn_phy_write(s, reg, v);
        }
    }
    s->regs[R_MII >> 2] = ctl & ~MII_BUSY;
}

/* ------------------------------------------------------------------ */
/* DMA                                                                 */

static void hpn_desc_read(dma_addr_t a, uint32_t *buf, uint16_t *st,
                          uint16_t *cnt)
{
    uint8_t d[8];

    dma_memory_read(&address_space_memory, a, d, sizeof(d),
                    MEMTXATTRS_UNSPECIFIED);
    *buf = ldl_be_p(d);
    *st = lduw_be_p(d + 4);
    *cnt = lduw_be_p(d + 6);
}

static void hpn_desc_write16(dma_addr_t a, uint16_t v)
{
    uint8_t d[2];

    stw_be_p(d, v);
    dma_memory_write(&address_space_memory, a, d, sizeof(d),
                     MEMTXATTRS_UNSPECIFIED);
}

static bool hpn_umac_bridged(HPNeptuneUMacState *s);
static void hpn_umac_exchange(HPNeptuneUMacState *s, char kind,
                              const uint8_t *frame, uint32_t len);

static void hpn_umac_tx(HPNeptuneUMacState *s)
{
    unsigned n = hpn_umac_ring_len(s, true);
    uint8_t frame[FRAME_MAX];
    bool done = false;

    if (!(R(s, R_CONFIG) & CFG_TXEN)) {
        return;
    }
    for (unsigned i = 0; i < n; i++) {
        dma_addr_t d = R(s, R_TX_RING) + (dma_addr_t)s->tx_idx * DESC_SIZE;
        uint32_t addr;
        uint16_t st, cnt;
        unsigned len;

        hpn_desc_read(d, &addr, &st, &cnt);
        if (!(st & DESC_OWN)) {
            break;
        }
        len = cnt;
        if (len > FRAME_MAX) {
            qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-umac: TX count %u "
                          "truncated to %u\n", len, FRAME_MAX);
            len = FRAME_MAX;
        }
        dma_memory_read(&address_space_memory, addr, frame, len,
                        MEMTXATTRS_UNSPECIFIED);
        trace_hpn_umac_tx(s->tx_idx, addr, len);
        if (len && hpn_phy_link(s)) {
            if (hpn_umac_bridged(s)) {
                s->bridge_tx++;
                hpn_umac_exchange(s, 'T', frame, len);
            } else {
                qemu_send_packet(qemu_get_queue(s->nic), frame, len);
            }
        }
        hpn_desc_write16(d + 4, 0);
        s->tx_idx = (s->tx_idx + 1) % n;
        done = true;
    }
    if (done) {
        s->regs[R_INT >> 2] |= INT_TX;
        hpn_umac_update_irq(s);
    }
}

/* the firmware's multicast hash, the firmware + the firmware */
static unsigned hpn_umac_hash(const uint8_t *mac)
{
    uint32_t crc = 0xffffffff;
    unsigned h = 0;

    for (int i = 0; i < 6; i++) {
        uint8_t b = mac[i];

        for (int k = 0; k < 8; k++) {
            uint32_t msb = crc >> 31;

            crc <<= 1;
            if ((b ^ msb) & 1) {
                crc ^= 0x04c11db7;
            }
            b >>= 1;
        }
    }
    for (int k = 0; k < 6; k++) {               /* reverse 6 bits */
        if (crc & (1u << k)) {
            h |= 1u << (5 - k);
        }
    }
    return h;
}

static bool hpn_umac_accept(HPNeptuneUMacState *s, const uint8_t *dst)
{
    static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    uint8_t own[6];

    if (!s->rx_filter || !memcmp(dst, bcast, 6)) {
        return true;
    }
    if (dst[0] & 1) {
        unsigned h = hpn_umac_hash(dst);
        uint32_t w = R(s, h & 32 ? R_HASH_HI : R_HASH_LO);

        return w & (1u << (h & 31));
    }
    stw_be_p(own, R(s, R_MAC_HI));
    stw_be_p(own + 2, R(s, R_MAC_MID));
    stw_be_p(own + 4, R(s, R_MAC_LO));
    return !memcmp(dst, own, 6);
}

static bool hpn_umac_can_receive(NetClientState *nc)
{
    HPNeptuneUMacState *s = qemu_get_nic_opaque(nc);
    dma_addr_t d;
    uint32_t addr;
    uint16_t st, cnt;

    if (!(R(s, R_CONFIG) & CFG_RXEN) || !hpn_phy_link(s)) {
        return true;                    /* receive() drops */
    }
    d = R(s, R_RX_RING) + (dma_addr_t)s->rx_idx * DESC_SIZE;
    hpn_desc_read(d, &addr, &st, &cnt);
    return st & DESC_OWN;
}

/* one frame from the wire (netdev or bridge); 0 = no free descriptor */
static ssize_t hpn_umac_rx_frame(HPNeptuneUMacState *s, const uint8_t *buf,
                                 size_t size)
{
    uint8_t frame[FRAME_MAX + 4];
    dma_addr_t d;
    uint32_t addr, fcs;
    uint16_t st, cnt;
    size_t len;
    unsigned bufsz;

    if (!(R(s, R_CONFIG) & CFG_RXEN) || !hpn_phy_link(s) || size < 14) {
        trace_hpn_umac_rx_drop(size, "rx off, link down or runt");
        return size;
    }
    if (!hpn_umac_accept(s, buf)) {
        trace_hpn_umac_rx_drop(size, "address filter");
        return size;
    }
    d = R(s, R_RX_RING) + (dma_addr_t)s->rx_idx * DESC_SIZE;
    hpn_desc_read(d, &addr, &st, &cnt);
    if (!(st & DESC_OWN)) {
        return 0;                       /* ring full: queue it */
    }
    len = MAX(size, FRAME_MIN);
    bufsz = cnt ? cnt : RX_BUF_DEFAULT;
    if (len + 4 > bufsz || len > FRAME_MAX) {
        trace_hpn_umac_rx_drop(size, "longer than the buffer");
        return size;
    }
    memcpy(frame, buf, size);
    memset(frame + size, 0, len - size);
    fcs = crc32(0, frame, len);
    stl_le_p(frame + len, fcs);
    len += 4;

    dma_memory_write(&address_space_memory, addr, frame, len,
                     MEMTXATTRS_UNSPECIFIED);
    hpn_desc_write16(d + 6, len);
    hpn_desc_write16(d + 4, 0);
    trace_hpn_umac_rx(s->rx_idx, addr, len);
    s->last_rx_len = len;
    s->rx_idx = (s->rx_idx + 1) % hpn_umac_ring_len(s, false);
    s->regs[R_INT >> 2] |= INT_RX;
    hpn_umac_update_irq(s);
    return size;
}

static ssize_t hpn_umac_receive(NetClientState *nc, const uint8_t *buf,
                                size_t size)
{
    return hpn_umac_rx_frame(qemu_get_nic_opaque(nc), buf, size);
}

/* ------------------------------------------------------------------ */
/* lockstep bridge                                                     */

static void hpn_umac_bridge_lost(HPNeptuneUMacState *s, const char *what)
{
    if (!s->bridge_dead) {
        error_report("hp-neptune-umac: network bridge %s; stopping", what);
        s->bridge_dead = true;
        qemu_system_shutdown_request_with_code(SHUTDOWN_CAUSE_HOST_ERROR,
                                               HPN_EXIT_NET_BRIDGE);
    }
}

static bool hpn_umac_bridged(HPNeptuneUMacState *s)
{
    return qemu_chr_fe_backend_connected(&s->bridge);
}

/* RX descriptors the hardware owns, from the current index on */
static unsigned hpn_umac_rx_free(HPNeptuneUMacState *s)
{
    unsigned n = hpn_umac_ring_len(s, false), k;

    if (!(R(s, R_CONFIG) & CFG_RXEN) || !hpn_phy_link(s)) {
        return 0;
    }
    for (k = 0; k < n; k++) {
        dma_addr_t d = R(s, R_RX_RING) +
                       (dma_addr_t)((s->rx_idx + k) % n) * DESC_SIZE;
        uint32_t addr;
        uint16_t st, cnt;

        hpn_desc_read(d, &addr, &st, &cnt);
        if (!(st & DESC_OWN)) {
            break;
        }
    }
    return k;
}

static void hpn_umac_pause(void)
{
    if (icount_enabled()) {
        /* vCPU thread under -icount: stop at this exact instruction count */
        vm_stop(RUN_STATE_PAUSED);
    } else {
        /* qtest / no icount: a synchronous stop could deadlock */
        qemu_system_vmstop_request_prepare();
        qemu_system_vmstop_request(RUN_STATE_PAUSED);
    }
}

static void hpn_umac_arm_poll(HPNeptuneUMacState *s, int64_t at, int64_t now)
{
    if (!at) {
        s->poll_at = 0;
        timer_del(s->poll_timer);
        return;
    }
    s->poll_at = MAX(at, now + 1);
    timer_mod(s->poll_timer, s->poll_at);
}

static void hpn_umac_exchange(HPNeptuneUMacState *s, char kind,
                              const uint8_t *frame, uint32_t len)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint8_t hdr[BRIDGE_HDR], rsp[BRIDGE_RSP], buf[FRAME_MAX];
    unsigned nframes, flags, rx_free;
    int64_t next;

    if (s->bridge_dead) {
        return;
    }
    rx_free = hpn_umac_rx_free(s);
    hdr[0] = kind;
    hdr[1] = hpn_phy_link(s);
    stw_be_p(hdr + 2, MIN(rx_free, 0xffff));
    stl_be_p(hdr + 4, len);
    stq_be_p(hdr + 8, now);
    if (qemu_chr_fe_write_all(&s->bridge, hdr, BRIDGE_HDR) != BRIDGE_HDR ||
        (len && qemu_chr_fe_write_all(&s->bridge, frame, len) != len)) {
        hpn_umac_bridge_lost(s, "write failed");
        return;
    }
    if (qemu_chr_fe_read_all(&s->bridge, rsp, BRIDGE_RSP) != BRIDGE_RSP) {
        hpn_umac_bridge_lost(s, "closed");
        return;
    }
    next = ldq_be_p(rsp);
    nframes = lduw_be_p(rsp + 8);
    flags = lduw_be_p(rsp + 10);
    s->exchanges++;
    trace_hpn_umac_bridge(s->exchanges, kind, len, rx_free, nframes, next,
                          flags, now);
    for (unsigned i = 0; i < nframes; i++) {
        uint8_t lb[4];
        uint32_t flen;

        if (qemu_chr_fe_read_all(&s->bridge, lb, 4) != 4) {
            hpn_umac_bridge_lost(s, "closed");
            return;
        }
        flen = ldl_be_p(lb);
        if (flen > FRAME_MAX) {
            hpn_umac_bridge_lost(s, "sent a frame longer than 2048 bytes");
            return;
        }
        if (flen && qemu_chr_fe_read_all(&s->bridge, buf, flen) != flen) {
            hpn_umac_bridge_lost(s, "closed");
            return;
        }
        s->bridge_rx++;
        if (hpn_umac_rx_frame(s, buf, flen) == 0) {
            s->bridge_rx_dropped++;
            qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-umac: bridge frame "
                          "of %u bytes dropped: no free RX descriptor\n",
                          flen);
        }
    }
    hpn_umac_arm_poll(s, next, now);
    if (flags & BRIDGE_PAUSE) {
        hpn_umac_pause();
    }
}

static void hpn_umac_poll_cb(void *opaque)
{
    HPNeptuneUMacState *s = opaque;

    s->poll_at = 0;
    if (hpn_umac_bridged(s)) {
        hpn_umac_exchange(s, 'P', NULL, 0);
    }
}

static void hpn_umac_set_link(NetClientState *nc)
{
    HPNeptuneUMacState *s = qemu_get_nic_opaque(nc);

    /* the firmware polls BMSR; nothing latches */
    trace_hpn_umac_link(!nc->link_down, hpn_phy_link(s));
}

static void hpn_umac_kick_rx(HPNeptuneUMacState *s)
{
    if (R(s, R_CONFIG) & CFG_RXEN) {
        qemu_flush_queued_packets(qemu_get_queue(s->nic));
    }
}

/* ------------------------------------------------------------------ */
/* registers                                                           */

static uint64_t hpn_umac_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneUMacState *s = opaque;
    uint32_t v;

    switch (off) {
    case R_RING_PTR:
        v = (s->tx_idx << 16) | s->rx_idx;
        break;
    case R_PROMPT:
    case R_CLEAR_ST:
        v = 0;
        break;
    case R_RING_SIZE:
        v = (R(s, off) & 0xffff0000) | (s->last_rx_len & 0xffff);
        break;
    case R_STATUS:
        v = R(s, off) & ~(ST_RX_STOPPED | ST_TX_STOPPED);
        if (!(R(s, R_CONFIG) & CFG_RXEN)) {
            v |= ST_RX_STOPPED;
        }
        if (!(R(s, R_CONFIG) & CFG_TXEN)) {
            v |= ST_TX_STOPPED;
        }
        break;
    default:
        v = R(s, off);
        break;
    }
    trace_hpn_umac_read(off, v);
    return v;
}

static void hpn_umac_write(void *opaque, hwaddr off, uint64_t value,
                           unsigned size)
{
    HPNeptuneUMacState *s = opaque;
    uint32_t v = value;
    uint32_t old = R(s, off);

    trace_hpn_umac_write(off, v);
    switch (off) {
    case R_CONFIG:
        s->regs[off >> 2] = v;
        if ((v & CFG_TXEN) && !(old & CFG_TXEN)) {
            hpn_umac_tx(s);
        }
        if ((v & CFG_RXEN) && !(old & CFG_RXEN)) {
            hpn_umac_kick_rx(s);
        }
        break;
    case R_RING_PTR:
        s->tx_idx = ((v >> 16) & 0x7fff) % hpn_umac_ring_len(s, true);
        s->rx_idx = (v & 0x7fff) % hpn_umac_ring_len(s, false);
        break;
    case R_PROMPT:
        hpn_umac_tx(s);
        hpn_umac_kick_rx(s);
        break;
    case R_CLEAR_ST:
        break;
    case R_RING_SIZE:
        s->regs[off >> 2] = v & 0xffff0000;
        s->tx_idx %= hpn_umac_ring_len(s, true);
        s->rx_idx %= hpn_umac_ring_len(s, false);
        break;
    case R_MAC_HI:
    case R_MAC_MID:
    case R_MAC_LO:
        s->regs[off >> 2] = v & 0xffff;
        break;
    case R_STATUS:
        break;                          /* read-only */
    case R_INT:
        s->regs[off >> 2] = (old & INT_W1C & ~v) | (v & ~INT_W1C);
        hpn_umac_update_irq(s);
        break;
    case R_RX_RING:
        s->regs[off >> 2] = v;
        s->rx_idx = 0;
        break;
    case R_TX_RING:
        s->regs[off >> 2] = v;
        s->tx_idx = 0;
        break;
    case R_MII:
        s->regs[off >> 2] = v;
        if (v & MII_BUSY) {
            hpn_umac_mdio(s);
        }
        break;
    default:
        s->regs[off >> 2] = v;
        break;
    }
}

static const MemoryRegionOps hpn_umac_ops = {
    .read = hpn_umac_read,
    .write = hpn_umac_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_umac_reset(DeviceState *dev)
{
    HPNeptuneUMacState *s = HP_NEPTUNE_UMAC(dev);
    const uint8_t *m = s->conf.macaddr.a;

    memset(s->regs, 0, sizeof(s->regs));
    s->regs[R_MAC_HI >> 2] = lduw_be_p(m);
    s->regs[R_MAC_MID >> 2] = lduw_be_p(m + 2);
    s->regs[R_MAC_LO >> 2] = lduw_be_p(m + 4);
    s->tx_idx = 0;
    s->rx_idx = 0;
    s->last_rx_len = 0;
    hpn_phy_reset(s);
    memset(s->phy_paged, 0, sizeof(s->phy_paged));
    memset(s->mmd7, 0, sizeof(s->mmd7));
    s->poll_at = 0;
    if (s->poll_timer) {
        timer_del(s->poll_timer);
    }
    hpn_umac_update_irq(s);
}

static NetClientInfo hpn_umac_net_info = {
    .type = NET_CLIENT_DRIVER_NIC,
    .size = sizeof(NICState),
    .can_receive = hpn_umac_can_receive,
    .receive = hpn_umac_receive,
    .link_status_changed = hpn_umac_set_link,
};

static void hpn_umac_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneUMacState *s = HP_NEPTUNE_UMAC(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    if (s->phy_addr > 31) {
        error_setg(errp, "hp-neptune-umac: phy-addr must be 0..31");
        return;
    }
    memory_region_init_io(&s->iomem, OBJECT(dev), &hpn_umac_ops, s,
                          TYPE_HP_NEPTUNE_UMAC, HPN_UMAC_MMIO_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);

    qemu_macaddr_default_if_unset(&s->conf.macaddr);
    s->nic = qemu_new_nic(&hpn_umac_net_info, &s->conf,
                          object_get_typename(OBJECT(dev)), dev->id,
                          &dev->mem_reentrancy_guard, s);
    qemu_format_nic_info_str(qemu_get_queue(s->nic), s->conf.macaddr.a);
    s->poll_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_umac_poll_cb, s);
}

static void hpn_umac_unrealize(DeviceState *dev)
{
    HPNeptuneUMacState *s = HP_NEPTUNE_UMAC(dev);

    qemu_del_nic(s->nic);
    timer_free(s->poll_timer);
}

static int hpn_umac_pre_load(void *opaque)
{
    HPNeptuneUMacState *s = opaque;

    s->poll_at = 0;             /* no bridge subsection: no pending poll */
    return 0;
}

static int hpn_umac_post_load(void *opaque, int version_id)
{
    HPNeptuneUMacState *s = opaque;

    if (s->tx_idx >= hpn_umac_ring_len(s, true) ||
        s->rx_idx >= hpn_umac_ring_len(s, false) || s->poll_at < 0) {
        return -EINVAL;
    }
    if (s->poll_at) {
        timer_mod(s->poll_timer, s->poll_at);
    } else {
        timer_del(s->poll_timer);
    }
    return 0;
}

static bool hpn_umac_bridge_needed(void *opaque)
{
    HPNeptuneUMacState *s = opaque;

    return s->poll_at != 0;
}

static const VMStateDescription vmstate_hpn_umac_bridge = {
    .name = TYPE_HP_NEPTUNE_UMAC "/bridge",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = hpn_umac_bridge_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_INT64(poll_at, HPNeptuneUMacState),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn_umac = {
    .name = TYPE_HP_NEPTUNE_UMAC,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_load = hpn_umac_pre_load,
    .post_load = hpn_umac_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, HPNeptuneUMacState, HPN_UMAC_NREGS),
        VMSTATE_UINT32(tx_idx, HPNeptuneUMacState),
        VMSTATE_UINT32(rx_idx, HPNeptuneUMacState),
        VMSTATE_UINT32(last_rx_len, HPNeptuneUMacState),
        VMSTATE_UINT16_ARRAY(phy_std, HPNeptuneUMacState, 16),
        VMSTATE_UINT16(phy_r10, HPNeptuneUMacState),
        VMSTATE_UINT16_ARRAY(phy_paged, HPNeptuneUMacState,
                             HPN_PHY_PAGES * HPN_PHY_PAGED_REGS),
        VMSTATE_UINT16(mmd_ctrl, HPNeptuneUMacState),
        VMSTATE_UINT16(mmd_addr, HPNeptuneUMacState),
        VMSTATE_UINT16_ARRAY(mmd7, HPNeptuneUMacState, HPN_PHY_MMD7_REGS),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_hpn_umac_bridge,
        NULL
    }
};

/* harness controls (QOM) */
static void hpn_umac_get_u64(Object *obj, Visitor *v, const char *name,
                             void *opaque, Error **errp)
{
    HPNeptuneUMacState *s = HP_NEPTUNE_UMAC(obj);
    uint64_t x = 0;

    if (!strcmp(name, "vclock")) {
        x = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    } else if (!strcmp(name, "poll-at")) {
        x = s->poll_at;
    } else if (!strcmp(name, "exchanges")) {
        x = s->exchanges;
    } else if (!strcmp(name, "bridge-rx")) {
        x = s->bridge_rx;
    } else if (!strcmp(name, "bridge-tx")) {
        x = s->bridge_tx;
    } else if (!strcmp(name, "bridge-rx-dropped")) {
        x = s->bridge_rx_dropped;
    }
    visit_type_uint64(v, name, &x, errp);
}

static void hpn_umac_set_poll_at(Object *obj, Visitor *v, const char *name,
                                 void *opaque, Error **errp)
{
    HPNeptuneUMacState *s = HP_NEPTUNE_UMAC(obj);
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint64_t at;

    if (!visit_type_uint64(v, name, &at, errp)) {
        return;
    }
    if (at && (int64_t)at <= now) {
        error_setg(errp, "hp-neptune-umac: poll-at %" PRIu64 " is not in "
                   "the future (vclock %" PRId64 ")", at, now);
        return;
    }
    hpn_umac_arm_poll(s, at, now);
}

static const Property hpn_umac_properties[] = {
    DEFINE_NIC_PROPERTIES(HPNeptuneUMacState, conf),
    DEFINE_PROP_UINT32("phy-addr", HPNeptuneUMacState, phy_addr, 1),
    /* synthetic: the real on-die PHY's id is unknown ("HP" "N1") */
    DEFINE_PROP_UINT32("phy-id", HPNeptuneUMacState, phy_id, 0x48504e31),
    DEFINE_PROP_BOOL("gigabit", HPNeptuneUMacState, gigabit, true),
    DEFINE_PROP_BOOL("rx-filter", HPNeptuneUMacState, rx_filter, true),
    DEFINE_PROP_CHR("bridge", HPNeptuneUMacState, bridge),
};

static void hpn_umac_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    set_bit(DEVICE_CATEGORY_NETWORK, dc->categories);
    dc->desc = "HP neptune Ethernet MAC (UMAC) with internal PHY";
    dc->realize = hpn_umac_realize;
    dc->unrealize = hpn_umac_unrealize;
    dc->vmsd = &vmstate_hpn_umac;
    device_class_set_legacy_reset(dc, hpn_umac_reset);
    device_class_set_props(dc, hpn_umac_properties);
    object_class_property_add(klass, "poll-at", "uint64", &uint64_type_info,
                         hpn_umac_get_u64,
                              hpn_umac_set_poll_at, NULL, NULL);
    for (int i = 0; i < 5; i++) {
        static const char *const ro[] = {
            "vclock", "exchanges", "bridge-rx", "bridge-tx",
            "bridge-rx-dropped",
        };

        object_class_property_add(klass, ro[i], "uint64", &uint64_type_info,
                         hpn_umac_get_u64,
                                  NULL, NULL, NULL);
    }
}

static const TypeInfo hpn_umac_types[] = {
    {
        .name = TYPE_HP_NEPTUNE_UMAC,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(HPNeptuneUMacState),
        .class_init = hpn_umac_class_init,
    },
};

DEFINE_TYPES(hpn_umac_types)
