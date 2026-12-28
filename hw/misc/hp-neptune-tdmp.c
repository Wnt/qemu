/*
 * HP "neptune" SoC (Color LaserJet MFP M477) TDMP: the four-thread
 * register-program sequencer of the print-video pipeline, at 0xE0800000
 * (BSP device 0x64, IRQ source 0x87 = controller line 36 on board 0xf).
 *
 * Recovered from:
 *   the firmware reset (TDMPReset = 1, then 0), the firmware init (DMA
 *   configs 0x46f, Priority, IRQEn = 0xf, IRQ = 0xf W1C, Poll0 values,
 *   Control |= 0x28000081), the firmware start of one plane (TDMPxStripCount
 *   = strips - 1, TDMPxSource = program, TDMPNextEnable |= 0x102 << 2*ch'),
 *   the firmware the ISR (TDMPIRQ bits 3:0 = channel finished, W1C; channel
 *   -> plane map at page config +0x134..0x137), the firmware register dump,
 *   the firmware the instruction encoder, the firmware a program walker.
 * Register names come from the firmware's own name table.
 *
 * Registers (32-bit, big-endian; V = seen in code, I = inferred):
 *   +0x000 Reset          W   1 = stop every channel and clear state (V)
 *   +0x004 Control        RW  storage (V)
 *   +0x008 IRQ            R/W1C  bit c = channel c ran its END (V)
 *   +0x00c IRQEn          RW  IRQ line = IRQ & IRQEn (V: 0xf)
 *   +0x010..01c CSource/MSource/YSource/KSource   program address (V)
 *   +0x020..02c xStripCount  strips - 1 (V); storage, the program itself
 *                            carries its strips (I)
 *   +0x030..04c xPoll0/1, +0x050..06c xSema0/1, +0x070 Priority, +0x074
 *               Debug   storage (V: read, written at init)
 *   +0x078/07c/080/084 Current/Previous instruction and argument (R, I)
 *   +0x088 CurrentPointer, +0x08c..098 xPointer   program counters (R, I)
 *   +0x0a4 DebugWFI       written 2 by programs between bands (V); storage
 *   +0x0ac NextEnable     bits 4:1 = run channel 0..3 (V: 0x102/0x404/
 *                         0x1008/0x4010 with the matching Source);
 *                         a write that sets bit (c + 1) starts channel c at
 *                         xSource; reads back the running channels (I)
 *   +0x0c4 CompareDataA, +0x0c8 CompareDataB, +0x0cc CompareMask,
 *   +0x0d0 CompareControlStatus, +0x0d4 CompareResult   compare unit (V)
 *   +0x200.. WriteDMA, +0x300.. CopyDMA, +0x400.. InstructionDMA config and
 *            debug; +0x504/+0x544 snoop   storage (V: 0x46f)
 *
 * Instruction words:
 *   [a|0][v]          a >= 0x400: write v to a                   (op 0x11)
 *   [a|1][d]          copy the word at a (RAM or register) to d   (op 0x13)
 *   [a|2][n][v0..]    write n words to a, a+4, ...                (op 0x12)
 *   [a|3][n][d]       copy n words from a.. to d..                (op 0x14)
 *   [0][t]            jump to t (I: the poll loops jump back to the copy
 *                     before "9, 0xb"; band lists end in one)
 *   [1]               end of a pass: counts one strip; while strips remain
 *                     (xStripCount + 1 at the start) the channel restarts
 *                     at xSource, else it stops with IRQ bit c (I, from
 *                     run time: a 3-band program, StripCount 32 and a
 *                     33-descriptor band chain per column)
 *   [4]               end of a strip that is not the pass's last: counts
 *                     one strip (I, same evidence); after the plane's last
 *                     strip (StripCount + 1 counted) the channel stops
 *                     there with IRQ bit c, as at [1] (V)
 *   [9]               compare: Result = ((A ^ B) & Mask) == 0, inverted
 *                     unless Control bit 2 (I: Control 1 is used to wait
 *                     for "changed", 5 for "equal")
 *   [0xb]             skip the next instruction when Result is set (I)
 *   [3][x], [7][x]    two-word, meaning unknown: skipped
 *   [2] [5] [6] [8], 0x1xx, 0x2xx, 0x3xx   one word, meaning unknown
 *                     (5 marks a
 *                     GrafitD band; 0x3xx a delay): no-ops here
 *
 * Execution model: data are moved by the units the programs drive, so the
 * sequencer only issues their register accesses through the system bus
 * (address_space_memory, big-endian words). Channels run in virtual time
 * on one timer, `ns-per-insn` per instruction, at most `burst` instructions
 * per channel per slice; a backward jump (a poll loop) ends the slice and
 * the channel continues `poll-ns` later, so polling costs no host time.
 *
 * Band lock. The four channels share one decompress
 * front end (DataDMA, GrafitD, DeltaD, SCU, CSC, BM + OpalDMA, Opal): a
 * band's program sets the units up, starts DataDMA, waits for DataDMADesc
 * to move and then saves DataDMADesc, DeltaDDMADesc, the BM registers
 * (BMPack ... BMCurrLineCount) and the Opal state into its own program
 * words, which the program of the column's next band restores (V).
 * That only works if no
 * other channel touches the front end between a band's first write and its
 * saves (I: the hardware runs one channel's band at a time). Without the
 * lock a slice that ends inside a band lets the other channels run their
 * bands there; their DataDMA go moves DataDMADesc and their BM writes
 * replace BMPack, and the interrupted channel then saves the other
 * channel's state: its next band restores another column's chain position
 * or another colour's BMPack. With an Epic engine (id 0x1C) the colours'
 * programs run in step and walk the same chains in the same column order,
 * so the saves came out right (V);
 * with Madrid (0x1E) colours 2 and 3 send their strips right to
 * left and
 * the bands are longer, and the wrong saves made colour 2 repeat bands up
 * to the raster cap and colour 3 run off its chain, so no page ended (V).
 * With the lock a channel that has begun a band keeps the
 * sequencer until the band's end (a write of 2 to DebugWFI, or an end of
 * strip [4] / pass [1], or a stop); the band's end also ends its slice, and
 * the other channels take their turns from the next one on. A poll inside
 * a band keeps the lock. band-lock: 0 = off, 1 = on, 2 = auto (default):
 * on for a channel start while a video channel's Control has bit 24 set
 * (field 24:21 = 8, Madrid engines; hp-neptune-video), so the Epic pages
 * (field 6) run exactly as before and their goldens do not move.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "hw/core/boards.h"
#include "system/memory_cached.h"
#include "qom/object.h"
#include "trace.h"
#include "hw/misc/hp-neptune-video.h"

#define TYPE_HP_NEPTUNE_TDMP "hp-neptune-tdmp"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneTdmpState, HP_NEPTUNE_TDMP)

#define TDMP_MMIO_SIZE  0x1000
#define TDMP_NREGS      (TDMP_MMIO_SIZE / 4)
#define TDMP_NCH        4

#define R_RESET     0x000
#define R_CONTROL   0x004
#define R_IRQ       0x008
#define R_IRQEN     0x00c
#define R_SOURCE    0x010
#define R_STRIPS    0x020
#define R_CURINSN   0x078
#define R_CURARG    0x07c
#define R_PREVINSN  0x080
#define R_PREVARG   0x084
#define R_CURPTR    0x088
#define R_POINTER   0x08c
#define R_NEXTEN    0x0ac
#define R_CMPA      0x0c4
#define R_CMPB      0x0c8
#define R_CMPMASK   0x0cc
#define R_CMPCTL    0x0d0
#define R_CMPRES    0x0d4
#define R_DEBUGWFI  0x0a4
#define TDMP_BASE   0xE0800000u

#define REG(s, o)   ((s)->regs[(o) >> 2])

/* guard against a runaway program: at most this many words per channel run */
#define TDMP_MAX_INSNS_PER_RUN  (64u << 20)

struct HPNeptuneTdmpState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    qemu_irq irq;
    QEMUTimer *timer;

    uint32_t regs[TDMP_NREGS];
    uint32_t pc[TDMP_NCH];
    uint32_t running;           /* bit c: channel c active */
    uint32_t wake[TDMP_NCH];    /* channel c waits for the next poll slice */
    uint32_t executed[TDMP_NCH];
    uint32_t strips_left[TDMP_NCH];
    uint32_t runs;              /* channel starts since reset (statistics) */
    uint32_t cmp_src[TDMP_NCH]; /* last word copied into CompareDataA/B
                                   (diagnostics only, not migrated) */

    uint32_t ns_per_insn;
    uint32_t poll_ns;
    uint32_t burst;

    /* band lock*/
    uint32_t band_lock;         /* property: 0 off, 1 on, 2 auto */
    bool lock_on;               /* in force for the running channels */
    int32_t lock_ch;            /* channel inside a band, -1 = none */
    uint32_t lock_waits;        /* channel turns skipped (statistics) */
    Object *video;
};

static void hpn_tdmp_update_irq(HPNeptuneTdmpState *s)
{
    qemu_set_irq(s->irq, (REG(s, R_IRQ) & REG(s, R_IRQEN) & 0xf) != 0);
}

/*
 * The programs and the words they copy are mostly in DRAM: at 0 (the
 * machine's RAM region) or in its uncached alias at 0x40000000, where the
 * firmware keeps DMA programs.  address_space_ldl_be/stl_be translate every
 * word through the flat view under RCU, which made this device a quarter of
 * QEMU's host time while pages print. DRAM words go through a
 * MemoryRegionCache per window instead: the same bytes, the same order, and
 * a cached store marks the page dirty and invalidates translated code
 * exactly as the uncached store does (address_space_cache_invalidate ->
 * invalidate_and_set_dirty).  Everything else (device registers, flash)
 * keeps the uncached path.  Host speed only: no guest-visible change, no
 * change in virtual time.
 */
#define TDMP_RAM_ALIAS  0x40000000u

typedef struct TdmpWindow {
    MemoryRegionCache cache;
    hwaddr base, len;           /* len 0: not mapped */
} TdmpWindow;

static TdmpWindow tdmp_win[2];
static bool tdmp_win_tried;

static TdmpWindow *tdmp_window(uint32_t a)
{
    if (!tdmp_win_tried) {
        MachineState *ms = MACHINE(qdev_get_machine());

        tdmp_win_tried = true;
        for (int i = 0; i < 2; i++) {
            TdmpWindow *w = &tdmp_win[i];
            int64_t len = -1;

            w->base = i ? TDMP_RAM_ALIAS : 0;
            if (ms->ram_size) {
                len = address_space_cache_init(&w->cache, &address_space_memory,
                                               w->base, ms->ram_size, true);
            }
            if (len > 0) {
                w->len = len;
            } else {
                address_space_cache_init_empty(&w->cache);
                w->len = 0;
            }
        }
    }
    for (int i = 0; i < 2; i++) {
        TdmpWindow *w = &tdmp_win[i];

        if (a >= w->base && a - w->base < w->len && w->len - (a - w->base) >= 4) {
            return w;
        }
    }
    return NULL;
}

static uint32_t bus_ld(uint32_t a, bool *ok)
{
    MemTxResult r = MEMTX_OK;
    uint32_t v;

    TdmpWindow *w = tdmp_window(a);

    if (w) {
        v = address_space_ldl_be_cached(&w->cache, a - w->base,
                                        MEMTXATTRS_UNSPECIFIED, &r);
    } else {
        v = address_space_ldl_be(&address_space_memory, a,
                                 MEMTXATTRS_UNSPECIFIED, &r);
    }
    if (r != MEMTX_OK) {
        *ok = false;
    }
    return v;
}

static void bus_st(uint32_t a, uint32_t v, bool *ok)
{
    MemTxResult r = MEMTX_OK;

    TdmpWindow *w = tdmp_window(a);

    if (w) {
        address_space_stl_be_cached(&w->cache, a - w->base, v,
                                    MEMTXATTRS_UNSPECIFIED, &r);
        address_space_cache_invalidate(&w->cache, a - w->base, 4);
    } else {
        address_space_stl_be(&address_space_memory, a, v,
                             MEMTXATTRS_UNSPECIFIED, &r);
    }
    if (r != MEMTX_OK) {
        *ok = false;
    }
}

/*
 * A block of words, moved with its two ends found once.  The firmware loads
 * the line buffers, the halftone screens and the colour tables again for every
 * strip of every plane, 28 million words for an A4 page, and saves some of
 * them to DRAM in between: a flat-view walk and two accessor calls for each
 * word were most of a page's host time.  Each word is still read and then
 * written before the next one, by the same handlers bus_ld and bus_st reach;
 * a block in DRAM is marked dirty (and its translated code dropped) once, for
 * the whole range.  False: nothing was moved, take the word-by-word path.
 */
#define TDMP_BLOCK_MIN  4

typedef struct TdmpEnd {
    uint8_t *ram;               /* DRAM, or NULL: */
    MemoryRegion *mr;           /* a device window's handlers */
    hwaddr off;
    bool *busy;                 /* the device's re-entrancy guard, or NULL */
} TdmpEnd;

/* the caller holds the RCU read lock */
static bool tdmp_end(TdmpEnd *e, uint32_t a, hwaddr bytes, bool write)
{
    TdmpWindow *w = tdmp_window(a);
    const MemoryRegionOps *ops;
    hwaddr len = bytes;

    if (w) {
        e->off = a - w->base;
        if (!w->cache.ptr || w->len - e->off < bytes) {
            return false;
        }
        e->ram = (uint8_t *)w->cache.ptr + e->off;
        return true;
    }
    e->ram = NULL;
    e->busy = NULL;
    e->mr = address_space_translate(&address_space_memory, a, &e->off, &len,
                                    write, MEMTXATTRS_UNSPECIFIED);
    if (len < bytes || memory_region_is_ram(e->mr) ||
        memory_region_is_romd(e->mr)) {
        return false;
    }
    /* as in system/memory.c: a device that is in one of its handlers takes no
     * other access (the word path then refuses and reports it) */
    if (e->mr->dev && !e->mr->disable_reentrancy_guard && !e->mr->readonly) {
        e->busy = &e->mr->dev->mem_reentrancy_guard.engaged_in_io;
        if (*e->busy) {
            return false;
        }
    }
    ops = e->mr->ops;
    return ops && (write ? ops->write != NULL : ops->read != NULL) &&
           !ops->valid.accepts && !e->mr->ioeventfd_nb &&
           ops->endianness == DEVICE_BIG_ENDIAN &&
           ops->valid.min_access_size <= 4 && ops->valid.max_access_size >= 4 &&
           ops->impl.min_access_size <= 4 && ops->impl.max_access_size >= 4;
}

static uint32_t tdmp_end_ld(TdmpEnd *e, hwaddr i)
{
    uint32_t v;

    if (e->ram) {
        return ldl_be_p(e->ram + i);
    }
    if (e->busy) {
        *e->busy = true;
    }
    v = e->mr->ops->read(e->mr->opaque, e->off + i, 4);
    if (e->busy) {
        *e->busy = false;
    }
    return v;
}

static void tdmp_end_st(TdmpEnd *e, hwaddr i, uint32_t v)
{
    if (e->ram) {
        stl_be_p(e->ram + i, v);
        return;
    }
    if (e->busy) {
        *e->busy = true;
    }
    e->mr->ops->write(e->mr->opaque, e->off + i, v, 4);
    if (e->busy) {
        *e->busy = false;
    }
}

static bool bus_block(uint32_t dst, uint32_t src, uint32_t n)
{
    hwaddr bytes = 4 * (hwaddr)n;
    TdmpEnd d, s;

    if (n < TDMP_BLOCK_MIN || (src & 3) || (dst & 3)) {
        return false;
    }
    RCU_READ_LOCK_GUARD();
    if (!tdmp_end(&s, src, bytes, false) || !tdmp_end(&d, dst, bytes, true)) {
        return false;
    }
    for (hwaddr i = 0; i < bytes; i += 4) {
        tdmp_end_st(&d, i, tdmp_end_ld(&s, i));
    }
    if (d.ram) {
        address_space_cache_invalidate(&tdmp_window(dst)->cache, d.off, bytes);
    }
    return true;
}

static void hpn_tdmp_stop(HPNeptuneTdmpState *s, int c, bool irq)
{
    if (s->lock_ch == c) {
        s->lock_ch = -1;
    }
    s->running &= ~(1u << c);
    REG(s, R_NEXTEN) &= ~(1u << (c + 1));
    if (irq) {
        REG(s, R_IRQ) |= 1u << c;
        hpn_tdmp_update_irq(s);
    }
    trace_hpn_tdmp_end(c, s->pc[c], s->executed[c], irq);
}

/*
 * Execute one instruction of channel c. Returns false when the channel's
 * slice ends (end, poll loop, error).
 */
static bool hpn_tdmp_step(HPNeptuneTdmpState *s, int c)
{
    uint32_t pc = s->pc[c];
    bool ok = true;
    uint32_t w = bus_ld(pc, &ok), a, n, x, i;
    uint32_t next = pc + 4;
    bool cont = true;

    if (s->lock_on && s->lock_ch < 0) {
        s->lock_ch = c;                         /* a band begins */
    }
    REG(s, R_PREVINSN) = REG(s, R_CURINSN);
    REG(s, R_PREVARG) = REG(s, R_CURARG);
    REG(s, R_CURINSN) = w;
    REG(s, R_CURPTR) = pc;
    if (!ok) {
        goto bad;
    }
    s->executed[c]++;
    if (w >= 0x400) {
        a = w & ~3u;
        switch (w & 3) {
        case 0:                                 /* write */
            x = bus_ld(pc + 4, &ok);
            REG(s, R_CURARG) = x;
            trace_hpn_tdmp_insn(c, pc, w, x, 0);
            bus_st(a, x, &ok);
            next = pc + 8;
            if (a == TDMP_BASE + R_DEBUGWFI && x == 2 && s->lock_ch == c) {
                s->lock_ch = -1;                /* the band's end */
                cont = false;
            }
            break;
        case 1:                                 /* copy word */
            n = bus_ld(pc + 4, &ok);
            REG(s, R_CURARG) = n;
            x = bus_ld(a, &ok);
            trace_hpn_tdmp_insn(c, pc, w, n, x);
            bus_st(n & ~3u, x, &ok);
            if ((n & ~0xfffu) == 0xE0800000u &&
                ((n & 0xffc) == R_CMPA || (n & 0xffc) == R_CMPB)) {
                s->cmp_src[c] = a;
            }
            next = pc + 8;
            break;
        case 2:                                 /* burst write */
            n = bus_ld(pc + 4, &ok);
            REG(s, R_CURARG) = n;
            trace_hpn_tdmp_insn(c, pc, w, n, 0);
            if (n > 0x10000) {
                goto bad;
            }
            for (i = bus_block(a, pc + 8, n) ? n : 0; i < n && ok; i++) {
                bus_st(a + 4 * i, bus_ld(pc + 8 + 4 * i, &ok), &ok);
            }
            next = pc + 8 + 4 * n;
            break;
        default:                                /* block copy */
            n = bus_ld(pc + 4, &ok);
            x = bus_ld(pc + 8, &ok);
            REG(s, R_CURARG) = n;
            trace_hpn_tdmp_insn(c, pc, w, n, x);
            if (n > 0x10000) {
                goto bad;
            }
            for (i = bus_block(x & ~3u, a, n) ? n : 0; i < n && ok; i++) {
                bus_st((x & ~3u) + 4 * i, bus_ld(a + 4 * i, &ok), &ok);
            }
            next = pc + 12;
            break;
        }
    } else {
        switch (w) {
        case 0:                                 /* jump */
            x = bus_ld(pc + 4, &ok);
            REG(s, R_CURARG) = x;
            trace_hpn_tdmp_insn(c, pc, w, x, 0);
            next = x;
            if (x <= pc) {
                cont = false;                   /* poll loop: yield */
                s->wake[c] = 1;
            }
            break;
        case 1:                                 /* end of strip / program */
            trace_hpn_tdmp_insn(c, pc, w, s->strips_left[c], 0);
            if (s->strips_left[c] > 1) {
                s->strips_left[c]--;
                next = REG(s, R_SOURCE + 4 * c);
                cont = false;
                s->wake[c] = 1;
                if (s->lock_ch == c) {
                    s->lock_ch = -1;
                }
                break;
            }
            s->strips_left[c] = 0;
            s->pc[c] = pc + 4;
            hpn_tdmp_stop(s, c, true);
            return false;
        case 4:                                 /* end of strip */
            trace_hpn_tdmp_insn(c, pc, w, s->strips_left[c], 0);
            if (s->strips_left[c] > 1) {
                s->strips_left[c]--;
                if (s->lock_ch == c) {
                    s->lock_ch = -1;
                    cont = false;
                }
                break;
            }
            /*
             * The plane's last strip ends here, inside the pass (track
             * BF): a program of k strips per pass runs StripCount + 1
             * strips, which need not be a multiple of k. Going on ran a
             * strip beyond the band chains: its DataDMA go on the chain's
             * end marker never moved DataDMADesc, and the poll after it
             * spun until the runaway guard, without the channel's IRQ, so
             * the page never completed (V).
             */
            s->strips_left[c] = 0;
            s->pc[c] = pc + 4;
            hpn_tdmp_stop(s, c, true);
            return false;
        case 9: {                               /* compare */
            bool eq = ((REG(s, R_CMPA) ^ REG(s, R_CMPB)) &
                       REG(s, R_CMPMASK)) == 0;
            bool res = (REG(s, R_CMPCTL) & 4) ? eq : !eq;

            REG(s, R_CMPRES) = res;
            trace_hpn_tdmp_insn(c, pc, w, REG(s, R_CMPA), REG(s, R_CMPB));
            break;
        }
        case 0xb:                               /* skip next if result */
            trace_hpn_tdmp_insn(c, pc, w, REG(s, R_CMPRES), 0);
            if (REG(s, R_CMPRES)) {
                x = bus_ld(next, &ok);
                if (x >= 0x400) {
                    switch (x & 3) {
                    case 0: case 1: next += 8; break;
                    case 2: next += 8 + 4 * bus_ld(next + 4, &ok); break;
                    default: next += 12; break;
                    }
                } else if (x == 0 || x == 3 || x == 7) {
                    next += 8;
                } else {
                    next += 4;
                }
            }
            break;
        case 3:
        case 7:
            x = bus_ld(pc + 4, &ok);
            trace_hpn_tdmp_insn(c, pc, w, x, 0);
            next = pc + 8;
            break;
        default:
            trace_hpn_tdmp_insn(c, pc, w, 0, 0);
            break;
        }
    }
    if (!ok) {
        goto bad;
    }
    s->pc[c] = next;
    REG(s, R_POINTER + 4 * c) = next;
    if (s->executed[c] > TDMP_MAX_INSNS_PER_RUN) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-tdmp: channel %d runaway "
                      "at 0x%08x, stopped\n", c, pc);
        trace_hpn_tdmp_runaway(c, pc, s->cmp_src[c], REG(s, R_PREVINSN),
                               REG(s, R_CMPA), REG(s, R_CMPB),
                               REG(s, R_CMPMASK), REG(s, R_CMPCTL));
        hpn_tdmp_stop(s, c, false);
        return false;
    }
    return cont;
bad:
    qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-tdmp: channel %d bus error or "
                  "bad instruction 0x%08x at 0x%08x, stopped\n", c, w, pc);
    hpn_tdmp_stop(s, c, false);
    return false;
}

static void hpn_tdmp_schedule(HPNeptuneTdmpState *s, int64_t delay)
{
    if (s->running) {
        int64_t t = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + delay;

        if (!timer_pending(s->timer) || timer_expire_time_ns(s->timer) > t) {
            timer_mod(s->timer, t);
        }
    }
}

static void hpn_tdmp_tick(void *opaque)
{
    HPNeptuneTdmpState *s = opaque;
    bool polling = false, busy = false;
    /* band lock: a channel inside a band goes first, the others in order */
    int first = s->lock_ch >= 0 ? s->lock_ch : 0;

    for (int i = 0; i < TDMP_NCH; i++) {
        int c = (first + i) % TDMP_NCH;
        uint32_t k;

        if (!(s->running & (1u << c))) {
            continue;
        }
        if (s->lock_ch >= 0 && s->lock_ch != c) {
            s->lock_waits++;
            busy = true;
            continue;
        }
        s->wake[c] = 0;
        for (k = 0; k < s->burst; k++) {
            if (!hpn_tdmp_step(s, c)) {
                break;
            }
        }
        if (s->running & (1u << c)) {
            if (s->wake[c]) {
                polling = true;
            } else {
                busy = true;
            }
        }
    }
    if (busy) {
        hpn_tdmp_schedule(s, (int64_t)s->burst * s->ns_per_insn);
    } else if (polling) {
        hpn_tdmp_schedule(s, s->poll_ns);
    }
}

static void hpn_tdmp_start(HPNeptuneTdmpState *s, int c)
{
    s->pc[c] = REG(s, R_SOURCE + 4 * c);
    REG(s, R_POINTER + 4 * c) = s->pc[c];
    s->executed[c] = 0;
    s->strips_left[c] = REG(s, R_STRIPS + 4 * c) + 1;
    s->wake[c] = 0;
    s->running |= 1u << c;
    s->runs++;
    if (s->band_lock == 2 && !s->video) {
        s->video = object_resolve_path_type("", "hp-neptune-video", NULL);
    }
    s->lock_on = s->band_lock == 1 ||
                 (s->band_lock == 2 && s->video && hpn_video_madrid(s->video));
    if (!s->lock_on) {
        s->lock_ch = -1;
    }
    trace_hpn_tdmp_start(c, s->pc[c], REG(s, R_STRIPS + 4 * c));
    trace_hpn_tdmp_band_lock(c, s->lock_on);
    hpn_tdmp_schedule(s, s->ns_per_insn);
}

static void hpn_tdmp_do_reset(HPNeptuneTdmpState *s)
{
    timer_del(s->timer);
    memset(s->regs, 0, sizeof(s->regs));
    memset(s->pc, 0, sizeof(s->pc));
    memset(s->wake, 0, sizeof(s->wake));
    memset(s->executed, 0, sizeof(s->executed));
    s->running = 0;
    s->lock_on = false;
    s->lock_ch = -1;
    qemu_set_irq(s->irq, 0);
}

static uint64_t hpn_tdmp_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneTdmpState *s = opaque;
    uint32_t v = REG(s, off);

    if (off == R_NEXTEN) {
        v = (v & ~0x1eu) | (s->running << 1);
    }
    trace_hpn_tdmp_read(off, v);
    return v;
}

static void hpn_tdmp_write(void *opaque, hwaddr off, uint64_t val,
                           unsigned size)
{
    HPNeptuneTdmpState *s = opaque;
    uint32_t v = val;

    trace_hpn_tdmp_write(off, v);
    switch (off) {
    case R_RESET:
        if (v & 1) {
            uint32_t keep = REG(s, R_IRQEN);

            hpn_tdmp_do_reset(s);
            REG(s, R_IRQEN) = keep;
        }
        REG(s, R_RESET) = v;
        break;
    case R_IRQ:
        REG(s, R_IRQ) &= ~v;
        hpn_tdmp_update_irq(s);
        break;
    case R_IRQEN:
        REG(s, R_IRQEN) = v;
        hpn_tdmp_update_irq(s);
        break;
    case R_CURINSN: case R_CURARG: case R_PREVINSN: case R_PREVARG:
    case R_CURPTR: case R_POINTER: case R_POINTER + 4: case R_POINTER + 8:
    case R_POINTER + 12:
        break;                                  /* read-only */
    case R_NEXTEN:
        REG(s, R_NEXTEN) = v;
        for (int c = 0; c < TDMP_NCH; c++) {
            if ((v & (1u << (c + 1))) && !(s->running & (1u << c))) {
                hpn_tdmp_start(s, c);
            }
        }
        break;
    default:
        REG(s, off) = v;
        break;
    }
}

static const MemoryRegionOps hpn_tdmp_ops = {
    .read = hpn_tdmp_read,
    .write = hpn_tdmp_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_tdmp_reset(DeviceState *dev)
{
    HPNeptuneTdmpState *s = HP_NEPTUNE_TDMP(dev);

    hpn_tdmp_do_reset(s);
    s->runs = 0;
}

static void hpn_tdmp_init(Object *obj)
{
    HPNeptuneTdmpState *s = HP_NEPTUNE_TDMP(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_tdmp_ops, s,
                          TYPE_HP_NEPTUNE_TDMP, TDMP_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_tdmp_tick, s);
}

/* band lock state: only sent while in force, so Epic snapshots stay as before */
static bool hpn_tdmp_lock_needed(void *opaque)
{
    HPNeptuneTdmpState *s = opaque;

    return s->lock_on || s->lock_ch >= 0;
}

static const VMStateDescription vmstate_hpn_tdmp_lock = {
    .name = TYPE_HP_NEPTUNE_TDMP "/band-lock",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = hpn_tdmp_lock_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(lock_on, HPNeptuneTdmpState),
        VMSTATE_INT32(lock_ch, HPNeptuneTdmpState),
        VMSTATE_END_OF_LIST()
    },
};

static int hpn_tdmp_pre_load(void *opaque)
{
    HPNeptuneTdmpState *s = opaque;

    s->lock_on = false;
    s->lock_ch = -1;
    return 0;
}

static const VMStateDescription vmstate_hpn_tdmp = {
    .name = TYPE_HP_NEPTUNE_TDMP,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_load = hpn_tdmp_pre_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, HPNeptuneTdmpState, TDMP_NREGS),
        VMSTATE_UINT32_ARRAY(pc, HPNeptuneTdmpState, TDMP_NCH),
        VMSTATE_UINT32(running, HPNeptuneTdmpState),
        VMSTATE_UINT32_ARRAY(wake, HPNeptuneTdmpState, TDMP_NCH),
        VMSTATE_UINT32_ARRAY(executed, HPNeptuneTdmpState, TDMP_NCH),
        VMSTATE_UINT32_ARRAY(strips_left, HPNeptuneTdmpState, TDMP_NCH),
        VMSTATE_UINT32(runs, HPNeptuneTdmpState),
        VMSTATE_TIMER_PTR(timer, HPNeptuneTdmpState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_hpn_tdmp_lock,
        NULL
    },
};

static const Property hpn_tdmp_props[] = {
    DEFINE_PROP_UINT32("ns-per-insn", HPNeptuneTdmpState, ns_per_insn, 20),
    DEFINE_PROP_UINT32("poll-ns", HPNeptuneTdmpState, poll_ns, 2000),
    DEFINE_PROP_UINT32("burst", HPNeptuneTdmpState, burst, 256),
    DEFINE_PROP_UINT32("band-lock", HPNeptuneTdmpState, band_lock, 2),
};

static void hpn_tdmp_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_legacy_reset(dc, hpn_tdmp_reset);
    device_class_set_props(dc, hpn_tdmp_props);
    dc->vmsd = &vmstate_hpn_tdmp;
    dc->desc = "HP neptune TDMP print-video register-program sequencer";
}

static const TypeInfo hpn_tdmp_info = {
    .name = TYPE_HP_NEPTUNE_TDMP,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneTdmpState),
    .instance_init = hpn_tdmp_init,
    .class_init = hpn_tdmp_class_init,
};

static void hpn_tdmp_register_types(void)
{
    type_register_static(&hpn_tdmp_info);
}

type_init(hpn_tdmp_register_types)
