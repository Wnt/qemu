/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the part of the CPU's caches
 * that software can observe.
 *
 * QEMU has no caches: a store is at once in RAM, visible to every later
 * load and instruction fetch, and "on the bus". On the printer a store
 * through a write-back mapping stays in the L1 data cache
 * and, behind it, the L2
 * cache (PL310 layout at 0xE8002000) until the line is evicted or cleaned.
 * Two things on the printer depend on when a store reaches the bus:
 *
 *  - the memory controller's write monitor (hw/misc/hp-neptune-memprot.c)
 *    sees bus writes, not CPU stores: a store to a protected line through a
 *    cached mapping is reported when the line is written back, a store
 *    through the uncached alias at 0x40000000 at once;
 *  - instruction fetch reads the L1 instruction cache, then L2 and the
 *    bus: it does not see a store that still sits in the L1 data cache,
 *    and it keeps what it fetched until the I-cache is invalidated.
 *
 * This file provides
 *
 *  1. hpn_cache_map: where a store through a virtual address goes
 *     (physical address; write-back cached or straight to the bus), from
 *     SCTLR and the guest's own short-descriptor tables;
 *  2. cache maintenance events: the CP15 c7 data and instruction cache
 *     operations (QEMU: no-ops) and the L2 controller's operation
 *     registers are decoded and passed to listeners. Overriding the CP15
 *     no-ops changes no guest-visible state and no instruction count;
 *  3. the strict fetch model, OFF by default (machine property
 *     cache-strict, also settable at run time with qom-set). It enforces
 *     the architecture's contract for modified code instead of QEMU's
 *     "every store is visible at once", i.e. the least favourable outcome
 *     the hardware can produce:
 *       - a store through a write-back mapping is invisible to instruction
 *         fetch until the line is cleaned from the L1 data cache (DCCMVAC,
 *         DCCIMVAC, DCCSW, DCCISW) or, with cache-strict-age-ms set, until
 *         it is that old (a stand-in for eviction);
 *       - code that has been fetched (translated) stays as fetched until
 *         the instruction cache is invalidated (ICIALLU, ICIMVAU).
 *     A store that goes to the bus at once (uncached alias, data cache off)
 *     and writes by devices and the debugger are visible to the next fetch
 *     that misses the "instruction cache", as on hardware.
 *     The real caches are small (32 KiB L1), so on a printer a stale line
 *     usually survives milliseconds to minutes, not for ever (T23: the
 *     write-back of one dirty line took 0.2 s, 2.7 s, 73 s and > 120 s).
 *     The strict model is therefore a checker for missing cache
 *     maintenance, not a prediction of what one particular run of the
 *     hardware does. Loads never see stale data in this model: a load on
 *     the printer reads the data cache, which has the stored bytes.
 *     Implementation: the first write-back store to a page copies the page
 *     ("what the bus holds") and the translator reads code from that copy;
 *     translations of a page survive stores to it until an I-cache
 *     invalidate. The copies are not migrated: switch the model on after a
 *     snapshot is restored and off before one is saved;
 *  4. the strict TLB model, OFF by default (machine property tlb-strict):
 *     a section's translation stays what a table walk first found until
 *     the guest invalidates it. See "strict TLB model" below.
 *
 * Over-approximations (all towards "cleaned"): an operation by set/way
 * counts for the whole cache (the firmware always loops over all sets and
 * ways); an L2 operation by way or index counts for the whole L2.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/bitmap.h"
#include "qemu/timer.h"
#include "qemu/thread.h"
#include "qapi/error.h"
#include "qom/object.h"
#include "hw/core/cpu.h"
#include "exec/target_page.h"
#include "exec/cputlb.h"
#include "qemu/main-loop.h"
#include "accel/tcg/internal-common.h"
#include "exec/cpu-store-hook.h"
#include "exec/translation-block.h"
#include "system/memory.h"
#include "system/address-spaces.h"
#include "target/arm/cpu.h"
#include "target/arm/cpregs.h"
#include "hw/arm/hp-neptune-cache.h"
#include "hw/misc/hp-neptune-l2c.h"

#define HPN_RAM_ALIAS       0x40000000u
#define HPN_CACHE_LISTENERS 4
#define HPN_RESYNC_MAX      16
#define HPN_LOG_MAX         64      /* lines per kind of strict-model report */

struct HPNeptuneCache {
    ARMCPU *cpu;
    MemoryRegion *ram;
    HPNeptuneIOState *io;
    DeviceState *l2c;
    ram_addr_t ram_base;            /* ram_addr of DRAM offset 0 */
    uint64_t ram_size;
    uint8_t *ram_host;

    struct {
        HPNCacheListener *fn;
        bool (*idle)(void *opaque);
        void *opaque;
    } listeners[HPN_CACHE_LISTENERS];
    unsigned nlisteners;

    /* strict fetch model */
    QemuMutex lock;
    bool strict;
    uint32_t age_ms;
    unsigned page_bits;
    size_t page_size;
    uint64_t npages;
    uint8_t **snap;                 /* per DRAM page: the bus's bytes */
    int64_t *snap_time;             /* virtual ns of the copy */
    unsigned long *stale_code;      /* pages with translations to drop */
    uint64_t nsnap;
    struct {
        uint64_t off;
        uint32_t len;
    } resync[HPN_RESYNC_MAX];       /* bus stores to copy over, see store */
    unsigned nresync;
    CPUStoreHook hook;
    uint64_t n_stale_fetch, n_kept_code, n_lost, n_cleaned;
    unsigned log_fetch, log_keep, log_lost;

    /* strict TLB model */
    bool tlb_strict;
    uint32_t *tlb_desc;             /* per MiB of VA: the descriptor held */
    unsigned long *tlb_valid;
    uint64_t n_tlb_stale, n_tlb_inval;
    unsigned log_tlb;
};

static HPNeptuneCache *hpn_cache;   /* CP15 hooks carry no opaque */

/* ---- where a store goes ---- */

static uint32_t hpn_cache_ld(uint32_t pa, bool be, bool *ok)
{
    MemTxResult r;
    uint32_t v;

    v = be ? address_space_ldl_be(&address_space_memory, pa,
                                  MEMTXATTRS_UNSPECIFIED, &r)
           : address_space_ldl_le(&address_space_memory, pa,
                                  MEMTXATTRS_UNSPECIFIED, &r);
    if (r != MEMTX_OK) {
        *ok = false;
    }
    return v;
}

/* inner cache policy of a short-descriptor mapping: write-back? */
static bool hpn_inner_wb(CPUARMState *env, unsigned tex, unsigned cb)
{
    if (env->cp15.sctlr_el[1] & SCTLR_TRE) {
        unsigned n = ((tex & 1) << 2) | cb;
        unsigned type = extract32(env->cp15.mair0_ns, n * 2, 2);    /* PRRR */
        unsigned ir = extract32(env->cp15.mair1_ns, n * 2, 2);      /* NMRR */

        return type == 2 && (ir == 1 || ir == 3);
    }
    if (tex & 4) {
        return cb == 1 || cb == 3;          /* 1BB: inner policy = C,B */
    }
    return (tex == 0 || tex == 1) && cb == 3;
}

HPNCacheMap hpn_cache_map(HPNeptuneCache *c, vaddr va)
{
    CPUARMState *env = &c->cpu->env;
    uint32_t sctlr = env->cp15.sctlr_el[1];
    bool be = sctlr & SCTLR_EE;
    HPNCacheMap m = { .valid = true, .wb = false, .pa = va };
    uint32_t n, ttbr, table, desc, d2;
    unsigned tex, cb;
    bool ok = true;

    if (!(sctlr & SCTLR_M)) {
        return m;                   /* flat; data accesses are not cached */
    }
    n = env->cp15.tcr_el[1] & 7;
    if (n && (va >> (32 - n))) {
        ttbr = env->cp15.ttbr1_el[1];
        table = (ttbr & ~0x3fffu) + ((va >> 20) << 2);
    } else {
        ttbr = env->cp15.ttbr0_el[1];
        table = (ttbr & ~((1u << (14 - n)) - 1)) +
                (((va << n) >> (n + 20)) << 2);
    }
    desc = hpn_cache_ld(table, be, &ok);
    switch (desc & 3) {
    case 2:
        if (desc & (1u << 18)) {    /* supersection */
            m.pa = (desc & 0xff000000u) | (va & 0x00ffffffu);
        } else {
            m.pa = (desc & 0xfff00000u) | (va & 0x000fffffu);
        }
        tex = (desc >> 12) & 7;
        cb = (desc >> 2) & 3;
        break;
    case 1:
        d2 = hpn_cache_ld((desc & 0xfffffc00u) + (((va >> 12) & 0xff) << 2),
                          be, &ok);
        if (d2 & 2) {               /* small page */
            m.pa = (d2 & 0xfffff000u) | (va & 0xfffu);
            tex = (d2 >> 6) & 7;
        } else if ((d2 & 3) == 1) { /* large page */
            m.pa = (d2 & 0xffff0000u) | (va & 0xffffu);
            tex = (d2 >> 12) & 7;
        } else {
            m.valid = false;
            return m;
        }
        cb = (d2 >> 2) & 3;
        break;
    default:
        m.valid = false;
        return m;
    }
    if (!ok) {
        m.valid = false;
        return m;
    }
    m.wb = (sctlr & SCTLR_C) && hpn_inner_wb(env, tex, cb);
    return m;
}

/* physical address -> DRAM offset (DRAM at 0 and its alias at 0x40000000) */
static bool hpn_dram_off(HPNeptuneCache *c, uint64_t pa, uint64_t *off)
{
    if (pa >= HPN_RAM_ALIAS) {
        pa -= HPN_RAM_ALIAS;
    }
    *off = pa;
    return pa < c->ram_size;
}

/* ---- strict fetch model ---- */

static void hpn_strict_report(HPNeptuneCache *c, unsigned *count,
                              const char *fmt, ...) G_GNUC_PRINTF(3, 4);
static void hpn_strict_report(HPNeptuneCache *c, unsigned *count,
                              const char *fmt, ...)
{
    g_autofree char *msg = NULL;
    va_list ap;

    if (*count >= HPN_LOG_MAX) {
        return;
    }
    va_start(ap, fmt);
    msg = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    hp_neptune_io_info(c->io, "STRICT-CACHE %s%s", msg,
                       ++*count == HPN_LOG_MAX ? " (more not logged)" : "");
}

/* copy [off, off + len) from RAM into the page copies that exist */
static void hpn_strict_sync_range(HPNeptuneCache *c, uint64_t off,
                                  uint64_t len)
{
    while (len) {
        uint64_t idx = off >> c->page_bits;
        uint64_t o = off & (c->page_size - 1);
        uint64_t n = MIN(len, c->page_size - o);

        if (idx >= c->npages) {
            return;
        }
        if (c->snap[idx]) {
            memcpy(c->snap[idx] + o, c->ram_host + off, n);
        }
        off += n;
        len -= n;
    }
}

/*
 * Bus stores wait here until their bytes are in RAM: the store hook runs
 * before the store, and one instruction makes at most two calls (a store
 * across a page). keep: entries that may not have landed yet.
 */
static void hpn_strict_resync(HPNeptuneCache *c, unsigned keep)
{
    unsigned n = c->nresync > keep ? c->nresync - keep : 0;

    for (unsigned i = 0; i < n; i++) {
        hpn_strict_sync_range(c, c->resync[i].off, c->resync[i].len);
    }
    memmove(&c->resync[0], &c->resync[n], (c->nresync - n) *
            sizeof(c->resync[0]));
    c->nresync -= n;
}

static bool hpn_strict_watched(void *opaque, CPUState *cs, vaddr page_va,
                               ram_addr_t page)
{
    HPNeptuneCache *c = opaque;
    uint64_t off = page - c->ram_base;

    if (!c->strict || off >= c->ram_size) {
        return false;
    }
    if (!c->snap[off >> c->page_bits]) {
        return true;                /* first store: copy the page */
    }
    /* copied: only stores that go to the bus at once still matter */
    return !hpn_cache_map(c, page_va).wb;
}

static void hpn_strict_store(void *opaque, CPUState *cs, vaddr addr,
                             ram_addr_t ram_addr, unsigned size, bool io_ok)
{
    HPNeptuneCache *c = opaque;
    uint64_t off = ram_addr - c->ram_base;
    uint64_t idx = off >> c->page_bits;
    bool wb = hpn_cache_map(c, addr).wb;

    qemu_mutex_lock(&c->lock);
    if (wb) {
        if (!c->snap[idx]) {
            c->snap[idx] = g_memdup2(c->ram_host + (idx << c->page_bits),
                                     c->page_size);
            c->snap_time[idx] = io_ok ? qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL)
                                      : 0;
            c->nsnap++;
        }
    } else if (c->snap[idx]) {
        if (c->nresync == HPN_RESYNC_MAX) {
            hpn_strict_resync(c, 2);
        }
        c->resync[c->nresync].off = off;
        c->resync[c->nresync].len = size;
        c->nresync++;
    }
    qemu_mutex_unlock(&c->lock);
}

static bool hpn_strict_keep_code(void *opaque, CPUState *cs,
                                 ram_addr_t ram_addr, unsigned size)
{
    HPNeptuneCache *c = opaque;
    uint64_t off = ram_addr - c->ram_base;

    if (!c->strict || off >= c->ram_size) {
        return false;
    }
    qemu_mutex_lock(&c->lock);
    if (!test_and_set_bit(off >> c->page_bits, c->stale_code)) {
        hpn_strict_report(c, &c->log_keep, "store to translated code at "
                          "0x%08" PRIx64 ": the page's translations stay "
                          "until an I-cache invalidate", off);
    }
    c->n_kept_code++;
    qemu_mutex_unlock(&c->lock);
    return true;
}

static void *hpn_strict_fetch(void *host)
{
    HPNeptuneCache *c = hpn_cache;
    uint64_t off = (uint8_t *)host - c->ram_host;
    uint64_t idx, base;
    void *ret = host;

    if (!c->strict || off >= c->ram_size) {
        return host;
    }
    idx = off >> c->page_bits;
    base = idx << c->page_bits;
    qemu_mutex_lock(&c->lock);
    hpn_strict_resync(c, 0);
    if (c->snap[idx]) {
        if (c->age_ms && c->snap_time[idx] && CPU(c->cpu)->neg.can_do_io &&
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - c->snap_time[idx] >=
            (int64_t)c->age_ms * SCALE_MS) {
            /* old enough to count as evicted: the bus has the bytes */
            memcpy(c->snap[idx], c->ram_host + base, c->page_size);
            c->snap_time[idx] = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        }
        if (memcmp(c->snap[idx], c->ram_host + base, c->page_size)) {
            set_bit(idx, c->stale_code);
            c->n_stale_fetch++;
            hpn_strict_report(c, &c->log_fetch, "instruction fetch at "
                              "0x%08" PRIx64 " reads bytes from before "
                              "stores that were not cleaned from the data "
                              "cache", off);
            ret = c->snap[idx] + (off - base);
        }
    }
    qemu_mutex_unlock(&c->lock);
    return ret;
}

static void hpn_strict_bus_write(ram_addr_t addr, ram_addr_t len)
{
    HPNeptuneCache *c = hpn_cache;
    uint64_t off = addr - c->ram_base;

    if (!c->strict || off >= c->ram_size || !c->nsnap) {
        return;
    }
    qemu_mutex_lock(&c->lock);
    hpn_strict_resync(c, 0);
    hpn_strict_sync_range(c, off, MIN(len, c->ram_size - off));
    qemu_mutex_unlock(&c->lock);
}

static void hpn_strict_drop_snaps(HPNeptuneCache *c)
{
    for (uint64_t i = 0; i < c->npages; i++) {
        if (c->snap[i]) {
            g_free(c->snap[i]);
            c->snap[i] = NULL;
        }
    }
    c->nsnap = 0;
    c->nresync = 0;
}

/* the L1 data cache part of an event */
static void hpn_strict_dcache(HPNeptuneCache *c, HPNCacheEvent ev,
                              uint64_t pa, uint64_t len)
{
    uint64_t off;
    bool rearm = false;

    if (!c->strict) {
        return;
    }
    qemu_mutex_lock(&c->lock);
    hpn_strict_resync(c, 0);
    switch (ev) {
    case HPN_CE_L1D_CLEAN:
        if (hpn_dram_off(c, pa, &off)) {
            hpn_strict_sync_range(c, off, MIN(len, c->ram_size - off));
            c->n_cleaned++;
        }
        break;
    case HPN_CE_L1D_CLEAN_ALL:
        if (c->nsnap) {
            hpn_strict_drop_snaps(c);
            rearm = true;
        }
        break;
    case HPN_CE_L1D_INVAL:
        if (hpn_dram_off(c, pa, &off) && off + len <= c->ram_size &&
            c->snap[off >> c->page_bits] &&
            memcmp(c->snap[off >> c->page_bits] + (off & (c->page_size - 1)),
                   c->ram_host + off,
                   MIN(len, c->page_size - (off & (c->page_size - 1))))) {
            c->n_lost++;
            hpn_strict_report(c, &c->log_lost, "data cache line 0x%08" PRIx64
                              " invalidated with stores that were not "
                              "cleaned: the hardware loses them (not "
                              "modelled)", off);
        }
        break;
    default:
        break;
    }
    qemu_mutex_unlock(&c->lock);
    if (rearm) {
        tcg_ram_write_hooks_changed();
    }
}

/* drop the translations of the marked pages in [first, last] (page index) */
static void hpn_strict_icache(HPNeptuneCache *c, uint64_t first,
                              uint64_t last)
{
    uint64_t i;

    if (!c->strict) {
        return;
    }
    for (i = find_next_bit(c->stale_code, last + 1, first); i <= last;
         i = find_next_bit(c->stale_code, last + 1, i + 1)) {
        ram_addr_t start = c->ram_base + (i << c->page_bits);

        clear_bit(i, c->stale_code);
        tb_invalidate_phys_range(NULL, start, start + c->page_size - 1);
    }
}

static void hpn_strict_set(HPNeptuneCache *c, bool on)
{
    if (on == c->strict) {
        return;
    }
    if (!on) {
        /* back to "every store is visible": nothing stale may remain */
        hpn_strict_icache(c, 0, c->npages - 1);
        qemu_mutex_lock(&c->lock);
        hpn_strict_drop_snaps(c);
        qemu_mutex_unlock(&c->lock);
    }
    c->strict = on;
    hp_neptune_io_info(c->io, "STRICT-CACHE %s", on ? "on" : "off");
    tcg_ram_write_hooks_changed();
}

/* ---- strict TLB model ---- */

/*
 * QEMU's own TLB is not the hardware's: it is dropped on events that leave
 * the hardware's alone (a write to SCTLR, TTBR, DACR, the context ID), it
 * holds 4 KiB pages where the hardware holds the whole 1 MiB section, and
 * an entry may be replaced at any time. So after a descriptor is changed
 * with no invalidate, QEMU may or may not use the new one. With tlb-strict
 * the walk's first-level descriptor comes from this table once it has been
 * used: a section's translation stays what it was until the guest
 * invalidates it (TLBIALL, TLBIMVA, TLBIASID, TLBIMVAA and their IS, I and
 * D forms), whatever QEMU's TLB did in between.
 *
 * What may be held is the architecture's rule (ARMv7-A B3.9.1, B3.6.1): a
 * descriptor that gives a translation fault or an access flag fault is
 * never held, so making a section valid needs no invalidate. Held for good:
 * no model of the entry being replaced by another, so this is the longest a
 * stale entry can live. That is the side the model is for (code that
 * leaves out the invalidate fails here every time; on the printer it fails
 * when the entry happens to be still there). Not measured on the printer.
 * Second-level tables are not held.
 */
static uint32_t hpn_tlb_l1(CPUARMState *env, uint32_t va, uint32_t desc,
                           bool debug)
{
    HPNeptuneCache *c = hpn_cache;
    unsigned i = va >> 20;

    if (!c || !c->tlb_strict) {
        return desc;
    }
    if (test_bit(i, c->tlb_valid)) {
        if (c->tlb_desc[i] != desc && !debug) {
            c->n_tlb_stale++;
            hpn_strict_report(c, &c->log_tlb, "TLB va=0x%08x: the table "
                              "has 0x%08x, the TLB still 0x%08x (no "
                              "invalidate since the change) pc=0x%08x",
                              va, desc, c->tlb_desc[i], env->regs[15]);
        }
        return c->tlb_desc[i];
    }
    if (debug || (desc & 3) != 2) {
        return desc;
    }
    if ((env->cp15.sctlr_el[1] & SCTLR_AFE) && !(desc & (1u << 10))) {
        return desc;
    }
    set_bit(i, c->tlb_valid);
    c->tlb_desc[i] = desc;
    return desc;
}

static void hpn_tlb_strict_set(HPNeptuneCache *c, bool on)
{
    if (on == c->tlb_strict) {
        return;
    }
    /*
     * Called from the monitor (qom-set) with the machine stopped, as the
     * harness does; QEMU's own TLB is then dropped by work queued for the
     * CPU, so every later walk goes through the table above.
     */
    bitmap_zero(c->tlb_valid, 4096);
    c->tlb_strict = on;
    hp_neptune_io_info(c->io, "STRICT-TLB %s", on ? "on" : "off");
    tlb_flush_all_cpus_synced(CPU(c->cpu));
}

static void hpn_cp_tlbi_all(CPUARMState *env, const ARMCPRegInfo *ri,
                            uint64_t value)
{
    HPNeptuneCache *c = hpn_cache;

    bitmap_zero(c->tlb_valid, 4096);
    c->n_tlb_inval++;
    tlb_flush(env_cpu(env));
}

static void hpn_cp_tlbi_va(CPUARMState *env, const ARMCPRegInfo *ri,
                           uint64_t value)
{
    HPNeptuneCache *c = hpn_cache;

    clear_bit((uint32_t)value >> 20, c->tlb_valid);
    c->n_tlb_inval++;
    tlb_flush_page(env_cpu(env), value & qemu_target_page_mask());
}

/* by ASID: the global entries (nG = 0) stay */
static void hpn_cp_tlbi_asid(CPUARMState *env, const ARMCPRegInfo *ri,
                             uint64_t value)
{
    HPNeptuneCache *c = hpn_cache;

    for (unsigned i = find_first_bit(c->tlb_valid, 4096); i < 4096;
         i = find_next_bit(c->tlb_valid, 4096, i + 1)) {
        if (c->tlb_desc[i] & (1u << 17)) {
            clear_bit(i, c->tlb_valid);
        }
    }
    c->n_tlb_inval++;
    tlb_flush(env_cpu(env));
}

/*
 * Same encodings as target/arm's TLB invalidate operations for a v7 CPU
 * with the multiprocessing extensions (the machine's Cortex-A9), which they
 * replace: the same flush of QEMU's TLB, plus the table above.
 */
#define HPN_TLB_OP(n, m, o2, fn)                                        \
    { .name = n, .cp = 15, .opc1 = 0, .crn = 8, .crm = m, .opc2 = o2,   \
      .type = ARM_CP_NO_RAW | ARM_CP_OVERRIDE,                          \
      .access = PL1_W, .writefn = fn }

static const ARMCPRegInfo hpn_tlb_cpregs[] = {
    HPN_TLB_OP("TLBIALLIS", 3, 0, hpn_cp_tlbi_all),
    HPN_TLB_OP("TLBIMVAIS", 3, 1, hpn_cp_tlbi_va),
    HPN_TLB_OP("TLBIASIDIS", 3, 2, hpn_cp_tlbi_asid),
    HPN_TLB_OP("TLBIMVAAIS", 3, 3, hpn_cp_tlbi_va),
    HPN_TLB_OP("ITLBIALL", 5, 0, hpn_cp_tlbi_all),
    HPN_TLB_OP("ITLBIMVA", 5, 1, hpn_cp_tlbi_va),
    HPN_TLB_OP("ITLBIASID", 5, 2, hpn_cp_tlbi_asid),
    HPN_TLB_OP("DTLBIALL", 6, 0, hpn_cp_tlbi_all),
    HPN_TLB_OP("DTLBIMVA", 6, 1, hpn_cp_tlbi_va),
    HPN_TLB_OP("DTLBIASID", 6, 2, hpn_cp_tlbi_asid),
    HPN_TLB_OP("TLBIALL", 7, 0, hpn_cp_tlbi_all),
    HPN_TLB_OP("TLBIMVA", 7, 1, hpn_cp_tlbi_va),
    HPN_TLB_OP("TLBIASID", 7, 2, hpn_cp_tlbi_asid),
    HPN_TLB_OP("TLBIMVAA", 7, 3, hpn_cp_tlbi_va),
};

/* ---- events ---- */

void hpn_cache_add_listener(HPNeptuneCache *c, HPNCacheListener *fn,
                            bool (*idle)(void *opaque), void *opaque)
{
    assert(c->nlisteners < HPN_CACHE_LISTENERS);
    c->listeners[c->nlisteners].fn = fn;
    c->listeners[c->nlisteners].idle = idle;
    c->listeners[c->nlisteners].opaque = opaque;
    c->nlisteners++;
}

bool hpn_cache_idle(HPNeptuneCache *c)
{
    if (c->strict) {
        return false;
    }
    for (unsigned i = 0; i < c->nlisteners; i++) {
        if (!c->listeners[i].idle ||
            !c->listeners[i].idle(c->listeners[i].opaque)) {
            return false;
        }
    }
    return true;
}

static void hpn_cache_emit(HPNeptuneCache *c, HPNCacheEvent ev, uint64_t pa,
                           uint64_t len)
{
    hpn_strict_dcache(c, ev, pa, len);
    for (unsigned i = 0; i < c->nlisteners; i++) {
        c->listeners[i].fn(c->listeners[i].opaque, ev, pa, len);
    }
}

void hpn_cache_set_l2c(HPNeptuneCache *c, DeviceState *l2c)
{
    c->l2c = l2c;
}

bool hpn_cache_l2_on(HPNeptuneCache *c)
{
    return c->l2c && (hpn_l2c_peek(c->l2c, 0x100) & 1);
}

void hpn_cache_l2_op(HPNeptuneCache *c, uint32_t off, uint32_t val)
{
    switch (off) {
    case 0x7b0:                     /* clean line by PA */
    case 0x7f0:                     /* clean and invalidate line by PA */
        hpn_cache_emit(c, HPN_CE_L2_CLEAN, val & ~(HPN_CACHE_LINE - 1),
                       HPN_CACHE_LINE);
        break;
    case 0x770:                     /* invalidate line by PA */
        hpn_cache_emit(c, HPN_CE_L2_INVAL, val & ~(HPN_CACHE_LINE - 1),
                       HPN_CACHE_LINE);
        break;
    case 0x7b8:                     /* clean by index/way, by way */
    case 0x7bc:
    case 0x7f8:
    case 0x7fc:
        hpn_cache_emit(c, HPN_CE_L2_CLEAN_ALL, 0, 0);
        break;
    case 0x778:                     /* invalidate by index/way, by way */
    case 0x77c:
        hpn_cache_emit(c, HPN_CE_L2_INVAL_ALL, 0, 0);
        break;
    case 0x100:                     /* control: off drops what L2 holds */
        if (!(val & 1)) {
            hpn_cache_emit(c, HPN_CE_L2_INVAL_ALL, 0, 0);
        }
        break;
    }
}

/*
 * CP15 c7: data cache line by virtual address. The firmware cleans every
 * buffer it gives to a device line by line, millions of lines for a page of
 * PostScript, and nearly always nobody waits for the event. Then the write
 * does nothing at all, in the middle of its block. Otherwise a listener may
 * raise an interrupt or read the clock: the write has to be the last
 * instruction of its block and runs with the BQL, as an MMIO write does.
 */
static void hpn_cp_dc_line(CPUARMState *env, HPNCacheEvent ev, uint64_t value)
{
    CPUState *cs = env_cpu(env);
    HPNCacheMap m;

    if (hpn_cache_idle(hpn_cache)) {
        return;
    }
    if (!cs->neg.can_do_io) {
        cpu_io_recompile(cs, cs->mem_io_pc);    /* and here again */
    }
    m = hpn_cache_map(hpn_cache, value);
    if (m.valid) {
        BQL_LOCK_GUARD();
        hpn_cache_emit(hpn_cache, ev, m.pa & ~(HPN_CACHE_LINE - 1),
                       HPN_CACHE_LINE);
    }
}

static void hpn_cp_dc_clean_va(CPUARMState *env, const ARMCPRegInfo *ri,
                               uint64_t value)
{
    hpn_cp_dc_line(env, HPN_CE_L1D_CLEAN, value);
}

static void hpn_cp_dc_inval_va(CPUARMState *env, const ARMCPRegInfo *ri,
                               uint64_t value)
{
    hpn_cp_dc_line(env, HPN_CE_L1D_INVAL, value);
}

static void hpn_cp_dc_clean_sw(CPUARMState *env, const ARMCPRegInfo *ri,
                               uint64_t value)
{
    hpn_cache_emit(hpn_cache, HPN_CE_L1D_CLEAN_ALL, 0, 0);
}

static void hpn_cp_dc_inval_sw(CPUARMState *env, const ARMCPRegInfo *ri,
                               uint64_t value)
{
    hpn_cache_emit(hpn_cache, HPN_CE_L1D_INVAL_ALL, 0, 0);
}

static void hpn_cp_ic_all(CPUARMState *env, const ARMCPRegInfo *ri,
                          uint64_t value)
{
    hpn_strict_icache(hpn_cache, 0, hpn_cache->npages - 1);
}

static void hpn_cp_ic_va(CPUARMState *env, const ARMCPRegInfo *ri,
                         uint64_t value)
{
    HPNeptuneCache *c = hpn_cache;
    HPNCacheMap m = hpn_cache_map(c, value);
    uint64_t off;

    if (m.valid && hpn_dram_off(c, m.pa, &off)) {
        hpn_strict_icache(c, off >> c->page_bits, off >> c->page_bits);
    }
}

/*
 * Same encodings and access as target/arm's "32 bit cache operations"
 * (ARM_CP_NOP there). ARM_CP_IO: a listener may raise an interrupt or read
 * the clock, so the write is the last instruction of its block and runs
 * with the BQL (as an MMIO write does); no state, so NO_RAW.
 */
#define HPN_CACHE_OP(n, m, o2, fn)                                      \
    { .name = n, .cp = 15, .opc1 = 0, .crn = 7, .crm = m, .opc2 = o2,   \
      .type = ARM_CP_NO_RAW | ARM_CP_OVERRIDE | ARM_CP_IO,              \
      .access = PL1_W, .writefn = fn }
/* one data cache line: hpn_cp_dc_line sees to the rest itself */
#define HPN_LINE_OP(n, m, o2, fn)                                       \
    { .name = n, .cp = 15, .opc1 = 0, .crn = 7, .crm = m, .opc2 = o2,   \
      .type = ARM_CP_NO_RAW | ARM_CP_OVERRIDE | ARM_CP_SUPPRESS_TB_END, \
      .access = PL1_W, .writefn = fn }

static const ARMCPRegInfo hpn_cache_cpregs[] = {
    HPN_CACHE_OP("ICIALLUIS", 1, 0, hpn_cp_ic_all),
    HPN_CACHE_OP("ICIALLU", 5, 0, hpn_cp_ic_all),
    HPN_CACHE_OP("ICIMVAU", 5, 1, hpn_cp_ic_va),
    HPN_LINE_OP("DCIMVAC", 6, 1, hpn_cp_dc_inval_va),
    HPN_CACHE_OP("DCISW", 6, 2, hpn_cp_dc_inval_sw),
    HPN_LINE_OP("DCCMVAC", 10, 1, hpn_cp_dc_clean_va),
    HPN_CACHE_OP("DCCSW", 10, 2, hpn_cp_dc_clean_sw),
    HPN_LINE_OP("DCCMVAU", 11, 1, hpn_cp_dc_clean_va),
    HPN_LINE_OP("DCCIMVAC", 14, 1, hpn_cp_dc_clean_va),
    HPN_CACHE_OP("DCCISW", 14, 2, hpn_cp_dc_clean_sw),
};

/* ---- machine properties ---- */

static bool hpn_cache_get_strict(Object *obj, Error **errp)
{
    return hpn_cache->strict;
}

static void hpn_cache_set_strict(Object *obj, bool value, Error **errp)
{
    hpn_strict_set(hpn_cache, value);
}

static bool hpn_cache_get_tlb_strict(Object *obj, Error **errp)
{
    return hpn_cache->tlb_strict;
}

static void hpn_cache_set_tlb_strict(Object *obj, bool value, Error **errp)
{
    hpn_tlb_strict_set(hpn_cache, value);
}

static char *hpn_cache_get_tlb_stats(Object *obj, Error **errp)
{
    HPNeptuneCache *c = hpn_cache;

    return g_strdup_printf("strict=%d sections_held=%ld stale_walks=%" PRIu64
                           " invalidates=%" PRIu64,
                           c->tlb_strict, bitmap_count_one(c->tlb_valid, 4096),
                           c->n_tlb_stale, c->n_tlb_inval);
}

static char *hpn_cache_get_stats(Object *obj, Error **errp)
{
    HPNeptuneCache *c = hpn_cache;
    uint32_t sctlr = c->cpu->env.cp15.sctlr_el[1];

    return g_strdup_printf("strict=%d pages_copied=%" PRIu64
                           " stale_fetches=%" PRIu64 " code_stores_kept=%"
                           PRIu64 " lines_cleaned=%" PRIu64
                           " lost_by_invalidate=%" PRIu64
                           " sctlr=0x%08x mmu=%d dcache=%d icache=%d l2=%d",
                           c->strict, c->nsnap, c->n_stale_fetch,
                           c->n_kept_code, c->n_cleaned, c->n_lost,
                           sctlr, !!(sctlr & SCTLR_M), !!(sctlr & SCTLR_C),
                           !!(sctlr & SCTLR_I), hpn_cache_l2_on(c));
}

HPNeptuneCache *hpn_cache_new(Object *machine, ARMCPU *cpu, MemoryRegion *ram,
                              HPNeptuneIOState *io)
{
    HPNeptuneCache *c = g_new0(HPNeptuneCache, 1);

    assert(!hpn_cache);
    c->cpu = cpu;
    c->ram = ram;
    c->io = io;
    c->ram_base = memory_region_get_ram_addr(ram);
    c->ram_size = memory_region_size(ram);
    c->ram_host = memory_region_get_ram_ptr(ram);
    c->page_bits = qemu_target_page_bits();
    c->page_size = qemu_target_page_size();
    c->npages = c->ram_size >> c->page_bits;
    c->snap = g_new0(uint8_t *, c->npages);
    c->snap_time = g_new0(int64_t, c->npages);
    c->stale_code = bitmap_new(c->npages);
    qemu_mutex_init(&c->lock);
    hpn_cache = c;

    c->tlb_desc = g_new0(uint32_t, 4096);
    c->tlb_valid = bitmap_new(4096);

    define_arm_cp_regs(cpu, hpn_cache_cpregs);
    define_arm_cp_regs(cpu, hpn_tlb_cpregs);
    arm_v6_l1_desc_hook = hpn_tlb_l1;

    c->hook.page_watched = hpn_strict_watched;
    c->hook.store = hpn_strict_store;
    c->hook.keep_code = hpn_strict_keep_code;
    /*
     * The copy is stamped with the virtual time (cache-strict-age-ms), and
     * a store callback is rare: once per page, plus bus stores to copied
     * pages.
     */
    c->hook.store_io = true;
    c->hook.opaque = c;
    tcg_ram_write_hook_add(&c->hook);
    tcg_code_fetch_redirect = hpn_strict_fetch;
    ram_bus_write_notify = hpn_strict_bus_write;

    object_property_add_bool(machine, "cache-strict", hpn_cache_get_strict,
                             hpn_cache_set_strict);
    object_property_set_description(machine, "cache-strict",
        "instruction fetch sees a store only after the data cache line is "
        "cleaned, and fetched code stays until the I-cache is invalidated "
        "(default off; not migrated)");
    object_property_add_uint32_ptr(machine, "cache-strict-age-ms",
                                   &c->age_ms, OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(machine, "cache-strict-age-ms",
        "cache-strict: a store this old counts as written back (0 = never)");
    object_property_add_str(machine, "cache-strict-stats",
                            hpn_cache_get_stats, NULL);
    object_property_add_bool(machine, "tlb-strict", hpn_cache_get_tlb_strict,
                             hpn_cache_set_tlb_strict);
    object_property_set_description(machine, "tlb-strict",
        "a section's translation stays what the table walk first found "
        "until the guest invalidates it (TLBIALL, TLBIMVA, ...), as a "
        "hardware TLB entry that is never replaced (default off; not "
        "migrated: empty after a restore)");
    object_property_add_str(machine, "tlb-strict-stats",
                            hpn_cache_get_tlb_stats, NULL);
    return c;
}
