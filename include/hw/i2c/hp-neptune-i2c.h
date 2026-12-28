/*
 * HP "neptune" SoC (Color LaserJet MFP M477) I2C controller at 0xE0250000
 * and the 24-series EEPROM on its bus.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_I2C_HP_NEPTUNE_I2C_H
#define HW_I2C_HP_NEPTUNE_I2C_H

#include "hw/core/sysbus.h"
#include "hw/i2c/i2c.h"
#include "qemu/timer.h"
#include "qom/object.h"

#define TYPE_HP_NEPTUNE_I2C "hp-neptune-i2c"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneI2CState, HP_NEPTUNE_I2C)

#define TYPE_HP_NEPTUNE_EEPROM "hp-neptune-eeprom"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneEEPROMState, HP_NEPTUNE_EEPROM)

#define HPN_I2C_MMIO_SIZE   0x100

/* 7-bit bus address of the EEPROM (firmware: 0xA0) */
#define HPN_EEPROM_ADDR     0x50

/* 7-bit bus address of the RF430CL330H NFC tag (firmware: device 0x5f) */
#define HPN_NFC_ADDR        0x2f

struct HPNeptuneI2CState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    I2CBus *bus;
    QEMUTimer *timer;

    /* property: transfer time in ns of virtual time (0 = instant) */
    uint32_t xfer_ns;

    /* registers */
    uint32_t ctrl;          /* +0x20 */
    uint32_t cmd;           /* +0x24 */
    uint32_t status;        /* +0x28 */
    uint32_t ien;           /* +0x2c */
    uint32_t clkdiv;        /* +0x30 */
    uint32_t data2;         /* +0x38 */
    uint32_t reg80;         /* +0x80 */

    /* transfer in flight (xfer_ns > 0) */
    bool busy;
    uint32_t pend_status;
};

struct HPNeptuneEEPROMState {
    I2CSlave parent_obj;

    /* properties */
    uint32_t size;          /* bytes, power of two */
    uint32_t page_size;     /* write page, power of two */
    char *image;            /* initial content (raw file), optional */
    bool persist;           /* write changes back to "image" */

    /* state */
    uint8_t *mem;
    uint32_t ptr;           /* address pointer */
    uint8_t phase;          /* see hp-neptune-i2c.c */
    uint8_t addr_hi;
    uint32_t dirty_lo;      /* range written since START (persist) */
    uint32_t dirty_hi;      /* exclusive; 0 = clean */

    int fd;                 /* image file, persist only */
};

#endif
