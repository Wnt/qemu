/*
 * HP "neptune" SoC NAND controller (Color LaserJet MFP M477), register level,
 * with the NAND array served by an external model over a chardev socket.
 *
 * The register protocol was recovered from the firmware's drivers.
 *
 * Controller window 0xE0600000 (32-bit registers, big-endian as the BE8
 * firmware sees them):
 *   +0x00 DMA control: 1, 0, then 6 = start TX (memory -> NAND) or
 *         10 = start RX (NAND -> memory)
 *   +0x04 DMA status: bit0 TX done, bit1 RX done (software clears its bit
 *         with a read-modify-write before starting)
 *   +0x08/+0x0C TX source address / length in 32-bit words
 *   +0x10/+0x14 RX destination address / length in words
 *   +0x1C pin/mode word: timA << 24 | timB << 16 | ctl, ctl bits:
 *         8 CLE (inferred), 9 ALE, 10 CE# (1 = released), 11 RE#, 12 WE#,
 *         14 sequencer/DMA owns the bus, 15 controller drives the data bus,
 *         7:0 PIO data. Firmware values: 0x7800 sequencer/RX, 0xF800 DMA TX,
 *         0xB800 CE asserted idle, 0xBC00 CE released, 0x8800|b -> 0x9800|b
 *         PIO data write (WE# rising edge), 0x9A00|b -> 0x8A00|b -> 0x9A00|b
 *         address byte (ALE + WE# rising edge), 0x1000 -> read +0x28 ->
 *         0x1800 PIO data read (RE# falling edge presents the next byte)
 *   +0x20 command register: cmd | 0x100 issues a command cycle (reset 0x1FF)
 *   +0x28 bits 7:0 PIO read data, bit 8 R/B# (1 = ready)
 *   +0x38 bootloader timing (0xC); others plain storage
 * ECC window 0xE0601000 (bootloader only, used when its config tag 4 = 1,
 * table: tag 4 = 1):
 *   +0x000 control (0x7C7), +0x020 reset (1, 0), +0x01C latch, +0x008 count,
 *   +0x028 status (0x10 / 0x20 = result valid), +0x200 parity words.
 *   Modelled as a register file whose status never reports a valid result,
 *   so the bootloader takes its own software BCH path.
 *
 * NAND command set served (ONFI 1.0 / legacy large-page): FF reset, 90 read
 * id (address 0x00: id bytes, 0x20: "ONFI" if ONFI), EC parameter page,
 * EE/EF get/set features, 00-30 read page, 05-E0 random data out, 80(-85)-10
 * program page, 60-D0 erase block, 70 read status. Page data, program and
 * erase go to the bridge.
 *
 * Timing (all virtual time, QEMU_CLOCK_VIRTUAL; no host time, no timers:
 * the model only compares the clock when the guest polls). R/B# is busy for
 * t-r-ns after a page read (00-30), t-prog-ns after a program (80-10),
 * t-bers-ns after an erase (60-D0), and busy-ns after any other operation
 * (reset, parameter page, features) or any of those three left at 0. A DMA
 * transfer reports done (DMASTAT) len x t-xfer-ns after it starts. All are 0
 * by default: every operation completes at once (as before this option).
 * Read-only QOM statistics: stat-busy-ns, stat-xfer-ns, stat-reads,
 * stat-programs, stat-erases. Without a chardev the chip is absent (data bus
 * reads 0xFF).
 * A power cut reported by the model stops QEMU with exit status 5, a lost
 * bridge with status 6.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qemu/bswap.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "system/runstate.h"
#include "hw/block/hp-neptune-nand.h"
#include "trace.h"

/* controller registers */
#define R_DMACTL    0x00
#define R_DMASTAT   0x04
#define R_TXADDR    0x08
#define R_TXLEN     0x0C
#define R_RXADDR    0x10
#define R_RXLEN     0x14
#define R_PINS      0x1C
#define R_CMD       0x20
#define R_DATA      0x28
#define R_TIMING    0x38

#define DMACTL_GO   (1u << 1)
#define DMACTL_TX   (1u << 2)
#define DMACTL_RX   (1u << 3)
#define DMASTAT_TX  (1u << 0)
#define DMASTAT_RX  (1u << 1)

#define PIN_CLE     (1u << 8)
#define PIN_ALE     (1u << 9)
#define PIN_CE_N    (1u << 10)
#define PIN_RE_N    (1u << 11)
#define PIN_WE_N    (1u << 12)
#define PIN_SEQ     (1u << 14)

#define CMDREG_CLE  (1u << 8)
#define CMDREG_ALE  (1u << 9)

#define DATA_RB     (1u << 8)

/* ECC block */
#define E_STATUS    0x28
#define E_PARITY    0x200

/* NAND status register */
#define NST_FAIL    0x01
#define NST_ARDY    0x20
#define NST_RDY     0x40
#define NST_WP_N    0x80

/* what the data-out path serves */
enum {
    OUT_NONE,
    OUT_PAGE,
    OUT_ID,
    OUT_ONFI_SIG,
    OUT_PARAM,
    OUT_STATUS,
    OUT_FEATURE,
};

/* bridge protocol */
#define NB_REQ_LEN      24
#define NB_RSP_LEN      20
#define NB_VERSION      1
#define NB_OP_HELLO     0x01
#define NB_OP_READ      0x02
#define NB_OP_PROGRAM   0x03
#define NB_OP_ERASE     0x04
#define NB_OP_DIGEST    0x12
#define NB_ST_OK        0
#define NB_ST_FAIL      1
#define NB_ST_POWERCUT  2
#define NB_INFO_LEN     32

#define HPN_EXIT_POWERCUT   5
#define HPN_EXIT_BRIDGE     6
#define HPN_DMA_MAX         (1u << 20)

/* ------------------------------------------------------------------ */
/* bridge client                                                       */

static void hpn_nand_bridge_lost(HPNeptuneNandState *s, const char *what)
{
    if (!s->dead) {
        error_report("hp-neptune-nand: NAND bridge %s; stopping", what);
        s->dead = true;
        qemu_system_shutdown_request_with_code(SHUTDOWN_CAUSE_HOST_ERROR,
                                               HPN_EXIT_BRIDGE);
    }
}

/*
 * One synchronous request/response. Returns the response status (0..255)
 * or -1 if the bridge is gone. The response payload (at most outcap bytes,
 * the rest is an error) goes to out; *outlen receives its length.
 */
static int hpn_nand_rpc(HPNeptuneNandState *s, uint8_t op, uint32_t a0,
                        uint32_t a1, uint32_t a2, const uint8_t *payload,
                        uint32_t plen, uint32_t *v0, uint8_t *out,
                        uint32_t outcap, uint32_t *outlen)
{
    uint8_t hdr[NB_REQ_LEN];
    uint8_t rsp[NB_RSP_LEN];
    uint32_t n;

    if (s->dead || !qemu_chr_fe_backend_connected(&s->chr)) {
        return -1;
    }
    s->seq++;
    hdr[0] = 'N';
    hdr[1] = 'B';
    hdr[2] = op;
    hdr[3] = 0;
    stl_be_p(hdr + 4, s->seq);
    stl_be_p(hdr + 8, a0);
    stl_be_p(hdr + 12, a1);
    stl_be_p(hdr + 16, a2);
    stl_be_p(hdr + 20, plen);
    if (qemu_chr_fe_write_all(&s->chr, hdr, sizeof(hdr)) != sizeof(hdr) ||
        (plen && qemu_chr_fe_write_all(&s->chr, payload, plen) != plen)) {
        hpn_nand_bridge_lost(s, "write failed");
        return -1;
    }
    if (qemu_chr_fe_read_all(&s->chr, rsp, sizeof(rsp)) != sizeof(rsp)) {
        hpn_nand_bridge_lost(s, "closed");
        return -1;
    }
    n = ldl_be_p(rsp + 16);
    if (rsp[0] != 'n' || rsp[1] != 'b' || rsp[2] != op ||
        ldl_be_p(rsp + 4) != s->seq || n > outcap) {
        hpn_nand_bridge_lost(s, "sent a bad response");
        return -1;
    }
    if (n && qemu_chr_fe_read_all(&s->chr, out, n) != n) {
        hpn_nand_bridge_lost(s, "closed");
        return -1;
    }
    if (v0) {
        *v0 = ldl_be_p(rsp + 8);
    }
    if (outlen) {
        *outlen = n;
    }
    return rsp[3];
}

static bool hpn_nand_hello(HPNeptuneNandState *s, Error **errp)
{
    static const char name[] = "hp-neptune-nand";
    uint8_t info[NB_INFO_LEN + HPN_NAND_PARAM_LEN];
    uint32_t n = 0, ver = 0;
    int st;

    st = hpn_nand_rpc(s, NB_OP_HELLO, 0, 0, 0, (const uint8_t *)name,
                      strlen(name), &ver, info, sizeof(info), &n);
    if (st != NB_ST_OK || n < NB_INFO_LEN || ver != NB_VERSION) {
        error_setg(errp, "hp-neptune-nand: NAND bridge HELLO failed "
                   "(status %d, %u bytes, version %u)", st, n, ver);
        return false;
    }
    s->page_size = ldl_be_p(info + 4);
    s->spare_size = ldl_be_p(info + 8);
    s->ppb = ldl_be_p(info + 12);
    s->nblocks = ldl_be_p(info + 16);
    s->row_cycles = info[20];
    s->col_cycles = info[21];
    s->id_len = info[22];
    s->onfi = info[23];
    if (!s->ppb || !s->nblocks || !s->page_size ||
        s->page_size + s->spare_size > HPN_NAND_RAW_MAX ||
        s->row_cycles < 1 || s->row_cycles > 4 ||
        s->col_cycles < 1 || s->col_cycles > 2 ||
        s->id_len > HPN_NAND_ID_MAX ||
        (s->onfi && n < NB_INFO_LEN + HPN_NAND_PARAM_LEN)) {
        error_setg(errp, "hp-neptune-nand: bridge geometry not supported");
        return false;
    }
    memcpy(s->id, info + 24, HPN_NAND_ID_MAX);
    if (s->onfi) {
        memcpy(s->param, info + NB_INFO_LEN, HPN_NAND_PARAM_LEN);
    }
    s->connected = true;
    return true;
}

/* ------------------------------------------------------------------ */
/* NAND chip protocol                                                  */

static uint32_t hpn_nand_raw(HPNeptuneNandState *s)
{
    return s->page_size + s->spare_size;
}

static bool hpn_nand_busy(HPNeptuneNandState *s)
{
    return s->busy_until &&
           qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) < s->busy_until;
}

static void hpn_nand_set_busy_for(HPNeptuneNandState *s, uint32_t ns)
{
    if (!ns) {
        ns = s->busy_ns;
    }
    s->busy_until = ns ? qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + ns : 0;
    s->stat_busy_ns += ns;
}

static void hpn_nand_set_busy(HPNeptuneNandState *s)
{
    hpn_nand_set_busy_for(s, 0);
}

/* DMASTAT as the guest sees it: a transfer still in progress is not done */
static uint32_t hpn_nand_dmastat(HPNeptuneNandState *s)
{
    if (s->dma_pend &&
        qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) >= s->dma_done_at) {
        s->regs[R_DMASTAT / 4] |= s->dma_pend;
        s->dma_pend = 0;
    }
    return s->regs[R_DMASTAT / 4];
}

static uint8_t hpn_nand_status(HPNeptuneNandState *s)
{
    return NST_WP_N | (hpn_nand_busy(s) ? 0 : NST_RDY | NST_ARDY) |
           (s->status & NST_FAIL);
}

static uint32_t hpn_nand_col(HPNeptuneNandState *s)
{
    uint32_t col = 0;

    for (int i = 0; i < s->col_cycles; i++) {
        col |= (uint32_t)s->addr[i] << (8 * i);
    }
    return col;
}

static uint32_t hpn_nand_row(HPNeptuneNandState *s, int first)
{
    uint32_t row = 0;

    for (int i = 0; i < s->row_cycles && first + i < 8; i++) {
        row |= (uint32_t)s->addr[first + i] << (8 * i);
    }
    return row;
}

static void hpn_nand_do_read(HPNeptuneNandState *s)
{
    uint32_t raw = hpn_nand_raw(s), n = 0;
    uint32_t col = hpn_nand_col(s);
    int st;

    s->row = hpn_nand_row(s, s->col_cycles);
    st = hpn_nand_rpc(s, NB_OP_READ, s->row, 0, raw, NULL, 0, NULL,
                      s->page, sizeof(s->page), &n);
    trace_hp_neptune_nand_op("read", s->row, col, raw, st);
    if (st != NB_ST_OK || n != raw) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-nand: read of row 0x%x "
                      "failed (status %d)\n", s->row, st);
        memset(s->page, 0xff, raw);
    }
    s->out_mode = OUT_PAGE;
    s->out_pos = col;
    s->stat_reads++;
    hpn_nand_set_busy_for(s, s->t_r_ns);
}

static void hpn_nand_result(HPNeptuneNandState *s, const char *what, int st,
                            uint32_t busy)
{
    s->status = (st == NB_ST_OK) ? 0 : NST_FAIL;
    if (st == NB_ST_POWERCUT) {
        error_report("hp-neptune-nand: power cut during %s of row 0x%x", what,
                     s->row);
        qemu_system_shutdown_request_with_code(SHUTDOWN_CAUSE_HOST_ERROR,
                                               HPN_EXIT_POWERCUT);
    } else if (st != NB_ST_OK && st != NB_ST_FAIL) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-nand: %s of row 0x%x "
                      "rejected (status %d)\n", what, s->row, st);
    }
    hpn_nand_set_busy_for(s, busy);
}

static void hpn_nand_do_program(HPNeptuneNandState *s)
{
    uint32_t lo = s->in_lo, hi = s->in_hi;
    int st;

    if (hi <= lo) {
        lo = hi = 0;        /* nothing loaded: the page register is all 0xFF */
    }
    st = hpn_nand_rpc(s, NB_OP_PROGRAM, s->row, lo, 0, s->page + lo, hi - lo,
                      NULL, NULL, 0, NULL);
    trace_hp_neptune_nand_op("program", s->row, lo, hi - lo, st);
    s->prog_active = 0;
    s->out_mode = OUT_NONE;
    s->stat_programs++;
    hpn_nand_result(s, "program", st, s->t_prog_ns);
}

static void hpn_nand_do_erase(HPNeptuneNandState *s)
{
    int st;

    s->row = hpn_nand_row(s, 0);
    st = hpn_nand_rpc(s, NB_OP_ERASE, s->row / s->ppb, 0, 0, NULL, 0, NULL,
                      NULL, 0, NULL);
    trace_hp_neptune_nand_op("erase", s->row, 0, 0, st);
    s->out_mode = OUT_NONE;
    s->stat_erases++;
    hpn_nand_result(s, "erase", st, s->t_bers_ns);
}

static void hpn_nand_command(HPNeptuneNandState *s, uint8_t c)
{
    trace_hp_neptune_nand_cmd(c);
    if (!s->connected) {
        return;
    }
    switch (c) {
    case 0xFF:                              /* reset */
        s->cmd = c;
        s->naddr = s->need = 0;
        s->prog_active = 0;
        s->status = 0;
        s->out_mode = OUT_NONE;
        memset(s->features, 0, sizeof(s->features));
        hpn_nand_set_busy(s);
        break;
    case 0x90:                              /* read id */
    case 0xEC:                              /* read parameter page */
    case 0xEE:                              /* get features */
    case 0xEF:                              /* set features */
        s->cmd = c;
        s->naddr = 0;
        s->need = 1;
        s->out_mode = OUT_NONE;
        break;
    case 0x00:                              /* read, first cycle */
        s->cmd = c;
        s->naddr = 0;
        s->need = s->col_cycles + s->row_cycles;
        break;
    case 0x30:                              /* read, second cycle */
        if (s->cmd == 0x00 && s->need && s->naddr >= s->need) {
            hpn_nand_do_read(s);
        } else {
            qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-nand: 0x30 without "
                          "0x00 + address\n");
        }
        break;
    case 0x05:                              /* random data out */
        s->cmd = c;
        s->naddr = 0;
        s->need = s->col_cycles;
        break;
    case 0xE0:
        if (s->cmd == 0x05 && s->naddr >= s->need) {
            s->out_mode = OUT_PAGE;
            s->out_pos = hpn_nand_col(s);
        }
        break;
    case 0x80:                              /* program, first cycle */
        s->cmd = c;
        s->naddr = 0;
        s->need = s->col_cycles + s->row_cycles;
        s->prog_active = 0;
        s->out_mode = OUT_NONE;
        memset(s->page, 0xff, hpn_nand_raw(s));
        s->in_lo = hpn_nand_raw(s);
        s->in_hi = 0;
        break;
    case 0x85:                              /* change write column */
        if (s->prog_active) {
            s->cmd = c;
            s->naddr = 0;
            s->need = s->col_cycles;
        }
        break;
    case 0x10:                              /* program, confirm */
        if (s->prog_active) {
            hpn_nand_do_program(s);
        } else {
            qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-nand: 0x10 without "
                          "0x80 + address\n");
        }
        s->cmd = c;
        break;
    case 0x60:                              /* erase, first cycle */
        s->cmd = c;
        s->naddr = 0;
        s->need = s->row_cycles;
        s->out_mode = OUT_NONE;
        break;
    case 0xD0:                              /* erase, confirm */
        if (s->cmd == 0x60 && s->need && s->naddr >= s->need) {
            hpn_nand_do_erase(s);
        } else {
            qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-nand: 0xD0 without "
                          "0x60 + address\n");
        }
        s->cmd = c;
        break;
    case 0x70:                              /* read status */
        s->out_mode = OUT_STATUS;
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "hp-neptune-nand: NAND command 0x%02x\n", c);
        break;
    }
}

static void hpn_nand_address(HPNeptuneNandState *s, uint8_t a)
{
    trace_hp_neptune_nand_addr(a);
    if (!s->connected) {
        return;
    }
    if (s->naddr < sizeof(s->addr)) {
        s->addr[s->naddr] = a;
    }
    if (s->naddr < 0xff) {
        s->naddr++;
    }
    if (s->naddr != s->need) {
        return;
    }
    switch (s->cmd) {
    case 0x90:
        s->out_mode = (s->addr[0] == 0x20 && s->onfi) ? OUT_ONFI_SIG : OUT_ID;
        s->out_pos = 0;
        break;
    case 0xEC:
        s->out_mode = s->onfi ? OUT_PARAM : OUT_NONE;
        s->out_pos = 0;
        hpn_nand_set_busy(s);
        break;
    case 0xEE:
        s->feat_addr = s->addr[0];
        s->out_mode = OUT_FEATURE;
        s->out_pos = 0;
        hpn_nand_set_busy(s);
        break;
    case 0xEF:
        s->feat_addr = s->addr[0];
        s->feat_n = 0;
        break;
    case 0x80:
        s->row = hpn_nand_row(s, s->col_cycles);
        s->in_pos = hpn_nand_col(s);
        s->prog_active = 1;
        break;
    case 0x85:
        s->in_pos = hpn_nand_col(s);
        s->cmd = 0x80;
        break;
    default:
        break;
    }
}

static uint8_t hpn_nand_data_out(HPNeptuneNandState *s)
{
    uint32_t pos = s->out_pos;
    uint8_t v = 0xff;

    if (!s->connected) {
        return 0xff;
    }
    switch (s->out_mode) {
    case OUT_PAGE:
        v = pos < hpn_nand_raw(s) ? s->page[pos] : 0xff;
        break;
    case OUT_ID:
        v = pos < s->id_len ? s->id[pos] : 0x00;
        break;
    case OUT_ONFI_SIG:
        v = pos < 4 ? "ONFI"[pos] : 0x00;
        break;
    case OUT_PARAM:
        v = s->param[pos % HPN_NAND_PARAM_LEN];
        break;
    case OUT_STATUS:
        return hpn_nand_status(s);
    case OUT_FEATURE:
        v = pos < 4 ? s->features[s->feat_addr * 4 + pos] : 0x00;
        break;
    default:
        return 0xff;
    }
    s->out_pos = pos + 1;
    return v;
}

static void hpn_nand_data_in(HPNeptuneNandState *s, uint8_t b)
{
    if (!s->connected) {
        return;
    }
    if (s->cmd == 0x80 && s->prog_active) {
        if (s->in_pos < hpn_nand_raw(s)) {
            s->page[s->in_pos] = b;
            s->in_lo = MIN(s->in_lo, s->in_pos);
            s->in_hi = MAX(s->in_hi, s->in_pos + 1);
        }
        s->in_pos++;
    } else if (s->cmd == 0xEF && s->naddr >= s->need && s->feat_n < 4) {
        s->feat_in[s->feat_n++] = b;
        if (s->feat_n == 4) {
            memcpy(&s->features[s->feat_addr * 4], s->feat_in, 4);
            hpn_nand_set_busy(s);
        }
    } else {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-nand: data byte 0x%02x "
                      "outside a program/set-features cycle\n", b);
    }
}

/* ------------------------------------------------------------------ */
/* controller                                                          */

static void hpn_nand_pins(HPNeptuneNandState *s, uint32_t v)
{
    uint32_t old = s->pins;

    s->pins = v;
    if ((v & PIN_CE_N) || (v & PIN_SEQ)) {
        return;                 /* chip released, or the sequencer owns it */
    }
    if (!(old & PIN_WE_N) && (v & PIN_WE_N)) {          /* WE# rising */
        if (v & PIN_ALE) {
            hpn_nand_address(s, v & 0xff);
        } else if (v & PIN_CLE) {
            hpn_nand_command(s, v & 0xff);
        } else {
            hpn_nand_data_in(s, v & 0xff);
        }
    }
    if ((old & PIN_RE_N) && !(v & PIN_RE_N)) {          /* RE# falling */
        s->data_latch = hpn_nand_data_out(s);
    }
}

static void hpn_nand_dma(HPNeptuneNandState *s, bool tx)
{
    uint32_t addr = s->regs[(tx ? R_TXADDR : R_RXADDR) / 4];
    uint64_t len = (uint64_t)s->regs[(tx ? R_TXLEN : R_RXLEN) / 4] * 4;
    uint8_t buf[512];
    uint32_t bit = tx ? DMASTAT_TX : DMASTAT_RX;

    trace_hp_neptune_nand_dma(tx ? "tx" : "rx", addr, len);
    uint64_t xfer;

    if (len > HPN_DMA_MAX) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-nand: DMA length %" PRIu64
                      " clipped\n", len);
        len = HPN_DMA_MAX;
    }
    xfer = len;
    if (s->pins & PIN_CE_N) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-nand: DMA with CE# "
                      "released\n");
    }
    while (len) {
        uint32_t n = MIN(len, sizeof(buf));
        MemTxResult r;

        if (tx) {
            r = address_space_read(&address_space_memory, addr,
                                   MEMTXATTRS_UNSPECIFIED, buf, n);
            for (uint32_t i = 0; i < n; i++) {
                hpn_nand_data_in(s, buf[i]);
            }
        } else {
            for (uint32_t i = 0; i < n; i++) {
                buf[i] = hpn_nand_data_out(s);
            }
            r = address_space_write(&address_space_memory, addr,
                                    MEMTXATTRS_UNSPECIFIED, buf, n);
        }
        if (r != MEMTX_OK) {
            qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-nand: DMA %s fault at "
                          "0x%08x\n", tx ? "read" : "write", addr);
        }
        addr += n;
        len -= n;
    }
    if (s->t_xfer_ns && xfer) {
        uint64_t ns = xfer * s->t_xfer_ns;

        /* done when the bus transfer would end; a new DMA restarts it */
        s->dma_done_at = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + ns;
        s->dma_pend |= bit;
        s->regs[R_DMASTAT / 4] &= ~bit;
        s->stat_xfer_ns += ns;
    } else {
        s->regs[R_DMASTAT / 4] |= bit;
    }
}

static uint64_t hpn_nand_ctrl_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneNandState *s = opaque;
    uint64_t v;

    switch (off) {
    case R_DATA:
        v = s->data_latch | (hpn_nand_busy(s) ? 0 : DATA_RB);
        break;
    case R_PINS:
        v = s->pins;
        break;
    case R_DMASTAT:
        v = hpn_nand_dmastat(s);
        break;
    default:
        if (off >= HPN_NAND_NREGS * 4) {
            qemu_log_mask(LOG_UNIMP, "hp-neptune-nand: read +0x%" HWADDR_PRIx
                          "\n", off);
            v = 0;
        } else {
            v = s->regs[off / 4];
        }
        break;
    }
    trace_hp_neptune_nand_reg_read(off, v);
    return v;
}

static void hpn_nand_ctrl_write(void *opaque, hwaddr off, uint64_t v,
                                unsigned size)
{
    HPNeptuneNandState *s = opaque;

    trace_hp_neptune_nand_reg_write(off, v);
    if (off >= HPN_NAND_NREGS * 4) {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-nand: write +0x%" HWADDR_PRIx
                      " = 0x%" PRIx64 "\n", off, v);
        return;
    }
    switch (off) {
    case R_PINS:
        hpn_nand_pins(s, v);
        break;
    case R_CMD:
        s->regs[off / 4] = v;
        if (!(s->pins & PIN_CE_N)) {
            if (v & CMDREG_CLE) {
                hpn_nand_command(s, v & 0xff);
            } else if (v & CMDREG_ALE) {
                hpn_nand_address(s, v & 0xff);
            }
        }
        break;
    case R_DATA:
        break;                  /* read-only */
    case R_DMASTAT:
        s->regs[off / 4] = v & ~s->dma_pend;
        break;
    case R_DMACTL:
        s->regs[off / 4] = v;
        if ((v & (DMACTL_GO | DMACTL_TX)) == (DMACTL_GO | DMACTL_TX)) {
            hpn_nand_dma(s, true);
        } else if ((v & (DMACTL_GO | DMACTL_RX)) == (DMACTL_GO | DMACTL_RX)) {
            hpn_nand_dma(s, false);
        }
        break;
    default:
        s->regs[off / 4] = v;
        break;
    }
}

static uint64_t hpn_nand_ecc_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneNandState *s = opaque;
    uint64_t v = 0;

    /* status and parity never report a valid result: software BCH path */
    if (off != E_STATUS && off < E_PARITY) {
        v = s->ecc_regs[off / 4];
    }
    trace_hp_neptune_nand_ecc_read(off, v);
    return v;
}

static void hpn_nand_ecc_write(void *opaque, hwaddr off, uint64_t v,
                               unsigned size)
{
    HPNeptuneNandState *s = opaque;

    trace_hp_neptune_nand_ecc_write(off, v);
    if (off < HPN_NAND_ECC_NREGS * 4) {
        s->ecc_regs[off / 4] = v;
    }
}

static const MemoryRegionOps hpn_nand_ctrl_ops = {
    .read = hpn_nand_ctrl_read,
    .write = hpn_nand_ctrl_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static const MemoryRegionOps hpn_nand_ecc_ops = {
    .read = hpn_nand_ecc_read,
    .write = hpn_nand_ecc_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

/* ------------------------------------------------------------------ */
/* QOM / vmstate                                                       */

static bool hpn_nand_flash_digest(HPNeptuneNandState *s, uint32_t *gen,
                                  uint8_t *digest)
{
    uint32_t n = 0;
    int st = hpn_nand_rpc(s, NB_OP_DIGEST, 0, 0, 0, NULL, 0, gen, digest, 32,
                          &n);

    return st == NB_ST_OK && n == 32;
}

static int hpn_nand_pre_save(void *opaque)
{
    HPNeptuneNandState *s = opaque;

    s->mig_geom[0] = s->page_size;
    s->mig_geom[1] = s->spare_size;
    s->mig_geom[2] = s->ppb;
    s->mig_geom[3] = s->nblocks;
    s->flash_gen = 0;
    memset(s->flash_digest, 0, sizeof(s->flash_digest));
    if (s->connected && !hpn_nand_flash_digest(s, &s->flash_gen,
                                               s->flash_digest)) {
        error_report("hp-neptune-nand: cannot get the flash digest");
        return -EIO;
    }
    return 0;
}

static int hpn_nand_post_load(void *opaque, int version_id)
{
    HPNeptuneNandState *s = opaque;
    uint8_t digest[32];
    uint32_t gen;

    if (s->mig_geom[0] != s->page_size || s->mig_geom[1] != s->spare_size ||
        s->mig_geom[2] != s->ppb || s->mig_geom[3] != s->nblocks) {
        error_report("hp-neptune-nand: snapshot NAND geometry %u+%u x %u x %u "
                     "differs from the bridge's", s->mig_geom[0],
                     s->mig_geom[1], s->mig_geom[2], s->mig_geom[3]);
        return -EINVAL;
    }
    if (s->connected && s->check_flash) {
        if (!hpn_nand_flash_digest(s, &gen, digest)) {
            error_report("hp-neptune-nand: cannot get the flash digest");
            return -EIO;
        }
        if (memcmp(digest, s->flash_digest, sizeof(digest))) {
            error_report("hp-neptune-nand: the bridge's flash differs from "
                         "the snapshot's (load the matching image first, or "
                         "set check-flash=off)");
            return -EINVAL;
        }
    }
    if (s->naddr > sizeof(s->addr) + 1 || s->feat_n > 4 ||
        s->in_hi > HPN_NAND_RAW_MAX) {
        return -EINVAL;
    }
    return 0;
}

static bool hpn_nand_xfer_needed(void *opaque)
{
    HPNeptuneNandState *s = opaque;

    return s->dma_pend != 0;
}

/* only while a timed DMA is in flight (never with t-xfer-ns = 0) */
static const VMStateDescription vmstate_hpn_nand_xfer = {
    .name = TYPE_HP_NEPTUNE_NAND "/xfer",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = hpn_nand_xfer_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_INT64(dma_done_at, HPNeptuneNandState),
        VMSTATE_UINT32(dma_pend, HPNeptuneNandState),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn_nand = {
    .name = TYPE_HP_NEPTUNE_NAND,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save = hpn_nand_pre_save,
    .post_load = hpn_nand_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(mig_geom, HPNeptuneNandState, 4),
        VMSTATE_UINT32(flash_gen, HPNeptuneNandState),
        VMSTATE_UINT8_ARRAY(flash_digest, HPNeptuneNandState, 32),
        VMSTATE_UINT32_ARRAY(regs, HPNeptuneNandState, HPN_NAND_NREGS),
        VMSTATE_UINT32_ARRAY(ecc_regs, HPNeptuneNandState,
                             HPN_NAND_ECC_NREGS),
        VMSTATE_UINT32(pins, HPNeptuneNandState),
        VMSTATE_UINT8(data_latch, HPNeptuneNandState),
        VMSTATE_UINT8(cmd, HPNeptuneNandState),
        VMSTATE_UINT8(naddr, HPNeptuneNandState),
        VMSTATE_UINT8(need, HPNeptuneNandState),
        VMSTATE_UINT8_ARRAY(addr, HPNeptuneNandState, 8),
        VMSTATE_UINT8(out_mode, HPNeptuneNandState),
        VMSTATE_UINT8(status, HPNeptuneNandState),
        VMSTATE_UINT8(prog_active, HPNeptuneNandState),
        VMSTATE_UINT8(feat_addr, HPNeptuneNandState),
        VMSTATE_UINT8(feat_n, HPNeptuneNandState),
        VMSTATE_UINT8_ARRAY(feat_in, HPNeptuneNandState, 4),
        VMSTATE_UINT8_ARRAY(features, HPNeptuneNandState, 256 * 4),
        VMSTATE_UINT32(row, HPNeptuneNandState),
        VMSTATE_UINT32(out_pos, HPNeptuneNandState),
        VMSTATE_UINT32(in_pos, HPNeptuneNandState),
        VMSTATE_UINT32(in_lo, HPNeptuneNandState),
        VMSTATE_UINT32(in_hi, HPNeptuneNandState),
        VMSTATE_INT64(busy_until, HPNeptuneNandState),
        VMSTATE_UINT8_ARRAY(page, HPNeptuneNandState, HPN_NAND_RAW_MAX),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_hpn_nand_xfer,
        NULL
    }
};

static void hpn_nand_reset(DeviceState *dev)
{
    HPNeptuneNandState *s = HP_NEPTUNE_NAND(dev);

    memset(s->regs, 0, sizeof(s->regs));
    memset(s->ecc_regs, 0, sizeof(s->ecc_regs));
    s->pins = PIN_CE_N | PIN_RE_N | PIN_WE_N;
    s->data_latch = 0;
    s->cmd = 0;
    s->naddr = s->need = 0;
    memset(s->addr, 0, sizeof(s->addr));
    s->out_mode = OUT_NONE;
    s->status = 0;
    s->prog_active = 0;
    s->feat_addr = s->feat_n = 0;
    memset(s->feat_in, 0, sizeof(s->feat_in));
    memset(s->features, 0, sizeof(s->features));
    s->row = s->out_pos = s->in_pos = s->in_lo = s->in_hi = 0;
    s->busy_until = 0;
    s->dma_done_at = 0;
    s->dma_pend = 0;
    memset(s->page, 0xff, sizeof(s->page));
}

static void hpn_nand_init(Object *obj)
{
    HPNeptuneNandState *s = HP_NEPTUNE_NAND(obj);

    object_property_add_uint64_ptr(obj, "stat-busy-ns", &s->stat_busy_ns,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "stat-xfer-ns", &s->stat_xfer_ns,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "stat-reads", &s->stat_reads,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "stat-programs", &s->stat_programs,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "stat-erases", &s->stat_erases,
                                   OBJ_PROP_FLAG_READ);
}

static void hpn_nand_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneNandState *s = HP_NEPTUNE_NAND(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    memory_region_init_io(&s->ctrl, OBJECT(s), &hpn_nand_ctrl_ops, s,
                          "hp-neptune-nand.ctrl", HPN_NAND_CTRL_SIZE);
    memory_region_init_io(&s->ecc, OBJECT(s), &hpn_nand_ecc_ops, s,
                          "hp-neptune-nand.ecc", HPN_NAND_ECC_SIZE);
    sysbus_init_mmio(sbd, &s->ctrl);
    sysbus_init_mmio(sbd, &s->ecc);

    if (qemu_chr_fe_backend_connected(&s->chr)) {
        if (!hpn_nand_hello(s, errp)) {
            return;
        }
        info_report("hp-neptune-nand: chip %u blocks x %u pages x %u+%u, "
                    "id %02x %02x %02x %02x %02x, %s", s->nblocks, s->ppb,
                    s->page_size, s->spare_size, s->id[0], s->id[1], s->id[2],
                    s->id[3], s->id[4], s->onfi ? "ONFI" : "legacy");
    } else {
        warn_report("hp-neptune-nand: no chardev, NAND chip absent");
    }
}

static const Property hpn_nand_properties[] = {
    DEFINE_PROP_CHR("chardev", HPNeptuneNandState, chr),
    DEFINE_PROP_UINT32("busy-ns", HPNeptuneNandState, busy_ns, 0),
    DEFINE_PROP_UINT32("t-r-ns", HPNeptuneNandState, t_r_ns, 0),
    DEFINE_PROP_UINT32("t-prog-ns", HPNeptuneNandState, t_prog_ns, 0),
    DEFINE_PROP_UINT32("t-bers-ns", HPNeptuneNandState, t_bers_ns, 0),
    DEFINE_PROP_UINT32("t-xfer-ns", HPNeptuneNandState, t_xfer_ns, 0),
    DEFINE_PROP_BOOL("check-flash", HPNeptuneNandState, check_flash, true),
};

static void hpn_nand_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->desc = "HP neptune NAND controller (bridged NAND array)";
    dc->realize = hpn_nand_realize;
    dc->vmsd = &vmstate_hpn_nand;
    device_class_set_legacy_reset(dc, hpn_nand_reset);
    device_class_set_props(dc, hpn_nand_properties);
    dc->user_creatable = false;
}

static const TypeInfo hpn_nand_info = {
    .name = TYPE_HP_NEPTUNE_NAND,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneNandState),
    .instance_init = hpn_nand_init,
    .class_init = hpn_nand_class_init,
};

static void hpn_nand_register_types(void)
{
    type_register_static(&hpn_nand_info);
}

type_init(hpn_nand_register_types)
