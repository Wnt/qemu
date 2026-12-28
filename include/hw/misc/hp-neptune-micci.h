/*
 * HP "neptune" SoC (Color LaserJet MFP M477): MICCI2 serial register bus
 * controller and the chips on it (hw/misc/hp-neptune-micci.c).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_MISC_HP_NEPTUNE_MICCI_H
#define HW_MISC_HP_NEPTUNE_MICCI_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define HPN_MICCI2_CH0_BASE   0xE2402400u   /* BSP device 0x84 */
#define HPN_MICCI2_CH1_BASE   0xE2402800u   /* BSP device 0x85 */
#define HPN_MICCI2_CH_SIZE    0x100
#define HPN_MICCI2_NCH        2
#define HPN_MICCI2_MAX_DEVS   8
#define HPN_MICCI_NREGS       128           /* 7-bit register address */

/* the controller: two channels, one MMIO region and one IRQ each */
#define TYPE_HP_NEPTUNE_MICCI2 "hp-neptune-micci2"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneMicci2State, HP_NEPTUNE_MICCI2)

/*
 * A chip on the bus. Abstract; subclasses answer register reads/writes.
 * Instance properties "channel", "cs", "addr" place it.
 */
#define TYPE_HP_NEPTUNE_MICCI_DEV "hp-neptune-micci-dev"
OBJECT_DECLARE_TYPE(HPNeptuneMicciDev, HPNeptuneMicciDevClass,
                    HP_NEPTUNE_MICCI_DEV)

struct HPNeptuneMicciDev {
    DeviceState parent_obj;

    uint8_t channel;
    uint8_t cs;
    uint8_t addr;
};

struct HPNeptuneMicciDevClass {
    DeviceClass parent_class;

    uint16_t (*read)(HPNeptuneMicciDev *d, unsigned reg);
    void (*write)(HPNeptuneMicciDev *d, unsigned reg, uint16_t v);
    void (*reset)(HPNeptuneMicciDev *d);
};

/* "device 5": the companion chip (RTC, beeper amp, boot config, motors) */
#define TYPE_HP_NEPTUNE_DEV5 "hp-neptune-dev5"
/* the Bolt CIS analog front end (MICCI devices 0 and 1) */
#define TYPE_HP_NEPTUNE_BOLT "hp-neptune-bolt"

/* attach a realized chip to the controller (before the first transfer) */
void hpn_micci2_attach(HPNeptuneMicci2State *s, HPNeptuneMicciDev *d);

struct HPNeptuneMicci2State {
    SysBusDevice parent_obj;

    MemoryRegion iomem[HPN_MICCI2_NCH];
    qemu_irq irq[HPN_MICCI2_NCH];
    QEMUTimer *timer[HPN_MICCI2_NCH];
    HPNeptuneMicciDev *devs[HPN_MICCI2_MAX_DEVS];
    int ndevs;

    uint32_t xfer_ns;                       /* property: one transfer */

    uint32_t regs[HPN_MICCI2_NCH][HPN_MICCI2_CH_SIZE / 4];
    uint16_t pend_cmd[HPN_MICCI2_NCH];      /* command in flight */
    uint16_t pend_data[HPN_MICCI2_NCH];     /* its write data */
    bool busy[HPN_MICCI2_NCH];

    /* statistics (QOM, read-only); not guest-visible */
    uint32_t st_xfers[HPN_MICCI2_NCH];
    uint32_t st_irq_xfers;      /* done-interrupt enabled at the command */
    uint32_t st_polled_xfers;   /* done-interrupt masked (busy-bit poll) */
    uint32_t st_nodev;          /* no chip at that channel/cs/addr */
    uint32_t st_busy_polls;     /* data-register reads while busy */
    uint32_t st_irqs;           /* done interrupts raised */
};

#endif
