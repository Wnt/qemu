/*
 * kh-ramabs — absolute pointer by writing the guest's OWN pointer coordinate.
 *
 * Copyright (c) 2026 osgallery contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * WHAT THIS IS, AND WHAT IT IS NOT
 *
 * It is NOT a closed loop. The two closed-loop stations in this museum (irix
 * over the Newport VC2's cursor registers, aix432 over the Matrox DAC's) read
 * a HARDWARE CURSOR position back and walk the pointer to a target with a
 * control law: gain, in-flight accounting, an oscillation latch, a give-up cap,
 * and — the hard half — a per-glyph HOTSPOT that has to be measured, because a
 * guessed hotspot is a magnet rather than a small error.
 *
 * Some guests make all of that unnecessary. If the guest OS keeps its own idea
 * of the pointer position in a structure at a known guest-physical address,
 * that coordinate can simply be WRITTEN. Then:
 *
 *   - there is no control law, no gain and no convergence criterion;
 *   - the hotspot leaves the control path entirely. It remains a property of
 *     the drawn sprite (the guest still draws at pointer - hotspot), but
 *     nothing here ever needs to know it, so the magnet failure mode is
 *     impossible rather than merely guarded against;
 *   - the display adapter is not involved at all, so the station's device set
 *     and its golden checkpoint are untouched.
 *
 * PUBLISHING. A write alone is usually invisible: a window server repaints the
 * cursor when an input event arrives, not when memory changes. So each write is
 * followed by a "publish" step that makes the guest act on it. The publish step
 * is guest-specific and lives here, behind one property, not on the wire.
 *
 *   publish=nudge (rhapsody)  inject ONE small relative event at the emulated
 *                             mouse. The guest's driver adds its scaled delta
 *                             to the coordinate we just wrote and repaints.
 *                             The written value is therefore pre-compensated
 *                             by the delta the nudge is expected to produce.
 *
 * The nudge is NOT deterministic and this is designed around, not wished away.
 * Rhapsody DR2's PS/2 driver scales by ~0.478 px/unit through a fractional
 * accumulator: two injected units are one guest pixel on 38 of 40 measured
 * trials and zero pixels on the other two. So every write is confirmed by
 * READING THE COORDINATE BACK, and a miss is corrected by repeating the
 * absolute write with the residual folded in. That is a re-issued write, not a
 * loop step: there is no gain to get wrong, and each attempt is complete in
 * itself.
 *
 * FAIL CLOSED. A guest-physical address that is only valid for one checkpoint
 * is a dangerous artifact: a write to a stale address is not a pointer bug, it
 * is memory corruption in whatever structure now lives there, and it will
 * surface weeks later as "the guest randomly misbehaves". So this device
 * VERIFIES its address before it will write anything:
 *
 *   1. the value there must already be a plausible on-screen point;
 *   2. a probe publish must move it by the expected amount.
 *
 * Until both hold, `verified` is false, every MOVEA is REFUSED with an error
 * rather than serviced, and STAT reports pos=unknown. Refusing is the correct
 * outcome: the station's client falls back to its relative path, which is
 * merely worse, instead of scribbling on guest memory.
 *
 * NO MIGRATION STATE. This device registers no VMStateDescription and holds
 * nothing the guest can observe, so it adds no section to the migration stream
 * and `loadvm <golden>` is unaffected by its presence. Every field here is
 * derived from the live connection or re-read from guest memory.
 *
 * SINGLE INJECTOR (BINDING). While the control socket is connected this device
 * owns the guest pointer. Nothing else — no dead-reckoning bridge in the
 * daemon, no QMP input-send-event, no labctl pointer helper — may push motion
 * or button edges at the same mouse, or the two injectors will disagree about
 * where the pointer is and neither will be able to tell.
 *
 * WIRE (`ramabs/1`, a deliberate subset of the museum's other pointer sockets
 * so they all read the same way):
 *
 *   <- HELLO ramabs/1 caps=movea,btn,sync,stat surf=<W>x<H>
 *   -> <seq> MOVEA <x> <y>          <- <seq> OK        (acks on accept)
 *   -> <seq> DOWN<n> | UP<n>        <- <seq> OK        (acks when it applies)
 *   -> <seq> SYNC                   <- <seq> OK
 *   -> <seq> STAT                   <- <seq> OK k=v ...
 *   (any refusal)                   <- <seq> ERR <reason>
 *
 * A target acks on ACCEPT, never on arrival at the pixel: the browser streams
 * targets far faster than any guest repaints and a client that waited would
 * stall the stream. Button edges ack when they APPLY, which is after the
 * position they were restated behind has landed — that deferral is what makes
 * a click land where the visitor aimed it.
 */

#include "qemu/osdep.h"
#include "chardev/char-fe.h"
#include "exec/cpu-common.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/input/ps2.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "system/dma.h"
#include "system/physmem.h"
#include "system/runstate.h"
#include "ui/input.h"

#define TYPE_KH_RAMABS "kh-ramabs"
OBJECT_DECLARE_SIMPLE_TYPE(KhRamAbsState, KH_RAMABS)

#define RX_MAX          256
#define TX_MAX          512
#define PUBLISH_TRIES   6      /* re-issues before a target is given up on */
#define WRITE_TRIES     64     /* read-back mismatches before it is no RAM  */
#define POLL_MS         4      /* how often an issued publish is read back  */
#define UNREAD_MS       1000   /* the longest wait for the guest to read   */
#define QUIET_MS        100    /* the longest wait for a filler byte to go */
#define PROBE_TRIES     8      /* verification attempts before failing closed */

/*
 * Layouts: how the guest stores its pointer coordinate.
 *
 * THREE INDEPENDENT AXES, and no two guests here agree on all of them, so read
 * the table rather than assuming one convention with variants:
 *
 *   layout            width  byte order  field order  y axis   guest
 *   point16le         int16  little      x then y     down     Rhapsody DR2
 *   macpoint16be      int16  BIG         Y THEN X     down     classic Mac OS
 *   point32le         int32  little      x then y     down     BeOS R5
 *   point32le_yx      int32  little      Y THEN X     down     Native Oberon (Input)
 *   point16le_yup     int16  little      x then y     UP       Oberon display coords
 *   point16le_yup_yx  int16  little      Y THEN X     UP       Oberon display coords
 *   point16le_yx      int16  little      Y THEN X     down     Microsoft OS/2 1.3 PM
 *   point16be         int16  BIG         x then y     down     Mac OS X 10.1 (IOHIDSystem)
 *
 * `macpoint16be` is the odd one out on BOTH byte order and field order: a Mac
 * `Point` is documented as { short v; short h; } -- VERTICAL FIRST -- on a
 * big-endian machine. Transposing it silently yields a pointer that tracks
 * plausibly and lands wrong, so the two are separated here rather than being
 * folded into an "endianness" flag.
 */
typedef enum {
    KH_LAYOUT_POINT16LE = 0,   /* int16 x, int16 y -- little-endian          */
    KH_LAYOUT_MACPOINT16BE,    /* int16 v, int16 h -- BIG-endian, V FIRST    */
    KH_LAYOUT_POINT32LE,       /* int32 x, int32 y -- little-endian          */
    KH_LAYOUT_POINT32LE_YX,    /* int32 y, int32 x -- little-endian, Y FIRST */
    KH_LAYOUT_POINT16LE_YUP,   /* int16 x, int16 y -- LE, Y COUNTED UP       */
    KH_LAYOUT_POINT16LE_YUP_YX,/* int16 y, int16 x -- LE, Y FIRST and UP     */
    KH_LAYOUT_POINT16LE_YX,     /* int16 y, int16 x -- little-endian, Y FIRST*/
    KH_LAYOUT_POINT16BE,       /* int16 x, int16 y -- BIG-endian             */
} KhLayout;

/*
 * The three axes above, decoded once. A layout is (element width, field order,
 * byte order, y direction) and NOT a single convention with variants: Native
 * Oberon disagrees with every other guest here on two of the four at once --
 * its Input module keeps the mouse as two LONGINTs in the order (y, x), and its
 * display coordinate system counts Y UP from the bottom of the screen, so a
 * coordinate that is merely transposed, or merely flipped, tracks plausibly and
 * lands wrong. `height` (already a property, for the on-screen sanity check)
 * is what a y-up layout is measured against: y_guest = height - 1 - y_screen.
 */
typedef struct {
    const char *name;
    KhLayout id;
    int esz;        /* 2 or 4 bytes per coordinate */
    bool be;        /* big-endian                  */
    bool yfirst;    /* the y coordinate is stored FIRST */
    bool yup;       /* y counts up from the bottom of the screen */
} KhLayoutDef;

static const KhLayoutDef kh_layouts[] = {
    { "point16le",        KH_LAYOUT_POINT16LE,        2, false, false, false },
    { "macpoint16be",     KH_LAYOUT_MACPOINT16BE,     2, true,  true,  false },
    { "point32le",        KH_LAYOUT_POINT32LE,        4, false, false, false },
    { "point32le_yx",     KH_LAYOUT_POINT32LE_YX,     4, false, true,  false },
    { "point16le_yup",    KH_LAYOUT_POINT16LE_YUP,    2, false, false, true  },
    { "point16le_yup_yx", KH_LAYOUT_POINT16LE_YUP_YX, 2, false, true,  true  },
    { "point16le_yx",     KH_LAYOUT_POINT16LE_YX,     2, false, true,  false },
    { "point16be",        KH_LAYOUT_POINT16BE,        2, true,  false, false },
};

/* How the guest is made to ACT on a coordinate we wrote. */
typedef enum {
    KH_PUBLISH_NUDGE = 0,      /* inject one small relative event (rhapsody)  */
    KH_PUBLISH_CRSRNEW,        /* set CrsrNew := CrsrCouple (classic Mac OS)  */
} KhPublish;

/*
 * Classic Mac OS low-memory globals, as OFFSETS from `addr`, which for this
 * profile is MTemp ($0828). They are architectural -- documented in Inside
 * Macintosh and fixed for the life of the OS -- which is the important
 * difference from a coordinate found by searching one checkpoint's RAM: those
 * die with a re-bake, these do not. One `addr` still describes the whole set
 * because the layout of low memory is itself fixed.
 */
#define MAC_OFF_MTEMP       0x00   /* Point: the driver's accumulator         */
#define MAC_OFF_RAWMOUSE    0x04   /* Point: what the cursor VBL task reads   */
#define MAC_OFF_MOUSE       0x08   /* Point: the task's OUTPUT -- our sensor  */
#define MAC_OFF_CRSRPIN     0x0C   /* Rect t,l,b,r: the guest's screen bounds */
#define MAC_OFF_THECRSR_HOT 0x5C   /* Point: hotSpot of the current cursor    */
#define MAC_OFF_CRSRNEW     0xA6   /* byte: "a new position is pending"       */
#define MAC_OFF_CRSRCOUPLE  0xA7   /* byte: "the cursor tracks the mouse"     */
#define MAC_CURSOR_SIDE     16     /* a hotspot outside this is not a hotspot */
#define MAC_PROBE_PX        2      /* how far the connect probe moves         */

struct KhRamAbsState {
    DeviceState parent_obj;

    /* --- properties --------------------------------------------------- */
    CharFrontend chr;
    uint64_t addr;             /* guest-physical address of the coordinate  */
    char *layout;              /* "point16le" | "macpoint16be"              */
    char *publish;             /* "nudge" | "crsrnew"                       */
    uint32_t width, height;    /* surface bounds, for the sanity check      */
    int32_t nudge_units;       /* units injected to publish one write       */
    int32_t nudge_units_y;     /* 0: as nudge-units; some guests scale y down */
    bool ps2_resync;           /* bring a PS/2 driver back in step            */
    int32_t nudge_px;          /* pixels that many units are expected to move */
    uint32_t settle_ms;        /* how long a publish may take before retry  */
    bool trace;

    /* --- derived ------------------------------------------------------ */
    KhLayout layout_id;
    const KhLayoutDef *ldef;   /* decoded layout: width, order, endianness, y */
    /*
     * A publish is on the wire: written and injected, not yet read back. ONE at
     * a time, always. The daemon streams targets at pointer rates and every
     * nudge-publish injects a relative event the guest consumes on its own
     * schedule, so issuing a second before the first is consumed leaves BOTH
     * deltas to land on top of whatever we most recently wrote; the read-back
     * then disagrees and issues more. That runs away, and it is invisible to a
     * rig that sends one target and waits: it first appeared as "gave up
     * publishing 560,330 after 6 tries (guest holds 560,302)" the first time
     * this was driven by a real browser session instead of one target at a time.
     */
    bool issued;
    /*
     * This target has actually been PUBLISHED, not merely written. While the
     * guest is stopped kh_issue writes the coordinate and stops there -- no
     * nudge can be consumed and no cursor task runs -- so on resume the value
     * matches what we wrote and the tick would call that convergence without
     * the guest ever having repainted or reprocessed. Anything the guest had
     * queued before the stop then lands AFTER we declared success, with nothing
     * left watching: measured at the shipping boundary as a first session
     * settling at 298,280 for a commanded 300,300. So a written-but-unpublished
     * target is re-published once the guest runs, and the read-back corrects it.
     */
    bool published;
    KhPublish publish_id;

    /* --- connection state (never migrated) ---------------------------- */
    bool connected;
    bool verified;
    bool probing;
    int probe_tries;

    char rx[RX_MAX];
    int rx_len;

    /* the target currently being published, and the request that owns it */
    bool have_target;
    int tgt_x, tgt_y;
    int want_x, want_y;        /* what we wrote, plus the expected nudge   */
    int wrote_x, wrote_y;      /* what we wrote                            */
    bool filler;               /* a filler byte is out, the publish waits  */
    int publish_tries;
    uint64_t tgt_seq;

    /* one deferred button edge, released once the target has landed */
    bool have_btn;
    uint64_t btn_seq;
    InputButton btn;
    bool btn_down;

    /* last confirmed position, for STAT and for the resync preamble */
    bool pos_known;
    int pos_x, pos_y;

    uint64_t stat_refused, stat_reissued, stat_probe_fail;
    uint64_t stat_gaveup, stat_converged, stat_paused, stat_fillers;

    QEMUTimer *timer;
    int64_t deadline;          /* when the publish in flight is a miss      */
    int64_t unread_until;      /* wait no longer for the guest to read it   */
};

/* ------------------------------------------------------------------ */
/* guest memory                                                        */

/* A point is 4 bytes everywhere except point32le, where it is 8. */
static size_t kh_pt_bytes(KhRamAbsState *s)
{
    return 2 * (size_t)s->ldef->esz;
}

/* Screen y <-> the guest's own y. Involutive, so one helper does both ways. */
static int kh_yconv(KhRamAbsState *s, int y)
{
    return s->ldef->yup ? (int)s->height - 1 - y : y;
}

static void kh_rd_pt(KhRamAbsState *s, hwaddr off, int *x, int *y)
{
    uint8_t b[8];

    const KhLayoutDef *L = s->ldef;
    int a, c;

    physical_memory_read(s->addr + off, b, kh_pt_bytes(s));
    if (L->esz == 4) {
        a = (int32_t)ldl_le_p(b);
        c = (int32_t)ldl_le_p(b + 4);
    } else if (L->be) {
        a = (int16_t)lduw_be_p(b);
        c = (int16_t)lduw_be_p(b + 2);
    } else {
        a = (int16_t)lduw_le_p(b);
        c = (int16_t)lduw_le_p(b + 2);
    }
    if (L->yfirst) {
        *y = kh_yconv(s, a);
        *x = c;
    } else {
        *x = a;
        *y = kh_yconv(s, c);
    }
}

static void kh_wr_pt(KhRamAbsState *s, hwaddr off, int x, int y)
{
    uint8_t b[8];

    const KhLayoutDef *L = s->ldef;
    int gy = kh_yconv(s, y);
    int a = L->yfirst ? gy : x;
    int c = L->yfirst ? x : gy;

    if (L->esz == 4) {
        stl_le_p(b, (uint32_t)(int32_t)a);
        stl_le_p(b + 4, (uint32_t)(int32_t)c);
    } else if (L->be) {
        stw_be_p(b, (uint16_t)(int16_t)a);
        stw_be_p(b + 2, (uint16_t)(int16_t)c);
    } else {
        stw_le_p(b, (uint16_t)(int16_t)a);
        stw_le_p(b + 2, (uint16_t)(int16_t)c);
    }
    physical_memory_write(s->addr + off, b, kh_pt_bytes(s));
}

/*
 * THE READ-BACK SENSOR, and on the Mac profile it is deliberately NOT one of
 * the addresses we write.
 *
 * On `point16le` the guest keeps one coordinate: we write it and we read it,
 * so the read-back answers "is the guest still holding what we put there".
 * On `macpoint16be` we write MTemp and RawMouse, and the cursor VBL task
 * COMPUTES `Mouse` from RawMouse and repaints. So reading `Mouse` does not ask
 * whether our store stuck -- kh_write_point already proved that -- it asks
 * WHETHER THE GUEST ACTED ON IT, by exact equality rather than an expected
 * delta. A wedged or dead guest cannot fake that, which makes this the
 * strongest verification of the two profiles.
 *
 * That strength depends entirely on NEVER WRITING `Mouse`, and the reason is
 * the same fact from the other side: the VBL task repaints only when its
 * freshly computed value DIFFERS from the `Mouse` it already had, so
 * pre-writing `Mouse` makes its own change detector conclude nothing moved --
 * it clears CrsrNew and draws nothing, while every global reads back exactly
 * correct and the pointer sits still. Measured, not theorised. Anyone
 * "simplifying" the write set to include `Mouse` destroys the verification and
 * the movement together, and gets the most misleading symptom available.
 */
static bool kh_read_point(KhRamAbsState *s, int *x, int *y)
{
    kh_rd_pt(s, s->layout_id == KH_LAYOUT_MACPOINT16BE ? MAC_OFF_MOUSE : 0,
             x, y);
    return true;
}

/*
 * Write, then READ IT STRAIGHT BACK. A write to unbacked guest-physical memory
 * is silently discarded, and that failure is invisible from anywhere else: the
 * verification probe below would then read the guest's real (unchanged) pointer,
 * find it exactly where it wanted it, and declare the address good. Proving the
 * write landed is the half of verification that a probe cannot supply.
 */
static bool kh_write_point_once(KhRamAbsState *s, int x, int y)
{
    int rx, ry;

    if (s->layout_id == KH_LAYOUT_MACPOINT16BE) {
        /*
         * Both halves of the ADB driver's own state, exactly as its interrupt
         * writes them: MTemp is the accumulator a later relative event adds to,
         * RawMouse is what the VBL task consumes. Writing only one leaves the
         * two disagreeing, and the next real mouse movement jumps.
         */
        kh_wr_pt(s, MAC_OFF_MTEMP, x, y);
        kh_wr_pt(s, MAC_OFF_RAWMOUSE, x, y);
        kh_rd_pt(s, MAC_OFF_MTEMP, &rx, &ry);
        if (rx != x || ry != y) {
            return false;
        }
        kh_rd_pt(s, MAC_OFF_RAWMOUSE, &rx, &ry);
        return rx == x && ry == y;
    }

    kh_wr_pt(s, 0, x, y);
    kh_rd_pt(s, 0, &rx, &ry);
    return rx == x && ry == y;
}

/*
 * One mismatch is not a verdict. The guest runs on its own thread and owns this
 * coordinate too: when it adds a mouse packet between our store and our load,
 * the read-back is the guest's value, not a lost write. That happens in any
 * tracking loop that polls the mouse without pause (Oberon's drag loops), and
 * taking it for "not guest RAM" left the station without a pointer for good.
 * Memory that is not there fails every try.
 */
static bool kh_write_point(KhRamAbsState *s, int x, int y)
{
    int i;

    for (i = 0; i < WRITE_TRIES; i++) {
        if (kh_write_point_once(s, x, y)) {
            return true;
        }
    }
    return false;
}

static bool kh_onscreen(KhRamAbsState *s, int x, int y)
{
    return x >= 0 && y >= 0 && x < (int)s->width && y < (int)s->height;
}

/*
 * Nudge AWAY from the nearer screen edge on each axis. The write is
 * pre-compensated by the nudge, so nudging towards the edge would put the
 * written value off-screen and let the guest's own clamp eat the publish.
 */
static int kh_dir(int v, int hi)
{
    return v < hi / 2 ? -1 : +1;
}

/* ------------------------------------------------------------------ */
/* wire                                                                */

static void G_GNUC_PRINTF(2, 3) kh_send(KhRamAbsState *s,
                                       const char *fmt, ...)
{
    char buf[TX_MAX];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    if (n > (int)sizeof(buf) - 1) {
        n = sizeof(buf) - 1;
    }
    qemu_chr_fe_write_all(&s->chr, (const uint8_t *)buf, n);
    if (s->trace) {
        info_report("kh-ramabs: tx %.*s", n - 1, buf);
    }
}

static void kh_ok(KhRamAbsState *s, uint64_t seq)
{
    kh_send(s, "%" PRIu64 " OK\n", seq);
}

static void kh_err(KhRamAbsState *s, uint64_t seq, const char *why)
{
    s->stat_refused++;
    kh_send(s, "%" PRIu64 " ERR %s\n", seq, why);
}

/* ------------------------------------------------------------------ */
/* publishing                                                          */

/* Defined below; kh_issue's paused path ack-and-drops a deferred edge. */
static void kh_release_btn(KhRamAbsState *s, const char *why);

static void kh_arm(KhRamAbsState *s)
{
    timer_mod(s->timer, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + s->settle_ms);
}

/*
 * A publish is out: look for its arrival soon and often, and call it a miss
 * only after settle-ms. The written value differs from the wanted one by the
 * nudge, so finding the wanted one early is proof and not luck.
 */
static void kh_arm_poll(KhRamAbsState *s)
{
    int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);

    s->deadline = now + s->settle_ms;
    s->unread_until = now + UNREAD_MS;
    timer_mod(s->timer, now + MIN(POLL_MS, s->settle_ms));
}

/* A write that did not land means the address is not writable guest RAM.
 * There is nothing to retry and nothing safe to assume, so stop writing. */
static void kh_write_failed(KhRamAbsState *s)
{
    s->verified = false;
    s->probing = false;
    s->have_target = false;
    s->pos_known = false;
    s->stat_probe_fail++;
    error_report("kh-ramabs: a write to 0x%" PRIx64 " did not read back - that "
                 "address is not writable guest RAM. Refusing every write; the "
                 "station must fall back to its relative path.", s->addr);
    /* Having failed closed, inject nothing further: refuse the deferred edge
     * rather than releasing it at a position we can no longer vouch for. The
     * client still gets its ack, so nothing stalls waiting on us. */
    if (s->have_btn) {
        s->have_btn = false;
        kh_err(s, s->btn_seq, "unverified-address");
    }
}

/*
 * One complete absolute write: pre-compensate for the nudge, write, publish.
 * Each call stands alone — nothing is carried over from the previous attempt
 * except the target itself, which is what makes a re-issue safe.
 */
static void kh_issue(KhRamAbsState *s)
{
    int dx = 0, dy = 0;

    if (!runstate_is_running()) {
        /*
         * The guest cannot consume a publish while it is stopped. Do not spin
         * against a stopped runstate — write the coordinate so a resume shows
         * the right place, and re-arm; the read-back will confirm later. (There
         * is no engine window here and nothing runs on QEMU_CLOCK_VIRTUAL, so a
         * paused guest costs a wait, never a wedge.)
         */
        if (!kh_write_point(s, s->tgt_x, s->tgt_y)) {
            kh_write_failed(s);
            return;
        }
        s->want_x = s->tgt_x;
        s->want_y = s->tgt_y;
        /*
         * macos753 starts `-loadvm golden -S` and idle-auto-pauses at 60 s, so
         * a stopped guest is this station's RESTING STATE, not an exception.
         * Do not hold a deferred edge against it: the coordinate is written and
         * durable, so ack-and-drop the edge WITH THE REASON instead of letting
         * the daemon's ack deadline expire and tear the connection down.
         */
        s->published = false;
        s->stat_paused++;
        kh_release_btn(s, "paused=1");
        kh_arm(s);
        return;
    }

    if (s->publish_id == KH_PUBLISH_CRSRNEW) {
        /*
         * No nudge, and therefore no pre-compensation: classic Mac OS has a
         * documented publish of its own. Write the exact target, then set
         * CrsrNew := CrsrCouple. The cursor VBL task picks that up on the next
         * tick, recomputes `Mouse` from RawMouse and repaints -- which is the
         * same path the ADB driver's own interrupt uses, so we are not racing
         * the OS, we are using it. Copying CrsrCouple rather than storing a
         * constant keeps the semantics: if the guest has DECOUPLED the cursor
         * from the mouse, CrsrCouple is 0 and this correctly publishes nothing.
         */
        uint8_t couple;

        if (!kh_write_point(s, s->tgt_x, s->tgt_y)) {
            kh_write_failed(s);
            return;
        }
        s->want_x = s->tgt_x;
        s->want_y = s->tgt_y;
        physical_memory_read(s->addr + MAC_OFF_CRSRCOUPLE, &couple, 1);
        physical_memory_write(s->addr + MAC_OFF_CRSRNEW, &couple, 1);
        s->published = true;
        if (s->trace) {
            info_report("kh-ramabs: issue target=%d,%d publish=crsrnew "
                        "couple=%u try=%d", s->tgt_x, s->tgt_y, couple,
                        s->publish_tries);
        }
        kh_arm_poll(s);
        return;
    }

    dx = -kh_dir(s->tgt_x, s->width) * s->nudge_px;
    dy = -kh_dir(s->tgt_y, s->height) * s->nudge_px;

    if (!kh_write_point(s, s->tgt_x - dx, s->tgt_y - dy)) {
        kh_write_failed(s);
        return;
    }
    s->want_x = s->tgt_x;
    s->want_y = s->tgt_y;
    s->wrote_x = s->tgt_x - dx;
    s->wrote_y = s->tgt_y - dy;

    qemu_input_queue_rel(NULL, INPUT_AXIS_X,
                         (dx / s->nudge_px) * s->nudge_units);
    qemu_input_queue_rel(NULL, INPUT_AXIS_Y,
                         (dy / s->nudge_px) *
                         (s->nudge_units_y ?: s->nudge_units));
    qemu_input_event_sync();
    s->issued = true;
    s->published = true;

    if (s->trace) {
        info_report("kh-ramabs: issue target=%d,%d wrote=%d,%d nudge=%d,%d try=%d",
                    s->tgt_x, s->tgt_y, s->tgt_x - dx, s->tgt_y - dy,
                    (dx / s->nudge_px) * s->nudge_units,
                    (dy / s->nudge_px) * (s->nudge_units_y ?: s->nudge_units),
                    s->publish_tries);
    }
    kh_arm_poll(s);
}

/*
 * Release the deferred button edge -- and SAY WHICH OUTCOME it is riding on.
 *
 * "We are not going to apply this, ack anyway" covers two opposite situations
 * that look identical in code. One is required; the other manufactures false
 * evidence, and a bare OK cannot tell them apart:
 *
 *   why == NULL      the target CONVERGED. A plain OK is the whole truth.
 *   why "paused=1"   the guest is STOPPED, so nothing can apply until it
 *                    resumes. Ack-and-drop is correct here -- the alternative
 *                    is the daemon looping forever on "ack timeout;
 *                    reconnecting" against its own resync preamble -- and it is
 *                    scoped to exactly this, the one case where discarding is
 *                    honest.
 *   why "gaveup=1 ..."  we TRIED and never got there. An unqualified OK would
 *                    tell the caller the click landed where it aimed when it
 *                    did not. The status word stays OK so a fail-closed engine
 *                    cannot wedge the daemon, but the ack carries the target
 *                    and the actual read-back so the caller can distinguish a
 *                    converged apply from a give-up without guessing.
 *
 * The bug this whole wave started from was a channel that reported healthy
 * counts while nothing reached the sink. An ack that acks what it discarded,
 * without saying so, is the same sin one layer down.
 */
static void kh_release_btn(KhRamAbsState *s, const char *why)
{
    if (!s->have_btn) {
        return;
    }
    qemu_input_queue_btn(NULL, s->btn, s->btn_down);
    qemu_input_event_sync();
    if (why) {
        kh_send(s, "%" PRIu64 " OK %s\n", s->btn_seq, why);
    } else {
        kh_ok(s, s->btn_seq);
    }
    s->have_btn = false;
}

/* The guest has not read all bytes of the mouse yet. */
static bool kh_unread(void)
{
    Object *mouse = object_resolve_path_type("", TYPE_PS2_MOUSE_DEVICE, NULL);

    return mouse && !ps2_queue_empty(PS2_DEVICE(mouse));
}

/*
 * Rhapsody's PS/2 driver can miss a byte when the guest is busy. From then on
 * it reads the flag byte as motion: every nudge moves the pointer, but by a
 * wrong amount (28 px), and only 200 to 400 ms without a byte bring it back.
 * A visitor's hand never leaves that silence. One byte too many does the same
 * as the silence: after one or two of them the driver is in step again.
 */
static bool kh_ps2_filler(KhRamAbsState *s)
{
    Object *mouse = object_resolve_path_type("", TYPE_PS2_MOUSE_DEVICE, NULL);

    if (!mouse || kh_unread()) {
        return false;
    }
    ps2_queue(PS2_DEVICE(mouse), 0);
    s->stat_fillers++;
    return true;
}

/* A nudge that got lost, or landed on one axis only, is never this far off. */
static bool kh_astray(int got, int wrote, int want)
{
    return got < MIN(wrote, want) - 1 || got > MAX(wrote, want) + 1;
}

/* The publish did not land where it should: write and nudge once more. */
static void kh_retry(KhRamAbsState *s, int x, int y)
{
    if (s->trace) {
        info_report("kh-ramabs: miss want=%d,%d wrote=%d,%d got=%d,%d",
                    s->want_x, s->want_y, s->wrote_x, s->wrote_y, x, y);
    }
    /* A driver in step must never get a filler: that puts it out of step. */
    if (s->ps2_resync && (kh_astray(x, s->wrote_x, s->want_x) ||
                          kh_astray(y, s->wrote_y, s->want_y)) &&
        kh_ps2_filler(s)) {
        int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);

        s->filler = true;
        s->deadline = now + QUIET_MS;
        timer_mod(s->timer, now + 2 * POLL_MS);
        return;
    }
    kh_issue(s);
}

static void kh_probe_step(KhRamAbsState *s)
{
    int x, y;

    kh_read_point(s, &x, &y);
    if (x == s->want_x && y == s->want_y) {
        s->verified = true;
        s->probing = false;
        s->pos_known = true;
        s->pos_x = x;
        s->pos_y = y;
        info_report("kh-ramabs: address 0x%" PRIx64 " VERIFIED (probe landed "
                    "at %d,%d)", s->addr, x, y);
        return;
    }
    if (++s->probe_tries >= PROBE_TRIES) {
        s->probing = false;
        s->verified = false;
        s->stat_probe_fail++;
        error_report("kh-ramabs: address 0x%" PRIx64 " FAILED verification "
                     "(probe wanted %d,%d, guest holds %d,%d) - refusing every "
                     "write; the station must fall back to its relative path. "
                     "The address is derived against one golden checkpoint: if "
                     "the golden was re-baked it must be re-derived.",
                     s->addr, s->want_x, s->want_y, x, y);
        return;
    }
    kh_retry(s, x, y);
}

static void kh_tick(void *opaque)
{
    KhRamAbsState *s = opaque;
    int x, y;

    /*
     * A STOPPED GUEST CAN NEITHER PUBLISH NOR BE OBSERVED, so RESOLVE nothing
     * against one: reading back our own write with the guest asleep is not
     * convergence, and during verification it would be a VERIFIED address --
     * the quiescence hole the read-back closes everywhere else, let in through
     * the one path where the guest cannot act. Stations launch
     * `-loadvm golden -S` and idle-auto-pause, so a stopped guest is a resting
     * state, not an exception.
     *
     * BUT "do not resolve" IS NOT "do nothing", and conflating the two stranded
     * every deferred button edge here: an edge waits behind a target, and while
     * stopped this tick was the only thing that could still reach it, so a
     * click issued against a stopped guest never acked and the daemon's ack
     * deadline eventually tore the connection down. Ack-and-drop is scoped to
     * "the guest cannot possibly apply this", and a stopped guest is exactly
     * that case -- so the edge is released here WITH ITS REASON. Acking a verb
     * the guest cannot possibly apply is required; acking one we merely failed
     * to land would be a lie. The two are different, and only the second is
     * forbidden.
     */
    if (!runstate_is_running()) {
        /*
         * Nothing can be in flight across a stop: the guest consumes no
         * injected event while stopped, and kh_issue's paused branch rewrites
         * the coordinate outright. Clearing this is not cosmetic -- a stuck
         * `issued` makes kh_movea skip kh_issue entirely, which also skips the
         * kh_arm inside it, so the timer stops and NOTHING is left that could
         * release a deferred edge. That is the actual mechanism behind the
         * stranded click; the missing release was only its symptom.
         */
        s->issued = false;
        s->filler = false;
        if (s->have_btn) {
            s->stat_paused++;
            kh_release_btn(s, "paused=1");
        }
        kh_arm(s);
        return;
    }

    if (s->filler) {
        /* the guest must have moved for the filler before the next write */
        if (kh_unread() &&
            qemu_clock_get_ms(QEMU_CLOCK_REALTIME) < s->deadline) {
            timer_mod(s->timer,
                      qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + POLL_MS);
            return;
        }
        s->filler = false;
        kh_issue(s);
        return;
    }
    if (s->probing || s->issued || (s->have_target && s->published)) {
        int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);

        /*
         * A nudge that the guest has not even read is not lost, and a repeat
         * would add up with it: PC/GEOS leaves the mouse alone for 300 ms and
         * more while it draws. The time to a miss starts when it has read it.
         * Until then a newer target can still take the place of this one.
         */
        if (s->issued && now < s->unread_until && kh_unread()) {
            int dx = s->want_x - s->wrote_x, dy = s->want_y - s->wrote_y;
            int nx = s->tgt_x - dx, ny = s->tgt_y - dy;

            if ((s->tgt_x != s->want_x || s->tgt_y != s->want_y) &&
                kh_onscreen(s, nx, ny) && kh_write_point(s, nx, ny)) {
                s->want_x = s->tgt_x;
                s->want_y = s->tgt_y;
                s->wrote_x = nx;
                s->wrote_y = ny;
                s->published = true;
            }
            s->deadline = now + s->settle_ms;
            timer_mod(s->timer, now + POLL_MS);
            return;
        }
        kh_read_point(s, &x, &y);
        if ((x != s->want_x || y != s->want_y) &&
            qemu_clock_get_ms(QEMU_CLOCK_REALTIME) < s->deadline) {
            timer_mod(s->timer, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + POLL_MS);
            return;
        }
    }
    if (s->probing) {
        kh_probe_step(s);
        return;
    }
    if (!s->have_target) {
        return;
    }
    /*
     * Written while stopped, never published. The guest is running now, so
     * publish it for real rather than reading back our own write and calling
     * that arrival. A target that came in behind a publish in flight is not
     * this case: the read-back below settles that publish first.
     */
    if (!s->published && !s->issued) {
        s->publish_tries = 0;
        kh_issue(s);
        return;
    }

    kh_read_point(s, &x, &y);
    if (x == s->want_x && y == s->want_y) {
        s->issued = false;
        s->pos_known = true;
        s->pos_x = x;
        s->pos_y = y;
        s->stat_converged++;
        /*
         * A newer target arrived while that publish was in flight. The wire is
         * clear now, so go there -- and hold any deferred edge until we are at
         * the NEWEST target, not merely at some target.
         */
        if (s->tgt_x != x || s->tgt_y != y) {
            s->publish_tries = 0;
            kh_issue(s);
            return;
        }
        s->have_target = false;
        kh_release_btn(s, NULL);
        return;
    }
    if (++s->publish_tries >= (s->ps2_resync ? 2 : 1) * PUBLISH_TRIES) {
        /*
         * The publish never took. Say so rather than pretending: an unknown
         * position is a legitimate answer and STAT reports it.
         */
        g_autofree char *why = g_strdup_printf(
            "gaveup=1 want=%d,%d got=%d,%d", s->tgt_x, s->tgt_y, x, y);

        s->have_target = false;
        s->issued = false;
        s->pos_known = false;
        /*
         * Counted SEPARATELY from re-issues and from convergences. A give-up
         * folded into a retry counter is invisible in aggregate, which is how a
         * pointer that never arrives can still look healthy.
         */
        s->stat_gaveup++;
        error_report("kh-ramabs: gave up publishing %d,%d after %d tries "
                     "(guest holds %d,%d)", s->tgt_x, s->tgt_y,
                     s->publish_tries, x, y);
        kh_release_btn(s, why);
        return;
    }
    s->stat_reissued++;
    kh_retry(s, x, y);
}

/* ------------------------------------------------------------------ */
/* commands                                                            */

static void kh_start_probe(KhRamAbsState *s)
{
    int x, y;

    s->verified = false;
    s->probing = false;
    s->probe_tries = 0;

    kh_read_point(s, &x, &y);
    if (!kh_onscreen(s, x, y)) {
        s->stat_probe_fail++;
        error_report("kh-ramabs: address 0x%" PRIx64 " holds %d,%d, which is "
                     "not a point on a %ux%u surface - refusing to write. "
                     "Either the address is wrong for this checkpoint or the "
                     "golden was re-baked; re-derive it.",
                     s->addr, x, y, s->width, s->height);
        return;
    }
    /*
     * Probe by re-stating where the guest already is. The visitor's pointer does
     * not move, but this is NOT a no-op and it cannot pass from a standing
     * start: kh_issue writes a DELIBERATELY WRONG value (the target minus the
     * nudge) and proves the write landed by reading it back, and the guest then
     * has to turn that wrong value into the right one by acting on the injected
     * event. Quiescence therefore fails the probe rather than passing it.
     */
    s->probing = true;
    if (s->publish_id == KH_PUBLISH_CRSRNEW) {
        /*
         * `crsrnew` has no nudge, so re-stating the current position would be a
         * genuine no-op and a quiescent guest would PASS -- exactly the false
         * positive this probe exists to prevent. Aim a couple of pixels away
         * instead, inward from the nearer edge so the guest's own pin cannot
         * absorb it, and require `Mouse` to ARRIVE there. That proves the
         * address, the store, the publish and the guest's participation in one
         * step. The visitor's first MOVEA corrects the 2px immediately.
         */
        s->tgt_x = x - kh_dir(x, s->width) * MAC_PROBE_PX;
        s->tgt_y = y - kh_dir(y, s->height) * MAC_PROBE_PX;
    } else {
        s->tgt_x = x;
        s->tgt_y = y;
    }
    s->publish_tries = 0;
    kh_issue(s);
}

static void kh_hello(KhRamAbsState *s)
{
    kh_send(s, "HELLO ramabs/1 caps=movea,btn,sync,stat surf=%ux%u\n",
            s->width, s->height);
    kh_start_probe(s);
}

static void kh_stat(KhRamAbsState *s, uint64_t seq)
{
    if (s->pos_known) {
        kh_send(s, "%" PRIu64 " OK addr=0x%" PRIx64 " layout=%s verified=%s "
                "pos=%d,%d nudge=%d/%dpx refused=%" PRIu64 " reissued=%" PRIu64
                " probefail=%" PRIu64 " converged=%" PRIu64 " gaveup=%" PRIu64
                " paused=%" PRIu64 " fillers=%" PRIu64 "\n",
                seq, s->addr, s->layout, s->verified ? "yes" : "no",
                s->pos_x, s->pos_y, s->nudge_units, s->nudge_px,
                s->stat_refused, s->stat_reissued, s->stat_probe_fail,
                s->stat_converged, s->stat_gaveup, s->stat_paused,
                s->stat_fillers);
    } else {
        kh_send(s, "%" PRIu64 " OK addr=0x%" PRIx64 " layout=%s verified=%s "
                "pos=unknown nudge=%d/%dpx refused=%" PRIu64 " reissued=%"
                PRIu64 " probefail=%" PRIu64 " converged=%" PRIu64 " gaveup=%" PRIu64
                " paused=%" PRIu64 " fillers=%" PRIu64 "\n",
                seq, s->addr, s->layout, s->verified ? "yes" : "no",
                s->nudge_units, s->nudge_px,
                s->stat_refused, s->stat_reissued, s->stat_probe_fail,
                s->stat_converged, s->stat_gaveup, s->stat_paused,
                s->stat_fillers);
    }
}

static void kh_movea(KhRamAbsState *s, uint64_t seq, int x, int y)
{
    if (!s->verified) {
        kh_err(s, seq, "unverified-address");
        return;
    }
    x = MIN(MAX(x, 0), (int)s->width - 1);
    y = MIN(MAX(y, 0), (int)s->height - 1);

    /*
     * LATEST WINS. A newer target supersedes an unconfirmed one -- the visitor's
     * pointer is wherever they last put it, and walking to a superseded
     * position first is only ever visible as lag. While a publish is in flight
     * we record the target and let kh_tick issue it once the wire is clear.
     */
    s->tgt_x = x;
    s->tgt_y = y;
    s->tgt_seq = seq;
    s->have_target = true;
    s->published = false;
    if (!s->issued) {
        s->publish_tries = 0;
        kh_issue(s);
    } else {
        /*
         * A publish is in flight, so this target waits -- but it must not wait
         * on nothing. kh_arm is otherwise only reached through kh_issue, so
         * skipping the issue would also skip the arm and leave a target with no
         * tick pending to resolve it. Never push a pending tick back: targets
         * come faster than settle-ms, and the pointer then stood still for as
         * long as the visitor kept moving, a window in a drag along with it.
         */
        if (!timer_pending(s->timer)) {
            kh_arm(s);
        }
    }
    kh_ok(s, seq);            /* acks on ACCEPT, never on arrival */
}

static void kh_button(KhRamAbsState *s, uint64_t seq, InputButton b, bool down)
{
    if (!s->verified) {
        kh_err(s, seq, "unverified-address");
        return;
    }
    if (s->have_btn) {
        /* one edge in flight at a time: release the old one first */
        kh_release_btn(s, "superseded=1");
    }
    s->btn = b;
    s->btn_down = down;
    s->btn_seq = seq;
    s->have_btn = true;
    if (!s->have_target) {
        kh_release_btn(s, NULL);   /* nothing to wait behind */
    }
}

static bool kh_parse_btn(const char *verb, InputButton *b, bool *down)
{
    int n;

    if (g_str_has_prefix(verb, "DOWN")) {
        *down = true;
        n = atoi(verb + 4);
    } else if (g_str_has_prefix(verb, "UP")) {
        *down = false;
        n = atoi(verb + 2);
    } else {
        return false;
    }
    switch (n) {
    case 1: *b = INPUT_BUTTON_LEFT;   return true;
    case 2: *b = INPUT_BUTTON_MIDDLE; return true;
    case 3: *b = INPUT_BUTTON_RIGHT;  return true;
    default: return false;
    }
}

static void kh_line(KhRamAbsState *s, char *line)
{
    uint64_t seq = 0;
    char verb[32];
    int x, y, n;
    InputButton b;
    bool down;

    if (s->trace) {
        info_report("kh-ramabs: rx %s", line);
    }
    n = sscanf(line, "%" SCNu64 " %31s %d %d", &seq, verb, &x, &y);
    if (n < 2) {
        return;
    }
    if (!strcmp(verb, "MOVEA")) {
        if (n == 4) {
            kh_movea(s, seq, x, y);
        } else {
            kh_err(s, seq, "bad-movea");
        }
    } else if (!strcmp(verb, "STAT")) {
        kh_stat(s, seq);
    } else if (!strcmp(verb, "SYNC")) {
        kh_ok(s, seq);
    } else if (kh_parse_btn(verb, &b, &down)) {
        kh_button(s, seq, b, down);
    } else {
        kh_err(s, seq, "bad-verb");
    }
}

/* ------------------------------------------------------------------ */
/* chardev plumbing                                                    */

static int kh_can_receive(void *opaque)
{
    KhRamAbsState *s = opaque;

    return RX_MAX - s->rx_len - 1;
}

static void kh_receive(void *opaque, const uint8_t *buf, int size)
{
    KhRamAbsState *s = opaque;
    int i;

    for (i = 0; i < size; i++) {
        if (buf[i] == '\n') {
            s->rx[s->rx_len] = '\0';
            kh_line(s, s->rx);
            s->rx_len = 0;
        } else if (s->rx_len < RX_MAX - 1) {
            s->rx[s->rx_len++] = (char)buf[i];
        } else {
            s->rx_len = 0;    /* overlong line: drop it, resync on the newline */
        }
    }
}

static void kh_chr_event(void *opaque, QEMUChrEvent event)
{
    KhRamAbsState *s = opaque;

    switch (event) {
    case CHR_EVENT_OPENED:
        s->connected = true;
        s->rx_len = 0;
        s->have_target = false;
        s->issued = false;
        s->filler = false;
        s->have_btn = false;
        /* Nothing is known until this connection's own probe says so. */
        s->pos_known = false;
        kh_hello(s);
        break;
    case CHR_EVENT_CLOSED:
        s->connected = false;
        s->have_target = false;
        s->issued = false;
        s->filler = false;
        s->have_btn = false;
        s->verified = false;
        s->probing = false;
        timer_del(s->timer);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */

static void kh_realize(DeviceState *dev, Error **errp)
{
    KhRamAbsState *s = KH_RAMABS(dev);

    if (!qemu_chr_fe_backend_connected(&s->chr)) {
        error_setg(errp, "kh-ramabs needs chardev=<id>");
        return;
    }
    if (s->addr == 0) {
        error_setg(errp, "kh-ramabs needs addr=<guest-physical address of the "
                   "guest's own pointer coordinate>");
        return;
    }
    s->ldef = NULL;
    for (size_t i = 0; i < ARRAY_SIZE(kh_layouts); i++) {
        if (strcmp(s->layout, kh_layouts[i].name) == 0) {
            s->ldef = &kh_layouts[i];
            s->layout_id = kh_layouts[i].id;
            break;
        }
    }
    if (!s->ldef) {
        error_setg(errp, "kh-ramabs: unknown layout=%s (have: point16le, "
                   "macpoint16be, point32le, point32le_yx, point16le_yup, "
                   "point16le_yup_yx, point16le_yx, point16be)", s->layout);
        return;
    }
    if (strcmp(s->publish, "nudge") == 0) {
        s->publish_id = KH_PUBLISH_NUDGE;
    } else if (strcmp(s->publish, "crsrnew") == 0) {
        s->publish_id = KH_PUBLISH_CRSRNEW;
    } else {
        error_setg(errp, "kh-ramabs: unknown publish=%s (have: nudge, crsrnew)",
                   s->publish);
        return;
    }
    /*
     * The nudge parameters describe the guest's relative-motion scaling, so
     * they are meaningless under a publish that injects no relative motion.
     * Only require them where they are used, rather than making one profile
     * carry the other's calibration.
     */
    if (s->publish_id == KH_PUBLISH_NUDGE &&
        (s->nudge_px == 0 || s->nudge_units == 0)) {
        error_setg(errp, "kh-ramabs: nudge-units and nudge-px must be non-zero");
        return;
    }
    s->timer = timer_new_ms(QEMU_CLOCK_REALTIME, kh_tick, s);

    qemu_chr_fe_set_handlers(&s->chr, kh_can_receive, kh_receive,
                             kh_chr_event, NULL, s, NULL, true);
}

static void kh_unrealize(DeviceState *dev)
{
    KhRamAbsState *s = KH_RAMABS(dev);

    qemu_chr_fe_set_handlers(&s->chr, NULL, NULL, NULL, NULL, NULL, NULL,
                             false);
    if (s->timer) {
        timer_free(s->timer);
        s->timer = NULL;
    }
}

static const Property kh_ramabs_props[] = {
    DEFINE_PROP_CHR("chardev", KhRamAbsState, chr),
    DEFINE_PROP_UINT64("addr", KhRamAbsState, addr, 0),
    DEFINE_PROP_STRING("layout", KhRamAbsState, layout),
    DEFINE_PROP_STRING("publish", KhRamAbsState, publish),
    DEFINE_PROP_UINT32("width", KhRamAbsState, width, 1024),
    DEFINE_PROP_UINT32("height", KhRamAbsState, height, 768),
    DEFINE_PROP_INT32("nudge-units", KhRamAbsState, nudge_units, 2),
    DEFINE_PROP_INT32("nudge-px", KhRamAbsState, nudge_px, 1),
    DEFINE_PROP_INT32("nudge-units-y", KhRamAbsState, nudge_units_y, 0),
    DEFINE_PROP_BOOL("ps2-resync", KhRamAbsState, ps2_resync, false),
    DEFINE_PROP_UINT32("settle-ms", KhRamAbsState, settle_ms, 24),
    DEFINE_PROP_BOOL("trace", KhRamAbsState, trace, false),
};

static void kh_instance_init(Object *obj)
{
    KhRamAbsState *s = KH_RAMABS(obj);

    s->layout = g_strdup("point16le");
    s->publish = g_strdup("nudge");
}

static void kh_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = kh_realize;
    dc->unrealize = kh_unrealize;
    device_class_set_props(dc, kh_ramabs_props);
    dc->desc = "Absolute pointer by writing the guest's own pointer coordinate";
    dc->user_creatable = true;
    dc->hotpluggable = false;
    /*
     * Deliberately NO dc->vmsd: this device contributes no section to the
     * migration stream, so adding it does not invalidate a station's golden
     * checkpoint.
     */
    set_bit(DEVICE_CATEGORY_MISC, dc->categories);
}

static const TypeInfo kh_ramabs_info = {
    .name          = TYPE_KH_RAMABS,
    .parent        = TYPE_DEVICE,
    .instance_size = sizeof(KhRamAbsState),
    .instance_init = kh_instance_init,
    .class_init    = kh_class_init,
};

static void kh_register_types(void)
{
    type_register_static(&kh_ramabs_info);
}

type_init(kh_register_types)
