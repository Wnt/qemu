/*
 * HP "neptune" SoC LCD controller (timing generator + display DMA).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */
#ifndef HW_DISPLAY_HP_NEPTUNE_LCD_H
#define HW_DISPLAY_HP_NEPTUNE_LCD_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_HP_NEPTUNE_LCD "hp-neptune-lcd"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneLCDState, HP_NEPTUNE_LCD)

/* MMIO region 0: timing generator, region 1: display DMA + plane + LUT */
#define HPN_LCD_TG_SIZE     0x1000
#define HPN_LCD_DMA_SIZE    0x3000

#define HPN_LCD_DEF_WIDTH   480
#define HPN_LCD_DEF_HEIGHT  272
#define HPN_LCD_MAX_DIM     2048

struct HPNeptuneLCDState {
    SysBusDevice parent_obj;

    MemoryRegion tg_iomem;
    MemoryRegion dma_iomem;
    QemuConsole *con;

    uint32_t tg[HPN_LCD_TG_SIZE / 4];
    uint32_t dma[HPN_LCD_DMA_SIZE / 4];

    /* host-side only, never guest visible, not migrated */
    uint8_t *line;
    size_t line_size;
    bool dirty_rows;        /* property: tell the display only what changed */
    bool full;              /* the next update tells it every row */
    uint32_t *rowbuf;       /* one rendered row, compared with the surface */
    int rowbuf_w;
    uint32_t upd_rows;      /* rows the last update told the display about */
    uint32_t upd_count;     /* updates that told it about any */
};

#endif
