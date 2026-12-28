/*
 * TI RF430CL330H dynamic NFC tag (NFC Forum type 4), I2C side only.
 *
 * The Color LaserJet MFP M477fdw carries one for "touch-to-print" on the
 * front panel, at 7-bit address 0x2f (firmware device id 0x5f) on the
 * same bus as the 24-series EEPROM. Its driver
 * uses the chip's documented register map. sysapp's start-
 * up module check reads VERSION and shows
 * "Wireless hardware is either missing or not seated" when it reads 0
 * (a NAK makes the driver give up after 300 retries and return 0).
 *
 * Wire protocol: START, address+W, 16-bit address MSB first, then data
 * bytes (write) or a repeated START and data bytes (read). The address
 * auto-increments per byte. Registers are 16 bits, LSB at the even
 * address (the driver byte-swaps both ways).
 *
 *  0x0000-0x0bff  SRAM: the NDEF file system (driver limit 0xc00).
 *  0xfffe CONTROL      RW  bit 0 SW_RESET (self-clearing), bit 1 RF_ENABLE
 *  0xfffc STATUS       RO  bit 0 READY (always: no power-up delay
 *                          modelled), bit 1 CRC_ACTIVE (never: CRC is
 *                          instant), bit 2 RF_BUSY (never: no RF field)
 *  0xfffa INT_ENABLE   RW
 *  0xfff8 INT_FLAG     RW  write 1 to clear; nothing ever raises a flag
 *                          (no RF side, no interrupt line modelled)
 *  0xfff6 CRC_RESULT   RO  CRC-16-CCITT (poly 0x1021, init 0xffff, no
 *                          reflection) of SRAM[CRC_START, +CRC_LENGTH)
 *  0xfff4 CRC_LENGTH   RW  writing the high byte runs the CRC
 *  0xfff2 CRC_START    RW
 *  0xfff0 COMM_WD_CTRL RW
 *  0xffee VERSION      RO  property "version"
 *  anything else       write-ignored, reads 0 (the errata writes to
 *                          0xffe0 and 0x2a.. test registers land here)
 *
 * The driver's own CRC is the same CRC; it compares the two
 * after loading the NDEF message.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/i2c/i2c.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "qom/object.h"
#include "trace.h"

#define TYPE_RF430CL330H "rf430cl330h"
OBJECT_DECLARE_SIMPLE_TYPE(RF430CL330HState, RF430CL330H)

#define RF430_SRAM_SIZE   0xc00

#define RF430_CONTROL     0xfffe
#define RF430_STATUS      0xfffc
#define RF430_INT_ENABLE  0xfffa
#define RF430_INT_FLAG    0xfff8
#define RF430_CRC_RESULT  0xfff6
#define RF430_CRC_LENGTH  0xfff4
#define RF430_CRC_START   0xfff2
#define RF430_COMM_WD     0xfff0
#define RF430_VERSION     0xffee

#define RF430_CTRL_SW_RESET   (1u << 0)
#define RF430_ST_READY        (1u << 0)

enum { RF430_IDLE, RF430_ADDR_HI, RF430_ADDR_LO, RF430_DATA };

struct RF430CL330HState {
    I2CSlave parent_obj;

    uint8_t sram[RF430_SRAM_SIZE];
    uint16_t control;
    uint16_t int_enable;
    uint16_t int_flag;
    uint16_t crc_result;
    uint16_t crc_length;
    uint16_t crc_start;
    uint16_t comm_wd;
    uint16_t ptr;
    uint8_t phase;
    uint8_t wlo;            /* low byte of a register write in progress */

    uint16_t version;
};

static uint16_t rf430_crc(RF430CL330HState *s)
{
    uint16_t crc = 0xffff;

    for (uint32_t i = 0; i < s->crc_length; i++) {
        uint32_t a = (uint32_t)s->crc_start + i;
        uint8_t b = a < RF430_SRAM_SIZE ? s->sram[a] : 0;

        crc ^= (uint16_t)b << 8;
        for (int k = 0; k < 8; k++) {
            crc = crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1;
        }
    }
    return crc;
}

static void rf430_soft_reset(RF430CL330HState *s)
{
    s->control = 0;
    s->int_enable = 0;
    s->int_flag = 0;
    s->crc_result = 0;
    s->crc_length = 0;
    s->crc_start = 0;
    s->comm_wd = 0;
}

static uint16_t *rf430_reg(RF430CL330HState *s, uint16_t a)
{
    switch (a & ~1u) {
    case RF430_CONTROL:    return &s->control;
    case RF430_INT_ENABLE: return &s->int_enable;
    case RF430_INT_FLAG:   return &s->int_flag;
    case RF430_CRC_RESULT: return &s->crc_result;
    case RF430_CRC_LENGTH: return &s->crc_length;
    case RF430_CRC_START:  return &s->crc_start;
    case RF430_COMM_WD:    return &s->comm_wd;
    default:               return NULL;
    }
}

static uint8_t rf430_read_byte(RF430CL330HState *s, uint16_t a)
{
    uint16_t v;
    uint16_t *r;

    if (a < RF430_SRAM_SIZE) {
        return s->sram[a];
    }
    switch (a & ~1u) {
    case RF430_STATUS:
        v = RF430_ST_READY;
        break;
    case RF430_VERSION:
        v = s->version;
        break;
    default:
        r = rf430_reg(s, a);
        v = r ? *r : 0;
        break;
    }
    return a & 1 ? v >> 8 : v;
}

static void rf430_write_reg(RF430CL330HState *s, uint16_t a, uint16_t v)
{
    trace_rf430_write_reg(a, v);
    switch (a) {
    case RF430_CONTROL:
        if (v & RF430_CTRL_SW_RESET) {
            rf430_soft_reset(s);
            return;
        }
        s->control = v;
        break;
    case RF430_INT_FLAG:
        s->int_flag &= ~v;
        break;
    case RF430_CRC_LENGTH:
        s->crc_length = v;
        s->crc_result = rf430_crc(s);
        break;
    case RF430_INT_ENABLE:
    case RF430_CRC_START:
    case RF430_COMM_WD:
        *rf430_reg(s, a) = v;
        break;
    case RF430_STATUS:
    case RF430_CRC_RESULT:
    case RF430_VERSION:
        qemu_log_mask(LOG_GUEST_ERROR, "rf430cl330h: write 0x%04x to "
                      "read-only register 0x%04x\n", v, a);
        break;
    default:
        /* errata / test registers: accepted, no effect modelled */
        break;
    }
}

static void rf430_write_byte(RF430CL330HState *s, uint16_t a, uint8_t b)
{
    if (a < RF430_SRAM_SIZE) {
        s->sram[a] = b;
        return;
    }
    if (!(a & 1)) {
        s->wlo = b;
    } else {
        rf430_write_reg(s, a & ~1u, (uint16_t)b << 8 | s->wlo);
    }
}

static int rf430_event(I2CSlave *i2c, enum i2c_event event)
{
    RF430CL330HState *s = RF430CL330H(i2c);

    switch (event) {
    case I2C_START_SEND:
        s->phase = RF430_ADDR_HI;
        break;
    case I2C_START_RECV:
        s->phase = RF430_DATA;
        break;
    case I2C_FINISH:
        s->phase = RF430_IDLE;
        break;
    default:
        break;
    }
    return 0;
}

static int rf430_send(I2CSlave *i2c, uint8_t data)
{
    RF430CL330HState *s = RF430CL330H(i2c);

    switch (s->phase) {
    case RF430_ADDR_HI:
        s->ptr = (uint16_t)data << 8;
        s->phase = RF430_ADDR_LO;
        break;
    case RF430_ADDR_LO:
        s->ptr |= data;
        s->phase = RF430_DATA;
        break;
    case RF430_DATA:
        rf430_write_byte(s, s->ptr++, data);
        break;
    default:
        return 1;
    }
    return 0;
}

static uint8_t rf430_recv(I2CSlave *i2c)
{
    RF430CL330HState *s = RF430CL330H(i2c);
    uint8_t v = rf430_read_byte(s, s->ptr);

    trace_rf430_read(s->ptr, v);
    s->ptr++;
    return v;
}

static void rf430_reset(DeviceState *dev)
{
    RF430CL330HState *s = RF430CL330H(dev);

    rf430_soft_reset(s);
    memset(s->sram, 0, sizeof(s->sram));
    s->ptr = 0;
    s->phase = RF430_IDLE;
    s->wlo = 0;
}

static const VMStateDescription vmstate_rf430 = {
    .name = TYPE_RF430CL330H,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_I2C_SLAVE(parent_obj, RF430CL330HState),
        VMSTATE_UINT8_ARRAY(sram, RF430CL330HState, RF430_SRAM_SIZE),
        VMSTATE_UINT16(control, RF430CL330HState),
        VMSTATE_UINT16(int_enable, RF430CL330HState),
        VMSTATE_UINT16(int_flag, RF430CL330HState),
        VMSTATE_UINT16(crc_result, RF430CL330HState),
        VMSTATE_UINT16(crc_length, RF430CL330HState),
        VMSTATE_UINT16(crc_start, RF430CL330HState),
        VMSTATE_UINT16(comm_wd, RF430CL330HState),
        VMSTATE_UINT16(ptr, RF430CL330HState),
        VMSTATE_UINT8(phase, RF430CL330HState),
        VMSTATE_UINT8(wlo, RF430CL330HState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property rf430_properties[] = {
    DEFINE_PROP_UINT16("version", RF430CL330HState, version, 0x0201),
};

static void rf430_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    I2CSlaveClass *k = I2C_SLAVE_CLASS(klass);

    dc->vmsd = &vmstate_rf430;
    device_class_set_legacy_reset(dc, rf430_reset);
    device_class_set_props(dc, rf430_properties);
    dc->desc = "TI RF430CL330H dynamic NFC tag (I2C side)";
    k->event = rf430_event;
    k->send = rf430_send;
    k->recv = rf430_recv;
}

static const TypeInfo rf430_types[] = {
    {
        .name = TYPE_RF430CL330H,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(RF430CL330HState),
        .class_init = rf430_class_init,
    },
};

DEFINE_TYPES(rf430_types)
