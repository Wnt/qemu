/*
 * HP "neptune" SoC (Color LaserJet MFP M477) control-panel serial link at
 * 0xE1B00000 (BSP device id 0x12, no IRQ source), with the smart control
 * panel on the other end: the M477's 4.3-inch colour touchscreen, which
 * reports project id 0x1c and a nonzero panel id. Stage 2 then derives panel
 * type 0x75 and main its panel enum 0x17, the
 * only enum whose CLCD timing entry
 * is 480x272; the other colour entries are 320x240.
 *
 * Recovered from stage 2
 * and main.
 * Both drivers address the block through "virtual
 * register" numbers 0x50..0x5a. Offsets from 0xE1B00000, 32-bit registers,
 * big-endian as the BE8 firmware sees them. V = seen in code, I = inferred.
 *
 *  +0x00 CTRL  RW  link configuration, storage only. Fields (V): 0x50 =
 *                  bits 31:25 (0x0c000000 written by both drivers), 0x51 =
 *                  bits 19:16 (written 0xa, 0xb, 0x3, 0x8 with delays: a
 *                  reset/enable sequence, I), 0x52 = bits 15:8, 0x53 = bits
 *                  7:0 (both 0 in stage 2). Every status read first clears
 *                  bits 24:23 with a read-modify-write (V; meaning unknown).
 *                  A change of bits 19:16 resets the panel's frame parser (I).
 *  +0x04 TX    W   bit 16 = go, bits 7:0 = byte to send (V: 0x56 writes
 *                  byte | 0x10000). One full-duplex byte exchange per write;
 *                  the panel's byte comes back in STATUS bits 23:16.
 *  +0x08 STAT  R   bits 7:0 (0x5a): bit 2 = ready,
 *                  bit 4 = done;
 *                  bits 15:8 (0x59): unused here, 0;
 *                  bits 23:16 (0x58): received byte, the firmware takes
 *                  (bits 23:16) >> 1, so the panel's 7-bit byte b sits there
 *                  as b << 1 (V). Exchanges complete instantly: STAT always
 *                  reads ready + done.
 *  +0x18 ?     RW  written by stage 2;
 *                  storage only.
 *  +0x1c LINE  RW  main's register id 7: bit 1 is cleared at the start of
 *                  the panel sync and set again afterwards:
 * a panel reset/enable line (I). A change
 *                  of bit 1 resets the panel's frame parser (I).
 *  +0x0c, +0x14, +0x20, +0x24  RW  main's register ids 0x0c, 0x14, 0x20,
 *                  0x24;
 *                  storage
 *                  only. Main's id 0x54
 *                  is not in the map and writes nothing.
 *  others          RAZ/WI, logged as unimplemented.
 *
 * Panel protocol (V, both drivers): the host sends a frame
 *     cmd, len, payload[len]
 * then a turnaround byte (main: XOR of the frame, except that frame 0x27
 * covers only its first 4 bytes; stage 2: 0x00, so the panel cannot insist
 * on the checksum), then 0x01, to which the panel answers with the command
 * byte (echo), then 0x7f once for the reply length L (main: L <= 0x37),
 * L times 0x7f for the data bytes and once more for the checksum
 * (cmd ^ L ^ data...) & 0x7f. While the host sends the frame and the
 * turnaround byte the panel answers 0x00 to the first byte of a frame
 * and 0x40 to the
 * following ones and to the turnaround byte (stage 2 needs bits 6:4 set in
 * the answer to the turnaround byte; main rejects 0x18 and 0xff). Any byte
 * that does not fit the reply phase starts a new frame (resynchronisation).
 *
 * Replies (V = layout from the firmware's use of the bytes, values I):
 *   0x01 info     4 bytes: project id, sw rev, mode (0x40 = panel in its
 *                 boot loader, which makes both drivers send 0x6d/0x6c to
 *                 start the application: we answer 0 = application
 *                 running), misc. Defaults 0x1c, 0x06, 0x00, 0x00.
 *   0x32 panel id 4 bytes: panel id (nonzero for the 4.3-inch panel; default
 *                 1), then bytes that matter only when the id is 0.
 *   0x30 keys     8 bytes of key bitmap, 7 keys per byte, a clear bit =
 *                 pressed: all 0x7f = nothing
 *                 pressed.
 *   0x58 (main)   1 byte status, 0 = accepted.
 *   0x02 status   1 byte of attention bits, read by main's panel task:
 * bit 5 = touch data
 *                 waiting (main then sends 0x33 at once), bit 0 = key
 *                 bitmap changed (0x31), bits 1/3 = panel wants a resync,
 *                 bit 2, bit 4 = other requests. A reply length other than 1
 *                 counts as "nothing" (before input support the model sent
 *                 no data).
 *   0x33 touch    touch records: the 7-bit data bytes are
 *                 an LSB-first bit stream
 *                 of 5-byte records: x u16 LE, y u16
 *                 LE, flags (bits 1:0 = 0 down, 1 move/hold, 2 up).
 *                 Coordinates are raw digitizer units 0..0xffff, mapped
 *                 by the firmware to pixels or to five soft keys (see
 *                 HPNTouchLayout below).
 *                 A key press is down + up on the same key,
 *                 a screen tap is down
 *                 + up. No data = no touch event.
 *   others        no data. The first occurrence of each command is logged
 *                 (-d unimp) so missing replies can be found.
 *
 * Attention interrupt (V): the panel asks for service through BSP device
 * 0x30 = IRQ source 0x73 (intc line 21 on board 0xf).
 * The handler masks the source and clears
 * CTRL bit 6
 * and wakes the panel task, which reads status 0x02 (and
 * 0x33) and then sets bit 6 again and unmasks. Without the
 * interrupt main does not talk to the panel at all once the UI runs. The
 * model drives the line high while a queued record is due and CTRL bit 6
 * is set (level; a timer on QEMU_CLOCK_VIRTUAL raises it when the head
 * record's time comes).
 *
 * Input injection (QOM, e.g. QMP qom-set /machine/panel input "touch 240
 * 136"): commands, separated by ';':
 *     [at=NS | after=NS] touch X Y [hold=NS]   tap at pixel (X,Y): down,
 *                                              then up hold ns later
 *                                              (default tap-ns, 100 ms)
 *     [at=..] down|move|up X Y                 one record at pixel (X,Y)
 *     [at=..] key N|NAME [hold=NS]             press soft key 1..5 (names
 *                                              in hpn_panel_keys[])
 *     [at=..] raw RX RY FLAGS                  one raw digitizer record
 * Every record gets a delivery time on QEMU_CLOCK_VIRTUAL: at=NS
 * (absolute), after=NS (relative), default now + 1 ns; later records of
 * one command follow the earlier ones. Records are queued (FIFO, times
 * clamped to be non-decreasing, at most HPN_PANEL_EVQ) and are visible
 * to the guest only through its own polls: a record whose time has come
 * sets status bit 5 and is handed out, one per 0x33 reply. Deterministic
 * under -icount: the poll is a guest MMIO access at an exact instruction
 * count, the delivery time is virtual, so a given queue gives the same
 * run. Inject while the VM is stopped (QMP stop / gdb) to make "now" an
 * exact instruction count; the harness
 * does that. Record/replay: QMP commands are not in the replay log, so
 * the device keeps its own: property input-log=FILE appends one line per
 * queued record ("at=NS raw RX RY FLAGS", a valid command) and one
 * comment line per delivery; property input-script=FILE queues such
 * lines at realize, so a replay (or any rerun) started with
 * input-script=<the record run's input-log> sees the same input at the
 * same instructions without QMP. The queue is in vmstate (subsection,
 * only sent when input was ever queued, so older snapshots still load).
 * Read-only counters: pending, injected, delivered, polls (status polls);
 * vclock = QEMU_CLOCK_VIRTUAL now (ns).
 *
 * Pointer input (property abs-input=on, off by default): the device is
 * then also an absolute pointer of QEMU's input layer (the one console of
 * the machine is the LCD), so a display front end that sends a pointer
 * (-display dbus: Mouse.SetAbsPosition / Press / Release, a VNC client,
 * QMP input-send-event) touches the panel. The left button is the
 * finger: button down queues a down record at the pointer position, a
 * move while it is down a move record, button up an up record; moves
 * with the button up are a hovering pointer and queue nothing. The
 * position scales the axis range onto the width x height pixels, the
 * pixel becomes raw digitizer units as for "down X Y". Records are due at
 * once (now + 1 ns), with two limits that keep the firmware's panel task
 * in step with a fast pointer: an up record comes no sooner than
 * abs-hold-ns after its down (default 60 ms; a click's press and release
 * arrive within the same millisecond), and move records are at least
 * abs-move-ns apart (default 20 ms) and are dropped rather than queued
 * when the queue is nearly full; the up record carries the last position
 * in any case. Host input arrives at host times, so this is for a
 * real-time unit, not for a deterministic run. Read-only counters:
 * abs-records (records queued from pointer input), abs-dropped (moves
 * not queued). Not migrated: a restore starts with the finger up.
 *
 * Harness stepping (not guest-visible): writing pause-at=NS (virtual,
 * absolute; 0 cancels) arms a QEMU_CLOCK_VIRTUAL timer that stops the VM
 * (runstate paused, QMP STOP event) when the virtual clock reaches NS. Under
 * -icount that is an exact instruction count, so "inject, run 2 s of guest
 * time, screenshot" is reproducible; a host-timed QMP stop is not. Without
 * -icount the stop is requested from the main loop instead (not exact).
 * The timer is not migrated (re-arm after a restore).
 *
 * Not modelled: the five panel-ID GPIO pins,
 * the CLCD controller and framebuffer,
 * the key bitmap command 0x31 (status bit 0; the 4.3-inch panel's keys
 * are touch areas), multi-touch, the panel's backlight.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qemu/cutils.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qapi/qapi-builtin-type-infos.h"
#include "system/runstate.h"
#include "exec/icount.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "qom/object.h"
#include "ui/console.h"
#include "ui/input.h"
#include "trace.h"

#define TYPE_HP_NEPTUNE_PANEL "hp-neptune-panel"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptunePanelState, HP_NEPTUNE_PANEL)

#define HPN_PANEL_MMIO_SIZE 0x1000
#define HPN_PANEL_IDLE      0x00   /* answer to a frame's first byte */
#define HPN_PANEL_BUSY      0x40   /* answer while receiving a frame */
#define HPN_PANEL_STAT_OK   0x14
#define HPN_PANEL_FRAME_MAX 260
#define HPN_PANEL_REPLY_MAX 0x37
#define HPN_PANEL_EVQ       64     /* queued touch records */
#define HPN_PANEL_ST_TOUCH  0x20   /* status bit: touch data waiting */

/*
 * Digitizer -> pixel mapping of the firmware. It has two layouts,
 * chosen by the panel word project << 8 | panel id: 0x1c00
 * (project 0x1c, panel id 0) = layout A, anything else = layout B. The
 * 4.3-inch panel (id != 0, type 0x75) uses B.
 *   screen: pixel = (raw - lo) * 32767 / span (0 below lo, 32767 above
 *           hi), then times width resp. height / 32767.0f, truncated.
 *   keys:   A: x 1..6700, keys 1..5 = y bands from the top;
 *           B: y > 58000 (below the LCD), keys 1..5 = x bands from the left.
 */
typedef struct HPNTouchLayout {
    uint32_t x_lo, x_hi, x_span, y_lo, y_hi, y_span;
    uint16_t key_x[6], key_y[6];    /* middle of each key area, [1..5] */
} HPNTouchLayout;

static const HPNTouchLayout hpn_layout_a = {
    9191, 64213, 55023, 2628, 62282, 59655,
    { 0, 3350, 3350, 3350, 3350, 3350 },
    { 0, 9500, 21500, 32000, 44500, 55000 },
};

static const HPNTouchLayout hpn_layout_b = {
    1619, 64610, 63000, 3500, 57585, 54086,
    { 0, 11900, 22900, 33100, 45620, 55000 },
    { 0, 61000, 61000, 61000, 61000, 61000 },
};

/*
 * Soft keys 1..5 by name (M477 4.3-inch panel, layout B, the strip below
 * the LCD; checked in the emulator: key 1 leaves the help screen, key 3
 * opens the home screen from the wizard, key 5 opens help). Keys 2 and 4
 * did nothing on the screens tried. "keyN" also works.
 */
static const char *const hpn_panel_keys[6] = {
    NULL, "back", "key2", "home", "key4", "help",
};

enum {
    PS_FRAME = 0,   /* collecting cmd, len, payload */
    PS_TURN,        /* next byte = checksum / turnaround */
    PS_ECHO,        /* expecting 0x01 -> answer the command byte */
    PS_LEN,         /* expecting 0x7f -> answer the reply length */
    PS_DATA,        /* expecting 0x7f -> answer reply[pos] */
    PS_CSUM,        /* expecting 0x7f -> answer the checksum */
};

struct HPNeptunePanelState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    qemu_irq irq;
    QEMUTimer *ev_timer;

    /* properties: what the panel reports */
    uint8_t project_id;
    uint8_t sw_rev;
    uint8_t panel_id;
    uint8_t misc;

    /* registers */
    uint32_t ctrl;
    uint32_t tx;
    uint32_t reg18;
    uint32_t reg0c, reg14, reg1c, reg20, reg24;
    uint8_t rx;             /* 7-bit byte returned by the last exchange */

    /* panel state */
    uint8_t state;
    uint8_t cmd;
    uint16_t flen;          /* bytes of the current frame received */
    uint16_t need;          /* frame length (2 + len) once known */
    uint8_t rlen;
    uint8_t rpos;
    uint8_t rsum;
    uint8_t reply[HPN_PANEL_REPLY_MAX];
    uint32_t frames;
    uint8_t seen[32];       /* commands already logged (bitmap) */

    /* input queue (vmstate subsection) */
    int64_t ev_at[HPN_PANEL_EVQ];
    uint16_t ev_x[HPN_PANEL_EVQ];
    uint16_t ev_y[HPN_PANEL_EVQ];
    uint8_t ev_flag[HPN_PANEL_EVQ];
    uint32_t ev_head;
    uint32_t ev_count;
    uint32_t injected;
    uint32_t delivered;
    uint32_t polls;

    /* properties */
    uint32_t width, height;
    uint64_t tap_ns;
    char *input_log;
    char *input_script;
    FILE *logf;
    QEMUTimer *pause_timer;     /* not migrated: a harness control */
    int64_t pause_at;

    /* pointer input (property abs-input; host side, not migrated) */
    bool abs_input;
    uint64_t abs_hold_ns;
    uint64_t abs_move_ns;
    QemuInputHandlerState *abs_handler;
    uint16_t *abs_rx;           /* pixel column -> raw x */
    uint16_t *abs_ry;           /* pixel row -> raw y */
    int abs_x, abs_y;           /* last position, 0..INPUT_EVENT_ABS_MAX */
    bool abs_btn;               /* left button as last reported */
    bool abs_moved;             /* position changed since the last sync */
    bool abs_down;              /* a down record is queued or delivered */
    int64_t abs_down_at;
    int64_t abs_move_at;
    uint32_t abs_records;
    uint32_t abs_dropped;
};

static int64_t hpn_panel_now(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static void hpn_panel_logf(HPNeptunePanelState *s, const char *fmt, ...)
    G_GNUC_PRINTF(2, 3);

static void hpn_panel_logf(HPNeptunePanelState *s, const char *fmt, ...)
{
    va_list ap;

    if (!s->logf) {
        return;
    }
    va_start(ap, fmt);
    vfprintf(s->logf, fmt, ap);
    va_end(ap);
    fflush(s->logf);
}

static void hpn_panel_pause_cb(void *opaque)
{
    HPNeptunePanelState *s = opaque;

    trace_hpn_panel_pause(s->pause_at, hpn_panel_now());
    s->pause_at = 0;
    if (icount_enabled()) {
        /*
         * With -icount the timer runs in the vCPU thread at the slice
         * boundary for this deadline: stop right here, an exact
         * instruction count.
         */
        vm_stop(RUN_STATE_PAUSED);
    } else {
        /*
         * Without -icount (e.g. qtest, where clock_step runs the timer
         * from the qtest handler) a synchronous stop from a timer callback
         * can deadlock; ask the main loop instead (the stop is then not
         * instruction-exact, but nothing is without -icount).
         */
        qemu_system_vmstop_request_prepare();
        qemu_system_vmstop_request(RUN_STATE_PAUSED);
    }
}

static void hpn_panel_get_vclock(Object *obj, Visitor *v, const char *name,
                                 void *opaque, Error **errp)
{
    uint64_t now = hpn_panel_now();

    visit_type_uint64(v, name, &now, errp);
}

static void hpn_panel_get_pause_at(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    HPNeptunePanelState *s = HP_NEPTUNE_PANEL(obj);
    uint64_t at = s->pause_at;

    visit_type_uint64(v, name, &at, errp);
}

static void hpn_panel_set_pause_at(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    HPNeptunePanelState *s = HP_NEPTUNE_PANEL(obj);
    uint64_t at;

    if (!visit_type_uint64(v, name, &at, errp)) {
        return;
    }
    if (at && (int64_t)at <= hpn_panel_now()) {
        error_setg(errp, "hp-neptune-panel: pause-at %" PRIu64 " is not in "
                   "the future (vclock %" PRId64 ")", at, hpn_panel_now());
        return;
    }
    s->pause_at = at;
    if (at) {
        timer_mod(s->pause_timer, at);
    } else {
        timer_del(s->pause_timer);
    }
}

static const HPNTouchLayout *hpn_panel_layout(HPNeptunePanelState *s)
{
    return s->project_id == 0x1c && s->panel_id == 0 ? &hpn_layout_a
                                                     : &hpn_layout_b;
}

static bool hpn_panel_ready(HPNeptunePanelState *s)
{
    return s->ev_count && s->ev_at[s->ev_head] <= hpn_panel_now();
}

#define HPN_PANEL_CTRL_IEN  0x40   /* CTRL bit 6: attention interrupt on */

static void hpn_panel_update_irq(HPNeptunePanelState *s)
{
    bool ready = hpn_panel_ready(s);

    if (s->ev_count && !ready) {
        timer_mod(s->ev_timer, s->ev_at[s->ev_head]);
    } else {
        timer_del(s->ev_timer);
    }
    qemu_set_irq(s->irq, ready && (s->ctrl & HPN_PANEL_CTRL_IEN));
}

static void hpn_panel_ev_timer_cb(void *opaque)
{
    hpn_panel_update_irq(opaque);
}

/* firmware mapping, raw -> pixel*/
static uint32_t hpn_ts_pixel(uint32_t raw, uint32_t lo, uint32_t hi,
                             uint32_t span, uint32_t size)
{
    uint32_t norm;
    float scale = (float)size / 32767.0f;

    if (raw < lo) {
        norm = 0;
    } else if (raw > hi) {
        norm = 0x7fff;
    } else {
        norm = (raw - lo) * 0x7fffu / span;
    }
    return (uint32_t)((float)norm * scale);
}

/* raw value in the middle of the run of raw values that map to pixel p */
static int hpn_ts_raw(uint32_t p, uint32_t lo, uint32_t hi, uint32_t span,
                      uint32_t size)
{
    int first = -1, last = -1;

    for (uint32_t r = lo; r <= hi; r++) {
        if (hpn_ts_pixel(r, lo, hi, span, size) == p) {
            if (first < 0) {
                first = r;
            }
            last = r;
        }
    }
    return first < 0 ? -1 : (first + last) / 2;
}

static bool hpn_panel_queue(HPNeptunePanelState *s, int64_t at, uint16_t x,
                            uint16_t y, uint8_t flag, Error **errp)
{
    uint32_t i;

    if (s->ev_count >= HPN_PANEL_EVQ) {
        error_setg(errp, "hp-neptune-panel: input queue full (%d)",
                   HPN_PANEL_EVQ);
        return false;
    }
    if (s->ev_count) {
        uint32_t tail = (s->ev_head + s->ev_count - 1) % HPN_PANEL_EVQ;
        at = MAX(at, s->ev_at[tail]);
    }
    i = (s->ev_head + s->ev_count) % HPN_PANEL_EVQ;
    s->ev_at[i] = at;
    s->ev_x[i] = x;
    s->ev_y[i] = y;
    s->ev_flag[i] = flag & 3;
    s->ev_count++;
    s->injected++;
    hpn_panel_update_irq(s);
    trace_hpn_panel_input_queue(at, x, y, flag);
    hpn_panel_logf(s, "at=%" PRId64 " raw %u %u %u  # queued vclock=%" PRId64
                   "\n", at, x, y, flag & 3, hpn_panel_now());
    return true;
}

/*
 * Pointer input. Events of one report (a position, a button) arrive
 * through the event callback and take effect at the sync that follows.
 */
static void hpn_panel_abs_event(DeviceState *dev, QemuConsole *src,
                                QemuInputEvent *evt)
{
    HPNeptunePanelState *s = HP_NEPTUNE_PANEL(dev);

    switch (evt->type) {
    case INPUT_EVENT_KIND_ABS:
        if (evt->abs.axis == INPUT_AXIS_X) {
            s->abs_x = evt->abs.value;
        } else if (evt->abs.axis == INPUT_AXIS_Y) {
            s->abs_y = evt->abs.value;
        }
        s->abs_moved = true;
        break;
    case INPUT_EVENT_KIND_BTN:
        if (evt->btn.button == INPUT_BUTTON_LEFT) {
            s->abs_btn = evt->btn.down;
        }
        break;
    default:
        break;
    }
}

/* axis value 0..INPUT_EVENT_ABS_MAX -> pixel 0..size-1 (rounding up undoes
 * the rounding down of a front end that scaled a pixel onto the axis) */
static uint32_t hpn_panel_abs_pixel(int value, uint32_t size)
{
    int64_t v = MIN(MAX(value, 0), INPUT_EVENT_ABS_MAX);
    uint32_t p = (v * size + INPUT_EVENT_ABS_MAX - 1) / INPUT_EVENT_ABS_MAX;

    return MIN(p, size - 1);
}

/* -> the time the record is due (the queue keeps records in order, so it
 * can be later than asked for), or `at` when the queue is full */
static int64_t hpn_panel_abs_record(HPNeptunePanelState *s, int64_t at,
                                    uint8_t flag)
{
    uint16_t rx = s->abs_rx[hpn_panel_abs_pixel(s->abs_x, s->width)];
    uint16_t ry = s->abs_ry[hpn_panel_abs_pixel(s->abs_y, s->height)];

    if (!hpn_panel_queue(s, at, rx, ry, flag, NULL)) {
        s->abs_dropped++;
        return at;
    }
    s->abs_records++;
    return s->ev_at[(s->ev_head + s->ev_count - 1) % HPN_PANEL_EVQ];
}

static void hpn_panel_abs_sync(DeviceState *dev)
{
    HPNeptunePanelState *s = HP_NEPTUNE_PANEL(dev);
    int64_t now = hpn_panel_now();

    if (s->abs_btn && !s->abs_down) {
        if (s->ev_count >= HPN_PANEL_EVQ - 1) {     /* room for the up too */
            s->abs_dropped++;
        } else {
            s->abs_down = true;
            s->abs_down_at = hpn_panel_abs_record(s, now + 1, 0);
            s->abs_move_at = now + 1;
        }
    } else if (!s->abs_btn && s->abs_down) {
        s->abs_down = false;
        hpn_panel_abs_record(s, MAX(now + 1, s->abs_down_at +
                                    (int64_t)s->abs_hold_ns), 2);
    } else if (s->abs_down && s->abs_moved) {
        if (now - s->abs_move_at < (int64_t)s->abs_move_ns ||
            s->ev_count >= HPN_PANEL_EVQ - 2) {
            s->abs_dropped++;
        } else {
            s->abs_move_at = now;
            hpn_panel_abs_record(s, now + 1, 1);
        }
    }
    s->abs_moved = false;
}

static const QemuInputHandler hpn_panel_abs_handler = {
    .name  = "hp-neptune-panel touch",
    .mask  = INPUT_EVENT_MASK_BTN | INPUT_EVENT_MASK_ABS,
    .event = hpn_panel_abs_event,
    .sync  = hpn_panel_abs_sync,
};

/*
 * pixel -> raw for every column or row: as hpn_ts_raw (the middle of the
 * run of raw values the firmware maps to the pixel), in one pass over the
 * raw range instead of one per pixel.
 */
static uint16_t *hpn_panel_abs_table(uint32_t lo, uint32_t hi, uint32_t span,
                                     uint32_t size)
{
    uint16_t *t = g_new(uint16_t, size);
    g_autofree uint32_t *first = g_new0(uint32_t, size);
    g_autofree uint32_t *last = g_new0(uint32_t, size);
    uint32_t mid = (lo + hi) / 2;

    for (uint32_t r = lo; r <= hi; r++) {
        uint32_t p = hpn_ts_pixel(r, lo, hi, span, size);

        if (p < size) {
            if (!first[p]) {
                first[p] = r;
            }
            last[p] = r;
        }
    }
    for (uint32_t p = 0; p < size; p++) {
        if (first[p]) {
            mid = (first[p] + last[p]) / 2;
        }
        t[p] = mid;         /* a pixel no raw value maps to: its neighbour */
    }
    return t;
}

static bool hpn_panel_parse_u64(const char *str, uint64_t *v, Error **errp)
{
    if (qemu_strtou64(str, NULL, 0, v) < 0) {
        error_setg(errp, "hp-neptune-panel: bad number '%s'", str);
        return false;
    }
    return true;
}

/* one command (see the header); 'now' = default delivery time */
static bool hpn_panel_command(HPNeptunePanelState *s, char *cmd,
                              bool need_at, Error **errp)
{
    g_auto(GStrv) all = NULL;
    const char *tok[16];
    int64_t at = hpn_panel_now() + 1;
    uint64_t hold = s->tap_ns, v[3];
    bool have_at = false;
    char *hash = strchr(cmd, '#');
    int n = 0, i = 0, nargs = 0;
    const char *verb;
    const char *args[3];
    const HPNTouchLayout *L = hpn_panel_layout(s);

    if (hash) {
        *hash = 0;
    }
    all = g_strsplit_set(g_strstrip(cmd), " \t", -1);
    for (int j = 0; all[j]; j++) {
        if (*all[j]) {
            if (n >= ARRAY_SIZE(tok)) {
                error_setg(errp, "hp-neptune-panel: too many words");
                return false;
            }
            tok[n++] = all[j];
        }
    }
    if (!n) {
        return true;
    }
    for (; i < n; i++) {
        if (g_str_has_prefix(tok[i], "at=")) {
            if (!hpn_panel_parse_u64(tok[i] + 3, &v[0], errp)) {
                return false;
            }
            at = v[0];
            have_at = true;
        } else if (g_str_has_prefix(tok[i], "after=")) {
            if (!hpn_panel_parse_u64(tok[i] + 6, &v[0], errp)) {
                return false;
            }
            at = hpn_panel_now() + v[0];
            have_at = true;
        } else {
            break;
        }
    }
    if (need_at && !have_at) {
        error_setg(errp, "hp-neptune-panel: script line needs at=NS");
        return false;
    }
    if (i >= n) {
        error_setg(errp, "hp-neptune-panel: missing command");
        return false;
    }
    verb = tok[i++];
    for (; i < n; i++) {
        if (g_str_has_prefix(tok[i], "hold=")) {
            if (!hpn_panel_parse_u64(tok[i] + 5, &hold, errp)) {
                return false;
            }
        } else if (nargs < 3) {
            args[nargs++] = tok[i];
        } else {
            error_setg(errp, "hp-neptune-panel: too many arguments");
            return false;
        }
    }

    if (!strcmp(verb, "key")) {
        uint64_t k = 0;

        if (nargs != 1) {
            error_setg(errp, "hp-neptune-panel: key needs one argument");
            return false;
        }
        for (k = 1; k < ARRAY_SIZE(hpn_panel_keys); k++) {
            if (!strcmp(args[0], hpn_panel_keys[k])) {
                break;
            }
        }
        if (k >= ARRAY_SIZE(hpn_panel_keys)) {
            const char *num = g_str_has_prefix(args[0], "key") ?
                              args[0] + 3 : args[0];

            if (qemu_strtou64(num, NULL, 0, &k) < 0 || k < 1 ||
                k >= ARRAY_SIZE(hpn_panel_keys)) {
                error_setg(errp, "hp-neptune-panel: unknown key '%s'",
                           args[0]);
                return false;
            }
        }
        return hpn_panel_queue(s, at, L->key_x[k], L->key_y[k], 0, errp) &&
               hpn_panel_queue(s, at + hold, L->key_x[k], L->key_y[k], 2,
                               errp);
    }
    if (!strcmp(verb, "raw")) {
        if (nargs != 3) {
            error_setg(errp, "hp-neptune-panel: raw needs RX RY FLAGS");
            return false;
        }
        for (int j = 0; j < 3; j++) {
            if (!hpn_panel_parse_u64(args[j], &v[j], errp)) {
                return false;
            }
        }
        if (v[0] > 0xffff || v[1] > 0xffff || v[2] > 3) {
            error_setg(errp, "hp-neptune-panel: raw value out of range");
            return false;
        }
        return hpn_panel_queue(s, at, v[0], v[1], v[2], errp);
    }
    if (!strcmp(verb, "touch") || !strcmp(verb, "down") ||
        !strcmp(verb, "move") || !strcmp(verb, "up")) {
        int rx, ry;

        if (nargs != 2 || !hpn_panel_parse_u64(args[0], &v[0], errp) ||
            !hpn_panel_parse_u64(args[1], &v[1], errp)) {
            if (errp && !*errp) {
                error_setg(errp, "hp-neptune-panel: %s needs X Y", verb);
            }
            return false;
        }
        if (v[0] >= s->width || v[1] >= s->height) {
            error_setg(errp, "hp-neptune-panel: pixel (%" PRIu64 ",%" PRIu64
                       ") outside %ux%u", v[0], v[1], s->width, s->height);
            return false;
        }
        rx = hpn_ts_raw(v[0], L->x_lo, L->x_hi, L->x_span, s->width);
        ry = hpn_ts_raw(v[1], L->y_lo, L->y_hi, L->y_span, s->height);
        if (rx < 0 || ry < 0) {
            error_setg(errp, "hp-neptune-panel: no raw value for pixel");
            return false;
        }
        if (!strcmp(verb, "touch")) {
            return hpn_panel_queue(s, at, rx, ry, 0, errp) &&
                   hpn_panel_queue(s, at + hold, rx, ry, 2, errp);
        }
        return hpn_panel_queue(s, at, rx, ry,
                               verb[0] == 'd' ? 0 : verb[0] == 'm' ? 1 : 2,
                               errp);
    }
    error_setg(errp, "hp-neptune-panel: unknown command '%s'", verb);
    return false;
}

static bool hpn_panel_commands(HPNeptunePanelState *s, const char *str,
                               const char *seps, bool need_at, Error **errp)
{
    g_auto(GStrv) cmds = g_strsplit_set(str, seps, -1);

    for (int i = 0; cmds[i]; i++) {
        if (!hpn_panel_command(s, cmds[i], need_at, errp)) {
            return false;
        }
    }
    return true;
}

static void hpn_panel_set_input(Object *obj, const char *value, Error **errp)
{
    hpn_panel_commands(HP_NEPTUNE_PANEL(obj), value, ";\n", false, errp);
}

static char *hpn_panel_get_input(Object *obj, Error **errp)
{
    return g_strdup("");
}

/* 7-bit reply bytes carrying a little-endian bit stream of the record */
static int hpn_panel_touch_reply(HPNeptunePanelState *s, uint8_t *r)
{
    uint32_t i = s->ev_head;
    uint64_t bits;
    int n;

    bits = s->ev_x[i] | (uint64_t)s->ev_y[i] << 16 |
           (uint64_t)s->ev_flag[i] << 32;
    for (n = 0; n < 6; n++) {
        r[n] = (bits >> (7 * n)) & 0x7f;
    }
    trace_hpn_panel_input_deliver(hpn_panel_now(), s->ev_x[i], s->ev_y[i],
                                  s->ev_flag[i]);
    hpn_panel_logf(s, "# delivered vclock=%" PRId64 " raw %u %u %u\n",
                   hpn_panel_now(), s->ev_x[i], s->ev_y[i], s->ev_flag[i]);
    s->ev_head = (s->ev_head + 1) % HPN_PANEL_EVQ;
    s->ev_count--;
    s->delivered++;
    hpn_panel_update_irq(s);
    return n;
}

static void hpn_panel_build_reply(HPNeptunePanelState *s)
{
    uint8_t *r = s->reply;
    int n = 0;

    switch (s->cmd) {
    case 0x01:
        r[n++] = s->project_id;
        r[n++] = s->sw_rev;
        r[n++] = 0x00;
        r[n++] = s->misc;
        break;
    case 0x32:
        r[n++] = s->panel_id;
        r[n++] = s->sw_rev;
        r[n++] = 0x00;
        r[n++] = 0x00;
        break;
    case 0x30:
        memset(r, 0x7f, 8);
        n = 8;
        break;
    case 0x58:
        r[n++] = 0x00;
        break;
    case 0x02:
        r[n++] = hpn_panel_ready(s) ? HPN_PANEL_ST_TOUCH : 0;
        s->polls++;
        break;
    case 0x33:
        if (hpn_panel_ready(s)) {
            n = hpn_panel_touch_reply(s, r);
        }
        break;
    default:
        break;
    }
    s->rlen = n;
    s->rpos = 0;
    s->rsum = s->cmd ^ n;
    for (int i = 0; i < n; i++) {
        r[i] &= 0x7f;
        s->rsum ^= r[i];
    }
    s->rsum &= 0x7f;

    if (!(s->seen[s->cmd >> 3] & (1 << (s->cmd & 7)))) {
        s->seen[s->cmd >> 3] |= 1 << (s->cmd & 7);
        qemu_log_mask(LOG_UNIMP, "hp-neptune-panel: first command 0x%02x "
                      "(frame %u bytes), reply %d byte(s)%s\n", s->cmd,
                      s->need, n, n || s->cmd == 0x33 ? "" :
                      " (no model reply)");
    }
}

static void hpn_panel_start_frame(HPNeptunePanelState *s, uint8_t b)
{
    s->state = PS_FRAME;
    s->cmd = b;
    s->flen = 1;
    s->need = 0;
}

/* one full-duplex byte exchange: returns the panel's byte */
static uint8_t hpn_panel_xchg(HPNeptunePanelState *s, uint8_t b)
{
    uint8_t out = HPN_PANEL_BUSY;

    switch (s->state) {
    case PS_FRAME:
        if (s->flen == 0) {
            hpn_panel_start_frame(s, b);
            out = HPN_PANEL_IDLE;
            break;
        }
        if (s->flen == 1) {
            s->need = 2 + b;
        }
        s->flen++;
        if (s->need && s->flen >= s->need) {
            s->state = PS_TURN;
        }
        break;
    case PS_TURN:
        s->state = PS_ECHO;
        break;
    case PS_ECHO:
        if (b == 0x01) {
            out = s->cmd & 0x7f;
            hpn_panel_build_reply(s);
            s->state = PS_LEN;
            s->frames++;
            trace_hpn_panel_frame(s->cmd, s->need, s->rlen);
        } else {
            hpn_panel_start_frame(s, b);
            out = HPN_PANEL_IDLE;
        }
        break;
    case PS_LEN:
    case PS_DATA:
    case PS_CSUM:
        if (b != 0x7f) {
            hpn_panel_start_frame(s, b);
            out = HPN_PANEL_IDLE;
            break;
        }
        if (s->state == PS_LEN) {
            out = s->rlen;
            s->state = s->rlen ? PS_DATA : PS_CSUM;
        } else if (s->state == PS_DATA) {
            out = s->reply[s->rpos++];
            if (s->rpos >= s->rlen) {
                s->state = PS_CSUM;
            }
        } else {
            out = s->rsum;
            s->state = PS_FRAME;
            s->flen = 0;
        }
        break;
    }
    trace_hpn_panel_xchg(b, out, s->state);
    return out;
}

static uint64_t hpn_panel_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptunePanelState *s = opaque;

    switch (off) {
    case 0x00:
        return s->ctrl;
    case 0x04:
        return s->tx;
    case 0x08:
        return ((uint32_t)(s->rx & 0x7f) << 17) | HPN_PANEL_STAT_OK;
    case 0x18:
        return s->reg18;
    case 0x0c:
        return s->reg0c;
    case 0x14:
        return s->reg14;
    case 0x1c:
        return s->reg1c;
    case 0x20:
        return s->reg20;
    case 0x24:
        return s->reg24;
    default:
        qemu_log_mask(LOG_UNIMP, "hp-neptune-panel: read of +0x%" HWADDR_PRIx
                      "\n", off);
        return 0;
    }
}

static void hpn_panel_write(void *opaque, hwaddr off, uint64_t v,
                            unsigned size)
{
    HPNeptunePanelState *s = opaque;

    switch (off) {
    case 0x00:
        if ((v ^ s->ctrl) & 0x000f0000) {
            s->state = PS_FRAME;
            s->flen = 0;
        }
        s->ctrl = v;
        hpn_panel_update_irq(s);
        break;
    case 0x04:
        s->tx = v;
        if (v & 0x10000) {
            s->rx = hpn_panel_xchg(s, v & 0xff);
        }
        break;
    case 0x18:
        s->reg18 = v;
        break;
    case 0x0c:
        s->reg0c = v;
        break;
    case 0x14:
        s->reg14 = v;
        break;
    case 0x1c:
        if ((v ^ s->reg1c) & 2) {
            s->state = PS_FRAME;
            s->flen = 0;
        }
        s->reg1c = v;
        break;
    case 0x20:
        s->reg20 = v;
        break;
    case 0x24:
        s->reg24 = v;
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "hp-neptune-panel: write of +0x%" HWADDR_PRIx
                      " = 0x%" PRIx64 "\n", off, v);
        break;
    }
}

static const MemoryRegionOps hpn_panel_ops = {
    .read = hpn_panel_read,
    .write = hpn_panel_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_panel_reset(DeviceState *dev)
{
    HPNeptunePanelState *s = HP_NEPTUNE_PANEL(dev);

    s->ctrl = 0;
    s->tx = 0;
    s->reg18 = 0;
    s->reg0c = s->reg14 = s->reg1c = s->reg20 = s->reg24 = 0;
    s->rx = 0;
    s->state = PS_FRAME;
    s->flen = 0;
    s->need = 0;
    s->cmd = 0;
    s->rlen = s->rpos = s->rsum = 0;
    s->frames = 0;
    memset(s->seen, 0, sizeof(s->seen));
    s->abs_down = false;        /* a finger held across a reset is lifted */
    /* the input queue survives reset (a script is queued at realize) */
    hpn_panel_update_irq(s);
}

static void hpn_panel_realize(DeviceState *dev, Error **errp)
{
    HPNeptunePanelState *s = HP_NEPTUNE_PANEL(dev);

    if (!s->width || !s->height || s->width > 4096 || s->height > 4096) {
        error_setg(errp, "hp-neptune-panel: bad width/height");
        return;
    }
    if (s->input_log && *s->input_log) {
        s->logf = fopen(s->input_log, "a");
        if (!s->logf) {
            error_setg_errno(errp, errno, "hp-neptune-panel: cannot open %s",
                             s->input_log);
            return;
        }
    }
    if (s->input_script && *s->input_script) {
        g_autofree char *data = NULL;
        g_autoptr(GError) gerr = NULL;

        if (!g_file_get_contents(s->input_script, &data, NULL, &gerr)) {
            error_setg(errp, "hp-neptune-panel: cannot read '%s': %s",
                       s->input_script, gerr->message);
            return;
        }
        hpn_panel_logf(s, "# script %s\n", s->input_script);
        if (!hpn_panel_commands(s, data, "\n", true, errp)) {
            return;
        }
    }
    if (s->abs_input) {
        const HPNTouchLayout *L = hpn_panel_layout(s);

        s->abs_rx = hpn_panel_abs_table(L->x_lo, L->x_hi, L->x_span,
                                        s->width);
        s->abs_ry = hpn_panel_abs_table(L->y_lo, L->y_hi, L->y_span,
                                        s->height);
        s->abs_handler = qemu_input_handler_register(dev,
                                                     &hpn_panel_abs_handler);
        qemu_input_handler_activate(s->abs_handler);
    }
}

static void hpn_panel_unrealize(DeviceState *dev)
{
    HPNeptunePanelState *s = HP_NEPTUNE_PANEL(dev);

    if (s->logf) {
        fclose(s->logf);
        s->logf = NULL;
    }
    if (s->abs_handler) {
        qemu_input_handler_unregister(s->abs_handler);
        s->abs_handler = NULL;
    }
    g_free(s->abs_rx);
    g_free(s->abs_ry);
    s->abs_rx = s->abs_ry = NULL;
}

static void hpn_panel_init(Object *obj)
{
    HPNeptunePanelState *s = HP_NEPTUNE_PANEL(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_panel_ops, s,
                          TYPE_HP_NEPTUNE_PANEL, HPN_PANEL_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    s->ev_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_panel_ev_timer_cb, s);
    object_property_add_str(obj, "input", hpn_panel_get_input,
                            hpn_panel_set_input);
    object_property_set_description(obj, "input",
                            "queue touch/key input (see hp-neptune-panel.c)");
    object_property_add_uint32_ptr(obj, "pending", &s->ev_count,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "injected", &s->injected,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "delivered", &s->delivered,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "polls", &s->polls,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "abs-records", &s->abs_records,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "abs-dropped", &s->abs_dropped,
                                   OBJ_PROP_FLAG_READ);
    object_property_add(obj, "vclock", "uint64", &uint64_type_info,
                        hpn_panel_get_vclock,
                        NULL, NULL, NULL);
    object_property_add(obj, "pause-at", "uint64", &uint64_type_info,
                        hpn_panel_get_pause_at,
                        hpn_panel_set_pause_at, NULL, NULL);
    s->pause_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_panel_pause_cb, s);
}

static void hpn_panel_finalize(Object *obj)
{
    HPNeptunePanelState *s = HP_NEPTUNE_PANEL(obj);

    timer_free(s->pause_timer);
    timer_free(s->ev_timer);
}

static bool hpn_panel_input_needed(void *opaque)
{
    HPNeptunePanelState *s = opaque;

    return s->injected || s->polls;
}

static int hpn_panel_input_post_load(void *opaque, int version_id)
{
    HPNeptunePanelState *s = opaque;

    if (s->ev_head >= HPN_PANEL_EVQ || s->ev_count > HPN_PANEL_EVQ) {
        return -EINVAL;
    }
    hpn_panel_update_irq(s);
    return 0;
}

static const VMStateDescription vmstate_hpn_panel_input = {
    .name = TYPE_HP_NEPTUNE_PANEL "/input",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = hpn_panel_input_needed,
    .post_load = hpn_panel_input_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_INT64_ARRAY(ev_at, HPNeptunePanelState, HPN_PANEL_EVQ),
        VMSTATE_UINT16_ARRAY(ev_x, HPNeptunePanelState, HPN_PANEL_EVQ),
        VMSTATE_UINT16_ARRAY(ev_y, HPNeptunePanelState, HPN_PANEL_EVQ),
        VMSTATE_UINT8_ARRAY(ev_flag, HPNeptunePanelState, HPN_PANEL_EVQ),
        VMSTATE_UINT32(ev_head, HPNeptunePanelState),
        VMSTATE_UINT32(ev_count, HPNeptunePanelState),
        VMSTATE_UINT32(injected, HPNeptunePanelState),
        VMSTATE_UINT32(delivered, HPNeptunePanelState),
        VMSTATE_UINT32(polls, HPNeptunePanelState),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_hpn_panel = {
    .name = TYPE_HP_NEPTUNE_PANEL,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(ctrl, HPNeptunePanelState),
        VMSTATE_UINT32(tx, HPNeptunePanelState),
        VMSTATE_UINT32(reg18, HPNeptunePanelState),
        VMSTATE_UINT32(reg0c, HPNeptunePanelState),
        VMSTATE_UINT32(reg14, HPNeptunePanelState),
        VMSTATE_UINT32(reg1c, HPNeptunePanelState),
        VMSTATE_UINT32(reg20, HPNeptunePanelState),
        VMSTATE_UINT32(reg24, HPNeptunePanelState),
        VMSTATE_UINT8(rx, HPNeptunePanelState),
        VMSTATE_UINT8(state, HPNeptunePanelState),
        VMSTATE_UINT8(cmd, HPNeptunePanelState),
        VMSTATE_UINT16(flen, HPNeptunePanelState),
        VMSTATE_UINT16(need, HPNeptunePanelState),
        VMSTATE_UINT8(rlen, HPNeptunePanelState),
        VMSTATE_UINT8(rpos, HPNeptunePanelState),
        VMSTATE_UINT8(rsum, HPNeptunePanelState),
        VMSTATE_UINT8_ARRAY(reply, HPNeptunePanelState, HPN_PANEL_REPLY_MAX),
        VMSTATE_UINT32(frames, HPNeptunePanelState),
        VMSTATE_UINT8_ARRAY(seen, HPNeptunePanelState, 32),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_hpn_panel_input,
        NULL
    },
};

static const Property hpn_panel_props[] = {
    DEFINE_PROP_UINT8("project-id", HPNeptunePanelState, project_id, 0x1c),
    DEFINE_PROP_UINT8("sw-rev", HPNeptunePanelState, sw_rev, 0x06),
    DEFINE_PROP_UINT8("panel-id", HPNeptunePanelState, panel_id, 0x01),
    DEFINE_PROP_UINT8("misc", HPNeptunePanelState, misc, 0x00),
    DEFINE_PROP_UINT32("width", HPNeptunePanelState, width, 480),
    DEFINE_PROP_UINT32("height", HPNeptunePanelState, height, 272),
    DEFINE_PROP_UINT64("tap-ns", HPNeptunePanelState, tap_ns, 100000000),
    DEFINE_PROP_STRING("input-log", HPNeptunePanelState, input_log),
    DEFINE_PROP_STRING("input-script", HPNeptunePanelState, input_script),
    DEFINE_PROP_BOOL("abs-input", HPNeptunePanelState, abs_input, false),
    DEFINE_PROP_UINT64("abs-hold-ns", HPNeptunePanelState, abs_hold_ns,
                       60000000),
    DEFINE_PROP_UINT64("abs-move-ns", HPNeptunePanelState, abs_move_ns,
                       20000000),
};

static void hpn_panel_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_legacy_reset(dc, hpn_panel_reset);
    device_class_set_props(dc, hpn_panel_props);
    dc->realize = hpn_panel_realize;
    dc->unrealize = hpn_panel_unrealize;
    dc->vmsd = &vmstate_hpn_panel;
    dc->desc = "HP neptune control-panel link with a 4.3-inch touch panel";
}

static const TypeInfo hpn_panel_info = {
    .name = TYPE_HP_NEPTUNE_PANEL,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptunePanelState),
    .instance_init = hpn_panel_init,
    .instance_finalize = hpn_panel_finalize,
    .class_init = hpn_panel_class_init,
};

static void hpn_panel_register_types(void)
{
    type_register_static(&hpn_panel_info);
}

type_init(hpn_panel_register_types)
