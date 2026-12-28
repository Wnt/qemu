/*
 * HP "neptune" SoC (Color LaserJet MFP M477) "move" DMA engine at
 * 0xE0900000: BSP device id 0x62, IRQ source 0x40 = controller line 12 on
 * boards 0xd/0xe/0xf.
 *
 * One hardware engine that fills or copies a block of memory. The firmware
 * driver multiplexes five
 * software channels onto it: a request is queued in the driver's channel
 * table and the registers are programmed
 * from there, so the engine never reads a descriptor from RAM. Its main
 * use is a three-plane fill with 0xff.
 *
 * 32-bit registers, big-endian as the BE8 firmware sees them. V = seen in
 * code, I = inferred (no TRM exists).
 *
 *  +0x04 AUX    RW  bits 16:0; written (desc +4 & 0x1ffff) only in the
 *                   "alternate addressing" mode (desc byte 1 != 0), where
 *                   SRC is written as src + src_len (V).
 *                   No firmware caller sets that mode (both descriptor
 *                   builders store byte 1 = 0); here it is LOG_UNIMP and the
 *                   transfer completes without moving data.
 *  +0x08 CTRL   RW  bits 7:0 fill byte, bit 8 fill mode (V: the driver writes
 *                   0xa0000, then fill: |= byte | 0x100; copy: &= ~0x1ff).
 *                   Bits 19/17 (0xa0000) are bus/burst configuration
 *                   (I; storage only).
 *  +0x10 SRC    RW  copy source address (bus = physical; V).
 *  +0x14 SRCLEN RW  copy source length in bytes (V).
 *  +0x1c RCTL   RW  read (source) side control: bit 0 GO, bit 1 RESET, bit 2
 *                   alternate addressing, bit 11 (I: interrupt/burst enable,
 *                   storage). Stop/reset writes |= 2; start
 *                   writes |= 0x801 (0x805 in the alternate mode) after
 *                   IE (V). RESET self-clears and aborts a running transfer
 *                   (I); GO reads 1 until the transfer completes (I).
 *  +0x20 DST    RW  destination address (V; called "descriptor" in early
 *                   notes, it is the destination).
 *  +0x24 DSTLEN RW  destination length = bytes moved (V).
 *  +0x2c WCTL   RW  write (destination) side control: same bits as RCTL;
 *                   start writes |= 0x809 (bit 3, bit 11: I, storage).
 *                   This is the last register write of a start, in both
 *                   modes (V).
 *  +0x40 IE     RW  interrupt enable: bit 1 transfer complete (V: start
 *                   writes 2, before GO); the ISR clears bit 0
 *                   (V; its meaning is unknown, nothing sets it).
 *  +0x44 IS     R   interrupt status, bit 1 transfer complete (V: the bit
 *                   the ISR acks), bit 2 bus error (I, always together
 *                   with bit 1).
 *               W   write 1 to clear (V: the ISR writes 2).
 *  others       RW storage, logged as unimplemented.
 *
 * A transfer starts when WCTL.GO is set and, in copy mode, RCTL.GO too
 * (the driver sets RCTL first). It moves DSTLEN bytes (fill: the CTRL byte;
 * copy: from SRC; SRCLEN must match, else the shorter length is used and a
 * guest error is logged). The data is moved, both GO bits clear and IS gets
 * its bits when the transfer completes, setup-ns + len * 1000 / bytes-per-us
 * ns of QEMU_CLOCK_VIRTUAL after the start (deterministic under -icount;
 * bytes-per-us = 0: completes at the next timer run). IRQ output = (IS & IE)
 * != 0, level. The driver masks the controller line in its ISR before it
 * acks the controller and acks it again before
 * each start, so the level output does not re-enter the ISR.
 *
 * The firmware cleans the source and invalidates the destination cache
 * lines itself, and orders its programming with a store and
 * load through the uncached alias.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "hw/dma/hp-neptune-move.h"
#include "trace.h"

#define R_AUX       0x04
#define R_CTRL      0x08
#define R_SRC       0x10
#define R_SRCLEN    0x14
#define R_RCTL      0x1c
#define R_DST       0x20
#define R_DSTLEN    0x24
#define R_WCTL      0x2c
#define R_IE        0x40
#define R_IS        0x44

#define REG(s, off) ((s)->regs[(off) >> 2])

#define AUX_MASK    0x1ffffu
#define CTRL_FILL   (1u << 8)
#define CTRL_BYTE   0xffu

#define CH_GO       (1u << 0)
#define CH_RESET    (1u << 1)
#define CH_ALT      (1u << 2)

#define IS_DONE     (1u << 1)
#define IS_BUSERR   (1u << 2)

#define MOVE_CHUNK  (64 * 1024)

static void hpn_move_update(HPNeptuneMoveState *s)
{
    qemu_set_irq(s->irq, (REG(s, R_IS) & REG(s, R_IE)) != 0);
}

static void hpn_move_abort(HPNeptuneMoveState *s)
{
    if (s->busy) {
        timer_del(s->timer);
        s->busy = false;
        trace_hp_neptune_move_abort(s->dst, s->len);
    }
    REG(s, R_RCTL) &= ~CH_GO;
    REG(s, R_WCTL) &= ~CH_GO;
}

static void hpn_move_maybe_start(HPNeptuneMoveState *s)
{
    uint32_t ctrl = REG(s, R_CTRL);
    bool fill = ctrl & CTRL_FILL;
    uint64_t ns;

    if (s->busy || !(REG(s, R_WCTL) & CH_GO) ||
        (!fill && !(REG(s, R_RCTL) & CH_GO))) {
        return;
    }
    s->busy = true;
    s->fill = fill;
    s->pattern = ctrl & CTRL_BYTE;
    s->dst = REG(s, R_DST);
    s->len = REG(s, R_DSTLEN);
    s->src = fill ? 0 : REG(s, R_SRC);
    s->done_status = IS_DONE;
    if (!fill) {
        if (REG(s, R_RCTL) & CH_ALT) {
            qemu_log_mask(LOG_UNIMP, "hp-neptune-move: alternate addressing "
                          "mode (RCTL bit 2, AUX 0x%x) not modelled; "
                          "transfer completes without moving data\n",
                          REG(s, R_AUX));
            s->len = 0;
        } else if (REG(s, R_SRCLEN) != s->len) {
            qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-move: SRCLEN 0x%x != "
                          "DSTLEN 0x%x, moving the shorter\n",
                          REG(s, R_SRCLEN), s->len);
            s->len = MIN(s->len, REG(s, R_SRCLEN));
        }
    }
    ns = s->setup_ns;
    if (s->bytes_per_us) {
        ns += (uint64_t)s->len * 1000 / s->bytes_per_us;
    }
    trace_hp_neptune_move_start(fill ? "fill" : "copy", s->src, s->dst,
                                s->len, s->pattern, ns);
    timer_mod(s->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + ns);
}

/* move the data; false on a bus error */
static bool hpn_move_run(HPNeptuneMoveState *s)
{
    AddressSpace *as = &address_space_memory;
    MemTxResult r = MEMTX_OK;
    uint32_t done = 0;
    g_autofree uint8_t *buf = NULL;

    if (s->fill) {
        return dma_memory_set(as, s->dst, s->pattern, s->len,
                              MEMTXATTRS_UNSPECIFIED) == MEMTX_OK;
    }
    if (!s->len) {
        return true;
    }
    buf = g_malloc(MIN(s->len, MOVE_CHUNK));
    while (done < s->len && r == MEMTX_OK) {
        uint32_t n = MIN(s->len - done, MOVE_CHUNK);

        r = dma_memory_read(as, s->src + done, buf, n,
                            MEMTXATTRS_UNSPECIFIED);
        if (r == MEMTX_OK) {
            r = dma_memory_write(as, s->dst + done, buf, n,
                                 MEMTXATTRS_UNSPECIFIED);
        }
        done += n;
    }
    return r == MEMTX_OK;
}

static void hpn_move_done(void *opaque)
{
    HPNeptuneMoveState *s = opaque;
    uint32_t st = s->done_status;

    if (!s->busy) {
        return;
    }
    if (!hpn_move_run(s)) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-move: bus error, %s "
                      "src 0x%x dst 0x%x len 0x%x\n", s->fill ? "fill" : "copy",
                      s->src, s->dst, s->len);
        st |= IS_BUSERR;
    }
    s->busy = false;
    REG(s, R_RCTL) &= ~CH_GO;
    REG(s, R_WCTL) &= ~CH_GO;
    REG(s, R_IS) |= st;
    trace_hp_neptune_move_done(s->dst, s->len, REG(s, R_IS));
    hpn_move_update(s);
}

static uint64_t hpn_move_read(void *opaque, hwaddr addr, unsigned size)
{
    HPNeptuneMoveState *s = opaque;
    uint32_t v = s->regs[addr >> 2];

    trace_hp_neptune_move_read(addr, v);
    return v;
}

static void hpn_move_write(void *opaque, hwaddr addr, uint64_t val,
                           unsigned size)
{
    HPNeptuneMoveState *s = opaque;
    uint32_t v = val;

    trace_hp_neptune_move_write(addr, v);
    switch (addr) {
    case R_AUX:
        REG(s, R_AUX) = v & AUX_MASK;
        break;
    case R_CTRL:
    case R_SRC:
    case R_SRCLEN:
    case R_DST:
    case R_DSTLEN:
        s->regs[addr >> 2] = v;
        break;
    case R_RCTL:
    case R_WCTL:
        if (v & CH_RESET) {
            hpn_move_abort(s);
            v &= ~CH_GO;
        }
        if (s->busy) {
            /* GO stays set until the running transfer completes */
            v |= s->regs[addr >> 2] & CH_GO;
        }
        s->regs[addr >> 2] = v & ~CH_RESET;
        hpn_move_maybe_start(s);
        break;
    case R_IE:
        REG(s, R_IE) = v;
        hpn_move_update(s);
        break;
    case R_IS:
        REG(s, R_IS) &= ~v;
        hpn_move_update(s);
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "hp-neptune-move: write 0x%x to unknown "
                      "register +0x%" HWADDR_PRIx "\n", v, addr);
        s->regs[addr >> 2] = v;
        break;
    }
}

static const MemoryRegionOps hpn_move_ops = {
    .read = hpn_move_read,
    .write = hpn_move_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_move_reset(DeviceState *dev)
{
    HPNeptuneMoveState *s = HP_NEPTUNE_MOVE(dev);

    timer_del(s->timer);
    memset(s->regs, 0, sizeof(s->regs));
    s->busy = false;
    s->fill = false;
    s->pattern = 0;
    s->src = s->dst = s->len = 0;
    s->done_status = 0;
    hpn_move_update(s);
}

static void hpn_move_init(Object *obj)
{
    HPNeptuneMoveState *s = HP_NEPTUNE_MOVE(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_move_ops, s,
                          TYPE_HP_NEPTUNE_MOVE, HPN_MOVE_MMIO_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_move_done, s);
}

static const VMStateDescription vmstate_hpn_move = {
    .name = TYPE_HP_NEPTUNE_MOVE,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, HPNeptuneMoveState, HPN_MOVE_NREGS),
        VMSTATE_BOOL(busy, HPNeptuneMoveState),
        VMSTATE_BOOL(fill, HPNeptuneMoveState),
        VMSTATE_UINT8(pattern, HPNeptuneMoveState),
        VMSTATE_UINT32(src, HPNeptuneMoveState),
        VMSTATE_UINT32(dst, HPNeptuneMoveState),
        VMSTATE_UINT32(len, HPNeptuneMoveState),
        VMSTATE_UINT32(done_status, HPNeptuneMoveState),
        VMSTATE_TIMER_PTR(timer, HPNeptuneMoveState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property hpn_move_properties[] = {
    /* a plausible ~1 GB/s (no datasheet); only ordering matters to the
     * firmware, which sleeps on the completion interrupt */
    DEFINE_PROP_UINT32("bytes-per-us", HPNeptuneMoveState, bytes_per_us,
                       1000),
    DEFINE_PROP_UINT32("setup-ns", HPNeptuneMoveState, setup_ns, 200),
};

static void hpn_move_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->vmsd = &vmstate_hpn_move;
    device_class_set_legacy_reset(dc, hpn_move_reset);
    device_class_set_props(dc, hpn_move_properties);
    dc->desc = "HP neptune move (memory fill/copy) DMA engine";
}

static const TypeInfo hpn_move_info = {
    .name = TYPE_HP_NEPTUNE_MOVE,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneMoveState),
    .instance_init = hpn_move_init,
    .class_init = hpn_move_class_init,
};

static void hpn_move_register_types(void)
{
    type_register_static(&hpn_move_info);
}

type_init(hpn_move_register_types)
