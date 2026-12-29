/*
 * USB modem: a CDC ACM device with its line on a character device
 *
 * Copyright (c) 2026 Jonni Madekivi
 *
 * What answers the AT commands is at the other end of the chardev. The guest
 * sees a class-compliant modem, for which Mac OS X, Linux, Windows and the BSDs
 * have a driver of their own. Unlike usb-serial it can be migrated, and a guest
 * that sends faster than the other end reads is told to wait (NAK): the machine
 * itself never blocks on a full socket.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/module.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/usb/usb.h"
#include "migration/vmstate.h"
#include "chardev/char-fe.h"
#include "qom/object.h"
#include "desc.h"

#define MODEM_BUF 512
#define MODEM_PACKET 64

#define EP_NOTIFY 1
#define EP_DATA_IN 2
#define EP_DATA_OUT 3

#define CDC_SUBCLASS_ACM 0x02
#define CDC_PROTO_AT 0x01

#define CDC_SET_LINE_CODING 0x20
#define CDC_GET_LINE_CODING 0x21
#define CDC_SET_CONTROL_LINE_STATE 0x22
#define CDC_SEND_BREAK 0x23
#define CDC_SERIAL_STATE 0x20

#define SERIAL_STATE_DSR 0x02
#define SERIAL_STATE_LEN 10

#define TYPE_USB_MODEM "usb-modem"
OBJECT_DECLARE_SIMPLE_TYPE(USBModemState, USB_MODEM)

struct USBModemState {
    USBDevice dev;
    CharFrontend cs;
    guint watch;

    uint8_t rx[MODEM_BUF];      /* from the line, a ring */
    uint32_t rx_ptr;
    uint32_t rx_used;
    uint8_t tx[MODEM_BUF];      /* to the line, from the front */
    uint32_t tx_used;
    uint8_t line_coding[7];
    uint8_t control;            /* DTR and RTS as the guest set them */
    uint8_t notify;             /* the guest has yet to hear the line state */
};

enum {
    STR_MANUFACTURER = 1,
    STR_PRODUCT,
    STR_SERIALNUMBER,
};

static const USBDescStrings desc_strings = {
    [STR_MANUFACTURER] = "QEMU",
    [STR_PRODUCT]      = "USB Modem",
    [STR_SERIALNUMBER] = "1",
};

static const USBDescIface desc_ifaces[] = {
    {
        .bInterfaceNumber   = 0,
        .bNumEndpoints      = 1,
        .bInterfaceClass    = USB_CLASS_COMM,
        .bInterfaceSubClass = CDC_SUBCLASS_ACM,
        .bInterfaceProtocol = CDC_PROTO_AT,
        .ndesc              = 4,
        .descs = (USBDescOther[]) {
            {
                /* Header, CDC 1.10 */
                .data = (uint8_t[]) { 5, USB_DT_CS_INTERFACE, 0x00, 0x10, 0x01 },
            }, {
                /* Call management: AT commands, on the data interface too */
                .data = (uint8_t[]) { 5, USB_DT_CS_INTERFACE, 0x01, 0x03, 0x01 },
            }, {
                /* ACM: line coding, control lines and serial state */
                .data = (uint8_t[]) { 4, USB_DT_CS_INTERFACE, 0x02, 0x02 },
            }, {
                /* Union of the two interfaces */
                .data = (uint8_t[]) { 5, USB_DT_CS_INTERFACE, 0x06, 0x00, 0x01 },
            },
        },
        .eps = (USBDescEndpoint[]) {
            {
                .bEndpointAddress = USB_DIR_IN | EP_NOTIFY,
                .bmAttributes     = USB_ENDPOINT_XFER_INT,
                .wMaxPacketSize   = 16,
                .bInterval        = 32,
            },
        },
    }, {
        .bInterfaceNumber   = 1,
        .bNumEndpoints      = 2,
        .bInterfaceClass    = USB_CLASS_CDC_DATA,
        .eps = (USBDescEndpoint[]) {
            {
                .bEndpointAddress = USB_DIR_IN | EP_DATA_IN,
                .bmAttributes     = USB_ENDPOINT_XFER_BULK,
                .wMaxPacketSize   = MODEM_PACKET,
            }, {
                .bEndpointAddress = USB_DIR_OUT | EP_DATA_OUT,
                .bmAttributes     = USB_ENDPOINT_XFER_BULK,
                .wMaxPacketSize   = MODEM_PACKET,
            },
        },
    },
};

static const USBDescDevice desc_device = {
    .bcdUSB            = 0x0110,
    .bDeviceClass      = USB_CLASS_COMM,
    .bMaxPacketSize0   = 8,
    .bNumConfigurations = 1,
    .confs = (USBDescConfig[]) {
        {
            .bNumInterfaces      = 2,
            .bConfigurationValue = 1,
            .bmAttributes        = USB_CFG_ATT_ONE,
            .bMaxPower           = 50,
            .nif = ARRAY_SIZE(desc_ifaces),
            .ifs = desc_ifaces,
        },
    },
};

static const USBDesc desc_modem = {
    .id = {
        .idVendor      = 0x0525,    /* NetChip: the ids of Linux' g_serial */
        .idProduct     = 0xa4a7,
        .bcdDevice     = 0x0100,
        .iManufacturer = STR_MANUFACTURER,
        .iProduct      = STR_PRODUCT,
        .iSerialNumber = STR_SERIALNUMBER,
    },
    .full = &desc_device,
    .str  = desc_strings,
};

static gboolean usb_modem_writable(void *do_not_use, GIOCondition cond,
                                   void *opaque);

static void usb_modem_flush(USBModemState *s)
{
    int n;

    if (!s->tx_used || s->watch) {
        return;
    }
    n = qemu_chr_fe_write(&s->cs, s->tx, s->tx_used);
    if (n > 0) {
        s->tx_used -= n;
        memmove(s->tx, s->tx + n, s->tx_used);
    }
    if (s->tx_used) {
        s->watch = qemu_chr_fe_add_watch(&s->cs, G_IO_OUT | G_IO_HUP,
                                         usb_modem_writable, s);
        if (!s->watch) {
            s->tx_used = 0;     /* nobody is there to take it */
        }
    }
}

static gboolean usb_modem_writable(void *do_not_use, GIOCondition cond,
                                   void *opaque)
{
    USBModemState *s = opaque;

    s->watch = 0;
    usb_modem_flush(s);
    usb_wakeup(usb_ep_get(&s->dev, USB_TOKEN_OUT, EP_DATA_OUT), 0);
    return G_SOURCE_REMOVE;
}

static void usb_modem_handle_reset(USBDevice *dev)
{
    USBModemState *s = USB_MODEM(dev);
    static const uint8_t coding[7] = { 0x00, 0xc2, 0x01, 0x00, 0, 0, 8 };

    s->rx_ptr = s->rx_used = s->tx_used = 0;
    if (s->watch) {
        g_source_remove(s->watch);
        s->watch = 0;
    }
    memcpy(s->line_coding, coding, sizeof(coding));     /* 115200, 8N1 */
    s->control = 0;
    s->notify = 1;
    qemu_chr_fe_accept_input(&s->cs);
}

static void usb_modem_handle_control(USBDevice *dev, USBPacket *p, int request,
                                     int value, int index, int length,
                                     uint8_t *data)
{
    USBModemState *s = USB_MODEM(dev);

    if (usb_desc_handle_control(dev, p, request, value, index, length,
                                data) >= 0) {
        return;
    }

    switch (request) {
    case ClassInterfaceOutRequest | CDC_SET_LINE_CODING:
        memcpy(s->line_coding, data, MIN(length, sizeof(s->line_coding)));
        break;
    case ClassInterfaceRequest | CDC_GET_LINE_CODING:
        p->actual_length = MIN(length, sizeof(s->line_coding));
        memcpy(data, s->line_coding, p->actual_length);
        break;
    case ClassInterfaceOutRequest | CDC_SET_CONTROL_LINE_STATE:
        s->control = value;
        s->notify = 1;
        usb_wakeup(usb_ep_get(dev, USB_TOKEN_IN, EP_NOTIFY), 0);
        break;
    case ClassInterfaceOutRequest | CDC_SEND_BREAK:
        break;
    default:
        p->status = USB_RET_STALL;
        break;
    }
}

static void usb_modem_data_in(USBModemState *s, USBPacket *p)
{
    uint32_t len = MIN(p->iov.size, s->rx_used), first;

    if (!len) {
        p->status = USB_RET_NAK;
        return;
    }
    first = MIN(len, MODEM_BUF - s->rx_ptr);
    usb_packet_copy(p, s->rx + s->rx_ptr, first);
    usb_packet_copy(p, s->rx, len - first);
    s->rx_ptr = (s->rx_ptr + len) % MODEM_BUF;
    s->rx_used -= len;
    qemu_chr_fe_accept_input(&s->cs);
}

static void usb_modem_handle_data(USBDevice *dev, USBPacket *p)
{
    USBModemState *s = USB_MODEM(dev);

    if (p->pid == USB_TOKEN_IN && p->ep->nr == EP_NOTIFY) {
        uint8_t state[SERIAL_STATE_LEN] = {
            0xa1, CDC_SERIAL_STATE, 0, 0, 0, 0, 2, 0, SERIAL_STATE_DSR, 0
        };

        if (!s->notify || p->iov.size < sizeof(state)) {
            p->status = USB_RET_NAK;
            return;
        }
        s->notify = 0;
        usb_packet_copy(p, state, sizeof(state));
    } else if (p->pid == USB_TOKEN_IN && p->ep->nr == EP_DATA_IN) {
        usb_modem_data_in(s, p);
    } else if (p->pid == USB_TOKEN_OUT && p->ep->nr == EP_DATA_OUT) {
        size_t len = p->iov.size;

        if (len > MODEM_BUF) {
            p->status = USB_RET_STALL;
        } else if (len > MODEM_BUF - s->tx_used) {
            usb_modem_flush(s);     /* after loadvm nothing else would */
            p->status = USB_RET_NAK;
        } else {
            usb_packet_copy(p, s->tx + s->tx_used, len);
            s->tx_used += len;
            usb_modem_flush(s);
        }
    } else {
        p->status = USB_RET_STALL;
    }
}

static int usb_modem_can_read(void *opaque)
{
    USBModemState *s = opaque;

    /*
     * Not before the guest has found the modem. It has an address then, and
     * that is migrated; dev.configuration is not, and is 0 after a loadvm.
     */
    return s->dev.attached && s->dev.addr ? MODEM_BUF - s->rx_used : 0;
}

static void usb_modem_read(void *opaque, const uint8_t *buf, int size)
{
    USBModemState *s = opaque;
    uint32_t start = (s->rx_ptr + s->rx_used) % MODEM_BUF;
    uint32_t len = MIN(size, MODEM_BUF - s->rx_used);
    uint32_t first = MIN(len, MODEM_BUF - start);

    memcpy(s->rx + start, buf, first);
    memcpy(s->rx, buf + first, len - first);
    s->rx_used += len;
    usb_wakeup(usb_ep_get(&s->dev, USB_TOKEN_IN, EP_DATA_IN), 0);
}

static void usb_modem_event(void *opaque, QEMUChrEvent event)
{
    USBModemState *s = opaque;

    if (event == CHR_EVENT_CLOSED && s->watch) {
        g_source_remove(s->watch);
        s->watch = 0;
        s->tx_used = 0;
    }
}

static void usb_modem_realize(USBDevice *dev, Error **errp)
{
    USBModemState *s = USB_MODEM(dev);

    if (!qemu_chr_fe_backend_connected(&s->cs)) {
        error_setg(errp, "Property chardev is required");
        return;
    }
    usb_desc_create_serial(dev);
    usb_desc_init(dev);
    qemu_chr_fe_set_handlers(&s->cs, usb_modem_can_read, usb_modem_read,
                             usb_modem_event, NULL, s, NULL, true);
}

static void usb_modem_unrealize(USBDevice *dev)
{
    USBModemState *s = USB_MODEM(dev);

    if (s->watch) {
        g_source_remove(s->watch);
        s->watch = 0;
    }
}

static int usb_modem_pre_load(void *opaque)
{
    USBModemState *s = opaque;

    if (s->watch) {
        g_source_remove(s->watch);
        s->watch = 0;
    }
    return 0;
}

static int usb_modem_post_load(void *opaque, int version_id)
{
    USBModemState *s = opaque;

    if (s->rx_ptr >= MODEM_BUF || s->rx_used > MODEM_BUF ||
        s->tx_used > MODEM_BUF) {
        return -EINVAL;
    }
    return 0;
}

static const VMStateDescription vmstate_usb_modem = {
    .name = "usb-modem",
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_load = usb_modem_pre_load,
    .post_load = usb_modem_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_USB_DEVICE(dev, USBModemState),
        VMSTATE_UINT8_ARRAY(rx, USBModemState, MODEM_BUF),
        VMSTATE_UINT32(rx_ptr, USBModemState),
        VMSTATE_UINT32(rx_used, USBModemState),
        VMSTATE_UINT8_ARRAY(tx, USBModemState, MODEM_BUF),
        VMSTATE_UINT32(tx_used, USBModemState),
        VMSTATE_UINT8_ARRAY(line_coding, USBModemState, 7),
        VMSTATE_UINT8(control, USBModemState),
        VMSTATE_UINT8(notify, USBModemState),
        VMSTATE_END_OF_LIST()
    },
};

static const Property usb_modem_properties[] = {
    DEFINE_PROP_CHR("chardev", USBModemState, cs),
};

static void usb_modem_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    USBDeviceClass *uc = USB_DEVICE_CLASS(klass);

    uc->product_desc   = "USB Modem";
    uc->usb_desc       = &desc_modem;
    uc->realize        = usb_modem_realize;
    uc->unrealize      = usb_modem_unrealize;
    uc->handle_reset   = usb_modem_handle_reset;
    uc->handle_control = usb_modem_handle_control;
    uc->handle_data    = usb_modem_handle_data;
    dc->desc = "USB modem (CDC ACM)";
    dc->vmsd = &vmstate_usb_modem;
    device_class_set_props(dc, usb_modem_properties);
    set_bit(DEVICE_CATEGORY_INPUT, dc->categories);
}

static const TypeInfo usb_modem_info = {
    .name          = TYPE_USB_MODEM,
    .parent        = TYPE_USB_DEVICE,
    .instance_size = sizeof(USBModemState),
    .class_init    = usb_modem_class_init,
};

static void usb_modem_register_types(void)
{
    type_register_static(&usb_modem_info);
}

type_init(usb_modem_register_types)
