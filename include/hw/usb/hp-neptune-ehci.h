/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * HP "neptune" SoC USB 2.0 host (EHCI with big-endian registers and data
 * structures, plus a vendor/PHY block at +0x1000).
 */

#ifndef HW_USB_HP_NEPTUNE_EHCI_H
#define HW_USB_HP_NEPTUNE_EHCI_H

#include "hw/usb/hcd-ehci.h"

#define TYPE_HP_NEPTUNE_EHCI "hp-neptune-ehci"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneEHCIState, HP_NEPTUNE_EHCI)

/* sysbus MMIO 0: EHCI (0x1000), MMIO 1: vendor block at base + 0x1000 */
#define HPN_EHCI_VENDOR_OFFSET  0x1000
#define HPN_EHCI_VENDOR_SIZE    0x100

struct HPNeptuneEHCIState {
    EHCISysBusState parent_obj;

    MemoryRegion mem_vendor;
    uint32_t vnd[HPN_EHCI_VENDOR_SIZE / 4];
};

#endif
