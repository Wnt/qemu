/*
 * HP "neptune" SoC (Color LaserJet MFP M477) Ethernet MAC ("UMac", HP's
 * UMAC as in the HPE GXP) at 0xE1D00000 with its MDIO port and a model of
 * the internal PHY at MDIO address 1.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_NET_HP_NEPTUNE_UMAC_H
#define HW_NET_HP_NEPTUNE_UMAC_H

#include "hw/core/sysbus.h"
#include "chardev/char-fe.h"
#include "qemu/timer.h"
#include "net/net.h"
#include "qom/object.h"

#define TYPE_HP_NEPTUNE_UMAC "hp-neptune-umac"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneUMacState, HP_NEPTUNE_UMAC)

#define HPN_UMAC_MMIO_SIZE  0x100
#define HPN_UMAC_NREGS      (HPN_UMAC_MMIO_SIZE / 4)

/* PHY: pages selected by reg 0x10 bits 13:8; regs 0x11..0x1f are paged */
#define HPN_PHY_PAGES       64
#define HPN_PHY_PAGED_REGS  15
#define HPN_PHY_MMD7_REGS   64

struct HPNeptuneUMacState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    NICState *nic;
    NICConf conf;

    /* properties */
    uint32_t phy_addr;      /* MDIO address of the internal PHY (1) */
    uint32_t phy_id;        /* PHY reg 2 << 16 | reg 3 */
    bool gigabit;           /* link partner offers 1000BASE-T full duplex */
    bool rx_filter;         /* drop unicast frames not for us (default on) */
    CharFrontend bridge;     /* lockstep network bridge (optional) */

    /* lockstep bridge: virtual-time poll requested by the peer or harness */
    QEMUTimer *poll_timer;
    int64_t poll_at;        /* QEMU_CLOCK_VIRTUAL ns, 0 = none (migrated) */
    uint64_t exchanges;     /* harness counters, not migrated */
    uint64_t bridge_rx;
    uint64_t bridge_tx;
    uint64_t bridge_rx_dropped;
    bool bridge_dead;

    /* MAC registers; offsets without special meaning are plain storage */
    uint32_t regs[HPN_UMAC_NREGS];
    uint32_t tx_idx;        /* hardware ring pointers (RING_PTR +0x04) */
    uint32_t rx_idx;
    uint32_t last_rx_len;   /* RING_SIZE bits 15:0 */

    /* PHY */
    uint16_t phy_std[16];   /* regs 0x00..0x0f (only some are storage) */
    uint16_t phy_r10;       /* reg 0x10, page select in bits 13:8 */
    uint16_t phy_paged[HPN_PHY_PAGES * HPN_PHY_PAGED_REGS];
    uint16_t mmd_ctrl;      /* reg 0x0d */
    uint16_t mmd_addr;      /* address latched through reg 0x0e */
    uint16_t mmd7[HPN_PHY_MMD7_REGS];
};

#endif
