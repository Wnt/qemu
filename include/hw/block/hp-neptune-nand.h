/*
 * HP "neptune" SoC NAND controller (0xE0600000) and bootloader ECC block
 * (0xE0601000), bridged to an external NAND model.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */
#ifndef HW_BLOCK_HP_NEPTUNE_NAND_H
#define HW_BLOCK_HP_NEPTUNE_NAND_H

#include "hw/core/sysbus.h"
#include "chardev/char-fe.h"
#include "qom/object.h"

#define TYPE_HP_NEPTUNE_NAND "hp-neptune-nand"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneNandState, HP_NEPTUNE_NAND)

#define HPN_NAND_CTRL_BASE      0xE0600000u
#define HPN_NAND_ECC_BASE       0xE0601000u
#define HPN_NAND_MMIO_CTRL      0
#define HPN_NAND_MMIO_ECC       1
#define HPN_NAND_CTRL_SIZE      0x1000
#define HPN_NAND_ECC_SIZE       0x1000

#define HPN_NAND_NREGS          (0x100 / 4)     /* controller words kept */
#define HPN_NAND_ECC_NREGS      (0x300 / 4)     /* ECC words kept */
#define HPN_NAND_RAW_MAX        16384           /* page + spare buffer */
#define HPN_NAND_ID_MAX         8
#define HPN_NAND_PARAM_LEN      768             /* 3 x 256-byte ONFI pages */

struct HPNeptuneNandState {
    SysBusDevice parent_obj;

    MemoryRegion ctrl;
    MemoryRegion ecc;
    CharFrontend chr;

    /* properties */
    uint32_t busy_ns;       /* R/B# busy for any operation without its own time */
    uint32_t t_r_ns;        /* page read (00-30): array -> page register */
    uint32_t t_prog_ns;     /* page program (80-10) */
    uint32_t t_bers_ns;     /* block erase (60-D0) */
    uint32_t t_xfer_ns;     /* DMA bus transfer, per byte (both directions) */
    bool check_flash;

    /* timing statistics (virtual ns / counts; not migrated, QOM read-only) */
    uint64_t stat_busy_ns;
    uint64_t stat_xfer_ns;
    uint64_t stat_reads;
    uint64_t stat_programs;
    uint64_t stat_erases;

    /* chip description from the bridge (HELLO); not migrated, checked */
    bool connected;
    bool dead;
    uint32_t page_size, spare_size, ppb, nblocks;
    uint8_t row_cycles, col_cycles, id_len, onfi;
    uint8_t id[HPN_NAND_ID_MAX];
    uint8_t param[HPN_NAND_PARAM_LEN];
    uint32_t seq;

    /* controller registers */
    uint32_t regs[HPN_NAND_NREGS];
    uint32_t ecc_regs[HPN_NAND_ECC_NREGS];
    uint32_t pins;          /* last pin/mode word (+0x1C) */
    uint8_t data_latch;     /* PIO read byte (+0x28 bits 7:0) */

    /* NAND chip protocol state */
    uint8_t cmd;
    uint8_t naddr;
    uint8_t need;
    uint8_t addr[8];
    uint8_t out_mode;
    uint8_t status;
    uint8_t prog_active;
    uint8_t feat_addr;
    uint8_t feat_n;
    uint8_t feat_in[4];
    uint8_t features[256 * 4];
    uint32_t row;
    uint32_t out_pos;
    uint32_t in_pos;
    uint32_t in_lo;
    uint32_t in_hi;
    int64_t busy_until;
    int64_t dma_done_at;    /* virtual ns at which the pending DMA ends */
    uint32_t dma_pend;      /* DMASTAT bits still in transfer */
    uint8_t page[HPN_NAND_RAW_MAX];

    /* snapshot consistency with the bridge's flash */
    uint32_t mig_geom[4];
    uint32_t flash_gen;
    uint8_t flash_digest[32];
};

#endif
