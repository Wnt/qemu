/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the scanner's pixel control
 * blocks and the scan pipe's DMA channels
 * with the CIS sensor and the original on the glass
 * behind them.
 * V = known from the firmware and exercised in a run,
 * S = known from the firmware only, I = inferred.
 *
 * Interrupts (V):
 * pixel control S1 = BSP device 0xa0 (base
 * 0xE2800000) -> source 0xa7; pixel control S2 = device 0x90 (0xE2800100)
 * -> source 0x9a; scan pipe = device 0xb2 (0xE2500000) -> source 0xa0.
 *
 * ---- Pixel control, S1 0xE2800000, S2 0xE2800100
 * -------
 *  +0x00  control (V).
 *         Bit 0 = running, read-only (I).
 *         It is set by the start
 *         command and cleared by stop, reset or the end of the line count.
 *         Writes store the other bits; the firmware polls (+0 & 0xffff)
 *         after writing 0 (S), so the low bits read back as written.
 *  +0x04  command, self-clearing, reads 0 (V):
 *         1 and
 *         0x20 = reset (I), 2 = stop, 4 = start, 8 = arm
 *         after configure (S), 0x40 = clear the high-water marks (S).
 *  +0x0c, +0x10, +0x14  the scan window per sensor segment:
 *         count << 16 | first pixel; the model takes the line's pixels
 *         from them (sp_line_map).
 *  +0x18..+0x24, +0x30..+0x38, +0x48, +0x4c, +0x5c  geometry and timing,
 *         storage (V). +0x20 = line period in cycles of `clock-hz`,
 *         350.69 MHz.
 *         The firmware's own numbers
 *         fix it: encoder 2264 counts/in (V),
 *         servo period 2 ms, mono copy
 *         scan at 19.02 counts per sample = 4.2 in/s with period 195700
 *         (V) and the scaler set to 0xb4/0x100 = 300/426.67 lpi (V): the
 *         firmware expects 426.67 lines/in, i.e. 1792 lines/s, i.e. a
 *         350.6 MHz line clock (I). At 200 MHz the copy came out at 0.57
 *         of the original's height; at 350 MHz at 0.998 (V).
 *         Period words: 0x1AC34 / 0x315C4 / 0x62B88 per resolution, the
 *         calibration scan writes 0x1b2c4 = 318 us.
 *         +0x48 bits 15:0 = pixels per line (V).
 *  +0x28  line count: the number of sensor lines (one per LED colour) the
 *         block delivers after start; reads the lines still to come (I).
 *         The firmware writes 0 and polls (+0x28 & 0xffff) == 0 (V), then
 *         writes the count: whole groups of 24 (colour) or 8 (mono) lines
 *         plus a lead-in of 0x21 / 0x11 / 9. The model
 *         discards the lead-in: output lines = count / 24 * 8 (colour) or
 *         count / 8 * 8 (mono).
 *  +0x50  interrupt clear, write 1 to clear bits of +0x54, reads 0 (V).
 *  +0x54  interrupt status.
 *         The model raises
 *         none (no segment / high-water events); the line is the OR of
 *         the status bits.
 *
 * ---- Scan pipe output channel 0xE2550000
 * ------------------------
 * The pipe writes finished lines to memory through a ring of 32-byte
 * descriptors (V):
 *   w0 = index << 24 | next index << 16 | flags (bit 0 always, bit 1 =
 *        interrupt when the block is complete); w1, w2, w3 = plane
 *        buffers (R, G, B; V: colour bars come back in that order), each 8
 *        lines; w5 = bytes per
 *        line / 4 (V: 0x298 = 2656 pixels at 8 bits); w7 = next
 *        descriptor (the ring closes on itself).
 *  +0x00..+0x1c  the current descriptor: the firmware copies the first
 *         one here (V); the channel loads each next one
 *         from w7 when a block is complete.
 *  +0x20  control (V):
 *         bit 0 = run. The ISR clears bit 0
 *         on status bit 0 (S).
 *  +0x3c  interrupt enable (V: 0x1f).
 *  +0x40  status (V: the ISR reads it): bit 1 = a block with w0 bit 1 is
 *         complete;
 *         bit 0 = channel
 *         stopped (I: the model sets it when w7 cannot be read).
 *  +0x44  interrupt acknowledge, write 1 to clear (V). Reads 0.
 *  others storage.
 * ---- Scan pipe input channel 0xE2500000 and coefficient DMA 0xE2510000 --
 * The input channel
 * is configured by every scan but its buffers are read only in the
 * firmware's no-hardware mode:
 * storage, status 0. 0xE2560000
 * stays on the MMIO logger (stored and read back).
 *
 * ---- CSC pipe 0xE2520000 / 0xE2530000 / 0xE2540000 ----------
 * After the PRNU block the pipe has an input LUT, a 3x3 matrix and an
 * output LUT per colour:
 *  LUT RAM (input 0xE2520000, output 0xE2540000): colour c (R, G, B) at
 *         +0x200 c, 128 words of two 16-bit entries, the even entry in
 *         bits 31:16 (S: CONCAT22). Single mode: entries 0..255 for side
 *         1 (S1); dual mode: 128 entries per side (every second input
 *         step), S1 at +0x000, S2 at +0x100 of each colour (S).
 *  +0x2000 control: 2 = reset pulse, then 1 = on, single table, or 5 = on,
 *         one table per side.
 *         Bit 0 = on (V), bit 2 = dual (S).
 *  +0x2004 + 4 side + 8 c: the entry for input 256.
 *  Output = linear interpolation between the two entries around the
 *  16-bit input (I: the 257th entry exists for that). Values seen in a
 *  mono copy (V, run lut1): input LUT 216 -> 224.8 (black clipped below
 *  12), output LUT 224.8 -> 256 and a gamma-like rise (128 -> 183): with
 *  the PRNU block white leaves the pipe at 255.
 *  Matrix 0xE2530000: +0x00 control, bit 0 = on;
 *         side 1 at words 1..15, side 2 at 0x41..0x4f:
 *         nine coefficients (S: float * 16384, 0x4000 = 1.0), three
 *         offsets (S: 8-bit value << 8) and three words 0xe + n (I: a
 *         right shift, 14 for the firmware's identity). V: identity in
 *         mono and colour copies.
 *  The model applies input LUT, matrix (colour only) and output LUT to
 *  each output sample whose block is on; mono scans use the G entries
 *  (I). Property `csc` (default on) switches the three off for A/B.
 *
 * ---- Coefficient DMA 0xE2510000: the quadratic PRNU block ----
 * Per-pixel shading correction of the SCOMP ("Data will bypass the
 * qprnu, prnu, and dsnu blocks in SCOMP", the bypassPrnu debug command):
 *  +0x00  control. 0x20 = correction off (V);
 *         0x21 = on
 *         with the table at +0x04, 0x31 when the scan's +0x40 mode word is
 *         set (V).
 *         Writing
 *         1 and then the old value is a reset pulse.
 *         Bit 0 = apply the correction (V: 0x21 during every
 *         copy, 0x20 after the boot calibration); bit 4 (I: not seen in a
 *         run; the model ignores it).
 *  +0x04  table 0 address, +0x08 table 1 address.
 *         The model
 *         reads table 0, or table 1 when table 0 is 0 (I).
 *  +0x0c, +0x10  table length in 32-bit words, 3 per pixel (V: 0x1f20 =
 *         2656 x 3 after calibration, 0x1ce0 = 2464 x 3 for a copy); +0x14
 *         0, +0x18 0x400, +0x1c 2, +0x20 5 (V): storage.
 * Table: per pixel x three big-endian words, colour R, G, B (V).
 * Word
 * (V):
 *   bits 12:0  m: gain B = (m + 32) / 2048          (0.0156 .. 4.015)
 *   bits 20:13 b: offset x0 = b / 8                  (0 .. 31.875)
 *   bits 31:21 a: quadratic A = sext(a) / 131072     (+-0.0078)
 *   out = A x^2 + B (x - x0), x and out in 8-bit sample units
 * (V).
 * So the
 * corrected white of side 1 is 216, not 255: the rest of the copy chain
 * takes it from there. Applied by the model to every output sample while
 * bit 0 is set; mono scans use the middle word (I: the colour of the
 * mono channel, CH2, as the mono LED search). 16-bit output: x = sample /
 * 256, out * 256. Property `prnu` (default on) switches it off for A/B.
 *
 * ---- Sensor (I: nothing here was measured on a printer) -----------------
 * A contact image sensor lit by an R, G, B LED, digitised by the Bolt AFE
 * of its side (S1 = bolt0, S2 = bolt1), whose registers are read at scan
 * start. One sensor line per line period, three per colour line; each
 * output line is computed when its last sensor line is due. Per colour,
 * light = LED drive (LED_STATEn bits 8:0) x exposure (OFF - ON) x
 * reflectance x PGA gain ((bits 7:0 + 64) / 132); the sample adds the dark
 * level and subtracts PGA bits 15:8 x offset-step (V).
 * Mono:
 * the LEDs flash in turn within one line and the light adds up; the grey
 * line goes to all three planes (V: the mono LED search measures plane
 * 1). See sp_afe_line. The original on the glass and the capture file:
 * sp_refl_row, sp_load_pnm, a helper outside this tree.
 *
 * Originals at run time (host interface, QOM, no guest state and nothing
 * in the migration stream; after an incoming migration they are what the
 * command line says, so the host sets them again):
 *  - glass-original (string): writing a path loads that PNM as the
 *    original on the glass (and the front of every feeder sheet that has
 *    no image of its own); "" takes it away. A file that cannot be read
 *    is an error and leaves the image as it was. Reads as the path last
 *    set (at start: `original`).
 *  - adf-dir (string): a directory with one image per feeder sheet,
 *    sheet-<n>.pnm for the front and sheet-<n>-back.pnm for the back of
 *    the n-th sheet of the train (1 = the first one fed; scanmotor
 *    adf-sheet / adf-sheet2 + 1). A sheet without a file shows
 *    glass-original / original-back as before. The file is read when its
 *    sheet first comes under the scan line and kept until another sheet
 *    does; writing adf-dir (also the same value) drops what is kept, so
 *    write it after changing the files. "" = off, the default.
 *  - stat-sheet-loads: sheet images read so far.
 * All images are at original-dpi.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qemu/bswap.h"
#include "qemu/bitops.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "hw/misc/hp-neptune-scanpipe.h"
#include "trace.h"

#define SP_NSPC         2
#define SP_WORDS        (HPN_SCANPIPE_CH_SIZE / 4)

/* pixel control (word index) */
#define SPC_CTRL        (0x00 / 4)
#define SPC_CMD         (0x04 / 4)
#define SPC_PERIOD      (0x20 / 4)
#define SPC_LINES       (0x28 / 4)
#define SPC_SEG0        (0x0c / 4)  /* segment windows +0x0c..+0x14 */
#define SPC_WIDTH       (0x48 / 4)
#define SPC_ICLR        (0x50 / 4)
#define SPC_ISTAT       (0x54 / 4)
#define SPC_RUN         0x1u
#define SPC_COLOUR      0x00800000u
#define CMD_RESET       0x01u
#define CMD_STOP        0x02u
#define CMD_START       0x04u
#define CMD_ARM         0x08u
#define CMD_CLR         0x20u

/* pipe channel (word index) */
#define CH_DESC         0           /* +0x00..+0x1c */
#define CH_CTRL         (0x20 / 4)
#define CH_IEN          (0x3c / 4)
#define CH_STAT         (0x40 / 4)
#define CH_IACK         (0x44 / 4)
#define CHC_RUN         0x1u
#define CHC_MONO        0x2u
#define CHC_8BIT        0x4u
#define ST_STOPPED      0x1u
#define ST_BLOCK        0x2u
#define DESC_IRQ        0x2u
#define LINES_PER_BLOCK 8

#define SP_COUNTS_PER_INCH 2264     /* flatbed encoder (V)*/
/*
 * The line clock: the firmware scans a mono copy with period
 * 195700 at 1792 lines/s (426.67 lines/in at 4.2 in/s, see +0x20 above):
 * 195700 * 1792 = 350694400 Hz. At 350 MHz the copy was 0.2% short (V,
 * runs w1fb44: frame 10.477 in of 10.5); at this clock 3149 of 3150 lines.
 */
#define SP_CLOCK_HZ     350694400
/*
 * The glass origin (row 0 of the original) in carriage counts
 * from the home wall: the firmware's geometry puts the
 * wall at word 8 = -37.51 mm (V),
 * so its glass 0 mm is 37.51 / 25.4 * 2264
 * = 3343.4 counts from the wall. V: a copy's start
 * target obj+0x34 = 377 = the copy's top margin 50 lines at 300 dpi
 * (4.233 mm) from that zero (obj+0x174 = 0). It was 4000, fitted (tracks
 * BZ..CI used 3450..3700 on the command line).
 */
#define SP_GLASS_ORIGIN 3343
#define BOLT_REGS       128
#define BOLT_LED(c)     (0x32 + 4 * (c))
#define BOLT_PGA(c)     (0x61 + (c))

#define SP_LUT_SIZE     0x2100      /* tables +0..+0x5ff, control +0x2000 */
#define SP_LUT_WORDS    (SP_LUT_SIZE / 4)
#define SP_CSC_SIZE     0x200
#define SP_CSC_WORDS    (SP_CSC_SIZE / 4)
#define LUT_CTRL        (0x2000 / 4)
#define LUT_LAST        (0x2004 / 4)
#define LUT_ON          0x1u
#define LUT_DUAL        0x4u

typedef struct HPNSpc {
    uint32_t regs[SP_WORDS];
    bool running;
    uint32_t remaining;         /* sensor lines still to come */
    uint32_t lead;              /* sensor lines discarded at the start */
    uint32_t done;              /* sensor lines delivered in this run */
} HPNSpc;

struct HPNeptuneScanPipeState {
    SysBusDevice parent_obj;

    MemoryRegion spc_mem;
    MemoryRegion in_mem;
    MemoryRegion coef_mem;
    MemoryRegion out_mem;
    qemu_irq irq[3];
    QEMUTimer *timer;

    /* properties */
    Object *bolt[SP_NSPC];      /* links: side-1 / side-2 Bolt AFE */
    Object *mech;               /* link: hp-neptune-scanmotor */
    uint32_t clock_hz;
    uint32_t dark;              /* 16-bit AFE dark level, offset 0 */
    uint32_t white;             /* 16-bit white at the nominal setting */
    uint32_t offset_step;       /* sample units per AFE offset step */
    char *original;             /* host image file (PNM) */
    char *capture;              /* host file: every line written, raw */
    FILE *cap;
    uint32_t img_dpi;
    uint32_t glass_origin;      /* carriage counts of the image's top row */
    uint32_t xdpi;              /* 0 = from the line width */
    uint8_t *img;               /* RGB, img_w * img_h * 3 */
    uint32_t img_w, img_h;
    char *original_back;        /* host image: the back of each ADF sheet */
    uint8_t *bimg;              /* its RGB (CK) */
    uint32_t bimg_w, bimg_h;
    /* originals at run time: host state, see the top comment */
    char *glass_path;           /* glass-original as last written */
    char *adf_dir;              /* adf-dir */
    struct HPNSheetImg {
        int64_t index;          /* sheet of the train, -1 = nothing kept */
        uint8_t *img;           /* its RGB, NULL = no file for that sheet */
        uint32_t w, h;
    } sheet[2];                 /* front (S1), back (S2) */
    uint32_t st_sheet_loads;

    HPNSpc spc[SP_NSPC];
    uint32_t in[SP_WORDS];
    uint32_t coef[SP_WORDS];
    uint32_t out[SP_WORDS];
    uint32_t out_line;          /* line within the current block */
    int32_t active;             /* pixel control block feeding the pipe */
    int64_t next_line;          /* virtual ns of the next sensor line */
    uint16_t bolt_regs[BOLT_REGS];  /* AFE settings latched at start */
    bool irq_level[3];

    uint32_t st_lines;          /* output lines written */
    uint32_t st_blocks;         /* blocks completed */
    uint32_t st_irqs;
    uint32_t st_starts;
    bool prnu;                  /* property: apply the PRNU block (CI) */
    uint32_t st_prnu;           /* lines corrected by the PRNU block */
    MemoryRegion lut_mem[2];    /* CSC pipe input / output LUT (CI) */
    MemoryRegion csc_mem;
    uint32_t lut[2][SP_LUT_WORDS];
    uint32_t csc[SP_CSC_WORDS];
    bool csc_on;                /* property: apply the CSC pipe (CI) */
    bool orig_linear;           /* property: original values = reflectance */
    bool legacy_x;              /* property: no scan window, no margins (CK) */
    uint32_t glass_left_um;     /* sensor pixel 0 to the glass edge (CK) */
    uint32_t adf_centre_um;     /* sensor pixel 0 to the ADF path centre */
    uint32_t black_refl;        /* reflectance of the original's 0 (CK) */
    uint32_t seg_pixels;        /* active pixels per sensor segment, 300 dpi */
    uint32_t seg_dummy;         /* lead-in pixels counted in a window start */
    uint32_t st_csc;            /* lines through the CSC pipe */
    /* two-sided feeder scans, see sp_dual_line */
    bool dual_on;               /* property: S1 + S2 share the pipe */
    bool dual;                  /* both sensors feed the output ring */
    uint32_t d1[8], d2[8];      /* descriptors of the current pair */
    uint32_t dq[8];             /* completed blocks: their w0, in order */
    uint32_t dq_n;
    uint16_t bolt_regs2[BOLT_REGS]; /* side 2's AFE settings (dual) */
    uint32_t st_dual;           /* line pairs written in dual mode */
};

/* ---------------------------------------------------------------------- */
/* interrupts                                                             */
/* ---------------------------------------------------------------------- */

static void sp_update_irq(HPNeptuneScanPipeState *s)
{
    bool lv[3];

    lv[HPN_SCANPIPE_IRQ_PIPE] = (s->out[CH_STAT] & s->out[CH_IEN]) != 0;
    lv[HPN_SCANPIPE_IRQ_SPC1] = s->spc[0].regs[SPC_ISTAT] != 0;
    lv[HPN_SCANPIPE_IRQ_SPC2] = s->spc[1].regs[SPC_ISTAT] != 0;
    for (int i = 0; i < 3; i++) {
        if (lv[i] != s->irq_level[i]) {
            s->irq_level[i] = lv[i];
            if (lv[i]) {
                s->st_irqs++;
            }
            qemu_set_irq(s->irq[i], lv[i]);
        }
    }
}

/* ---------------------------------------------------------------------- */
/* sensor                                                                 */
/* ---------------------------------------------------------------------- */

static void sp_latch_bolt(HPNeptuneScanPipeState *s, int b, uint16_t *regs)
{
    g_autofree char *hex = NULL;

    memset(regs, 0, BOLT_REGS * sizeof(uint16_t));
    if (!s->bolt[b]) {
        return;
    }
    hex = object_property_get_str(s->bolt[b], "regs-now", NULL);
    if (!hex || strlen(hex) < BOLT_REGS * 4) {
        return;
    }
    for (int i = 0; i < BOLT_REGS; i++) {
        char w[5];

        memcpy(w, hex + 4 * i, 4);
        w[4] = 0;
        regs[i] = strtoul(w, NULL, 16);
    }
}

/*
 * The original on the glass: 8-bit RGB values (sRGB-encoded, see
 * sp_srgb_lin), rows along the carriage
 * travel. Outside the image (and with no image) the sensor sees white: the
 * lid and the calibration strip.
 *
 * Across the line: output pixel i comes from sensor pixel
 * q[i] (sp_line_map: the scan window of the pixel control registers);
 * sensor pixel q spans [q, q + 1) x 25400 / xdpi um from the first sensor
 * pixel. On the flatbed the glass's reference edge, where the original's
 * column 0 lies, is `glass-left-um` from that pixel.
 * A sheet in the
 * ADF is centred on `adf-centre-um`
 * and mirrored.
 */
static bool sp_read_pnm(const char *path, uint8_t **img, uint32_t *img_w,
                        uint32_t *img_h, Error **errp);
static char *sp_get_glass(Object *obj, Error **errp);
static void sp_set_glass(Object *obj, const char *value, Error **errp);
static char *sp_get_adf_dir(Object *obj, Error **errp);
static void sp_set_adf_dir(Object *obj, const char *value, Error **errp);

/*
 * adf-dir: the image of the feeder sheet under the scan line of that
 * side, read when the sheet changes; NULL = that sheet has no file (or
 * no sheet is there): the caller's default image.
 */
static const struct HPNSheetImg *sp_sheet(HPNeptuneScanPipeState *s,
                                          bool back)
{
    struct HPNSheetImg *c = &s->sheet[back];
    int64_t n;

    if (!s->adf_dir || !*s->adf_dir || !s->mech) {
        return NULL;
    }
    n = object_property_get_int(s->mech, back ? "adf-sheet2" : "adf-sheet",
                                NULL);
    if (n < 0) {
        return NULL;
    }
    if (c->index != n) {
        g_autofree char *path =
            g_strdup_printf("%s/sheet-%" PRId64 "%s.pnm", s->adf_dir, n + 1,
                            back ? "-back" : "");
        Error *err = NULL;

        g_free(c->img);
        c->img = NULL;
        c->w = c->h = 0;
        c->index = n;
        if (g_file_test(path, G_FILE_TEST_EXISTS)) {
            if (sp_read_pnm(path, &c->img, &c->w, &c->h, &err)) {
                s->st_sheet_loads++;
            } else {
                warn_report_err(err);   /* the default image for this sheet */
            }
        }
    }
    return c->img ? c : NULL;
}

static void sp_refl_row(HPNeptuneScanPipeState *s, int64_t row_um,
                        uint32_t width, uint32_t xdpi, bool adf, bool back,
                        const int32_t *q, uint8_t *rgb)
{
    const struct HPNSheetImg *sh = adf ? sp_sheet(s, back) : NULL;
    const uint8_t *img = sh ? sh->img : back ? s->bimg : s->img;
    const uint32_t img_w = sh ? sh->w : back ? s->bimg_w : s->img_w;
    const uint32_t img_h = sh ? sh->h : back ? s->bimg_h : s->img_h;
    int64_t r = -1;
    int64_t img_w_um;

    memset(rgb, 0xff, (size_t)width * 3);
    if (!img) {
        return;
    }
    /* row of the image under the sensor (row_um from the glass origin) */
    if (row_um >= 0) {
        r = row_um * s->img_dpi / 25400;
    }
    if (r < 0 || r >= img_h) {
        return;
    }
    img_w_um = (int64_t)img_w * 25400 / s->img_dpi;
    for (uint32_t x = 0; x < width; x++) {
        int64_t ix;

        if (s->legacy_x) {
            /* .CI: line pixel x = image column x * img / xdpi */
            ix = (int64_t)(adf ? width - 1 - x : x) * s->img_dpi / xdpi;
        } else {
            int64_t um;

            if (adf && back) {
                /*
                 * the back, seen from above by S2, in the
                 * sheet's own column order. V: read mirrored
                 * like the front the copy's back
                 * came out turned by 180 degrees, while the firmware
                 * images the back of a printed duplex page with its
                 * lines in reverse order only, not mirrored.
                 * CK's dup2 back, a line-reversed image, looked
                 * mirrored.
                 */
                um = ((int64_t)q[x] * 25400 / xdpi) -
                     ((int64_t)s->adf_centre_um - img_w_um / 2);
            } else if (adf) {
                /* mirrored: the sheet's column 0 at the far end */
                um = (int64_t)s->adf_centre_um + img_w_um / 2 -
                     ((int64_t)q[x] + 1) * 25400 / xdpi;
            } else {
                um = (int64_t)q[x] * 25400 / xdpi - s->glass_left_um;
            }
            if (um < 0) {
                continue;
            }
            ix = um * s->img_dpi / 25400;
        }
        if (ix >= 0 && ix < img_w) {
            memcpy(rgb + 3 * x, img + ((size_t)r * img_w + ix) * 3, 3);
        }
    }
}

/*
 * The scan window across the line. The pixel control block
 * takes each output line from the sensor's three segments: +0x0c, +0x10,
 * +0x14 = segment 0, 1, 2: bits 31:16 pixel count, bits 15:0 first pixel,
 * counted with the segment's `seg-dummy` lead-in pixels, and one less for
 * segment 0 (V).
 * Output
 * pixel i is sensor pixel q[i] = k * seg-pixels + first - seg-dummy + j
 * for the j-th pixel of segment k; seg-pixels = 880 at 300 dpi (V: the
 * count of a full segment), scaled with the resolution (I). Pixels past
 * the windows (the 16 the 2656-pixel line has beyond 3 x 880) continue
 * from the last one (I). With no window programmed q[i] = i, as before.
 */
static void sp_line_map(HPNeptuneScanPipeState *s, int b, uint32_t width,
                        uint32_t xdpi, int32_t *q)
{
    const uint32_t *r = b >= 0 ? s->spc[b].regs : NULL;
    int32_t segw = (int32_t)((uint64_t)s->seg_pixels * xdpi / 300);
    uint32_t i = 0;
    int32_t last = -1;

    for (int k = 0; r && k < 3 && i < width; k++) {
        uint32_t w = r[SPC_SEG0 + k];
        uint32_t cnt = w >> 16;
        int32_t first = (int32_t)(w & 0xffff) + (k == 0) -
                        (int32_t)s->seg_dummy;

        for (uint32_t j = 0; j < cnt && i < width; j++) {
            last = k * segw + first + (int32_t)j;
            q[i++] = last;
        }
    }
    if (i == 0) {
        last = -1;
    }
    while (i < width) {
        q[i++] = ++last;
    }
}

/*
 * Reflectance of an original's 8-bit value. Image files hold
 * gamma-encoded values; a printed grey of value 128 reflects about 22% of
 * the light, not 50%. With the 8-bit value taken as reflectance (tracks
 * BZ, CE) the firmware's own tone curve (the CSC pipe's output LUT is
 * gamma-like, V: run lut1) lifted every mid-tone: the copy of the chart's
 * wedge came out too light once the LUTs were applied. The sRGB transfer
 * function (I: the file's encoding; netpbm specifies BT.709, which differs
 * little) gives linear reflectance, 65535 = white; a static table keeps
 * every host bit-identical. Property original-linear=on restores the
 * old reading. Property black-refl lifts the
 * original's black to that reflectance (65535 = white): r' = b + r (1 - b),
 * an A/B for a real original's ink black and the scanner's flare (I). Run
 * w2b/w2c (3% / 5%): the darkest wedge steps no longer print solid, but the
 * wedge error grows (30.4 / 43.5 against 28.9), so it stays off.
 */
static const uint16_t sp_srgb_lin[256] = {
        0,    20,    40,    60,    80,    99,   119,   139,
      159,   179,   199,   219,   241,   264,   288,   313,
      340,   367,   396,   427,   458,   491,   526,   562,
      599,   637,   677,   718,   761,   805,   851,   898,
      947,   997,  1048,  1101,  1156,  1212,  1270,  1330,
     1391,  1453,  1517,  1583,  1651,  1720,  1790,  1863,
     1937,  2013,  2090,  2170,  2250,  2333,  2418,  2504,
     2592,  2681,  2773,  2866,  2961,  3058,  3157,  3258,
     3360,  3464,  3570,  3678,  3788,  3900,  4014,  4129,
     4247,  4366,  4488,  4611,  4736,  4864,  4993,  5124,
     5257,  5392,  5530,  5669,  5810,  5953,  6099,  6246,
     6395,  6547,  6700,  6856,  7014,  7174,  7335,  7500,
     7666,  7834,  8004,  8177,  8352,  8528,  8708,  8889,
     9072,  9258,  9445,  9635,  9828, 10022, 10219, 10417,
    10619, 10822, 11028, 11235, 11446, 11658, 11873, 12090,
    12309, 12530, 12754, 12980, 13209, 13440, 13673, 13909,
    14146, 14387, 14629, 14874, 15122, 15371, 15623, 15878,
    16135, 16394, 16656, 16920, 17187, 17456, 17727, 18001,
    18277, 18556, 18837, 19121, 19407, 19696, 19987, 20281,
    20577, 20876, 21177, 21481, 21787, 22096, 22407, 22721,
    23038, 23357, 23678, 24002, 24329, 24658, 24990, 25325,
    25662, 26001, 26344, 26688, 27036, 27386, 27739, 28094,
    28452, 28813, 29176, 29542, 29911, 30282, 30656, 31033,
    31412, 31794, 32179, 32567, 32957, 33350, 33745, 34143,
    34544, 34948, 35355, 35764, 36176, 36591, 37008, 37429,
    37852, 38278, 38706, 39138, 39572, 40009, 40449, 40891,
    41337, 41785, 42236, 42690, 43147, 43606, 44069, 44534,
    45002, 45473, 45947, 46423, 46903, 47385, 47871, 48359,
    48850, 49344, 49841, 50341, 50844, 51349, 51858, 52369,
    52884, 53401, 53921, 54445, 54971, 55500, 56032, 56567,
    57105, 57646, 58190, 58737, 59287, 59840, 60396, 60955,
    61517, 62082, 62650, 63221, 63795, 64372, 64952, 65535,
};

/*
 * 16-bit AFE output for one line (I: a linear sensor and AFE; none of the
 * constants was measured). Per LED colour c the light collected is
 * drive_c (LED_STATEc_CNTL bits 8:0) * exposure_c (_OFF - _ON, 0 if
 * negative) * reflectance; the AFE adds a fixed dark level, subtracts the
 * offset (CHn_PGA bits 15:8, `offset-step` per unit) and scales the light
 * by the PGA gain (CHn_PGA bits 7:0: factor (g + 64) / 132, 1 at the
 * firmware's start value 0x44). `white` is the sample of white at drive
 * 320, exposure 457, gain 0x44: a colour calibration then settles near
 * drive 0x1c0. Colour scans: one sample per LED colour (the line of
 * colour c uses LED c only). Mono: the three LEDs flash in turn within one
 * line (V: the firmware's mono exposure windows do not overlap), so the
 * light adds up on one channel (CH2, the middle PGA).
 */
static void sp_afe_line(HPNeptuneScanPipeState *s, const uint16_t *r,
                        const uint8_t *rgb, uint32_t width, bool mono,
                        uint16_t *out[3])
{
    const int64_t br = MIN(s->black_refl, 65535);
    int64_t k[3];
    int64_t base[3];

    for (int c = 0; c < 3; c++) {
        int ch = mono ? 1 : c;
        int64_t drive = r[BOLT_LED(c)] & 0x1ff;
        int64_t on = r[BOLT_LED(c) + 1], off = r[BOLT_LED(c) + 2];
        int64_t exp = off > on ? off - on : 0;
        int64_t g = (r[BOLT_PGA(ch)] & 0xff) + 64;

        /* k[c] * refl / 65535 = light of colour c in sample units */
        k[c] = (int64_t)s->white * drive * exp * g / (320 * 457 * 132);
        base[c] = (int64_t)s->dark -
                  (int64_t)(r[BOLT_PGA(ch)] >> 8) * s->offset_step;
    }
    for (uint32_t x = 0; x < width; x++) {
        int64_t rf[3];

        for (int c = 0; c < 3; c++) {
            rf[c] = s->orig_linear ? rgb[3 * x + c] * 257
                                   : sp_srgb_lin[rgb[3 * x + c]];
            rf[c] = br + rf[c] * (65535 - br) / 65535;
        }
        for (int c = 0; c < (mono ? 1 : 3); c++) {
            int64_t v;

            if (mono) {
                v = base[1] + (k[0] * rf[0] + k[1] * rf[1] +
                               k[2] * rf[2]) / 65535;
            } else {
                v = base[c] + k[c] * rf[c] / 65535;
            }
            out[c][x] = v < 0 ? 0 : v > 0xffff ? 0xffff : v;
        }
    }
}

/* ---------------------------------------------------------------------- */
/* PRNU block (coefficient DMA),                                 */
/* ---------------------------------------------------------------------- */

#define COEF_CTRL       0
#define COEF_ADDR0      1
#define COEF_ADDR1      2
#define COEF_ON         0x1u
#define COEF_DUAL       0x10u

static int64_t sp_prnu_px(uint32_t w, int64_t v)
{
    /* v: 16-bit sample (8-bit units * 256); returns the corrected sample */
    int64_t m = (w & 0x1fff) + 32;              /* B * 2048 */
    int64_t b = (w >> 13) & 0xff;               /* x0 * 8 */
    int64_t a = sextract32(w, 21, 11);          /* A * 131072 */
    int64_t lin, quad;

    /* B (x - x0) in 1/256 units: (m / 2048) * (v - b * 32) */
    lin = m * (v - b * 32) / 2048;
    /* A x^2 in 1/256 units: (a / 131072) * v^2 / 256 */
    quad = a * v * v / ((int64_t)131072 * 256);
    v = lin + quad;
    return v < 0 ? 0 : v > 0xffff ? 0xffff : v;
}

static void sp_prnu_line(HPNeptuneScanPipeState *s, int b, uint32_t width,
                         bool mono, uint16_t *smp[3])
{
    uint32_t addr = s->coef[COEF_ADDR0] ? s->coef[COEF_ADDR0]
                                        : s->coef[COEF_ADDR1];

    /*
     * Control bit 4 = one table per side (V):
     * side 2
     * takes table 1 (I).
     */
    if ((s->coef[COEF_CTRL] & COEF_DUAL) && b == 1 && s->coef[COEF_ADDR1]) {
        addr = s->coef[COEF_ADDR1];
    }
    g_autofree uint8_t *tab = NULL;
    size_t len = (size_t)width * 12;

    if (!s->prnu || !(s->coef[COEF_CTRL] & COEF_ON) || !addr) {
        return;
    }
    tab = g_malloc(len);
    if (dma_memory_read(&address_space_memory, addr, tab, len,
                        MEMTXATTRS_UNSPECIFIED)) {
        return;
    }
    for (uint32_t x = 0; x < width; x++) {
        for (int c = 0; c < (mono ? 1 : 3); c++) {
            uint32_t w = ldl_be_p(tab + 12 * x + 4 * (mono ? 1 : c));

            smp[c][x] = sp_prnu_px(w, smp[c][x]);
        }
    }
    s->st_prnu++;
}

/* ---------------------------------------------------------------------- */
/* CSC pipe: input LUT, matrix, output LUT*/
/* ---------------------------------------------------------------------- */

static uint32_t sp_lut_entry(const uint32_t *L, int c, int side, bool dual,
                             uint32_t i)
{
    uint32_t n = dual ? 128 : 256;
    uint32_t w;

    if (i >= n) {
        return L[LUT_LAST + (dual ? side : 0) + 2 * c];
    }
    w = L[128 * c + (dual ? 64 * side : 0) + i / 2];
    return i & 1 ? w & 0xffff : w >> 16;
}

static uint32_t sp_lut_px(const uint32_t *L, int c, int side, uint32_t v)
{
    bool dual = L[LUT_CTRL] & LUT_DUAL;
    unsigned sh = dual ? 9 : 8;
    uint32_t i = v >> sh, f = v & ((1u << sh) - 1);
    int64_t e0 = sp_lut_entry(L, c, side, dual, i);
    int64_t e1 = sp_lut_entry(L, c, side, dual, i + 1);
    int64_t o = e0 + (((e1 - e0) * f) >> sh);

    return o < 0 ? 0 : o > 0xffff ? 0xffff : o;
}

static void sp_csc_line(HPNeptuneScanPipeState *s, int b, uint32_t width,
                        bool mono, uint16_t *smp[3])
{
    int side = b == 1;
    bool lin = s->lut[0][LUT_CTRL] & LUT_ON;
    bool lout = s->lut[1][LUT_CTRL] & LUT_ON;
    bool mat = !mono && (s->csc[0] & 1);
    const uint32_t *m = s->csc + (side ? 0x41 : 1);

    if (!s->csc_on || !(lin || lout || mat)) {
        return;
    }
    for (uint32_t x = 0; x < width; x++) {
        int64_t v[3];

        for (int c = 0; c < (mono ? 1 : 3); c++) {
            v[c] = smp[c][x];
            if (lin) {
                v[c] = sp_lut_px(s->lut[0], mono ? 1 : c, side, v[c]);
            }
        }
        if (mat) {
            int64_t o[3];

            for (int c = 0; c < 3; c++) {
                unsigned sh = m[12 + c] & 0x1f;

                o[c] = 0;
                for (int j = 0; j < 3; j++) {
                    o[c] += (int64_t)(int32_t)m[3 * c + j] * v[j];
                }
                o[c] = (o[c] >> sh) + (int32_t)m[9 + c];
                o[c] = o[c] < 0 ? 0 : o[c] > 0xffff ? 0xffff : o[c];
            }
            memcpy(v, o, sizeof(v));
        }
        for (int c = 0; c < (mono ? 1 : 3); c++) {
            if (lout) {
                v[c] = sp_lut_px(s->lut[1], mono ? 1 : c, side, v[c]);
            }
            smp[c][x] = v[c];
        }
    }
    s->st_csc++;
}

/* ---------------------------------------------------------------------- */
/* output channel                                                         */
/* ---------------------------------------------------------------------- */

static void sp_load_next(HPNeptuneScanPipeState *s)
{
    uint32_t next = s->out[CH_DESC + 7];
    uint8_t buf[32];

    if (!next || dma_memory_read(&address_space_memory, next, buf,
                                 sizeof(buf), MEMTXATTRS_UNSPECIFIED)) {
        s->out[CH_CTRL] &= ~CHC_RUN;
        s->out[CH_STAT] |= ST_STOPPED;
        trace_hpn_scanpipe_desc(next, 0, 0, 0, 0, 0);
        return;
    }
    for (int i = 0; i < 8; i++) {
        s->out[CH_DESC + i] = ldl_be_p(buf + 4 * i);
    }
    trace_hpn_scanpipe_desc(next, s->out[0], s->out[1], s->out[2], s->out[3],
                            s->out[5]);
}

/* the carriage position in um from the glass origin (flatbed side) */
static int64_t sp_row_um(HPNeptuneScanPipeState *s, int b, bool *adf)
{
    int64_t pos;

    *adf = false;
    if (!s->mech || b < 0) {
        return -1;
    }
    pos = object_property_get_int(s->mech, "fb-position", NULL);
    if (b != 0) {
        /*
         * S2 reads the back of an ADF sheet (a two-sided feeder
         * scan starts S1 and S2 together, V: run dx10), elsewhere white.
         * its row is the sheet's under the side-2 line, which
         * the scanmotor puts adf-s2-counts further down the path
         * (adf-scan2-um).
         */
        int64_t um = pos < (int64_t)s->glass_origin ?
            object_property_get_int(s->mech, "adf-scan2-um", NULL) : -1;

        *adf = um >= 0;
        return um >= 0 ? um : -1;
    }
    /*
     * ADF: with the carriage parked before the glass, the row
     * comes from the sheet the scanmotor's paper model has under the scan
     * line (adf-scan-um, -1 = none: the sensor sees the white backing).
     */
    if (pos < (int64_t)s->glass_origin) {
        int64_t um = object_property_get_int(s->mech, "adf-scan-um", NULL);

        if (um >= 0) {
            *adf = true;
            return um;
        }
    }
    return (pos - (int64_t)s->glass_origin) * 25400 / SP_COUNTS_PER_INCH;
}

/* scan resolution across the line: 2656 pixels span the 8.85 in bed (V) */
static uint32_t sp_xdpi(HPNeptuneScanPipeState *s, uint32_t width)
{
    if (s->xdpi) {
        return s->xdpi;
    }
    return width <= 2656 + 64 ? 300 : width <= 5312 + 128 ? 600 : 1200;
}

/*
 * Compute one line of sensor b (AFE settings regs) and write it as line
 * `line` of the block of descriptor words desc (w1..w3 plane buffers, w5
 * bytes per line / 4).
 */
static void sp_write_line(HPNeptuneScanPipeState *s, int b,
                          const uint32_t *desc, uint32_t line,
                          const uint16_t *regs)
{
    uint32_t ctrl = s->out[CH_CTRL];
    uint32_t stride = desc[5] * 4;
    unsigned bpp = (ctrl & CHC_8BIT) ? 1 : 2;
    bool mono = ctrl & CHC_MONO;
    uint32_t width;
    g_autofree uint8_t *row = NULL;
    g_autofree uint8_t *rgb = NULL;
    g_autofree int32_t *q = NULL;
    uint32_t xdpi;
    uint16_t *smp[3];
    int64_t row_um;
    bool adf;

    if (stride == 0 || stride > 0x10000) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-scanpipe: bad line size "
                      "%u in descriptor 0x%08x\n", stride, desc[0]);
        return;
    }
    width = stride / bpp;
    row = g_malloc(stride);
    rgb = g_malloc((size_t)width * 3);
    q = g_new(int32_t, width);
    for (int c = 0; c < 3; c++) {
        smp[c] = g_new(uint16_t, width);
    }
    row_um = sp_row_um(s, b, &adf);
    xdpi = sp_xdpi(s, width);
    sp_line_map(s, b, width, xdpi, q);
    /*
     * I: a sheet from the ADF reaches the sensor
     * mirrored left to right compared with one on the glass, its left
     * edge at the last pixel of the line: the firmware's ADF copy prints
     * line pixel p at page x = width - 1 - p (V:  the sheet
     * mirrored about its own width printed 86 px = 2550 - 2464 left of
     * the flatbed copy). mirrored about the sheet's centre on
     * adf-centre-um, in sensor pixels (sp_refl_row).
     */
    sp_refl_row(s, row_um, width, xdpi, adf, adf && b == 1, q, rgb);
    if (s->cap) {
        uint8_t tag[8];

        /*
         * per line: "L", out-ctrl bits 7:0, 0,
         * 0, the sensor row (um)
         */
        tag[0] = 'L';
        tag[1] = ctrl & 0xff;
        tag[2] = s->dual && b == 1;
        tag[3] = 0;
        stl_be_p(tag + 4, (uint32_t)(int32_t)row_um);
        fwrite(tag, 1, sizeof(tag), s->cap);
    }
    sp_afe_line(s, regs, rgb, width, mono, smp);
    sp_prnu_line(s, b, width, mono, smp);
    sp_csc_line(s, b, width, mono, smp);
    /*
     * Mono: the grey line goes to all three planes. V: the firmware gives a
     * mono scan the same three plane buffers as a colour one
     * and its mono LED calibration measures
     * plane 1 only; I: which plane a mono copy reads.
     */
    for (int c = 0; c < 3; c++) {
        uint32_t base = desc[1 + c];
        const uint16_t *v = smp[mono ? 0 : c];

        for (uint32_t x = 0; x < width; x++) {
            if (bpp == 1) {
                row[x] = v[x] >> 8;
            } else {
                stw_be_p(row + 2 * x, v[x]);
            }
        }
        dma_memory_write(&address_space_memory,
                         base + line * stride, row, stride,
                         MEMTXATTRS_UNSPECIFIED);
        if (s->cap && (!mono || c == 0)) {
            fwrite(row, 1, stride, s->cap);
        }
    }
    for (int c = 0; c < 3; c++) {
        g_free(smp[c]);
    }
    s->st_lines++;
}

/* write one finished line into the current block */
static void sp_emit_line(HPNeptuneScanPipeState *s)
{
    if (!(s->out[CH_CTRL] & CHC_RUN)) {
        return;
    }
    sp_write_line(s, s->active, s->out + CH_DESC, s->out_line, s->bolt_regs);
    if (++s->out_line == LINES_PER_BLOCK) {
        s->out_line = 0;
        s->st_blocks++;
        if (s->out[CH_DESC] & DESC_IRQ) {
            s->out[CH_STAT] |= ST_BLOCK;
        }
        trace_hpn_scanpipe_block(s->st_blocks, s->out[CH_DESC]);
        if (s->cap) {
            fflush(s->cap);
        }
        sp_load_next(s);
        sp_update_irq(s);
    }
}

/* ---------------------------------------------------------------------- */
/* line timing                                                            */
/* ---------------------------------------------------------------------- */

static int64_t sp_period_ns(HPNeptuneScanPipeState *s)
{
    uint64_t cyc = s->active < 0 ? 0 : s->spc[s->active].regs[SPC_PERIOD];

    if (cyc == 0) {
        cyc = s->clock_hz / 10000;      /* 100 us */
    }
    return MAX(1000, (int64_t)(cyc * NANOSECONDS_PER_SECOND / s->clock_hz));
}

static bool sp_feeding(HPNeptuneScanPipeState *s)
{
    return s->active >= 0 && s->spc[s->active].running;
}

static void sp_schedule(HPNeptuneScanPipeState *s)
{
    if (sp_feeding(s) || s->dq_n) {
        timer_mod(s->timer, s->next_line);
    } else {
        timer_del(s->timer);
    }
}

static void sp_spc_stop(HPNeptuneScanPipeState *s, int b)
{
    HPNSpc *p = &s->spc[b];

    p->running = false;
    p->remaining = 0;
    if (s->dual) {
        /* the other sensor, if still running, goes on alone (I) */
        s->dual = false;
        if (s->spc[!b].running) {
            s->active = !b;
            sp_schedule(s);
            return;
        }
    }
    if (b == s->active) {
        timer_del(s->timer);
        sp_schedule(s);         /* completions still queued (dual) */
    }
}

/* ---------------------------------------------------------------------- */
/* two-sided feeder scans*/
/* ---------------------------------------------------------------------- */

/*
 * V: a two-sided feeder copy
 * configures and starts both pixel control blocks with the
 * same window, period and line count (6005 lines each, started
 * back to back) and gives the pipe ONE output ring.
 * The consumer
 * waits for two blocks per step, the first
 * for side 1 and the second for side 2 (context +0xe0 = 1, 2), and each
 * side's reader advances its ring index by two descriptors.
 * The pipe ISR flips on every block
 * so that only a side-1 block may pause the feed. So the
 * hardware writes 8 lines of side 1 into one descriptor and the same 8
 * lines of side 2 into the next (I: the order and the block size from the
 * consumer; the line buffering inside the SCOMP is not visible).
 * The model: while both blocks run, every line period computes one line
 * of each side; side 1 goes to descriptor d1, side 2 to d2 = d1's next;
 * after 8 lines both blocks are queued as complete and the pair moves on
 * to d2's next. One queued completion is signalled per line period, and
 * only once the firmware has acknowledged the previous one (status bit 1
 * clear): its ISR posts the line semaphore once per interrupt, so two
 * completions in one interrupt would lose a block. Property `dual`
 * (default on) switches this off.
 */
static bool sp_read_desc(uint32_t addr, uint32_t *d)
{
    uint8_t buf[32];

    if (!addr || dma_memory_read(&address_space_memory, addr, buf,
                                 sizeof(buf), MEMTXATTRS_UNSPECIFIED)) {
        return false;
    }
    for (int i = 0; i < 8; i++) {
        d[i] = ldl_be_p(buf + 4 * i);
    }
    return true;
}

static void sp_dual_drain(HPNeptuneScanPipeState *s)
{
    while (s->dq_n && !(s->out[CH_STAT] & ST_BLOCK)) {
        uint32_t w0 = s->dq[0];

        memmove(s->dq, s->dq + 1, (s->dq_n - 1) * sizeof(s->dq[0]));
        s->dq_n--;
        s->st_blocks++;
        if (w0 & DESC_IRQ) {
            s->out[CH_STAT] |= ST_BLOCK;
        }
        trace_hpn_scanpipe_block(s->st_blocks, w0);
        if (s->cap) {
            fflush(s->cap);
        }
    }
    sp_update_irq(s);
}

/* one sensor line period of both blocks */
static void sp_dual_line(HPNeptuneScanPipeState *s)
{
    bool emit = false;

    for (int b = 0; b < SP_NSPC; b++) {
        HPNSpc *p = &s->spc[b];
        bool colour = p->regs[SPC_CTRL] & SPC_COLOUR;
        uint32_t i = p->done++;

        if (b == 0) {
            emit = i >= p->lead && (!colour || (i - p->lead) % 3 == 2);
        }
        if (p->remaining && --p->remaining == 0) {
            p->running = false;
            trace_hpn_scanpipe_spc_end(b, p->done);
        }
    }
    if (!emit || !(s->out[CH_CTRL] & CHC_RUN)) {
        return;
    }
    sp_write_line(s, 0, s->d1, s->out_line, s->bolt_regs);
    sp_write_line(s, 1, s->d2, s->out_line, s->bolt_regs2);
    if (++s->out_line < LINES_PER_BLOCK) {
        return;
    }
    s->out_line = 0;
    s->st_dual++;
    if (s->dq_n + 2 > ARRAY_SIZE(s->dq)) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-scanpipe: two-sided "
                      "scan: %u completions not acknowledged\n", s->dq_n);
    } else {
        s->dq[s->dq_n++] = s->d1[0];
        s->dq[s->dq_n++] = s->d2[0];
    }
    if (!sp_read_desc(s->d2[7], s->d1) || !sp_read_desc(s->d1[7], s->d2)) {
        s->out[CH_CTRL] &= ~CHC_RUN;
        s->out[CH_STAT] |= ST_STOPPED;
        sp_update_irq(s);
        return;
    }
    memcpy(s->out + CH_DESC, s->d1, sizeof(s->d1));
    trace_hpn_scanpipe_desc(s->d2[7], s->d1[0], s->d1[1], s->d1[2],
                            s->d1[3], s->d1[5]);
}

/*
 * Block b starts while the other one runs: if the other has not delivered
 * a line yet and counts the same lines, both feed the ring from now on.
 */
static bool sp_dual_start(HPNeptuneScanPipeState *s, int b)
{
    HPNSpc *p = &s->spc[b], *o = &s->spc[!b];

    if (!s->dual_on || s->dual || !o->running || o->done > o->lead ||
        (o->regs[SPC_LINES] & 0xffff) != (p->regs[SPC_LINES] & 0xffff) ||
        s->out_line != 0 || !(s->out[CH_CTRL] & CHC_RUN)) {
        return false;
    }
    memcpy(s->d1, s->out + CH_DESC, sizeof(s->d1));
    if (!sp_read_desc(s->d1[7], s->d2)) {
        return false;
    }
    p->done = o->done;
    p->remaining = o->remaining;
    sp_latch_bolt(s, 0, s->bolt_regs);
    sp_latch_bolt(s, 1, s->bolt_regs2);
    s->dual = true;
    if (s->active != 0) {
        s->active = 0;
    }
    trace_hpn_scanpipe_dual(s->d1[7] ? s->d2[0] : 0, p->remaining);
    return true;
}

/* one sensor line of the active block is due */
static void sp_sensor_line(HPNeptuneScanPipeState *s)
{
    HPNSpc *p = &s->spc[s->active];
    bool colour = p->regs[SPC_CTRL] & SPC_COLOUR;
    uint32_t i = p->done++;

    p->remaining--;
    if (i >= p->lead && (!colour || (i - p->lead) % 3 == 2)) {
        sp_emit_line(s);
    }
    if (p->remaining == 0) {
        p->running = false;
        trace_hpn_scanpipe_spc_end(s->active, p->done);
    }
}

static void sp_timer(void *opaque)
{
    HPNeptuneScanPipeState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    while ((sp_feeding(s) || s->dq_n) && s->next_line <= now) {
        if (s->dq_n) {
            sp_dual_drain(s);
        }
        if (sp_feeding(s)) {
            if (s->dual) {
                sp_dual_line(s);
            } else {
                sp_sensor_line(s);
            }
        }
        s->next_line += sp_period_ns(s);
    }
    if (s->dual && !s->spc[0].running && !s->spc[1].running) {
        s->dual = false;
    }
    sp_schedule(s);
}

static void sp_spc_start(HPNeptuneScanPipeState *s, int b)
{
    HPNSpc *p = &s->spc[b];
    uint32_t n = p->regs[SPC_LINES] & 0xffff;
    bool colour = p->regs[SPC_CTRL] & SPC_COLOUR;
    uint32_t out_lines = colour ? n / 24 * 8 : n / 8 * 8;

    p->done = 0;
    p->remaining = n;
    p->lead = n - out_lines * (colour ? 3 : 1);
    p->running = n != 0;
    s->st_starts++;
    if (s->cap) {
        /*
         * One header line per pixel-control start; then per output line an
         * 8-byte tag ("L", the output channel's control bits 7:0 (mono,
         * 8-bit), 0, 0, the row under the sensor in um from
         * the glass origin, big-endian s32, -1 off the flatbed) and the
         * bytes DMA'd to the firmware: plane 0 (mono) or planes 0, 1, 2
         * (colour), each `stride` bytes. The
         * output channel's format is read at the first line, so the
         * header gives the pixel-control view and the trace the rest.
         */
        fprintf(s->cap, "\nHPNSCAN start %u spc%d lines %u colour %d width %u "
                "out-ctrl 0x%x stride %u fb %" PRId64 "\n", s->st_starts, b, n,
                colour, p->regs[SPC_WIDTH] & 0xffff, s->out[CH_CTRL],
                s->out[CH_DESC + 5] * 4,
                s->mech ? object_property_get_int(s->mech, "fb-position",
                                                  NULL) : -1);
        fflush(s->cap);
    }
    trace_hpn_scanpipe_spc_start(b, n, colour, p->regs[SPC_PERIOD],
                                 p->regs[SPC_WIDTH] & 0xffff);
    if (p->running && sp_dual_start(s, b)) {
        return;
    }
    if (p->running) {
        /* one sensor at a time feeds the pipe (I) */
        if (s->active >= 0 && s->active != b && s->spc[s->active].running) {
            qemu_log_mask(LOG_UNIMP, "hp-neptune-scanpipe: spc%d started "
                          "while spc%d runs; spc%d takes the pipe\n", b,
                          s->active, b);
        }
        s->active = b;
        sp_latch_bolt(s, b, s->bolt_regs);
        s->out_line = 0;
        s->next_line = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                       sp_period_ns(s);
        sp_schedule(s);
    }
}

/* ---------------------------------------------------------------------- */
/* MMIO                                                                   */
/* ---------------------------------------------------------------------- */

static uint64_t sp_spc_read(void *opaque, hwaddr addr, unsigned size)
{
    HPNeptuneScanPipeState *s = opaque;
    int b = addr >> 8;
    HPNSpc *p = &s->spc[b];
    unsigned w = (addr & 0xff) >> 2;
    uint32_t v;

    switch (w) {
    case SPC_CTRL:
        v = (p->regs[w] & ~SPC_RUN) | (p->running ? SPC_RUN : 0);
        break;
    case SPC_CMD:
    case SPC_ICLR:
        v = 0;
        break;
    case SPC_LINES:
        v = p->running ? p->remaining : p->regs[w];
        break;
    default:
        v = p->regs[w];
        break;
    }
    trace_hpn_scanpipe_read("spc", b, addr & 0xff, v);
    return v;
}

static void sp_spc_write(void *opaque, hwaddr addr, uint64_t val,
                         unsigned size)
{
    HPNeptuneScanPipeState *s = opaque;
    int b = addr >> 8;
    HPNSpc *p = &s->spc[b];
    unsigned w = (addr & 0xff) >> 2;
    uint32_t v = val;

    trace_hpn_scanpipe_write("spc", b, addr & 0xff, v);
    switch (w) {
    case SPC_CTRL:
        p->regs[w] = v & ~SPC_RUN;
        break;
    case SPC_CMD:
        trace_hpn_scanpipe_spc_cmd(b, v, p->running, p->remaining);
        if (v & (CMD_RESET | CMD_CLR | CMD_STOP)) {
            sp_spc_stop(s, b);
            if (v & (CMD_RESET | CMD_CLR)) {
                p->regs[SPC_ISTAT] = 0;
            }
        }
        if (v & CMD_START) {
            sp_spc_start(s, b);
        }
        break;
    case SPC_LINES:
        p->regs[w] = v;
        if (!p->running) {
            p->remaining = 0;
        }
        break;
    case SPC_ICLR:
        p->regs[SPC_ISTAT] &= ~v;
        break;
    case SPC_ISTAT:
        break;
    default:
        p->regs[w] = v;
        break;
    }
    sp_update_irq(s);
}

static const MemoryRegionOps sp_spc_ops = {
    .read = sp_spc_read,
    .write = sp_spc_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static uint32_t *sp_chan(HPNeptuneScanPipeState *s, int ch)
{
    return ch == 0 ? s->in : ch == 1 ? s->coef : s->out;
}

static const char *const sp_chan_name[3] = { "in", "coef", "out" };

static uint64_t sp_ch_read(HPNeptuneScanPipeState *s, int ch, hwaddr addr)
{
    uint32_t *r = sp_chan(s, ch);
    unsigned w = addr >> 2;
    uint32_t v = (ch != 1 && w == CH_IACK) ? 0 : r[w];

    trace_hpn_scanpipe_read(sp_chan_name[ch], 0, addr, v);
    return v;
}

static void sp_ch_write(HPNeptuneScanPipeState *s, int ch, hwaddr addr,
                        uint32_t v)
{
    uint32_t *r = sp_chan(s, ch);
    unsigned w = addr >> 2;

    trace_hpn_scanpipe_write(sp_chan_name[ch], 0, addr, v);
    if (ch == 1) {
        r[w] = v;
        return;
    }
    switch (w) {
    case CH_STAT:
        break;
    case CH_IACK:
        r[CH_STAT] &= ~v;
        break;
    case CH_CTRL:
        if (ch == 2 && (v & CHC_RUN) && !(r[w] & CHC_RUN)) {
            s->out_line = 0;
        }
        r[w] = v;
        break;
    default:
        r[w] = v;
        break;
    }
    sp_update_irq(s);
}

#define SP_CH_OPS(n, ch)                                                    \
static uint64_t sp_##n##_read(void *o, hwaddr a, unsigned sz)              \
{                                                                           \
    return sp_ch_read(o, ch, a);                                            \
}                                                                           \
static void sp_##n##_write(void *o, hwaddr a, uint64_t v, unsigned sz)     \
{                                                                           \
    sp_ch_write(o, ch, a, v);                                               \
}                                                                           \
static const MemoryRegionOps sp_##n##_ops = {                               \
    .read = sp_##n##_read,                                                  \
    .write = sp_##n##_write,                                                \
    .endianness = DEVICE_BIG_ENDIAN,                                     \
    .valid = { .min_access_size = 4, .max_access_size = 4 },                \
};

SP_CH_OPS(in, 0)
SP_CH_OPS(coef, 1)
SP_CH_OPS(out, 2)

/* CSC pipe LUT RAM and matrix: plain storage, read as written*/
static uint64_t sp_lut_read(void *o, hwaddr a, unsigned sz)
{
    HPNeptuneScanPipeState *s = o;

    return s->lut[0][a >> 2];
}

static void sp_lut_write(void *o, hwaddr a, uint64_t v, unsigned sz)
{
    HPNeptuneScanPipeState *s = o;

    s->lut[0][a >> 2] = v;
}

static uint64_t sp_lut2_read(void *o, hwaddr a, unsigned sz)
{
    HPNeptuneScanPipeState *s = o;

    return s->lut[1][a >> 2];
}

static void sp_lut2_write(void *o, hwaddr a, uint64_t v, unsigned sz)
{
    HPNeptuneScanPipeState *s = o;

    s->lut[1][a >> 2] = v;
}

static uint64_t sp_csc_read(void *o, hwaddr a, unsigned sz)
{
    HPNeptuneScanPipeState *s = o;

    return s->csc[a >> 2];
}

static void sp_csc_write(void *o, hwaddr a, uint64_t v, unsigned sz)
{
    HPNeptuneScanPipeState *s = o;

    trace_hpn_scanpipe_write("csc", 0, a, v);
    s->csc[a >> 2] = v;
}

#define SP_STORE_OPS(n)                                                     \
static const MemoryRegionOps sp_##n##_ops = {                               \
    .read = sp_##n##_read,                                                  \
    .write = sp_##n##_write,                                                \
    .endianness = DEVICE_BIG_ENDIAN,                                        \
    .valid = { .min_access_size = 4, .max_access_size = 4 },                \
};

SP_STORE_OPS(lut)
SP_STORE_OPS(lut2)
SP_STORE_OPS(csc)

/* ---------------------------------------------------------------------- */
/* QOM, reset, migration                                                  */
/* ---------------------------------------------------------------------- */

static void sp_init(Object *obj)
{
    HPNeptuneScanPipeState *s = HP_NEPTUNE_SCANPIPE(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->spc_mem, obj, &sp_spc_ops, s,
                          "hp-neptune-scanpipe.spc", HPN_SCANPIPE_SPC_SIZE);
    memory_region_init_io(&s->in_mem, obj, &sp_in_ops, s,
                          "hp-neptune-scanpipe.in", HPN_SCANPIPE_CH_SIZE);
    memory_region_init_io(&s->coef_mem, obj, &sp_coef_ops, s,
                          "hp-neptune-scanpipe.coef", HPN_SCANPIPE_CH_SIZE);
    memory_region_init_io(&s->out_mem, obj, &sp_out_ops, s,
                          "hp-neptune-scanpipe.out", HPN_SCANPIPE_CH_SIZE);
    sysbus_init_mmio(sbd, &s->spc_mem);
    sysbus_init_mmio(sbd, &s->in_mem);
    sysbus_init_mmio(sbd, &s->coef_mem);
    sysbus_init_mmio(sbd, &s->out_mem);
    memory_region_init_io(&s->lut_mem[0], obj, &sp_lut_ops, s,
                          "hp-neptune-scanpipe.lut-in", SP_LUT_SIZE);
    memory_region_init_io(&s->csc_mem, obj, &sp_csc_ops, s,
                          "hp-neptune-scanpipe.csc", SP_CSC_SIZE);
    memory_region_init_io(&s->lut_mem[1], obj, &sp_lut2_ops, s,
                          "hp-neptune-scanpipe.lut-out", SP_LUT_SIZE);
    sysbus_init_mmio(sbd, &s->lut_mem[0]);  /* 4 */
    sysbus_init_mmio(sbd, &s->csc_mem);     /* 5 */
    sysbus_init_mmio(sbd, &s->lut_mem[1]);  /* 6 */
    for (int i = 0; i < 3; i++) {
        sysbus_init_irq(sbd, &s->irq[i]);
    }
    object_property_add_link(obj, "bolt", "hp-neptune-bolt", &s->bolt[0],
                             object_property_allow_set_link,
                             OBJ_PROP_LINK_STRONG);
    object_property_add_link(obj, "bolt2", "hp-neptune-bolt", &s->bolt[1],
                             object_property_allow_set_link,
                             OBJ_PROP_LINK_STRONG);
    object_property_add_link(obj, "scanmotor", "hp-neptune-scanmotor",
                             &s->mech, object_property_allow_set_link,
                             OBJ_PROP_LINK_STRONG);
    object_property_add_uint32_ptr(obj, "stat-lines", &s->st_lines,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-blocks", &s->st_blocks,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-irqs", &s->st_irqs,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-starts", &s->st_starts,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-prnu-lines", &s->st_prnu,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-csc-lines", &s->st_csc,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "stat-dual-pairs", &s->st_dual,
                                   OBJ_PROP_FLAG_READ);
    s->sheet[0].index = s->sheet[1].index = -1;
    object_property_add_str(obj, "glass-original", sp_get_glass,
                            sp_set_glass);
    object_property_add_str(obj, "adf-dir", sp_get_adf_dir, sp_set_adf_dir);
    object_property_add_uint32_ptr(obj, "stat-sheet-loads",
                                   &s->st_sheet_loads, OBJ_PROP_FLAG_READ);
}

/* binary PPM (P6, RGB) or PGM (P5, grey), maxval 255 */
static bool sp_pnm_int(const char **p, const char *end, uint32_t *v)
{
    while (*p < end && (g_ascii_isspace(**p) || **p == '#')) {
        if (**p == '#') {
            while (*p < end && **p != '\n') {
                (*p)++;
            }
        } else {
            (*p)++;
        }
    }
    if (*p >= end || !g_ascii_isdigit(**p)) {
        return false;
    }
    *v = 0;
    while (*p < end && g_ascii_isdigit(**p) && *v < 1000000) {
        *v = *v * 10 + (**p - '0');
        (*p)++;
    }
    return true;
}

static bool sp_read_pnm(const char *path, uint8_t **img, uint32_t *img_w,
                        uint32_t *img_h, Error **errp)
{
    g_autofree char *buf = NULL;
    gsize len;
    const char *p, *end;
    uint32_t w, h, maxv;
    bool rgb;
    size_t n;
    uint8_t *out;

    if (!g_file_get_contents(path, &buf, &len, NULL) || len < 3 ||
        buf[0] != 'P' || (buf[1] != '6' && buf[1] != '5')) {
        error_setg(errp, "hp-neptune-scanpipe: %s is not a binary PPM/PGM",
                   path);
        return false;
    }
    rgb = buf[1] == '6';
    p = buf + 2;
    end = buf + len;
    if (!sp_pnm_int(&p, end, &w) || !sp_pnm_int(&p, end, &h) ||
        !sp_pnm_int(&p, end, &maxv) || maxv != 255 || !w || !h ||
        w > 20000 || h > 30000 || p >= end) {
        error_setg(errp, "hp-neptune-scanpipe: bad PNM header in %s", path);
        return false;
    }
    p++;                                /* one whitespace byte */
    n = (size_t)w * h;
    if ((size_t)(end - p) < n * (rgb ? 3 : 1)) {
        error_setg(errp, "hp-neptune-scanpipe: %s is truncated", path);
        return false;
    }
    out = g_malloc(n * 3);
    for (size_t i = 0; i < n; i++) {
        for (int c = 0; c < 3; c++) {
            out[3 * i + c] = (uint8_t)p[rgb ? 3 * i + c : i];
        }
    }
    g_free(*img);
    *img = out;
    *img_w = w;
    *img_h = h;
    return true;
}

/* the original on the glass; a file that cannot be read leaves it alone */
static bool sp_load_pnm(HPNeptuneScanPipeState *s, const char *path,
                        Error **errp)
{
    return sp_read_pnm(path, &s->img, &s->img_w, &s->img_h, errp);
}

static char *sp_get_glass(Object *obj, Error **errp)
{
    HPNeptuneScanPipeState *s = HP_NEPTUNE_SCANPIPE(obj);

    return g_strdup(s->glass_path ? s->glass_path :
                    s->original ? s->original : "");
}

static void sp_set_glass(Object *obj, const char *value, Error **errp)
{
    HPNeptuneScanPipeState *s = HP_NEPTUNE_SCANPIPE(obj);

    if (!*value) {
        g_free(s->img);
        s->img = NULL;
        s->img_w = s->img_h = 0;
    } else if (!sp_load_pnm(s, value, errp)) {
        return;
    }
    g_free(s->glass_path);
    s->glass_path = g_strdup(value);
}

static char *sp_get_adf_dir(Object *obj, Error **errp)
{
    HPNeptuneScanPipeState *s = HP_NEPTUNE_SCANPIPE(obj);

    return g_strdup(s->adf_dir ? s->adf_dir : "");
}

static void sp_set_adf_dir(Object *obj, const char *value, Error **errp)
{
    HPNeptuneScanPipeState *s = HP_NEPTUNE_SCANPIPE(obj);

    if (*value && !g_file_test(value, G_FILE_TEST_IS_DIR)) {
        error_setg(errp, "hp-neptune-scanpipe: adf-dir %s is not a directory",
                   value);
        return;
    }
    g_free(s->adf_dir);
    s->adf_dir = g_strdup(value);
    for (int i = 0; i < 2; i++) {
        g_free(s->sheet[i].img);
        s->sheet[i].img = NULL;
        s->sheet[i].w = s->sheet[i].h = 0;
        s->sheet[i].index = -1;
    }
}

static void sp_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneScanPipeState *s = HP_NEPTUNE_SCANPIPE(dev);

    if (!s->clock_hz) {
        error_setg(errp, "hp-neptune-scanpipe: clock-hz must not be 0");
        return;
    }
    if (s->original_back && *s->original_back) {
        /* load the back through the same reader, then move it aside */
        uint8_t *front = s->img;

        s->img = NULL;
        if (!sp_load_pnm(s, s->original_back, errp)) {
            s->img = front;
            return;
        }
        s->bimg = s->img;
        s->bimg_w = s->img_w;
        s->bimg_h = s->img_h;
        s->img = front;
        s->img_w = s->img_h = 0;
    }
    if (s->original && *s->original && !sp_load_pnm(s, s->original, errp)) {
        return;
    }
    if (!s->img_dpi) {
        error_setg(errp, "hp-neptune-scanpipe: original-dpi must not be 0");
        return;
    }
    if (s->capture && *s->capture) {
        s->cap = fopen(s->capture, "wb");
        if (!s->cap) {
            error_setg_errno(errp, errno, "hp-neptune-scanpipe: capture %s",
                             s->capture);
            return;
        }
    }
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sp_timer, s);
}

static void sp_reset(DeviceState *dev)
{
    HPNeptuneScanPipeState *s = HP_NEPTUNE_SCANPIPE(dev);

    timer_del(s->timer);
    memset(s->spc, 0, sizeof(s->spc));
    memset(s->in, 0, sizeof(s->in));
    memset(s->coef, 0, sizeof(s->coef));
    memset(s->out, 0, sizeof(s->out));
    memset(s->bolt_regs, 0, sizeof(s->bolt_regs));
    memset(s->bolt_regs2, 0, sizeof(s->bolt_regs2));
    s->dual = false;
    s->dq_n = 0;
    s->st_dual = 0;
    s->out_line = 0;
    s->active = -1;
    s->next_line = 0;
    s->st_lines = s->st_blocks = s->st_irqs = s->st_starts = 0;
    s->st_prnu = 0;
    s->st_csc = 0;
    memset(s->lut, 0, sizeof(s->lut));
    memset(s->csc, 0, sizeof(s->csc));
    for (int i = 0; i < 3; i++) {
        s->irq_level[i] = false;
        qemu_set_irq(s->irq[i], 0);
    }
}

static const VMStateDescription vmstate_hpn_spc = {
    .name = "hp-neptune-scanpipe-spc",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, HPNSpc, SP_WORDS),
        VMSTATE_BOOL(running, HPNSpc),
        VMSTATE_UINT32(remaining, HPNSpc),
        VMSTATE_UINT32(lead, HPNSpc),
        VMSTATE_UINT32(done, HPNSpc),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn_scanpipe = {
    .name = TYPE_HP_NEPTUNE_SCANPIPE,
    .version_id = 4,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT_ARRAY(spc, HPNeptuneScanPipeState, SP_NSPC, 1,
                             vmstate_hpn_spc, HPNSpc),
        VMSTATE_UINT32_ARRAY(in, HPNeptuneScanPipeState, SP_WORDS),
        VMSTATE_UINT32_ARRAY(coef, HPNeptuneScanPipeState, SP_WORDS),
        VMSTATE_UINT32_ARRAY(out, HPNeptuneScanPipeState, SP_WORDS),
        VMSTATE_UINT32(out_line, HPNeptuneScanPipeState),
        VMSTATE_INT32(active, HPNeptuneScanPipeState),
        VMSTATE_INT64(next_line, HPNeptuneScanPipeState),
        VMSTATE_UINT16_ARRAY(bolt_regs, HPNeptuneScanPipeState, BOLT_REGS),
        VMSTATE_BOOL_ARRAY(irq_level, HPNeptuneScanPipeState, 3),
        VMSTATE_UINT32(st_lines, HPNeptuneScanPipeState),
        VMSTATE_UINT32(st_blocks, HPNeptuneScanPipeState),
        VMSTATE_UINT32(st_irqs, HPNeptuneScanPipeState),
        VMSTATE_UINT32(st_starts, HPNeptuneScanPipeState),
        VMSTATE_TIMER_PTR(timer, HPNeptuneScanPipeState),
        VMSTATE_UINT32_V(st_prnu, HPNeptuneScanPipeState, 2),
        VMSTATE_UINT32_2DARRAY_V(lut, HPNeptuneScanPipeState, 2,
                                 SP_LUT_WORDS, 3),
        VMSTATE_UINT32_ARRAY_V(csc, HPNeptuneScanPipeState, SP_CSC_WORDS, 3),
        VMSTATE_UINT32_V(st_csc, HPNeptuneScanPipeState, 3),
        VMSTATE_BOOL_V(dual, HPNeptuneScanPipeState, 4),
        VMSTATE_UINT32_ARRAY_V(d1, HPNeptuneScanPipeState, 8, 4),
        VMSTATE_UINT32_ARRAY_V(d2, HPNeptuneScanPipeState, 8, 4),
        VMSTATE_UINT32_ARRAY_V(dq, HPNeptuneScanPipeState, 8, 4),
        VMSTATE_UINT32_V(dq_n, HPNeptuneScanPipeState, 4),
        VMSTATE_UINT16_ARRAY_V(bolt_regs2, HPNeptuneScanPipeState, BOLT_REGS,
                               4),
        VMSTATE_UINT32_V(st_dual, HPNeptuneScanPipeState, 4),
        VMSTATE_END_OF_LIST()
    }
};

static const Property hpn_scanpipe_props[] = {
    DEFINE_PROP_UINT32("clock-hz", HPNeptuneScanPipeState, clock_hz,
                       SP_CLOCK_HZ),
    DEFINE_PROP_UINT32("dark", HPNeptuneScanPipeState, dark, 0x2000),
    DEFINE_PROP_UINT32("white", HPNeptuneScanPipeState, white, 0xb000),
    DEFINE_PROP_UINT32("offset-step", HPNeptuneScanPipeState, offset_step,
                       0x80),
    DEFINE_PROP_STRING("original", HPNeptuneScanPipeState, original),
    DEFINE_PROP_STRING("original-back", HPNeptuneScanPipeState,
                       original_back),
    DEFINE_PROP_STRING("capture", HPNeptuneScanPipeState, capture),
    DEFINE_PROP_UINT32("original-dpi", HPNeptuneScanPipeState, img_dpi, 300),
    DEFINE_PROP_UINT32("glass-origin", HPNeptuneScanPipeState, glass_origin,
                       SP_GLASS_ORIGIN),
    DEFINE_PROP_UINT32("x-dpi", HPNeptuneScanPipeState, xdpi, 0),
    DEFINE_PROP_BOOL("prnu", HPNeptuneScanPipeState, prnu, true),
    DEFINE_PROP_BOOL("csc", HPNeptuneScanPipeState, csc_on, true),
    DEFINE_PROP_BOOL("original-linear", HPNeptuneScanPipeState, orig_linear,
                     false),
    DEFINE_PROP_BOOL("legacy-x", HPNeptuneScanPipeState, legacy_x, false),
    DEFINE_PROP_UINT32("glass-left-um", HPNeptuneScanPipeState, glass_left_um,
                       4800),
    DEFINE_PROP_UINT32("adf-centre-um", HPNeptuneScanPipeState, adf_centre_um,
                       113072),
    DEFINE_PROP_UINT32("seg-pixels", HPNeptuneScanPipeState, seg_pixels, 880),
    DEFINE_PROP_UINT32("seg-dummy", HPNeptuneScanPipeState, seg_dummy, 75),
    DEFINE_PROP_UINT32("black-refl", HPNeptuneScanPipeState, black_refl, 0),
    DEFINE_PROP_BOOL("dual", HPNeptuneScanPipeState, dual_on, true),
};

static void hpn_scanpipe_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = sp_realize;
    dc->vmsd = &vmstate_hpn_scanpipe;
    device_class_set_legacy_reset(dc, sp_reset);
    device_class_set_props(dc, hpn_scanpipe_props);
    dc->desc = "HP neptune scanner pixel control, scan pipe DMA and CIS";
    dc->user_creatable = false;
}

static const TypeInfo hpn_scanpipe_info = {
    .name = TYPE_HP_NEPTUNE_SCANPIPE,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneScanPipeState),
    .instance_init = sp_init,
    .class_init = hpn_scanpipe_class_init,
};

static void hpn_scanpipe_register_types(void)
{
    type_register_static(&hpn_scanpipe_info);
}

type_init(hpn_scanpipe_register_types)
