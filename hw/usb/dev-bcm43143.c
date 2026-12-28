/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Broadcom BCM43143 USB Wi-Fi module (0a5c:bd1e), as fitted on host port 1 of
 * the HP Color LaserJet MFP M477fdw formatter. A model of what the printer
 * firmware's Broadcom DHD driver (DBUS USB, BCDC protocol) needs from it:
 *
 *  1. Boot ROM ("remote download", rdl): vendor IN requests on the interface
 *     (bmRequestType 0xc1) DL_GETSTATE 0, DL_GO 2, DL_START 3, DL_GETVER 5,
 *     DL_RESETCFG 8, and the dongle image (TRX, "HDR0") on the bulk OUT
 *     endpoint. The printer's loader sends the
 *     image in 100-byte transfers and ends with DL_GO. The module then drops
 *     off the bus and comes back as 0a5c:0bdc with the dongle firmware
 *     running; its chip id then reads POSTBOOT (0xa123), which is what the
 *     DHD driver's probe asks for.
 *  2. Running dongle firmware: BCDC ioctls. Class OUT request 0 (0x21) carries
 *     cdc_ioctl_t + data, class IN request 1 (0xa1) returns the response; the
 *     interrupt endpoint signals "response available". Events and received
 *     frames go to the host on the bulk IN endpoint with a BDC header.
 *
 * There is no radio: scans complete with no results, nothing associates.
 * The ioctl/iovar answers are those of a dongle that is up and idle.
 *
 * Everything is driven by the guest's transfers and QEMU_CLOCK_VIRTUAL, so
 * runs under -icount stay deterministic.
 *
 * Properties:
 *   mac=xx:xx:xx:xx:xx:xx   station address (cur_etheraddr / perm_etheraddr)
 *   log=FILE                one text line per request / ioctl / event
 *   fwdump=FILE             the dongle image the host downloaded
 *   booted=on               start with the dongle firmware already running
 *   strict=off              unknown iovars answer zeros instead of
 *                           BCME_UNSUPPORTED
 *   ioctl-delay-us=N        virtual time before an ioctl's response is ready
 *   boot-delay-ms=N         virtual time from DL_GO to the disconnect
 *   reenum-delay-ms=N       virtual time off the bus before it returns as
 *                           0a5c:0bdc (the dongle firmware's start-up)
 *   fwver=TEXT              the "ver" iovar text
 *   log-packets=on          also log every download packet
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qemu/cutils.h"
#include "hw/usb/usb.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "migration/vmstate.h"
#include "net/net.h"
#include "desc.h"
#include "qom/object.h"

#define TYPE_USB_BCM43143 "usb-bcm43143"
OBJECT_DECLARE_SIMPLE_TYPE(BCM43143State, USB_BCM43143)

/* rdl (usbrdl.h) */
#define DL_GETSTATE     0
#define DL_CHECK_CRC    1
#define DL_GO           2
#define DL_START        3
#define DL_REBOOT       4
#define DL_GETVER       5
#define DL_GO_PROTECTED 6
#define DL_EXEC         7
#define DL_RESETCFG     8
#define DL_DEFER_RESP_OK 9

#define DL_WAITING      0
#define DL_READY        1
#define DL_BAD_HDR      2
#define DL_BAD_CRC      3
#define DL_RUNNABLE     4
#define DL_START_FAIL   5

#define POSTBOOT_ID     0xa123
#define CHIP_ID         43143       /* 0xa887 */
#define CHIP_REV        2
#define TRX_MAGIC       0x30524448  /* "HDR0" */

/* BCDC */
#define CDCF_IOC_ERROR      0x01
#define CDCF_IOC_SET        0x02
#define CDCF_IOC_IF_SHIFT   12
#define CDCF_IOC_ID_SHIFT   16

#define BCME_OK             0
#define BCME_ERROR          (-1)
#define BCME_BADARG         (-2)
#define BCME_NOTUP          (-4)
#define BCME_NOTDOWN        (-5)
#define BCME_BUFTOOSHORT    (-14)
#define BCME_NOTASSOCIATED  (-17)
#define BCME_UNSUPPORTED    (-23)
#define BCME_NOTFOUND       (-30)

#define WLC_GET_MAGIC       0
#define WLC_GET_VERSION     1
#define WLC_UP              2
#define WLC_DOWN            3
#define WLC_GET_INFRA       19
#define WLC_GET_BSSID       23
#define WLC_GET_SSID        25
#define WLC_GET_CHANNEL     29
#define WLC_SCAN            50
#define WLC_SCAN_RESULTS    51
#define WLC_GET_RADIO       37
#define WLC_GET_PM          85
#define WLC_GET_REVINFO     98
#define WLC_GET_AP          117
#define WLC_GET_RSSI        127
#define WLC_GET_BANDLIST    140
#define WLC_GET_BAND        141
#define WLC_GET_ASSOCLIST   159
#define WLC_GET_VALID_CHANNELS 217
#define WLC_GET_VAR         262
#define WLC_SET_VAR         263

#define WLC_E_SCAN_COMPLETE 26
#define WLC_E_IF            54
#define WLC_E_ESCAN_RESULT  69

#define MAX_CTL             8192
#define NVARS               96
#define VAR_NAME            48
#define VAR_VAL             256

typedef struct BCMVar {
    char name[VAR_NAME];
    uint32_t len;
    uint8_t val[VAR_VAL];
} BCMVar;

typedef struct BCMPkt {
    QSIMPLEQ_ENTRY(BCMPkt) next;
    uint32_t len;
    uint8_t data[];
} BCMPkt;

struct BCM43143State {
    USBDevice dev;
    USBEndpoint *intr, *bulk_in;

    /* properties */
    MACAddr mac;
    char *log_path, *fwdump_path, *fwver;
    bool start_booted, strict, log_packets;
    uint32_t ioctl_delay_us, boot_delay_ms, reenum_delay_ms;

    FILE *logf, *dumpf;

    /* boot ROM */
    bool running;           /* dongle firmware runs */
    bool go_pending;        /* DL_GO seen, boot delay not over */
    uint32_t dl_state, dl_bytes, trx_len;
    uint8_t trx_hdr[28];
    QEMUTimer *boot_timer, *attach_timer;

    /* BCDC */
    uint8_t resp[MAX_CTL];
    uint32_t resp_len;
    bool resp_ready;        /* response may be read */
    bool resp_pending;      /* response is being "computed" (ioctl delay) */
    bool notify;            /* interrupt endpoint has a notification */
    QEMUTimer *ioctl_timer;
    QSIMPLEQ_HEAD(, BCMPkt) rxq;
    uint32_t n_ioctl, n_tx, n_rx;

    /* dongle state */
    bool up;
    uint8_t event_msgs[16];
    BCMVar vars[NVARS];
    uint32_t nvars;
    uint32_t ints[512];     /* values of plain integer ioctls, by SET number */

    /* snapshot helpers */
    int32_t vm_config;      /* USB configuration value at save time */
    uint32_t vm_rxq_len;    /* rxq flattened: u32 LE length + bytes, per packet */
    uint8_t *vm_rxq;
};

enum {
    STR_MANUFACTURER = 1,
    STR_PRODUCT,
    STR_SERIALNUMBER,
};

static const USBDescStrings desc_strings = {
    [STR_MANUFACTURER] = "Broadcom",
    [STR_PRODUCT]      = "BCM43143",
    [STR_SERIALNUMBER] = "000000000001",
};

static const USBDescIface desc_iface = {
    .bInterfaceNumber   = 0,
    .bNumEndpoints      = 3,
    .bInterfaceClass    = 0xff,
    .bInterfaceSubClass = 0x02,
    .bInterfaceProtocol = 0xff,
    .eps = (USBDescEndpoint[]) {
        {
            .bEndpointAddress = USB_DIR_IN | 0x01,
            .bmAttributes     = USB_ENDPOINT_XFER_INT,
            .wMaxPacketSize   = 16,
            .bInterval        = 9,
        }, {
            .bEndpointAddress = USB_DIR_IN | 0x02,
            .bmAttributes     = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize   = 512,
        }, {
            .bEndpointAddress = USB_DIR_OUT | 0x03,
            .bmAttributes     = USB_ENDPOINT_XFER_BULK,
            .wMaxPacketSize   = 512,
        },
    },
};

static const USBDescDevice desc_device = {
    .bcdUSB             = 0x0200,
    .bDeviceClass       = 0xff,
    .bDeviceSubClass    = 0xff,
    .bDeviceProtocol    = 0xff,
    .bMaxPacketSize0    = 64,
    .bNumConfigurations = 1,
    .confs = (USBDescConfig[]) {
        {
            .bNumInterfaces      = 1,
            .bConfigurationValue = 1,
            .bmAttributes        = USB_CFG_ATT_ONE,
            .bMaxPower           = 100,     /* 200 mA */
            .nif = 1,
            .ifs = &desc_iface,
        },
    },
};

static const USBDesc desc = {
    .id = {
        .idVendor      = 0x0a5c,
        .idProduct     = 0xbd1e,
        .bcdDevice     = 0x0001,
        .iManufacturer = STR_MANUFACTURER,
        .iProduct      = STR_PRODUCT,
        .iSerialNumber = STR_SERIALNUMBER,
    },
    .high = &desc_device,
    .str  = desc_strings,
};

static const USBDescStrings desc_strings_run = {
    [STR_MANUFACTURER] = "Broadcom",
    [STR_PRODUCT]      = "Remote Download Wireless Adapter",
    [STR_SERIALNUMBER] = "000000000001",
};

/* the running dongle firmware: BCM_DNGL_BDC_PID */
static const USBDesc desc_run = {
    .id = {
        .idVendor      = 0x0a5c,
        .idProduct     = 0x0bdc,
        .bcdDevice     = 0x0001,
        .iManufacturer = STR_MANUFACTURER,
        .iProduct      = STR_PRODUCT,
        .iSerialNumber = STR_SERIALNUMBER,
    },
    .high = &desc_device,
    .str  = desc_strings_run,
};

static void G_GNUC_PRINTF(2, 3) bcm_log(BCM43143State *s, const char *fmt, ...)
{
    va_list ap;

    if (!s->logf) {
        return;
    }
    fprintf(s->logf, "%" PRId64 " ", qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    va_start(ap, fmt);
    vfprintf(s->logf, fmt, ap);
    va_end(ap);
    fputc('\n', s->logf);
    fflush(s->logf);
}

static void bcm_log_hex(BCM43143State *s, const char *what, const uint8_t *d,
                        uint32_t len)
{
    char buf[3 * 96 + 8];
    uint32_t i, n = MIN(len, 96);

    if (!s->logf) {
        return;
    }
    for (i = 0; i < n; i++) {
        sprintf(buf + 2 * i, "%02x", d[i]);
    }
    buf[2 * n] = 0;
    bcm_log(s, "%s len=%u %s%s", what, len, buf, len > n ? "..." : "");
}

/* ---- dongle firmware ---------------------------------------------------- */

static BCMVar *var_find(BCM43143State *s, const char *name)
{
    for (uint32_t i = 0; i < s->nvars; i++) {
        if (!strcmp(s->vars[i].name, name)) {
            return &s->vars[i];
        }
    }
    return NULL;
}

static void var_set(BCM43143State *s, const char *name, const uint8_t *val,
                    uint32_t len)
{
    BCMVar *v = var_find(s, name);

    if (!v) {
        if (s->nvars == NVARS) {
            return;
        }
        v = &s->vars[s->nvars++];
        pstrcpy(v->name, sizeof(v->name), name);
    }
    v->len = MIN(len, VAR_VAL);
    memcpy(v->val, val, v->len);
}

/* bulk IN: BDC header + frame */
static void rx_queue(BCM43143State *s, uint8_t ifidx, const uint8_t *frame,
                     uint32_t len)
{
    BCMPkt *p = g_malloc0(sizeof(*p) + 4 + len);

    p->len = 4 + len;
    p->data[0] = 0x20;          /* BDC protocol version 2 */
    p->data[1] = 0;             /* priority */
    p->data[2] = ifidx;         /* flags2: interface */
    p->data[3] = 0;             /* data offset (words) */
    memcpy(p->data + 4, frame, len);
    QSIMPLEQ_INSERT_TAIL(&s->rxq, p, next);
    if (s->bulk_in) {
        usb_wakeup(s->bulk_in, 0);
    }
}

static void send_event(BCM43143State *s, uint32_t type, uint32_t status,
                       uint32_t reason, uint8_t ifidx, uint8_t bsscfg,
                       const uint8_t *data, uint32_t dlen)
{
    uint8_t f[14 + 10 + 48 + 512];
    uint8_t *p = f;
    char ifname[16] = "wl0";

    if (!(s->event_msgs[type / 8] & (1 << (type % 8))) || dlen > 512) {
        bcm_log(s, "event %u masked", type);
        return;
    }
    memcpy(p, s->mac.a, 6);             /* destination: the host */
    memcpy(p + 6, s->mac.a, 6);
    p[6] |= 2;                          /* source: locally administered */
    stw_be_p(p + 12, 0x886c);           /* ETHER_TYPE_BRCM */
    p += 14;
    stw_be_p(p, 0x8001);                /* bcmeth_hdr: subtype */
    stw_be_p(p + 2, 0);                 /* length (unused by hosts) */
    p[4] = 0;                           /* version */
    p[5] = 0x00; p[6] = 0x10; p[7] = 0x18; /* BRCM OUI */
    stw_be_p(p + 8, 1);                 /* usr_subtype: event */
    p += 10;
    stw_be_p(p, 2);                     /* wl_event_msg_t version */
    stw_be_p(p + 2, 0);                 /* flags */
    stl_be_p(p + 4, type);
    stl_be_p(p + 8, status);
    stl_be_p(p + 12, reason);
    stl_be_p(p + 16, 0);                /* auth_type */
    stl_be_p(p + 20, dlen);
    memcpy(p + 24, s->mac.a, 6);        /* addr */
    memset(p + 30, 0, 16);
    if (ifidx) {
        snprintf(ifname, sizeof(ifname), "wl0.%u", ifidx);
    }
    memcpy(p + 30, ifname, strlen(ifname));
    p[46] = ifidx;
    p[47] = bsscfg;
    p += 48;
    if (dlen) {
        memcpy(p, data, dlen);
        p += dlen;
    }
    bcm_log(s, "event type=%u status=%u reason=%u if=%u dlen=%u", type, status,
            reason, ifidx, dlen);
    rx_queue(s, ifidx, f, p - f);
}

static const char *const known_zero_vars[] = {
    /* integer iovars a 43143 dongle image knows; value 0 until set */
    "mpc", "allmulti", "apsta", "mchan", "wsec", "wpa_auth", "closednet",
    "maxassoc", "ap_isolate", "bcn_timeout", "roam_off", "arp_ol", "arpoe",
    "pkt_filter_mode", "toe_ol", "tlv", "ampdu_hostreorder", "bus:txglom",
    "glom", "txbf", "p2p_disc", "p2p_state", "wme_dp", "wsec_restrict",
    "sup_wpa", "assoc_listen", "scan_assoc_time", "scan_unassoc_time",
    "scan_passive_time", "dtim_assoc", "lpc", "obss_coex", "bss", "vndr_ie",
    "p2p_scan", "p2p_ifadd", "p2p_ifdel", "p2p_if", "actframe", "join_pref",
    "country", "wsec_key", "ssid", "p2p_add_wfds_hash", "wowl", "roam_trigger",
    "bcn_li_dtim", "qtxpower", "event_msgs_ext", "nmode", "ampdu", "wme",
    "wme_apsd", "bw_cap", "mimo_bw_cap", "chanspec", "srl", "lrl",
    NULL
};

static bool var_known(const char *name)
{
    for (int i = 0; known_zero_vars[i]; i++) {
        if (!strcmp(known_zero_vars[i], name)) {
            return true;
        }
    }
    return false;
}

static int dongle_iovar(BCM43143State *s, bool set, uint8_t ifidx,
                        uint8_t *buf, uint32_t len)
{
    char name[VAR_NAME];
    uint32_t nlen = strnlen((char *)buf, len);
    const uint8_t *arg;
    uint32_t alen, bsscfg = 0;
    const char *n;
    BCMVar *v;

    if (nlen == len || nlen >= VAR_NAME) {
        return BCME_BADARG;
    }
    pstrcpy(name, sizeof(name), (char *)buf);
    arg = buf + nlen + 1;
    alen = len - nlen - 1;
    n = name;
    if (!strncmp(n, "bsscfg:", 7)) {
        n += 7;
        if (alen >= 4) {
            bsscfg = ldl_le_p(arg);
            arg += 4;
            alen -= 4;
        }
    }
    if (s->logf) {
        char hex[2 * 48 + 1];
        uint32_t i, m = MIN(alen, 48);

        for (i = 0; i < m; i++) {
            sprintf(hex + 2 * i, "%02x", arg[i]);
        }
        hex[2 * m] = 0;
        bcm_log(s, "  iovar %s %s if=%u bsscfg=%u arglen=%u %s", set ? "SET" :
                "GET", name, ifidx, bsscfg, alen, hex);
    }

    if (!strcmp(n, "cur_etheraddr") || !strcmp(n, "perm_etheraddr")) {
        if (set) {
            if (alen < 6) {
                return BCME_BADARG;
            }
            if (!strcmp(n, "cur_etheraddr")) {
                memcpy(s->mac.a, arg, 6);
            }
            return BCME_OK;
        }
        if (len < 6) {
            return BCME_BUFTOOSHORT;
        }
        memset(buf, 0, len);
        memcpy(buf, s->mac.a, 6);
        return BCME_OK;
    }
    if (!strcmp(n, "ver")) {
        if (set) {
            return BCME_UNSUPPORTED;
        }
        memset(buf, 0, len);
        pstrcpy((char *)buf, len, s->fwver);
        return BCME_OK;
    }
    if (!strcmp(n, "event_msgs")) {
        if (set) {
            memset(s->event_msgs, 0, sizeof(s->event_msgs));
            memcpy(s->event_msgs, arg, MIN(alen, sizeof(s->event_msgs)));
            return BCME_OK;
        }
        if (len < sizeof(s->event_msgs)) {
            return BCME_BUFTOOSHORT;
        }
        memset(buf, 0, len);
        memcpy(buf, s->event_msgs, sizeof(s->event_msgs));
        return BCME_OK;
    }
    if (!strcmp(n, "bcmerror")) {
        memset(buf, 0, len);
        return BCME_OK;
    }
    if (!strcmp(n, "iscan") && set) {
        /* no radio: the scan completes at once with nothing found */
        send_event(s, WLC_E_SCAN_COMPLETE, 0, 0, ifidx, 0, NULL, 0);
        return BCME_OK;
    }
    if (!strcmp(n, "iscanresults") && !set) {
        /* wl_iscan_results_t: status, then wl_scan_results_t */
        memset(buf, 0, len);
        if (len < 16) {
            return BCME_BUFTOOSHORT;
        }
        stl_le_p(buf, 0);               /* WL_SCAN_RESULTS_SUCCESS */
        stl_le_p(buf + 4, 12);          /* buflen */
        stl_le_p(buf + 8, 109);         /* version */
        stl_le_p(buf + 12, 0);          /* count */
        return BCME_OK;
    }
    if (!strcmp(n, "escan") && set) {
        uint8_t r[16] = { 0 };

        /* wl_escan_result_t with no BSS, status WLC_E_STATUS_SUCCESS */
        stl_le_p(r, 12);
        stl_le_p(r + 4, 109);
        if (alen >= 8) {
            stw_le_p(r + 8, lduw_le_p(arg + 6));    /* sync_id */
        }
        send_event(s, WLC_E_ESCAN_RESULT, 0, 0, ifidx, 0, r, 12);
        return BCME_OK;
    }

    v = var_find(s, name);
    if (set) {
        if (!v && s->strict && !var_known(n)) {
            bcm_log(s, "  UNKNOWN iovar SET %s", name);
            return BCME_UNSUPPORTED;
        }
        var_set(s, name, arg, alen);
        return BCME_OK;
    }
    if (!v && s->strict && !var_known(n)) {
        bcm_log(s, "  UNKNOWN iovar GET %s", name);
        return BCME_UNSUPPORTED;
    }
    memset(buf, 0, len);
    if (v) {
        memcpy(buf, v->val, MIN(v->len, len));
    }
    return BCME_OK;
}

static int dongle_ioctl(BCM43143State *s, uint32_t cmd, bool set,
                        uint8_t ifidx, uint8_t *buf, uint32_t len)
{
    switch (cmd) {
    case WLC_GET_VAR:
    case WLC_SET_VAR:
        return dongle_iovar(s, cmd == WLC_SET_VAR, ifidx, buf, len);
    case WLC_GET_MAGIC:
        if (len < 4) {
            return BCME_BUFTOOSHORT;
        }
        stl_le_p(buf, 0x14e46c77);
        return BCME_OK;
    case WLC_GET_VERSION:
        if (len < 4) {
            return BCME_BUFTOOSHORT;
        }
        stl_le_p(buf, 1);
        return BCME_OK;
    case WLC_UP:
        s->up = true;
        return BCME_OK;
    case WLC_DOWN:
        s->up = false;
        return BCME_OK;
    case WLC_GET_BSSID:
    case WLC_GET_RSSI:
        return BCME_NOTASSOCIATED;
    case WLC_GET_SSID:
        memset(buf, 0, len);
        return BCME_OK;
    case WLC_GET_REVINFO:
        memset(buf, 0, len);
        if (len >= 68) {
            stl_le_p(buf, 0x14e4);          /* vendorid */
            stl_le_p(buf + 4, 0x4366);      /* deviceid */
            stl_le_p(buf + 8, 0x02040000);  /* radiorev */
            stl_le_p(buf + 12, CHIP_REV);   /* chiprev */
            stl_le_p(buf + 16, 35);         /* corerev */
            stl_le_p(buf + 20, 0x0629);     /* boardid */
            stl_le_p(buf + 24, 0x14e4);     /* boardvendor */
            stl_le_p(buf + 28, 0x1212);     /* boardrev */
            stl_le_p(buf + 32, 0x060ac642); /* driverrev */
            stl_le_p(buf + 36, 0);          /* ucoderev */
            stl_le_p(buf + 40, 1);          /* bus: USB */
            stl_le_p(buf + 44, CHIP_ID);    /* chipnum */
            stl_le_p(buf + 48, 8);          /* phytype: LCN */
            stl_le_p(buf + 52, 1);          /* phyrev */
            stl_le_p(buf + 56, 0);          /* anarev */
            stl_le_p(buf + 60, 8);          /* chippkg */
        }
        return BCME_OK;
    case WLC_SCAN:
        send_event(s, WLC_E_SCAN_COMPLETE, 0, 0, ifidx, 0, NULL, 0);
        return BCME_OK;
    case WLC_SCAN_RESULTS:
        memset(buf, 0, len);
        if (len < 12) {
            return BCME_BUFTOOSHORT;
        }
        stl_le_p(buf, 12);
        stl_le_p(buf + 4, 109);
        return BCME_OK;
    case WLC_GET_BANDLIST:
        memset(buf, 0, len);
        if (len >= 8) {
            stl_le_p(buf, 1);               /* one band */
            stl_le_p(buf + 4, 2);           /* WLC_BAND_2G */
        }
        return BCME_OK;
    case WLC_GET_VALID_CHANNELS:
        if (len < 4) {
            return BCME_BUFTOOSHORT;
        } else {
            uint32_t n = MIN(13, (len - 4) / 4);

            memset(buf, 0, len);
            stl_le_p(buf, n);
            for (uint32_t i = 0; i < n; i++) {
                stl_le_p(buf + 4 + 4 * i, i + 1);
            }
        }
        return BCME_OK;
    case WLC_GET_ASSOCLIST:
        memset(buf, 0, len);
        return BCME_OK;
    default:
        break;
    }
    if (cmd >= ARRAY_SIZE(s->ints)) {
        return BCME_UNSUPPORTED;
    }
    if (set) {
        /* plain "set integer" ioctls: remember the value for the paired GET */
        s->ints[cmd] = len >= 4 ? ldl_le_p(buf) : 0;
        return BCME_OK;
    }
    /* a GET ioctl number is its SET number - 1 for nearly all integer pairs */
    memset(buf, 0, len);
    if (len >= 4 && cmd + 1 < ARRAY_SIZE(s->ints)) {
        stl_le_p(buf, s->ints[cmd + 1]);
    }
    return BCME_OK;
}

static void bcm_ioctl_done(void *opaque)
{
    BCM43143State *s = opaque;

    s->resp_pending = false;
    s->resp_ready = true;
    s->notify = true;
    if (s->intr) {
        usb_wakeup(s->intr, 0);
    }
}

static void bcm_ctl_out(BCM43143State *s, const uint8_t *data, uint32_t length)
{
    uint32_t cmd, len, flags, dlen;
    bool set;
    uint8_t ifidx;
    int err;

    if (length < 16 || length > MAX_CTL) {
        bcm_log_hex(s, "ctl-out short/long", data, length);
        return;
    }
    cmd = ldl_le_p(data);
    len = ldl_le_p(data + 4);
    flags = ldl_le_p(data + 8);
    set = flags & CDCF_IOC_SET;
    ifidx = (flags >> CDCF_IOC_IF_SHIFT) & 0xf;
    dlen = length - 16;
    s->n_ioctl++;
    bcm_log(s, "ioctl #%u cmd=%u %s len=%#x flags=%#x id=%u if=%u dlen=%u",
            s->n_ioctl, cmd, set ? "SET" : "GET", len, flags,
            flags >> CDCF_IOC_ID_SHIFT, ifidx, dlen);
    if (cmd != WLC_GET_VAR && cmd != WLC_SET_VAR && dlen) {
        bcm_log_hex(s, "  data", data + 16, dlen);
    }

    memset(s->resp, 0, sizeof(s->resp));
    memcpy(s->resp, data, length);
    /* a query's buffer is as long as the host asked for */
    dlen = MAX(dlen, MIN(len & 0xffff, MAX_CTL - 16));
    err = dongle_ioctl(s, cmd, set, ifidx, s->resp + 16, dlen);
    flags &= ~CDCF_IOC_ERROR;
    if (err) {
        flags |= CDCF_IOC_ERROR;
        bcm_log(s, "  -> error %d", err);
    } else if (!set && cmd != WLC_GET_VAR) {
        bcm_log_hex(s, "  ->", s->resp + 16, MIN(dlen, 32));
    }
    stl_le_p(s->resp + 8, flags);
    stl_le_p(s->resp + 12, err);
    s->resp_len = 16 + dlen;

    if (s->ioctl_delay_us) {
        s->resp_pending = true;
        s->resp_ready = false;
        timer_mod(s->ioctl_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  (int64_t)s->ioctl_delay_us * 1000);
    } else {
        bcm_ioctl_done(s);
    }
}

/* ---- boot ROM ----------------------------------------------------------- */

static void bcm_reattach(void *opaque)
{
    BCM43143State *s = opaque;
    USBDevice *dev = USB_DEVICE(s);

    s->running = true;
    dev->usb_desc = &desc_run;
    usb_desc_init(dev);
    bcm_log(s, "dongle firmware running: attach as 0a5c:0bdc");
    usb_device_attach(dev, &error_abort);
}

/* DL_GO: the boot ROM jumps to the image; the module leaves the bus */
static void bcm_boot_done(void *opaque)
{
    BCM43143State *s = opaque;
    USBDevice *dev = USB_DEVICE(s);

    s->go_pending = false;
    bcm_log(s, "boot ROM starts the image: detach");
    usb_device_detach(dev);
    timer_mod(s->attach_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              (int64_t)s->reenum_delay_ms * 1000000);
}

static void bcm_dl_data(BCM43143State *s, const uint8_t *d, uint32_t len)
{
    if (s->dumpf) {
        fwrite(d, 1, len, s->dumpf);
        fflush(s->dumpf);
    }
    if (s->dl_bytes < sizeof(s->trx_hdr)) {
        uint32_t n = MIN(len, sizeof(s->trx_hdr) - s->dl_bytes);

        memcpy(s->trx_hdr + s->dl_bytes, d, n);
    }
    s->dl_bytes += len;
    if (s->dl_bytes >= sizeof(s->trx_hdr) && s->dl_state == DL_WAITING) {
        if (ldl_le_p(s->trx_hdr) != TRX_MAGIC) {
            s->dl_state = DL_BAD_HDR;
            bcm_log_hex(s, "download: bad TRX header", s->trx_hdr, 28);
        } else {
            s->trx_len = ldl_le_p(s->trx_hdr + 4);
            s->dl_state = DL_READY;
            bcm_log(s, "download: TRX len=%u crc=%#x flags=%#x", s->trx_len,
                    ldl_le_p(s->trx_hdr + 8), ldl_le_p(s->trx_hdr + 12));
        }
    }
    if (s->dl_state == DL_READY && s->dl_bytes >= s->trx_len) {
        s->dl_state = DL_RUNNABLE;
        bcm_log(s, "download: complete, %u bytes", s->dl_bytes);
    }
}

static uint32_t bcm_dl_cmd(BCM43143State *s, int req, uint8_t *data,
                           uint32_t length)
{
    uint8_t r[24] = { 0 };
    uint32_t n;

    switch (req) {
    case DL_GO:
        if (s->dl_state == DL_RUNNABLE && !s->running && !s->go_pending) {
            /* never from inside the request: the status stage must finish */
            s->go_pending = true;
            timer_mod(s->boot_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      (int64_t)MAX(s->boot_delay_ms, 1) * 1000000);
        }
        /* fall through */
    case DL_START:
        if (req == DL_START) {
            s->dl_state = DL_WAITING;
            s->dl_bytes = 0;
            s->trx_len = 0;
        }
        /* fall through */
    case DL_GETSTATE:
        stl_le_p(r, s->dl_state);
        stl_le_p(r + 4, s->dl_bytes);
        n = 8;
        break;
    case DL_GETVER:
    case DL_RESETCFG:
        stl_le_p(r, s->running ? POSTBOOT_ID : CHIP_ID);
        stl_le_p(r + 4, CHIP_REV);
        stl_le_p(r + 8, 0x70000);       /* ramsize */
        stl_le_p(r + 12, 0);            /* remapbase */
        stl_le_p(r + 16, 0);            /* boardtype */
        stl_le_p(r + 20, 0);            /* boardrev */
        n = 24;
        break;
    default:
        n = MIN(length, sizeof(r));
        break;
    }
    n = MIN(n, length);
    memcpy(data, r, n);
    bcm_log(s, "rdl req=%d len=%u -> state=%u bytes=%u running=%d", req,
            length, s->dl_state, s->dl_bytes, s->running);
    return n;
}

/* ---- USB ---------------------------------------------------------------- */

static void bcm_handle_reset(USBDevice *dev)
{
    BCM43143State *s = USB_BCM43143(dev);

    bcm_log(s, "usb reset");
    /* a bus reset does not restart the chip: download state survives */
}

static void bcm_handle_control(USBDevice *dev, USBPacket *p, int request,
                               int value, int index, int length, uint8_t *data)
{
    BCM43143State *s = USB_BCM43143(dev);
    int ret;

    ret = usb_desc_handle_control(dev, p, request, value, index, length, data);
    if (ret >= 0) {
        bcm_log(s, "std request=%#06x value=%#x index=%#x len=%d", request,
                value, index, length);
        return;
    }

    switch (request >> 8) {
    case 0xc1:      /* vendor, interface, IN: boot ROM */
    case 0xc0:
        p->actual_length = bcm_dl_cmd(s, request & 0xff, data, length);
        return;
    case 0x21:      /* class, interface, OUT: BCDC command */
        if ((request & 0xff) == 0) {
            if (!s->running) {
                bcm_log(s, "ctl-out while in the boot ROM: stall");
                break;
            }
            bcm_ctl_out(s, data, length);
            return;
        }
        break;
    case 0xa1:      /* class, interface, IN: BCDC response */
        if ((request & 0xff) == 1) {
            if (!s->resp_ready) {
                if (s->resp_pending) {
                    p->status = USB_RET_NAK;
                    return;
                }
                bcm_log(s, "ctl-in with no response: stall");
                break;
            }
            p->actual_length = MIN((uint32_t)length, s->resp_len);
            memcpy(data, s->resp, p->actual_length);
            s->resp_ready = false;
            return;
        }
        break;
    default:
        break;
    }
    bcm_log(s, "unhandled request=%#06x value=%#x index=%#x len=%d", request,
            value, index, length);
    p->status = USB_RET_STALL;
}

static void bcm_handle_data(USBDevice *dev, USBPacket *p)
{
    BCM43143State *s = USB_BCM43143(dev);
    g_autofree uint8_t *buf = NULL;
    BCMPkt *pkt;

    switch (p->pid) {
    case USB_TOKEN_OUT:
        if (p->ep->nr != 3) {
            break;
        }
        buf = g_malloc(p->iov.size ? p->iov.size : 1);
        usb_packet_copy(p, buf, p->iov.size);
        if (!s->running) {
            if (s->log_packets) {
                bcm_log(s, "dl-out len=%zu", p->iov.size);
            }
            bcm_dl_data(s, buf, p->iov.size);
        } else {
            s->n_tx++;
            bcm_log_hex(s, "tx", buf, p->iov.size);
        }
        return;
    case USB_TOKEN_IN:
        if (p->ep->nr == 1) {
            /* CDC notification: RESPONSE_AVAILABLE */
            uint8_t n[8] = { 0xa1, 0x01, 0, 0, 0, 0, 0, 0 };

            if (!s->notify) {
                p->status = USB_RET_NAK;
                return;
            }
            s->notify = false;
            usb_packet_copy(p, n, MIN(sizeof(n), p->iov.size));
            return;
        }
        if (p->ep->nr == 2) {
            pkt = QSIMPLEQ_FIRST(&s->rxq);
            if (!pkt) {
                p->status = USB_RET_NAK;
                return;
            }
            QSIMPLEQ_REMOVE_HEAD(&s->rxq, next);
            s->n_rx++;
            bcm_log(s, "rx to host len=%u (asked %zu)", pkt->len, p->iov.size);
            usb_packet_copy(p, pkt->data, MIN(pkt->len, p->iov.size));
            g_free(pkt);
            return;
        }
        break;
    default:
        break;
    }
    p->status = USB_RET_STALL;
}

static void bcm_realize(USBDevice *dev, Error **errp)
{
    BCM43143State *s = USB_BCM43143(dev);
    static const uint8_t zero[6];

    usb_desc_init(dev);
    s->intr = usb_ep_get(dev, USB_TOKEN_IN, 1);
    s->bulk_in = usb_ep_get(dev, USB_TOKEN_IN, 2);
    QSIMPLEQ_INIT(&s->rxq);
    if (!memcmp(s->mac.a, zero, 6)) {
        static const uint8_t def[6] = { 0x00, 0x90, 0x4c, 0x43, 0x14, 0x30 };

        memcpy(s->mac.a, def, 6);
    }
    if (!s->fwver) {
        s->fwver = g_strdup("wl0: Feb 26 2020 04:33:58 version 6.20.198.27 "
                            "(r724553) FWID 01-e39584b8\n");
    }
    if (s->log_path) {
        s->logf = fopen(s->log_path, "w");
        if (!s->logf) {
            error_setg_errno(errp, errno, "cannot open %s", s->log_path);
            return;
        }
    }
    if (s->fwdump_path) {
        s->dumpf = fopen(s->fwdump_path, "wb");
        if (!s->dumpf) {
            error_setg_errno(errp, errno, "cannot open %s", s->fwdump_path);
            return;
        }
    }
    s->boot_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, bcm_boot_done, s);
    s->ioctl_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, bcm_ioctl_done, s);
    s->attach_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, bcm_reattach, s);
    s->running = s->start_booted;
    if (s->running) {
        dev->usb_desc = &desc_run;
        usb_desc_init(dev);
    }
    s->dl_state = DL_WAITING;
    /* events a dongle sends before the host sets event_msgs: none */
}

static void bcm_unrealize(USBDevice *dev)
{
    BCM43143State *s = USB_BCM43143(dev);
    BCMPkt *pkt;

    timer_free(s->boot_timer);
    timer_free(s->ioctl_timer);
    timer_free(s->attach_timer);
    while ((pkt = QSIMPLEQ_FIRST(&s->rxq))) {
        QSIMPLEQ_REMOVE_HEAD(&s->rxq, next);
        g_free(pkt);
    }
    if (s->logf) {
        fclose(s->logf);
    }
    if (s->dumpf) {
        fclose(s->dumpf);
    }
    g_free(s->vm_rxq);
}

static int bcm_pre_save(void *opaque)
{
    BCM43143State *s = opaque;
    BCMPkt *pkt;
    uint32_t n = 0, o = 0;

    QSIMPLEQ_FOREACH(pkt, &s->rxq, next) {
        n += 4 + pkt->len;
    }
    g_free(s->vm_rxq);
    s->vm_rxq = g_malloc0(n ? n : 1);
    QSIMPLEQ_FOREACH(pkt, &s->rxq, next) {
        stl_le_p(s->vm_rxq + o, pkt->len);
        memcpy(s->vm_rxq + o + 4, pkt->data, pkt->len);
        o += 4 + pkt->len;
    }
    s->vm_rxq_len = n;
    s->vm_config = s->dev.configuration;
    return 0;
}

static int bcm_post_load(void *opaque, int version_id)
{
    BCM43143State *s = opaque;
    USBDevice *dev = &s->dev;
    BCMPkt *pkt;
    uint32_t o = 0;

    /* the new QEMU realized the module in boot ROM mode: put the saved personality back */
    dev->usb_desc = s->running ? &desc_run : NULL;
    if (dev->port && dev->state != USB_STATE_NOTATTACHED) {
        usb_desc_attach(dev);
        if (s->vm_config) {
            USBPacket p = { 0 };

            usb_desc_handle_control(dev, &p, DeviceOutRequest | USB_REQ_SET_CONFIGURATION,
                                    s->vm_config, 0, 0, NULL);
        }
    }
    while ((pkt = QSIMPLEQ_FIRST(&s->rxq))) {
        QSIMPLEQ_REMOVE_HEAD(&s->rxq, next);
        g_free(pkt);
    }
    while (o + 4 <= s->vm_rxq_len) {
        uint32_t len = ldl_le_p(s->vm_rxq + o);

        if (len > s->vm_rxq_len - o - 4) {
            return -EINVAL;
        }
        pkt = g_malloc(sizeof(*pkt) + len);
        pkt->len = len;
        memcpy(pkt->data, s->vm_rxq + o + 4, len);
        QSIMPLEQ_INSERT_TAIL(&s->rxq, pkt, next);
        o += 4 + len;
    }
    return 0;
}

static const VMStateDescription vmstate_bcm_var = {
    .name = "usb-bcm43143/var",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_BUFFER_UNSAFE(name, BCMVar, 1, VAR_NAME),
        VMSTATE_UINT32(len, BCMVar),
        VMSTATE_UINT8_ARRAY(val, BCMVar, VAR_VAL),
        VMSTATE_END_OF_LIST()
    }
};

/* The request log and the image dump (properties log, fwdump) are host files: a restored machine opens new ones. */
static const VMStateDescription vmstate_bcm43143 = {
    .name = "usb-bcm43143",
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save = bcm_pre_save,
    .post_load = bcm_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_USB_DEVICE(dev, BCM43143State),
        VMSTATE_BOOL(running, BCM43143State),
        VMSTATE_BOOL(go_pending, BCM43143State),
        VMSTATE_UINT32(dl_state, BCM43143State),
        VMSTATE_UINT32(dl_bytes, BCM43143State),
        VMSTATE_UINT32(trx_len, BCM43143State),
        VMSTATE_UINT8_ARRAY(trx_hdr, BCM43143State, 28),
        VMSTATE_TIMER_PTR(boot_timer, BCM43143State),
        VMSTATE_TIMER_PTR(attach_timer, BCM43143State),
        VMSTATE_UINT8_ARRAY(resp, BCM43143State, MAX_CTL),
        VMSTATE_UINT32(resp_len, BCM43143State),
        VMSTATE_BOOL(resp_ready, BCM43143State),
        VMSTATE_BOOL(resp_pending, BCM43143State),
        VMSTATE_BOOL(notify, BCM43143State),
        VMSTATE_TIMER_PTR(ioctl_timer, BCM43143State),
        VMSTATE_UINT32(n_ioctl, BCM43143State),
        VMSTATE_UINT32(n_tx, BCM43143State),
        VMSTATE_UINT32(n_rx, BCM43143State),
        VMSTATE_BOOL(up, BCM43143State),
        VMSTATE_UINT8_ARRAY(event_msgs, BCM43143State, 16),
        VMSTATE_STRUCT_ARRAY(vars, BCM43143State, NVARS, 1, vmstate_bcm_var, BCMVar),
        VMSTATE_UINT32(nvars, BCM43143State),
        VMSTATE_UINT32_ARRAY(ints, BCM43143State, 512),
        VMSTATE_INT32(vm_config, BCM43143State),
        VMSTATE_UINT32(vm_rxq_len, BCM43143State),
        VMSTATE_VBUFFER_ALLOC_UINT32(vm_rxq, BCM43143State, 1, NULL, vm_rxq_len),
        VMSTATE_END_OF_LIST()
    }
};

static const Property bcm_properties[] = {
    DEFINE_PROP_MACADDR("mac", BCM43143State, mac),
    DEFINE_PROP_STRING("log", BCM43143State, log_path),
    DEFINE_PROP_STRING("fwdump", BCM43143State, fwdump_path),
    DEFINE_PROP_STRING("fwver", BCM43143State, fwver),
    DEFINE_PROP_BOOL("booted", BCM43143State, start_booted, false),
    DEFINE_PROP_BOOL("strict", BCM43143State, strict, true),
    DEFINE_PROP_BOOL("log-packets", BCM43143State, log_packets, false),
    DEFINE_PROP_UINT32("ioctl-delay-us", BCM43143State, ioctl_delay_us, 0),
    DEFINE_PROP_UINT32("boot-delay-ms", BCM43143State, boot_delay_ms, 1),
    DEFINE_PROP_UINT32("reenum-delay-ms", BCM43143State, reenum_delay_ms, 300),
};

static void bcm_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    USBDeviceClass *uc = USB_DEVICE_CLASS(klass);

    uc->product_desc   = "Broadcom BCM43143 Wi-Fi module";
    uc->usb_desc       = &desc;
    uc->realize        = bcm_realize;
    uc->unrealize      = bcm_unrealize;
    uc->handle_attach  = usb_desc_attach;
    uc->handle_reset   = bcm_handle_reset;
    uc->handle_control = bcm_handle_control;
    uc->handle_data    = bcm_handle_data;
    dc->desc = "Broadcom BCM43143 USB Wi-Fi module (boot ROM + BCDC dongle)";
    dc->vmsd = &vmstate_bcm43143;
    device_class_set_props(dc, bcm_properties);
    set_bit(DEVICE_CATEGORY_NETWORK, dc->categories);
}

static const TypeInfo bcm_info = {
    .name          = TYPE_USB_BCM43143,
    .parent        = TYPE_USB_DEVICE,
    .instance_size = sizeof(BCM43143State),
    .class_init    = bcm_class_init,
};

static void bcm_register_types(void)
{
    type_register_static(&bcm_info);
}

type_init(bcm_register_types)
