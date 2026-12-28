/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the Conexant "Scorpio" fax
 * modem at its host interface, and the
 * phone line behind it. V = seen in the firmware's code or data,
 * R = seen in an emulator run, I = inferred.
 *
 * ---- The chip as its host sees it --------------------------------
 * A 6502-type controller plus a fax data pump DSP with the classic
 * Rockwell/Conexant interface memory, and a SmartDAA line interface (SSD on
 * the system side, LSD on the line side of the isolation barrier). The
 * host reaches 64 byte registers over the serial interface (2-byte frames,
 * hp-neptune-faxspi.c):
 *   0x00-0x1f  DSP interface memory (RBUFFER 0x00, TBUFFER 0x10, CONF 0x12,
 *              RAM access 0x18/0x19/0x1c/0x1d, status 0x1e, NEWC 0x1f b0)
 *   0x20-0x31  "GCS" registers: identification, clocks, DSP reset
 * and through them: the DSP RAM, two code memories, and the SSD / LSD
 * register files (mailbox in DSP RAM).
 *
 * Reset values (V):
 *   DSP 0x01=08 02=80 03=10 04=60 05=08 07=80 09=24 0d=02 12=aa 13=90
 *       15=30 1d=03, others 00
 *   GCS 0x22=aa 23=02 27=07, others 00 (0x2e reads 07 after the firmware
 *       wrote it)
 *   SSD 0x00=03 02=31 04=26 05=88 06=01 07=80
 *   LSD 0x00=02 05=e0 06=94 07=bc 08=10 0a=03 0b=f1 0c=f0 11=01
 *
 * Reset and DSP start (V): the
 * firmware pulses the board's reset line (GPIO 0xb of the stage-2 GPIO
 * API; R: that is register 0x54 of the MICCI2 companion chip "device 5",
 * not a SoC pad), then sets up the clocks (0x2d |= 0x0c, 0x31 = 1,
 * 0x2d &= ~0x0c), writes 0x2e = 7, waits 100 ms and expects CONF = 0xaa
 * and the whole reset values. Here:
 *   - the reset input (qdev GPIO "reset", 1 = asserted) returns every
 *     register file to its reset value, clears the RAM and both code
 *     memories, puts the line on hook and holds the DSP;
 *   - the DSP starts when 0x2e is written with bits 2:0 all set (I: clock
 *     enables / reset release); boot-ns later (default 50 ms, I) the
 *     interface memory holds the reset values and the RAM the device
 *     version. Until then registers 0x00-0x1f read 0 and ignore writes;
 *   - auto-reset (property, default on): the board's reset line is not
 *     modelled on this machine yet, so a write that sets 0x2d bits 3:2
 *     stands in for the pulse.
 *     Turn it off when the "reset" input is wired.
 *
 * NEWC (0x1f bit 0, V): set by the host after changing CONF or control
 * bits; the DSP clears it when the new configuration is in effect (the
 * firmware polls 1 ms x 10). Cleared newc-ns (default 200 us, I) after
 * the 0 -> 1 edge. 0x1a bit 7 set at that time is a DSP soft reset
 * (V): the interface memory returns to its reset values,
 * the RAM code stays.
 *
 * DSP RAM (V):
 * address 0x1c | (0x1d & 0x1f) << 8, data 0x18 / 0x19,
 * 0x1d bit 5 = write, bit 7 = go/busy (polled 50 us x 101), 0x1f bit 7 =
 * done (the driver clears it). 16-bit words; the 8-bit accessors use the
 * low byte (V: 8-bit accesses use 0x001-0x7b9, 16-bit ones 0x20c-0xfb1,
 * also at adjacent addresses, so the address unit is the word). An access
 * completes inside the write that sets the go bit.
 * 0x1d bit 6 selects other memories (V):
 *   0x41  read one byte of controller memory at 0x16 | 0x17 << 8 -> 0x18
 *   0x4a  read one 16-bit half of DSP code at half-word address
 *         0x18 | 0x19 << 8 -> 0x18 / 0x19
 *   others (V): a
 *   separate 16-bit store, reads return what was written (I).
 *
 * RAM code download (V). Two files in main, both "DRAM"
 * containers.
 * Per section:
 *   0x14 = command; wait until 0x1b reads the command;
 *   0x16 / 0x17 = load address (low, high);
 *   each data byte: wait for 0x0d bit 1, write 0x10;
 *   0x14 = 0; wait until 0x17 reads 0xff; 0x16 must be the section's
 *   checksum (record byte +6).
 * The checksum is c = rotl8(c, 1) + byte over the data bytes, from 0
 * (recovered by search: all 8 downloadable sections of the two files
 * match their record byte; V). Bytes go to controller memory at the load
 * address (0x4f) or to DSP code at 4 x the load address (0x5f, a 32-bit
 * word per address). That makes the firmware's later read-backs come out
 * of the downloaded data: 0x41 at 0x1003/0x1004 = 04 04 and 0x4a at
 * 0xe003/0xe002 = 0004 0004, the RAM code version "4.4" that main also
 * carries as a string and compares against
 * (V).
 *
 * SSD / LSD mailbox (V): RAM 0x751 = register (bit 7 = LSD),
 * 0x752 = data, 0x750 = command (0x18 read, 0x19 write, others below);
 * the chip clears 0x750 when done, the result of a read is in 0x752.
 * Commands complete mbox-ns (default 100 us, I) after the write of 0x750.
 * It works from ROM, before any download (V: the reset values check
 * reads all SSD and LSD registers first).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include <math.h>
#include "qemu/log.h"
#include "qemu/cutils.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "migration/vmstate.h"
#include "system/runstate.h"
#include "exec/icount.h"
#include "hw/misc/hp-neptune-scorpio.h"
#include "trace.h"

/* DSP interface memory */
#define R_RTSREG    0x08
#define R_TONEDET   0x0b
#define R_LINESTAT  0x0f
#define R_TBUFFER   0x10
#define R_CONF      0x12
#define R_DLCMD     0x14
#define R_ADDR_LO   0x16
#define R_ADDR_HI   0x17
#define R_DATA_LO   0x18
#define R_DATA_HI   0x19
#define R_CTL1A     0x1a
#define R_DLECHO    0x1b
#define R_MEADDL    0x1c
#define R_MECTL     0x1d
#define R_STAT1E    0x1e
#define R_STAT1F    0x1f
#define RTS_BIT     0x01
#define LINESTAT_RI 0x08
#define MECTL_AHI   0x1f
#define MECTL_WR    0x20
#define MECTL_EXT   0x40
#define MECTL_GO    0x80
#define ST1E_RDBF   0x01
#define ST1E_RDBIE  0x04
#define ST1E_TDBE   0x08
#define ST1E_TDBIE  0x20
#define ST1F_NEWC   0x01
#define ST1F_NCIE   0x04
#define ST1F_NSIE   0x10
#define ST1F_NCIA   0x40
#define ST1F_NSIA   0x80        /* also: memory access done */
#define CTL1A_SFRES 0x80
#define CONF_TONE   0x80
#define CONF_DUAL   0x83
/* GCS */
#define R_GCS_GPIO  0x25
#define R_GCS_CLK   0x2d
#define R_GCS_RUN   0x2e
#define GCS_RUN_ALL 0x07

#define DL_BYTES    0x4f
#define DL_WORDS    0x5f

/* DSP RAM */
#define RAM_TONE1       0x280   /* tone generator 1 frequency, low / high */
#define RAM_TONE2       0x282
#define RAM_VERSION     0x6c6
#define RAM_DAA_EV      0x720   /* bit 5: hook command done; bit 7: no loop */
#define RAM_DAA_EV2     0x722   /* bit 0: pulse digit done */
#define RAM_VOLT        0x728   /* line voltage, 10 mV units, low / high */
#define RAM_LOOP        0x72a   /* loop current, 10 uA units */
#define RAM_VDD         0x72e   /* result of mailbox command 0x0d */
#define RAM_PULSE_MAKE  0x73e   /* units of 1.21 ms */
#define RAM_PULSE_BREAK 0x73f
#define RAM_VOLT2       0x742   /* line voltage again (read on hook) */
#define RAM_MBOX_CMD    0x750
#define RAM_MBOX_REG    0x751
#define RAM_MBOX_DATA   0x752
#define DAA_EV_HOOK     0x20
#define DAA_EV_NOLOOP   0x80
#define DAA_EV2_PULSE   0x01
#define MBOX_VDD        0x0d
#define MBOX_HOOK       0x17
#define MBOX_READ       0x18
#define MBOX_WRITE      0x19
#define MBOX_PULSE      0x1a
#define HOOK_OFF        2
#define HOOK_ON         4
/* tone detector coefficient cells: detector k uses +6k */
#define RAM_DET_X       0xaa1   /* first biquad: A3 A2 A1 B2 B1 (Q14) */
#define RAM_DET_Y       0xba1   /* second biquad */
#define RAM_DET_PRE_X   0xab2   /* detector C prefilter */
#define RAM_DET_PRE_Y   0xbb2
#define DSP_FS          7200    /* sample rate, Hz */

#define HPN_SCORPIO_VERSION "160"   /* I: three characters, see above */
#define NS_PER_MS       1000000ll
#define RI_DELAY_NS     (100 * NS_PER_MS)
#define DTMF_MIN_NS     (30 * NS_PER_MS)
#define PULSE_UNIT_NS   1210000ll

static const uint8_t sc_dsp_reset[][2] = {
    { 0x01, 0x08 }, { 0x02, 0x80 }, { 0x03, 0x10 }, { 0x04, 0x60 },
    { 0x05, 0x08 }, { 0x07, 0x80 }, { 0x09, 0x24 }, { 0x0d, 0x02 },
    { 0x12, 0xaa }, { 0x13, 0x90 }, { 0x15, 0x30 }, { 0x1d, 0x03 },
};
static const uint8_t sc_gcs_reset[][2] = {
    { 0x22, 0xaa }, { 0x23, 0x02 }, { 0x27, 0x07 },
};
static const uint8_t sc_ssd_reset[][2] = {
    { 0x00, 0x03 }, { 0x02, 0x31 }, { 0x04, 0x26 }, { 0x05, 0x88 },
    { 0x06, 0x01 }, { 0x07, 0x80 },
};
static const uint8_t sc_lsd_reset[][2] = {
    { 0x00, 0x02 }, { 0x05, 0xe0 }, { 0x06, 0x94 }, { 0x07, 0xbc },
    { 0x08, 0x10 }, { 0x0a, 0x03 }, { 0x0b, 0xf1 }, { 0x0c, 0xf0 },
    { 0x11, 0x01 },
};

static void ln_run(HPNScorpio *c, int64_t now);
static void ln_rearm(HPNScorpio *c, int64_t now);
static void ln_hook(HPNScorpio *c, int64_t now, int off);
static void ln_digit(HPNScorpio *c, int64_t now, char d, const char *how,
                     int64_t dur);
static void ln_log(HPNScorpio *c, int64_t now, const char *fmt, ...)
    G_GNUC_PRINTF(3, 4);
static bool ln_ring_ri(HPNScorpio *c, int64_t now);
static int ln_tones(HPNScorpio *c, int64_t now, uint32_t *f);
static uint32_t ln_volt_mv(HPNScorpio *c);
static uint32_t ln_loop_ua(HPNScorpio *c);
static void pm_event(HPNScorpio *c, int64_t t, const char *s);
static void pm_reset_chip(HPNScorpio *c);
static void pm_rx_flush(HPNScorpio *c);
static void pm_tx_run(HPNScorpio *c, int64_t now);
static void pm_rx_run(HPNScorpio *c, int64_t now);
static void pm_tx_key(HPNScorpio *c, int64_t now, bool on);
static void pm_tx_push(HPNScorpio *c, int64_t now, uint8_t v);
static uint8_t pm_rx_pop(HPNScorpio *c);
static uint8_t pm_linestat(HPNScorpio *c, int64_t now);
static uint8_t pm_hdlcstat(HPNScorpio *c, int64_t now);
static bool pm_v21_heard(HPNScorpio *c, int64_t now);
static void pm_far_drop(HPNScorpio *c, int64_t t, const char *why);

static int64_t sc_now(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static void sc_hash(HPNScorpio *c, const void *p, size_t n)
{
    const uint8_t *b = p;
    uint64_t h = c->trace_hash;

    for (size_t i = 0; i < n; i++) {
        h ^= b[i];
        h *= 0x100000001b3ull;
    }
    c->trace_hash = h;
}

/*
 * Private trace: one line per event with the virtual time, and a running
 * FNV-1a hash over the same data (QOM trace-hash), so two runs can be
 * compared without the file.
 */
static void sc_trace(HPNScorpio *c, int64_t now, char kind, uint32_t a,
                     uint32_t b)
{
    uint64_t w[3] = { (uint64_t)now, (uint64_t)kind << 32 | a, b };

    sc_hash(c, w, sizeof(w));
    c->n_access++;
    if (c->tracef) {
        fprintf(c->tracef, "%" PRId64 " %c %x %x\n", now, kind, a, b);
    }
}

static void sc_trace_text(HPNScorpio *c, int64_t now, const char *s)
{
    uint64_t t = now;

    sc_hash(c, &t, sizeof(t));
    sc_hash(c, s, strlen(s));
    if (c->tracef) {
        fprintf(c->tracef, "%" PRId64 " L %s\n", now, s);
    }
}

static void sc_update_irq(HPNScorpio *c)
{
    uint8_t e = c->reg[R_STAT1E], f = c->reg[R_STAT1F];
    int level = c->dsp_state == HPN_SCORPIO_DSP_RUN &&
                (((e & ST1E_RDBIE) && (e & ST1E_RDBF)) ||
                 ((e & ST1E_TDBIE) && (e & ST1E_TDBE)) ||
                 ((f & ST1F_NCIE) && (f & ST1F_NCIA)) ||
                 ((f & ST1F_NSIE) && (f & ST1F_NSIA)));

    if (level != c->irq_level) {
        c->irq_level = level;
        if (level) {
            c->n_irq++;
        }
        trace_hpn_scorpio_irq(level);
        qemu_set_irq(c->irq, level);
    }
}

static void sc_load(uint8_t *file, const uint8_t (*tab)[2], size_t n)
{
    for (size_t i = 0; i < n; i++) {
        file[tab[i][0]] = tab[i][1];
    }
}

static void sc_dsp_regs_reset(HPNScorpio *c)
{
    memset(c->reg, 0, 0x20);
    sc_load(c->reg, sc_dsp_reset, ARRAY_SIZE(sc_dsp_reset));
}

/* the DSP comes out of reset: interface memory and RAM at ROM defaults */
static void sc_dsp_boot_done(HPNScorpio *c, int64_t now)
{
    const char *v = c->version ? c->version : HPN_SCORPIO_VERSION;

    c->dsp_state = HPN_SCORPIO_DSP_RUN;
    c->n_boot++;
    sc_dsp_regs_reset(c);
    memset(c->ram, 0, sizeof(c->ram));
    memset(c->ext, 0, sizeof(c->ext));
    for (int i = 0; i < 3; i++) {
        c->ram[RAM_VERSION + i] = (uint8_t)(strlen(v) > i ? v[i] : ' ');
    }
    c->newc_at = 0;
    c->mbox_at = 0;
    c->dl_mode = 0;
    c->det_valid = false;
    pm_reset_chip(c);
    sc_trace(c, now, 'B', c->n_boot, 0);
    trace_hpn_scorpio_boot(c->n_boot);
}

/* hardware reset: everything the reset pin returns to its default */
static void sc_chip_reset(HPNScorpio *c, int64_t now)
{
    memset(c->reg, 0, sizeof(c->reg));
    memset(c->ssd, 0, sizeof(c->ssd));
    memset(c->lsd, 0, sizeof(c->lsd));
    memset(c->ram, 0, sizeof(c->ram));
    memset(c->ext, 0, sizeof(c->ext));
    memset(c->ccode, 0, sizeof(c->ccode));
    memset(c->dcode, 0, sizeof(c->dcode));
    if (c->present) {
        sc_load(c->reg, sc_gcs_reset, ARRAY_SIZE(sc_gcs_reset));
        sc_load(c->ssd, sc_ssd_reset, ARRAY_SIZE(sc_ssd_reset));
        sc_load(c->lsd, sc_lsd_reset, ARRAY_SIZE(sc_lsd_reset));
    }
    c->dsp_state = HPN_SCORPIO_DSP_HELD;
    c->dsp_ready_at = 0;
    c->newc_at = 0;
    c->mbox_at = 0;
    c->hookflag_at = 0;
    c->pulse_done_at = 0;
    c->dl_mode = 0;
    c->dl_sum = 0;
    c->dl_latched = 0;
    c->dl_addr = 0;
    c->dl_count = 0;
    c->tx_on = 0;
    c->det_valid = false;
    pm_reset_chip(c);
    c->n_reset++;
    sc_trace(c, now, 'Z', c->n_reset, 0);
    trace_hpn_scorpio_reset(c->n_reset);
    if (c->hook) {
        ln_hook(c, now, 0);     /* the line side loses its supply (I) */
    }
    sc_update_irq(c);
}

/* bring time-dependent state up to `now` (called before every access) */
static void sc_sync(HPNScorpio *c, int64_t now)
{
    if (c->dsp_state == HPN_SCORPIO_DSP_BOOTING && now >= c->dsp_ready_at) {
        sc_dsp_boot_done(c, now);
    }
    if (c->newc_at && now >= c->newc_at) {
        /* the pump up to the moment the new configuration takes effect */
        ln_run(c, c->newc_at);
        pm_tx_run(c, c->newc_at);
        pm_rx_run(c, c->newc_at);
        c->newc_at = 0;
        if (c->reg[R_CTL1A] & CTL1A_SFRES) {
            /* soft reset: interface memory to defaults, RAM code kept */
            sc_dsp_regs_reset(c);
            pm_reset_chip(c);
            sc_trace(c, now, 'S', 0, 0);
        }
        pm_rx_flush(c);                 /* the receiver starts again */
        c->reg[R_STAT1F] &= ~ST1F_NEWC;
        if (c->reg[R_STAT1F] & ST1F_NCIE) {
            c->reg[R_STAT1F] |= ST1F_NCIA;
        }
        sc_trace(c, now, 'N', c->reg[R_CONF], 0);
        trace_hpn_scorpio_newc(c->reg[R_CONF]);
    }
    if (c->mbox_at && now >= c->mbox_at) {
        c->mbox_at = 0;
        c->ram[RAM_MBOX_CMD] = 0;
    }
    if (c->hookflag_at && now >= c->hookflag_at) {
        c->hookflag_at = 0;
        c->ram[RAM_DAA_EV] = (c->ram[RAM_DAA_EV] & 0xff) | DAA_EV_HOOK;
    }
    if (c->pulse_done_at && now >= c->pulse_done_at) {
        int64_t t = c->pulse_done_at;

        c->pulse_done_at = 0;
        c->ram[RAM_DAA_EV2] = (c->ram[RAM_DAA_EV2] & 0xff) | DAA_EV2_PULSE;
        ln_run(c, t);
        ln_digit(c, t, c->pulse_digit, "pulse", 0);
    }
    ln_run(c, now);
    pm_tx_run(c, now);
    pm_rx_run(c, now);
    sc_update_irq(c);
}

static void sc_mailbox(HPNScorpio *c, int64_t now)
{
    uint8_t cmd = c->ram[RAM_MBOX_CMD];
    uint8_t a = c->ram[RAM_MBOX_REG];
    uint8_t d = c->ram[RAM_MBOX_DATA];
    uint8_t *file = (a & 0x80) ? c->lsd : c->ssd;
    uint8_t r = a & 0x7f;
    unsigned n;

    c->n_mbox++;
    switch (cmd) {
    case MBOX_READ:
        c->ram[RAM_MBOX_DATA] = file[r];
        d = file[r];
        break;
    case MBOX_WRITE:
        file[r] = d;
        break;
    case MBOX_HOOK:
        if (a == HOOK_OFF) {
            ln_hook(c, now, 1);
        } else if (a == HOOK_ON) {
            ln_hook(c, now, 0);
        } else {
            ln_log(c, now, "daa command 0x17 %u", a);
        }
        c->ram[RAM_DAA_EV] &= 0xff & ~DAA_EV_HOOK;
        c->hookflag_at = now + c->hook_ns;
        break;
    case MBOX_PULSE:
        n = a ? a : 10;
        c->ram[RAM_DAA_EV2] &= 0xff & ~DAA_EV2_PULSE;
        c->pulse_digit = '0' + n % 10;
        c->pulse_done_at = now + 1 + n * PULSE_UNIT_NS *
            ((c->ram[RAM_PULSE_MAKE] & 0xff) + (c->ram[RAM_PULSE_BREAK] & 0xff));
        break;
    case MBOX_VDD:
        c->ram[RAM_VDD] = 330 & 0xff;       /* 3.30 V, 10 mV units (I) */
        c->ram[RAM_VDD + 1] = 330 >> 8;
        break;
    default:
        /* 0x04, 0x10, 0x1b, 0x24, 0x25, 0x27, 0x28, 0x2a: accepted */
        qemu_log_mask(LOG_UNIMP, "hp-neptune-scorpio: mailbox command "
                      "0x%02x (0x%02x, 0x%02x)\n", cmd, a, d);
        break;
    }
    sc_trace(c, now, 'X', cmd << 16 | a << 8 | d, 0);
    trace_hpn_scorpio_mbox(cmd, a, d);
    c->mbox_at = now + c->mbox_ns;
    if (!c->mbox_ns) {
        c->ram[RAM_MBOX_CMD] = 0;
        c->mbox_at = 0;
    }
}

/* cells the line side keeps current */
static void sc_ram_refresh(HPNScorpio *c, uint16_t addr)
{
    uint32_t v;

    switch (addr) {
    case RAM_VOLT: case RAM_VOLT + 1: case RAM_VOLT2: case RAM_VOLT2 + 1:
        v = ln_volt_mv(c) / 10;
        c->ram[addr] = (addr & 1) ? v >> 8 : v & 0xff;
        break;
    case RAM_LOOP: case RAM_LOOP + 1:
        v = ln_loop_ua(c) / 10;
        c->ram[addr] = (addr & 1) ? v >> 8 : v & 0xff;
        break;
    case RAM_DAA_EV:
        if (c->hook && !c->cord) {
            c->ram[addr] = (c->ram[addr] & 0xff) | DAA_EV_NOLOOP;
        }
        break;
    case 0x20c:                         /* eye quality after training */
        c->ram[addr] = c->ppar[HPN_PP_EQM];
        break;
    case 0x70a:                         /* transmit FIFO in / out (I) */
        c->ram[addr] = (c->tx_head + c->tx_count) & 0xff;
        break;
    case 0x70b:
        c->ram[addr] = c->tx_head & 0xff;
        break;
    default:
        break;
    }
}

static void sc_mem_access(HPNScorpio *c, int64_t now)
{
    uint8_t ctl = c->reg[R_MECTL];
    uint16_t addr = (ctl & MECTL_AHI) << 8 | c->reg[R_MEADDL];
    uint16_t v;
    uint32_t a;

    if ((ctl & MECTL_EXT) && (ctl & MECTL_AHI) == 0x01) {
        a = c->reg[R_ADDR_HI] << 8 | c->reg[R_ADDR_LO];
        c->reg[R_DATA_LO] = c->ccode[a];
        sc_trace(c, now, 'c', a, c->ccode[a]);
    } else if ((ctl & MECTL_EXT) && (ctl & MECTL_AHI) == 0x0a) {
        a = c->reg[R_DATA_HI] << 8 | c->reg[R_DATA_LO];
        v = c->dcode[2 * a] | c->dcode[2 * a + 1] << 8;
        c->reg[R_DATA_LO] = v;
        c->reg[R_DATA_HI] = v >> 8;
        sc_trace(c, now, 'd', a, v);
    } else {
        uint16_t *mem = (ctl & MECTL_EXT) ? c->ext : c->ram;

        if (ctl & MECTL_WR) {
            v = c->reg[R_DATA_HI] << 8 | c->reg[R_DATA_LO];
            mem[addr] = v;
            sc_trace(c, now, (ctl & MECTL_EXT) ? 'E' : 'M', addr, v);
            trace_hpn_scorpio_ram(addr, v, 1);
            if (mem == c->ram) {
                if (addr >= 0xaa0 && addr < 0xbc0) {
                    c->det_valid = false;
                }
                if (addr == RAM_MBOX_CMD && (v & 0xff)) {
                    sc_mailbox(c, now);
                }
            }
        } else {
            if (mem == c->ram) {
                sc_ram_refresh(c, addr);
            }
            v = mem[addr];
            c->reg[R_DATA_LO] = v;
            c->reg[R_DATA_HI] = v >> 8;
            sc_trace(c, now, (ctl & MECTL_EXT) ? 'e' : 'm', addr, v);
            trace_hpn_scorpio_ram(addr, v, 0);
        }
    }
    c->reg[R_MECTL] &= ~MECTL_GO;
    c->reg[R_STAT1F] |= ST1F_NSIA;
}

static void sc_download_byte(HPNScorpio *c, uint8_t v)
{
    uint32_t a;

    if (!c->dl_latched) {
        c->dl_addr = c->reg[R_ADDR_HI] << 8 | c->reg[R_ADDR_LO];
        c->dl_latched = 1;
        c->dl_count = 0;
    }
    if (c->dl_mode == DL_BYTES) {
        a = (c->dl_addr + c->dl_count) & (HPN_SCORPIO_CCODE_SIZE - 1);
        c->ccode[a] = v;
    } else {
        a = (4 * c->dl_addr + c->dl_count) & (HPN_SCORPIO_DCODE_SIZE - 1);
        c->dcode[a] = v;
    }
    c->dl_count++;
    c->dl_sum = (uint8_t)((c->dl_sum << 1 | c->dl_sum >> 7) + v);
}

static void sc_download_ctl(HPNScorpio *c, int64_t now, uint8_t v)
{
    if (v == DL_BYTES || v == DL_WORDS) {
        c->dl_mode = v;
        c->dl_sum = 0;
        c->dl_latched = 0;
        c->dl_count = 0;
        c->reg[R_DLECHO] = v;
    } else if (c->dl_mode) {
        /* end of a section: checksum and the done mark */
        c->reg[R_ADDR_LO] = c->dl_sum;
        c->reg[R_ADDR_HI] = 0xff;
        c->reg[R_DLECHO] = 0;
        c->n_download++;
        sc_trace(c, now, 'D', c->dl_mode << 16 | c->dl_addr,
                 c->dl_count << 8 | c->dl_sum);
        trace_hpn_scorpio_download(c->dl_mode, c->dl_addr, c->dl_count,
                                   c->dl_sum);
        c->dl_mode = 0;
    }
}

/* ---- tone generator (dialling) and tone detectors ---- */

static uint32_t sc_tone_hz(HPNScorpio *c, unsigned cell)
{
    uint32_t n = (c->ram[cell] & 0xff) | (c->ram[cell + 1] & 0xff) << 8;

    return (n * DSP_FS + 32768) >> 16;
}

static int sc_near(uint32_t f, const uint16_t *tab)
{
    for (int i = 0; i < 4; i++) {
        uint32_t d = f > tab[i] ? f - tab[i] : tab[i] - f;

        if (d * 50 <= tab[i]) {         /* within 2 % */
            return i;
        }
    }
    return -1;
}

static char sc_dtmf(uint32_t fa, uint32_t fb)
{
    static const uint16_t row[4] = { 697, 770, 852, 941 };
    static const uint16_t col[4] = { 1209, 1336, 1477, 1633 };
    static const char key[4][5] = { "123A", "456B", "789C", "*0#D" };
    int r = sc_near(MIN(fa, fb), row), k = sc_near(MAX(fa, fb), col);

    return r < 0 || k < 0 ? 0 : key[r][k];
}

static void sc_tx_key(HPNScorpio *c, int64_t now, bool on)
{
    uint8_t conf = c->reg[R_CONF];
    char d;

    if (on) {
        if (conf != CONF_TONE && conf != CONF_DUAL) {
            return;
        }
        c->tx_on = 1;
        c->tx_conf = conf;
        c->tx_f1 = sc_tone_hz(c, RAM_TONE1);
        c->tx_f2 = conf == CONF_DUAL ? sc_tone_hz(c, RAM_TONE2) : 0;
        c->tx_at = now;
    } else if (c->tx_on) {
        int64_t dur = now - c->tx_at;

        c->tx_on = 0;
        d = c->tx_conf == CONF_DUAL ? sc_dtmf(c->tx_f1, c->tx_f2) : 0;
        if (d && dur >= DTMF_MIN_NS) {
            ln_digit(c, now, d, "dtmf", dur);
        } else {
            ln_log(c, now, "tone sent %u+%u Hz %" PRId64 " ms", c->tx_f1,
                   c->tx_f2, (int64_t)(dur / NS_PER_MS));
        }
    }
}

/* |H|^2 of one biquad at angular frequency w; cf = A3 A2 A1 B2 B1 in Q14 */
static double sc_biquad_gain2(const uint16_t *cf, double w)
{
    double a3 = (int16_t)cf[0] / 16384.0, a2 = (int16_t)cf[1] / 16384.0;
    double a1 = (int16_t)cf[2] / 16384.0;
    double b2 = (int16_t)cf[3] / 16384.0, b1 = (int16_t)cf[4] / 16384.0;
    double c1 = cos(w), s1 = sin(w), c2 = cos(2 * w), s2 = sin(2 * w);
    double nr = a1 + a2 * c1 + a3 * c2, ni = a2 * s1 + a3 * s2;
    double dr = 1 - b1 * c1 - b2 * c2, di = b1 * s1 + b2 * s2;
    double den = dr * dr + di * di;

    return den < 1e-12 ? 1e12 : (nr * nr + ni * ni) / den;
}

static double sc_det_gain2(HPNScorpio *c, int k, uint32_t hz)
{
    double w = 2 * M_PI * hz / DSP_FS;
    double g = sc_biquad_gain2(&c->ram[RAM_DET_X + 6 * k], w) *
               sc_biquad_gain2(&c->ram[RAM_DET_Y + 6 * k], w);

    if (k == 2) {
        g *= sc_biquad_gain2(&c->ram[RAM_DET_PRE_X], w) *
             sc_biquad_gain2(&c->ram[RAM_DET_PRE_Y], w);
    }
    return g;
}

/* detectors A, B, C -> register 0x0b bits 7, 6, 5 */
static uint8_t sc_tone_detect(HPNScorpio *c, int64_t now)
{
    uint32_t f[4];
    int n = ln_tones(c, now, f);
    uint8_t bits = 0;

    if (pm_v21_heard(c, now)) {
        /* a V.21 channel 2 carrier: mark 1650 Hz, space 1850 Hz */
        f[n++] = 1650;
        f[n++] = 1850;
    }
    if (!n) {
        return 0;
    }
    if (!c->det_valid) {
        for (int k = 0; k < 3; k++) {
            double peak = 0;

            for (uint32_t hz = 50; hz <= 3550; hz += 10) {
                peak = MAX(peak, sc_det_gain2(c, k, hz));
            }
            c->det_peak[k] = peak;
        }
        c->det_valid = true;
    }
    for (int k = 0; k < 3; k++) {
        for (int i = 0; i < n; i++) {
            /* in band: within 6 dB of the detector's peak response */
            if (c->det_peak[k] > 0 &&
                sc_det_gain2(c, k, f[i]) * 4 >= c->det_peak[k]) {
                bits |= 0x80 >> k;
            }
        }
    }
    return bits;
}

/* ---- the data pump ------------------------ */

/*
 * What the firmware's data-path state machines use (V):
 *
 * Mode: CONF (0x12) 0xa8 = V.21 channel 2 (300 bit/s), 0xb1/b2/b4/b8 =
 * V.17 14400/12000/9600/7200, 0x14/0x12/0x11 = V.29 9600/7200/4800, 0x02 /
 * 0x01 = V.27 ter 4800/2400 (V); 0x06 bit 4 = HDLC framing on
 * (V);
 * 0x04
 * bit 4 = FIFOs on, 0x04 bit 0 = short training (V.17); 0x08 bit 0 = RTS;
 * NEWC after every change.
 *
 * Sending (V):
 *   RTS on -> the chip sends the training of the modulation, then raises
 *   CTS (0x0f bit 5). The host writes bytes to 0x10 while 0x01 bit 2
 *   (transmit FIFO half full) is clear; 0x0d bit 1 = FIFO not full (the
 *   page sender fills the FIFO with zeros until that bit clears, so the
 *   FIFO must be finite); 0x1e bit 3 = FIFO empty; RAM 0x70a == 0x70b =
 *   FIFO empty (I: its in / out pointers).
 *   HDLC: THE CHIP DOES THE FRAMING. The host writes address, control and
 *   information bytes only; it sets 0x11 bit 1 (TEOF) around the write of
 *   the last byte and the chip appends the frame check sequence and the
 *   closing flag. With CTS on and nothing to send the chip sends flags
 *   (0x0a bit 1): the host makes the 1 s preamble by waiting 960 ms after
 *   CTS (240 ms on the high-speed channel). 0x14 = 0x61 after a frame was
 *   cut by an empty FIFO (I: the host then clears it and sends the frame
 *   again, V).
 * Receiving (V):
 *   0x0f bit 6 = energy on the line, bit 7 = carrier (after training);
 *   0x0a bit 7 = training succeeded, bit 6 = V.21 flags heard while in a
 *   high-speed mode; RAM 0x20c = eye quality after training (the high byte
 *   must be below a per-speed limit for TCF to pass). The V.21 receiver
 *   also wants tone detector B alone
 *   with the carrier for 200 ms.
 *   Bytes: 0x1e bit 0 = a byte is waiting; its status is 0x0a & 0x39 and
 *   the byte is read from 0x00. HDLC: status 0 = a byte of the frame, the
 *   two frame-check bytes included (the host drops them: length - 2);
 *   0x01 = end of a good frame, 0x21 = end of a frame with a bad check
 *   sequence, 0x08 = overrun. So flags, zero insertion and the check
 *   sequence are the chip's on both directions.
 *
 * The model: FIFOs of 256 bytes out (half = 128; I: 20 ms polls at
 * 14400 bit/s need more than 36) and 4096 in, emptied and filled at the
 * line rate in virtual time, zero insertion counted bit by bit.
 * Training times are those of the ITU recommendations (I): V.17 1393 ms
 * (142 ms short), V.29 253 ms, V.27 ter 708 ms at 4800 and 943 ms at 2400;
 * V.21 RTS to CTS 14 ms and carrier to RLSD 15 ms (I, line parameters
 * v21-cts-ms and rlsd-ms).
 *
 * The far end is a queue of transmissions ("bursts") given by the host as
 * line commands with exact virtual times:
 *   v21 [pre=MS] [post=MS] [FRAMES]
 *       V.21: flags for pre ms (default 1000), the frames, carrier off.
 *       FRAMES = FRAME[/FRAME...], each the hex bytes of address, control
 *       and information (no check sequence); a trailing ! gives the frame
 *       a bad check sequence.
 *   hs MOD [short] [train=MS] DATA
 *       a high-speed carrier: training, then the bytes. MOD = v17-14400,
 *       v17-12000, v17-9600, v17-7200, v29-9600, v29-7200, v29-4800,
 *       v27-4800, v27-2400. DATA = hex, zeros:N (N zero bytes: TCF) or
 *       fill:XX:N.
 *   hs MOD hdlc [short] [train=MS] [pre=MS] [post=MS] FRAMES
 *       the same with HDLC frames (error correction mode), pre default 200.
 *   far off      the far end stops sending and forgets what was queued.
 * A transmission must not start before the one before it ends, nor in the
 * past. What the receiver gets depends on what the firmware has set up at
 * that moment: a high-speed carrier is received only if the receiver is in
 * the same mode with RTS off when the training ends; an HDLC frame only if
 * the receiver was listening at its first byte.
 *
 * To the host: every line event (ln_log) is kept as "SEQ NS text" until
 * acknowledged (QOM events), and with event-stop the VM stops right after
 * the access or timer that logged one, so a host terminal can react at
 * exact virtual times. Sent HDLC frames are events ("tx frame HEX"); raw
 * bytes sent are kept for QOM tx-data.
 */

#define R_RBUFFER       0x00
#define R_FIFOSTAT      0x01
#define R_CTL04         0x04
#define R_CTL06         0x06
#define R_HDLCSTAT      0x0a
#define R_TXSTAT        0x0d
#define R_CTL11         0x11
#define R_ABCODE        0x14
#define FIFOSTAT_TXHF   0x04
#define CTL04_STRN      0x01
#define CTL06_HDLC      0x10
#define HS_SYNCD        0x01    /* end of frame */
#define HS_FLAGS        0x02    /* the transmitter is sending flags */
#define HS_OE           0x08
#define HS_PE           0x20    /* bad frame check sequence */
#define HS_FLAGDT       0x40
#define HS_PNSUC        0x80
#define TXSTAT_TXFNF    0x02
#define CTL11_TEOF      0x02
#define LINESTAT_CTS    0x20
#define LINESTAT_FED    0x40
#define LINESTAT_RLSD   0x80
#define ABCODE_UNDERRUN 0x61
#define CONF_V21        0xa8
#define RAM_EQM         0x20c
#define RAM_TXF_IN      0x70a
#define RAM_TXF_OUT     0x70b
#define V21_MARK_HZ     1650
#define V21_SPACE_HZ    1850
/* HDLC payload in the arena: flags, byte, line bits */
#define PI_SOF          0x01
#define PI_EOF          0x02
#define PI_BAD          0x04
#define PM_EVENTS_MAX   16384

typedef struct HPNPumpMod {
    const char *name;
    uint8_t conf;
    uint32_t bps;
    uint32_t train_ms, short_ms;
} HPNPumpMod;

static const HPNPumpMod pm_mods[] = {
    { "v21",       CONF_V21, 300,   0,    0 },
    { "v27-2400",  0x01,     2400,  943,  0 },
    { "v27-4800",  0x02,     4800,  708,  0 },
    { "v29-4800",  0x11,     4800,  253,  0 },
    { "v29-7200",  0x12,     7200,  253,  0 },
    { "v29-9600",  0x14,     9600,  253,  0 },
    { "v17-7200",  0xb8,     7200,  1393, 142 },
    { "v17-9600",  0xb4,     9600,  1393, 142 },
    { "v17-12000", 0xb2,     12000, 1393, 142 },
    { "v17-14400", 0xb1,     14400, 1393, 142 },
};

static const char *const pm_par_name[HPN_PP_N] = {
    "eqm", "v21-cts-ms", "rlsd-ms",
};
static const uint64_t pm_par_default[HPN_PP_N] = { 0x0800, 14, 15 };

static const HPNPumpMod *pm_mod_by_conf(uint8_t conf)
{
    for (int i = 0; i < ARRAY_SIZE(pm_mods); i++) {
        if (pm_mods[i].conf == conf) {
            return &pm_mods[i];
        }
    }
    return NULL;
}

static const char *pm_conf_name(uint8_t conf)
{
    const HPNPumpMod *m = pm_mod_by_conf(conf);

    return m ? m->name : "?";
}

static int64_t pm_bits_ns(uint64_t bits, uint32_t bps)
{
    return muldiv64(bits, NANOSECONDS_PER_SECOND, bps);
}

/* line bits of one byte sent low bit first after *ones consecutive 1s */
static unsigned pm_stuff(uint8_t b, uint8_t *ones)
{
    unsigned n = 8, run = *ones;

    for (int i = 0; i < 8; i++) {
        if (b >> i & 1) {
            if (++run == 5) {
                n++;
                run = 0;
            }
        } else {
            run = 0;
        }
    }
    *ones = run;
    return n;
}

/* the HDLC frame check sequence of T.30 / X.25: x^16 + x^12 + x^5 + 1 */
static uint16_t pm_crc(uint16_t crc, uint8_t b)
{
    crc ^= b;
    for (int i = 0; i < 8; i++) {
        crc = crc & 1 ? crc >> 1 ^ 0x8408 : crc >> 1;
    }
    return crc;
}

static void pm_kick_cb(void *opaque)
{
    if (!runstate_is_running()) {
        return;
    }
    if (icount_enabled()) {
        vm_stop(RUN_STATE_PAUSED);      /* see hp-neptune-panel.c pause-at */
    } else {
        qemu_system_vmstop_request_prepare();
        qemu_system_vmstop_request(RUN_STATE_PAUSED);
    }
}

/* every line event also goes to the host's event list */
static void pm_event(HPNScorpio *c, int64_t t, const char *s)
{
    if (!c->events) {
        return;
    }
    if (c->events->len >= PM_EVENTS_MAX) {
        g_ptr_array_remove_index(c->events, 0);     /* nobody is reading */
        c->ev_first++;
    }
    g_ptr_array_add(c->events, g_strdup_printf("%" PRIu64 " %" PRId64 " %s",
                    c->ev_first + c->events->len, t, s));
    if (c->event_stop && c->kick_timer && runstate_is_running()) {
        timer_mod(c->kick_timer, sc_now());
    }
}

char *hpn_scorpio_events(HPNScorpio *c)
{
    GString *g = g_string_new(NULL);

    for (guint i = 0; c->events && i < c->events->len; i++) {
        g_string_append(g, g_ptr_array_index(c->events, i));
        g_string_append_c(g, '\n');
    }
    return g_string_free(g, FALSE);
}

/* "ack SEQ": forget the events up to and including SEQ */
bool hpn_scorpio_events_cmd(HPNScorpio *c, const char *cmd, Error **errp)
{
    uint64_t seq;
    const char *end;

    if (!g_str_has_prefix(cmd, "ack ") ||
        qemu_strtou64(cmd + 4, &end, 0, &seq) || *end) {
        error_setg(errp, "hp-neptune-scorpio: events takes 'ack SEQ'");
        return false;
    }
    while (c->events && c->events->len && c->ev_first <= seq) {
        g_ptr_array_remove_index(c->events, 0);
        c->ev_first++;
    }
    return true;
}

char *hpn_scorpio_tx_data(HPNScorpio *c)
{
    char *s = g_malloc(2 * (size_t)c->txcap_len + 1);

    for (uint32_t i = 0; i < c->txcap_len; i++) {
        snprintf(s + 2 * i, 3, "%02x", c->txcap[i]);
    }
    s[2 * (size_t)c->txcap_len] = 0;
    return s;
}

/* "drop N": forget the first N captured bytes */
bool hpn_scorpio_tx_data_cmd(HPNScorpio *c, const char *cmd, Error **errp)
{
    uint64_t n;
    const char *end;

    if (!g_str_has_prefix(cmd, "drop ") ||
        qemu_strtou64(cmd + 5, &end, 0, &n) || *end || n > c->txcap_len) {
        error_setg(errp, "hp-neptune-scorpio: tx-data takes 'drop N', N <= "
                   "%u", c->txcap_len);
        return false;
    }
    memmove(c->txcap, c->txcap + n, c->txcap_len - n);
    c->txcap_len -= n;
    return true;
}

static void pm_capture(HPNScorpio *c, uint8_t b)
{
    if (c->txcap_len >= HPN_PUMP_TXCAP_MAX) {
        return;
    }
    if (c->txcap_len >= c->txcap_cap) {
        c->txcap_cap = MAX(4096, 2 * c->txcap_cap);
        c->txcap = g_realloc(c->txcap, c->txcap_cap);
    }
    c->txcap[c->txcap_len++] = b;
}

/* ---- transmitter ---- */

static void pm_tx_flush(HPNScorpio *c)
{
    c->tx_state = HPN_TX_OFF;
    c->tx_inframe = 0;
    c->tx_frame_end = 0;
    c->tx_frame_len = 0;
    c->tx_frame_bad = 0;
    c->tx_head = c->tx_count = 0;
}

static int64_t pm_tx_free_at(HPNScorpio *c)
{
    return c->tx_base + pm_bits_ns(c->tx_bits, c->tx_bps);
}

static void pm_tx_frame_emit(HPNScorpio *c)
{
    g_autoptr(GString) g = g_string_new(NULL);

    for (uint32_t i = 0; i < c->tx_frame_len; i++) {
        g_string_append_printf(g, "%02x", c->tx_frame[i]);
    }
    ln_log(c, c->tx_frame_end, "tx frame %s%s", g->str,
           c->tx_frame_bad ? " truncated" : "");
    c->tx_frames++;
    c->tx_frame_end = 0;
    c->tx_frame_len = 0;
    c->tx_frame_bad = 0;
}

/* the next FIFO byte goes into the serializer */
static void pm_tx_byte(HPNScorpio *c)
{
    uint8_t b = c->tx_fifo[c->tx_head], eof = c->tx_eof[c->tx_head];

    c->tx_head = (c->tx_head + 1) % HPN_PUMP_TXFIFO;
    c->tx_count--;
    c->tx_bytes++;
    if (!c->tx_hdlc) {
        pm_capture(c, b);
        c->tx_bits += 8;
        return;
    }
    if (!c->tx_inframe) {
        c->tx_inframe = 1;
        c->tx_crc = 0xffff;
        c->tx_ones = 0;
        c->tx_frame_len = 0;
        c->tx_frame_bad = 0;
    }
    if (c->tx_frame_len < HPN_PUMP_FRAME_MAX) {
        c->tx_frame[c->tx_frame_len++] = b;
    } else {
        c->tx_frame_bad = 1;
    }
    c->tx_crc = pm_crc(c->tx_crc, b);
    c->tx_bits += pm_stuff(b, &c->tx_ones);
    if (eof) {
        uint16_t fcs = ~c->tx_crc;

        c->tx_bits += pm_stuff(fcs & 0xff, &c->tx_ones);
        c->tx_bits += pm_stuff(fcs >> 8, &c->tx_ones);
        c->tx_bits += 8;                /* closing flag */
        c->tx_inframe = 0;
        c->tx_frame_end = pm_tx_free_at(c);
    }
}

static void pm_tx_run(HPNScorpio *c, int64_t now)
{
    if (c->tx_state == HPN_TX_TRAIN && now >= c->tx_cts_at) {
        c->tx_state = HPN_TX_ON;
        c->tx_base = c->tx_cts_at;
        c->tx_bits = 0;
    }
    if (c->tx_state != HPN_TX_ON) {
        return;
    }
    for (;;) {
        int64_t t = pm_tx_free_at(c);

        if (t > now) {
            break;
        }
        if (c->tx_frame_end) {
            pm_tx_frame_emit(c);
        }
        if (!c->tx_count) {
            if (c->tx_hdlc && c->tx_inframe) {
                /* the frame is cut: abort sequence, the host is told (I) */
                c->tx_inframe = 0;
                c->reg[R_ABCODE] = ABCODE_UNDERRUN;
                ln_log(c, t, "tx abort: FIFO empty after %u bytes of a frame",
                       c->tx_frame_len);
                c->tx_frame_len = 0;
            }
            break;
        }
        pm_tx_byte(c);
    }
}

/* host write to the transmit buffer (after sc_sync) */
static void pm_tx_push(HPNScorpio *c, int64_t now, uint8_t v)
{
    uint32_t i;

    if (c->tx_state == HPN_TX_OFF) {
        return;
    }
    if (c->tx_count >= HPN_PUMP_TXFIFO) {
        c->tx_overflow++;
        return;
    }
    i = (c->tx_head + c->tx_count) % HPN_PUMP_TXFIFO;
    c->tx_fifo[i] = v;
    c->tx_eof[i] = !!(c->reg[R_CTL11] & CTL11_TEOF);
    c->tx_count++;
    if (c->tx_state == HPN_TX_ON && c->tx_count == 1) {
        int64_t t = pm_tx_free_at(c);

        if (t <= now) {
            /* the serializer was idle: this byte starts now */
            if (!c->tx_hdlc && c->tx_bytes) {
                c->tx_idle_bytes += (now - t) * c->tx_bps /
                                    (8 * NANOSECONDS_PER_SECOND);
            }
            c->tx_base = now;
            c->tx_bits = 0;
            pm_tx_byte(c);
        }
    }
}

/* RTS edge in a data mode */
static void pm_tx_key(HPNScorpio *c, int64_t now, bool on)
{
    const HPNPumpMod *m;
    uint32_t train;

    if (on) {
        m = pm_mod_by_conf(c->reg[R_CONF]);
        if (!m || c->tx_state != HPN_TX_OFF) {
            return;
        }
        train = m->conf == CONF_V21 ? c->ppar[HPN_PP_V21_CTS_MS] :
                (m->short_ms && (c->reg[R_CTL04] & CTL04_STRN)) ?
                m->short_ms : m->train_ms;
        pm_tx_flush(c);
        c->tx_state = HPN_TX_TRAIN;
        c->tx_mconf = m->conf;
        c->tx_bps = m->bps;
        c->tx_hdlc = !!(c->reg[R_CTL06] & CTL06_HDLC);
        c->tx_start = now;
        c->tx_cts_at = now + train * NS_PER_MS;
        c->tx_base = c->tx_cts_at;
        c->tx_bits = 0;
        c->tx_frames = c->tx_bytes = c->tx_idle_bytes = c->tx_overflow = 0;
        ln_log(c, now, "tx on %s hdlc=%u cts=%" PRId64, m->name, c->tx_hdlc,
               c->tx_cts_at);
    } else if (c->tx_state != HPN_TX_OFF) {
        bool cut = c->tx_inframe || c->tx_frame_end || c->tx_count ||
                   (c->tx_state == HPN_TX_ON && pm_tx_free_at(c) > now);

        if (c->tx_hdlc) {
            ln_log(c, now, "tx off %s frames=%u%s", pm_conf_name(c->tx_mconf),
                   c->tx_frames, cut ? " cut" : "");
        } else {
            ln_log(c, now, "tx off %s raw=%u idle=%u overflow=%u%s",
                   pm_conf_name(c->tx_mconf), c->tx_bytes, c->tx_idle_bytes,
                   c->tx_overflow, cut ? " cut" : "");
        }
        pm_tx_flush(c);
    }
}

/* ---- receiver ---- */

static void pm_rx_flush(HPNScorpio *c)
{
    c->rx_head = c->rx_count = 0;
    if (c->nburst) {
        HPNPumpBurst *b = &c->burst[0];

        b->frame_ok = 0;
        if (b->lock_done && b->conf != CONF_V21) {
            b->locked = 0;              /* no second training in a burst */
        }
    }
}

static bool pm_rx_listening(HPNScorpio *c, const HPNPumpBurst *b)
{
    return c->hook && c->dsp_state == HPN_SCORPIO_DSP_RUN &&
           !(c->reg[R_RTSREG] & RTS_BIT) && c->reg[R_CONF] == b->conf &&
           !b->hdlc == !(c->reg[R_CTL06] & CTL06_HDLC);
}

static void pm_rx_push(HPNScorpio *c, uint8_t st, uint8_t byte)
{
    if (c->rx_count >= HPN_PUMP_RXFIFO) {
        /* overrun: this entry is lost, the newest one says so */
        c->rx_fifo[(c->rx_head + c->rx_count - 1) % HPN_PUMP_RXFIFO] |=
            HS_OE << 8;
        return;
    }
    c->rx_fifo[(c->rx_head + c->rx_count) % HPN_PUMP_RXFIFO] = st << 8 | byte;
    c->rx_count++;
}

static uint8_t pm_rx_pop(HPNScorpio *c)
{
    if (c->rx_count) {
        c->rx_last = c->rx_fifo[c->rx_head];
        c->rx_head = (c->rx_head + 1) % HPN_PUMP_RXFIFO;
        c->rx_count--;
    }
    return c->rx_last;
}

static void pm_far_drop(HPNScorpio *c, int64_t t, const char *why)
{
    if (c->nburst) {
        ln_log(c, t, "far end: %u transmission(s) dropped (%s)", c->nburst,
               why);
    }
    c->nburst = 0;
    c->arena_len = 0;
}

static void pm_rx_run(HPNScorpio *c, int64_t now)
{
    while (c->nburst) {
        HPNPumpBurst *b = &c->burst[0];
        const uint8_t *p = c->arena + b->off;

        if (now < b->at) {
            break;
        }
        if (!b->started) {
            b->started = 1;
            ln_log(c, b->at, "far %s on end=%" PRId64, pm_conf_name(b->conf),
                   b->end);
        }
        if (!b->lock_done && now >= b->train_end) {
            b->lock_done = 1;
            b->locked = b->conf == CONF_V21 || pm_rx_listening(c, b);
            if (b->conf != CONF_V21) {
                ln_log(c, b->train_end, "far %s trained: receiver %s",
                       pm_conf_name(b->conf), b->locked ? "locked" :
                       "not listening");
            }
        }
        while (b->lock_done && b->pos < b->len) {
            bool on = b->locked && pm_rx_listening(c, b);

            if (b->hdlc) {
                uint8_t fl = p[b->pos], byte = p[b->pos + 1];
                uint8_t nb = p[b->pos + 2];

                if (b->data_at + pm_bits_ns(b->bits + nb, b->bps) > now) {
                    break;
                }
                b->bits += nb;
                b->pos += 3;
                if (fl & PI_SOF) {
                    b->frame_ok = on;
                } else if (!on) {
                    b->frame_ok = 0;
                }
                if (!b->frame_ok) {
                    b->dropped++;
                } else if (fl & PI_EOF) {
                    pm_rx_push(c, HS_SYNCD | (fl & PI_BAD ? HS_PE : 0), byte);
                    b->delivered++;
                } else {
                    pm_rx_push(c, 0, byte);
                    b->delivered++;
                }
            } else {
                if (b->data_at + pm_bits_ns(b->bits + 8, b->bps) > now) {
                    break;
                }
                b->bits += 8;
                if (on) {
                    pm_rx_push(c, 0, p[b->pos]);
                    b->delivered++;
                } else {
                    b->dropped++;
                }
                b->pos++;
            }
        }
        if (now < b->end || b->pos < b->len) {
            break;
        }
        ln_log(c, b->end, "far %s off delivered=%u dropped=%u",
               pm_conf_name(b->conf), b->delivered, b->dropped);
        c->nburst--;
        memmove(&c->burst[0], &c->burst[1], c->nburst * sizeof(*b));
        if (!c->nburst) {
            c->arena_len = 0;
        }
    }
}

/* the far-end transmission on the line now, if the receiver can hear it */
static const HPNPumpBurst *pm_heard(HPNScorpio *c, int64_t now)
{
    const HPNPumpBurst *b = c->nburst ? &c->burst[0] : NULL;

    if (!b || !b->started || now >= b->end || !c->hook ||
        (c->reg[R_RTSREG] & RTS_BIT)) {
        return NULL;
    }
    return b;
}

static bool pm_v21_heard(HPNScorpio *c, int64_t now)
{
    const HPNPumpBurst *b = pm_heard(c, now);

    return b && b->conf == CONF_V21 &&
           now >= b->at + (int64_t)c->ppar[HPN_PP_RLSD_MS] * NS_PER_MS;
}

/* register 0x0f bits 7:5 */
static uint8_t pm_linestat(HPNScorpio *c, int64_t now)
{
    const HPNPumpBurst *b = pm_heard(c, now);
    uint32_t f[2];
    uint8_t v = c->tx_state == HPN_TX_ON ? LINESTAT_CTS : 0;

    if (b) {
        v |= LINESTAT_FED;
        if (c->reg[R_CONF] != b->conf) {
            return v;
        }
        if (b->conf == CONF_V21 ? pm_v21_heard(c, now) :
            (b->lock_done && b->locked)) {
            v |= LINESTAT_RLSD;
        }
    } else if (!(c->reg[R_RTSREG] & RTS_BIT) && ln_tones(c, now, f)) {
        v |= LINESTAT_FED;
    }
    return v;
}

/* register 0x0a */
static uint8_t pm_hdlcstat(HPNScorpio *c, int64_t now)
{
    const HPNPumpBurst *b = pm_heard(c, now);
    uint8_t v = c->rx_count ? c->rx_fifo[c->rx_head] >> 8 : 0;

    if (c->tx_state == HPN_TX_ON && c->tx_hdlc && !c->tx_inframe &&
        !c->tx_count && pm_tx_free_at(c) <= now) {
        v |= HS_FLAGS;
    }
    if (b && b->conf == CONF_V21) {
        if (c->reg[R_CONF] != CONF_V21 && pm_mod_by_conf(c->reg[R_CONF]) &&
            pm_v21_heard(c, now)) {
            v |= HS_FLAGDT;
        }
    } else if (b && b->lock_done && b->locked && c->reg[R_CONF] == b->conf) {
        v |= HS_PNSUC;
    }
    return v;
}

/*
 * When the transmitter logs next (end of a frame, or a frame cut by an
 * empty FIFO if nothing more is written): the bytes waiting in the FIFO
 * are followed through the serializer without changing anything. Every
 * event is logged by a timer at its own time, never late at the next
 * access, so the order of the log does not depend on who looks when.
 */
static int64_t pm_tx_deadline(HPNScorpio *c)
{
    uint64_t bits = c->tx_bits;
    uint16_t crc = c->tx_crc;
    uint8_t ones = c->tx_ones;
    bool inframe = c->tx_inframe;

    if (c->tx_state == HPN_TX_OFF || !c->tx_hdlc) {
        return INT64_MAX;
    }
    if (c->tx_frame_end) {
        return c->tx_frame_end;
    }
    for (uint32_t i = 0; i < c->tx_count; i++) {
        uint32_t k = (c->tx_head + i) % HPN_PUMP_TXFIFO;
        uint8_t b = c->tx_fifo[k];

        if (!inframe) {
            inframe = true;
            crc = 0xffff;
            ones = 0;
        }
        crc = pm_crc(crc, b);
        bits += pm_stuff(b, &ones);
        if (c->tx_eof[k]) {
            uint16_t fcs = ~crc;

            bits += pm_stuff(fcs & 0xff, &ones);
            bits += pm_stuff(fcs >> 8, &ones);
            return c->tx_base + pm_bits_ns(bits + 8, c->tx_bps);
        }
    }
    return inframe ? c->tx_base + pm_bits_ns(bits, c->tx_bps) : INT64_MAX;
}

static int64_t pm_deadline(HPNScorpio *c)
{
    int64_t t = pm_tx_deadline(c);

    if (c->nburst) {
        const HPNPumpBurst *b = &c->burst[0];

        t = MIN(t, !b->started ? b->at : !b->lock_done ? b->train_end :
                b->end);
    }
    return t;
}

static void pm_reset_chip(HPNScorpio *c)
{
    pm_tx_flush(c);
    pm_rx_flush(c);
}

static void pm_reset_all(HPNScorpio *c)
{
    pm_tx_flush(c);
    c->rx_head = c->rx_count = 0;
    c->rx_last = 0;
    c->nburst = 0;
    c->arena_len = 0;
    c->txcap_len = 0;
    memcpy(c->ppar, pm_par_default, sizeof(c->ppar));
}

static bool pm_hex(const char *s, size_t n, GByteArray *out)
{
    if (n & 1) {
        return false;
    }
    for (size_t i = 0; i < n; i += 2) {
        int hi = g_ascii_xdigit_value(s[i]), lo = g_ascii_xdigit_value(s[i + 1]);
        uint8_t b;

        if (hi < 0 || lo < 0) {
            return false;
        }
        b = hi << 4 | lo;
        g_byte_array_append(out, &b, 1);
    }
    return true;
}

/* FRAME[/FRAME...] -> arena items; returns the line bits or 0 on error */
static uint64_t pm_parse_frames(const char *spec, GByteArray *out)
{
    g_auto(GStrv) fr = g_strsplit(spec, "/", -1);
    uint64_t bits = 0;

    for (char **f = fr; *f; f++) {
        g_autoptr(GByteArray) raw = g_byte_array_new();
        size_t n = strlen(*f);
        bool bad = n && (*f)[n - 1] == '!';
        uint16_t crc = 0xffff, fcs;
        uint8_t ones = 0, it[3];

        if (bad) {
            n--;
        }
        if (!n || !pm_hex(*f, n, raw)) {
            return 0;
        }
        for (guint i = 0; i < raw->len; i++) {
            crc = pm_crc(crc, raw->data[i]);
        }
        fcs = ~crc ^ (bad ? 0x5a5a : 0);
        g_byte_array_append(raw, (uint8_t[]){ fcs & 0xff, fcs >> 8 }, 2);
        for (guint i = 0; i < raw->len; i++) {
            it[0] = i ? 0 : PI_SOF;
            it[1] = raw->data[i];
            it[2] = pm_stuff(raw->data[i], &ones);
            bits += it[2];
            g_byte_array_append(out, it, 3);
        }
        it[0] = PI_EOF | (bad ? PI_BAD : 0);
        it[1] = 0x7e;
        it[2] = 8;
        bits += 8;
        g_byte_array_append(out, it, 3);
    }
    return bits;
}

static bool pm_opt_ms(const char *w, const char *key, uint64_t *v, bool *err)
{
    size_t n = strlen(key);
    const char *end;

    if (strncmp(w, key, n) || w[n] != '=') {
        return false;
    }
    if (qemu_strtou64(w + n + 1, &end, 0, v) || *end || *v > 600000) {
        *err = true;
    }
    return true;
}

/* "v21 ..." or "hs ..." (w[0] is the verb) -> burst + payload */
static bool pm_parse_burst(HPNScorpio *c, char **w, int n, int64_t at,
                           HPNPumpBurst *b, GByteArray *out, Error **errp)
{
    const HPNPumpMod *m = NULL;
    uint64_t train = 0, pre, post = 0, bits = 0, v;
    bool is_v21 = !strcmp(w[0], "v21"), shrt = false, hdlc = is_v21;
    bool err = false, have_train = false, have_data = false;
    int k = 1;

    if (is_v21) {
        m = &pm_mods[0];
    } else {
        for (int i = 1; k < n && i < ARRAY_SIZE(pm_mods); i++) {
            if (!strcmp(w[k], pm_mods[i].name)) {
                m = &pm_mods[i];
            }
        }
        if (!m) {
            error_setg(errp, "hp-neptune-scorpio: hs needs a modulation "
                       "(v17-14400 ... v27-2400)");
            return false;
        }
        k++;
    }
    pre = is_v21 ? 1000 : 200;
    for (; k < n; k++) {
        if (!strcmp(w[k], "short") && !is_v21) {
            shrt = true;
        } else if (!strcmp(w[k], "hdlc") && !is_v21) {
            hdlc = true;
        } else if (pm_opt_ms(w[k], "pre", &pre, &err) ||
                   pm_opt_ms(w[k], "post", &post, &err)) {
            continue;
        } else if (!is_v21 && pm_opt_ms(w[k], "train", &train, &err)) {
            have_train = true;
        } else if (have_data) {
            err = true;
        } else if (hdlc) {
            bits = pm_parse_frames(w[k], out);
            err |= !bits;
            have_data = true;
        } else if (g_str_has_prefix(w[k], "zeros:") ||
                   g_str_has_prefix(w[k], "fill:")) {
            g_auto(GStrv) f = g_strsplit(w[k], ":", -1);
            int nf = g_strv_length(f);
            uint64_t fillv = 0;
            const char *end;

            if (nf != (w[k][0] == 'z' ? 2 : 3) ||
                (nf == 3 && (qemu_strtou64(f[1], &end, 16, &fillv) || *end ||
                             fillv > 0xff)) ||
                qemu_strtou64(f[nf - 1], &end, 0, &v) || *end || !v ||
                v > HPN_PUMP_ARENA_MAX) {
                err = true;
            } else {
                g_byte_array_set_size(out, v);
                memset(out->data, fillv, v);
                bits = 8 * v;
                have_data = true;
            }
        } else {
            err |= !pm_hex(w[k], strlen(w[k]), out) || !out->len;
            bits = 8 * (uint64_t)out->len;
            have_data = true;
        }
        if (err) {
            break;
        }
    }
    if (err || (!have_data && !is_v21)) {
        error_setg(errp, "hp-neptune-scorpio: bad %s command at '%s'", w[0],
                   k < n ? w[k] : "(end)");
        return false;
    }
    if (!have_train) {
        train = shrt && m->short_ms ? m->short_ms : m->train_ms;
    }
    memset(b, 0, sizeof(*b));
    b->at = at;
    b->train_end = at + train * NS_PER_MS;
    b->data_at = b->train_end + (hdlc ? pre * NS_PER_MS : 0);
    b->end = b->data_at + pm_bits_ns(bits, m->bps) + post * NS_PER_MS;
    b->bps = m->bps;
    b->conf = m->conf;
    b->hdlc = hdlc;
    b->len = out->len;
    return true;
}

static bool pm_queue_burst(HPNScorpio *c, int64_t now, const HPNPumpBurst *nb,
                           const GByteArray *data, Error **errp)
{
    HPNPumpBurst *b;

    if (c->nburst >= HPN_PUMP_BURSTS ||
        (uint64_t)c->arena_len + data->len > HPN_PUMP_ARENA_MAX) {
        error_setg(errp, "hp-neptune-scorpio: far-end queue full");
        return false;
    }
    if (nb->at < now) {
        error_setg(errp, "hp-neptune-scorpio: far-end transmission at %"
                   PRId64 " is in the past (vclock %" PRId64 ")", nb->at, now);
        return false;
    }
    if (c->nburst && nb->at < c->burst[c->nburst - 1].end) {
        error_setg(errp, "hp-neptune-scorpio: far-end transmission at %"
                   PRId64 " starts before the previous one ends (%" PRId64
                   ")", nb->at, c->burst[c->nburst - 1].end);
        return false;
    }
    if (c->arena_len + data->len > c->arena_cap) {
        c->arena_cap = MAX(65536, 2 * (c->arena_len + data->len));
        c->arena = g_realloc(c->arena, c->arena_cap);
    }
    if (data->len) {
        memcpy(c->arena + c->arena_len, data->data, data->len);
    }
    b = &c->burst[c->nburst++];
    *b = *nb;
    b->off = c->arena_len;
    c->arena_len += data->len;
    return true;
}

uint8_t hpn_scorpio_read(HPNScorpio *c, uint8_t reg)
{
    int64_t now = sc_now();
    uint8_t v;

    reg &= HPN_SCORPIO_NREGS - 1;
    if (!c->present) {
        return 0;
    }
    sc_sync(c, now);
    if (reg < 0x20 && c->dsp_state != HPN_SCORPIO_DSP_RUN) {
        v = 0;
    } else {
        v = c->reg[reg];
        switch (reg) {
        case R_LINESTAT:
            v = (v & 0x17) | (ln_ring_ri(c, now) ? LINESTAT_RI : 0) |
                pm_linestat(c, now);
            break;
        case R_TONEDET:
            v = (v & 0x1f) | sc_tone_detect(c, now);
            break;
        case 0x00:                      /* RBUFFER */
            v = pm_rx_pop(c);
            break;
        case 0x0a:                      /* HDLC / training status */
            v = pm_hdlcstat(c, now);
            break;
        case 0x01:                      /* bit 2: transmit FIFO half full */
            v = (v & ~0x04) | (c->tx_count >= HPN_PUMP_TXFIFO / 2 ? 0x04 : 0);
            break;
        case 0x0d:                      /* bit 1: transmit FIFO not full */
            v = (v & ~0x02) | (c->tx_count < HPN_PUMP_TXFIFO ? 0x02 : 0);
            break;
        case 0x24:                      /* bits 2:1: board strap inputs*/
            v = (v & ~0x06) | (c->gpio_in & 0x06);
            break;
        case R_STAT1E:
            v = (v & ~(ST1E_RDBF | ST1E_TDBE)) |
                (c->rx_count ? ST1E_RDBF : 0) |
                (c->tx_state != HPN_TX_OFF && !c->tx_count ? ST1E_TDBE : 0);
            break;
        default:
            break;
        }
    }
    sc_trace(c, now, 'r', reg, v);
    trace_hpn_scorpio_read(reg, v);
    ln_rearm(c, now);
    return v;
}

void hpn_scorpio_write(HPNScorpio *c, uint8_t reg, uint8_t val)
{
    int64_t now = sc_now();
    uint8_t old;

    reg &= HPN_SCORPIO_NREGS - 1;
    if (!c->present) {
        return;
    }
    sc_sync(c, now);
    sc_trace(c, now, 'w', reg, val);
    trace_hpn_scorpio_write(reg, val);
    old = c->reg[reg];
    if (reg >= 0x20) {
        if (c->auto_reset) {
            if (reg == R_GCS_CLK && (val & 0x0c) == 0x0c &&
                (old & 0x0c) != 0x0c) {
                sc_chip_reset(c, now);
                c->reset_seen = 1;
            } else if (reg == R_GCS_RUN &&
                       (val & GCS_RUN_ALL) == GCS_RUN_ALL) {
                if (!c->reset_seen) {
                    sc_chip_reset(c, now);
                }
                c->reset_seen = 0;
            }
        }
        c->reg[reg] = val;
        if (reg == R_GCS_RUN) {
            if ((val & GCS_RUN_ALL) != GCS_RUN_ALL) {
                c->dsp_state = HPN_SCORPIO_DSP_HELD;
            } else if (c->dsp_state == HPN_SCORPIO_DSP_HELD) {
                c->dsp_state = HPN_SCORPIO_DSP_BOOTING;
                c->dsp_ready_at = now + c->boot_ns;
                if (!c->boot_ns) {
                    sc_dsp_boot_done(c, now);
                }
            }
        } else if (reg == R_GCS_GPIO && ((old ^ val) & 1)) {
            ln_log(c, now, "gcs 0x25 bit 0 = %u", val & 1);
        }
    } else if (c->dsp_state == HPN_SCORPIO_DSP_RUN) {
        c->reg[reg] = val;
        switch (reg) {
        case R_RTSREG:
            if ((old ^ val) & RTS_BIT) {
                sc_tx_key(c, now, val & RTS_BIT);
                pm_tx_key(c, now, val & RTS_BIT);
            }
            break;
        case R_TBUFFER:
            if (c->dl_mode) {
                sc_download_byte(c, val);
            } else {
                pm_tx_push(c, now, val);
            }
            break;
        case R_DLCMD:
            sc_download_ctl(c, now, val);
            break;
        case R_MECTL:
            if (val & MECTL_GO) {
                sc_mem_access(c, now);
            }
            break;
        case R_STAT1F:
            if ((val & ST1F_NEWC) && !(old & ST1F_NEWC)) {
                c->newc_at = now + c->newc_ns;
                if (!c->newc_ns) {
                    c->newc_at = now;
                    sc_sync(c, now);
                }
            }
            break;
        default:
            break;
        }
    }                                   /* else: DSP in reset, not listening */
    sc_update_irq(c);
    ln_rearm(c, now);
}

void hpn_scorpio_pin_reset(HPNScorpio *c, int level)
{
    level = !!level;
    if (level && !c->pin_reset) {
        int64_t now = sc_now();

        sc_sync(c, now);
        sc_chip_reset(c, now);
        ln_rearm(c, now);
    }
    c->pin_reset = level;
}

/* ---- the phone line and the exchange behind it ---- */

static const char *const ln_state_name[HPN_LINE_N] = {
    "idle", "ringing", "offhook", "dialtone", "dialling", "busy",
    "ringback", "connected", "dropped", "dead",
};
static const char *const ln_sig_name[HPN_SIG_N] = {
    "silence", "dial", "busy", "ringback", "reorder", "ced", "cng", "custom",
};
static const char *const ln_ans_name[HPN_ANS_N] = {
    "noanswer", "busy", "connect", "ced", "reorder",
};
static const char *const ln_par_name[HPN_LP_N] = {
    "dial-tone", "answer", "number-len", "line-mv", "inuse-mv", "offhook-mv",
    "loop-ua", "dialtone-delay-ms", "interdigit-ms", "answer-after-ms",
    "ring-on-ms", "ring-off-ms",
};
static const uint64_t ln_par_default[HPN_LP_N] = {
    1, HPN_ANS_NOANSWER, 0, 48000, 7000, 7000, 25000, 200, 2000, 6000,
    1000, 4000,
};
/* dial, busy, ringback, reorder */
static const HPNLineTone ln_plan_eu[4] = {
    { 425, 0, 0, 0 }, { 425, 0, 300, 300 }, { 425, 0, 1000, 4000 },
    { 425, 0, 200, 200 },
};
static const HPNLineTone ln_plan_us[4] = {
    { 350, 440, 0, 0 }, { 480, 620, 500, 500 }, { 440, 480, 2000, 4000 },
    { 480, 620, 250, 250 },
};

enum { LE_RING = 1, LE_HANGUP, LE_CORD, LE_INUSE, LE_SET, LE_PLAN, LE_TONE,
       LE_FAROFF };

static void ln_log(HPNScorpio *c, int64_t now, const char *fmt, ...)
{
    g_autofree char *s = NULL;
    va_list ap;

    va_start(ap, fmt);
    s = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    sc_trace_text(c, now, s);
    trace_hpn_scorpio_line(s, now);
    if (c->linef) {
        fprintf(c->linef, "# %" PRId64 " %s\n", now, s);
        fflush(c->linef);
    }
    pm_event(c, now, s);
}

static void ln_set_sig(HPNScorpio *c, int sig, int64_t from, int64_t until)
{
    c->line_sig = sig;
    c->sig_at = from;
    c->sig_until = until;
}

static void ln_set_state(HPNScorpio *c, int64_t t, int st)
{
    if (st != c->line_state) {
        ln_log(c, t, "state %s -> %s", ln_state_name[c->line_state],
               ln_state_name[st]);
    }
    c->line_state = st;
    c->state_at = t;
}

static int64_t ln_ring_period(HPNScorpio *c)
{
    return (c->par[HPN_LP_RING_ON_MS] + c->par[HPN_LP_RING_OFF_MS]) *
           NS_PER_MS;
}

static bool ln_ring_ri(HPNScorpio *c, int64_t now)
{
    int64_t ph;

    if (c->line_state != HPN_LINE_RINGING || c->hook) {
        return false;
    }
    ph = (now - c->state_at) % ln_ring_period(c);
    return ph >= RI_DELAY_NS && ph < c->par[HPN_LP_RING_ON_MS] * NS_PER_MS;
}

static int ln_tones(HPNScorpio *c, int64_t now, uint32_t *f)
{
    const HPNLineTone *p = &c->plan[c->line_sig];
    int n = 0;

    /* the line's audio reaches the DSP only while off hook (I) */
    if (!c->hook || c->line_sig == HPN_SIG_SILENCE || now < c->sig_at ||
        (c->sig_until && now >= c->sig_until)) {
        return 0;
    }
    if (p->off_ms && ((now - c->sig_at) / NS_PER_MS) %
                     (p->on_ms + p->off_ms) >= p->on_ms) {
        return 0;
    }
    if (p->f1) {
        f[n++] = p->f1;
    }
    if (p->f2) {
        f[n++] = p->f2;
    }
    return n;
}

static uint32_t ln_volt_mv(HPNScorpio *c)
{
    return !c->cord ? 0 : c->hook ? c->par[HPN_LP_OFFHOOK_MV] :
           c->in_use ? c->par[HPN_LP_INUSE_MV] : c->par[HPN_LP_LINE_MV];
}

static uint32_t ln_loop_ua(HPNScorpio *c)
{
    return c->cord && c->hook ? c->par[HPN_LP_LOOP_UA] : 0;
}

/* the exchange has the whole number: what happens to the call */
static void ln_route(HPNScorpio *c, int64_t t)
{
    unsigned ans = c->par[HPN_LP_ANSWER];

    ln_log(c, t, "number complete %.*s -> %s", (int)c->ndigits,
           (const char *)c->digits, ln_ans_name[ans]);
    switch (ans) {
    case HPN_ANS_BUSY:
        ln_set_state(c, t, HPN_LINE_BUSY);
        ln_set_sig(c, HPN_SIG_BUSY, t, 0);
        break;
    case HPN_ANS_REORDER:
        ln_set_state(c, t, HPN_LINE_DROPPED);
        ln_set_sig(c, HPN_SIG_REORDER, t, 0);
        break;
    default:
        ln_set_state(c, t, HPN_LINE_RINGBACK);
        ln_set_sig(c, HPN_SIG_RINGBACK, t, 0);
        break;
    }
}

static void ln_offhook_start(HPNScorpio *c, int64_t t)
{
    if (!c->cord) {
        ln_set_state(c, t, HPN_LINE_DEAD);
    } else {
        ln_set_state(c, t, HPN_LINE_OFFHOOK);
    }
    ln_set_sig(c, HPN_SIG_SILENCE, t, 0);
}

static void ln_hook(HPNScorpio *c, int64_t t, int off)
{
    if (!!off == c->hook) {
        return;
    }
    c->hook = !!off;
    ln_log(c, t, "hook %s", off ? "off" : "on");
    if (off) {
        if (c->line_state == HPN_LINE_RINGING) {
            c->calls_in++;
            ln_log(c, t, "answered in ring %u", c->rings_sent + 1);
            ln_set_state(c, t, HPN_LINE_CONNECTED);
            ln_set_sig(c, c->ring_cng ? HPN_SIG_CNG : HPN_SIG_SILENCE, t, 0);
        } else {
            c->calls_out++;
            c->ndigits = 0;
            c->digit_at = 0;
            ln_offhook_start(c, t);
        }
    } else {
        if (c->line_state != HPN_LINE_IDLE) {
            ln_log(c, t, "call cleared in state %s, dialled %.*s",
                   ln_state_name[c->line_state], (int)c->ndigits,
                   (const char *)c->digits);
        }
        ln_set_state(c, t, HPN_LINE_IDLE);
        ln_set_sig(c, HPN_SIG_SILENCE, t, 0);
        pm_far_drop(c, t, "call cleared");
    }
}

static void ln_digit(HPNScorpio *c, int64_t t, char d, const char *how,
                     int64_t dur)
{
    ln_log(c, t, "digit %c %s %" PRId64 " ms", d, how,
           (int64_t)(dur / NS_PER_MS));
    if (!c->hook) {
        return;
    }
    if (c->ndigits < HPN_SCORPIO_DIGITS) {
        c->digits[c->ndigits++] = d;
    }
    switch (c->line_state) {
    case HPN_LINE_OFFHOOK:
    case HPN_LINE_DIALTONE:
        ln_set_state(c, t, HPN_LINE_DIALLING);
        ln_set_sig(c, HPN_SIG_SILENCE, t, 0);
        /* fall through */
    case HPN_LINE_DIALLING:
        c->digit_at = t;
        if (c->par[HPN_LP_NUMBER_LEN] &&
            c->ndigits >= c->par[HPN_LP_NUMBER_LEN]) {
            ln_route(c, t);
        }
        break;
    default:
        break;                  /* nobody is collecting digits */
    }
}

/* when the line changes by itself next; INT64_MAX = never */
static int64_t ln_state_deadline(HPNScorpio *c)
{
    switch (c->line_state) {
    case HPN_LINE_RINGING:
        return c->state_at + c->rings_sent * ln_ring_period(c) +
               c->par[HPN_LP_RING_ON_MS] * NS_PER_MS;
    case HPN_LINE_OFFHOOK:
        if (c->par[HPN_LP_DIAL_TONE] && !c->in_use) {
            return c->state_at + c->par[HPN_LP_DIALTONE_DELAY_MS] * NS_PER_MS;
        }
        break;
    case HPN_LINE_DIALLING:
        if (!c->par[HPN_LP_NUMBER_LEN] && !c->tx_on && !c->pulse_done_at) {
            return c->digit_at + c->par[HPN_LP_INTERDIGIT_MS] * NS_PER_MS;
        }
        break;
    case HPN_LINE_RINGBACK:
        if (c->par[HPN_LP_ANSWER] == HPN_ANS_CONNECT ||
            c->par[HPN_LP_ANSWER] == HPN_ANS_CED) {
            return c->state_at + c->par[HPN_LP_ANSWER_AFTER_MS] * NS_PER_MS;
        }
        break;
    default:
        break;
    }
    return INT64_MAX;
}

static void ln_state_step(HPNScorpio *c, int64_t t)
{
    switch (c->line_state) {
    case HPN_LINE_RINGING:
        c->rings_sent++;
        ln_log(c, t, "ring %u done", c->rings_sent);
        if (c->rings_max && c->rings_sent >= c->rings_max) {
            ln_log(c, t, "caller gave up");
            ln_set_state(c, t, HPN_LINE_IDLE);
        }
        break;
    case HPN_LINE_OFFHOOK:
        ln_set_state(c, t, HPN_LINE_DIALTONE);
        ln_set_sig(c, HPN_SIG_DIAL, t, 0);
        break;
    case HPN_LINE_DIALLING:
        ln_route(c, t);
        break;
    case HPN_LINE_RINGBACK:
        ln_log(c, t, "far end answered");
        ln_set_state(c, t, HPN_LINE_CONNECTED);
        if (c->par[HPN_LP_ANSWER] == HPN_ANS_CED) {
            /* T.30: 2 s of silence, then CED for 3 s */
            ln_set_sig(c, HPN_SIG_CED, t + 2000 * NS_PER_MS,
                       t + 5000 * NS_PER_MS);
        } else {
            ln_set_sig(c, HPN_SIG_SILENCE, t, 0);
        }
        break;
    default:
        g_assert_not_reached();
    }
}

static void ln_apply(HPNScorpio *c, int64_t t, const HPNLineEvent *e)
{
    switch (e->kind) {
    case LE_RING:
        if (!c->cord) {
            ln_log(c, t, "ring ignored: no cord");
        } else if (c->hook || c->line_state != HPN_LINE_IDLE) {
            ln_log(c, t, "ring ignored: line is %s",
                   ln_state_name[c->line_state]);
        } else {
            c->rings_sent = 0;
            c->rings_max = e->a[0];
            c->ring_cng = e->a[1];
            ln_set_state(c, t, HPN_LINE_RINGING);
        }
        break;
    case LE_FAROFF:
        pm_far_drop(c, t, "far off");
        break;
    case LE_HANGUP:
        pm_far_drop(c, t, "hangup");
        if (c->line_state == HPN_LINE_RINGING) {
            ln_log(c, t, "caller hung up after %u rings", c->rings_sent);
            ln_set_state(c, t, HPN_LINE_IDLE);
        } else if (c->hook && c->line_state != HPN_LINE_DEAD) {
            ln_set_state(c, t, HPN_LINE_DROPPED);
            ln_set_sig(c, HPN_SIG_BUSY, t, 0);
        }
        break;
    case LE_CORD:
        c->cord = !!e->a[0];
        ln_log(c, t, "cord %s", c->cord ? "in" : "out");
        if (c->hook) {
            ln_offhook_start(c, t);
        } else if (!c->cord && c->line_state != HPN_LINE_IDLE) {
            ln_set_state(c, t, HPN_LINE_IDLE);
        }
        break;
    case LE_INUSE:
        c->in_use = !!e->a[0];
        ln_log(c, t, "line %s by another phone", c->in_use ? "taken" :
               "released");
        break;
    case LE_SET:
        if (e->a[0] >= HPN_LP_N) {
            c->ppar[e->a[0] - HPN_LP_N] = (uint64_t)e->a[2] << 32 | e->a[1];
        } else {
            c->par[e->a[0]] = (uint64_t)e->a[2] << 32 | e->a[1];
        }
        break;
    case LE_PLAN:
        c->plan[e->a[0]] = (HPNLineTone){ e->a[1], e->a[2], e->a[3] >> 16,
                                          e->a[3] & 0xffff };
        break;
    case LE_TONE:
        c->plan[HPN_SIG_CUSTOM] = (HPNLineTone){ e->a[0], e->a[1],
                                                 e->a[2], e->a[3] };
        ln_set_sig(c, e->a[0] ? HPN_SIG_CUSTOM : HPN_SIG_SILENCE, t, 0);
        break;
    default:
        break;
    }
}

/* apply everything that is due by `now`, each at its own time */
static void ln_run(HPNScorpio *c, int64_t now)
{
    for (;;) {
        int64_t te = c->ev_count ? c->evq[0].at : INT64_MAX;
        int64_t ts = ln_state_deadline(c);

        if (te <= ts) {
            HPNLineEvent e;

            if (te > now) {
                break;
            }
            e = c->evq[0];
            c->ev_count--;
            memmove(&c->evq[0], &c->evq[1], c->ev_count * sizeof(e));
            ln_apply(c, te, &e);
        } else {
            if (ts > now) {
                break;
            }
            ln_state_step(c, ts);
        }
    }
}

static void ln_rearm(HPNScorpio *c, int64_t now)
{
    int64_t t = MIN(c->ev_count ? c->evq[0].at : INT64_MAX,
                    ln_state_deadline(c));

    if (c->newc_at && (c->reg[R_STAT1F] & ST1F_NCIE)) {
        t = MIN(t, c->newc_at);
    }
    t = MIN(t, pm_deadline(c));
    if (!c->timer) {
        return;
    }
    if (t == INT64_MAX) {
        timer_del(c->timer);
    } else {
        timer_mod(c->timer, MAX(t, now));
    }
}

static void ln_timer_cb(void *opaque)
{
    HPNScorpio *c = opaque;
    int64_t now = sc_now();

    sc_sync(c, now);
    ln_rearm(c, now + 1);
}

static int ln_lookup(const char *s, const char *const *tab, int n)
{
    for (int i = 0; i < n; i++) {
        if (!strcmp(s, tab[i])) {
            return i;
        }
    }
    return -1;
}

static bool ln_num(const char *s, uint64_t *v)
{
    const char *end;

    if (!strcmp(s, "on")) {
        *v = 1;
        return true;
    }
    if (!strcmp(s, "off")) {
        *v = 0;
        return true;
    }
    return !qemu_strtou64(s, &end, 0, v) && !*end;
}

/* one command: [at=NS | after=NS] verb args... */
static bool ln_parse(HPNScorpio *c, int64_t now, const char *text,
                     HPNLineEvent *e, Error **errp)
{
    g_auto(GStrv) tok = g_strsplit_set(text, " \t", -1);
    const char *w[8];
    uint64_t v[4] = { 0 };
    int n = 0, k;

    for (char **p = tok; *p; p++) {
        if (**p && n < 8) {
            w[n++] = *p;
        }
    }
    memset(e, 0, sizeof(*e));
    e->at = now;
    k = 0;
    if (n && (g_str_has_prefix(w[0], "at=") ||
              g_str_has_prefix(w[0], "after="))) {
        bool rel = w[0][1] == 'f';

        if (!ln_num(strchr(w[0], '=') + 1, &v[0])) {
            goto bad;
        }
        e->at = rel ? now + (int64_t)v[0] : (int64_t)v[0];
        k = 1;
    }
    if (k >= n) {
        goto bad;
    }
    for (int i = 0; i < 4 && k + 1 + i < n; i++) {
        ln_num(w[k + 1 + i], &v[i]);
    }
    if (!strcmp(w[k], "ring")) {
        e->kind = LE_RING;
        for (int i = k + 1; i < n; i++) {
            if (!strcmp(w[i], "cng")) {
                e->a[1] = 1;
            } else if (!ln_num(w[i], &v[0])) {
                goto bad;
            } else {
                e->a[0] = v[0];
            }
        }
    } else if (!strcmp(w[k], "hangup") && n == k + 1) {
        e->kind = LE_HANGUP;
    } else if (!strcmp(w[k], "far") && n == k + 2 && !strcmp(w[k + 1], "off")) {
        e->kind = LE_FAROFF;
    } else if ((!strcmp(w[k], "cord") || !strcmp(w[k], "inuse")) &&
               n == k + 2 && ln_num(w[k + 1], &v[0])) {
        e->kind = w[k][0] == 'c' ? LE_CORD : LE_INUSE;
        e->a[0] = v[0];
    } else if (!strcmp(w[k], "set") && n == k + 3) {
        int idx = ln_lookup(w[k + 1], ln_par_name, HPN_LP_N);
        int ans = ln_lookup(w[k + 2], ln_ans_name, HPN_ANS_N);

        if (idx < 0 && ln_lookup(w[k + 1], pm_par_name, HPN_PP_N) >= 0) {
            idx = HPN_LP_N + ln_lookup(w[k + 1], pm_par_name, HPN_PP_N);
        }
        if (idx < 0 || (idx == HPN_LP_ANSWER && ans < 0) ||
            (idx != HPN_LP_ANSWER && !ln_num(w[k + 2], &v[1]))) {
            goto bad;
        }
        if (idx == HPN_LP_ANSWER) {
            v[1] = ans;
        } else if ((idx == HPN_LP_RING_ON_MS && !v[1]) ||
                   v[1] > 1000000000) {
            goto bad;
        }
        e->kind = LE_SET;
        e->a[0] = idx;
        e->a[1] = v[1];
        e->a[2] = v[1] >> 32;
    } else if (!strcmp(w[k], "plan") && n == k + 6) {
        int sig = ln_lookup(w[k + 1], ln_sig_name, HPN_SIG_N);

        for (int i = 0; i < 4; i++) {
            if (!ln_num(w[k + 2 + i], &v[i]) || v[i] > 0xffff) {
                goto bad;
            }
        }
        if (sig <= 0) {
            goto bad;
        }
        e->kind = LE_PLAN;
        e->a[0] = sig;
        e->a[1] = v[0];
        e->a[2] = v[1];
        e->a[3] = v[2] << 16 | v[3];
    } else if (!strcmp(w[k], "tone") && n >= k + 2 && n <= k + 5) {
        for (int i = 0; i < n - k - 1; i++) {
            if (!ln_num(w[k + 1 + i], &v[i]) || v[i] > 0xffff) {
                goto bad;
            }
        }
        e->kind = LE_TONE;
        for (int i = 0; i < 4; i++) {
            e->a[i] = v[i];
        }
    } else {
        goto bad;
    }
    return true;
bad:
    error_setg(errp, "hp-neptune-scorpio: bad line command '%s' (ring [N] "
               "[cng] | hangup | cord on|off | inuse on|off | set NAME "
               "VALUE | plan SIG F1 F2 ON_MS OFF_MS | tone F1 [F2 [ON_MS "
               "OFF_MS]] | tone off | v21 [pre=MS] FRAMES | hs MOD [short] "
               "[hdlc] DATA | far off; optional prefix at=NS or after=NS)",
               text);
    return false;
}

/* a far-end transmission command (after the optional time prefix)? */
static const char *pm_burst_verb(const char *s)
{
    if (g_str_has_prefix(s, "at=") || g_str_has_prefix(s, "after=")) {
        s = strpbrk(s, " \t");
        if (!s) {
            return NULL;
        }
        s += strspn(s, " \t");
    }
    if ((g_str_has_prefix(s, "v21") && (!s[3] || strchr(" \t", s[3]))) ||
        (g_str_has_prefix(s, "hs") && s[2] && strchr(" \t", s[2]))) {
        return s;
    }
    return NULL;
}

typedef struct PmPending {
    HPNPumpBurst b;
    GByteArray *data;
    const char *verb;
} PmPending;

static void pm_pending_free(gpointer p)
{
    PmPending *pp = p;

    g_byte_array_unref(pp->data);
    g_free(pp);
}

/* [at=NS | after=NS] v21 ... | hs ... */
static bool pm_parse_cmd(HPNScorpio *c, int64_t now, const char *text,
                         PmPending *pp, Error **errp)
{
    g_auto(GStrv) tok = g_strsplit_set(text, " \t", -1);
    g_autofree char **w = g_new0(char *, g_strv_length(tok) + 1);
    int64_t at = now;
    uint64_t v;
    int n = 0, k = 0;

    for (char **p = tok; *p; p++) {
        if (**p) {
            w[n++] = *p;
        }
    }
    if (n && (g_str_has_prefix(w[0], "at=") ||
              g_str_has_prefix(w[0], "after="))) {
        if (!ln_num(strchr(w[0], '=') + 1, &v)) {
            error_setg(errp, "hp-neptune-scorpio: bad time in '%s'", w[0]);
            return false;
        }
        at = w[0][1] == 'f' ? now + (int64_t)v : (int64_t)v;
        k = 1;
    }
    return pm_parse_burst(c, w + k, n - k, at, &pp->b, pp->data, errp);
}

/*
 * skip_past: leave out commands with an absolute time before now (a script
 * replayed on top of a snapshot: those were consumed before it was taken)
 */
static bool ln_cmd(HPNScorpio *c, const char *cmd, bool skip_past,
                   Error **errp)
{
    g_auto(GStrv) parts = g_strsplit_set(cmd, ";\n", -1);
    g_autoptr(GPtrArray) pend = g_ptr_array_new_with_free_func(pm_pending_free);
    int64_t now = sc_now();
    int64_t last_end = c->nburst ? c->burst[c->nburst - 1].end : INT64_MIN;
    uint64_t arena = c->arena_len;
    HPNLineEvent ev[HPN_SCORPIO_EVQ];
    g_autofree char **txt = g_new0(char *, HPN_SCORPIO_EVQ);
    int n = 0;

    /* all or nothing: parse first */
    for (char **p = parts; *p; p++) {
        char *s = g_strstrip(*p);
        const char *verb;

        if (!*s || *s == '#') {
            continue;
        }
        verb = pm_burst_verb(s);
        if (verb) {
            PmPending *pp = g_new0(PmPending, 1);

            pp->data = g_byte_array_new();
            pp->verb = verb;
            g_ptr_array_add(pend, pp);
            if (!pm_parse_cmd(c, now, s, pp, errp)) {
                return false;
            }
            if (skip_past && g_str_has_prefix(s, "at=") && pp->b.at < now) {
                g_ptr_array_remove_index(pend, pend->len - 1);
                continue;
            }
            arena += pp->data->len;
            if (pp->b.at < now) {
                error_setg(errp, "hp-neptune-scorpio: far-end transmission "
                           "at %" PRId64 " is in the past (vclock %" PRId64
                           ")", pp->b.at, now);
                return false;
            }
            if (pp->b.at < last_end) {
                error_setg(errp, "hp-neptune-scorpio: far-end transmission "
                           "at %" PRId64 " starts before the previous one "
                           "ends (%" PRId64 ")", pp->b.at, last_end);
                return false;
            }
            if (c->nburst + pend->len > HPN_PUMP_BURSTS ||
                arena > HPN_PUMP_ARENA_MAX) {
                error_setg(errp, "hp-neptune-scorpio: far-end queue full");
                return false;
            }
            last_end = pp->b.end;
            continue;
        }
        if (n + c->ev_count >= HPN_SCORPIO_EVQ) {
            error_setg(errp, "hp-neptune-scorpio: line event queue full");
            return false;
        }
        if (!ln_parse(c, now, s, &ev[n], errp)) {
            return false;
        }
        if (skip_past && g_str_has_prefix(s, "at=") && ev[n].at < now) {
            continue;
        }
        txt[n++] = s;
    }
    sc_sync(c, now);
    for (int i = 0; i < n; i++) {
        const char *verb = txt[i];
        unsigned pos = c->ev_count;

        if (g_str_has_prefix(verb, "at=") || g_str_has_prefix(verb, "after=")) {
            verb = g_strstrip(strpbrk(verb, " \t"));
        }
        ev[i].at = MAX(ev[i].at, now);
        if (c->linef) {
            fprintf(c->linef, "at=%" PRId64 " %s\n", ev[i].at, verb);
            fflush(c->linef);
        }
        while (pos > 0 && c->evq[pos - 1].at > ev[i].at) {
            c->evq[pos] = c->evq[pos - 1];
            pos--;
        }
        c->evq[pos] = ev[i];
        c->ev_count++;
    }
    for (guint i = 0; i < pend->len; i++) {
        PmPending *pp = g_ptr_array_index(pend, i);

        if (!pm_queue_burst(c, now, &pp->b, pp->data, errp)) {
            return false;
        }
        if (c->linef) {
            fprintf(c->linef, "at=%" PRId64 " %s\n", pp->b.at, pp->verb);
            fflush(c->linef);
        }
    }
    ln_run(c, now);
    pm_rx_run(c, now);
    sc_update_irq(c);
    ln_rearm(c, now);
    return true;
}

bool hpn_scorpio_line_cmd(HPNScorpio *c, const char *cmd, Error **errp)
{
    return ln_cmd(c, cmd, false, errp);
}

/*
 * line-init and line-script: applied at power-on, and again after a snapshot
 * load so that a run restored from a snapshot can be given its line events
 * on the command line (commands without a time then apply at the load).
 */
static void ln_startup_cmds(HPNScorpio *c, bool skip_past)
{
    Error *err = NULL;

    if (c->line_init && !ln_cmd(c, c->line_init, skip_past, &err)) {
        error_report_err(err);
        err = NULL;
    }
    if (c->line_script && c->line_script[0]) {
        g_autofree char *text = NULL;

        if (!g_file_get_contents(c->line_script, &text, NULL, NULL)) {
            error_report("hp-neptune-scorpio: cannot read line-script %s",
                         c->line_script);
        } else if (!ln_cmd(c, text, skip_past, &err)) {
            error_report_err(err);
        }
    }
}

char *hpn_scorpio_line_status(HPNScorpio *c)
{
    return g_strdup_printf("state=%s hook=%s cord=%u inuse=%u sig=%s "
                           "rings=%u dialled=%.*s calls-out=%u calls-in=%u "
                           "answer=%s queued=%u dsp=%u conf=0x%02x boots=%u "
                           "downloads=%u mbox=%u resets=%u irqs=%u tx=%u "
                           "far=%u rxfifo=%u txfifo=%u txdata=%u events=%u",
                           ln_state_name[c->line_state],
                           c->hook ? "off" : "on", c->cord, c->in_use,
                           ln_sig_name[c->line_sig], c->rings_sent,
                           (int)c->ndigits, (const char *)c->digits,
                           c->calls_out, c->calls_in,
                           ln_ans_name[c->par[HPN_LP_ANSWER]], c->ev_count,
                           c->dsp_state, c->reg[R_CONF], c->n_boot,
                           c->n_download, c->n_mbox, c->n_reset, c->n_irq,
                           c->tx_state, c->nburst, c->rx_count, c->tx_count,
                           c->txcap_len, c->events ? c->events->len : 0);
}

char *hpn_scorpio_dialled(HPNScorpio *c)
{
    return g_strndup((const char *)c->digits, c->ndigits);
}

/* power-on */
void hpn_scorpio_reset(HPNScorpio *c)
{
    const HPNLineTone *plan = c->tone_plan && !strcmp(c->tone_plan, "us") ?
                              ln_plan_us : ln_plan_eu;
    int64_t now = sc_now();

    c->trace_hash = 0xcbf29ce484222325ull;
    c->n_access = 0;
    c->n_boot = c->n_download = c->n_mbox = c->n_irq = c->n_reset = 0;
    c->pin_reset = 0;
    c->reset_seen = 0;
    c->hook = 0;
    c->cord = c->cord_prop;
    c->in_use = 0;
    c->line_state = HPN_LINE_IDLE;
    c->line_sig = HPN_SIG_SILENCE;
    c->state_at = c->sig_at = c->sig_until = c->digit_at = 0;
    c->rings_max = c->rings_sent = c->calls_out = c->calls_in = 0;
    c->ring_cng = 0;
    c->ndigits = 0;
    memset(c->digits, 0, sizeof(c->digits));
    c->ev_count = 0;
    memset(c->evq, 0, sizeof(c->evq));
    memcpy(c->par, ln_par_default, sizeof(c->par));
    memset(c->plan, 0, sizeof(c->plan));
    memcpy(&c->plan[HPN_SIG_DIAL], plan, 4 * sizeof(*plan));
    c->plan[HPN_SIG_CED] = (HPNLineTone){ 2100, 0, 0, 0 };
    c->plan[HPN_SIG_CNG] = (HPNLineTone){ 1100, 0, 500, 3000 };
    pm_reset_all(c);
    sc_chip_reset(c, now);
    if (!runstate_check(RUN_STATE_INMIGRATE)) {
        /* else after the load: hpn_scorpio_post_load() */
        ln_startup_cmds(c, false);
    }
    ln_rearm(c, now);
}

void hpn_scorpio_post_load(HPNScorpio *c)
{
    c->det_valid = false;
    c->arena_cap = c->arena_len;
    c->txcap_cap = c->txcap_len;
    qemu_set_irq(c->irq, c->irq_level);
    ln_startup_cmds(c, true);
    ln_rearm(c, sc_now());
}

void hpn_scorpio_init(HPNScorpio *c, Object *owner)
{
    c->owner = owner;
    c->events = g_ptr_array_new_with_free_func(g_free);
    memcpy(c->ppar, pm_par_default, sizeof(c->ppar));
}

void hpn_scorpio_realize(HPNScorpio *c, Error **errp)
{
    if (c->tone_plan && strcmp(c->tone_plan, "eu") &&
        strcmp(c->tone_plan, "us")) {
        error_setg(errp, "hp-neptune-scorpio: tone-plan must be eu or us");
        return;
    }
    if (c->trace_file && c->trace_file[0]) {
        c->tracef = fopen(c->trace_file, "w");
        if (!c->tracef) {
            error_setg_errno(errp, errno, "hp-neptune-scorpio: trace-file "
                             "%s", c->trace_file);
            return;
        }
    }
    if (c->line_log && c->line_log[0]) {
        c->linef = fopen(c->line_log, "w");
        if (!c->linef) {
            error_setg_errno(errp, errno, "hp-neptune-scorpio: line-log %s",
                             c->line_log);
            return;
        }
    }
    c->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, ln_timer_cb, c);
    c->kick_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, pm_kick_cb, c);
}

static const VMStateDescription vmstate_hpn_line_tone = {
    .name = "hp-neptune-scorpio/tone",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(f1, HPNLineTone),
        VMSTATE_UINT32(f2, HPNLineTone),
        VMSTATE_UINT32(on_ms, HPNLineTone),
        VMSTATE_UINT32(off_ms, HPNLineTone),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_hpn_line_event = {
    .name = "hp-neptune-scorpio/event",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_INT64(at, HPNLineEvent),
        VMSTATE_UINT32(kind, HPNLineEvent),
        VMSTATE_UINT32_ARRAY(a, HPNLineEvent, 4),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_hpn_pump_burst = {
    .name = "hp-neptune-scorpio/burst",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_INT64(at, HPNPumpBurst),
        VMSTATE_INT64(train_end, HPNPumpBurst),
        VMSTATE_INT64(data_at, HPNPumpBurst),
        VMSTATE_INT64(end, HPNPumpBurst),
        VMSTATE_UINT32(bps, HPNPumpBurst),
        VMSTATE_UINT32(off, HPNPumpBurst),
        VMSTATE_UINT32(len, HPNPumpBurst),
        VMSTATE_UINT32(pos, HPNPumpBurst),
        VMSTATE_UINT64(bits, HPNPumpBurst),
        VMSTATE_UINT32(delivered, HPNPumpBurst),
        VMSTATE_UINT32(dropped, HPNPumpBurst),
        VMSTATE_UINT8(conf, HPNPumpBurst),
        VMSTATE_UINT8(hdlc, HPNPumpBurst),
        VMSTATE_UINT8(started, HPNPumpBurst),
        VMSTATE_UINT8(lock_done, HPNPumpBurst),
        VMSTATE_UINT8(locked, HPNPumpBurst),
        VMSTATE_UINT8(frame_ok, HPNPumpBurst),
        VMSTATE_END_OF_LIST()
    },
};

/* sent only while the pump has state: idle snapshots stay as they were */
static bool pm_needed(void *opaque)
{
    HPNScorpio *c = opaque;

    return c->tx_state || c->tx_count || c->rx_count || c->nburst ||
           c->txcap_len || memcmp(c->ppar, pm_par_default, sizeof(c->ppar));
}

static int pm_pre_load(void *opaque)
{
    HPNScorpio *c = opaque;

    /* the state of an idle pump, for a snapshot without the subsection */
    pm_reset_all(c);
    g_free(c->arena);
    g_free(c->txcap);
    c->arena = c->txcap = NULL;
    c->arena_cap = c->txcap_cap = 0;
    return 0;
}

static const VMStateDescription vmstate_hpn_scorpio_pump = {
    .name = "hp-neptune-scorpio/pump",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = pm_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(tx_state, HPNScorpio),
        VMSTATE_UINT8(tx_hdlc, HPNScorpio),
        VMSTATE_UINT8(tx_mconf, HPNScorpio),
        VMSTATE_UINT8(tx_inframe, HPNScorpio),
        VMSTATE_UINT8(tx_ones, HPNScorpio),
        VMSTATE_UINT8(tx_frame_bad, HPNScorpio),
        VMSTATE_UINT16(tx_crc, HPNScorpio),
        VMSTATE_UINT32(tx_bps, HPNScorpio),
        VMSTATE_INT64(tx_start, HPNScorpio),
        VMSTATE_INT64(tx_cts_at, HPNScorpio),
        VMSTATE_INT64(tx_base, HPNScorpio),
        VMSTATE_UINT64(tx_bits, HPNScorpio),
        VMSTATE_INT64(tx_frame_end, HPNScorpio),
        VMSTATE_UINT32(tx_frame_len, HPNScorpio),
        VMSTATE_UINT32(tx_frames, HPNScorpio),
        VMSTATE_UINT32(tx_bytes, HPNScorpio),
        VMSTATE_UINT32(tx_idle_bytes, HPNScorpio),
        VMSTATE_UINT32(tx_overflow, HPNScorpio),
        VMSTATE_UINT32(tx_head, HPNScorpio),
        VMSTATE_UINT32(tx_count, HPNScorpio),
        VMSTATE_UINT8_ARRAY(tx_fifo, HPNScorpio, HPN_PUMP_TXFIFO),
        VMSTATE_UINT8_ARRAY(tx_eof, HPNScorpio, HPN_PUMP_TXFIFO),
        VMSTATE_UINT8_ARRAY(tx_frame, HPNScorpio, HPN_PUMP_FRAME_MAX),
        VMSTATE_UINT32(rx_head, HPNScorpio),
        VMSTATE_UINT32(rx_count, HPNScorpio),
        VMSTATE_UINT16_ARRAY(rx_fifo, HPNScorpio, HPN_PUMP_RXFIFO),
        VMSTATE_UINT8(rx_last, HPNScorpio),
        VMSTATE_UINT32(nburst, HPNScorpio),
        VMSTATE_STRUCT_ARRAY(burst, HPNScorpio, HPN_PUMP_BURSTS, 1,
                             vmstate_hpn_pump_burst, HPNPumpBurst),
        VMSTATE_UINT32(arena_len, HPNScorpio),
        VMSTATE_VBUFFER_ALLOC_UINT32(arena, HPNScorpio, 1, NULL, arena_len),
        VMSTATE_UINT32(txcap_len, HPNScorpio),
        VMSTATE_VBUFFER_ALLOC_UINT32(txcap, HPNScorpio, 1, NULL, txcap_len),
        VMSTATE_UINT64_ARRAY(ppar, HPNScorpio, HPN_PP_N),
        VMSTATE_END_OF_LIST()
    },
};

const VMStateDescription vmstate_hpn_scorpio = {
    .name = "hp-neptune-scorpio",
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_load = pm_pre_load,
    .subsections = (const VMStateDescription * const []) {
        &vmstate_hpn_scorpio_pump,
        NULL
    },
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_ARRAY(reg, HPNScorpio, HPN_SCORPIO_NREGS),
        VMSTATE_UINT8_ARRAY(ssd, HPNScorpio, HPN_SCORPIO_DAA_REGS),
        VMSTATE_UINT8_ARRAY(lsd, HPNScorpio, HPN_SCORPIO_DAA_REGS),
        VMSTATE_UINT16_ARRAY(ram, HPNScorpio, HPN_SCORPIO_RAM_WORDS),
        VMSTATE_UINT16_ARRAY(ext, HPNScorpio, HPN_SCORPIO_RAM_WORDS),
        VMSTATE_UINT8_ARRAY(ccode, HPNScorpio, HPN_SCORPIO_CCODE_SIZE),
        VMSTATE_UINT8_ARRAY(dcode, HPNScorpio, HPN_SCORPIO_DCODE_SIZE),
        VMSTATE_UINT8(dsp_state, HPNScorpio),
        VMSTATE_INT64(dsp_ready_at, HPNScorpio),
        VMSTATE_INT64(newc_at, HPNScorpio),
        VMSTATE_INT64(mbox_at, HPNScorpio),
        VMSTATE_INT64(hookflag_at, HPNScorpio),
        VMSTATE_INT64(pulse_done_at, HPNScorpio),
        VMSTATE_UINT8(pulse_digit, HPNScorpio),
        VMSTATE_UINT8(dl_mode, HPNScorpio),
        VMSTATE_UINT8(dl_sum, HPNScorpio),
        VMSTATE_UINT8(dl_latched, HPNScorpio),
        VMSTATE_UINT32(dl_addr, HPNScorpio),
        VMSTATE_UINT32(dl_count, HPNScorpio),
        VMSTATE_UINT8(pin_reset, HPNScorpio),
        VMSTATE_UINT8(reset_seen, HPNScorpio),
        VMSTATE_UINT8(irq_level, HPNScorpio),
        VMSTATE_UINT8(tx_on, HPNScorpio),
        VMSTATE_UINT8(tx_conf, HPNScorpio),
        VMSTATE_UINT32(tx_f1, HPNScorpio),
        VMSTATE_UINT32(tx_f2, HPNScorpio),
        VMSTATE_INT64(tx_at, HPNScorpio),
        VMSTATE_UINT8(cord, HPNScorpio),
        VMSTATE_UINT8(in_use, HPNScorpio),
        VMSTATE_UINT8(hook, HPNScorpio),
        VMSTATE_UINT8(line_state, HPNScorpio),
        VMSTATE_UINT8(line_sig, HPNScorpio),
        VMSTATE_UINT8(ring_cng, HPNScorpio),
        VMSTATE_INT64(state_at, HPNScorpio),
        VMSTATE_INT64(sig_at, HPNScorpio),
        VMSTATE_INT64(sig_until, HPNScorpio),
        VMSTATE_INT64(digit_at, HPNScorpio),
        VMSTATE_UINT32(rings_max, HPNScorpio),
        VMSTATE_UINT32(rings_sent, HPNScorpio),
        VMSTATE_UINT32(calls_out, HPNScorpio),
        VMSTATE_UINT32(calls_in, HPNScorpio),
        VMSTATE_UINT8_ARRAY(digits, HPNScorpio, HPN_SCORPIO_DIGITS),
        VMSTATE_UINT32(ndigits, HPNScorpio),
        VMSTATE_UINT64_ARRAY(par, HPNScorpio, HPN_LP_N),
        VMSTATE_STRUCT_ARRAY(plan, HPNScorpio, HPN_SIG_N, 1,
                             vmstate_hpn_line_tone, HPNLineTone),
        VMSTATE_STRUCT_ARRAY(evq, HPNScorpio, HPN_SCORPIO_EVQ, 1,
                             vmstate_hpn_line_event, HPNLineEvent),
        VMSTATE_UINT32(ev_count, HPNScorpio),
        VMSTATE_UINT64(n_access, HPNScorpio),
        VMSTATE_UINT64(trace_hash, HPNScorpio),
        VMSTATE_UINT32(n_boot, HPNScorpio),
        VMSTATE_UINT32(n_download, HPNScorpio),
        VMSTATE_UINT32(n_mbox, HPNScorpio),
        VMSTATE_UINT32(n_irq, HPNScorpio),
        VMSTATE_UINT32(n_reset, HPNScorpio),
        VMSTATE_END_OF_LIST()
    },
};
