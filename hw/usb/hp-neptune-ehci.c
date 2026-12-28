/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * HP "neptune" SoC (Color LaserJet MFP M477) USB 2.0 host: BSP device id
 * 0x2d at 0xE0E00000, IRQ source 0x057 (controller line 15 on board 0xf).
 * The on-board Wi-Fi module (Broadcom BCM43143, USB) and the walk-up USB
 * port hang off it.
 *
 * Layout (offsets from 0xE0E00000; V = seen in code, I = inferred):
 *  +0x000 EHCI capability registers. The driver reads CAPLENGTH from the
 *         word at +0 (& 0xffff) and places the operational registers there,
 *         N_PORTS = HCSPARAMS & 0xf, PPC = HCSPARAMS bit 4 (V). We use
 *         CAPLENGTH 0x10 (I) and 3 ports: the driver's port count
 * is 3 on the M477 and it walks
 *         PORTSC of ports 0..2;
 *         no port power control, no
 *         companions.
 *  +0x010 EHCI operational registers, PORTSC at +0x44 (V: test-mode and
 *         power code use op + 0x44 + 4 * port).
 *  +0x200 OHCI (V).
 *         Not modelled: the region stays
 *         with the board's MMIO rules, the revision check fails and the
 *         firmware carries on without the full/low-speed companion (trace
 *         0x74400a01). No full/low-speed device can be attached.
 *  +0x1000 vendor block (this file), 32-bit registers:
 *         +0x1004 CTRL   RW  0 at bring-up, then |= 1, |= 2 (USB mode 1..4)
 *                            or |= 0xc04 (others) as the last step (V).
 *         +0x1008 ISTAT  W1C the bring-up reads it and writes the value back
 *                            (V); nothing is ever pending here (I).
 *         +0x1010 PHY    RW  bit 0 written 1/0 around the PHY start-up (V);
 *                            bits 16 and 17 are
 *                            polled until both are set (V: PHY clock /
 *                            PLL ready, I); they always read 1.
 *         +0x1014        RW  written 1 (V, mode 0 path).
 *         +0x1020/+0x1024 RW bit 1 set, bit 0 cleared, later bit 0 cleared
 *                            again (V, modes 3..5).
 *         +0x1038        RW  written 1 (V, mode 2 with the strap set).
 *         +0x1050        RW  0x81100, 0x181100, 0x81100: a pulse on bit 20
 *                            (V; PHY tuning load, I).
 *         +0x1070        RW  bit 0 set, bits 2 and 4 cleared (V).
 *         others (to +0x10ff) RW storage.
 *
 * Endianness: the firmware runs big-endian data (BE8) and accesses every
 * register as a 32-bit word without swapping, so the registers are
 * big-endian words here. It also builds the EHCI schedule
 * with
 * plain native stores, so the controller fetches data structures
 * big-endian (like the "big-endian descriptor" mode of other SoC EHCIs).
 * Data buffers are byte streams and are not swapped.
 *
 * Schedule processing runs from the frame timer on QEMU_CLOCK_VIRTUAL only
 * (vclock_work), never from a main-loop bottom half, so runs under -icount
 * are deterministic.
 *
 * Interrupts: one level line (EHCI USBSTS & USBINTR) to the board's
 * controller. The shared ISR services EHCI then OHCI.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/usb/hcd-ehci.h"
#include "hw/usb/hp-neptune-ehci.h"
#include "migration/vmstate.h"

#define VND_CTRL    0x04
#define VND_ISTAT   0x08
#define VND_PHY     0x10
#define VND_PHY_READY   0x00030000u

static uint64_t hpn_ehci_vnd_read(void *opaque, hwaddr addr, unsigned size)
{
    HPNeptuneEHCIState *s = opaque;
    uint32_t v = s->vnd[addr >> 2];

    switch (addr) {
    case VND_ISTAT:
        v = 0;
        break;
    case VND_PHY:
        v |= VND_PHY_READY;
        break;
    }
    return v;
}

static void hpn_ehci_vnd_write(void *opaque, hwaddr addr, uint64_t val,
                               unsigned size)
{
    HPNeptuneEHCIState *s = opaque;

    switch (addr) {
    case VND_ISTAT:
        /* W1C, nothing pending */
        break;
    default:
        s->vnd[addr >> 2] = val;
        break;
    }
}

static const MemoryRegionOps hpn_ehci_vnd_ops = {
    .read = hpn_ehci_vnd_read,
    .write = hpn_ehci_vnd_write,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .endianness = DEVICE_BIG_ENDIAN,
};

static void hpn_ehci_init(Object *obj)
{
    HPNeptuneEHCIState *s = HP_NEPTUNE_EHCI(obj);

    memory_region_init_io(&s->mem_vendor, obj, &hpn_ehci_vnd_ops, s,
                          "hp-neptune-ehci-vendor", HPN_EHCI_VENDOR_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mem_vendor);
}

static void hpn_ehci_reset(DeviceState *dev)
{
    HPNeptuneEHCIState *s = HP_NEPTUNE_EHCI(dev);

    ehci_reset(&s->parent_obj.ehci);
    memset(s->vnd, 0, sizeof(s->vnd));
}

static const VMStateDescription vmstate_hpn_ehci = {
    .name = "hp-neptune-ehci",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT(parent_obj.ehci, HPNeptuneEHCIState, 2, vmstate_ehci,
                       EHCIState),
        VMSTATE_UINT32_ARRAY(vnd, HPNeptuneEHCIState, HPN_EHCI_VENDOR_SIZE / 4),
        VMSTATE_END_OF_LIST()
    }
};

static void hpn_ehci_class_init(ObjectClass *oc, const void *data)
{
    SysBusEHCIClass *sec = SYS_BUS_EHCI_CLASS(oc);
    DeviceClass *dc = DEVICE_CLASS(oc);

    sec->capsbase = 0x0;
    sec->opregbase = 0x10;
    sec->portscbase = 0x44;
    sec->portnr = 3;
    sec->big_endian_regs = true;
    sec->big_endian_desc = true;
    sec->vclock_work = true;
    dc->vmsd = &vmstate_hpn_ehci;
    device_class_set_legacy_reset(dc, hpn_ehci_reset);
    dc->desc = "HP neptune SoC USB 2.0 host (EHCI, big-endian)";
    set_bit(DEVICE_CATEGORY_USB, dc->categories);
}

static const TypeInfo hpn_ehci_info = {
    .name          = TYPE_HP_NEPTUNE_EHCI,
    .parent        = TYPE_SYS_BUS_EHCI,
    .instance_size = sizeof(HPNeptuneEHCIState),
    .instance_init = hpn_ehci_init,
    .class_init    = hpn_ehci_class_init,
};

static void hpn_ehci_register_types(void)
{
    type_register_static(&hpn_ehci_info);
}

type_init(hpn_ehci_register_types)
