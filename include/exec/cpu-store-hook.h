/*
 * Board hooks into the soft-MMU and the RAM write paths, for machines that
 * model what the hardware does with a store to RAM beyond changing the
 * bytes: a bus write monitor, a data cache in front of the bus, an
 * instruction cache that keeps what it fetched.
 *
 * None of this changes what the guest computes: a watched page only takes
 * the store slow path (as a page with translated code does), so instruction
 * counts are the same with and without a hook.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */
#ifndef EXEC_CPU_STORE_HOOK_H
#define EXEC_CPU_STORE_HOOK_H

#include "exec/cpu-common.h"
#include "exec/vaddr.h"
#include "system/ram_addr.h"

typedef struct CPUStoreHook {
    /*
     * Shall CPU stores through this mapping take the slow path? Asked when
     * a TLB entry is made and again after each trapped store. page_va and
     * page are the virtual address and the ram_addr of the page's first
     * byte.
     */
    bool (*page_watched)(void *opaque, CPUState *cpu, vaddr page_va,
                         ram_addr_t page);
    /*
     * A CPU store to a watched page; called before the bytes are stored,
     * after the access is known not to fault. A store that crosses a page
     * comes as two calls.
     */
    void (*store)(void *opaque, CPUState *cpu, vaddr addr,
                  ram_addr_t ram_addr, unsigned size, bool io_ok);
    /*
     * The store callback reads the virtual clock or raises interrupts.
     * Under -icount the store is then made the last instruction of its
     * translation block first, as an MMIO access is, and io_ok is true.
     * io_ok is false only for a store from a helper that has no unwind
     * information (probe_access with a zero return address): the callback
     * must then put off clock reads and interrupts (a bottom half).
     */
    bool store_io;
    /*
     * A CPU store to a page that holds translated code. Return true to
     * keep the translations (an instruction cache that is not told); the
     * hook then owns their invalidation (tb_invalidate_phys_range).
     */
    bool (*keep_code)(void *opaque, CPUState *cpu, ram_addr_t ram_addr,
                      unsigned size);
    void *opaque;
} CPUStoreHook;

/* At most TCG_RAM_WRITE_HOOKS hooks; the struct must stay valid. */
#define TCG_RAM_WRITE_HOOKS 4
void tcg_ram_write_hook_add(const CPUStoreHook *hook);
/* What page_watched answers has changed: every vCPU drops its TLB. */
void tcg_ram_write_hooks_changed(void);

/*
 * Instruction fetch. The translator reads guest code from host memory;
 * with a redirect it reads from the pointer this returns for the host
 * address of the code (same offset within the page, valid to the end of
 * that page). NULL: none.
 */
extern void *(*tcg_code_fetch_redirect)(void *host);

/*
 * A write to RAM that did not come from a CPU store instruction (a device,
 * the debugger, a loader): [addr, addr + len) in ram_addr terms, called
 * after the bytes are in place. NULL: none.
 */
extern void (*ram_bus_write_notify)(ram_addr_t addr, ram_addr_t len);

/*
 * An MMIO store must be the last instruction of its block (can_do_io), as
 * its device may read the clock or raise an interrupt; one that is not is
 * found out here and the block done again in two parts. True: this store
 * does neither now, so it needs no such care. Asked without the BQL, only
 * when the store is not the last. NULL: none.
 */
struct MemoryRegion;
extern bool (*tcg_mmio_store_quiet)(const struct MemoryRegion *mr, hwaddr off);

#endif
