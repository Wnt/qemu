/*
 * IBM PC/XT Fixed Disk Adapter (Xebec S1410 controller)
 *
 * The hard disk controller of the IBM PC XT (5160) and of the fixed disk
 * expansion unit of the IBM PC (5150). Systems of that time, such as
 * PC/IX and XENIX 86, drive it themselves and do not know the AT's
 * WD1003 (IDE) registers.
 *
 * Ports, at iobase (0x320):
 *   +0  read: data, write: data
 *   +1  read: status, write: controller reset
 *   +2  read: drive type jumpers, write: select (start a command)
 *   +3  write: DMA and interrupt enable
 *
 * A command is a 6-byte block: opcode, drive << 5 | head, cylinder bits
 * 8-9 << 6 | sector, cylinder bits 0-7, block count, control. Sectors
 * count from 0. Data moves on DMA channel 3 or through the data port.
 * The command ends with a completion byte: drive << 5, and 0x02 on error.
 *
 * The jumpers give each drive one of four types (cylinders/heads, 17
 * sectors a track): 306/4 (10 MB), 612/4, 615/4, 306/8. The IBM BIOS
 * (62X0822) uses them; give it with -option-rom.
 *
 * This code is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published
 * by the Free Software Foundation; either version 2 of the License,
 * or (at your option) any later version.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/isa/isa.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "migration/vmstate.h"
#include "system/block-backend.h"
#include "qom/object.h"

#define TYPE_XT_HDC "xt-hdc"
OBJECT_DECLARE_SIMPLE_TYPE(XtHdcState, XT_HDC)

#define XT_SECS         17
#define XT_SECTOR       512
#define XT_DRIVES       2

/* status register */
#define ST_REQ          0x01    /* the controller waits for the host */
#define ST_IO           0x02    /* data goes to the host */
#define ST_CD           0x04    /* command or status, not data */
#define ST_BSY          0x08    /* a command runs */
#define ST_DRQ          0x10    /* the controller asks for DMA */
#define ST_IRQ          0x20    /* an interrupt is pending */

/* DMA and interrupt enable register */
#define EN_DMA          0x01
#define EN_IRQ          0x02

/* commands */
#define CMD_TEST_READY  0x00
#define CMD_RECAL       0x01
#define CMD_SENSE       0x03
#define CMD_FMT_DRIVE   0x04
#define CMD_VERIFY      0x05
#define CMD_FMT_TRACK   0x06
#define CMD_FMT_BAD     0x07
#define CMD_READ        0x08
#define CMD_WRITE       0x0a
#define CMD_SEEK        0x0b
#define CMD_INIT_DRIVE  0x0c
#define CMD_ECC_BURST   0x0d
#define CMD_READ_BUF    0x0e
#define CMD_WRITE_BUF   0x0f
#define CMD_RAM_DIAG    0xe0
#define CMD_DRIVE_DIAG  0xe3
#define CMD_CTRL_DIAG   0xe4
#define CMD_READ_LONG   0xe5
#define CMD_WRITE_LONG  0xe6

/* error codes for SENSE */
#define ERR_NONE        0x00
#define ERR_NOT_READY   0x04
#define ERR_UNC_DATA    0x11
#define ERR_NO_SECTOR   0x14
#define ERR_SEEK        0x15
#define ERR_BAD_CMD     0x20
#define ERR_BAD_ADDR    0x21

enum {
    XS_IDLE,
    XS_COMMAND,     /* the host writes the command block */
    XS_EXEC,        /* the timer runs the next step */
    XS_DATA_IN,     /* the host reads buf */
    XS_DATA_OUT,    /* the host writes buf */
    XS_STATUS,      /* the host reads the completion byte */
};

static const struct {
    uint16_t cyls;
    uint8_t heads;
} xt_types[4] = {
    { 306, 4 }, { 612, 4 }, { 615, 4 }, { 306, 8 },
};

typedef struct XtHdcDrive {
    BlockBackend *blk;
    uint8_t type;
    uint16_t cyls;          /* as INITIALIZE DRIVE set it */
    uint8_t heads;
    uint16_t cur_cyl;
} XtHdcDrive;

struct XtHdcState {
    ISADevice parent_obj;

    uint32_t iobase;
    uint32_t isairq;
    uint32_t isadma;
    uint32_t delay_us;
    uint8_t type_prop[XT_DRIVES];

    MemoryRegion io;
    qemu_irq irq;
    IsaDma *dma;
    QEMUTimer *timer;
    XtHdcDrive drive[XT_DRIVES];

    uint8_t status;
    uint8_t enable;
    uint8_t switches;
    uint32_t state;
    uint8_t cmd[6];
    uint32_t cmd_pos;
    uint8_t buf[XT_SECTOR + 4];
    uint32_t buf_pos;
    uint32_t buf_len;
    uint8_t completion;
    uint8_t error;
    uint8_t addr_valid;
    uint8_t unit;
    uint8_t head;
    uint8_t sector;
    uint8_t count;
    uint16_t cyl;
    uint32_t step;          /* where a command goes on when the timer fires */
};

enum {
    STEP_START,
    STEP_SECTOR_DONE,       /* a sector went to or came from the host */
    STEP_DONE,
};

static void xt_hdc_update_irq(XtHdcState *s)
{
    qemu_set_irq(s->irq, (s->status & ST_IRQ) && (s->enable & EN_IRQ));
}

static bool xt_hdc_dma_on(XtHdcState *s)
{
    return s->dma && (s->enable & EN_DMA);
}

static void xt_hdc_dreq(XtHdcState *s, bool on)
{
    IsaDmaClass *k;

    if (!s->dma) {
        return;
    }
    k = ISADMA_GET_CLASS(s->dma);
    if (on) {
        k->hold_DREQ(s->dma, s->isadma);
    } else {
        k->release_DREQ(s->dma, s->isadma);
    }
}

static void xt_hdc_later(XtHdcState *s, uint32_t step)
{
    s->state = XS_EXEC;
    s->step = step;
    s->status = ST_BSY;
    timer_mod(s->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              (int64_t)s->delay_us * SCALE_US);
}

static void xt_hdc_complete(XtHdcState *s)
{
    xt_hdc_dreq(s, false);
    s->completion = (s->unit << 5) | (s->error ? 0x02 : 0);
    s->state = XS_STATUS;
    s->status = ST_BSY | ST_CD | ST_IO | ST_REQ;
    if (s->enable & EN_IRQ) {
        s->status |= ST_IRQ;
    }
    xt_hdc_update_irq(s);
}

static void xt_hdc_fail(XtHdcState *s, uint8_t err)
{
    s->error = err;
    xt_hdc_complete(s);
}

static XtHdcDrive *xt_hdc_cur(XtHdcState *s)
{
    return s->unit < XT_DRIVES && s->drive[s->unit].blk ?
           &s->drive[s->unit] : NULL;
}

/* Decode the address of the command block. */
static void xt_hdc_decode(XtHdcState *s)
{
    s->unit = (s->cmd[1] >> 5) & 1;
    s->head = s->cmd[1] & 0x1f;
    s->sector = s->cmd[2] & 0x3f;
    s->cyl = s->cmd[3] | ((s->cmd[2] & 0xc0) << 2);
    s->count = s->cmd[4];
    s->addr_valid = 0x80;
}

/* The image offset of the current sector, or -1 past the end. */
static int64_t xt_hdc_offset(XtHdcState *s, XtHdcDrive *d)
{
    if (s->cyl >= d->cyls || s->head >= d->heads || s->sector >= XT_SECS) {
        return -1;
    }
    return (((int64_t)s->cyl * d->heads + s->head) * XT_SECS + s->sector) *
           XT_SECTOR;
}

static void xt_hdc_next_sector(XtHdcState *s, XtHdcDrive *d)
{
    if (++s->sector < XT_SECS) {
        return;
    }
    s->sector = 0;
    if (++s->head < d->heads) {
        return;
    }
    s->head = 0;
    s->cyl++;
    d->cur_cyl = s->cyl;
}

/* Set up the transfer of buf to or from the host. */
static void xt_hdc_data(XtHdcState *s, bool to_host, uint32_t len, bool dma,
                        uint32_t step)
{
    /* DMA may run at once, inside hold_DREQ: set everything first */
    s->step = step;
    s->buf_pos = 0;
    s->buf_len = len;
    s->state = to_host ? XS_DATA_IN : XS_DATA_OUT;
    s->status = ST_BSY | ST_REQ | (to_host ? ST_IO : 0);
    if (dma && xt_hdc_dma_on(s)) {
        s->status |= ST_DRQ;
        xt_hdc_dreq(s, true);
    }
}

static bool xt_hdc_read_sector(XtHdcState *s, XtHdcDrive *d)
{
    int64_t off = xt_hdc_offset(s, d);

    if (off < 0) {
        s->error = ERR_NO_SECTOR;
        return false;
    }
    if (blk_pread(d->blk, off, XT_SECTOR, s->buf, 0) < 0) {
        s->error = ERR_UNC_DATA;
        return false;
    }
    return true;
}

static bool xt_hdc_write_sector(XtHdcState *s, XtHdcDrive *d)
{
    int64_t off = xt_hdc_offset(s, d);

    if (off < 0) {
        s->error = ERR_NO_SECTOR;
        return false;
    }
    if (blk_pwrite(d->blk, off, XT_SECTOR, s->buf, 0) < 0) {
        s->error = ERR_UNC_DATA;
        return false;
    }
    return true;
}

/* Fill sectors with zeros, from the current address on. */
static bool xt_hdc_zero(XtHdcState *s, XtHdcDrive *d, int64_t nsec)
{
    int64_t off = xt_hdc_offset(s, d);
    int64_t len = blk_getlength(d->blk);

    if (off < 0 || len < 0) {
        s->error = ERR_NO_SECTOR;
        return false;
    }
    nsec = MIN(nsec, (len - off) / XT_SECTOR);
    if (nsec > 0 &&
        blk_pwrite_zeroes(d->blk, off, nsec * XT_SECTOR, 0) < 0) {
        s->error = ERR_UNC_DATA;
        return false;
    }
    return true;
}

static void xt_hdc_start(XtHdcState *s)
{
    XtHdcDrive *d;
    uint8_t op = s->cmd[0];

    if (op != CMD_SENSE) {
        s->error = ERR_NONE;
        s->addr_valid = 0;
    }
    s->unit = (s->cmd[1] >> 5) & 1;
    d = xt_hdc_cur(s);

    switch (op) {
    case CMD_SENSE:
        s->buf[0] = s->addr_valid | s->error;
        s->buf[1] = (s->unit << 5) | s->head;
        s->buf[2] = ((s->cyl >> 2) & 0xc0) | s->sector;
        s->buf[3] = s->cyl & 0xff;
        s->error = ERR_NONE;
        xt_hdc_data(s, true, 4, false, STEP_DONE);
        return;
    case CMD_INIT_DRIVE:
        xt_hdc_data(s, false, 8, false, STEP_DONE);
        return;
    case CMD_ECC_BURST:
        s->buf[0] = 0;
        xt_hdc_data(s, true, 1, false, STEP_DONE);
        return;
    case CMD_READ_BUF:
        xt_hdc_data(s, true, XT_SECTOR, true, STEP_DONE);
        return;
    case CMD_WRITE_BUF:
        xt_hdc_data(s, false, XT_SECTOR, true, STEP_DONE);
        return;
    case CMD_RAM_DIAG:
    case CMD_CTRL_DIAG:
        xt_hdc_complete(s);
        return;
    }

    if (!d) {
        xt_hdc_fail(s, ERR_NOT_READY);
        return;
    }

    switch (op) {
    case CMD_TEST_READY:
    case CMD_DRIVE_DIAG:
        xt_hdc_complete(s);
        break;
    case CMD_RECAL:
        d->cur_cyl = 0;
        s->cyl = 0;
        xt_hdc_complete(s);
        break;
    case CMD_SEEK:
        xt_hdc_decode(s);
        if (s->cyl >= d->cyls) {
            xt_hdc_fail(s, ERR_SEEK);
            break;
        }
        d->cur_cyl = s->cyl;
        xt_hdc_complete(s);
        break;
    case CMD_VERIFY:
        xt_hdc_decode(s);
        d->cur_cyl = s->cyl;
        do {
            if (xt_hdc_offset(s, d) < 0) {
                xt_hdc_fail(s, ERR_NO_SECTOR);
                return;
            }
            xt_hdc_next_sector(s, d);
        } while (--s->count);
        xt_hdc_complete(s);
        break;
    case CMD_FMT_DRIVE:
        xt_hdc_decode(s);
        s->sector = 0;
        if (!xt_hdc_zero(s, d, INT64_MAX)) {
            xt_hdc_complete(s);
            break;
        }
        xt_hdc_complete(s);
        break;
    case CMD_FMT_TRACK:
    case CMD_FMT_BAD:
        xt_hdc_decode(s);
        s->sector = 0;
        xt_hdc_zero(s, d, XT_SECS);
        xt_hdc_complete(s);
        break;
    case CMD_READ:
    case CMD_READ_LONG:
        xt_hdc_decode(s);
        d->cur_cyl = s->cyl;
        if (!xt_hdc_read_sector(s, d)) {
            xt_hdc_complete(s);
            break;
        }
        if (op == CMD_READ_LONG) {
            memset(s->buf + XT_SECTOR, 0, 4);
        }
        xt_hdc_data(s, true, XT_SECTOR + (op == CMD_READ_LONG ? 4 : 0),
                    true, STEP_SECTOR_DONE);
        break;
    case CMD_WRITE:
    case CMD_WRITE_LONG:
        xt_hdc_decode(s);
        d->cur_cyl = s->cyl;
        if (xt_hdc_offset(s, d) < 0) {
            xt_hdc_fail(s, ERR_NO_SECTOR);
            break;
        }
        xt_hdc_data(s, false, XT_SECTOR + (op == CMD_WRITE_LONG ? 4 : 0),
                    true, STEP_SECTOR_DONE);
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "xt-hdc: command 0x%02x\n", op);
        xt_hdc_fail(s, ERR_BAD_CMD);
        break;
    }
}

/* buf went to or came from the host: go on with the command. */
static void xt_hdc_data_done(XtHdcState *s)
{
    XtHdcDrive *d = xt_hdc_cur(s);
    uint8_t op = s->cmd[0];

    xt_hdc_dreq(s, false);

    if (s->step == STEP_DONE) {
        if (op == CMD_INIT_DRIVE && d) {
            d->cyls = (s->buf[0] << 8) | s->buf[1];
            d->heads = s->buf[2];
        }
        xt_hdc_later(s, STEP_DONE);
        return;
    }

    if (op == CMD_WRITE || op == CMD_WRITE_LONG) {
        if (!d || !xt_hdc_write_sector(s, d)) {
            xt_hdc_complete(s);
            return;
        }
    }
    if (--s->count == 0 || !d) {
        xt_hdc_later(s, STEP_DONE);
        return;
    }
    xt_hdc_next_sector(s, d);
    xt_hdc_later(s, STEP_SECTOR_DONE);
}

static void xt_hdc_timer(void *opaque)
{
    XtHdcState *s = opaque;
    XtHdcDrive *d = xt_hdc_cur(s);
    uint8_t op = s->cmd[0];

    if (s->state != XS_EXEC) {
        return;
    }
    switch (s->step) {
    case STEP_START:
        xt_hdc_start(s);
        break;
    case STEP_SECTOR_DONE:
        /* the next sector of a read or write */
        if (!d) {
            xt_hdc_fail(s, ERR_NOT_READY);
        } else if (op == CMD_READ || op == CMD_READ_LONG) {
            if (!xt_hdc_read_sector(s, d)) {
                xt_hdc_complete(s);
            } else {
                xt_hdc_data(s, true, XT_SECTOR, true, STEP_SECTOR_DONE);
            }
        } else if (xt_hdc_offset(s, d) < 0) {
            xt_hdc_fail(s, ERR_NO_SECTOR);
        } else {
            xt_hdc_data(s, false, XT_SECTOR, true, STEP_SECTOR_DONE);
        }
        break;
    default:
        xt_hdc_complete(s);
        break;
    }
}

static int xt_hdc_dma_transfer(void *opaque, int nchan, int pos, int len)
{
    XtHdcState *s = opaque;
    IsaDmaClass *k = ISADMA_GET_CLASS(s->dma);
    bool autoinit = k->has_autoinitialization(s->dma, nchan);
    int n;

    while (s->state == XS_DATA_IN || s->state == XS_DATA_OUT) {
        if (pos >= len) {
            /*
             * Terminal count. In autoinit mode the channel starts again:
             * PC/IX reads whole tracks into one 512-byte buffer that way.
             */
            if (!autoinit || len <= 0) {
                break;
            }
            pos = 0;
        }
        n = MIN(len - pos, (int)(s->buf_len - s->buf_pos));
        if (n <= 0) {
            break;
        }
        if (s->state == XS_DATA_IN) {
            k->write_memory(s->dma, nchan, s->buf + s->buf_pos, pos, n);
        } else {
            k->read_memory(s->dma, nchan, s->buf + s->buf_pos, pos, n);
        }
        s->buf_pos += n;
        pos += n;
        if (s->buf_pos == s->buf_len) {
            xt_hdc_data_done(s);
            break;
        }
    }
    return pos;
}

static void xt_hdc_reset_state(XtHdcState *s)
{
    timer_del(s->timer);
    xt_hdc_dreq(s, false);
    s->state = XS_IDLE;
    s->status = 0;
    s->buf_pos = s->buf_len = 0;
    s->cmd_pos = 0;
    xt_hdc_update_irq(s);
}

static uint64_t xt_hdc_read(void *opaque, hwaddr addr, unsigned size)
{
    XtHdcState *s = opaque;
    uint8_t val = 0xff;

    switch (addr) {
    case 0:
        s->status &= ~ST_IRQ;
        if (s->state == XS_STATUS) {
            val = s->completion;
            s->state = XS_IDLE;
            s->status = 0;
        } else if (s->state == XS_DATA_IN && s->buf_pos < s->buf_len) {
            val = s->buf[s->buf_pos++];
            if (s->buf_pos == s->buf_len) {
                xt_hdc_data_done(s);
            }
        }
        xt_hdc_update_irq(s);
        break;
    case 1:
        val = s->status;
        break;
    case 2:
        val = s->switches;
        break;
    }
    return val;
}

static void xt_hdc_write(void *opaque, hwaddr addr, uint64_t val,
                         unsigned size)
{
    XtHdcState *s = opaque;

    switch (addr) {
    case 0:
        if (s->state == XS_COMMAND) {
            s->cmd[s->cmd_pos++] = val;
            if (s->cmd_pos == sizeof(s->cmd)) {
                s->cmd_pos = 0;
                xt_hdc_later(s, STEP_START);
            }
        } else if (s->state == XS_DATA_OUT && s->buf_pos < s->buf_len) {
            s->buf[s->buf_pos++] = val;
            if (s->buf_pos == s->buf_len) {
                xt_hdc_data_done(s);
            }
        }
        break;
    case 1:
        xt_hdc_reset_state(s);
        break;
    case 2:
        timer_del(s->timer);
        xt_hdc_dreq(s, false);
        s->cmd_pos = 0;
        s->state = XS_COMMAND;
        s->status = ST_BSY | ST_CD | ST_REQ;
        xt_hdc_update_irq(s);
        break;
    case 3:
        s->enable = val & (EN_DMA | EN_IRQ);
        if (!(s->enable & EN_IRQ)) {
            s->status &= ~ST_IRQ;
        }
        if (!(s->enable & EN_DMA)) {
            xt_hdc_dreq(s, false);
        } else if ((s->status & ST_DRQ) &&
                   (s->state == XS_DATA_IN || s->state == XS_DATA_OUT)) {
            xt_hdc_dreq(s, true);
        }
        xt_hdc_update_irq(s);
        break;
    }
}

static const MemoryRegionOps xt_hdc_ops = {
    .read = xt_hdc_read,
    .write = xt_hdc_write,
    .impl = {
        .min_access_size = 1,
        .max_access_size = 1,
    },
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void xt_hdc_reset(DeviceState *dev)
{
    XtHdcState *s = XT_HDC(dev);
    int i;

    xt_hdc_reset_state(s);
    s->enable = 0;
    s->error = ERR_NONE;
    s->addr_valid = 0;
    for (i = 0; i < XT_DRIVES; i++) {
        XtHdcDrive *d = &s->drive[i];

        d->cyls = xt_types[d->type].cyls;
        d->heads = xt_types[d->type].heads;
        d->cur_cyl = 0;
    }
    xt_hdc_update_irq(s);
}

static void xt_hdc_realize(DeviceState *dev, Error **errp)
{
    ISADevice *isa = ISA_DEVICE(dev);
    XtHdcState *s = XT_HDC(dev);
    ISABus *bus = isa_bus_from_device(isa);
    int i;

    for (i = 0; i < XT_DRIVES; i++) {
        XtHdcDrive *d = &s->drive[i];
        uint8_t t = s->type_prop[i];

        if (d->blk) {
            int64_t len = blk_getlength(d->blk);
            int j;

            if (len < 0) {
                error_setg(errp, "xt-hdc: drive%d has no size", i);
                return;
            }
            if (t > 3) {
                /* the first type whose size the image has */
                t = 0;
                for (j = 0; j < 4; j++) {
                    if (len == (int64_t)xt_types[j].cyls *
                               xt_types[j].heads * XT_SECS * XT_SECTOR) {
                        t = j;
                        break;
                    }
                }
            }
            blk_set_perm(d->blk, BLK_PERM_CONSISTENT_READ | BLK_PERM_WRITE,
                         BLK_PERM_ALL, errp);
            if (*errp) {
                return;
            }
        } else if (t > 3) {
            t = 0;
        }
        d->type = t;
    }
    /* drive 0's type is on jumpers 1-2 (bits 2-3), drive 1's on 3-4 */
    s->switches = (s->drive[0].type << 2) | s->drive[1].type;

    memory_region_init_io(&s->io, OBJECT(s), &xt_hdc_ops, s, "xt-hdc", 4);
    isa_register_ioport(isa, &s->io, s->iobase);
    s->irq = isa_bus_get_irq(bus, s->isairq);
    s->dma = isa_bus_get_dma(bus, s->isadma);
    if (!s->dma) {
        error_setg(errp, "xt-hdc: the ISA bus has no DMA");
        return;
    }
    ISADMA_GET_CLASS(s->dma)->register_channel(s->dma, s->isadma,
                                               xt_hdc_dma_transfer, s);
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, xt_hdc_timer, s);
}

static const VMStateDescription vmstate_xt_hdc_drive = {
    .name = "xt-hdc/drive",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT16(cyls, XtHdcDrive),
        VMSTATE_UINT8(heads, XtHdcDrive),
        VMSTATE_UINT16(cur_cyl, XtHdcDrive),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_xt_hdc = {
    .name = "xt-hdc",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(status, XtHdcState),
        VMSTATE_UINT8(enable, XtHdcState),
        VMSTATE_UINT32(state, XtHdcState),
        VMSTATE_UINT8_ARRAY(cmd, XtHdcState, 6),
        VMSTATE_UINT32(cmd_pos, XtHdcState),
        VMSTATE_UINT8_ARRAY(buf, XtHdcState, XT_SECTOR + 4),
        VMSTATE_UINT32(buf_pos, XtHdcState),
        VMSTATE_UINT32(buf_len, XtHdcState),
        VMSTATE_UINT8(completion, XtHdcState),
        VMSTATE_UINT8(error, XtHdcState),
        VMSTATE_UINT8(addr_valid, XtHdcState),
        VMSTATE_UINT8(unit, XtHdcState),
        VMSTATE_UINT8(head, XtHdcState),
        VMSTATE_UINT8(sector, XtHdcState),
        VMSTATE_UINT8(count, XtHdcState),
        VMSTATE_UINT16(cyl, XtHdcState),
        VMSTATE_UINT32(step, XtHdcState),
        VMSTATE_STRUCT_ARRAY(drive, XtHdcState, XT_DRIVES, 1,
                             vmstate_xt_hdc_drive, XtHdcDrive),
        VMSTATE_TIMER_PTR(timer, XtHdcState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property xt_hdc_properties[] = {
    DEFINE_PROP_UINT32("iobase", XtHdcState, iobase, 0x320),
    DEFINE_PROP_UINT32("irq", XtHdcState, isairq, 5),
    DEFINE_PROP_UINT32("dma", XtHdcState, isadma, 3),
    DEFINE_PROP_UINT32("delay-us", XtHdcState, delay_us, 100),
    DEFINE_PROP_DRIVE("drive0", XtHdcState, drive[0].blk),
    DEFINE_PROP_DRIVE("drive1", XtHdcState, drive[1].blk),
    /* 0-3 as on the jumpers; the default picks it from the image size */
    DEFINE_PROP_UINT8("type0", XtHdcState, type_prop[0], 0xff),
    DEFINE_PROP_UINT8("type1", XtHdcState, type_prop[1], 0xff),
};

static void xt_hdc_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = xt_hdc_realize;
    device_class_set_legacy_reset(dc, xt_hdc_reset);
    dc->vmsd = &vmstate_xt_hdc;
    dc->desc = "IBM PC/XT fixed disk adapter (Xebec)";
    device_class_set_props(dc, xt_hdc_properties);
    set_bit(DEVICE_CATEGORY_STORAGE, dc->categories);
}

static const TypeInfo xt_hdc_info = {
    .name = TYPE_XT_HDC,
    .parent = TYPE_ISA_DEVICE,
    .instance_size = sizeof(XtHdcState),
    .class_init = xt_hdc_class_init,
};

static void xt_hdc_register_types(void)
{
    type_register_static(&xt_hdc_info);
}

type_init(xt_hdc_register_types)
