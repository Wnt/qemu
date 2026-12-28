/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the scanner's servo block
 * and the mechanism behind it. V = known from the firmware and exercised in a run,
 * S = known from the firmware only,
 * I = inferred.
 *
 * The firmware side is a software
 * position servo for two DC motors with quadrature encoders, the flatbed
 * carriage ("motor 0") and the ADF feed ("motor 1"). Hardware it uses:
 *  - this block: per motor a sample timer and an encoder counter, plus the
 *    two ADF paper sensors, all behind one interrupt: BSP device 0xb3,
 *    IRQ source 0xa1 = line 46 on board 0xf (V);
 *  - MICCI2 device 5 (hw/misc/hp-neptune-micci.c): the H-bridge drive
 *    registers 0x45 (flatbed) and 0x41 (ADF), the supply status 0x0F and
 *    the motor watchdog 0x04 / 0x05.
 *
 * ---- Motor channels: A (flatbed) 0xE2402180, B (ADF) 0xE2402200 ---------
 * Offsets from the channel base; 32-bit big-endian words; storage unless
 * listed.
 *  +0x10  encoder counter, 21 bits, counts up and down with the motor (V).
 *         A write
 *         presets the counter. Count direction (V: the servo's sign
 *         conventions need it): channel A counts up while the carriage
 *         moves away from the home wall (drive 0x1000), channel B counts
 *         up while the ADF feeds forward (drive 0x2000).
 *  +0x18  control: bit 19 cleared on A, set on B at init (V).
 *         Storage.
 *  +0x1C  sample timer set-up (V): bits 15:0 = (cycles of
 *         clock-hz per 200 ns) - 1, with clock-hz = half the bus clock the
 *         firmware reads from 0xE0210020 (0x190 = 400 MHz here -> 39);
 *         bits 23:16 and 31:24 = 0x63, 0x63. Period = (b15:0 + 1) *
 *         (b23:16 + 1) * (b31:24 + 1) / clock-hz = 2 ms with these values
 *         (I: the two 0x63 fields are /100 dividers. Evidence: only at
 *         500 samples/s are the firmware's profile speeds round numbers,
 *         2264 counts per inch: 1.0, 0.5, 3.5, 4.2, 1.75 in/s).
 *  +0x20  timer control: 0x41800 = run (V), 0 = stop (V).
 *         Any non-zero value starts the timer from now (I).
 *  +0x40  interrupt enable; bit 9 = sample tick (V).
 *  +0x44  interrupt acknowledge, write 1 to clear (V: the ISR writes the
 *         pending word back; 0xffffffff at init and stop). Reads 0.
 *  +0x48  interrupt pending (V).
 *         Bit 9 is set at
 *         every timer period while the timer runs.
 *
 * ---- Sensors 0xE2400040 -------------------------------------------------
 *  +0x00 (0xE2400040)  inputs. Bit 6 = ADF paper present, ACTIVE LOW (V);
 *         bit 7 = ADF top-of-form
 *         sensor, 1 = paper at the sensor (V). Other bits
 *         read 0 unless property sensor-bits sets them. There is no home
 *         or door switch here: the flatbed finds home by running into the
 *         wall (below), the firmware ("door") returns 0 (S).
 *  +0x04  0x0a0a at init (S; I: debounce). Storage.
 *  +0x10  interrupt enable: 0xa0 at init (V); bit 7 is cleared while a
 *         top-of-form edge is handled and set again 50 ms later (S).
 *  +0x14  interrupt acknowledge, write 1 to clear (V). Reads 0.
 *  +0x18  interrupt pending: bit 5 = paper-present input changed, bit 7 =
 *         top-of-form input changed (S: the ISR tests pending & enable for
 *         0x20 and 0x80 and then reads the inputs; I: both edges).
 * The interrupt line is the OR of (pending & enable) of the sensors and of
 * the two motor channels (level).
 *
 * ---- Device 5 drive registers (reported by hpn_scanmotor_drive) ---------
 *  0x45 (flatbed) / 0x41 (ADF): bits 13:12 = direction (0x1000, 0x2000),
 *  bits 8:0 = duty = the servo's output (0..4095) >> 3 (V);
 *  0 = off (V). Flatbed: 0x1000 = away from the home wall,
 *  0x2000 = towards it; ADF: 0x2000 = forward (V).
 *
 * ---- Mechanism (I: a plain DC-motor model; nothing here was measured on
 * a printer) --------------------------------------------------------------
 * Each motor is a first-order lag: its speed approaches duty/511 *
 * full-speed with time constant tau-us; with the bridge off it coasts down
 * the same way and stops for good below 1/128 of full speed (friction).
 * Position integrates the speed; the encoder counter follows the whole
 * counts. Defaults: fb-speed 16000 and adf-speed 24000 counts/s
 * at full duty, tau 20 ms: with the firmware's gains
 * this plant is about critically damped and
 * every profile stays inside its following-error limit (0x71333 / 4096 =
 * 113 counts) without saturating the output for long.
 * The flatbed carriage runs between two hard stops: the home wall at
 * position 0 and the far end at fb-travel counts.
 * Against a stop the speed
 * is zero and the counter stands still, which is what the firmware's home
 * search looks for (V).
 * The ADF motor turns freely.
 * The model advances in fixed steps of 100 us of virtual time, in integer
 * arithmetic only: same inputs, same counts on every host.
 *
 * ---- Host interface (QOM, /machine/scanmotor) ---------------------------
 *  fb-position (rw)  carriage position, counts from the home wall. Writing
 *                    it places the carriage (speed 0). Default 3165 =
 *                    35.51 mm: the firmware's park position (-2 mm).
 *  fb-position-um, fb-speed-now, fb-encoder, fb-drive, fb-moving (ro)
 *  adf-position (rw), adf-speed-now, adf-encoder, adf-drive (ro)
 *  adf-loaded (rw)   paper in the ADF input tray (input bit 6 low)
 *  adf-tof (rw)      paper at the top-of-form sensor (input bit 7)
 *  fb-stall, adf-stall (rw)  fault injection: the motor is blocked
 *  sensors (ro)      the input word as the firmware reads it
 *  stat-*            (ro) ticks, drive starts, wall hits, interrupts
 *  adf-sheets (rw)   ADF paper model: writing N > 0 puts N
 *                    sheets in the input tray and hands both ADF sensors
 *                    to the model (adf-loaded / adf-tof then read back what
 *                    it computes). The first forward ADF movement picks
 *                    them as one train: sheet i's leading edge is
 *                    adf-position - start - i * (sheet + gap) counts past
 *                    the pick point; top of form is on while a sheet
 *                    covers adf-tof-counts from the pick point; the tray
 *                    reads loaded until the last sheet's trailing edge
 *                    has left it. Reads the sheets still in the tray.
 *  adf-scan-um (ro)  the row of the sheet under the scan line, um from its
 *                    leading edge (adf-tof-counts + adf-scan-counts past
 *                    the pick point), or -1 (hp-neptune-scanpipe reads it
 *                    while the carriage is parked under the ADF window).
 *  adf-sheet (ro)    index of that sheet in the train, or -1.
 *  adf-tof-off-counts: the top-of-form sensor
 *                    stays on that far past the trailing edge (I: a lever
 *                    sensor's travel). V: the firmware ends a feeder page
 *                    on the TOF trailing edge:
 *                    length = (scan +0x2c - pixel control
 *                    +0x28) + geometry +0x60 (5500 counts, mono;
 *                    +0x64 2500 colour) x 420 / 1586 lines, less 24 lines.
 * +0x28 counts down from the
 *                    programmed count, which holds 3 x 420 + 17 lines of
 *                    slack for longer sheets, so the page
 *                    ends 5500 - 1277 x 1586 / 420 = 678 counts after TOF
 *                    off (+0x64 - 420 x 1586 / 420: about the same in
 *                    colour); the start uses +0x5c = 1050 counts from TOF
 *                    on. With the TOF switching at the same place both
 *                    ways the page ended 0.24 in before the trailing edge
 *                    and a Letter copy lost its last 46 raster rows.
 *                    1050 - 678 =
 *                    372: the firmware's two distances agree when the
 *                    sensor lets go that much later.
 *  adf-scan2-um (ro) the same for the side-2 sensor, whose line
 *                    is adf-s2-counts (default 592) further down the paper
 *                    path. V: the firmware's record of the side-2 sensor
 *                    holds 14 (+0) and 0x70 = 112 (+4); the firmware
 *                    scales +4 and the firmware scales +0 by scan
 *                    resolution / 300: 112 lines at 300 dpi (0x9c = 156 at
 *                    the feeder copy's ~418 lines/in) and 14 blocks of 8
 *                    lines (19 at 418). The firmware starts both sensors
 *                    together and drops side 2's first blocks by that count,
 * so side 2 meets the leading edge
 *                    112/300 in = 592 ADF counts (1586/in) after side 1,
 *                    further down the path (I: the direction). Run e1 with
 *                    825 (156/300 in) put the back 44 lines low.
 *  Properties adf-tof-counts (1586 = 1 in), adf-sheet-counts (17446 =
 *  11 in): not measured or found in the firmware (I). adf-gap-counts,
 *  trailing edge to the next leading edge: 1586.
 *  Not measured either, but bounded by the firmware (V):
 *  when the next sheet reaches the TOF
 *  sensor the firmware cuts the ADF drive (0x0000) at once, also while
 *  the sheet before still owes its side-2 tail;
 *  the paper then coasts to a stop and the tail
 *  rows are read from a standing sheet. With 793 the back of sheet 1 of a
 *  two-sided copy lost its last 32 rows of 1100 (100-dpi original; 85
 *  raster rows); 1100 still lost 11; 1300, 1500, 1586, 1700 and 2000 read
 *  every row, and both sheets' sides land on the same rows. The real
 *  unit's back pages are complete, so its gap is at least that. adf-scan-counts, TOF to the scan line: 1050: the
 *  firmware's geometry word 0x5c = 0x41a, which
 *  the firmware uses as the TOF -> scan-line distance in ADF counts
 * when it sets the distance to the first line;
 *  with it the ADF copy's top lands on the flatbed copy's (run w2adf,
 *  both 21 px). It was 1322, fitted.
 * Not modelled: the motor current / supply droop, the device-5 motor
 * watchdog cutting the supply, separation / skew / jams of ADF paper,
 * the lamp and everything optical.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qapi/qapi-builtin-type-infos.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "hw/misc/hp-neptune-scanmotor.h"
#include "trace.h"

#define SM_NAXES        2
#define SM_AXIS_SIZE    0x80
#define SM_AXIS_WORDS   (SM_AXIS_SIZE / 4)

/* motor channel registers (word index) */
#define MR_COUNT    (0x10 / 4)
#define MR_CTRL     (0x18 / 4)
#define MR_TCFG     (0x1C / 4)
#define MR_TCTRL    (0x20 / 4)
#define MR_IEN      (0x40 / 4)
#define MR_IACK     (0x44 / 4)
#define MR_IPEND    (0x48 / 4)
#define MR_TICK     0x200u
#define MR_COUNT_MASK 0x1fffffu

/* sensor registers (word index from 0xE2400040) */
#define SR_IN       (0x00 / 4)
#define SR_CFG      (0x04 / 4)
#define SR_IEN      (0x10 / 4)
#define SR_IACK     (0x14 / 4)
#define SR_IPEND    (0x18 / 4)
#define SR_WORDS    (HPN_SCANMOTOR_SENS_SIZE / 4)
#define SI_NOPAPER  0x40u       /* input bit 6: ADF empty */
#define SI_TOF      0x80u       /* input bit 7: paper at top of form */
#define SP_PAPER    0x20u       /* pending bit 5: paper-present change */
#define SP_TOF      0x80u       /* pending bit 7: top-of-form change */

/* drive register (device 5 0x45 / 0x41) */
#define DRV_DUTY    0x01ffu
#define DRV_DIR     0x3000u
#define DRV_A       0x1000u
#define DRV_B       0x2000u
#define DUTY_FULL   511

#define STEP_NS     100000              /* integration step */
#define POS_SHIFT   24                  /* positions: counts << 24 */
#define MIN_PERIOD_NS 10000
#define STICK_DIV   128                 /* stops below full speed / 128 */

typedef struct HPNScanAxis {
    uint32_t regs[SM_AXIS_WORDS];
    bool running;               /* sample timer */
    int64_t next_tick;          /* virtual ns */
    uint32_t cnt_base;          /* counter value at the last preset */
    int64_t cnt_ref;            /* whole-count position at that moment */
    uint16_t drive;             /* device 5 drive register */
    int64_t pos;                /* counts << POS_SHIFT */
    int64_t vel;                /* (counts << POS_SHIFT) per step */
    bool stall;                 /* fault injection */
    uint32_t st_ticks;
    uint32_t st_starts;         /* drive off -> on */
    uint32_t st_stops;          /* ran into a hard stop */
} HPNScanAxis;

struct HPNeptuneScanMotorState {
    SysBusDevice parent_obj;

    MemoryRegion sens_mem;
    MemoryRegion mot_mem;
    qemu_irq irq;
    QEMUTimer *timer;

    /* properties */
    uint32_t clock_hz;
    uint32_t tau_us;
    uint32_t full_speed[SM_NAXES];      /* counts/s at full duty */
    uint32_t fb_travel;                 /* counts, wall to far stop */
    uint32_t sensor_bits;               /* extra input bits */

    HPNScanAxis ax[SM_NAXES];
    uint32_t sens[SR_WORDS];
    bool adf_loaded;
    bool adf_tof;
    /* ADF paper model*/
    bool adf_auto;                      /* sensors follow the sheets */
    uint32_t adf_sheets;                /* in the tray, not yet picked */
    uint32_t adf_batch;                 /* sheets in the train */
    int64_t adf_rest;                   /* ADF counts: pick point origin */
    int64_t adf_prev;                   /* ADF counts at the last paper update
                                           (host side, not migrated) */
    uint32_t adf_tof_counts, adf_sheet_counts, adf_gap_counts;
    uint32_t adf_scan_counts;
    uint32_t adf_s2_counts;             /* side-1 to side-2 line (CO) */
    uint32_t adf_tof_off_counts;        /* TOF stays on past the edge (CO) */
    int64_t phys_t;                     /* physics integrated up to here */
    bool irq_level;
    uint32_t st_irqs;
};

static const char *const sm_axis_name[SM_NAXES] = { "fb", "adf" };

/* ---------------------------------------------------------------------- */
/* mechanism                                                              */
/* ---------------------------------------------------------------------- */

/* speed the motor settles at for a drive word, (counts << 24) per step */
static int64_t sm_target_vel(HPNeptuneScanMotorState *s, int a)
{
    HPNScanAxis *x = &s->ax[a];
    uint16_t dir = x->drive & DRV_DIR;
    int64_t full = ((int64_t)s->full_speed[a] << POS_SHIFT) /
                   (NANOSECONDS_PER_SECOND / STEP_NS);
    int64_t v = full * (x->drive & DRV_DUTY) / DUTY_FULL;
    /* flatbed: 0x1000 forward; ADF: 0x2000 forward; both or none: off */
    uint16_t fwd = a == HPN_SCANMOTOR_FB ? DRV_A : DRV_B;
    uint16_t rev = a == HPN_SCANMOTOR_FB ? DRV_B : DRV_A;

    if (x->stall) {
        return 0;
    }
    return dir == fwd ? v : dir == rev ? -v : 0;
}

static bool sm_axis_idle(HPNeptuneScanMotorState *s, int a)
{
    return s->ax[a].vel == 0 && sm_target_vel(s, a) == 0;
}

static void sm_axis_step(HPNeptuneScanMotorState *s, int a, int64_t n)
{
    HPNScanAxis *x = &s->ax[a];
    int64_t vt = sm_target_vel(s, a);
    int64_t tau_ns = (int64_t)s->tau_us * 1000;
    int64_t top = (int64_t)s->fb_travel << POS_SHIFT;
    int64_t stick = (((int64_t)s->full_speed[a] << POS_SHIFT) /
                     (NANOSECONDS_PER_SECOND / STEP_NS)) / STICK_DIV;

    if (x->stall) {
        x->vel = 0;
        return;
    }
    while (n > 0) {
        int64_t d = vt - x->vel;
        int64_t inc = tau_ns > STEP_NS ? d * STEP_NS / tau_ns : d;
        int64_t before;

        if (d == 0) {
            /* steady: the remaining steps add the same amount each */
            int64_t k = n;

            if (x->vel == 0) {
                return;
            }
            if (a == HPN_SCANMOTOR_FB) {
                /* steps until a stop is reached */
                int64_t room = x->vel > 0 ? top - x->pos : x->pos;
                int64_t av = x->vel > 0 ? x->vel : -x->vel;
                int64_t m = room / av;

                if (m < k) {
                    k = m;
                }
            }
            x->pos += x->vel * k;
            n -= k;
            if (n == 0) {
                return;
            }
            /* next step hits the stop: fall through */
        } else {
            x->vel = inc ? x->vel + inc : vt;
            /* bridge off: friction holds the motor below a crawl */
            if (vt == 0 && x->vel > -stick && x->vel < stick) {
                x->vel = 0;
                return;
            }
        }
        before = x->pos;
        x->pos += x->vel;
        n--;
        if (a == HPN_SCANMOTOR_FB) {
            /* a hard stop: counted once per arrival, not while pushing */
            if (x->pos <= 0 && x->vel < 0) {
                x->pos = 0;
                x->vel = 0;
                if (before != 0) {
                    x->st_stops++;
                    trace_hpn_scanmotor_stop(sm_axis_name[a], 0);
                }
            } else if (x->pos >= top && x->vel > 0) {
                x->pos = top;
                x->vel = 0;
                if (before != top) {
                    x->st_stops++;
                    trace_hpn_scanmotor_stop(sm_axis_name[a], s->fb_travel);
                }
            }
        }
    }
}

static void sm_adf_update(HPNeptuneScanMotorState *s);

/* integrate up to virtual time now (whole steps on a fixed grid) */
static void sm_advance(HPNeptuneScanMotorState *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int64_t n = (now - s->phys_t) / STEP_NS;

    if (n <= 0) {
        return;
    }
    s->phys_t += n * STEP_NS;
    for (int a = 0; a < SM_NAXES; a++) {
        if (!sm_axis_idle(s, a)) {
            sm_axis_step(s, a, n);
        }
    }
    sm_adf_update(s);
}

static int64_t sm_counts(const HPNScanAxis *x)
{
    return x->pos >> POS_SHIFT;         /* floor */
}

static uint32_t sm_encoder(const HPNScanAxis *x)
{
    return (uint32_t)(x->cnt_base + (sm_counts(x) - x->cnt_ref)) &
           MR_COUNT_MASK;
}

void hpn_scanmotor_drive(HPNeptuneScanMotorState *s, int a, uint16_t v)
{
    HPNScanAxis *x;

    assert(a >= 0 && a < SM_NAXES);
    x = &s->ax[a];
    sm_advance(s);
    if (!(x->drive & DRV_DUTY) && (v & DRV_DUTY)) {
        x->st_starts++;
    }
    if (x->drive != v) {
        trace_hpn_scanmotor_drive(sm_axis_name[a], v, sm_counts(x));
    }
    x->drive = v;
}

/* ---------------------------------------------------------------------- */
/* interrupts and the sample timers                                       */
/* ---------------------------------------------------------------------- */

static void sm_update_irq(HPNeptuneScanMotorState *s)
{
    bool level = (s->sens[SR_IPEND] & s->sens[SR_IEN]) != 0;

    for (int a = 0; a < SM_NAXES; a++) {
        level |= (s->ax[a].regs[MR_IPEND] & s->ax[a].regs[MR_IEN]) != 0;
    }
    if (level && !s->irq_level) {
        s->st_irqs++;
    }
    s->irq_level = level;
    qemu_set_irq(s->irq, level);
}

static int64_t sm_period_ns(HPNeptuneScanMotorState *s, int a)
{
    uint32_t c = s->ax[a].regs[MR_TCFG];
    uint64_t cycles = (uint64_t)((c & 0xffff) + 1) *
                      (((c >> 16) & 0xff) + 1) * (((c >> 24) & 0xff) + 1);
    int64_t ns = muldiv64(cycles, NANOSECONDS_PER_SECOND,
                          s->clock_hz ? s->clock_hz : 1);

    return ns < MIN_PERIOD_NS ? MIN_PERIOD_NS : ns;
}

static void sm_rearm(HPNeptuneScanMotorState *s)
{
    int64_t next = INT64_MAX;

    for (int a = 0; a < SM_NAXES; a++) {
        if (s->ax[a].running && s->ax[a].next_tick < next) {
            next = s->ax[a].next_tick;
        }
    }
    if (next == INT64_MAX) {
        timer_del(s->timer);
    } else {
        timer_mod(s->timer, next);
    }
}

static void sm_timer(void *opaque)
{
    HPNeptuneScanMotorState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (s->adf_auto) {
        sm_advance(s);                  /* sensor edges at sample time */
    }
    for (int a = 0; a < SM_NAXES; a++) {
        HPNScanAxis *x = &s->ax[a];

        if (x->running && x->next_tick <= now) {
            int64_t p = sm_period_ns(s, a);

            x->regs[MR_IPEND] |= MR_TICK;
            x->st_ticks++;
            x->next_tick += p;
            if (x->next_tick <= now) {      /* far behind: skip, no burst */
                x->next_tick = now + p - (now - x->next_tick) % p;
            }
        }
    }
    sm_update_irq(s);
    sm_rearm(s);
}

/* ---------------------------------------------------------------------- */
/* registers                                                              */
/* ---------------------------------------------------------------------- */

static uint64_t sm_mot_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneScanMotorState *s = opaque;
    int a = off / SM_AXIS_SIZE;
    unsigned i = (off % SM_AXIS_SIZE) >> 2;
    HPNScanAxis *x = &s->ax[a];
    uint32_t v;

    switch (i) {
    case MR_COUNT:
        sm_advance(s);
        v = sm_encoder(x);
        break;
    case MR_IACK:
        v = 0;
        break;
    default:
        v = x->regs[i];
        break;
    }
    trace_hpn_scanmotor_read(sm_axis_name[a], i << 2, v);
    return v;
}

static void sm_mot_write(void *opaque, hwaddr off, uint64_t val,
                         unsigned size)
{
    HPNeptuneScanMotorState *s = opaque;
    int a = off / SM_AXIS_SIZE;
    unsigned i = (off % SM_AXIS_SIZE) >> 2;
    HPNScanAxis *x = &s->ax[a];
    uint32_t v = val;

    trace_hpn_scanmotor_write(sm_axis_name[a], i << 2, v);
    switch (i) {
    case MR_COUNT:
        sm_advance(s);
        x->cnt_base = v & MR_COUNT_MASK;
        x->cnt_ref = sm_counts(x);
        break;
    case MR_TCTRL:
        x->regs[i] = v;
        if (v) {
            x->running = true;
            x->next_tick = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                           sm_period_ns(s, a);
        } else {
            x->running = false;
        }
        sm_rearm(s);
        break;
    case MR_IACK:
        x->regs[MR_IPEND] &= ~v;
        sm_update_irq(s);
        break;
    case MR_IPEND:
        break;                          /* read-only */
    case MR_IEN:
        x->regs[i] = v;
        sm_update_irq(s);
        break;
    default:
        x->regs[i] = v;
        break;
    }
}

static uint32_t sm_inputs(HPNeptuneScanMotorState *s)
{
    return (s->sensor_bits & ~(SI_NOPAPER | SI_TOF)) |
           (s->adf_loaded ? 0 : SI_NOPAPER) | (s->adf_tof ? SI_TOF : 0);
}

static uint64_t sm_sens_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneScanMotorState *s = opaque;
    unsigned i = off >> 2;
    uint32_t v;

    switch (i) {
    case SR_IN:
        v = sm_inputs(s);
        break;
    case SR_IACK:
        v = 0;
        break;
    default:
        v = s->sens[i];
        break;
    }
    trace_hpn_scanmotor_read("sensor", i << 2, v);
    return v;
}

static void sm_sens_write(void *opaque, hwaddr off, uint64_t val,
                          unsigned size)
{
    HPNeptuneScanMotorState *s = opaque;
    unsigned i = off >> 2;
    uint32_t v = val;

    trace_hpn_scanmotor_write("sensor", i << 2, v);
    switch (i) {
    case SR_IN:
    case SR_IPEND:
        break;                          /* read-only */
    case SR_IACK:
        s->sens[SR_IPEND] &= ~v;
        sm_update_irq(s);
        break;
    case SR_IEN:
        s->sens[i] = v;
        sm_update_irq(s);
        break;
    default:
        s->sens[i] = v;
        break;
    }
}

static const MemoryRegionOps sm_mot_ops = {
    .read = sm_mot_read,
    .write = sm_mot_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static const MemoryRegionOps sm_sens_ops = {
    .read = sm_sens_read,
    .write = sm_sens_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

/* ---------------------------------------------------------------------- */
/* ADF paper*/
/* ---------------------------------------------------------------------- */

/* leading edge of sheet i past the pick point, counts */
static int64_t sm_adf_lead(HPNeptuneScanMotorState *s, uint32_t i)
{
    return sm_counts(&s->ax[HPN_SCANMOTOR_ADF]) - s->adf_rest -
           (int64_t)i * (s->adf_sheet_counts + s->adf_gap_counts);
}

/*
 * the sheet under the scan line
 * and its row in counts, or -1
 */
static int sm_adf_under(HPNeptuneScanMotorState *s, int64_t *row, bool s2)
{
    int64_t line = (int64_t)s->adf_tof_counts + s->adf_scan_counts +
                   (s2 ? s->adf_s2_counts : 0);

    for (uint32_t i = 0; s->adf_auto && i < s->adf_batch; i++) {
        int64_t u = sm_adf_lead(s, i) - line;

        if (u >= 0 && u < s->adf_sheet_counts) {
            *row = u;
            return i;
        }
    }
    return -1;
}

static void sm_adf_update(HPNeptuneScanMotorState *s)
{
    int64_t pos = sm_counts(&s->ax[HPN_SCANMOTOR_ADF]);
    int64_t back = s->adf_prev - pos;   /* > 0: the motor ran backwards */
    bool tof = false, loaded = s->adf_sheets > 0;

    s->adf_prev = pos;
    if (!s->adf_auto) {
        return;
    }
    /*
     * Station: paper does not come back. V (2026-12-20, feeder jobs of the
     * firmware's eSCL server traced on a live unit): after the last sheet
     * of a job the firmware runs the feeder motor backwards (drive about
     * 4300 where forwards is 8375), by 21000 counts after a one-sided job
     * and 10000 after a two-sided one, from a point where the last sheet
     * has let go of the TOF sensor but is less than an inch past the scan
     * line (800 to 1560 counts past TOF + sheet). I: that move ejects the
     * document. With the train following the motor both ways the last
     * sheet came back under TOF and into the tray, and the firmware
     * reported a feeder jam after every one-sided job. So: backwards with
     * every sheet clear of both sensors, the train is out. Backwards with
     * a sheet at a sensor the train follows the motor as before.
     */
    if (s->adf_batch && back > 0 &&
        sm_adf_lead(s, s->adf_batch - 1) + back >=
        (int64_t)s->adf_tof_counts + s->adf_sheet_counts +
        s->adf_tof_off_counts) {
        s->adf_batch = 0;
        s->adf_rest = pos;
    }
    if (!s->adf_batch) {
        if (s->adf_sheets && pos > s->adf_rest) {   /* the pick */
            s->adf_batch = s->adf_sheets;
            s->adf_sheets = 0;
        } else if (pos < s->adf_rest) {
            s->adf_rest = pos;
        }
    }
    if (s->adf_batch) {
        int64_t last = sm_adf_lead(s, s->adf_batch - 1);

        for (uint32_t i = 0; i < s->adf_batch; i++) {
            int64_t d = sm_adf_lead(s, i);

            tof |= d >= s->adf_tof_counts &&
                   d < (int64_t)s->adf_tof_counts + s->adf_sheet_counts +
                       s->adf_tof_off_counts;
        }
        loaded |= last < s->adf_sheet_counts;
        if (last >= (int64_t)s->adf_tof_counts + s->adf_scan_counts +
                    s->adf_sheet_counts + 1586) {   /* out, 1 in past */
            s->adf_batch = 0;
            s->adf_rest = pos;
        }
    }
    if (tof != s->adf_tof || loaded != s->adf_loaded) {
        if (tof != s->adf_tof) {
            s->sens[SR_IPEND] |= SP_TOF;
        }
        if (loaded != s->adf_loaded) {
            s->sens[SR_IPEND] |= SP_PAPER;
        }
        s->adf_tof = tof;
        s->adf_loaded = loaded;
        trace_hpn_scanmotor_sensor(sm_inputs(s), s->sens[SR_IPEND]);
        sm_update_irq(s);
    }
}

/* ---------------------------------------------------------------------- */
/* host interface                                                         */
/* ---------------------------------------------------------------------- */

typedef struct SMProp {
    int axis;
    int what;
} SMProp;

enum { P_POS, P_POS_UM, P_SPEED, P_ENCODER, P_DRIVE, P_MOVING, P_STALL,
       P_LOADED, P_TOF, P_SENSORS, P_SHEETS, P_SCAN_UM, P_SHEET,
       P_SCAN2_UM, P_SHEET2 };

static const SMProp sm_props[] = {
    { 0, P_POS }, { 0, P_POS_UM }, { 0, P_SPEED }, { 0, P_ENCODER },
    { 0, P_DRIVE }, { 0, P_MOVING }, { 0, P_STALL },
    { 1, P_POS }, { 1, P_POS_UM }, { 1, P_SPEED }, { 1, P_ENCODER },
    { 1, P_DRIVE }, { 1, P_MOVING }, { 1, P_STALL },
    { 0, P_LOADED }, { 0, P_TOF }, { 0, P_SENSORS },
    { 1, P_SHEETS }, { 1, P_SCAN_UM }, { 1, P_SHEET }, { 1, P_SCAN2_UM },
    { 1, P_SHEET2 },
};

/* counts per inch, for *-um only */
static const int sm_cpi[SM_NAXES] = { 2264, 1586 };

static void sm_prop_get(Object *obj, Visitor *v, const char *name,
                        void *opaque, Error **errp)
{
    HPNeptuneScanMotorState *s = HP_NEPTUNE_SCANMOTOR(obj);
    const SMProp *p = opaque;
    HPNScanAxis *x = &s->ax[p->axis];
    int64_t i = 0;
    bool b = false;

    if (DEVICE(obj)->realized) {
        sm_advance(s);
    }
    switch (p->what) {
    case P_POS:
        i = sm_counts(x);
        break;
    case P_POS_UM:
        i = sm_counts(x) * 25400 / sm_cpi[p->axis];
        break;
    case P_SPEED:                       /* counts per second, signed */
        i = (x->vel * (NANOSECONDS_PER_SECOND / STEP_NS)) >> POS_SHIFT;
        break;
    case P_ENCODER:
        i = sm_encoder(x);
        break;
    case P_DRIVE:
        i = x->drive;
        break;
    case P_SENSORS:
        i = sm_inputs(s);
        break;
    case P_SHEETS:
        i = s->adf_sheets;
        break;
    case P_SCAN_UM:
    case P_SCAN2_UM:
    case P_SHEET:
    case P_SHEET2: {
        /* adf-sheet2: the sheet under the side-2 line, as adf-scan2-um */
        bool s2 = p->what == P_SCAN2_UM || p->what == P_SHEET2;
        int64_t row = 0;
        int sh = sm_adf_under(s, &row, s2);

        i = p->what == P_SHEET || p->what == P_SHEET2 ? sh :
            sh < 0 ? -1 : row * 25400 / sm_cpi[HPN_SCANMOTOR_ADF];
        break;
    }
    case P_MOVING:
        b = x->vel != 0;
        visit_type_bool(v, name, &b, errp);
        return;
    case P_STALL:
        b = x->stall;
        visit_type_bool(v, name, &b, errp);
        return;
    case P_LOADED:
        b = s->adf_loaded;
        visit_type_bool(v, name, &b, errp);
        return;
    case P_TOF:
        b = s->adf_tof;
        visit_type_bool(v, name, &b, errp);
        return;
    }
    visit_type_int64(v, name, &i, errp);
}

static void sm_prop_set(Object *obj, Visitor *v, const char *name,
                        void *opaque, Error **errp)
{
    HPNeptuneScanMotorState *s = HP_NEPTUNE_SCANMOTOR(obj);
    const SMProp *p = opaque;
    HPNScanAxis *x = &s->ax[p->axis];
    bool realized = DEVICE(obj)->realized;
    int64_t i;
    bool b;

    if (realized) {
        sm_advance(s);
    }
    switch (p->what) {
    case P_POS:
        if (!visit_type_int64(v, name, &i, errp)) {
            return;
        }
        if (p->axis == HPN_SCANMOTOR_FB &&
            (i < 0 || i > (int64_t)s->fb_travel) && realized) {
            error_setg(errp, "fb-position must be 0..%u (fb-travel)",
                       s->fb_travel);
            return;
        }
        /* the counter register keeps its value: the carriage is placed */
        x->cnt_base = sm_encoder(x);
        x->pos = i * ((int64_t)1 << POS_SHIFT);
        x->cnt_ref = sm_counts(x);
        x->vel = 0;
        if (realized) {
            sm_adf_update(s);
        }
        break;
    case P_STALL:
        if (!visit_type_bool(v, name, &b, errp)) {
            return;
        }
        x->stall = b;
        if (b) {
            x->vel = 0;
        }
        break;
    case P_SHEETS:
        if (!visit_type_int64(v, name, &i, errp)) {
            return;
        }
        if (i < 0 || i > 1000) {
            error_setg(errp, "adf-sheets must be 0..1000");
            return;
        }
        s->adf_auto = true;
        s->adf_sheets = i;
        if (!s->adf_batch) {
            s->adf_rest = sm_counts(&s->ax[HPN_SCANMOTOR_ADF]);
        }
        if (realized) {
            sm_adf_update(s);           /* raises the paper edge */
        } else {
            s->adf_loaded = i > 0;      /* power-on state, not an edge */
        }
        break;
    case P_LOADED:
    case P_TOF:
        if (!visit_type_bool(v, name, &b, errp)) {
            return;
        }
        if (p->what == P_LOADED) {
            if (b != s->adf_loaded) {
                s->adf_loaded = b;
                s->sens[SR_IPEND] |= SP_PAPER;
            }
        } else if (b != s->adf_tof) {
            s->adf_tof = b;
            s->sens[SR_IPEND] |= SP_TOF;
        }
        trace_hpn_scanmotor_sensor(sm_inputs(s), s->sens[SR_IPEND]);
        if (realized) {
            sm_update_irq(s);
        } else {
            s->sens[SR_IPEND] = 0;      /* power-on state, not an edge */
        }
        break;
    default:
        error_setg(errp, "property %s is read-only", name);
        break;
    }
}

static void sm_init(Object *obj)
{
    HPNeptuneScanMotorState *s = HP_NEPTUNE_SCANMOTOR(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);
    static const char *const what[] = {
        [P_POS] = "position", [P_POS_UM] = "position-um",
        [P_SPEED] = "speed-now", [P_ENCODER] = "encoder",
        [P_DRIVE] = "drive", [P_MOVING] = "moving", [P_STALL] = "stall",
    };

    memory_region_init_io(&s->sens_mem, obj, &sm_sens_ops, s,
                          "hp-neptune-scanmotor.sensors",
                          HPN_SCANMOTOR_SENS_SIZE);
    memory_region_init_io(&s->mot_mem, obj, &sm_mot_ops, s,
                          "hp-neptune-scanmotor.motors",
                          HPN_SCANMOTOR_MOT_SIZE);
    sysbus_init_mmio(sbd, &s->sens_mem);
    sysbus_init_mmio(sbd, &s->mot_mem);
    sysbus_init_irq(sbd, &s->irq);

    /* the carriage is parked at -2 mm = 35.51 mm from the wall */
    s->ax[HPN_SCANMOTOR_FB].pos = (int64_t)3165 << POS_SHIFT;

    for (int n = 0; n < ARRAY_SIZE(sm_props); n++) {
        const SMProp *p = &sm_props[n];
        g_autofree char *name = NULL;
        bool rw = p->what == P_POS || p->what == P_STALL ||
                  p->what == P_LOADED || p->what == P_TOF ||
                  p->what == P_SHEETS;
        bool is_bool = p->what == P_MOVING || p->what == P_STALL ||
                       p->what == P_LOADED || p->what == P_TOF;

        if (p->what == P_LOADED) {
            name = g_strdup("adf-loaded");
        } else if (p->what == P_TOF) {
            name = g_strdup("adf-tof");
        } else if (p->what == P_SENSORS) {
            name = g_strdup("sensors");
        } else if (p->what == P_SHEETS) {
            name = g_strdup("adf-sheets");
        } else if (p->what == P_SCAN_UM) {
            name = g_strdup("adf-scan-um");
        } else if (p->what == P_SHEET) {
            name = g_strdup("adf-sheet");
        } else if (p->what == P_SCAN2_UM) {
            name = g_strdup("adf-scan2-um");
        } else if (p->what == P_SHEET2) {
            name = g_strdup("adf-sheet2");
        } else {
            name = g_strdup_printf("%s-%s", sm_axis_name[p->axis],
                                   what[p->what]);
        }
        object_property_add(obj, name, is_bool ? "bool" : "int",
                            is_bool ? &bool_type_info : &int_type_info,
                            sm_prop_get, rw ? sm_prop_set : NULL, NULL,
                            (void *)p);
    }
    object_property_add_uint32_ptr(obj, "stat-fb-ticks",
                                   &s->ax[0].st_ticks, OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-adf-ticks",
                                   &s->ax[1].st_ticks, OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-fb-starts",
                                   &s->ax[0].st_starts, OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-adf-starts",
                                   &s->ax[1].st_starts, OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-fb-stops",
                                   &s->ax[0].st_stops, OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-irqs", &s->st_irqs,
                                   OBJ_PROP_FLAG_READ);
}

static void sm_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneScanMotorState *s = HP_NEPTUNE_SCANMOTOR(dev);
    HPNScanAxis *fb = &s->ax[HPN_SCANMOTOR_FB];

    if (!s->clock_hz || !s->full_speed[0] || !s->full_speed[1]) {
        error_setg(errp, "hp-neptune-scanmotor: clock-hz, fb-speed and "
                   "adf-speed must not be 0");
        return;
    }
    if (fb->pos < 0 || fb->pos > ((int64_t)s->fb_travel << POS_SHIFT)) {
        error_setg(errp, "hp-neptune-scanmotor: fb-position must be "
                   "0..%u (fb-travel)", s->fb_travel);
        return;
    }
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sm_timer, s);
    s->phys_t = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / STEP_NS * STEP_NS;
}

/*
 * System reset: the registers and timers return to their reset state; the
 * mechanism (positions, paper, injected faults) is physical and stays, but
 * with the bridges off the motors stop.
 */
static void sm_reset(DeviceState *dev)
{
    HPNeptuneScanMotorState *s = HP_NEPTUNE_SCANMOTOR(dev);

    timer_del(s->timer);
    for (int a = 0; a < SM_NAXES; a++) {
        HPNScanAxis *x = &s->ax[a];

        memset(x->regs, 0, sizeof(x->regs));
        x->running = false;
        x->next_tick = 0;
        x->cnt_base = 0;
        x->cnt_ref = sm_counts(x);
        x->drive = 0;
        x->vel = 0;
        x->st_ticks = x->st_starts = x->st_stops = 0;
    }
    memset(s->sens, 0, sizeof(s->sens));
    s->phys_t = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / STEP_NS * STEP_NS;
    s->irq_level = false;
    s->st_irqs = 0;
    qemu_set_irq(s->irq, 0);
}

static const VMStateDescription vmstate_hpn_scanaxis = {
    .name = "hp-neptune-scanmotor-axis",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, HPNScanAxis, SM_AXIS_WORDS),
        VMSTATE_BOOL(running, HPNScanAxis),
        VMSTATE_INT64(next_tick, HPNScanAxis),
        VMSTATE_UINT32(cnt_base, HPNScanAxis),
        VMSTATE_INT64(cnt_ref, HPNScanAxis),
        VMSTATE_UINT16(drive, HPNScanAxis),
        VMSTATE_INT64(pos, HPNScanAxis),
        VMSTATE_INT64(vel, HPNScanAxis),
        VMSTATE_BOOL(stall, HPNScanAxis),
        VMSTATE_UINT32(st_ticks, HPNScanAxis),
        VMSTATE_UINT32(st_starts, HPNScanAxis),
        VMSTATE_UINT32(st_stops, HPNScanAxis),
        VMSTATE_END_OF_LIST()
    }
};

static bool sm_adf_needed(void *opaque)
{
    return ((HPNeptuneScanMotorState *)opaque)->adf_auto;
}

static const VMStateDescription vmstate_hpn_scanmotor_adf = {
    .name = TYPE_HP_NEPTUNE_SCANMOTOR "/adf-paper",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = sm_adf_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(adf_auto, HPNeptuneScanMotorState),
        VMSTATE_UINT32(adf_sheets, HPNeptuneScanMotorState),
        VMSTATE_UINT32(adf_batch, HPNeptuneScanMotorState),
        VMSTATE_INT64(adf_rest, HPNeptuneScanMotorState),
        VMSTATE_END_OF_LIST()
    }
};

static int sm_pre_load(void *opaque)
{
    HPNeptuneScanMotorState *s = opaque;

    s->adf_auto = false;
    s->adf_sheets = s->adf_batch = 0;
    s->adf_rest = 0;
    return 0;
}

static int sm_post_load(void *opaque, int version_id)
{
    HPNeptuneScanMotorState *s = opaque;

    s->adf_prev = sm_counts(&s->ax[HPN_SCANMOTOR_ADF]);
    return 0;
}

static const VMStateDescription vmstate_hpn_scanmotor = {
    .name = TYPE_HP_NEPTUNE_SCANMOTOR,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_load = sm_pre_load,
    .post_load = sm_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT_ARRAY(ax, HPNeptuneScanMotorState, SM_NAXES, 1,
                             vmstate_hpn_scanaxis, HPNScanAxis),
        VMSTATE_UINT32_ARRAY(sens, HPNeptuneScanMotorState, SR_WORDS),
        VMSTATE_BOOL(adf_loaded, HPNeptuneScanMotorState),
        VMSTATE_BOOL(adf_tof, HPNeptuneScanMotorState),
        VMSTATE_INT64(phys_t, HPNeptuneScanMotorState),
        VMSTATE_BOOL(irq_level, HPNeptuneScanMotorState),
        VMSTATE_UINT32(st_irqs, HPNeptuneScanMotorState),
        VMSTATE_TIMER_PTR(timer, HPNeptuneScanMotorState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_hpn_scanmotor_adf,
        NULL
    }
};

static const Property hpn_scanmotor_props[] = {
    DEFINE_PROP_UINT32("clock-hz", HPNeptuneScanMotorState, clock_hz,
                       200000000),
    DEFINE_PROP_UINT32("tau-us", HPNeptuneScanMotorState, tau_us, 20000),
    DEFINE_PROP_UINT32("fb-speed", HPNeptuneScanMotorState,
                       full_speed[HPN_SCANMOTOR_FB], 16000),
    DEFINE_PROP_UINT32("adf-speed", HPNeptuneScanMotorState,
                       full_speed[HPN_SCANMOTOR_ADF], 24000),
    DEFINE_PROP_UINT32("fb-travel", HPNeptuneScanMotorState, fb_travel,
                       31000),
    DEFINE_PROP_UINT32("sensor-bits", HPNeptuneScanMotorState, sensor_bits,
                       0),
    DEFINE_PROP_UINT32("adf-tof-counts", HPNeptuneScanMotorState,
                       adf_tof_counts, 1586),
    DEFINE_PROP_UINT32("adf-sheet-counts", HPNeptuneScanMotorState,
                       adf_sheet_counts, 17446),
    DEFINE_PROP_UINT32("adf-gap-counts", HPNeptuneScanMotorState,
                       adf_gap_counts, 1586),
    DEFINE_PROP_UINT32("adf-scan-counts", HPNeptuneScanMotorState,
                       adf_scan_counts, 1050),
    DEFINE_PROP_UINT32("adf-s2-counts", HPNeptuneScanMotorState,
                       adf_s2_counts, 592),
    DEFINE_PROP_UINT32("adf-tof-off-counts", HPNeptuneScanMotorState,
                       adf_tof_off_counts, 372),
};

static void hpn_scanmotor_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = sm_realize;
    dc->vmsd = &vmstate_hpn_scanmotor;
    device_class_set_legacy_reset(dc, sm_reset);
    device_class_set_props(dc, hpn_scanmotor_props);
    dc->desc = "HP neptune scanner servo block (timers, encoders, ADF "
               "sensors) and mechanism";
    dc->user_creatable = false;
}

static const TypeInfo hpn_scanmotor_info = {
    .name = TYPE_HP_NEPTUNE_SCANMOTOR,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneScanMotorState),
    .instance_init = sm_init,
    .class_init = hpn_scanmotor_class_init,
};

static void hpn_scanmotor_register_types(void)
{
    type_register_static(&hpn_scanmotor_info);
}

type_init(hpn_scanmotor_register_types)
