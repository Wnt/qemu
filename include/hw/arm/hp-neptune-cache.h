/*
 * HP "neptune" SoC: the guest-visible side of the CPU's caches (cache
 * maintenance events, write-back classification of a store, the opt-in
 * strict instruction-fetch model). See hw/arm/hp-neptune-cache.c.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */
#ifndef HW_ARM_HP_NEPTUNE_CACHE_H
#define HW_ARM_HP_NEPTUNE_CACHE_H

#include "exec/vaddr.h"
#include "target/arm/cpu-qom.h"
#include "hw/arm/hp-neptune-io.h"

#define HPN_CACHE_LINE 32u      /* L1 and L2 line; a write-back is one burst */

typedef enum HPNCacheEvent {
    HPN_CE_L1D_CLEAN,       /* dirty L1 data lines of [pa, pa + len) leave L1 */
    HPN_CE_L1D_CLEAN_ALL,
    HPN_CE_L1D_INVAL,       /* L1 data lines dropped without a write-back */
    HPN_CE_L1D_INVAL_ALL,
    HPN_CE_L2_CLEAN,        /* dirty L2 lines are written to the bus */
    HPN_CE_L2_CLEAN_ALL,
    HPN_CE_L2_INVAL,        /* L2 lines dropped without a write-back */
    HPN_CE_L2_INVAL_ALL,
} HPNCacheEvent;

typedef void HPNCacheListener(void *opaque, HPNCacheEvent ev, uint64_t pa,
                              uint64_t len);

typedef struct HPNeptuneCache HPNeptuneCache;

/* machine init, after the CPU is realized: installs the cache-op hooks */
HPNeptuneCache *hpn_cache_new(Object *machine, ARMCPU *cpu, MemoryRegion *ram,
                              HPNeptuneIOState *io);
void hpn_cache_set_l2c(HPNeptuneCache *c, DeviceState *l2c);
/* idle: the listener has nothing to do with any event now (may be NULL) */
void hpn_cache_add_listener(HPNeptuneCache *c, HPNCacheListener *fn,
                            bool (*idle)(void *opaque), void *opaque);
/* nobody has anything to do with an operation on one line now */
bool hpn_cache_idle(HPNeptuneCache *c);

/*
 * Where a CPU store through va goes. valid: va is mapped (the walk follows
 * the guest's tables as they are, like a TLB miss would). pa: the physical
 * address. wb: the store stays in a write-back cache and reaches the bus
 * later (SCTLR.C set and an inner write-back mapping); otherwise it is on
 * the bus at once.
 */
typedef struct HPNCacheMap {
    bool valid;
    bool wb;
    uint32_t pa;
} HPNCacheMap;
HPNCacheMap hpn_cache_map(HPNeptuneCache *c, vaddr va);

/* the L2 controller reports a write to one of its operation registers */
void hpn_cache_l2_op(HPNeptuneCache *c, uint32_t off, uint32_t val);
/* is the L2 cache on (L1 clean then goes to L2, not to the bus)? */
bool hpn_cache_l2_on(HPNeptuneCache *c);

#endif
