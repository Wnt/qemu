/*
 * Apple Lisa COPS: keyboard, mouse, clock and soft power
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The COPS is a COP421 microcontroller on the I/O board, on port A of the
 * keyboard VIA, that the keyboard's own COPS talks to.  This models what
 * it says, not its microcode (see the Lisa Hardware Manual, section 2.5.4,
 * the boot ROM's COPSCMD and RSTSCAN, and LIBHW's DRIVERS and TIMERS):
 *
 * - To the CPU it sends bytes: a key code drrr nnnn (d = 1 for down), $00
 *   followed by the mouse's dx and dy, or $80 followed by a reset code: a
 *   keyboard id (<= $DF), $Ey and five clock bytes, $FB for the power
 *   switch, $FD for an unplugged keyboard.  Each byte goes on port A with
 *   an edge on CA1; the CPU reading it moves CA2, after which the next one
 *   comes.
 *
 * - From the CPU it takes commands: the CPU puts the byte in port A's
 *   output register, waits for CRDY (PB6) and turns port A to an output
 *   while the COPS reads it.  Here the command is taken when port A turns
 *   to an output, and CRDY toggles on every read of port B, which is all
 *   the senders' wait loops need.
 *
 * The clock counts tenths of a second; its year is (year - 1980) mod 16.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qemu/cutils.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/input/lisa_cops.h"
#include "system/runstate.h"
#include "system/system.h"
#include "system/rtc.h"
#include "migration/vmstate.h"
#include "trace.h"

/* ns between two bytes to the CPU */
#define COPS_BYTE_NS        (300 * SCALE_US)

#define CODE_RESET          0x80
#define CODE_POWER          0xfb
#define CODE_MOUSE_BUTTON   0x06    /* | $80 when down */

/* Lisa key codes of the US keyboard (drrr nnnn without d), 0 for none */
static const uint8_t lisa_keycodes[Q_KEY_CODE__MAX] = {
    [Q_KEY_CODE_NUM_LOCK] = 0x20,       /* Clear */
    [Q_KEY_CODE_KP_SUBTRACT] = 0x21,
    [Q_KEY_CODE_KP_ADD] = 0x22,
    [Q_KEY_CODE_KP_MULTIPLY] = 0x23,
    [Q_KEY_CODE_KP_7] = 0x24,
    [Q_KEY_CODE_KP_8] = 0x25,
    [Q_KEY_CODE_KP_9] = 0x26,
    [Q_KEY_CODE_KP_DIVIDE] = 0x27,
    [Q_KEY_CODE_KP_4] = 0x28,
    [Q_KEY_CODE_KP_5] = 0x29,
    [Q_KEY_CODE_KP_6] = 0x2a,
    [Q_KEY_CODE_KP_COMMA] = 0x2b,
    [Q_KEY_CODE_KP_DECIMAL] = 0x2c,
    [Q_KEY_CODE_KP_2] = 0x2d,
    [Q_KEY_CODE_KP_3] = 0x2e,
    [Q_KEY_CODE_KP_ENTER] = 0x2f,
    [Q_KEY_CODE_MINUS] = 0x40,
    [Q_KEY_CODE_EQUAL] = 0x41,
    [Q_KEY_CODE_BACKSLASH] = 0x42,
    [Q_KEY_CODE_P] = 0x44,
    [Q_KEY_CODE_BACKSPACE] = 0x45,
    [Q_KEY_CODE_MENU] = 0x46,           /* Enter */
    [Q_KEY_CODE_RET] = 0x48,
    [Q_KEY_CODE_KP_0] = 0x49,
    [Q_KEY_CODE_SLASH] = 0x4c,
    [Q_KEY_CODE_KP_1] = 0x4d,
    [Q_KEY_CODE_ALT_R] = 0x4e,          /* right Option */
    [Q_KEY_CODE_9] = 0x50,
    [Q_KEY_CODE_0] = 0x51,
    [Q_KEY_CODE_U] = 0x52,
    [Q_KEY_CODE_I] = 0x53,
    [Q_KEY_CODE_J] = 0x54,
    [Q_KEY_CODE_K] = 0x55,
    [Q_KEY_CODE_BRACKET_LEFT] = 0x56,
    [Q_KEY_CODE_BRACKET_RIGHT] = 0x57,
    [Q_KEY_CODE_M] = 0x58,
    [Q_KEY_CODE_L] = 0x59,
    [Q_KEY_CODE_SEMICOLON] = 0x5a,
    [Q_KEY_CODE_APOSTROPHE] = 0x5b,
    [Q_KEY_CODE_SPC] = 0x5c,
    [Q_KEY_CODE_COMMA] = 0x5d,
    [Q_KEY_CODE_DOT] = 0x5e,
    [Q_KEY_CODE_O] = 0x5f,
    [Q_KEY_CODE_E] = 0x60,
    [Q_KEY_CODE_6] = 0x61,
    [Q_KEY_CODE_7] = 0x62,
    [Q_KEY_CODE_8] = 0x63,
    [Q_KEY_CODE_5] = 0x64,
    [Q_KEY_CODE_R] = 0x65,
    [Q_KEY_CODE_T] = 0x66,
    [Q_KEY_CODE_Y] = 0x67,
    [Q_KEY_CODE_GRAVE_ACCENT] = 0x68,
    [Q_KEY_CODE_F] = 0x69,
    [Q_KEY_CODE_G] = 0x6a,
    [Q_KEY_CODE_H] = 0x6b,
    [Q_KEY_CODE_V] = 0x6c,
    [Q_KEY_CODE_C] = 0x6d,
    [Q_KEY_CODE_B] = 0x6e,
    [Q_KEY_CODE_N] = 0x6f,
    [Q_KEY_CODE_A] = 0x70,
    [Q_KEY_CODE_2] = 0x71,
    [Q_KEY_CODE_3] = 0x72,
    [Q_KEY_CODE_4] = 0x73,
    [Q_KEY_CODE_1] = 0x74,
    [Q_KEY_CODE_Q] = 0x75,
    [Q_KEY_CODE_S] = 0x76,
    [Q_KEY_CODE_W] = 0x77,
    [Q_KEY_CODE_TAB] = 0x78,
    [Q_KEY_CODE_Z] = 0x79,
    [Q_KEY_CODE_X] = 0x7a,
    [Q_KEY_CODE_D] = 0x7b,
    [Q_KEY_CODE_ALT] = 0x7c,            /* left Option */
    [Q_KEY_CODE_CAPS_LOCK] = 0x7d,      /* Alpha Lock */
    [Q_KEY_CODE_SHIFT] = 0x7e,
    [Q_KEY_CODE_SHIFT_R] = 0x7e,
    [Q_KEY_CODE_CTRL] = 0x7f,           /* Command (Apple) */
    [Q_KEY_CODE_CTRL_R] = 0x7f,
    [Q_KEY_CODE_META_L] = 0x7f,
    [Q_KEY_CODE_META_R] = 0x7f,
};

static void cops_send_next(LisaCopsState *s);

static void cops_queue(LisaCopsState *s, uint8_t byte)
{
    if (s->qcount == LISA_COPS_QUEUE) {
        qemu_log_mask(LOG_GUEST_ERROR, "lisa-cops: queue full, byte %02x "
                      "lost\n", byte);
        return;
    }
    s->queue[(s->qhead + s->qcount++) % LISA_COPS_QUEUE] = byte;
    if (!s->presenting && !timer_pending(s->timer)) {
        timer_mod(s->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  COPS_BYTE_NS);
    }
}

/* Put the next byte on port A and tell the VIA with an edge on CA1 */
static void cops_send_next(LisaCopsState *s)
{
    if (!s->qcount) {
        s->presenting = false;
        return;
    }
    s->out = s->queue[s->qhead];
    s->qhead = (s->qhead + 1) % LISA_COPS_QUEUE;
    s->qcount--;
    s->presenting = true;
    trace_lisa_cops_send(s->out);
    /*
     * positive edge: the VIA latches port A.  The byte stays there until
     * the CPU reads it (CA2, the handshake, goes to the COPS's SI): the
     * boot ROM holds the keyboard in reset and waits 1.7 s before it reads
     * the $80 and the keyboard id.
     */
    via6522_set_ca1(s->via, 0);
    via6522_set_ca1(s->via, 1);
}

static void cops_timer(void *opaque)
{
    LisaCopsState *s = opaque;

    /* the gap after a byte */
    cops_send_next(s);
}

/* The byte on port A is done with: the next one after a gap */
static void cops_byte_done(LisaCopsState *s)
{
    s->presenting = false;
    if (s->qcount) {
        timer_mod(s->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  COPS_BYTE_NS);
    } else {
        timer_del(s->timer);
    }
}

void lisa_cops_ca2(LisaCopsState *s, int level)
{
    if (!level && s->presenting) {
        /* the CPU read the byte */
        cops_byte_done(s);
    }
}

uint8_t lisa_cops_pa(LisaCopsState *s)
{
    return s->out;
}

bool lisa_cops_crdy(LisaCopsState *s)
{
    s->crdy = !s->crdy;
    return s->crdy;
}

void lisa_cops_kbd_reset(LisaCopsState *s, bool reset)
{
    if (s->kbd_reset && !reset) {
        /* the keyboard comes out of reset and says what it is */
        cops_queue(s, CODE_RESET);
        cops_queue(s, s->kbd_id);
    }
    s->kbd_reset = reset;
}

/* -------- clock -------- */

static int64_t cops_clock_tenths(LisaCopsState *s)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / (100 * SCALE_MS) +
           s->clock_offset;
}

/* Tenths since the start of 1980's day 1, from a struct tm */
static int64_t cops_tm_to_tenths(struct tm *tm)
{
    int64_t year = (tm->tm_year + 1900 - 1980) & 15;
    int64_t days = tm->tm_yday;

    return ((((year * 366 + days) * 24 + tm->tm_hour) * 60 + tm->tm_min) *
            60 + tm->tm_sec) * 10;
}

static void cops_send_clock(LisaCopsState *s)
{
    int64_t t = cops_clock_tenths(s);
    int tenths = t % 10;
    int sec = (t / 10) % 60;
    int min = (t / 600) % 60;
    int hour = (t / 36000) % 24;
    int day = (t / 864000) % 366 + 1;
    int year = (t / (864000LL * 366)) & 15;

    cops_queue(s, CODE_RESET);
    cops_queue(s, 0xe0 | year);
    cops_queue(s, ((day / 100) << 4) | ((day / 10) % 10));
    cops_queue(s, ((day % 10) << 4) | (hour / 10));
    cops_queue(s, ((hour % 10) << 4) | (min / 10));
    cops_queue(s, ((min % 10) << 4) | (sec / 10));
    cops_queue(s, ((sec % 10) << 4) | tenths);
}

static int bcd2(const uint8_t *n)
{
    return n[0] * 10 + n[1];
}

/*
 * The CPU wrote 16 nibbles: five of alarm, the year, three of day, then
 * hours, minutes, seconds and tenths.
 */
static void cops_set_clock(LisaCopsState *s)
{
    const uint8_t *n = s->clock_nibbles;
    int year, day, hour, min, sec, tenths;
    int64_t t;

    if (s->clock_count < 16) {
        return;
    }
    year = n[5];
    day = n[6] * 100 + n[7] * 10 + n[8];
    hour = bcd2(n + 9);
    min = bcd2(n + 11);
    sec = bcd2(n + 13);
    tenths = n[15];
    t = ((((int64_t)year * 366 + (day ? day - 1 : 0)) * 24 + hour) * 60 +
         min) * 60 + sec;
    t = t * 10 + tenths;
    s->clock_offset = t - qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) /
                      (100 * SCALE_MS);
}

/* -------- commands -------- */

static void cops_command(LisaCopsState *s, uint8_t cmd)
{
    trace_lisa_cops_command(cmd);
    if (s->presenting) {
        /*
         * The CPU drives port A to send a command: the COPS lets go of the
         * byte it held, which the CPU has not read, and sends it again
         * after a gap.  UniPlus's boot program leaves the last key's
         * release unread; the kernel's clock request comes next, and its
         * answer must not wait behind that byte for ever.
         */
        if (s->qcount < LISA_COPS_QUEUE) {
            s->qhead = (s->qhead + LISA_COPS_QUEUE - 1) % LISA_COPS_QUEUE;
            s->queue[s->qhead] = s->out;
            s->qcount++;
        }
        cops_byte_done(s);
    }
    if (cmd & 0x80) {
        return;     /* no operation */
    }
    switch (cmd >> 4) {
    case 0:
        if (cmd == 0x00) {
            s->port_on = true;
        } else if (cmd == 0x01) {
            s->port_on = false;
        } else if (cmd == 0x02) {
            cops_send_clock(s);
        }
        break;
    case 1:
        if (s->clock_set_mode && s->clock_count < 16) {
            s->clock_nibbles[s->clock_count++] = cmd & 15;
        }
        break;
    case 2:
        if (cmd & 0x08) {
            s->clock_set_mode = true;
            s->clock_count = 0;
        } else if (s->clock_set_mode) {
            s->clock_set_mode = false;
            cops_set_clock(s);
        }
        if (!(cmd & 0x04)) {
            /* the power goes off; with mode 3 it comes back on its timer */
            if ((cmd & 3) == 3) {
                qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
            } else {
                qemu_system_shutdown_request(SHUTDOWN_CAUSE_GUEST_SHUTDOWN);
            }
        }
        break;
    case 3:
    case 4:
        break;      /* keyboard lights */
    case 5:
        s->nmi_key = (s->nmi_key & 0x0f) | ((cmd & 15) << 4);
        s->nmi_key_set = true;
        break;
    case 6:
        s->nmi_key = (s->nmi_key & 0xf0) | (cmd & 15);
        s->nmi_key_set = true;
        break;
    case 7:
        s->mouse_on = cmd & 0x08;
        s->mouse_interval = cmd & 7;
        if (s->mouse_on) {
            timer_mod(s->mouse_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      MAX(s->mouse_interval, 1) * 4 * SCALE_MS);
        } else {
            timer_del(s->mouse_timer);
        }
        break;
    }
}

void lisa_cops_pa_written(LisaCopsState *s, uint8_t val, uint8_t ddr)
{
    if (ddr && !s->last_ddra) {
        cops_command(s, val);
    }
    s->last_ddra = ddr;
}

/* -------- mouse and keyboard -------- */

static void cops_mouse_timer(void *opaque)
{
    LisaCopsState *s = opaque;

    if (!s->mouse_on) {
        return;
    }
    if (s->mouse_dx || s->mouse_dy) {
        int dx = MIN(MAX(s->mouse_dx, -127), 127);
        int dy = MIN(MAX(s->mouse_dy, -127), 127);

        /* no new packet while the last one is still queued */
        if (s->qcount < 8) {
            cops_queue(s, 0x00);
            cops_queue(s, dx);
            cops_queue(s, dy);
            s->mouse_dx -= dx;
            s->mouse_dy -= dy;
        }
    }
    timer_mod(s->mouse_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              MAX(s->mouse_interval, 1) * 4 * SCALE_MS);
}

static void cops_input_event(DeviceState *dev, QemuConsole *src,
                             QemuInputEvent *evt)
{
    LisaCopsState *s = LISA_COPS(dev);
    uint8_t code;
    int qcode;

    switch (evt->type) {
    case INPUT_EVENT_KIND_KEY:
        qcode = qemu_input_linux_to_qcode(evt->key.key);
        code = qcode < Q_KEY_CODE__MAX ? lisa_keycodes[qcode] : 0;
        if (!code) {
            return;
        }
        if (evt->key.down && s->nmi_key_set && code == s->nmi_key) {
            qemu_irq_pulse(s->nmi);
        }
        cops_queue(s, code | (evt->key.down ? 0x80 : 0));
        break;
    case INPUT_EVENT_KIND_REL:
        if (evt->rel.axis == INPUT_AXIS_X) {
            s->mouse_dx += evt->rel.value;
        } else if (evt->rel.axis == INPUT_AXIS_Y) {
            s->mouse_dy += evt->rel.value;
        }
        break;
    case INPUT_EVENT_KIND_BTN:
        if (evt->btn.button == INPUT_BUTTON_LEFT &&
            evt->btn.down != s->mouse_button) {
            s->mouse_button = evt->btn.down;
            cops_queue(s, CODE_MOUSE_BUTTON | (evt->btn.down ? 0x80 : 0));
        }
        break;
    default:
        break;
    }
}

static const QemuInputHandler cops_input_handler = {
    .name = "Lisa keyboard and mouse",
    .mask = INPUT_EVENT_MASK_KEY | INPUT_EVENT_MASK_REL |
            INPUT_EVENT_MASK_BTN,
    .event = cops_input_event,
};

static void cops_powerdown(Notifier *n, void *opaque)
{
    LisaCopsState *s = container_of(n, LisaCopsState, powerdown);

    cops_queue(s, CODE_RESET);
    cops_queue(s, CODE_POWER);
}

static void lisa_cops_reset_hold(Object *obj, ResetType type)
{
    LisaCopsState *s = LISA_COPS(obj);

    s->qhead = s->qcount = 0;
    s->presenting = false;
    s->out = 0xff;
    s->crdy = false;
    s->last_ddra = 0;
    s->kbd_reset = false;
    s->port_on = true;
    s->mouse_on = false;
    s->mouse_dx = s->mouse_dy = 0;
    s->nmi_key_set = false;
    s->clock_set_mode = false;
    timer_del(s->timer);
    timer_del(s->mouse_timer);
}

static void lisa_cops_realize(DeviceState *dev, Error **errp)
{
    LisaCopsState *s = LISA_COPS(dev);
    struct tm tm;

    if (!s->via) {
        error_setg(errp, "lisa-cops: no VIA");
        return;
    }
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, cops_timer, s);
    s->mouse_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, cops_mouse_timer, s);
    s->input = qemu_input_handler_register(dev, &cops_input_handler);
    s->powerdown.notify = cops_powerdown;
    qemu_register_powerdown_notifier(&s->powerdown);

    /* the battery-backed clock starts at the -rtc time */
    qemu_get_timedate(&tm, 0);
    s->clock_offset = cops_tm_to_tenths(&tm) -
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) /
                      (100 * SCALE_MS);
}

static void lisa_cops_init(Object *obj)
{
    LisaCopsState *s = LISA_COPS(obj);

    qdev_init_gpio_out_named(DEVICE(obj), &s->nmi, "nmi", 1);
}

static int lisa_cops_post_load(void *opaque, int version_id)
{
    LisaCopsState *s = opaque;

    if (s->qhead < 0 || s->qhead >= LISA_COPS_QUEUE ||
        s->qcount < 0 || s->qcount > LISA_COPS_QUEUE ||
        s->clock_count < 0 || s->clock_count > 16) {
        return -EINVAL;
    }
    return 0;
}

static const VMStateDescription vmstate_lisa_cops = {
    .name = "lisa-cops",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = lisa_cops_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_ARRAY(queue, LisaCopsState, LISA_COPS_QUEUE),
        VMSTATE_INT32(qhead, LisaCopsState),
        VMSTATE_INT32(qcount, LisaCopsState),
        VMSTATE_UINT8(out, LisaCopsState),
        VMSTATE_BOOL(presenting, LisaCopsState),
        VMSTATE_TIMER_PTR(timer, LisaCopsState),
        VMSTATE_BOOL(crdy, LisaCopsState),
        VMSTATE_UINT8(last_ddra, LisaCopsState),
        VMSTATE_BOOL(kbd_reset, LisaCopsState),
        VMSTATE_BOOL(port_on, LisaCopsState),
        VMSTATE_BOOL(mouse_on, LisaCopsState),
        VMSTATE_UINT8(mouse_interval, LisaCopsState),
        VMSTATE_INT32(mouse_dx, LisaCopsState),
        VMSTATE_INT32(mouse_dy, LisaCopsState),
        VMSTATE_BOOL(mouse_button, LisaCopsState),
        VMSTATE_TIMER_PTR(mouse_timer, LisaCopsState),
        VMSTATE_UINT8(nmi_key, LisaCopsState),
        VMSTATE_BOOL(nmi_key_set, LisaCopsState),
        VMSTATE_INT64(clock_offset, LisaCopsState),
        VMSTATE_BOOL(clock_set_mode, LisaCopsState),
        VMSTATE_UINT8_ARRAY(clock_nibbles, LisaCopsState, 16),
        VMSTATE_INT32(clock_count, LisaCopsState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property lisa_cops_properties[] = {
    DEFINE_PROP_LINK("via", LisaCopsState, via, TYPE_VIA6522,
                     VIA6522State *),
    /* $BF: the final US layout */
    DEFINE_PROP_UINT8("keyboard-id", LisaCopsState, kbd_id, 0xbf),
};

static void lisa_cops_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->realize = lisa_cops_realize;
    dc->vmsd = &vmstate_lisa_cops;
    rc->phases.hold = lisa_cops_reset_hold;
    device_class_set_props(dc, lisa_cops_properties);
    set_bit(DEVICE_CATEGORY_INPUT, dc->categories);
}

static const TypeInfo lisa_cops_info = {
    .name = TYPE_LISA_COPS,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(LisaCopsState),
    .instance_init = lisa_cops_init,
    .class_init = lisa_cops_class_init,
};

static void lisa_cops_register_types(void)
{
    type_register_static(&lisa_cops_info);
}

type_init(lisa_cops_register_types)
