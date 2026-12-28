/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * HP "neptune" SoC USB 2.0 device controller (Synopsys DesignWare USB 2.0
 * device controller "UDC20", the IP of Linux's snps_udc_core / amd5536udc)
 * at 0xE0F00000 with HP's PHY/glue block at +0xF000, and a lockstep bridge
 * to a deterministic USB host.
 */

#ifndef HW_USB_HP_NEPTUNE_UDC_H
#define HW_USB_HP_NEPTUNE_UDC_H

#include "hw/core/sysbus.h"
#include "chardev/char-fe.h"
#include "qom/object.h"

#define TYPE_HP_NEPTUNE_UDC "hp-neptune-udc"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneUDCState, HP_NEPTUNE_UDC)

#define HPN_UDC_MMIO_SIZE   0x10000
#define HPN_UDC_NEPS        16
#define HPN_UDC_NNE         32          /* UDC_CSR EP NE registers 0x504.. */
#define HPN_UDC_NGLUE       16          /* glue words at +0xF000 */
#define HPN_UDC_FIFO_MAX    1024        /* a packet staged for an IN token */

typedef struct HPNeptuneUDCEp {
    uint32_t ctl;
    uint32_t sts;
    uint32_t buf;           /* +0x08 IN buffer size / OUT frame number */
    uint32_t mps;           /* +0x0c max packet (and OUT buffer size) */
    uint32_t subptr;        /* +0x10 setup buffer pointer (OUT only) */
    uint32_t desptr;        /* +0x14 data descriptor pointer */
    uint32_t rsvd;          /* +0x18 */
    uint32_t confirm;       /* +0x1c */
    uint32_t cur;           /* descriptor the DMA engine is on (0 = desptr) */
    uint32_t in_armed;      /* IN: poll demand seen, chain not finished */
    uint32_t in_off;        /* IN: bytes of the current descriptor sent */
} HPNeptuneUDCEp;

struct HPNeptuneUDCState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;           /* UDC core: DEVINT / EPINT */
    qemu_irq irq_glue;      /* PHY/glue: VBUS changes */

    HPNeptuneUDCEp in[HPN_UDC_NEPS];
    HPNeptuneUDCEp out[HPN_UDC_NEPS];
    uint32_t devcfg, devctl, devsts, devint, devint_msk, epint, epint_msk;
    uint32_t ne[HPN_UDC_NNE];
    uint32_t glue[HPN_UDC_NGLUE];
    uint32_t glue_int;      /* glue interrupt status (VBUS changes) */

    /* bus side */
    bool vbus;
    bool high_speed;
    uint32_t address;
    uint32_t ctl_state;     /* EP0 control transfer, see hpn_udc_setup() */
    int64_t enum_at;        /* enumeration-done event after a bus reset */
    uint32_t frame;

    /* bridge */
    CharFrontend bridge;
    QEMUTimer *poll_timer;
    QEMUTimer *enum_timer;
    int64_t poll_at;
    bool bridge_dead;
    bool in_exchange;
    uint64_t exchanges, kicks, bytes_in, bytes_out;

    /* properties */
    uint32_t kick_ns;
    bool vbus_default;
};

#endif
