/*
 * HP "neptune" SoC (Color LaserJet MFP M477) I2C controller at 0xE0250000
 * (BSP device id 0x04, IRQ source 0x25 = controller line 27 on board 0xf),
 * and a 24-series EEPROM slave with 16-bit addressing (24C128 by default).
 *
 * The controller runs one complete, byte-oriented transaction per command
 * write; the firmware never drives START/STOP itself. Offsets from 0xE0250000; 32-bit registers,
 * big-endian as the BE8 firmware sees them. V = seen in code, I = inferred.
 *
 *  +0x20 CTRL   RW  bit 0: read (1) / write (0); bit 1: 16-bit register
 *                   address (1) / 8-bit (0); bits 9:8: length - 1 (V, main
 *                   writes (len << 8) - 0x100 with len 1 or 2).
 *                   Stage 2 writes 3 (16-bit read) or 2 (16-bit write).
 *  +0x24 CMD    RW  writing starts the transaction (V: last register write
 *                   before the status poll in all drivers). Bits 31:24
 *                   7-bit device address; 16-bit mode: bits 23:8 register
 *                   address; 8-bit mode: bits 23:16; bits 7:0 the data byte
 *                   of a 1-byte write. After a 1-byte read, bits 7:0 hold
 *                   the byte (V).
 *                   Example: 0x5023fe00 = read EEPROM word 0x11FF.
 *  +0x28 STATUS R   0 while busy; nonzero when the transaction is over (V:
 *                   all drivers poll for != 0). Bit 2 = NAK (V: "& 4" is the
 *                   retry condition, 300 retries). Bit 0 = done (I); bit 1
 *                   never set (I). Reset value 1 = idle/done (I).
 *               W   write 1 to clear (V: every driver writes 7 before CMD).
 *  +0x2c IEN    RW  interrupt enable for STATUS bits 2:0 (V).
 *                   IRQ output
 *                   = (STATUS & IEN & 7) != 0, level.
 *  +0x30 CLKDIV RW  bus clock divider, storage only (V).
 *  +0x38 DATA2  RW  multi-byte data, first byte on the wire in bits 31:24
 *                   (V: main writes u16 << 16 for a 2-byte write,
 *                   and reads (DATA2 >> 16) as a big-endian u16 after a
 *                   2-byte read; byte order on the wire I).
 *                   Lengths 3/4 continue in bits 15:0 (I, unused).
 *  +0x80 ?      RW  written 0 before every transfer;
 *                   storage only.
 *  others       RAZ/WI, logged as unimplemented.
 *
 * Transaction: START, address+W, 1 or 2 register-address bytes, then for a
 * write the data bytes and STOP; for a read a repeated START, address+R,
 * the data bytes, STOP. A NAK at any point ends the transaction with STOP
 * and STATUS = 5. Completion is instant, or after property xfer-ns of
 * QEMU_CLOCK_VIRTUAL (STATUS reads 0 meanwhile).
 *
 * EEPROM (TYPE_HP_NEPTUNE_EEPROM): 24-series with 2 address bytes; writes
 * wrap inside a page (page-size, default 64), reads and the address pointer
 * wrap at the end.
 * No write-cycle busy time (always ACKs). Content is in vmstate;
 * property "image" loads a raw file at realize (shorter files are padded
 * with 0xFF) and "persist" writes every changed page back to that file at
 * STOP (and the whole content after an incoming migration).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/host-utils.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "hw/i2c/hp-neptune-i2c.h"
#include "trace.h"

#define R_CTRL      0x20
#define R_CMD       0x24
#define R_STATUS    0x28
#define R_IEN       0x2c
#define R_CLKDIV    0x30
#define R_DATA2     0x38
#define R_80        0x80

#define CTRL_READ   (1u << 0)
#define CTRL_A16    (1u << 1)

#define ST_DONE     (1u << 0)
#define ST_NAK      (1u << 2)
#define ST_MASK     7u

/* ------------------------------------------------------------------ */
/* controller                                                          */

static void hpn_i2c_update(HPNeptuneI2CState *s)
{
    qemu_set_irq(s->irq, (s->status & s->ien & ST_MASK) != 0);
}

/* run one transaction on the bus; returns the STATUS value */
static uint32_t hpn_i2c_xfer(HPNeptuneI2CState *s)
{
    bool rd = s->ctrl & CTRL_READ;
    bool a16 = s->ctrl & CTRL_A16;
    unsigned len = ((s->ctrl >> 8) & 3) + 1;
    uint8_t dev = (s->cmd >> 24) & 0x7f;
    uint8_t areg[2];
    unsigned nareg = 0;
    uint32_t st = ST_DONE;

    if (a16) {
        areg[nareg++] = s->cmd >> 16;
        areg[nareg++] = s->cmd >> 8;
    } else {
        areg[nareg++] = s->cmd >> 16;
    }

    if (i2c_start_send(s->bus, dev)) {
        st |= ST_NAK;
        goto out;
    }
    for (unsigned i = 0; i < nareg; i++) {
        if (i2c_send(s->bus, areg[i])) {
            st |= ST_NAK;
            goto out;
        }
    }
    if (!rd) {
        for (unsigned i = 0; i < len; i++) {
            uint8_t b = len == 1 ? s->cmd : s->data2 >> (24 - 8 * i);

            if (i2c_send(s->bus, b)) {
                st |= ST_NAK;
                goto out;
            }
        }
    } else {
        if (i2c_start_recv(s->bus, dev)) {
            st |= ST_NAK;
            goto out;
        }
        for (unsigned i = 0; i < len; i++) {
            uint8_t b = i2c_recv(s->bus);

            if (len == 1) {
                s->cmd = (s->cmd & ~0xffu) | b;
            } else {
                unsigned sh = 24 - 8 * i;

                s->data2 = (s->data2 & ~(0xffu << sh)) | ((uint32_t)b << sh);
            }
        }
    }
out:
    i2c_end_transfer(s->bus);
    trace_hpn_i2c_xfer(dev, rd, a16, len, s->cmd, s->data2, st);
    return st;
}

static void hpn_i2c_done(void *opaque)
{
    HPNeptuneI2CState *s = opaque;

    s->busy = false;
    s->status |= s->pend_status;
    s->pend_status = 0;
    hpn_i2c_update(s);
}

static void hpn_i2c_start(HPNeptuneI2CState *s)
{
    uint32_t st;

    if (s->busy) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "hp-neptune-i2c: command 0x%08x while busy, ignored\n",
                      s->cmd);
        return;
    }
    st = hpn_i2c_xfer(s);
    if (s->xfer_ns) {
        s->busy = true;
        s->pend_status = st;
        timer_mod(s->timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + s->xfer_ns);
    } else {
        s->status |= st;
        hpn_i2c_update(s);
    }
}

static uint64_t hpn_i2c_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneI2CState *s = opaque;
    uint32_t v = 0;

    switch (off) {
    case R_CTRL:
        v = s->ctrl;
        break;
    case R_CMD:
        v = s->cmd;
        break;
    case R_STATUS:
        v = s->status;
        break;
    case R_IEN:
        v = s->ien;
        break;
    case R_CLKDIV:
        v = s->clkdiv;
        break;
    case R_DATA2:
        v = s->data2;
        break;
    case R_80:
        v = s->reg80;
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "hp-neptune-i2c: read of offset 0x%"
                      HWADDR_PRIx "\n", off);
        break;
    }
    trace_hpn_i2c_read(off, v);
    return v;
}

static void hpn_i2c_write(void *opaque, hwaddr off, uint64_t value,
                          unsigned size)
{
    HPNeptuneI2CState *s = opaque;
    uint32_t v = value;

    trace_hpn_i2c_write(off, v);
    switch (off) {
    case R_CTRL:
        s->ctrl = v;
        break;
    case R_CMD:
        s->cmd = v;
        hpn_i2c_start(s);
        break;
    case R_STATUS:
        s->status &= ~v;
        hpn_i2c_update(s);
        break;
    case R_IEN:
        s->ien = v;
        hpn_i2c_update(s);
        break;
    case R_CLKDIV:
        s->clkdiv = v;
        break;
    case R_DATA2:
        s->data2 = v;
        break;
    case R_80:
        s->reg80 = v;
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "hp-neptune-i2c: write 0x%08x to offset 0x%"
                      HWADDR_PRIx "\n", v, off);
        break;
    }
}

static const MemoryRegionOps hpn_i2c_ops = {
    .read = hpn_i2c_read,
    .write = hpn_i2c_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_i2c_reset(DeviceState *dev)
{
    HPNeptuneI2CState *s = HP_NEPTUNE_I2C(dev);

    timer_del(s->timer);
    s->busy = false;
    s->pend_status = 0;
    s->ctrl = 0;
    s->cmd = 0;
    s->status = ST_DONE;
    s->ien = 0;
    s->clkdiv = 0;
    s->data2 = 0;
    s->reg80 = 0;
    hpn_i2c_update(s);
}

static void hpn_i2c_init(Object *obj)
{
    HPNeptuneI2CState *s = HP_NEPTUNE_I2C(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_i2c_ops, s,
                          TYPE_HP_NEPTUNE_I2C, HPN_I2C_MMIO_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);
    s->bus = i2c_init_bus(DEVICE(obj), "i2c");
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_i2c_done, s);
}

static const VMStateDescription vmstate_hpn_i2c = {
    .name = TYPE_HP_NEPTUNE_I2C,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(ctrl, HPNeptuneI2CState),
        VMSTATE_UINT32(cmd, HPNeptuneI2CState),
        VMSTATE_UINT32(status, HPNeptuneI2CState),
        VMSTATE_UINT32(ien, HPNeptuneI2CState),
        VMSTATE_UINT32(clkdiv, HPNeptuneI2CState),
        VMSTATE_UINT32(data2, HPNeptuneI2CState),
        VMSTATE_UINT32(reg80, HPNeptuneI2CState),
        VMSTATE_BOOL(busy, HPNeptuneI2CState),
        VMSTATE_UINT32(pend_status, HPNeptuneI2CState),
        VMSTATE_TIMER_PTR(timer, HPNeptuneI2CState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property hpn_i2c_properties[] = {
    DEFINE_PROP_UINT32("xfer-ns", HPNeptuneI2CState, xfer_ns, 0),
};

static void hpn_i2c_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->vmsd = &vmstate_hpn_i2c;
    device_class_set_legacy_reset(dc, hpn_i2c_reset);
    device_class_set_props(dc, hpn_i2c_properties);
    dc->desc = "HP neptune I2C controller";
}

/* ------------------------------------------------------------------ */
/* 24-series EEPROM                                                    */

enum {
    EE_IDLE,        /* no transfer */
    EE_ADDR_HI,     /* next written byte: address bits 15:8 */
    EE_ADDR_LO,     /* next written byte: address bits 7:0 */
    EE_DATA,        /* written bytes are data */
    EE_READ,        /* master reads */
};

static void hpn_ee_flush(HPNeptuneEEPROMState *s, uint32_t lo, uint32_t hi)
{
    if (s->fd < 0 || hi <= lo) {
        return;
    }
    if (pwrite(s->fd, s->mem + lo, hi - lo, lo) != (ssize_t)(hi - lo)) {
        warn_report("hp-neptune-eeprom: write to '%s' failed: %s",
                    s->image, strerror(errno));
    }
}

static int hpn_ee_event(I2CSlave *i2c, enum i2c_event event)
{
    HPNeptuneEEPROMState *s = HP_NEPTUNE_EEPROM(i2c);

    switch (event) {
    case I2C_START_SEND:
        s->phase = EE_ADDR_HI;
        break;
    case I2C_START_RECV:
        s->phase = EE_READ;
        break;
    case I2C_FINISH:
        if (s->dirty_hi) {
            trace_hpn_eeprom_commit(s->dirty_lo, s->dirty_hi);
            hpn_ee_flush(s, s->dirty_lo, s->dirty_hi);
        }
        s->dirty_lo = s->dirty_hi = 0;
        s->phase = EE_IDLE;
        break;
    default:
        break;
    }
    return 0;
}

static int hpn_ee_send(I2CSlave *i2c, uint8_t data)
{
    HPNeptuneEEPROMState *s = HP_NEPTUNE_EEPROM(i2c);
    uint32_t page;

    switch (s->phase) {
    case EE_ADDR_HI:
        s->addr_hi = data;
        s->phase = EE_ADDR_LO;
        break;
    case EE_ADDR_LO:
        s->ptr = ((s->addr_hi << 8) | data) & (s->size - 1);
        s->phase = EE_DATA;
        break;
    case EE_DATA:
        trace_hpn_eeprom_write(s->ptr, data);
        s->mem[s->ptr] = data;
        page = s->ptr & ~(s->page_size - 1);
        if (!s->dirty_hi) {
            s->dirty_lo = page;
            s->dirty_hi = page + s->page_size;
        } else {
            s->dirty_lo = MIN(s->dirty_lo, page);
            s->dirty_hi = MAX(s->dirty_hi, page + s->page_size);
        }
        /* page write: the address counter wraps inside the page */
        s->ptr = page | ((s->ptr + 1) & (s->page_size - 1));
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-eeprom: byte 0x%02x "
                      "written outside a write transfer\n", data);
        return 1;
    }
    return 0;
}

static uint8_t hpn_ee_recv(I2CSlave *i2c)
{
    HPNeptuneEEPROMState *s = HP_NEPTUNE_EEPROM(i2c);
    uint8_t v = s->mem[s->ptr];

    trace_hpn_eeprom_read(s->ptr, v);
    s->ptr = (s->ptr + 1) & (s->size - 1);
    return v;
}

static void hpn_ee_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneEEPROMState *s = HP_NEPTUNE_EEPROM(dev);

    s->fd = -1;
    if (!is_power_of_2(s->size) || s->size < 256 || s->size > 64 * KiB) {
        error_setg(errp, "hp-neptune-eeprom: size must be a power of two "
                   "between 256 and 65536");
        return;
    }
    if (!is_power_of_2(s->page_size) || s->page_size > s->size) {
        error_setg(errp, "hp-neptune-eeprom: bad page-size");
        return;
    }
    s->mem = g_malloc(s->size);
    memset(s->mem, 0xff, s->size);

    if (s->image && *s->image) {
        g_autofree char *data = NULL;
        g_autoptr(GError) gerr = NULL;
        gsize len;

        if (!g_file_get_contents(s->image, &data, &len, &gerr)) {
            error_setg(errp, "hp-neptune-eeprom: cannot read '%s': %s",
                       s->image, gerr->message);
            return;
        }
        if (len > s->size) {
            error_setg(errp, "hp-neptune-eeprom: '%s' is %zu bytes, "
                       "more than size %u", s->image, (size_t)len, s->size);
            return;
        }
        memcpy(s->mem, data, len);
        if (s->persist) {
            s->fd = qemu_open(s->image, O_RDWR | O_BINARY, errp);
            if (s->fd < 0) {
                return;
            }
        }
    } else if (s->persist) {
        error_setg(errp, "hp-neptune-eeprom: persist needs an image file");
        return;
    }
}

static void hpn_ee_unrealize(DeviceState *dev)
{
    HPNeptuneEEPROMState *s = HP_NEPTUNE_EEPROM(dev);

    if (s->fd >= 0) {
        qemu_close(s->fd);
        s->fd = -1;
    }
    g_free(s->mem);
    s->mem = NULL;
}

static void hpn_ee_reset(DeviceState *dev)
{
    HPNeptuneEEPROMState *s = HP_NEPTUNE_EEPROM(dev);

    /* content survives reset; only the transfer state goes */
    s->phase = EE_IDLE;
    s->dirty_lo = s->dirty_hi = 0;
}

static int hpn_ee_post_load(void *opaque, int version_id)
{
    HPNeptuneEEPROMState *s = opaque;

    if (s->ptr >= s->size || s->phase > EE_READ ||
        s->dirty_hi > s->size || s->dirty_lo > s->dirty_hi) {
        return -EINVAL;
    }
    /* the image file follows the restored content */
    hpn_ee_flush(s, 0, s->size);
    return 0;
}

static const VMStateDescription vmstate_hpn_ee = {
    .name = TYPE_HP_NEPTUNE_EEPROM,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = hpn_ee_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_I2C_SLAVE(parent_obj, HPNeptuneEEPROMState),
        VMSTATE_UINT32_EQUAL(size, HPNeptuneEEPROMState),
        VMSTATE_UINT32(ptr, HPNeptuneEEPROMState),
        VMSTATE_UINT8(phase, HPNeptuneEEPROMState),
        VMSTATE_UINT8(addr_hi, HPNeptuneEEPROMState),
        VMSTATE_UINT32(dirty_lo, HPNeptuneEEPROMState),
        VMSTATE_UINT32(dirty_hi, HPNeptuneEEPROMState),
        VMSTATE_VBUFFER_UINT32(mem, HPNeptuneEEPROMState, 1, NULL, size),
        VMSTATE_END_OF_LIST()
    }
};

static const Property hpn_ee_properties[] = {
    DEFINE_PROP_UINT32("size", HPNeptuneEEPROMState, size, 16 * KiB),
    DEFINE_PROP_UINT32("page-size", HPNeptuneEEPROMState, page_size, 64),
    DEFINE_PROP_STRING("image", HPNeptuneEEPROMState, image),
    DEFINE_PROP_BOOL("persist", HPNeptuneEEPROMState, persist, false),
};

static void hpn_ee_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    I2CSlaveClass *k = I2C_SLAVE_CLASS(klass);

    dc->realize = hpn_ee_realize;
    dc->unrealize = hpn_ee_unrealize;
    dc->vmsd = &vmstate_hpn_ee;
    device_class_set_legacy_reset(dc, hpn_ee_reset);
    device_class_set_props(dc, hpn_ee_properties);
    dc->desc = "24-series I2C EEPROM, 16-bit addressing (HP neptune)";
    k->event = hpn_ee_event;
    k->send = hpn_ee_send;
    k->recv = hpn_ee_recv;
}

static const TypeInfo hpn_i2c_types[] = {
    {
        .name = TYPE_HP_NEPTUNE_I2C,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(HPNeptuneI2CState),
        .instance_init = hpn_i2c_init,
        .class_init = hpn_i2c_class_init,
    },
    {
        .name = TYPE_HP_NEPTUNE_EEPROM,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(HPNeptuneEEPROMState),
        .class_init = hpn_ee_class_init,
    },
};

DEFINE_TYPES(hpn_i2c_types)
