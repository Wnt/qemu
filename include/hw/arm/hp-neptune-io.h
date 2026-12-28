/*
 * HP "neptune" SoC (Color LaserJet MFP M477) bring-up I/O device:
 * trace/postcode port, unknown-MMIO logger with a rule table, and a
 * poll/stall detector.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_ARM_HP_NEPTUNE_IO_H
#define HW_ARM_HP_NEPTUNE_IO_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_HP_NEPTUNE_IO "hp-neptune-io"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneIOState, HP_NEPTUNE_IO)

/* sysbus MMIO region indices */
#define HPN_IO_MMIO_LO     0   /* catch-all, 0xE0000000, 256 MiB */
#define HPN_IO_MMIO_HI     1   /* catch-all, 0xF8000000, 128 MiB */
#define HPN_IO_MMIO_TRACE  2   /* trace port page, 0xE0400000, 4 KiB */

#define HPN_IO_LO_BASE     0xE0000000u
#define HPN_IO_LO_SIZE     0x10000000u
#define HPN_IO_HI_BASE     0xF8000000u
#define HPN_IO_HI_SIZE     0x08000000u
#define HPN_IO_TRACE_BASE  0xE0400000u
#define HPN_IO_TRACE_SIZE  0x1000u

#define HPN_TRACE_VALUE    0xE0400244u
#define HPN_TRACE_TAG      0xE0400284u
#define HPN_TRACE_CODE     0xE04002C4u

/* QEMU exit statuses requested by the device */
#define HPN_EXIT_STALL     3
#define HPN_EXIT_FAULT     4

#define HPN_POLL_SLOTS     64

typedef struct HPNRule HPNRule;

/* Per-word register state (word = 4-byte aligned physical address) */
typedef struct HPNWord {
    uint32_t addr;
    uint32_t value;     /* initial value or last written value */
    uint32_t reads;     /* reads since creation (or last write, if rearm) */
    uint32_t seq_idx;   /* position in a "seq" rule */
    uint32_t written;   /* non-zero once the guest wrote the word */
} HPNWord;

/* Poll detector slot */
typedef struct HPNPoll {
    uint32_t pc;
    uint32_t addr;
    uint32_t count;
    uint32_t last_value;
    uint32_t reported;
} HPNPoll;

struct HPNeptuneIOState {
    SysBusDevice parent_obj;

    MemoryRegion lo;
    MemoryRegion hi;
    MemoryRegion trace;

    /* properties */
    char *log_path;
    char *rules_path;
    uint32_t stall_threshold;
    bool stall_exit;
    bool fault_exit;
    uint64_t heartbeat_ns;      /* virtual-clock heartbeat period, 0 = off */

    /* configuration (not migrated: rebuilt from the properties) */
    FILE *log;
    bool log_buffered;          /* block-buffered, see hpn_log_line() */
    uint32_t log_lines;         /* lines since the last flush */
    HPNRule *rules;
    uint32_t nrules;
    HPNRule *default_rule;
    GHashTable *index;          /* word addr -> index + 1 into words[] */
    uint32_t words_cap;
    bool exiting;
    QEMUTimer *heartbeat;       /* armed only with -icount */

    /* migrated state */
    int32_t nwords;
    HPNWord *words;
    uint32_t npolls;
    HPNPoll polls[HPN_POLL_SLOTS];
    uint32_t rmw_pc;            /* last device read, for RMW detection */
    uint32_t rmw_addr;
    uint32_t rmw_valid;
};

/*
 * Log a CPU exception (called by the board's exception hook).
 * @kind: "UNDEF", "PABT", "DABT", "BKPT", ...
 */
/* one raw line (no prefix added) to the machine log, flushed at once */
void hp_neptune_io_log_line(HPNeptuneIOState *s, const char *line);
void hp_neptune_io_log_fault(HPNeptuneIOState *s, const char *kind,
                             uint32_t pc, uint32_t lr, uint32_t far,
                             uint32_t fsr, uint32_t cpsr);

/* Write a free-form "INFO ..." line to the device log. */
void G_GNUC_PRINTF(2, 3) hp_neptune_io_info(HPNeptuneIOState *s,
                                            const char *fmt, ...);

/*
 * The catch-all's word at @addr (its echo value) if the guest has touched
 * it: true and *val set, else false.
 */
bool hp_neptune_io_peek(HPNeptuneIOState *s, uint32_t addr, uint32_t *val);

#endif
