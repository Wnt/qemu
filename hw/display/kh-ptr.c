/*
 * kernel-hive: closed-loop absolute pointer for any card with a hardware cursor
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The engine of kernel-hive's artist closed-loop patch
 * (streamhost/qemu-patches/0008), moved out of the Artist: the sensor is the
 * console's cursor_state(), which the Artist, the ATI Rage Pro, the ATI
 * ES1000/RV100 and other LEMU cards have. It injects relative motion into
 * the guest's own mouse and reads back where the guest put its cursor.
 *
 *   -chardev socket,id=ptr0,path=ptr.sock,server=on,wait=off
 *   -device kh-ptr,chardev=ptr0
 *
 * It speaks artistptr/1, so the daemon's artistctl backend drives it as is:
 *      <- HELLO artistptr/1 caps=movea,btn,sync,stat surf=1280x1024
 *      -> <seq> MOVEA <x> <y>        <- <seq> OK   (acks on target-ACCEPT)
 *      -> <seq> DOWN1|UP1|DOWN2|...  <- <seq> OK   (acks when the edge APPLIES)
 *      -> <seq> SYNC | STAT          <- <seq> OK [k=v ...]
 *
 * While the socket is connected this is the only injector of pointer motion.
 * The device has no vmstate: checkpoints load with and without it.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "chardev/char-fe.h"
#include "hw/core/qdev.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "system/runstate.h"
#include "ui/console.h"
#include "ui/input.h"
#include "qom/object.h"

#define TYPE_KH_PTR "kh-ptr"
OBJECT_DECLARE_SIMPLE_TYPE(KHPtrState, KH_PTR)

#define PTR_GLYPH_SLOTS     64
#define PTR_EDGE_CAP        64

struct KHPtrState {
    DeviceState parent_obj;

    QemuConsole *con;
    uint32_t head;

    CharFrontend ptrctl;
    QEMUTimer *ptr_timer;
    bool ptr_open;
    char ptr_rx[256];
    int ptr_rxlen;

    uint32_t ptr_window_ms;
    int ptr_lag;                /* windows the guest took to show a motion */
    uint32_t ptr_deadband;
    uint32_t ptr_move_step;
    uint32_t ptr_tries;
    uint32_t ptr_btn_gap_ms;
    uint32_t ptr_gain_x100;
    bool ptr_reject_short;
    bool ptr_trace;
    bool ptr_trace_pos;

    bool ptr_have_target;
    int ptr_tx, ptr_ty;
    int ptr_win;
    int ptr_osc;
    int ptr_sign_x, ptr_sign_y;
    int ptr_infl_x, ptr_infl_y;
    int ptr_wait;
    int ptr_last_x, ptr_last_y;
    bool ptr_have_last;

    int ptr_hot_x, ptr_hot_y;
    bool ptr_hot_exact;
    uint32_t ptr_last_sig;
    uint32_t ptr_glyph_sig[PTR_GLYPH_SLOTS];
    int ptr_glyph_hx[PTR_GLYPH_SLOTS];
    int ptr_glyph_hy[PTR_GLYPH_SLOTS];
    unsigned ptr_glyph_next;    /* the slot a full bank gives up next */

    int ptr_home_state;
    int ptr_home_win;
    int ptr_home_kick;
    int ptr_home_still;
    int ptr_home_taps;
    int ptr_home_lx, ptr_home_ly;
    bool ptr_home_moved;

    uint8_t ptr_edge_btn[PTR_EDGE_CAP];
    bool ptr_edge_down[PTR_EDGE_CAP];
    uint64_t ptr_edge_seq[PTR_EDGE_CAP];
    unsigned ptr_edge_head, ptr_edge_tail;
    uint32_t ptr_btn_state;
    int64_t ptr_edge_gap_until;
    int64_t ptr_seen_ms;        /* virtual clock at the last window */

    /*
     * Where the pointer is by the counts sent since it was last known. With
     * linear=on (a guest without pointer acceleration, 1 count = 1 px) it
     * tells the hotspot of a cursor image first seen on the way.
     */
    bool ptr_linear;
    uint32_t ptr_knee, ptr_knee_gain;
    uint32_t ptr_still;
    int ptr_dx, ptr_dy;
    int ptr_blind;

    /* knee: one packet at a time, see khptr_window_knee() */
    bool ptr_step_out;          /* a packet is on its way */
    int ptr_step_win;           /* windows since it was sent */
    bool ptr_step_seen;         /* the cursor has changed since */
    int ptr_calm;               /* windows without a change of the cursor */
    uint32_t ptr_calm_sig;
    bool ptr_odd;               /* one count less in the next packet */
    bool ptr_jump_ok;           /* the hotspot in use belongs to this jump */
    int ptr_jump_x, ptr_jump_y;

    int ptr_nudge;              /* see khptr_nudge() */
    int ptr_nudge_dx;
    int ptr_returns;            /* left, for this target */

    uint32_t ptr_reaims;
    uint32_t ptr_giveups;
    int ptr_rehomes;            /* in a row, because the reckoning was off */
};

#define PTR_SPRITE_MAX      64      /* hotspot must live in here */
#define PTR_HOME_STILL      3       /* windows of stillness that mean "pinned" */
#define PTR_HOME_MAX_WIN    96      /* give-up bound, NOT a success criterion  */
#define PTR_HOME_KICK_WIN   128     /* reject-short: windows between two kicks */
#define PTR_INFL_DECAY      2       /* in-flight halves each window            */
#define PTR_OSC_LIMIT       6
#define PTR_STEP_MAX_WIN    30      /* knee: a packet that moves nothing */
#define PTR_NEW_CALM        3       /* knee: a new image is in place */
#define PTR_RETURNS         3       /* back to a target the guest left       */
#define PTR_NUDGE_WIN       4       /* windows between a pixel out and back */
#define PTR_HOME_OUT        100     /* linear: the last step out, and back   */
#define PTR_HOME_TAPS       4       /* knee: small packets to end with */
/*
 * HARD IN-FLIGHT GATE. Never issue a step while the previous one is still on
 * the wire. TCG hppa absorbs PS/2 packets on its own schedule, so a window can
 * elapse with the last step unconsumed; without this gate the loop keeps
 * issuing against a stale reading, overshoots, reverses, trips the oscillation
 * latch and gives up several pixels short. BOUNDED, because an unbounded wait
 * wedges the pointer wherever the guest legitimately cannot move it -- at a
 * screen clamp the step never lands and the loop would never issue again.
 */
#define PTR_INFL_GATE_WIN   6       /* sign reversals that mean "accept here"  */

enum {
    PTR_HOME_IDLE = 0,
    PTR_HOME_KICK,      /* move AWAY from the corner so homing can prove motion */
    PTR_HOME_RUN,
    PTR_HOME_DONE,
};

/* The console is not there yet when the device is realized */
static QemuConsole *khptr_con(KHPtrState *s)
{
    if (!s->con) {
        s->con = qemu_console_lookup_by_index(s->head);
    }
    return s->con;
}

static int khptr_w(KHPtrState *s)
{
    return qemu_console_get_width(khptr_con(s), 1280);
}

static int khptr_h(KHPtrState *s)
{
    return qemu_console_get_height(khptr_con(s), 1024);
}

/* The card's own signature of the cursor image; 0 if it gives none */
static uint32_t khptr_glyph_sig(KHPtrState *s)
{
    QemuCursorState cs;

    if (!qemu_console_hw_cursor_state(khptr_con(s), &cs)) {
        return s->ptr_last_sig;
    }
    return cs.shape ? cs.shape : 1;
}

/* The sprite origin as the card's model itself computes it */
static bool khptr_reading(KHPtrState *s, int *x, int *y)
{
    QemuCursorState cs;

    if (!qemu_console_hw_cursor_state(khptr_con(s), &cs) || !cs.visible) {
        return false;               /* a hidden cursor's registers stop tracking */
    }
    *x = cs.x;
    *y = cs.y;
    return true;
}

static bool khptr_hot_sane(int hx, int hy)
{
    /*
     * A hotspot lives INSIDE the sprite. Bound it AT EVERY PATH THAT RECORDS
     * ONE, not only where one is used: an engine that can store an impossible
     * value and then report it as exact is an engine whose health signal is
     * worthless precisely when it matters.
     */
    return hx > -PTR_SPRITE_MAX && hx < PTR_SPRITE_MAX &&
           hy > -PTR_SPRITE_MAX && hy < PTR_SPRITE_MAX;
}

static void khptr_glyph_store(KHPtrState *s, uint32_t sig, int hx, int hy)
{
    int i;

    if (!khptr_hot_sane(hx, hy)) {
        return;
    }
    for (i = 0; i < PTR_GLYPH_SLOTS; i++) {
        if (s->ptr_glyph_sig[i] == sig || s->ptr_glyph_sig[i] == 0) {
            s->ptr_glyph_sig[i] = sig;
            s->ptr_glyph_hx[i] = hx;
            s->ptr_glyph_hy[i] = hy;
            return;
        }
    }
    i = s->ptr_glyph_next++ % PTR_GLYPH_SLOTS;      /* bank full */
    s->ptr_glyph_sig[i] = sig;
    s->ptr_glyph_hx[i] = hx;
    s->ptr_glyph_hy[i] = hy;
}

static bool khptr_glyph_recall(KHPtrState *s, uint32_t sig, int *hx, int *hy)
{
    int i;

    for (i = 0; i < PTR_GLYPH_SLOTS; i++) {
        if (s->ptr_glyph_sig[i] == sig) {
            *hx = s->ptr_glyph_hx[i];
            *hy = s->ptr_glyph_hy[i];
            return true;
        }
    }
    return false;
}

static void G_GNUC_PRINTF(2, 3) khptr_send(KHPtrState *s,
                                               const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    int n;

    if (!s->ptr_open) {
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        qemu_chr_fe_write_all(&s->ptrctl, (const uint8_t *)buf, MIN(n, (int)sizeof(buf) - 1));
    }
}

static void khptr_ack(KHPtrState *s, uint64_t seq)
{
    khptr_send(s, "%" PRIu64 " OK\n", seq);
}

/*
 * The counts of one mouse packet that move the pointer towards @px pixels
 * without passing it, and in *@did how far they move it: gain-x100 up to
 * knee counts, from there knee-gain-x100 (AIX's X server: 1/2 px a count,
 * from the 65th count 8 px; it takes them so whatever xset m says).
 */
static int khptr_counts(KHPtrState *s, int px, int *did)
{
    int a = abs(px), g = MAX(1, (int)s->ptr_gain_x100), n, m;
    int k = (int)s->ptr_knee, kpx = (k * g + 99) / 100;

    if (k && a >= kpx) {
        n = MIN(k + (a - kpx) * 100 / (int)s->ptr_knee_gain, 127);
        m = kpx + (n - k) * (int)s->ptr_knee_gain / 100;
    } else {
        n = MIN(a * 100 / g, k ? k - 1 : (int)s->ptr_move_step);
        m = n * g / 100;
        n = (m * 100 + g - 1) / g;
        n -= s->ptr_odd && n > 1;
    }
    *did = px < 0 ? -m : m;
    return px < 0 ? -n : n;
}

static void khptr_inject(KHPtrState *s, int dx, int dy)
{
    int mx = dx, my = dy;

    if (s->ptr_linear) {
        /* above the knee the larger axis sets the gain of both: one at a time */
        if (s->ptr_knee && MAX(abs(dx), abs(dy)) * 100 >=
                           (int)(s->ptr_knee * s->ptr_gain_x100)) {
            if (abs(dx) >= abs(dy)) {
                dy = 0;
            } else {
                dx = 0;
            }
        }
        dx = khptr_counts(s, dx, &mx);
        dy = khptr_counts(s, dy, &my);
    }
    if (dx) {
        qemu_input_queue_rel(khptr_con(s), INPUT_AXIS_X, dx);
    }
    if (dy) {
        qemu_input_queue_rel(khptr_con(s), INPUT_AXIS_Y, dy);
    }
    if (dx || dy) {
        qemu_input_event_sync();
    }
    /* the guest clamps the pointer to its screen */
    s->ptr_dx = MAX(0, MIN(khptr_w(s) - 1, s->ptr_dx + mx));
    s->ptr_dy = MAX(0, MIN(khptr_h(s) - 1, s->ptr_dy + my));
}

/*
 * Apply one pending button edge. Edges are deferred behind a converging target
 * so a click can never be delivered while the pointer is still walking -- that
 * is how a press-at-A / motion / release-at-B DRAG gets manufactured out of an
 * ordinary click.
 */
static void khptr_apply_edges(KHPtrState *s)
{
    static const InputButton map[3] = {
        INPUT_BUTTON_LEFT, INPUT_BUTTON_MIDDLE, INPUT_BUTTON_RIGHT
    };
    int64_t now = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);

    while (s->ptr_edge_head != s->ptr_edge_tail) {
        int i = s->ptr_edge_head % PTR_EDGE_CAP;

        if (now < s->ptr_edge_gap_until) {
            return;                 /* pace consecutive edges apart */
        }
        qemu_input_queue_btn(khptr_con(s), map[s->ptr_edge_btn[i]], s->ptr_edge_down[i]);
        qemu_input_event_sync();
        s->ptr_btn_state = s->ptr_edge_down[i]
            ? (s->ptr_btn_state | (1u << s->ptr_edge_btn[i]))
            : (s->ptr_btn_state & ~(1u << s->ptr_edge_btn[i]));
        if (s->ptr_trace) {
            qemu_log("kh-ptr: edge btn%d %s applied\n",
                     s->ptr_edge_btn[i] + 1, s->ptr_edge_down[i] ? "DOWN" : "UP");
        }
        khptr_ack(s, s->ptr_edge_seq[i]);   /* ack when it APPLIES */
        s->ptr_edge_gap_until = now + s->ptr_btn_gap_ms;
        s->ptr_edge_head++;
    }
}

static void khptr_home_start(KHPtrState *s)
{
    s->ptr_step_out = s->ptr_odd = s->ptr_jump_ok = false;
    s->ptr_home_taps = 0;
    s->ptr_nudge = 0;
    s->ptr_home_state = PTR_HOME_KICK;
    s->ptr_home_win = 0;
    s->ptr_home_kick = 0;
    s->ptr_home_still = 0;
    s->ptr_home_moved = false;
}

/*
 * HOME: drive the pointer into the top-left corner so the X server clamps it to
 * a KNOWN position (0,0), which makes the reading the negated hotspot.
 *
 * A QUIESCENT SENSOR IS NOT A CONVERGED SENSOR. An unchanged reading means
 * "pinned against the edge" only if the reading CHANGED FIRST. Stillness from a
 * standing start is indistinguishable from a guest that has simply not consumed
 * the injected motion yet, and concluding on it records `hot = -(wherever the
 * pointer happened to be)` -- an impossible value, reported as exact. So:
 * require proof of motion, THEN require stillness.
 */
/*
 * KICK: shove the pointer AWAY from the corner before homing into it.
 *
 * Homing proves it is pinned by watching the reading stop changing, which is
 * only meaningful if the reading changed in the first place. A session that
 * reconnects while the pointer is ALREADY parked in the corner -- the ordinary
 * case, since the previous session left it there -- would otherwise see perfect
 * stillness from the very first window, never satisfy proof-of-motion, and burn
 * its whole budget before honestly reporting "I do not know". One kick outward
 * makes the subsequent stillness mean something.
 */
/*
 * Windows of stillness that mean the guest has passed every count. A guest on a
 * busy host takes seconds to read its mouse, so this follows the lag measured
 * by the last kick; "still" is the least.
 */
static int khptr_still(KHPtrState *s)
{
    return MAX((int)s->ptr_still,
               s->ptr_reject_short ? MIN(s->ptr_lag, 4 * PTR_HOME_MAX_WIN)
                                   : 0);
}

static void khptr_home_kick(KHPtrState *s)
{
    int x, y, step = (int)s->ptr_move_step;

    if (!khptr_reading(s, &x, &y)) {
        /* Hidden until the mouse moves, as after a loadvm: move it */
        if (++s->ptr_blind % 8 == 1) {
            khptr_inject(s, 4, 4);
        }
        return;
    }
    if (s->ptr_home_kick > 0 &&
        (x != s->ptr_home_lx || y != s->ptr_home_ly)) {
        s->ptr_lag = s->ptr_home_kick;
        s->ptr_home_state = PTR_HOME_RUN;   /* it moved; now home for real */
        s->ptr_home_win = 0;
        s->ptr_home_still = 0;
        s->ptr_home_moved = false;
        return;
    }
    if (s->ptr_reject_short && s->ptr_linear &&
        s->ptr_home_kick < PTR_HOME_KICK_WIN * 8) {
        /*
         * One kick, then wait until it shows. A slow guest reads the kick and
         * the drive back to the corner in one go, and a pointer that began in
         * the corner is then never seen to move. The next kick goes the other
         * way: this one may have been against the far corner.
         */
        if (s->ptr_home_kick % PTR_HOME_KICK_WIN == 0) {
            step = s->ptr_home_kick / PTR_HOME_KICK_WIN % 2 ? -step : step;
            khptr_inject(s, step, step);
        }
        s->ptr_home_kick++;
        s->ptr_home_lx = x;
        s->ptr_home_ly = y;
        return;
    }
    if (++s->ptr_home_kick >= 16) {
        s->ptr_home_state = PTR_HOME_RUN;   /* proceed; RUN still proves motion */
        s->ptr_home_win = 0;
        s->ptr_home_still = 0;
        s->ptr_home_moved = false;
        return;
    }
    s->ptr_home_lx = x;
    s->ptr_home_ly = y;
    khptr_inject(s, step, step);
}

static void khptr_home_window(KHPtrState *s)
{
    int x, y, step;
    bool at_corner, changed;

    if (!khptr_reading(s, &x, &y)) {
        /* Hidden with nothing on its way, it would stay so: move it */
        if (s->ptr_reject_short && ++s->ptr_blind % PTR_HOME_KICK_WIN == 0) {
            khptr_inject(s, -4, -4);
        }
        return;
    }
    changed = s->ptr_home_win > 0 &&
              (x != s->ptr_home_lx || y != s->ptr_home_ly);
    if (changed) {
        s->ptr_home_moved = true;       /* the guest really did move it */
        s->ptr_home_still = 0;
    } else if (s->ptr_home_win > 0) {
        s->ptr_home_still++;
    }
    s->ptr_home_lx = x;
    s->ptr_home_ly = y;

    /*
     * "Pinned" is VERIFIED, not inferred. At the top-left clamp the pointer is
     * (0,0), so the sprite origin must be -hotspot -- which lives inside the
     * sprite. If the reading is not within a sprite of the corner we are not
     * pinned, however still the sensor looks: under TCG the guest consumes PS/2
     * packets on its own schedule, and three windows can pass with motion still
     * queued. That is exactly how a home step records an impossible hotspot and
     * then reports it as exact. Requiring proof of MOTION and proof of PLACE
     * makes both failure modes non-conclusive instead of silently wrong.
     */
    at_corner = abs(x) < PTR_SPRITE_MAX && abs(y) < PTR_SPRITE_MAX;

    /*
     * A sprite that starts right of or below the corner would have a negative
     * hotspot, and there is none: the guest has stopped short, with counts
     * still queued or lost, as a busy one does right after a loadvm. However
     * far out it stands, ask it for the rest.
     */
    if (s->ptr_reject_short && (x > 0 || y > 0) &&
        (!s->ptr_linear || s->ptr_knee || s->ptr_home_taps != 1)) {
        at_corner = false;
        if (s->ptr_home_still && s->ptr_home_still % khptr_still(s) == 0) {
            khptr_inject(s, -MAX(x, 0) - PTR_SPRITE_MAX,
                         -MAX(y, 0) - PTR_SPRITE_MAX);
        }
    }

    if (s->ptr_home_moved && at_corner &&
        (!s->ptr_linear || s->ptr_knee || s->ptr_home_taps == 2) &&
        s->ptr_home_still >= (s->ptr_linear ? 2 * (int)s->ptr_still
                                          : PTR_HOME_STILL)) {
        int hx = -x, hy = -y;

        if (khptr_hot_sane(hx, hy)) {
            s->ptr_hot_x = hx;
            s->ptr_hot_y = hy;
            s->ptr_hot_exact = true;
            s->ptr_dx = s->ptr_dy = 0;
            s->ptr_last_sig = khptr_glyph_sig(s);
            khptr_glyph_store(s, s->ptr_last_sig, hx, hy);
        } else {
            s->ptr_hot_x = s->ptr_hot_y = 0;
            s->ptr_hot_exact = false;
        }
        s->ptr_home_state = PTR_HOME_DONE;
        return;
    }
    if (++s->ptr_home_win >=
        PTR_HOME_MAX_WIN * (s->ptr_reject_short ? 4 : 1) +
        4 * (khptr_still(s) - (int)s->ptr_still)) {
        /* Never converged. Say "I do not know" instead of inventing a number. */
        s->ptr_hot_x = s->ptr_hot_y = 0;
        s->ptr_hot_exact = false;
        s->ptr_home_state = PTR_HOME_DONE;
        return;
    }

    if (s->ptr_linear) {
        /* as many counts as the screen takes, and no more: none may wait */
        int far = -MAX(khptr_w(s), khptr_h(s)), px, n;

        khptr_counts(s, far, &px);
        n = far / MIN(px, -1) + 2;
        if (!s->ptr_knee && s->ptr_home_win <= n) {
            khptr_inject(s, far, far);
            s->ptr_home_still = 0;
        } else if (s->ptr_knee && s->ptr_home_win <= 2 * n) {
            khptr_inject(s, s->ptr_home_win & 1 ? far : 0,
                         s->ptr_home_win & 1 ? 0 : far);
            s->ptr_home_still = 0;
        } else if (!s->ptr_knee) {
            /*
             * Xsun's pointer goes to -1 when it is pushed on at the edge, and
             * comes to 0 with one step from afar. So end with one step out
             * and one back. Seeing the step out also says that the guest has
             * read everything before it, however far behind it was.
             */
            if (s->ptr_home_taps == 0 && at_corner &&
                s->ptr_home_still >= khptr_still(s)) {
                s->ptr_home_taps = 1;
                khptr_inject(s, PTR_HOME_OUT, PTR_HOME_OUT);
                s->ptr_home_still = 0;
            } else if (s->ptr_home_taps == 1 && !at_corner &&
                       s->ptr_home_still >= 4) {
                s->ptr_home_taps = 2;
                khptr_inject(s, -PTR_HOME_OUT - 1, -PTR_HOME_OUT - 1);
                s->ptr_home_still = 0;
            }
        } else if (s->ptr_home_taps < PTR_HOME_TAPS &&
                   s->ptr_home_still >= 4) {
            /* a packet for one axis can bring the other a pixel back out */
            s->ptr_home_taps++;
            khptr_inject(s, -8, -8);
            s->ptr_home_still = 0;
        }
        return;
    }

    /*
     * Pace the drive to the guest rather than to the window: inject when the
     * last step was visibly consumed, and nudge again if we have stalled short
     * of the corner. Injecting every window instead floods the PS/2 queue with
     * thousands of counts that keep shoving at the clamp long after homing.
     */
    if (s->ptr_home_still != 0 && s->ptr_home_still < 2) {
        return;
    }
    if (at_corner && s->ptr_home_still) {
        return;                         /* pinned: let stillness accumulate */
    }
    step = -(int)s->ptr_move_step;
    khptr_inject(s, step, step);
}

/*
 * A glyph swap moves the DRAWN SPRITE without moving the POINTER. A known
 * image's hotspot is used at once, also on the way. A new one is measured at
 * rest: by the counts sent since the pointer was last known (linear=on), or,
 * if the swap came while the pointer stood still, by how far the sprite moved.
 * Returns true if the hotspot in use changed.
 */
static bool khptr_track_glyph(KHPtrState *s, int x, int y, bool rest)
{
    uint32_t sig = khptr_glyph_sig(s);
    int ox = s->ptr_hot_x, oy = s->ptr_hot_y, hx, hy;

    if (sig == s->ptr_last_sig || s->ptr_last_sig == 0) {
        s->ptr_last_sig = sig;
        return false;
    }
    if (khptr_glyph_recall(s, sig, &hx, &hy)) {
        s->ptr_hot_exact = true;
    } else if (!rest) {
        return false;                   /* the old hotspot is the guess */
    } else {
        if (s->ptr_linear) {
            hx = s->ptr_dx - x;
            hy = s->ptr_dy - y;
        } else if (!s->ptr_have_target && s->ptr_have_last) {
            hx = ox - (x - s->ptr_last_x);
            hy = oy - (y - s->ptr_last_y);
        } else {
            hx = hy = PTR_SPRITE_MAX;
        }
        if (hx < 0 || hy < 0 || !khptr_hot_sane(hx, hy)) {
            s->ptr_hot_exact = false;   /* honest: this glyph is unmeasured */
            s->ptr_last_sig = sig;
            if (s->ptr_reject_short && s->ptr_linear && s->ptr_rehomes < 3) {
                /*
                 * No image is that far from its pointer: a packet was lost in a
                 * full queue, and the reckoning is off. Start from the corner
                 * again; a target waits until that is done.
                 */
                s->ptr_rehomes++;
                s->ptr_last_sig = 0;
                if (!s->ptr_have_target) {
                    /* It had arrived: go back there, do not stay in the corner */
                    s->ptr_tx = MAX(0, MIN(khptr_w(s) - 1, s->ptr_dx));
                    s->ptr_ty = MAX(0, MIN(khptr_h(s) - 1, s->ptr_dy));
                    s->ptr_have_target = true;
                    s->ptr_osc = 0;
                    s->ptr_wait = 0;
                }
                if (s->ptr_trace) {
                    qemu_log("kh-ptr: image %08x at %d,%d is not at %d,%d: "
                             "home, then %d,%d\n", sig, x, y, s->ptr_dx,
                             s->ptr_dy, s->ptr_tx, s->ptr_ty);
                }
                khptr_home_start(s);
            }
            return false;
        }
        khptr_glyph_store(s, sig, hx, hy);
        s->ptr_hot_exact = true;
        s->ptr_rehomes = 0;
        if (s->ptr_trace) {
            qemu_log("kh-ptr: image %08x hotspot %d,%d\n", sig, hx, hy);
        }
    }
    s->ptr_hot_x = hx;
    s->ptr_hot_y = hy;
    s->ptr_last_sig = sig;
    return hx != ox || hy != oy;
}

/*
 * Xsun moves the cursor as the mouse interrupts, but when it changes the image
 * it draws the new one where the event it is working on was, and that can be
 * far behind on a busy guest. The image then stands beside the pointer, for a
 * tenth of a second or until the mouse moves. So an image off its place does
 * not say that the pointer is there: move the mouse a pixel and back first,
 * which makes the guest draw the image where the pointer is.
 * Returns true while that goes on.
 */
static bool khptr_nudge(KHPtrState *s)
{
    if (s->ptr_nudge == 0) {
        if (s->ptr_btn_state) {
            return false;               /* a pixel could begin a drag */
        }
        s->ptr_nudge_dx = s->ptr_dx > 0 ? -1 : 1;
        khptr_inject(s, s->ptr_nudge_dx, 0);
        s->ptr_nudge = 1;
        return true;
    }
    if (s->ptr_nudge == 1) {
        khptr_inject(s, -s->ptr_nudge_dx, 0);
        s->ptr_nudge = 2;
        return true;
    }
    return false;
}

/*
 * linear=on and no target: nothing was sent, so the pointer stands where it
 * was, whatever the image does. Only an image that stays off its place after
 * a nudge says that the guest itself has moved the pointer. Xsun does that on
 * a busy guest right after a loadvm, so go back to the target, but not for
 * ever: a program may want the pointer elsewhere.
 */
static void khptr_rest_linear(KHPtrState *s, int x, int y)
{
    uint32_t sig = khptr_glyph_sig(s);
    int hx, hy;

    if (s->ptr_have_last && x == s->ptr_last_x && y == s->ptr_last_y &&
        sig == s->ptr_calm_sig) {
        s->ptr_calm++;
    } else {
        s->ptr_calm = 0;
    }
    s->ptr_last_x = x;
    s->ptr_last_y = y;
    s->ptr_calm_sig = sig;
    s->ptr_have_last = true;

    if (s->ptr_nudge != 1 && khptr_glyph_recall(s, sig, &hx, &hy) &&
        x + hx == s->ptr_dx && y + hy == s->ptr_dy) {
        s->ptr_nudge = 0;
        s->ptr_hot_x = hx;
        s->ptr_hot_y = hy;
        s->ptr_hot_exact = true;
        s->ptr_last_sig = sig;
    } else if (s->ptr_nudge == 1) {
        if (++s->ptr_wait >= PTR_NUDGE_WIN) {
            s->ptr_wait = s->ptr_calm = 0;
            khptr_nudge(s);             /* and back */
        }
    } else if (s->ptr_calm >= khptr_still(s)) {
        s->ptr_calm = s->ptr_wait = 0;
        if (khptr_glyph_recall(s, sig, &hx, &hy)) {
            if (!khptr_nudge(s) && !s->ptr_btn_state) {
                s->ptr_dx = x + hx;
                s->ptr_dy = y + hy;
                if (s->ptr_returns) {
                    s->ptr_returns--;
                    s->ptr_have_target = true;
                }
            }
        } else {
            hx = s->ptr_dx - x;
            hy = s->ptr_dy - y;
            if ((hx >= 0 && hy >= 0 && khptr_hot_sane(hx, hy)) ||
                (!khptr_nudge(s) && !s->ptr_btn_state)) {
                s->ptr_last_sig = ~sig;
                khptr_track_glyph(s, x, y, true);
            }
        }
    }
    if (s->ptr_home_state == PTR_HOME_DONE) {
        khptr_apply_edges(s);
    }
}

/*
 * linear=on: 1 count moves the pointer 1 px, so the counts sent say where it
 * will be, however slowly the guest's mouse takes them (a serial Sun mouse
 * passes 24 packets a second). Send the whole way at once, wait until the
 * cursor stands still, and check: a known image that is not on the target
 * means lost counts, so go on from where it really is.
 */
static void khptr_window_linear(KHPtrState *s, int x, int y)
{
    int ex = s->ptr_tx - s->ptr_dx, ey = s->ptr_ty - s->ptr_dy;
    uint32_t sig;
    int px, py;

    if (s->ptr_nudge == 1 && ex == -s->ptr_nudge_dx && !ey) {
        if (++s->ptr_wait >= PTR_NUDGE_WIN) {
            s->ptr_wait = 0;
            khptr_nudge(s);             /* and back */
        }
        return;
    }
    if (ex || ey) {
        khptr_inject(s, ex, ey);        /* as much as one packet takes */
        s->ptr_wait = 0;
        s->ptr_nudge = 0;
        s->ptr_last_x = x;
        s->ptr_last_y = y;
        return;
    }
    khptr_track_glyph(s, x, y, false);
    sig = khptr_glyph_sig(s);
    px = x + s->ptr_hot_x;
    py = y + s->ptr_hot_y;
    if (sig == s->ptr_last_sig && s->ptr_hot_exact &&
        abs(px - s->ptr_tx) <= (int)s->ptr_deadband &&
        abs(py - s->ptr_ty) <= (int)s->ptr_deadband) {
        s->ptr_nudge = 0;
        s->ptr_have_target = false;
        s->ptr_have_last = true;
        khptr_apply_edges(s);
        return;
    }
    if (x != s->ptr_last_x || y != s->ptr_last_y) {
        s->ptr_wait = 0;                    /* still on its way */
    } else {
        s->ptr_wait++;
    }
    s->ptr_last_x = x;
    s->ptr_last_y = y;
    if (s->ptr_wait < khptr_still(s)) {
        return;
    }
    s->ptr_wait = 0;
    if (khptr_nudge(s)) {
        return;
    }
    if (sig != s->ptr_last_sig || !s->ptr_hot_exact) {
        /* a new image, at rest where the counts put it */
        s->ptr_last_sig ^= sig == s->ptr_last_sig;
        khptr_track_glyph(s, x, y, true);
        if (s->ptr_hot_exact || s->ptr_home_state != PTR_HOME_DONE) {
            return;                         /* the next window accepts it */
        }
    } else if (++s->ptr_osc < 8) {
        s->ptr_dx = px;
        s->ptr_dy = py;
        return;
    }
    s->ptr_giveups++;
    s->ptr_have_target = false;
    s->ptr_have_last = true;
    khptr_apply_edges(s);
}

/*
 * knee: a guest that accelerates. Two packets it has not read yet become one
 * in the USB mouse's queue, and the sum moves the pointer by another gain, so
 * the counts say little about a way of many packets. Send one, wait until the
 * cursor shows it, and read the position again off the image: an error never
 * outlives a step. The hotspot of an image not seen before comes from the card,
 * which saw how far the change of the image moved it (QemuCursorState.jump_x);
 * if it does not say, from where that single packet took the pointer.
 */
static void khptr_window_knee(KHPtrState *s, int x, int y)
{
    uint32_t sig = khptr_glyph_sig(s);
    int hx, hy, calm = 1;
    QemuCursorState cs;
    bool known, jump;

    if (s->ptr_have_last && x == s->ptr_last_x && y == s->ptr_last_y &&
        sig == s->ptr_calm_sig) {
        s->ptr_calm++;
    } else {
        s->ptr_step_seen |= s->ptr_have_last;
        s->ptr_calm = 0;
    }
    s->ptr_last_x = x;
    s->ptr_last_y = y;
    s->ptr_calm_sig = sig;
    s->ptr_have_last = true;

    qemu_console_hw_cursor_state(khptr_con(s), &cs);
    jump = cs.has_jump && s->ptr_jump_ok;
    known = khptr_glyph_recall(s, sig, &hx, &hy);
    if (!known && jump) {
        hx = s->ptr_hot_x - (cs.jump_x - s->ptr_jump_x);
        hy = s->ptr_hot_y - (cs.jump_y - s->ptr_jump_y);
    } else if (!known) {
        hx = s->ptr_dx - x;
        hy = s->ptr_dy - y;
        calm = PTR_NEW_CALM;
    }
    if (s->ptr_step_out) {
        s->ptr_step_win++;
        if (!((known || jump) && x + hx == s->ptr_dx && y + hy == s->ptr_dy) &&
            !(s->ptr_step_seen && s->ptr_calm >= calm) &&
            s->ptr_step_win < PTR_STEP_MAX_WIN) {
            return;
        }
    } else if (s->ptr_calm < calm) {
        return;
    }

    if (!known && hx >= 0 && hy >= 0 && khptr_hot_sane(hx, hy)) {
        khptr_glyph_store(s, sig, hx, hy);
        known = true;
        if (s->ptr_trace) {
            qemu_log("kh-ptr: image %08x hotspot %d,%d%s\n", sig, hx, hy,
                     jump ? "" : " by the counts");
        }
    }
    /* Off by a pixel: the guest keeps halves. An odd count takes them away. */
    s->ptr_odd = s->ptr_step_out && !s->ptr_odd &&
                 (x + hx != s->ptr_dx || y + hy != s->ptr_dy);
    s->ptr_step_out = false;
    s->ptr_last_sig = sig;
    s->ptr_hot_exact = known;
    if (known) {
        s->ptr_hot_x = hx;
        s->ptr_hot_y = hy;
        s->ptr_dx = x + hx;
        s->ptr_dy = y + hy;
        s->ptr_jump_ok = cs.has_jump;
        s->ptr_jump_x = cs.jump_x;
        s->ptr_jump_y = cs.jump_y;
    }

    if (!s->ptr_have_target) {
        khptr_apply_edges(s);
        return;
    }
    hx = s->ptr_tx - s->ptr_dx;
    hy = s->ptr_ty - s->ptr_dy;
    if ((abs(hx) <= (int)s->ptr_deadband && abs(hy) <= (int)s->ptr_deadband) ||
        ++s->ptr_win >= (int)s->ptr_tries) {
        s->ptr_giveups += s->ptr_win >= (int)s->ptr_tries;
        s->ptr_have_target = false;
        khptr_apply_edges(s);
        return;
    }
    khptr_inject(s, hx, hy);
    s->ptr_step_out = true;
    s->ptr_step_seen = false;
    s->ptr_step_win = 0;
}

static void khptr_window(void *opaque)
{
    KHPtrState *s = opaque;
    int x, y, px, py, ex, ey, sx, sy, cap;

    s->ptr_seen_ms = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);
    timer_mod(s->ptr_timer, s->ptr_seen_ms + s->ptr_window_ms);

    if (!s->ptr_open) {
        return;
    }
    if (s->ptr_home_state == PTR_HOME_KICK) {
        khptr_home_kick(s);
        return;
    }
    if (s->ptr_home_state == PTR_HOME_RUN) {
        khptr_home_window(s);
        return;
    }
    if (!khptr_reading(s, &x, &y)) {
        /* A guest that hides its pointer shows it again as the mouse moves */
        if (s->ptr_have_target && ++s->ptr_blind % 8 == 0) {
            khptr_inject(s, s->ptr_dx > 8 ? -1 : 1, 0);
        }
        return;                     /* untrusted this window; do NOT guess */
    }

    if (s->ptr_linear && s->ptr_knee) {
        khptr_window_knee(s, x, y);
        return;
    }

    if (s->ptr_linear && !s->ptr_have_target) {
        khptr_rest_linear(s, x, y);
        return;
    }
    if (!s->ptr_have_target) {
        /* At rest is the only safe moment to learn a glyph's hotspot. */
        khptr_track_glyph(s, x, y, true);
        if (s->ptr_home_state != PTR_HOME_DONE) {
            return;
        }
        if (s->ptr_hot_exact) {
            s->ptr_dx = x + s->ptr_hot_x;
            s->ptr_dy = y + s->ptr_hot_y;
        }
        s->ptr_last_x = x;
        s->ptr_last_y = y;
        s->ptr_have_last = true;
        khptr_apply_edges(s);
        return;
    }

    if (s->ptr_linear) {
        khptr_window_linear(s, x, y);
        return;
    }
    if (khptr_track_glyph(s, x, y, false)) {
        s->ptr_have_last = false;       /* the sprite jumped, not the pointer */
    }

    /* Retire in-flight by pixels we OBSERVED move, then decay the remainder. */
    if (s->ptr_have_last) {
        s->ptr_infl_x -= (x - s->ptr_last_x);
        s->ptr_infl_y -= (y - s->ptr_last_y);
    }
    s->ptr_infl_x /= PTR_INFL_DECAY;
    s->ptr_infl_y /= PTR_INFL_DECAY;
    s->ptr_last_x = x;
    s->ptr_last_y = y;
    s->ptr_have_last = true;

    px = x + s->ptr_hot_x;
    py = y + s->ptr_hot_y;
    ex = s->ptr_tx - px - (int)s->ptr_infl_x;
    ey = s->ptr_ty - py - (int)s->ptr_infl_y;

    if (s->ptr_trace_pos) {
        qemu_log("kh-ptr: r=%d,%d hot=%d,%d(%s) p=%d,%d t=%d,%d e=%d,%d w=%d\n",
                 x, y, s->ptr_hot_x, s->ptr_hot_y,
                 s->ptr_hot_exact ? "exact" : "UNKNOWN",
                 px, py, s->ptr_tx, s->ptr_ty, ex, ey, s->ptr_win);
    }

    /*
     * Converged means AT REST at the target, not merely predicted to arrive.
     * The error already has the in-flight estimate subtracted, so a target can
     * look reached while counts are still queued in the guest's PS/2 buffer --
     * and those counts then carry the pointer PAST it, typically into a screen
     * clamp where it cannot come back on its own. Settling the in-flight before
     * declaring victory costs a couple of windows and is the difference between
     * landing on the pixel and landing near it.
     */
    if (abs(ex) <= (int)s->ptr_deadband && abs(ey) <= (int)s->ptr_deadband &&
        !s->ptr_infl_x && !s->ptr_infl_y) {
        if (khptr_track_glyph(s, x, y, true)) {
            return;                 /* a new image's hotspot: aim again */
        }
        s->ptr_have_target = false;
        s->ptr_infl_x = s->ptr_infl_y = 0;
        khptr_apply_edges(s);
        return;
    }

    /*
     * OSCILLATION LATCH. Repeated sign reversal means the READING is moving
     * with the pointer (a glyph swap under the cursor), not that we keep
     * missing: accept where we are rather than hunt forever.
     */
    if ((ex > 0) != (s->ptr_sign_x > 0) || (ey > 0) != (s->ptr_sign_y > 0)) {
        s->ptr_osc++;
    }
    s->ptr_sign_x = ex;
    s->ptr_sign_y = ey;
    if (s->ptr_osc >= PTR_OSC_LIMIT || ++s->ptr_win >= (int)s->ptr_tries) {
        s->ptr_have_target = false;
        s->ptr_giveups++;
        s->ptr_infl_x = s->ptr_infl_y = 0;
        khptr_apply_edges(s);
        return;
    }

    if ((s->ptr_infl_x || s->ptr_infl_y) && ++s->ptr_wait < PTR_INFL_GATE_WIN) {
        return;                     /* last step still unconsumed; do not stack */
    }

    /*
     * GAIN IS A STEP SIZER ONLY. A wrong gain costs convergence speed, never
     * accuracy, because the next window re-reads the truth. The margin keeps
     * the step just short of the error so we never extrapolate ahead of real
     * observed movement.
     */
    sx = (ex * 100) / (int)(s->ptr_gain_x100 * 110 / 100);
    sy = (ey * 100) / (int)(s->ptr_gain_x100 * 110 / 100);
    cap = (int)s->ptr_move_step;
    sx = MAX(-cap, MIN(cap, sx));
    sy = MAX(-cap, MIN(cap, sy));
    if (sx == 0 && ex) {
        sx = ex > 0 ? 1 : -1;       /* never a step OPPOSING the measured error */
    }
    if (sy == 0 && ey) {
        sy = ey > 0 ? 1 : -1;
    }
    if (s->ptr_trace) {
        qemu_log("kh-ptr: step %+d,%+d (err %+d,%+d, infl %+d,%+d)\n",
                 sx, sy, ex, ey, s->ptr_infl_x, s->ptr_infl_y);
    }
    khptr_inject(s, sx, sy);
    s->ptr_infl_x += sx;
    s->ptr_infl_y += sy;
    s->ptr_wait = 0;
}

static void khptr_line(KHPtrState *s, char *line)
{
    uint64_t seq = 0;
    char verb[16];
    int x, y, n;

    if (s->ptr_trace) {
        qemu_log("kh-ptr: rx %s\n", line);
    }
    if (sscanf(line, "%" SCNu64 " %15s%n", &seq, verb, &n) < 2) {
        return;
    }
    if (!strcmp(verb, "MOVEA")) {
        if (sscanf(line + n, " %d %d", &x, &y) == 2) {
            s->ptr_tx = MAX(0, MIN(khptr_w(s) - 1, x));
            s->ptr_ty = MAX(0, MIN(khptr_h(s) - 1, y));
            s->ptr_have_target = true;
            s->ptr_win = 0;
            s->ptr_osc = 0;
            s->ptr_wait = 0;
            s->ptr_returns = PTR_RETURNS;
            s->ptr_reaims++;
        }
        khptr_ack(s, seq);             /* acks on ACCEPT, not on arrival */
    } else if (!strncmp(verb, "DOWN", 4) || !strncmp(verb, "UP", 2)) {
        bool down = verb[0] == 'D';
        int btn = (down ? verb[4] : verb[2]) - '1';
        int slot;

        if (btn < 0 || btn > 2) {
            khptr_ack(s, seq);
            return;
        }
        if (s->ptr_edge_tail - s->ptr_edge_head >= PTR_EDGE_CAP) {
            khptr_ack(s, seq);         /* bounded queue: drop, never block */
            return;
        }
        slot = s->ptr_edge_tail % PTR_EDGE_CAP;
        s->ptr_edge_btn[slot] = btn;
        s->ptr_edge_down[slot] = down;
        s->ptr_edge_seq[slot] = seq;
        s->ptr_edge_tail++;
    } else if (!strcmp(verb, "STAT")) {
        int rx = 0, ry = 0;
        bool ok = khptr_reading(s, &rx, &ry);

        khptr_send(s,
            "%" PRIu64 " OK reading=%d,%d valid=%d hot=%d,%d hot_exact=%d "
            "home=%s target=%d,%d aiming=%d gain=%u queue=%d reaims=%u "
            "giveups=%u running=%d\n",
            seq, rx, ry, ok, s->ptr_hot_x, s->ptr_hot_y, s->ptr_hot_exact,
            s->ptr_home_state == PTR_HOME_DONE
                ? (s->ptr_hot_exact ? "measured" : "UNKNOWN")
                : (s->ptr_home_state == PTR_HOME_KICK ? "kick" : "running"),
            s->ptr_tx, s->ptr_ty, s->ptr_have_target, s->ptr_gain_x100,
            (int)(s->ptr_edge_tail - s->ptr_edge_head), s->ptr_reaims,
            s->ptr_giveups, runstate_is_running());
    } else {
        khptr_ack(s, seq);             /* SYNC and anything else */
    }
}

static int khptr_can_receive(void *opaque)
{
    KHPtrState *s = opaque;
    return sizeof(s->ptr_rx) - s->ptr_rxlen - 1;
}

static void khptr_receive(void *opaque, const uint8_t *buf, int size)
{
    KHPtrState *s = opaque;
    int i;

    for (i = 0; i < size; i++) {
        if (buf[i] == '\n' || s->ptr_rxlen >= (int)sizeof(s->ptr_rx) - 1) {
            s->ptr_rx[s->ptr_rxlen] = '\0';
            if (s->ptr_rxlen) {
                khptr_line(s, s->ptr_rx);
            }
            s->ptr_rxlen = 0;
        } else {
            s->ptr_rx[s->ptr_rxlen++] = buf[i];
        }
    }
}

static void khptr_event(void *opaque, QEMUChrEvent ev)
{
    KHPtrState *s = opaque;

    switch (ev) {
    case CHR_EVENT_OPENED:
        s->ptr_open = true;
        s->ptr_rxlen = 0;
        s->ptr_have_target = false;
        s->ptr_have_last = false;
        s->ptr_edge_head = s->ptr_edge_tail = 0;
        s->ptr_btn_state = 0;
        s->ptr_last_sig = 0;
        s->ptr_hot_exact = false;
        s->ptr_hot_x = s->ptr_hot_y = 0;
        /* Force ONE clamp per session so the hotspot is named, never guessed. */
        khptr_home_start(s);
        khptr_send(s, "HELLO artistptr/1 caps=movea,btn,sync,stat "
                           "surf=%dx%d\n", khptr_w(s), khptr_h(s));
        break;
    case CHR_EVENT_CLOSED:
        s->ptr_open = false;
        s->ptr_have_target = false;
        break;
    default:
        break;
    }
}

/*
 * What the counts sent say about the pointer ends with the guest they were sent
 * to. A restore rewinds the virtual clock, and the pointer is then where the
 * checkpoint had it: read that off the sprite if its hotspot is known, and home
 * again if it is not, or if the stop came before homing was done.
 */
static void khptr_after_stop(KHPtrState *s)
{
    bool restored = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) < s->ptr_seen_ms;
    uint32_t sig = khptr_glyph_sig(s);
    int x, y, hx, hy;

    s->ptr_seen_ms = 0;
    if (!restored && (!s->ptr_reject_short ||
                      (s->ptr_home_state == PTR_HOME_DONE &&
                       s->ptr_hot_exact))) {
        return;
    }
    s->ptr_jump_ok = false;
    if (s->ptr_home_state == PTR_HOME_DONE && khptr_reading(s, &x, &y) &&
        khptr_glyph_recall(s, sig, &hx, &hy)) {
        s->ptr_hot_x = hx;
        s->ptr_hot_y = hy;
        s->ptr_hot_exact = true;
        s->ptr_last_sig = sig;
        s->ptr_dx = x + hx;
        s->ptr_dy = y + hy;
        return;
    }
    s->ptr_last_sig = 0;
    khptr_home_start(s);
}

/*
 * RESTORE IS NOT A PAUSE, AND THE VIRTUAL CLOCK IS WHY.
 *
 * The window timer is a QEMU_CLOCK_VIRTUAL timer that re-arms itself, from
 * inside its own callback, to `virtual_now + ptr_window_ms`. A `loadvm` REWINDS
 * QEMU_CLOCK_VIRTUAL to the value stored in the snapshot -- which, on a station
 * that was itself started `-loadvm golden -S`, is earlier than the live clock by
 * the whole elapsed session. The already-pending expiry therefore lands that
 * same elapsed session IN THE FUTURE of the restored clock, and
 * khptr_window() simply never runs again.
 *
 * Nothing else heals it. MOVEA is acked from the receive path, so the daemon
 * keeps getting OKs and its ack watchdog stays quiet on move-only traffic; the
 * reconnect that watchdog eventually forces re-runs CHR_EVENT_OPENED, which
 * resets engine STATE but does not re-arm this timer. What the visitor sees is
 * a pointer frozen mid-target (STAT reports `aiming=1` with `giveups=0` -- it is
 * not giving up, it never gets a window), button edges that pile up unapplied
 * because applying them is this timer's job, and -- because a click is what
 * moves keyboard focus -- a keyboard that "stopped working". One stalled timer,
 * all three symptoms.
 *
 * Measured on a clone with the live device set: a 60 s session before the
 * restore froze the pointer for 63 s; a real visitor's session freezes it for
 * as long as they had been there.
 *
 * So re-arm whenever the machine (re-)enters `running`. That covers loadvm+cont
 * -- the Restore button, via scripts/serve/reset-tile.sh -- and is a harmless
 * re-arm on an ordinary idle-auto-pause resume.
 */
static void khptr_vm_state_change(void *opaque, bool running,
                                       RunState state)
{
    KHPtrState *s = opaque;

    if (!running || !s->ptr_timer) {
        return;
    }
    /*
     * Drop the reckoning that described the PRE-RESTORE guest. The cursor has
     * teleported to wherever the checkpoint had it, and every count we had in
     * flight died with the PS/2 queue the restore replaced, so retiring
     * in-flight against the next reading would charge the engine for a jump it
     * did not cause. ptr_edge_gap_until is a deadline denominated in the OLD
     * clock and would block edges for the same interval, so it goes too.
     *
     * The measured hotspot deliberately SURVIVES: it is a property of the cursor
     * GLYPH, not of its position, and a loadvm of this station's own checkpoint
     * restores the same glyph. Re-homing here would clamp the pointer into the
     * corner on every Restore, in front of the visitor, to re-learn a number we
     * already hold.
     *
     * With linear=on the reckoned position must not survive a restore: if the
     * checkpoint's image has not been seen yet, or is hidden, nothing corrects
     * it, and every target is then off by how far the pointer had been moved.
     * khptr_after_stop() reads it off a known image, or homes once.
     */
    s->ptr_have_last = false;
    s->ptr_step_out = s->ptr_odd = false;
    s->ptr_nudge = s->ptr_returns = 0;
    s->ptr_infl_x = s->ptr_infl_y = 0;
    s->ptr_win = 0;
    s->ptr_osc = 0;
    s->ptr_wait = 0;
    s->ptr_edge_gap_until = 0;
    if ((s->ptr_reject_short || s->ptr_linear) && s->ptr_open) {
        khptr_after_stop(s);
    }
    timer_mod(s->ptr_timer,
              qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + s->ptr_window_ms);
}

static void khptr_init(KHPtrState *s)
{
    if (!qemu_chr_fe_backend_connected(&s->ptrctl)) {
        return;                     /* loop not armed; station runs dbus-rel */
    }
    qemu_chr_fe_set_handlers(&s->ptrctl, khptr_can_receive,
                             khptr_receive, khptr_event,
                             NULL, s, NULL, true);
    /*
     * QEMU_CLOCK_VIRTUAL is deliberate: the window measures GUEST time, and the
     * loop must not advance while the guest is not running -- it would burn its
     * try budget against a pointer that cannot move. The consequence is that a
     * paused guest acks nothing, which matters on this station more than on any
     * other: hpuxvue starts `-loadvm golden -S` AND idle-auto-pauses after 60 s,
     * so a returning visitor is the COMMON path, not an edge case. MOVEA acks on
     * ACCEPT rather than on convergence precisely so that a pause cannot stall
     * the daemon's ack pipeline; only button edges wait for the guest, and the
     * daemon resumes it on input well inside the ack deadline.
     */
    s->ptr_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, khptr_window, s);
    timer_mod(s->ptr_timer,
              qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + s->ptr_window_ms);
    qemu_add_vm_change_state_handler(khptr_vm_state_change, s);
}

static void khptr_realize(DeviceState *dev, Error **errp)
{
    KHPtrState *s = KH_PTR(dev);

    if (!qemu_chr_fe_backend_connected(&s->ptrctl)) {
        error_setg(errp, "kh-ptr needs chardev=");
        return;
    }
    khptr_init(s);
}

static const Property khptr_props[] = {
    DEFINE_PROP_CHR("chardev",         KHPtrState, ptrctl),
    DEFINE_PROP_UINT32("head",         KHPtrState, head, 0),
    DEFINE_PROP_UINT32("window-ms",    KHPtrState, ptr_window_ms, 16),
    DEFINE_PROP_UINT32("deadband",     KHPtrState, ptr_deadband, 0),
    DEFINE_PROP_UINT32("move-step",    KHPtrState, ptr_move_step, 120),
    DEFINE_PROP_UINT32("tries",        KHPtrState, ptr_tries, 90),
    DEFINE_PROP_UINT32("btn-gap-ms",   KHPtrState, ptr_btn_gap_ms, 24),
    /* px per count x100; it only sizes the steps */
    DEFINE_PROP_UINT32("gain-x100",    KHPtrState, ptr_gain_x100, 100),
    DEFINE_PROP_BOOL("linear",         KHPtrState, ptr_linear, true),
    DEFINE_PROP_UINT32("knee",         KHPtrState, ptr_knee, 0),
    DEFINE_PROP_UINT32("knee-gain-x100", KHPtrState, ptr_knee_gain, 100),
    /* windows without motion that mean the mouse has passed every count */
    DEFINE_PROP_UINT32("still",        KHPtrState, ptr_still, 10),
    /* never take a stop short of the corner for the corner, and wait longer */
    DEFINE_PROP_BOOL("reject-short",   KHPtrState, ptr_reject_short, false),
    DEFINE_PROP_BOOL("trace",          KHPtrState, ptr_trace, false),
    DEFINE_PROP_BOOL("trace-pos",      KHPtrState, ptr_trace_pos, false),
};

static void khptr_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = khptr_realize;
    dc->desc = "closed-loop absolute pointer over the card's hardware cursor";
    dc->user_creatable = true;
    dc->hotpluggable = false;
    device_class_set_props(dc, khptr_props);
    set_bit(DEVICE_CATEGORY_INPUT, dc->categories);
}

static const TypeInfo khptr_info = {
    .name = TYPE_KH_PTR,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(KHPtrState),
    .class_init = khptr_class_init,
};

static void khptr_register(void)
{
    type_register_static(&khptr_info);
}
type_init(khptr_register)
