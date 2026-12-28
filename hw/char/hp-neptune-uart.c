/*
 * HP "neptune" SoC (Color LaserJet MFP M477) UART, two instances at
 * 0xE02C0000 (UART0, debug console of stage 1) and 0xE02C0100.
 *
 * Register map (32-bit, big-endian as the BE8 firmware sees them). Sources:
 * main's driver,
 * stage 1 and stage 2. V = seen in code, I = inferred.
 *
 *   +0x00 line control   RW  3 or 7 (V)
 *   +0x04 RX status      R   bit 0 = RX FIFO empty (V)
 *   +0x08 divisor        RW  round(clk / (16 * baud))  (V)
 *   +0x0c int status     R   latched event bits, not masked by +0x10
 *                        W   write 1 to clear (V)
 *   +0x10 int enable     RW (V)
 *   +0x14 TX data        W   low byte into the TX FIFO (V, all stages)
 *   +0x18 RX data        R   pops the RX FIFO (V)
 *   +0x1c enable         RW  1 at open, 0 at close (V); TX/RX do not depend
 *                            on it (I: stage 2 transmits on UART1 without
 *                            opening it)
 *   +0x20                RW  0 at open (V)
 *   +0x2c TX status      R   bit 0 = TX FIFO not full (V), bit 2 = TX
 *                            FIFO full (V),
 *                            bit 3 = TX busy (V),
 *                            bit 5 = error (V: putc
 *                            returns it; never set)
 *
 * Interrupt status bits, from main's ISR. For each bit n it
 * tests (ien & b) && (istat & b), calls the
 * port's callback with an event number, then writes b to +0x0c. Test
 * order bit 1, 2, 0, 3, 4, 5, 6, then the intc line is acked.
 * The engine link's callback:
 *   bit 0 -> event 1  TX empty: the firmware sends the next queued chunk
 *                     with polled putc. EDGE, latched when the TX FIFO and
 *                     shifter run empty, 10 bit times after the last byte
 *                     was written. Must be edge: ien 0x3d keeps it enabled
 *                     while idle (a level bit would storm), and the ISR's
 *                     W1C comes after the callback refilled the FIFO, so
 *                     the next latch must happen later in time.
 *   bit 1 -> event 0  the firmware (no-op); not enabled on UART1. Never set.
 *   bit 2 -> event 2  RX: the firmware reads one byte at a time until the
 *                     FIFO reports empty. Latched when a byte enters the
 *                     RX FIFO; W1C clears it only if the FIFO is empty
 *                     (I: level-like, so a byte arriving between the
 *                     drain and the W1C is not lost). Threshold 1 byte.
 *   bit 3 -> event 3  counter +0xec4. Set on RX overrun (I).
 *   bit 4 -> event 4  counter +0xec8 (I: framing/parity). Never set.
 *   bit 5 -> event 5  same RX handler (I: RX timeout). Never set.
 *   bit 6 -> event 6  the firmware (no-op); not enabled on UART1. Never set.
 * Interrupt output: level, (int status & int enable) != 0.
 *
 * Timing (QEMU_CLOCK_VIRTUAL only): one byte takes 10 bit times (8N1) at
 * baud = clock-hz / (16 * divisor), i.e.
 *     byte_ns = 160 * max(divisor, 1) * 1e9 / clock-hz
 * (property clock-hz, default 200 MHz = [0xE0210020] 0x190 >> 1 MHz, the
 * value of the MMIO rules). TX bytes reach the chardev at once; the FIFO
 * drains at that rate, which drives +0x2c and the TX-empty bit.
 *
 * Note for determinism: in stream mode (the default) chardev input arrives
 * in host time. For a reproducible -icount run use the lockstep bridge.
 *
 * Lockstep bridge (property bridge=on; on the machine: -M
 * hp-neptune,uart1-bridge=on): the chardev carries a framed, blocking
 * request/response protocol instead of a byte stream; it is this:
 *
 *   request  (QEMU -> peer): u32 BE length | the TX bytes since the last
 *            exchange, sent when the guest writes the frame-end byte
 *            (property bridge-eof, default 0x8a = the engine link's EOF) or
 *            when 256 bytes are buffered;
 *   response (peer -> QEMU): u32 BE length (<= 4096) | reply bytes, read
 *            synchronously inside the TX register write (the vCPU waits;
 *            virtual time does not move).
 * The reply goes into an RX queue of 4096 bytes and is released into the
 * 16-byte RX FIFO on a QEMU_CLOCK_VIRTUAL timer, one byte per byte_ns at
 * the divisor in effect when each byte is scheduled: the first reply byte
 * lands one byte time after the TX line goes idle (the frame's last byte
 * has left the shifter), byte k at idle + (k + 1) * byte_ns. A reply that
 * arrives while earlier bytes are still queued is appended behind them. A
 * byte that finds the FIFO full is lost and sets the overrun bit (as on
 * the wire; there is no flow control on the engine link). No host time is
 * involved, so a run is a pure function of the guest and the peer.
 * Timed bridge: the
 * engine can also talk first. On the printer the DC controller transmits
 * on its own whenever its state changes (a type-1 frame, e.g. the
 * condition-change report 0x00C8 when the sheet has been delivered) and
 * the formatter's RX interrupt takes it; a lockstep peer could only answer.
 * With bridge-timed the framing is extended (all big-endian):
 *   request  u32 length | u8 kind ('T' = the guest sent a frame, 'P' = a
 *            poll the peer asked for), u8 0, u16 0, u64 QEMU_CLOCK_VIRTUAL
 *            ns now, u32 video pages done (hp-neptune-video: pages whose
 *            last colour plane has ended, so the peer can time the page
 *            end on the real raster completion), u32 0 | the TX bytes
 *            since the last exchange (none for a poll unless a frame is
 *            half sent); length = 20 + bytes;
 *   response u32 length | u64 next poll (absolute virtual ns, 0 = none; a
 *            time not in the future means 1 ns from now) | u64 engine /TOP
 *            (absolute virtual ns, 0 = none: hp-neptune-video with
 *            engine-top=on raises /TOP on its armed channels then, as the
 *            engine does when the sheet reaches the drum) | reply bytes;
 *            length = 16 + bytes (16 <= length <= 16 + 4096); a negative
 *            time counts as a lost peer.
 * The next-poll time replaces any pending poll. A poll's reply bytes enter
 * the RX queue like any reply, the first one a byte time after now (or
 * after the TX line goes idle). The pending poll time is migrated (a
 * subsection present only while a poll is pending), so a snapshot taken
 * with a pending poll resumes it; the peer's own state must be restored
 * with it (or the peer answers the poll with nothing). Everything is in
 * virtual time, so runs stay a pure function of the guest and the peer.
 * The peer must be connected before the first exchange (QEMU as socket
 * client of a listening peer, or server=on,wait=on). A lost peer (write
 * error, EOF, or a reply longer than 4096) stops QEMU with exit status 7
 * (HPN_EXIT_UART_BRIDGE); the NAND bridge uses 5 and 6.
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
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "migration/vmstate.h"
#include "qemu/error-report.h"
#include "qemu/bswap.h"
#include "system/runstate.h"
#include "chardev/char-fe.h"
#include "hw/char/hp-neptune-uart.h"
#include "hw/misc/hp-neptune-video.h"
#include "trace.h"

#define U_LCR       0x00
#define U_RXSTAT    0x04
#define U_DIV       0x08
#define U_ISTAT     0x0c
#define U_IEN       0x10
#define U_TX        0x14
#define U_RX        0x18
#define U_ENABLE    0x1c
#define U_REG20     0x20
#define U_TXSTAT    0x2c

#define RXSTAT_EMPTY    (1u << 0)
#define ISTAT_TXE       (1u << 0)   /* event 1 */
#define ISTAT_RX        (1u << 2)   /* event 2 */
#define ISTAT_OVR       (1u << 3)   /* event 3 */
#define ISTAT_MASK      0x7fu
#define TXSTAT_READY    (1u << 0)
#define TXSTAT_FULL     (1u << 2)
#define TXSTAT_BUSY     (1u << 3)

#define HPN_EXIT_UART_BRIDGE    7

static void hpn_uart_update(HPNeptuneUARTState *s)
{
    qemu_set_irq(s->irq, (s->istat & s->ien) != 0);
}

/* 10 bit times at clock-hz / (16 * divisor), in virtual ns */
static int64_t hpn_uart_byte_ns(HPNeptuneUARTState *s)
{
    uint64_t div = s->div ? s->div : 1;

    return muldiv64(160 * div, NANOSECONDS_PER_SECOND, s->clock_hz);
}

static void hpn_uart_rx_push(HPNeptuneUARTState *s, uint8_t c)
{
    if (s->rx_count >= HPN_UART_FIFO) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-uart: RX overrun\n");
        s->istat |= ISTAT_OVR;
        return;
    }
    trace_hpn_uart_rx(c);
    s->rx_fifo[(s->rx_head + s->rx_count) % HPN_UART_FIFO] = c;
    s->rx_count++;
    s->istat |= ISTAT_RX;
}

static int hpn_uart_can_receive(void *opaque)
{
    HPNeptuneUARTState *s = opaque;

    return HPN_UART_FIFO - s->rx_count;
}

static void hpn_uart_receive(void *opaque, const uint8_t *buf, int size)
{
    HPNeptuneUARTState *s = opaque;

    for (int i = 0; i < size; i++) {
        hpn_uart_rx_push(s, buf[i]);
    }
    hpn_uart_update(s);
}

/* a byte has left the shifter */
static void hpn_uart_tx_tick(void *opaque)
{
    HPNeptuneUARTState *s = opaque;

    if (s->tx_count) {
        s->tx_count--;
    }
    if (s->tx_count) {
        s->tx_due += hpn_uart_byte_ns(s);
        timer_mod(s->tx_timer, s->tx_due);
    } else {
        s->tx_due = -1;
        s->istat |= ISTAT_TXE;
        hpn_uart_update(s);
    }
}

/* ------------------------------------------------------------------ */
/* lockstep bridge                                                     */

static void hpn_uart_bridge_lost(HPNeptuneUARTState *s, const char *what)
{
    if (!s->dead) {
        error_report("hp-neptune-uart: UART bridge %s; stopping", what);
        s->dead = true;
        qemu_system_shutdown_request_with_code(SHUTDOWN_CAUSE_HOST_ERROR,
                                               HPN_EXIT_UART_BRIDGE);
    }
}

/* time at which the TX line goes idle (now if it is idle) */
static int64_t hpn_uart_tx_idle_ns(HPNeptuneUARTState *s)
{
    if (!s->tx_count) {
        return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    }
    return s->tx_due + (int64_t)(s->tx_count - 1) * hpn_uart_byte_ns(s);
}

/* a reply byte arrives at the RX pin */
static void hpn_uart_rx_tick(void *opaque)
{
    HPNeptuneUARTState *s = opaque;

    if (s->rxq_count) {
        hpn_uart_rx_push(s, s->rxq[s->rxq_head]);
        s->rxq_head = (s->rxq_head + 1) % HPN_UART_RXQ;
        s->rxq_count--;
        hpn_uart_update(s);
    }
    if (s->rxq_count) {
        s->rx_due += hpn_uart_byte_ns(s);
        timer_mod(s->rx_timer, s->rx_due);
    } else {
        s->rx_due = -1;
    }
}

#define TIMED_REQ_HDR   20
#define TIMED_RSP_HDR   16

static Object *hpn_uart_video(HPNeptuneUARTState *s)
{
    if (!s->video) {
        s->video = object_resolve_path_type("", "hp-neptune-video", NULL);
    }
    return s->video;
}

static uint32_t hpn_uart_video_pages(HPNeptuneUARTState *s)
{
    return hpn_uart_video(s) ? hpn_video_pages_done(s->video) : 0;
}

static void hpn_uart_arm_poll(HPNeptuneUARTState *s, int64_t at, int64_t now)
{
    if (!at) {
        s->poll_at = 0;
        timer_del(s->poll_timer);
        return;
    }
    s->poll_at = MAX(at, now + 1);
    timer_mod(s->poll_timer, s->poll_at);
}

static void hpn_uart_exchange(HPNeptuneUARTState *s, char kind)
{
    uint8_t hdr[4 + TIMED_REQ_HDR], buf[256];
    uint32_t n, len = s->tx_len, hl = 4;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), next = 0, top = 0;

    s->tx_len = 0;
    if (s->dead) {
        return;
    }
    memset(hdr, 0, sizeof(hdr));
    if (s->bridge_timed) {
        hdr[4] = kind;
        stq_be_p(hdr + 8, now);
        stl_be_p(hdr + 16, hpn_uart_video_pages(s));
        hl += TIMED_REQ_HDR;
    }
    stl_be_p(hdr, hl - 4 + len);
    if (qemu_chr_fe_write_all(&s->chr, hdr, hl) != hl ||
        qemu_chr_fe_write_all(&s->chr, s->tx_buf, len) != len) {
        hpn_uart_bridge_lost(s, "write failed");
        return;
    }
    if (qemu_chr_fe_read_all(&s->chr, hdr, 4) != 4) {
        hpn_uart_bridge_lost(s, "closed");
        return;
    }
    n = ldl_be_p(hdr);
    if (s->bridge_timed) {
        uint8_t t[TIMED_RSP_HDR];

        if (n < TIMED_RSP_HDR ||
            qemu_chr_fe_read_all(&s->chr, t, TIMED_RSP_HDR) != TIMED_RSP_HDR) {
            hpn_uart_bridge_lost(s, "sent a short timed reply");
            return;
        }
        next = ldq_be_p(t);
        top = ldq_be_p(t + 8);
        n -= TIMED_RSP_HDR;
        if (next < 0 || top < 0) {
            hpn_uart_bridge_lost(s, "sent a negative time");
            return;
        }
    }
    if (n > HPN_UART_RXQ) {
        hpn_uart_bridge_lost(s, "sent a reply longer than 4096 bytes");
        return;
    }
    s->exchanges++;
    if (kind == 'P') {
        s->polls++;
    }
    trace_hpn_uart_exchange(s->exchanges, len, n);
    if (s->bridge_timed) {
        trace_hpn_uart_timed(kind, now, n, next, top);
        hpn_uart_arm_poll(s, next, now);
        if (top && hpn_uart_video(s)) {
            hpn_video_engine_top(s->video, MAX(top, now + 1));
        }
    }
    while (n) {
        uint32_t k = MIN(n, sizeof(buf));

        if (qemu_chr_fe_read_all(&s->chr, buf, k) != k) {
            hpn_uart_bridge_lost(s, "closed");
            return;
        }
        for (uint32_t i = 0; i < k; i++) {
            if (s->rxq_count == HPN_UART_RXQ) {
                qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-uart: bridge RX "
                              "queue full, reply byte dropped\n");
                continue;
            }
            s->rxq[(s->rxq_head + s->rxq_count) % HPN_UART_RXQ] = buf[i];
            s->rxq_count++;
        }
        n -= k;
    }
    if (s->rxq_count && s->rx_due < 0) {
        s->rx_due = hpn_uart_tx_idle_ns(s) + hpn_uart_byte_ns(s);
        timer_mod(s->rx_timer, s->rx_due);
    }
}

/* the peer's poll time has come: an exchange with no new frame */
static void hpn_uart_poll_cb(void *opaque)
{
    HPNeptuneUARTState *s = opaque;

    s->poll_at = 0;
    if (s->bridge && s->bridge_timed) {
        hpn_uart_exchange(s, 'P');
    }
}

static void hpn_uart_tx(HPNeptuneUARTState *s, uint8_t ch)
{
    if (s->tx_count >= HPN_UART_TXFIFO) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-uart: TX overrun, byte "
                      "0x%02x dropped\n", ch);
        return;
    }
    if (!s->bridge) {
        qemu_chr_fe_write_all(&s->chr, &ch, 1);
    }
    if (!s->tx_count++) {
        s->tx_due = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                    hpn_uart_byte_ns(s);
        timer_mod(s->tx_timer, s->tx_due);
    }
    if (s->bridge) {
        s->tx_buf[s->tx_len++] = ch;
        if (ch == s->bridge_eof || s->tx_len == HPN_UART_TXBUF) {
            hpn_uart_exchange(s, 'T');
        }
    }
}

static uint32_t hpn_uart_read_word(HPNeptuneUARTState *s, hwaddr off)
{
    uint32_t v = 0;

    switch (off) {
    case U_LCR:
        v = s->lcr;
        break;
    case U_RXSTAT:
        v = s->rx_count ? 0 : RXSTAT_EMPTY;
        break;
    case U_DIV:
        v = s->div;
        break;
    case U_ISTAT:
        v = s->istat;
        break;
    case U_IEN:
        v = s->ien;
        break;
    case U_TX:
        break;
    case U_RX:
        if (s->rx_count) {
            v = s->rx_fifo[s->rx_head];
            s->rx_head = (s->rx_head + 1) % HPN_UART_FIFO;
            s->rx_count--;
            qemu_chr_fe_accept_input(&s->chr);
        }
        break;
    case U_ENABLE:
        v = s->enable;
        break;
    case U_REG20:
        v = s->reg20;
        break;
    case U_TXSTAT:
        v = s->tx_count >= HPN_UART_TXFIFO ? TXSTAT_FULL : TXSTAT_READY;
        if (s->tx_count) {
            v |= TXSTAT_BUSY;
        }
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "hp-neptune-uart: read of offset 0x%"
                      HWADDR_PRIx "\n", off);
        break;
    }
    trace_hpn_uart_read(off, v);
    return v;
}

/*
 * Byte and halfword accesses: reads return the big-endian byte lane of the
 * register word; a narrow write to TX sends the written byte, to any other
 * register it is taken as the whole (zero-extended) value.
 */
static uint64_t hpn_uart_read(void *opaque, hwaddr off, unsigned size)
{
    uint32_t v = hpn_uart_read_word(opaque, off & ~3);

    if (size < 4) {
        v = extract32(v, 8 * (4 - size - (off & 3)), 8 * size);
    }
    return v;
}

static void hpn_uart_write(void *opaque, hwaddr off, uint64_t value,
                           unsigned size)
{
    HPNeptuneUARTState *s = opaque;
    uint32_t v = value;

    if (size < 4) {
        if ((off & ~3) != U_TX) {
            qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-uart: %u-byte write "
                          "to offset 0x%" HWADDR_PRIx "\n", size, off);
        }
        off &= ~3;
    }
    trace_hpn_uart_write(off, v);
    switch (off) {
    case U_LCR:
        s->lcr = v;
        break;
    case U_DIV:
        s->div = v;
        break;
    case U_ISTAT:
        s->istat &= ~v;
        if (s->rx_count) {
            s->istat |= ISTAT_RX;       /* data still waiting */
        }
        break;
    case U_IEN:
        s->ien = v;
        break;
    case U_TX:
        hpn_uart_tx(s, v);
        break;
    case U_ENABLE:
        s->enable = v;
        break;
    case U_REG20:
        s->reg20 = v;
        break;
    case U_RXSTAT:
    case U_RX:
    case U_TXSTAT:
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-uart: write 0x%08x to "
                      "read-only offset 0x%" HWADDR_PRIx "\n", v, off);
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "hp-neptune-uart: write 0x%08x to offset "
                      "0x%" HWADDR_PRIx "\n", v, off);
        break;
    }
    hpn_uart_update(s);
}

static const MemoryRegionOps hpn_uart_ops = {
    .read = hpn_uart_read,
    .write = hpn_uart_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
};

static void hpn_uart_reset(DeviceState *dev)
{
    HPNeptuneUARTState *s = HP_NEPTUNE_UART(dev);

    s->lcr = 0;
    s->div = 0;
    s->istat = 0;
    s->ien = 0;
    s->enable = 0;
    s->reg20 = 0;
    s->rx_head = 0;
    s->rx_count = 0;
    s->tx_count = 0;
    s->tx_due = -1;
    timer_del(s->tx_timer);
    s->tx_len = 0;
    s->rxq_head = 0;
    s->rxq_count = 0;
    s->rx_due = -1;
    timer_del(s->rx_timer);
    s->poll_at = 0;
    timer_del(s->poll_timer);
    hpn_uart_update(s);
}

static void hpn_uart_init(Object *obj)
{
    HPNeptuneUARTState *s = HP_NEPTUNE_UART(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_uart_ops, s,
                          TYPE_HP_NEPTUNE_UART, HPN_UART_MMIO_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);
    s->tx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_uart_tx_tick, s);
    s->rx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_uart_rx_tick, s);
    s->poll_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_uart_poll_cb, s);
}

static void hpn_uart_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneUARTState *s = HP_NEPTUNE_UART(dev);

    if (!s->clock_hz) {
        error_setg(errp, "hp-neptune-uart: clock-hz must not be 0");
        return;
    }
    if (s->bridge) {
        /* no read handlers: the chardev is read only inside an exchange */
        if (!qemu_chr_fe_backend_connected(&s->chr)) {
            error_setg(errp, "hp-neptune-uart: bridge=on needs a chardev");
        }
        return;
    }
    qemu_chr_fe_set_handlers(&s->chr, hpn_uart_can_receive, hpn_uart_receive,
                             NULL, NULL, s, NULL, true);
}

static int hpn_uart_pre_load(void *opaque)
{
    HPNeptuneUARTState *s = opaque;

    s->poll_at = 0;             /* no poll subsection: no pending poll */
    return 0;
}

static int hpn_uart_post_load(void *opaque, int version_id)
{
    HPNeptuneUARTState *s = opaque;

    if (s->rx_head >= HPN_UART_FIFO || s->rx_count > HPN_UART_FIFO ||
        s->tx_count > HPN_UART_TXFIFO || (s->tx_count && s->tx_due < 0) ||
        s->tx_len >= HPN_UART_TXBUF || s->rxq_head >= HPN_UART_RXQ ||
        s->rxq_count > HPN_UART_RXQ || (s->rxq_count && s->rx_due < 0) ||
        s->poll_at < 0) {
        return -EINVAL;
    }
    if (s->poll_at) {
        timer_mod(s->poll_timer, s->poll_at);
    } else {
        timer_del(s->poll_timer);
    }
    if (version_id < 2) {
        /* v1 had RX on bit 0 and "TX done" on bit 1 */
        s->istat = s->rx_count ? ISTAT_RX : 0;
        s->tx_count = 0;
        s->tx_due = -1;
    }
    if (version_id < 3) {
        s->tx_len = 0;
        s->rxq_head = s->rxq_count = 0;
        s->rx_due = -1;
    }
    s->istat &= ISTAT_MASK;
    if (s->tx_count) {
        timer_mod(s->tx_timer, s->tx_due);
    } else {
        timer_del(s->tx_timer);
    }
    if (s->rxq_count) {
        timer_mod(s->rx_timer, s->rx_due);
    } else {
        s->rx_due = -1;
        timer_del(s->rx_timer);
    }
    return 0;
}

static bool hpn_uart_poll_needed(void *opaque)
{
    HPNeptuneUARTState *s = opaque;

    return s->poll_at != 0;
}

static const VMStateDescription vmstate_hpn_uart_poll = {
    .name = TYPE_HP_NEPTUNE_UART "/poll",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = hpn_uart_poll_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_INT64(poll_at, HPNeptuneUARTState),
        VMSTATE_UINT32(polls, HPNeptuneUARTState),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn_uart = {
    .name = TYPE_HP_NEPTUNE_UART,
    .version_id = 3,
    .minimum_version_id = 1,
    .pre_load = hpn_uart_pre_load,
    .post_load = hpn_uart_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(lcr, HPNeptuneUARTState),
        VMSTATE_UINT32(div, HPNeptuneUARTState),
        VMSTATE_UINT32(istat, HPNeptuneUARTState),
        VMSTATE_UINT32(ien, HPNeptuneUARTState),
        VMSTATE_UINT32(enable, HPNeptuneUARTState),
        VMSTATE_UINT32(reg20, HPNeptuneUARTState),
        VMSTATE_UINT8_ARRAY(rx_fifo, HPNeptuneUARTState, HPN_UART_FIFO),
        VMSTATE_UINT32(rx_head, HPNeptuneUARTState),
        VMSTATE_UINT32(rx_count, HPNeptuneUARTState),
        VMSTATE_UINT32_V(tx_count, HPNeptuneUARTState, 2),
        VMSTATE_INT64_V(tx_due, HPNeptuneUARTState, 2),
        VMSTATE_UINT8_ARRAY_V(tx_buf, HPNeptuneUARTState, HPN_UART_TXBUF, 3),
        VMSTATE_UINT32_V(tx_len, HPNeptuneUARTState, 3),
        VMSTATE_UINT8_ARRAY_V(rxq, HPNeptuneUARTState, HPN_UART_RXQ, 3),
        VMSTATE_UINT32_V(rxq_head, HPNeptuneUARTState, 3),
        VMSTATE_UINT32_V(rxq_count, HPNeptuneUARTState, 3),
        VMSTATE_INT64_V(rx_due, HPNeptuneUARTState, 3),
        VMSTATE_UINT32_V(exchanges, HPNeptuneUARTState, 3),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_hpn_uart_poll,
        NULL
    }
};

static const Property hpn_uart_properties[] = {
    DEFINE_PROP_CHR("chardev", HPNeptuneUARTState, chr),
    DEFINE_PROP_UINT32("clock-hz", HPNeptuneUARTState, clock_hz, 200000000),
    DEFINE_PROP_BOOL("bridge", HPNeptuneUARTState, bridge, false),
    DEFINE_PROP_BOOL("bridge-timed", HPNeptuneUARTState, bridge_timed, false),
    DEFINE_PROP_UINT8("bridge-eof", HPNeptuneUARTState, bridge_eof, 0x8a),
};

static void hpn_uart_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = hpn_uart_realize;
    dc->vmsd = &vmstate_hpn_uart;
    device_class_set_legacy_reset(dc, hpn_uart_reset);
    device_class_set_props(dc, hpn_uart_properties);
    dc->desc = "HP neptune UART";
}

static const TypeInfo hpn_uart_info = {
    .name = TYPE_HP_NEPTUNE_UART,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneUARTState),
    .instance_init = hpn_uart_init,
    .class_init = hpn_uart_class_init,
};

static void hpn_uart_register_types(void)
{
    type_register_static(&hpn_uart_info);
}

type_init(hpn_uart_register_types)
