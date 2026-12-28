/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the memory (DDR) controller's
 * region write monitor, part of BSP device 0x78 at 0xE0400000.
 *
 * This is what stops a running printer when something writes its code, its
 * read-only data or its low memory (boot loader, first-level translation
 * table at 0x3C000): the crash-log entry "TEXT WRITE / Addr: ... / AXI
 * Info: ...". It is not an MMU fault. The controller compares every write
 * that reaches the DRAM on one of its bus ports with up to four address
 * regions per port and raises an interrupt (IRQ source 0x071, controller
 * line 25 on board 0xf); the firmware's handler logs and reboots.
 *
 * Sources. V = code, M = measured on a real M477fdw over
 * its debug shell, I = inferred.
 *
 * Registers (32-bit, big-endian as the BE8 firmware sees them)
 *
 *   0xE0400044  summary, read: bit 1+p = port p requests (V).
 *               M: reads 0 while a violation
 *               is latched with the port's interrupt enable clear.
 *   port p = 0..3 at 0xE0400300 + p * 0x100:
 *   +0x00 control    bit 31 port on; bits 7:4 write protect of region 4..1;
 *                    bits 3:0 "mode 0" of region 4..1 (V);
 *                    bits 30, 29 options the
 *                    firmware sets (V; M: with both set a violating write
 *                    still reaches the DRAM, i.e. nothing is blocked)
 *   +0x04 int enable bit r-1 = region r (V)
 *   +0x08 status     bit r-1 = region r violated; write 1 to clear (V).
 *                    M: set whether or not the interrupt is enabled.
 *   +0x10 + 8(r-1)   region r start; +0x14 + 8(r-1) region r end, inclusive
 * (V)
 *   +0x40 address, +0x44 info of the violation ("Addr", "AXI Info"). M:
 *                    captured only when the region's interrupt is enabled
 *                    (both read 0 after a violation with it clear), and
 *                    they survive the status clear (V: the handler reads
 *                    them after it).
 *   Every other word of the four port blocks is a plain word store, as the
 *   catch-all gave before this device existed.
 *
 * What the firmware programs (V, and M: identical on the printer and in
 * the emulator): ports 0 and 1, region 3 = the boot code and, with the debug
 * jumper open, region 4 = the main program's text and read-only
 * data, write protect + interrupt, control 0xe00000c0. The
 * firmware lifts the protection for an update.
 *
 * What a write is (M unless noted)
 *
 *  - Only port 0 reports CPU writes. What port 1 carries is unknown; DMA
 *    by devices is not monitored here (I: nothing in the firmware expects a
 *    device to write these ranges).
 *  - The comparison is per 8-byte bus beat: a word store just past an end is a
 *    violation if it shares the last beat, one in the next beat is
 *    not.
 *  - A store through an uncached mapping (the alias at 0x40000000) is on
 *    the bus at once: the violation is latched immediately, address = the
 *    store's DRAM address, info 0xa5.
 *  - A store through a cached mapping stays in the data cache. The monitor
 *    sees the 32-byte line when it is written back: address = line base,
 *    info 0x83.
 *    T23: the
 *    same store was reported after 0.2 s, 2.7 s, 73 s and not within
 *    120 s: the delay is the cache's replacement, not a timer.
 *  - Nothing is blocked and the value does not matter: storing a word's
 *    own value is a violation, and a changed word is in the DRAM after it.
 *  - The check is made when the write reaches the bus, with the regions as
 *    they are then (I, from the above and from the firmware: it rewrites
 *    the translation table and its vectors while the protection is lifted
 *    through the uncached alias or with the data cache off, never through
 *    the data cache).
 *
 * Model
 *
 *  - CPU stores to the pages of port 0's regions take the store slow path
 *    (exec/cpu-store-hook.h). A store that goes to the bus at once
 *    (hpn_cache_map: uncached mapping, or data cache off) is checked at
 *    once. A store into the write-back cache makes its line pending; the
 *    line is checked when it is written back: after "writeback-ms" of
 *    virtual time (default 2000; the hardware's delay varies, see above),
 *    or earlier when the firmware cleans it out of both cache levels
 *    (CP15 clean by address or set/way, then the L2 controller's clean;
 *    with L2 off the L1 clean is enough). An invalidate without clean
 *    drops the pending line: no bus write, no violation.
 *  - A pending line is tracked for every region that has been write
 *    protected since reset, protected at the moment or not, so "lift the
 *    protection, store through the cache, protect again" ends as it does
 *    on the printer: a violation when the line is written back.
 *  - Address and info are captured when a violation is latched for a
 *    region whose interrupt is enabled and no enabled violation is waiting
 *    (I: first one wins; the hardware's rule for a second violation before
 *    the clear is not known).
 *  - The interrupt reaches the CPU "irq-latency-ns" of virtual time after
 *    the request appears (default 111, i.e. 111 instructions under -icount
 *    shift=0). M, one sample: in T22 the shell thread's store instruction
 *    is a code address and the crash log's first address, the interrupted
 *    instruction, is, which that thread first reaches 112
 *    instructions after it started the store (then again after 340 and
 *    623; the smallest is used). So the address in a "TEXT WRITE" entry of
 *    an uncached store is near the store, not at it. Status, address, info
 *    and the summary change at once (M: T23/T24 read the status in the next
 *    shell command; a finer measurement is not possible over the shell).
 *  - The interrupt is an FIQ on the printer; the machine routes this
 *    device's line to FIQ (hw/intc/hp-neptune-intc.c).
 *  - Reset values are what the printer shows for the words the firmware
 *    never writes (M at Ready; stage 1, which the emulator skips, or the
 *    hardware sets them): region 1 end 0xffffffff on all ports, region 2
 *    end 0xffffffff on ports 0 and 1, status 1 on ports 1 and 2.
 *  - Snapshots made before this device existed hold the words in the
 *    catch-all: they are taken over on first use (as hp-neptune-l2c does),
 *    so old snapshots get the protection the firmware had programmed.
 *
 * Not modelled: writes by devices and by the debugger are not checked;
 * "mode 0" and the other controller functions behind summary bits 0 and 5.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qemu/main-loop.h"
#include "qapi/error.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/cpu.h"
#include "migration/vmstate.h"
#include "qom/object.h"
#include "exec/target_page.h"
#include "exec/cpu-store-hook.h"
#include "system/memory.h"
#include "hw/misc/hp-neptune-memprot.h"

OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneMemprotState, HP_NEPTUNE_MEMPROT)

#define MP_PORTS        4
#define MP_REGIONS      4
#define MP_PORT_WORDS   64
#define MP_PENDING      64
#define MP_DEFER        8

#define R_CTRL          0
#define R_INTEN         1
#define R_STATUS        2
#define R_START(r)      (4 + 2 * ((r) - 1))
#define R_END(r)        (5 + 2 * ((r) - 1))
#define R_ADDR          0x10
#define R_INFO          0x11

#define CTRL_ON         0x80000000u
#define CTRL_WP(r)      (0x10u << ((r) - 1))
#define STATUS_W1C      0xc000001fu     /* bits the handler writes back */

#define LVL_L1          0
#define LVL_L2          1

typedef struct MPPending {
    uint32_t line;              /* DRAM offset of the 32-byte line */
    uint32_t level;             /* LVL_L1: in the L1 data cache; LVL_L2 */
    int64_t due;                /* virtual ns of the natural write-back */
} MPPending;

struct HPNeptuneMemprotState {
    SysBusDevice parent_obj;
    MemoryRegion summary_mr;
    MemoryRegion ports_mr;
    qemu_irq irq;
    HPNeptuneIOState *io;
    HPNeptuneCache *cache;
    MemoryRegion *ram;
    ram_addr_t ram_base;
    uint64_t ram_size;
    CPUStoreHook hook;
    QEMUTimer *wb_timer;
    QEMUTimer *irq_timer;
    QEMUBH *defer_bh;

    uint32_t regs[MP_PORTS][MP_PORT_WORDS];
    uint32_t armed;             /* port 0 regions protected since reset */
    bool irq_out;               /* the line to the interrupt controller */
    uint32_t npending;
    MPPending pending[MP_PENDING];
    bool synced;                /* the words are ours, not the catch-all's */

    /* stores seen without leave to raise an interrupt (see store_io) */
    struct {
        uint32_t off;
        uint32_t size;
        bool wb;
    } defer[MP_DEFER];
    unsigned ndefer;

    /* port 0's watched ranges (DRAM offsets, inclusive, line aligned) */
    uint32_t watch_lo[MP_REGIONS], watch_hi[MP_REGIONS];
    unsigned nwatch;

    /* properties */
    bool monitor;
    uint32_t writeback_ms;
    uint32_t info_cached;
    uint32_t info_direct;
    uint32_t irq_latency_ns;
    uint64_t violations;
};

/* ---- registers ---- */

static void mp_rewatch(HPNeptuneMemprotState *s, bool flush);

/*
 * Take the words over from the catch-all (a snapshot from before this
 * device). flush: other TLB entries may exist; not from inside a TLB fill,
 * where this is the first RAM page to be entered after the load.
 */
static void mp_sync(HPNeptuneMemprotState *s, bool flush)
{
    if (s->synced) {
        return;
    }
    s->synced = true;
    if (!s->io) {
        return;
    }
    for (int p = 0; p < MP_PORTS; p++) {
        for (int w = 0; w < MP_PORT_WORDS; w++) {
            uint32_t v;

            /*
             * Not the status and capture words: what the catch-all holds
             * there is the firmware's last write-1-to-clear value, not a
             * state. They keep their reset values (what a printer shows
             * at Ready: nothing latched on port 0).
             */
            if (w == R_STATUS || w == R_ADDR || w == R_INFO) {
                continue;
            }
            if (hp_neptune_io_peek(s->io, HPN_MEMPROT_PORTS_BASE + p * 0x100 +
                                   w * 4, &v)) {
                s->regs[p][w] = v;
            }
        }
    }
    for (int r = 1; r <= MP_REGIONS; r++) {
        if (s->regs[0][R_CTRL] & CTRL_WP(r)) {
            s->armed |= 1u << (r - 1);
        }
    }
    mp_rewatch(s, flush);
}

static bool mp_protected(HPNeptuneMemprotState *s, int p, int r)
{
    uint32_t ctrl = s->regs[p][R_CTRL];

    return (ctrl & CTRL_ON) && (ctrl & CTRL_WP(r));
}

static uint32_t mp_summary(HPNeptuneMemprotState *s)
{
    uint32_t v = 0;

    for (int p = 0; p < MP_PORTS; p++) {
        if (s->regs[p][R_STATUS] & s->regs[p][R_INTEN] & 0xf) {
            v |= 2u << p;
        }
    }
    return v;
}

/* the request line follows the summary; a rise is late by irq-latency-ns */
static void mp_update_irq(HPNeptuneMemprotState *s)
{
    bool req = mp_summary(s) != 0;

    if (!req) {
        timer_del(s->irq_timer);
        if (s->irq_out) {
            s->irq_out = false;
            qemu_set_irq(s->irq, 0);
        }
    } else if (!s->irq_out) {
        if (!s->irq_latency_ns) {
            s->irq_out = true;
            qemu_set_irq(s->irq, 1);
        } else if (!timer_pending(s->irq_timer)) {
            timer_mod(s->irq_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      s->irq_latency_ns);
        }
    }
}

static void mp_irq_timer(void *opaque)
{
    HPNeptuneMemprotState *s = opaque;

    if (mp_summary(s) && !s->irq_out) {
        s->irq_out = true;
        qemu_set_irq(s->irq, 1);
    }
}

/* the pages whose stores we need: port 0, every region armed or protected */
static void mp_rewatch(HPNeptuneMemprotState *s, bool flush)
{
    uint32_t lo[MP_REGIONS], hi[MP_REGIONS];
    unsigned n = 0;

    for (int r = 1; r <= MP_REGIONS && s->monitor; r++) {
        uint32_t start = s->regs[0][R_START(r)];
        uint32_t end = s->regs[0][R_END(r)];

        if (!((s->armed >> (r - 1)) & 1) && !mp_protected(s, 0, r)) {
            continue;
        }
        if (end < start || start >= s->ram_size) {
            continue;
        }
        lo[n] = start & ~(HPN_CACHE_LINE - 1);
        hi[n] = MIN(end | (HPN_CACHE_LINE - 1), s->ram_size - 1);
        n++;
    }
    if (n == s->nwatch && !memcmp(lo, s->watch_lo, n * sizeof(lo[0])) &&
        !memcmp(hi, s->watch_hi, n * sizeof(hi[0]))) {
        return;
    }
    memcpy(s->watch_lo, lo, sizeof(lo));
    memcpy(s->watch_hi, hi, sizeof(hi));
    s->nwatch = n;
    if (flush) {
        tcg_ram_write_hooks_changed();
    }
}

/* ---- violations ---- */

static void mp_violation(HPNeptuneMemprotState *s, int r, uint32_t addr,
                         uint32_t info, const char *how)
{
    uint32_t bit = 1u << (r - 1);
    uint32_t *reg = s->regs[0];
    bool captured = false;

    if ((reg[R_INTEN] & bit) && !(reg[R_STATUS] & reg[R_INTEN] & 0xf)) {
        reg[R_ADDR] = addr;
        reg[R_INFO] = info;
        captured = true;
    }
    reg[R_STATUS] |= bit;
    s->violations++;
    hp_neptune_io_info(s->io, "MEMPROT violation port=0 region=%d "
                       "[0x%08x,0x%08x] addr=0x%08x info=0x%02x %s%s "
                       "vtime_ns=%" PRId64, r, reg[R_START(r)], reg[R_END(r)],
                       addr, info, how,
                       captured ? "" : (reg[R_INTEN] & bit) ?
                       " (address not captured: one is waiting)" :
                       " (interrupt off: status only)",
                       qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

/*
 * A write of [off, off + len) reaches the DRAM on port 0. direct: a single
 * store (8-byte beats); otherwise the write-back of a 32-byte line.
 */
static void mp_bus_write(HPNeptuneMemprotState *s, uint32_t off, uint32_t len,
                         bool direct, const char *how)
{
    uint32_t first = off & ~7u;
    uint32_t last = (off + len - 1) | 7u;

    for (int r = 1; r <= MP_REGIONS; r++) {
        if (mp_protected(s, 0, r) && first <= s->regs[0][R_END(r)] &&
            last >= s->regs[0][R_START(r)]) {
            mp_violation(s, r, off, direct ? s->info_direct : s->info_cached,
                         how);
        }
    }
    mp_update_irq(s);
}

static void mp_arm_timer(HPNeptuneMemprotState *s)
{
    int64_t due = INT64_MAX;

    for (unsigned i = 0; i < s->npending; i++) {
        due = MIN(due, s->pending[i].due);
    }
    if (s->npending) {
        timer_mod(s->wb_timer, due);
    } else {
        timer_del(s->wb_timer);
    }
}

static void mp_pending_remove(HPNeptuneMemprotState *s, unsigned i)
{
    s->pending[i] = s->pending[--s->npending];
}

static void mp_writeback_timer(void *opaque)
{
    HPNeptuneMemprotState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    for (unsigned i = 0; i < s->npending; ) {
        if (s->pending[i].due <= now) {
            uint32_t line = s->pending[i].line;

            mp_pending_remove(s, i);
            mp_bus_write(s, line, HPN_CACHE_LINE, false,
                         "cache line written back (writeback-ms passed)");
        } else {
            i++;
        }
    }
    mp_arm_timer(s);
}

/* a CPU store (checked to lie in a watched page) */
static void mp_cpu_store(HPNeptuneMemprotState *s, uint32_t off,
                         uint32_t size, bool wb)
{
    uint32_t line = off & ~(HPN_CACHE_LINE - 1);

    if (!wb) {
        mp_bus_write(s, off, size, true, "store on the bus at once");
        return;
    }
    for (uint32_t l = line; l <= ((off + size - 1) & ~(HPN_CACHE_LINE - 1));
         l += HPN_CACHE_LINE) {
        unsigned i;

        for (i = 0; i < s->npending && s->pending[i].line != l; i++) {
        }
        if (i < s->npending) {
            s->pending[i].level = LVL_L1;       /* dirty in L1 again */
            continue;
        }
        if (s->npending == MP_PENDING) {
            /* table full: the oldest line counts as replaced now */
            unsigned old = 0;

            for (i = 1; i < s->npending; i++) {
                if (s->pending[i].due < s->pending[old].due) {
                    old = i;
                }
            }
            i = s->pending[old].line;
            mp_pending_remove(s, old);
            mp_bus_write(s, i, HPN_CACHE_LINE, false,
                         "cache line written back (pending table full)");
        }
        s->pending[s->npending].line = l;
        s->pending[s->npending].level = LVL_L1;
        s->pending[s->npending].due = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                                      (int64_t)s->writeback_ms * SCALE_MS;
        s->npending++;
    }
    mp_arm_timer(s);
}

static void mp_defer_bh(void *opaque)
{
    HPNeptuneMemprotState *s = opaque;

    for (unsigned i = 0; i < s->ndefer; i++) {
        mp_cpu_store(s, s->defer[i].off, s->defer[i].size, s->defer[i].wb);
    }
    s->ndefer = 0;
}

static bool mp_off_watched(HPNeptuneMemprotState *s, uint64_t lo, uint64_t hi)
{
    for (unsigned i = 0; i < s->nwatch; i++) {
        if (lo <= s->watch_hi[i] && hi >= s->watch_lo[i]) {
            return true;
        }
    }
    return false;
}

static bool mp_page_watched(void *opaque, CPUState *cpu, vaddr page_va,
                            ram_addr_t page)
{
    HPNeptuneMemprotState *s = opaque;
    uint64_t off = page - s->ram_base;

    if (!s->monitor || off >= s->ram_size) {
        return false;
    }
    if (unlikely(!s->synced)) {
        BQL_LOCK_GUARD();
        mp_sync(s, false);
    }
    return mp_off_watched(s, off, off + qemu_target_page_size() - 1);
}

static void mp_store(void *opaque, CPUState *cpu, vaddr addr,
                     ram_addr_t ram_addr, unsigned size, bool io_ok)
{
    HPNeptuneMemprotState *s = opaque;
    uint64_t off = ram_addr - s->ram_base;
    bool wb;

    if (!mp_off_watched(s, off, off + size - 1)) {
        return;                 /* same page, outside every region's lines */
    }
    wb = hpn_cache_map(s->cache, addr).wb;
    BQL_LOCK_GUARD();
    if (io_ok) {
        mp_cpu_store(s, off, size, wb);
    } else if (s->ndefer < MP_DEFER) {
        /*
         * From a helper without unwind information: no clock, no interrupt
         * here. Rare (no such store is known in this firmware) and not
         * repeatable to the instruction.
         */
        s->defer[s->ndefer].off = off;
        s->defer[s->ndefer].size = size;
        s->defer[s->ndefer].wb = wb;
        s->ndefer++;
        qemu_bh_schedule(s->defer_bh);
    }
}

static bool mp_cache_idle(void *opaque)
{
    HPNeptuneMemprotState *s = opaque;

    return !s->npending && !s->ndefer;
}

static void mp_cache_event(void *opaque, HPNCacheEvent ev, uint64_t pa,
                           uint64_t len)
{
    HPNeptuneMemprotState *s = opaque;
    bool all = ev == HPN_CE_L1D_CLEAN_ALL || ev == HPN_CE_L1D_INVAL_ALL ||
               ev == HPN_CE_L2_CLEAN_ALL || ev == HPN_CE_L2_INVAL_ALL;
    bool l1 = ev <= HPN_CE_L1D_INVAL_ALL;
    bool clean = ev == HPN_CE_L1D_CLEAN || ev == HPN_CE_L1D_CLEAN_ALL ||
                 ev == HPN_CE_L2_CLEAN || ev == HPN_CE_L2_CLEAN_ALL;

    if (!s->npending) {
        return;
    }
    if (pa >= 0x40000000u) {
        pa -= 0x40000000u;      /* the uncached alias of the DRAM */
    }
    for (unsigned i = 0; i < s->npending; ) {
        MPPending *p = &s->pending[i];
        uint32_t line = p->line;

        if (p->level != (l1 ? LVL_L1 : LVL_L2) ||
            (!all && (line + HPN_CACHE_LINE <= pa || line >= pa + len))) {
            i++;
            continue;
        }
        if (!clean) {
            hp_neptune_io_info(s->io, "MEMPROT line 0x%08x dropped by a "
                               "cache invalidate without clean: no bus write",
                               line);
            mp_pending_remove(s, i);
        } else if (l1 && hpn_cache_l2_on(s->cache)) {
            p->level = LVL_L2;  /* out of L1, now dirty in L2 */
            i++;
        } else {
            mp_pending_remove(s, i);
            mp_bus_write(s, line, HPN_CACHE_LINE, false, l1 ?
                         "cache line written back (firmware cleaned the "
                         "data cache, L2 off)" :
                         "cache line written back (firmware cleaned the "
                         "data cache and L2)");
        }
    }
    mp_arm_timer(s);
}

/* ---- MMIO ---- */

static uint64_t mp_ports_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneMemprotState *s = opaque;
    uint32_t v;

    mp_sync(s, true);
    v = s->regs[off >> 8][(off & 0xff) >> 2];
    if (size < 4) {
        v = (v >> ((4 - size - (off & 3)) * 8)) & ((1u << (size * 8)) - 1);
    }
    return v;
}

static void mp_ports_write(void *opaque, hwaddr off, uint64_t val,
                           unsigned size)
{
    HPNeptuneMemprotState *s = opaque;
    int p = off >> 8;
    int w = (off & 0xff) >> 2;
    uint32_t *reg = s->regs[p];
    uint32_t v = val;

    mp_sync(s, true);
    if (size < 4) {
        unsigned sh = (4 - size - (off & 3)) * 8;
        uint32_t m = ((1u << (size * 8)) - 1) << sh;

        v = (w == R_STATUS ? 0 : reg[w] & ~m) | (((uint32_t)val << sh) & m);
    }
    switch (w) {
    case R_STATUS:
        reg[w] &= ~(v & STATUS_W1C);
        break;
    case R_ADDR:
    case R_INFO:
        break;                  /* capture registers */
    default:
        reg[w] = v;
        break;
    }
    if (p == 0) {
        for (int r = 1; r <= MP_REGIONS; r++) {
            if (reg[R_CTRL] & CTRL_WP(r)) {
                s->armed |= 1u << (r - 1);
            }
        }
        mp_rewatch(s, true);
    }
    mp_update_irq(s);
}

static uint64_t mp_summary_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneMemprotState *s = opaque;
    uint32_t v;

    mp_sync(s, true);
    v = mp_summary(s);
    if (size < 4) {
        v = (v >> ((4 - size - (off & 3)) * 8)) & ((1u << (size * 8)) - 1);
    }
    return v;
}

static void mp_summary_write(void *opaque, hwaddr off, uint64_t val,
                             unsigned size)
{
    /* read only as far as the firmware shows (it never writes it) */
}

static const MemoryRegionOps mp_ports_ops = {
    .read = mp_ports_read,
    .write = mp_ports_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
};

static const MemoryRegionOps mp_summary_ops = {
    .read = mp_summary_read,
    .write = mp_summary_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
};

/* ---- device ---- */

void hpn_memprot_setup(DeviceState *dev, HPNeptuneIOState *io,
                       HPNeptuneCache *cache, MemoryRegion *ram)
{
    HPNeptuneMemprotState *s = HP_NEPTUNE_MEMPROT(dev);

    s->io = io;
    s->cache = cache;
    s->ram = ram;
}

static void mp_reset(DeviceState *dev)
{
    HPNeptuneMemprotState *s = HP_NEPTUNE_MEMPROT(dev);

    memset(s->regs, 0, sizeof(s->regs));
    for (int p = 0; p < MP_PORTS; p++) {
        s->regs[p][R_END(1)] = 0xffffffffu;
    }
    s->regs[0][R_END(2)] = 0xffffffffu;
    s->regs[1][R_END(2)] = 0xffffffffu;
    s->regs[1][R_STATUS] = 1;
    s->regs[2][R_STATUS] = 1;
    s->armed = 0;
    s->npending = 0;
    s->ndefer = 0;
    timer_del(s->wb_timer);
    timer_del(s->irq_timer);
    s->irq_out = false;
    qemu_set_irq(s->irq, 0);
    mp_rewatch(s, true);
}

static int mp_pre_load(void *opaque)
{
    HP_NEPTUNE_MEMPROT(opaque)->synced = true;
    return 0;
}

static int mp_pre_save(void *opaque)
{
    mp_sync(opaque, true);
    return 0;
}

static int mp_post_load(void *opaque, int version_id)
{
    HPNeptuneMemprotState *s = opaque;

    if (s->npending > MP_PENDING) {
        return -EINVAL;
    }
    s->nwatch = 0;
    mp_rewatch(s, false);
    tcg_ram_write_hooks_changed();
    return 0;
}

static const VMStateDescription vmstate_mp_pending = {
    .name = "hp-neptune-memprot-pending",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(line, MPPending),
        VMSTATE_UINT32(level, MPPending),
        VMSTATE_INT64(due, MPPending),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_mp = {
    .name = TYPE_HP_NEPTUNE_MEMPROT,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_load = mp_pre_load,
    .pre_save = mp_pre_save,
    .post_load = mp_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_2DARRAY(regs, HPNeptuneMemprotState, MP_PORTS,
                               MP_PORT_WORDS),
        VMSTATE_UINT32(armed, HPNeptuneMemprotState),
        VMSTATE_UINT32(npending, HPNeptuneMemprotState),
        VMSTATE_STRUCT_ARRAY(pending, HPNeptuneMemprotState, MP_PENDING, 1,
                             vmstate_mp_pending, MPPending),
        VMSTATE_TIMER_PTR(wb_timer, HPNeptuneMemprotState),
        VMSTATE_BOOL(irq_out, HPNeptuneMemprotState),
        VMSTATE_TIMER_PTR(irq_timer, HPNeptuneMemprotState),
        VMSTATE_END_OF_LIST()
    }
};

static void mp_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneMemprotState *s = HP_NEPTUNE_MEMPROT(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    if (!s->ram || !s->cache) {
        error_setg(errp, "hp-neptune-memprot: hpn_memprot_setup() not called");
        return;
    }
    s->ram_base = memory_region_get_ram_addr(s->ram);
    s->ram_size = memory_region_size(s->ram);
    memory_region_init_io(&s->summary_mr, OBJECT(dev), &mp_summary_ops, s,
                          "hp-neptune-memprot-summary", 4);
    memory_region_init_io(&s->ports_mr, OBJECT(dev), &mp_ports_ops, s,
                          "hp-neptune-memprot", MP_PORTS * 0x100);
    sysbus_init_mmio(sbd, &s->summary_mr);
    sysbus_init_mmio(sbd, &s->ports_mr);
    sysbus_init_irq(sbd, &s->irq);
    s->wb_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, mp_writeback_timer, s);
    s->irq_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, mp_irq_timer, s);
    s->defer_bh = qemu_bh_new(mp_defer_bh, s);
    /* a pre-device snapshot: take the words over on first use */
    s->synced = false;

    s->hook.page_watched = mp_page_watched;
    s->hook.store = mp_store;
    s->hook.store_io = true;
    s->hook.opaque = s;
    tcg_ram_write_hook_add(&s->hook);
    hpn_cache_add_listener(s->cache, mp_cache_event, mp_cache_idle, s);
}

static const Property mp_props[] = {
    DEFINE_PROP_BOOL("monitor", HPNeptuneMemprotState, monitor, true),
    DEFINE_PROP_UINT32("writeback-ms", HPNeptuneMemprotState, writeback_ms,
                       2000),
    DEFINE_PROP_UINT32("info-cached", HPNeptuneMemprotState, info_cached,
                       0x83),
    DEFINE_PROP_UINT32("info-direct", HPNeptuneMemprotState, info_direct,
                       0xa5),
    DEFINE_PROP_UINT32("irq-latency-ns", HPNeptuneMemprotState,
                       irq_latency_ns, 111),
};

static void mp_instance_init(Object *obj)
{
    HPNeptuneMemprotState *s = HP_NEPTUNE_MEMPROT(obj);

    /*
     * Run-time knobs and counters (qom-set / qom-get on /machine/memprot):
     * the write-back delay may be changed on a restored snapshot.
     */
    object_property_add_uint32_ptr(obj, "writeback-ms-now", &s->writeback_ms,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "irq-latency-ns-now",
                                   &s->irq_latency_ns,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint64_ptr(obj, "violations", &s->violations,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "pending-lines", &s->npending,
                                   OBJ_PROP_FLAG_READ);
}

static void mp_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_legacy_reset(dc, mp_reset);
    dc->realize = mp_realize;
    device_class_set_props(dc, mp_props);
    dc->vmsd = &vmstate_mp;
    dc->desc = "HP neptune memory controller region write monitor";
}

static const TypeInfo mp_info = {
    .name = TYPE_HP_NEPTUNE_MEMPROT,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneMemprotState),
    .instance_init = mp_instance_init,
    .class_init = mp_class_init,
};

static void mp_register_types(void)
{
    type_register_static(&mp_info);
}

type_init(mp_register_types)
