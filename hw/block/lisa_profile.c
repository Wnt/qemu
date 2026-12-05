/*
 * Apple ProFile hard disk, on a Lisa parallel port
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The ProFile talks over 8 data lines with CMD, BSY, R/W and PSTRB, as the
 * Lisa boot ROM's PROREAD and the Lisa OS's PROFASM drive it:
 *
 * - The Lisa lowers CMD.  The drive puts a reply on the bus and lowers
 *   BSY: $01 when idle (send a command), then $02 for a read, $03 for a
 *   write, $04 for a write with verify, $06 when the data to write is in.
 * - The Lisa answers $55 on the bus and raises CMD.  The drive does what
 *   the reply said, staying busy for a while, then raises BSY.  Any other
 *   answer sends it back to idle.
 * - Bytes then move one per PSTRB pulse: the 6 bytes of the command
 *   (type 0 read, 1 write, 2 write with verify; the block number, 3
 *   bytes; the retry count; the sparing threshold), the 532 bytes of a
 *   block to write, or 4 status bytes and the block read: 20 tag bytes
 *   then 512 data bytes.
 * - Block $FFFFFF holds the drive's description and spare table.
 *
 * BSY changes on timers, never at once: operating systems (UniPlus and
 * XENIX among them) take its rising edge as an interrupt through CA1.
 *
 * The image is raw 532-byte blocks, tags first, or a DiskCopy 4.2 file
 * with 20-byte tags (as LisaEm makes them).  A 5 MB ProFile has 9728
 * blocks, a 10 MB one 19456.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qemu/bswap.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/block/lisa_profile.h"
#include "system/block-backend.h"
#include "migration/vmstate.h"
#include "trace.h"

#define DC42_HEADER     0x54

#define REPLY_NS        (20 * SCALE_US)     /* CMD to BSY low */
#define HANDSHAKE_NS    (50 * SCALE_US)     /* $55 to BSY high */
#define SEEK_NS         (1 * SCALE_MS)      /* $55 to a read or write done */

enum {
    P_IDLE,
    P_REPLY,        /* reply on the bus, BSY low, waiting for CMD to rise */
    P_COMMAND,      /* taking the command bytes */
    P_RECEIVE,      /* taking a block to write */
    P_SEND,         /* giving status and data */
    P_WAIT,         /* busy, then next_state */
};

static void profile_set_busy(LisaProfileState *s, bool busy)
{
    if (s->busy != busy) {
        s->busy = busy;
        trace_lisa_profile_bsy(busy);
        qemu_set_irq(s->bsy, !busy);
    }
}

/* -------- the image -------- */

static int64_t profile_tag_offset(LisaProfileState *s, uint32_t block)
{
    if (s->dc42) {
        return DC42_HEADER + (int64_t)s->blocks * 512 + block * PROFILE_TAG;
    }
    return (int64_t)block * PROFILE_BLOCK;
}

static int64_t profile_data_offset(LisaProfileState *s, uint32_t block)
{
    if (s->dc42) {
        return DC42_HEADER + (int64_t)block * 512;
    }
    return (int64_t)block * PROFILE_BLOCK + PROFILE_TAG;
}

/* The description of the drive, in block $FFFFFF */
static void profile_spare_table(LisaProfileState *s, uint8_t *b)
{
    memset(b, 0, PROFILE_BLOCK);
    b += PROFILE_TAG;
    memcpy(b, "PROFILE      ", 13);
    b[15] = s->blocks > 9728 ? 0x10 : 0x00;     /* 10 MB or 5 MB */
    b[16] = 0x03;                               /* firmware revision */
    b[17] = 0x98;
    b[18] = s->blocks >> 16;
    b[19] = s->blocks >> 8;
    b[20] = s->blocks;
    b[21] = PROFILE_BLOCK >> 8;
    b[22] = PROFILE_BLOCK & 0xff;
    b[23] = 0x20;                               /* spare blocks */
    b[24] = 0;                                  /* spares used */
    b[25] = 0;                                  /* bad blocks */
    memset(b + 26, 0xff, 6);                    /* empty lists */
}

static uint32_t profile_block(LisaProfileState *s)
{
    return (s->command[1] << 16) | (s->command[2] << 8) | s->command[3];
}

static void profile_read(LisaProfileState *s)
{
    uint32_t block = profile_block(s);
    uint8_t *b = s->buf + 4;

    memset(s->buf, 0, 4);
    trace_lisa_profile_read(block);
    if (block == 0xffffff) {
        profile_spare_table(s, b);
    } else if (block >= s->blocks ||
               blk_pread(s->blk, profile_tag_offset(s, block), PROFILE_TAG,
                         b, 0) < 0 ||
               blk_pread(s->blk, profile_data_offset(s, block), 512,
                         b + PROFILE_TAG, 0) < 0) {
        memset(b, 0, PROFILE_BLOCK);
        s->buf[0] = 0x04;       /* unrecoverable read error */
    }
    s->pos = 0;
    s->len = 4 + PROFILE_BLOCK;
}

static void profile_write(LisaProfileState *s)
{
    uint32_t block = profile_block(s);
    uint8_t *b = s->buf + 4;

    trace_lisa_profile_write(block);
    if (block >= s->blocks || !blk_is_writable(s->blk) ||
        blk_pwrite(s->blk, profile_tag_offset(s, block), PROFILE_TAG,
                   b, 0) < 0 ||
        blk_pwrite(s->blk, profile_data_offset(s, block), 512,
                   b + PROFILE_TAG, 0) < 0) {
        memset(s->buf, 0, 4);
        s->buf[0] = 0x04;
    } else {
        memset(s->buf, 0, 4);
    }
    s->pos = 0;
    s->len = 4;
}

/* -------- the handshake -------- */

static void profile_timer(void *opaque)
{
    LisaProfileState *s = opaque;

    if (s->state == P_IDLE && s->cmd) {
        /* CMD went low: reply */
        s->state = P_REPLY;
        profile_set_busy(s, true);
    } else if (s->state == P_WAIT) {
        s->state = s->next_state;
        profile_set_busy(s, false);
    }
}

/* What the drive replies when CMD goes low in each state */
static uint8_t profile_reply_for(LisaProfileState *s, int state)
{
    switch (state) {
    case P_COMMAND:
        switch (s->command[0]) {
        case 1:
            return 0x03;
        case 2:
            return 0x04;
        default:
            return 0x02;
        }
    case P_RECEIVE:
        return 0x06;
    default:
        return 0x01;
    }
}

void lisa_profile_control(LisaProfileState *s, bool cmd_low, bool lisa_reads,
                          uint8_t bus)
{
    bool was = s->cmd;

    s->lisa_reads = lisa_reads;
    s->cmd = cmd_low;
    if (cmd_low && !was) {
        if (s->state == P_WAIT) {
            return;
        }
        s->reply = profile_reply_for(s, s->state);
        trace_lisa_profile_reply(s->reply);
        s->next_state = s->state;
        s->state = P_IDLE;
        timer_mod(s->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + REPLY_NS);
    } else if (!cmd_low && was && s->state == P_REPLY) {
        int64_t delay = HANDSHAKE_NS;

        trace_lisa_profile_answer(bus);
        if (bus != 0x55) {
            s->next_state = P_IDLE;
        } else {
            switch (s->reply) {
            case 0x01:
                s->ncommand = 0;
                memset(s->command, 0, sizeof(s->command));
                s->next_state = P_COMMAND;
                break;
            case 0x02:
                profile_read(s);
                s->next_state = P_SEND;
                delay = SEEK_NS;
                break;
            case 0x03:
            case 0x04:
                s->pos = 0;
                s->len = PROFILE_BLOCK;
                s->next_state = P_RECEIVE;
                break;
            case 0x06:
                profile_write(s);
                s->next_state = P_SEND;
                delay = SEEK_NS;
                break;
            }
        }
        s->state = P_WAIT;
        timer_mod(s->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + delay);
    } else if (!cmd_low && was && s->state == P_IDLE) {
        /* CMD came and went before the drive replied */
        timer_del(s->timer);
        s->state = s->next_state;
    }
}

void lisa_profile_strobe(LisaProfileState *s, uint8_t bus)
{
    switch (s->state) {
    case P_COMMAND:
        if (s->ncommand < 6) {
            s->command[s->ncommand++] = bus;
        }
        break;
    case P_RECEIVE:
        if (s->pos < s->len) {
            s->buf[4 + s->pos++] = bus;
        }
        break;
    case P_SEND:
        if (s->pos < s->len) {
            s->pos++;
        }
        break;
    }
}

int lisa_profile_data(LisaProfileState *s)
{
    if (s->state == P_REPLY) {
        return s->reply;
    }
    if (s->state == P_SEND && s->lisa_reads) {
        return s->pos < s->len ? s->buf[s->pos] : 0;
    }
    return -1;
}

bool lisa_profile_busy(LisaProfileState *s)
{
    return s->busy;
}

void lisa_profile_reset(LisaProfileState *s)
{
    timer_del(s->timer);
    s->state = P_IDLE;
    s->next_state = P_IDLE;
    s->cmd = false;
    profile_set_busy(s, false);
}

static void lisa_profile_reset_hold(Object *obj, ResetType type)
{
    lisa_profile_reset(LISA_PROFILE(obj));
}

static void lisa_profile_realize(DeviceState *dev, Error **errp)
{
    LisaProfileState *s = LISA_PROFILE(dev);
    int64_t size;
    uint8_t h[DC42_HEADER];

    if (!s->blk || !blk_is_inserted(s->blk)) {
        error_setg(errp, "lisa-profile: no image");
        return;
    }
    if (blk_set_perm(s->blk, BLK_PERM_CONSISTENT_READ |
                     (blk_supports_write_perm(s->blk) ? BLK_PERM_WRITE : 0),
                     BLK_PERM_ALL, errp) < 0) {
        return;
    }
    size = blk_getlength(s->blk);
    if (size < 0) {
        error_setg(errp, "lisa-profile: cannot get the size of the image");
        return;
    }
    if (size >= DC42_HEADER && blk_pread(s->blk, 0, DC42_HEADER, h, 0) >= 0 &&
        h[0] < 64 && lduw_be_p(h + 0x52) == 0x0100 &&
        DC42_HEADER + (int64_t)ldl_be_p(h + 0x40) + ldl_be_p(h + 0x44) <=
        size && ldl_be_p(h + 0x40) % 512 == 0 &&
        ldl_be_p(h + 0x44) == ldl_be_p(h + 0x40) / 512 * PROFILE_TAG) {
        s->dc42 = true;
        s->blocks = ldl_be_p(h + 0x40) / 512;
    } else if (size % PROFILE_BLOCK == 0) {
        s->dc42 = false;
        s->blocks = size / PROFILE_BLOCK;
    } else {
        error_setg(errp, "lisa-profile: the image is neither 532-byte "
                   "blocks nor a DiskCopy 4.2 file with 20-byte tags");
        return;
    }
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, profile_timer, s);
}

static void lisa_profile_init(Object *obj)
{
    LisaProfileState *s = LISA_PROFILE(obj);

    qdev_init_gpio_out_named(DEVICE(obj), &s->bsy, "bsy", 1);
}

static const VMStateDescription vmstate_lisa_profile = {
    .name = "lisa-profile",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_INT32(state, LisaProfileState),
        VMSTATE_BOOL(busy, LisaProfileState),
        VMSTATE_UINT8(reply, LisaProfileState),
        VMSTATE_BOOL(cmd, LisaProfileState),
        VMSTATE_BOOL(lisa_reads, LisaProfileState),
        VMSTATE_UINT8_ARRAY(command, LisaProfileState, 6),
        VMSTATE_INT32(ncommand, LisaProfileState),
        VMSTATE_UINT8_ARRAY(buf, LisaProfileState, 4 + PROFILE_BLOCK),
        VMSTATE_INT32(pos, LisaProfileState),
        VMSTATE_INT32(len, LisaProfileState),
        VMSTATE_TIMER_PTR(timer, LisaProfileState),
        VMSTATE_INT32(next_state, LisaProfileState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property lisa_profile_properties[] = {
    DEFINE_PROP_DRIVE("drive", LisaProfileState, blk),
};

static void lisa_profile_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->realize = lisa_profile_realize;
    dc->vmsd = &vmstate_lisa_profile;
    rc->phases.hold = lisa_profile_reset_hold;
    device_class_set_props(dc, lisa_profile_properties);
    set_bit(DEVICE_CATEGORY_STORAGE, dc->categories);
}

static const TypeInfo lisa_profile_info = {
    .name = TYPE_LISA_PROFILE,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(LisaProfileState),
    .instance_init = lisa_profile_init,
    .class_init = lisa_profile_class_init,
};

static void lisa_profile_register_types(void)
{
    type_register_static(&lisa_profile_info);
}

type_init(lisa_profile_register_types)
