/*
 * HP "neptune" SoC (Color LaserJet MFP M477) print-video path after
 * compression: the video top level at 0xE0500000 (BSP device 0x4d, IRQ
 * source 0x44 = controller line 19 on board 0xf), the 8 video channels at
 * 0xE0A00000 + n*0x1000 (laser serialisers with descriptor DMA; two per
 * colour on the M477) and the decompress front end the TDMP programs drive
 * per band: DataDMA 0xE1810000, GrafitD 0xE1800000, DeltaD 0xE1988000,
 * SCU 0xE1000000, BM + OpalDMA0-3 0xE1A00000 and the CSC tables at
 * 0xE4100000.
 *
 * Seen at run time (showpage, 2 columns of 0xa40/0x9c0 px): BMPack low
 *   nibble = colour index k (0..3, TDMP channels 2/1/0/3), OpalDMA k
 *   PrevDesc = the ring that video channels 2k and 2k+1 read, OpalDMA
 *   BytesPerLine 0x780 per column, video BytesPerLine 0xf00, PixelsPerLine
 *   0x1400: 6 bits per pixel.
 *
 * Model (V = seen in code or at run time, I = inferred):
 *   - /TOP: a channel whose setup ends with Control bits 23:22 set (V
 *     value 0xc00000; meaning I), or bit 24 (V),
 *     and TOP enabled raises its own /TOP
 *     `top-delay-ns` later if it is in `top-mask` (I: on the printer the
 *     engine asserts /TOP when the sheet reaches the drum after print
 *     command 0x6000). With `engine-top=on` armed channels wait
 *     instead for the engine's /TOP, which the timed engine bridge of
 *     hp-neptune-uart schedules for the peer (hpn_video_engine_top); all
 *     armed channels get it at once; with none armed it is held until
 *     the first channel arms (then fires top-delay-ns later). This is
 *     needed for the page to complete: the sheet-picked report (status 4
 *     bit s, after 0x6000)
 *     fails
 *     when a channel is already past armed (V), and the page then ends in
 *     "Print failure" (PJL 30017, V at run time); the engine's /TOP comes
 *     after the pick on the printer (I).
 *   - Bands: a DataDMAControl write with bit 0 moves the one descriptor at
 *     DataDMADesc (16 bytes: +0 address, +4 byte count, +8 next, V at run
 *     time: one chain per column, one descriptor per 64-row band, the
 *     lengths of hp-neptune-grafit's strips) and loads the next pointer
 *     into DataDMADesc, or 2 at the end of the chain (V).
 *     The bytes are decoded as QGF1 (the QEMU-private lossless
 *     format of hp-neptune-grafit, standing in for HP's Grafit bitstream,
 *     which is not known): three 8-bit RGB planes per strip (V: the band buffers before compression are RGB, white 0xff). RGB ->
 *     CMYK happens here, in the CSC block, per band at print time (the
 *     renderer converts CMYK input to RGB in software). The band is
 *     converted to colour k = BMPack & 3 through the tables the programs
 *     loaded (V): input shapers +0x1000 +
 *     0x400c + 0x100t; a 17^3 grid (node i = R, outer, j = G, l = B) split
 *     over 8 banks at +0x40000 + 0x4000b, bank = (i&1)<<2 | (j&1)<<1 |
 *     (l&1), 729/648/648/576/648/576/576/512 words, table t at t * size;
 *     in a bank the 8x8x8 core, then 64-word faces (index 16 on l, j, i),
 *     8-word edges and the corner; a word holds C, M, Y, K
 *     from the MSB; 16-step tetrahedral interpolation on inputs moved up
 *     by one from 0xf8; output shapers +0x2000 + 0x400k +
 *     0x100t; table t from CSCPipeConfig bits 2n+1:2n for object tag n
 *     (tags not modelled: tag 0). The result is appended to colour k's
 *     page raster at 8 bits per pixel, clipped to BMClipLeft/Right (V
 *     values; meaning I), below the previous band of the same column;
 *     a strip is placed at its QGF1 start column (strips overlap by 128
 *     px: Grafit +0x10014 / delta COLW[1] are strip 1's start) plus the
 *     clip (I). The raster is contone; Opal (screening, trapping) is not
 *     modelled by default (screen=on below) and the OpalDMA ring writes
 *     are never modelled. With tags=off every pixel is converted as tag 0.
 *   - Object tags: a DeltaDDMAControl write with bit
 *     0 moves the descriptor at DeltaDDMADesc as DataDMA does (V at run
 *     time: each strip's program starts DeltaD right after DataDMA moved
 *     its descriptor, and saves/restores DeltaDDMADesc per channel and
 *     column around the strip, which only makes sense if the unit advances
 *     it, I). The bytes are one delta-row stream (hp-neptune-delta's codec)
 *     of DeltaDConfigCounts rows x bytes (V):
 *     2 bits per pixel, first pixel in bits 7:6 (I: alignment with the RGB
 *     strip of the same band). The strip DataDMA delivered just before is
 *     then converted again, each pixel through the table CSCPipeConfig
 *     gives its tag. Row accounting stays
 *     at the DataDMA write, so the video timing is that of tags=off.
 *   - Colorants: BMPack & 3 is the print
 *     station, in the order the engine images them: 0 = yellow, 1 =
 *     magenta, 2 = cyan, 3 = black (V),
 *     while a CSC word holds C, M, Y, K from the MSB.
 *     With the property the station's raster takes its own colorant (byte
 *     2, 1, 0, 3 for station 0..3; the selection inside the hardware is I)
 *     and the capture's .txt says "colorant Y|M|C|K". Off:
 *     raster k takes byte k, so rasters 0 and 2 hold C
 *     and Y, the reverse of the stations that image them.
 *   - Duplex back sides. For the side a sheet takes first (the
 *     even page, imaged before the switchback) the firmware sends the
 *     band's strips right to left and writes BMPack with bits 7:4 = 0xf
 * (V),
 *     while the Grafit job of every band of that page is
 *     bottom-up:
 *     the engine gets the page turned by 180 degrees, which
 *     the switchback turns upright on paper. The meaning of the four bits
 *     (pixel order reversed inside the strip) is I: nothing else makes the
 *     reversed strip order give a line. The model places strips by their
 *     start column, so by default the capture is not mirrored; the plane's
 *     .txt gets "bm_reverse_bands N mirrored M" (N bands had the bits) on
 *     such pages. `bm-mirror=on` writes those contone planes with each
 *     line's pixels reversed (mirrored 1), i.e. as the engine receives
 *     them; the screened and tag planes are left as they are.
 *   - Strip clips. A band comes in
 *     two strips that overlap, and the BM clip window of each strip
 *     (BMClipLeft/Right) drops the overlap at the seam. Two things decide
 *     which pixels of the strip a clip keeps: (1) on a 300-dpi page
 *     the firmware doubles the clips with the line length (V: a copy's
 *     strips are 1344 wide at columns 0 and 1216 with clips 0..0xa00 and
 *     0x80..0xa80, i.e. 2 x (0..1280, 64..1344): 64 pixels each side of
 *     the seam), so the model halves them when it has seen the doubled
 *     strip height (vmul 2); (2) a strip sent right to left (BMPack bits
 *     7:4 = 0xf, the back of a duplex sheet, see above) is clipped in the
 *     order the BM sends its pixels, so the window [cl, cr) keeps the strip's
 *     pixels [w - cr, w - cl) (V: on every back the firmware gives the
 *     strip at column 0 the clip 0x80..0xa80 and the one at 1216 the clip
 *     0..0xa00, the front's two windows swapped; only the mirrored reading
 *     joins them at the seam, 0..1279 and 1280..2559). Before (off): the
 *     clips were taken in pixel order and at the strip's resolution, so a
 *     back lost its first 128 columns at 300 dpi (64 at 600 dpi) and kept
 *     the seam overlap twice.
 *   - Screening: each band is also put through a
 *     model of the Opal AHT block, with the registers of
 *     hw/misc/hp-neptune-opal.c as the TDMP program left them (V):
 *     Linescreen0Config0 = W << 20 | shift << 10 | H,
 *     Config1 = vertical period << 10 | cell bytes (I from the eight
 *     screens in ROM: W * H = cell and period = H * W / gcd(W, shift) hold
 *     for all); LinescreenEven/Odd = 6-bit pulse widths of the cell at
 *     levels 0, 2, .. 70 / 1, 3, .. 69 (V: the halftone manager's 71-level
 *     pulseWidthData split; the byte of cell position i is bits 8(i & 3) of
 *     word i / 4, V); Position = a 2-bit code per cell position. Cell
 *     position of page pixel (x, y) = (y mod H) * W + (x + shift *
 *     (y div H)) mod W (I: the sign that makes the screen homogeneous
 *     across tile rows). Tone t -> level position 70 t / 255, the two
 *     neighbouring level rows interpolated in sixteenths (I: the hitone
 *     LUT's index is not understood and is not applied, except its low
 *     nibble at index t as the highlight gain 0..15 that brings tone 0 to
 *     no pulse, I). No rounding dither (RoundingSeed), no trapping, edge
 *     or toner-accumulator effects. Output per pixel: bits 5:0 pulse
 *     width, bits 7:6 the position code. The screen tables are shared by
 *     the four TDMP programs and only reloaded on column 0, so a copy per
 *     colour is kept from the strip that loaded them.
 *     Screen phase: the firmware hands the page over in blocks of up to
 *     three bands; the column-0 program of a block's first band begins
 *     with AHTConfig0 = Config0 | bit 31 and a constant RoundingSeed,
 *     those of the other bands restore the RoundingSeed and the three
 *     Linescreen VertState words the band before saved and clear
 *     LinescreenHorizontalState (V).
 *     With `screen-restart` (the
 *     default) the bit-31 write is the reset of the screen's state: the
 *     rows from that strip on count from 0 again (I: with the block
 *     shared by the colours nothing else gives the first strip a defined
 *     state). screen-restart=off keeps the phase running down the whole
 *     page instead. A screen whose vertical period divides the block's
 *     rows is the same in both. The rows of the resets are in the
 *     capture's .txt either way.
 *   - The plane then streams: after plane start the channel finishes its
 *     page block when its colour (the OpalDMA k whose PrevDesc is the
 *     channel's ring) has produced rows and none came for `idle-ns` (I),
 *     raising bit 11 and clearing DMAControl bit 0; the ISR then starts the
 *     next page block.
 *     A plane start cancels a pending /TOP (V: later blocks are re-armed
 *     and started in the same ISR). When the colour has BMImageHeight + 1
 *     rows the page is complete: BMCurrLineCount = BMImageHeight + 1 (all
 *     lines done) and bit 6 is raised too (V: the bit-6
 *     handler compares the two and stops video; raising it earlier
 *     suppresses the next-block start). CurrLine <= ImageHeight there means
 *     the page was cut short: the handler then calls the video callback
 *     +0x16c,
 *     which fails the page with EI
 *     condition 0x82 = "Print failure" (PJL 30017)  (V).
 *   - Capture: with capture-dir set, colour k's raster of page p is written
 *     at page end by the first channel of the colour to finish, as
 *     <dir>/page<p>-ch<k>.raw (8 bits per pixel, 0 = no colorant) plus a
 *     .txt line of "key value" pairs; an outside script makes
 *     PNGs from them.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qemu/bswap.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "qom/object.h"
#include "qapi/visitor.h"
#include "qapi/qapi-builtin-type-infos.h"
#include "trace.h"
#include "hw/misc/hp-neptune-video.h"
#include "hw/misc/hp-neptune-delta.h"
#include "hw/misc/hp-neptune-opal.h"

#define TYPE_HP_NEPTUNE_VIDEO "hp-neptune-video"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneVideoState, HP_NEPTUNE_VIDEO)

#define VTOP_SIZE       0x1000
#define VCH_SIZE        0x1000
#define VNCH            8
#define VNCOL           4
#define VTOP_NREGS      (VTOP_SIZE / 4)
#define VCH_NREGS       (VCH_SIZE / 4)
#define VSMALL_SIZE     0x100
#define VJCSC_SIZE      0x30            /* JpegDCSCK11..Blue, 0xE1854000 */
#define VJCSC_NREGS     (VJCSC_SIZE / 4)
#define VJCTL_SIZE      0x20            /* JpegDControl1..3, 0xE1860000 */
#define VJCTL_NREGS     (VJCTL_SIZE / 4)
#define DDMA_JPEG       0x20            /* JpegDTopControl, DataDMA +0x20 */
#define VSMALL_NREGS    (VSMALL_SIZE / 4)
#define VBM_SIZE        0x1000
#define VBM_NREGS       (VBM_SIZE / 4)
#define VCSC_SIZE       0x60000
#define VCSC_NREGS      (VCSC_SIZE / 4)

/* top level */
#define T_GLOBALIRQ     0x000
#define T_PBDIRQEN      0x050
#define T_PBDIRQ        0x054
#define T_BDMIRQEN      0x110
#define T_BDMIRQ        0x114

/* channel */
#define C_CONTROL       0x000
#define C_LINEPIPE      0x004
#define C_LINES         0x008
#define C_IRQ           0x010
#define C_IRQEN         0x014
#define C_PIXELS        0x01c
#define C_LINECOUNTER   0x06c
#define C_DMADESC       0x108
#define C_DMACTRL       0x10c
#define C_DMABPL        0x11c

#define CTL_ENABLE      (1u << 2)
#define CTL_ARM         (3u << 22)
#define CTL_ARM_FIELD8  (1u << 24)  /* Control 24:21 = 8: Madrid engines*/
#define CTL_ARMED(c)    (((c) & CTL_ARM) == CTL_ARM || ((c) & CTL_ARM_FIELD8))
#define DMA_GO          (1u << 0)
#define DMA_RESET       (1u << 1)
#define DMA_BUSY        (1u << 14)
#define IRQ_TOP         (1u << 4)
#define IRQ_LINECOUNT   (1u << 6)
#define IRQ_PLANE_DONE  (1u << 11)

/* DataDMA */
#define D_DESC          0x008
#define D_CONTROL       0x00c
/* DeltaD */
#define DD_COUNTS       0x004
#define DD_DESC         0x018
#define DD_CONTROL      0x01c
/* Opal AHT (hp-neptune-opal) */
#define AHT_EVEN        0xE4008000u
#define AHT_ODD         0xE400A000u
#define AHT_HITONE      0xE400C000u
#define AHT_POS         0xE400E000u
#define AHT_CFG         0xE400E800u /* Config0/1, FastRest, Seed, LS0Config0-2, Dmap */
#define AHT_RAM_WORDS   0x800
#define AHT_LEVELS      71
#define AHT_CELL_MAX    224         /* 36 rows of it fit the 8 KiB RAM */
#define AHT_RST_MAX     512         /* resets kept per colour and page */
/* BM + OpalDMA */
#define BM_PACK         0x020
#define BM_PACK_REVERSE 0xf0u       /* right-to-left side*/
#define BM_CLIPLEFT     0x028
#define BM_CLIPRIGHT    0x02c
#define BM_IMAGEHEIGHT  0x03c
#define BM_CURRLINE     0x048
#define BM_STRIPHEIGHT  0x040
#define OD_PREVDESC(k)  (0x280 + 0x100 * (k))

#define TREG(s, o)      ((s)->top[(o) >> 2])
#define CREG(s, n, o)   ((s)->ch[n][(o) >> 2])

#define QGF_HDR         16
#define VIN_MAX         (16u << 20)
#define VROWS_MAX       16384
#define VWIDTH_MAX      16384
#define VRGB_WIDTH      8192

enum { VS_IDLE, VS_ARMED, VS_TOPPED, VS_STREAM };
enum { R_DDMA, R_GD, R_DD, R_SCU };

typedef struct VColour {
    uint8_t *pix;               /* rows x stride, 0 = no colorant */
    uint32_t stride, rows, cap_rows;
    uint32_t width;             /* widest row extent written */
    uint32_t ncols, col_w[VNCOL];   /* key: start column << 16 | width */
    uint32_t col_x[VNCOL];          /* UINT32_MAX: placed by start column */
    uint32_t col_rows[VNCOL];
    uint32_t col_clip[VNCOL];       /* BM clip left << 16 | right, 0 = none */
    uint32_t strip_rows;            /* rows of the last strip*/
    uint32_t bands, blank_bands;
    uint32_t rev_bands;         /* bands sent with BMPack bits 7:4 set */
    bool captured;
} VColour;

/* one strip's object tags: rows x w bytes, 4 pixels per byte */
typedef struct VTags {
    const uint8_t *b;
    uint32_t w, rows;
} VTags;

/* a colour's AHT screen, as its TDMP program loaded it */
typedef struct VAht {
    bool valid;
    uint32_t cfg[8];
    uint32_t w, h, shift, cell;
    uint32_t loads, changes;    /* table snapshots, of them differing */
    uint8_t pos[256];
    uint8_t even[AHT_RAM_WORDS * 4], odd[AHT_RAM_WORDS * 4];
    uint32_t hit[AHT_RAM_WORDS];
} VAht;

struct HPNeptuneVideoState {
    SysBusDevice parent_obj;
    MemoryRegion top_io, ch_io, small_io[4], bm_io, csc_io;
    MemoryRegion jcsc_io, jctl_io;  /* JpegD CSC / control*/
    uint32_t jcsc[VJCSC_NREGS];
    uint32_t jctl[VJCTL_NREGS];
    bool jpeg_band;             /* JpegDTopControl bit 0 since GrafitD */
    bool jpeg_cur;              /* ... for the band being decoded */
    qemu_irq irq;
    QEMUTimer *timer[VNCH];
    QEMUTimer *top_timer;       /* engine-top: the engine's /TOP */

    uint32_t top[VTOP_NREGS];
    uint32_t ch[VNCH][VCH_NREGS];
    uint32_t state[VNCH];
    uint32_t planes_done[VNCH];
    uint32_t idle_rows[VNCH];
    uint32_t small[4][VSMALL_NREGS];
    uint32_t bm[VBM_NREGS];
    uint32_t csc[VCSC_NREGS];
    uint32_t pages[VNCOL];      /* pages ended, per colour */
    bool ended[VNCOL];          /* colour's page ended, next band = new page */
    uint32_t vmul[VNCOL];       /* 2: 300-dpi raster printed at 600 */
    int64_t top_at;             /* engine-top: /TOP due (ns), 0 = none */
    uint32_t tops;              /* engine /TOPs delivered */
    bool top_latched;           /* engine /TOP came with no channel armed */

    /* not migrated: the page rasters being built */
    VColour col[VNCOL];
    VColour rgb;                /* capture-rgb: the CSC input, 3 bytes/px */
    bool corners_traced;
    /* not migrated: tags, screening */
    VColour tagc;               /* tags: the tag plane, 1 byte/px */
    VColour scr[VNCOL];         /* screen: pulse width | position << 6 */
    VAht *aht;                  /* [VNCOL] */
    uint32_t aht_writes;        /* hp-neptune-opal's counter at the last band */
    uint32_t aht_resets;        /* its reset counter at the last band */
    uint32_t aht_nrst[VNCOL];   /* strips of the page that began with one */
    uint32_t aht_rst[VNCOL][AHT_RST_MAX];   /* their first rows */
    DeviceState *opal;
    uint8_t *pend_buf;          /* tags: the strip DataDMA delivered last */
    size_t pend_len;
    int pend_k;
    uint32_t pend_row0, pend_x0, pend_cl, pend_cr;
    uint32_t tag_strips, tag_errors;
    bool tags, screen, station_order, screen_restart, bm_mirror;
    bool strip_clip;            /* clips at the strip's scale/order */

    char *capture_dir;
    bool capture_rgb;
    uint32_t top_delay_ns;
    uint32_t top_mask;
    bool engine_top;
    bool linecount_irq;
    uint32_t idle_ns;
};

/* ------------------------------------------------------------ interrupts */

static void hpn_video_update_irq(HPNeptuneVideoState *s)
{
    uint32_t g = TREG(s, T_GLOBALIRQ) & ~0xcffu;

    for (int n = 0; n < VNCH; n++) {
        if (CREG(s, n, C_IRQ) & CREG(s, n, C_IRQEN)) {
            g |= 1u << n;
        }
    }
    if (TREG(s, T_PBDIRQ) & TREG(s, T_PBDIRQEN)) {
        g |= 1u << 10;
    }
    if (TREG(s, T_BDMIRQ) & TREG(s, T_BDMIRQEN)) {
        g |= 1u << 11;
    }
    TREG(s, T_GLOBALIRQ) = g;
    qemu_set_irq(s->irq, (g & 0xcff) != 0);
}

static void hpn_video_raise(HPNeptuneVideoState *s, int n, uint32_t bits)
{
    CREG(s, n, C_IRQ) |= bits;
    trace_hpn_video_irq(n, bits, CREG(s, n, C_IRQ), CREG(s, n, C_IRQEN));
    hpn_video_update_irq(s);
}

/* ------------------------------------------------------------------- CSC */

static uint8_t csc_byte(HPNeptuneVideoState *s, uint32_t off)
{
    return s->csc[off >> 2] >> (24 - 8 * (off & 3));
}

static const uint32_t bank_words[8] = {
    729, 648, 648, 576, 648, 576, 576, 512
};

/* the firmware: word of node (a, b, c) in a bank's 8x8x8 core */
static uint32_t csc_idx3(int a, int b, int c)
{
    return ((c & 15) >> 1) + (a & 14) * 32 + (b & 14) * 4;
}

/*
 * the firmware (V): node (i, j, l) of a 17^3 grid, i = input 0 (R) outer,
 * l = input 2 (B) inner, lives in bank (i&1)<<2 | (j&1)<<1 | (l&1) at the
 * word returned here: the 8x8x8 core first, then the faces at index 16
 * (l, j, i order, 64 words each, the ones the bank has), then the edges
 * (8 words each) and the corner 0x2d8 of bank 0.
 */
static uint32_t csc_bank_word(int i, int j, int l, int *bank)
{
    int b = (l & 1) | (j & 1) << 1 | (i & 1) << 2;
    int u = (l == 16) | (j == 16) << 1 | (i == 16) << 2;
    int v;

    *bank = b;
    switch (b) {
    case 0:
        switch (u) {
        case 0: return csc_idx3(i, j, l);
        case 1: return csc_idx3(0, i, j) + 0x200;
        case 2: return csc_idx3(0, i, l) + 0x240;
        case 3: return csc_idx3(0, 0, i) + 0x2c0;
        case 4: return csc_idx3(0, j, l) + 0x280;
        case 5: return csc_idx3(0, 0, j) + 0x2c8;
        case 6: return csc_idx3(0, 0, l) + 0x2d0;
        default: return 0x2d8;
        }
    case 1:
        v = u >> 1;
        return v == 0 ? csc_idx3(i, j, l) : v == 1 ? csc_idx3(0, i, l) + 0x200 :
               v == 2 ? csc_idx3(0, j, l) + 0x240 : csc_idx3(0, 0, l) + 0x280;
    case 2:
        v = (u & 1) | (u & 4) >> 1;
        return v == 0 ? csc_idx3(i, j, l) : v == 1 ? csc_idx3(0, i, j) + 0x200 :
               v == 2 ? csc_idx3(0, j, l) + 0x240 : csc_idx3(0, 0, j) + 0x280;
    case 3:
        return (u & 4) ? csc_idx3(0, j, l) + 0x200 : csc_idx3(i, j, l);
    case 4:
        v = u & 3;
        return v == 0 ? csc_idx3(i, j, l) : v == 1 ? csc_idx3(0, i, j) + 0x200 :
               v == 2 ? csc_idx3(0, i, l) + 0x240 : csc_idx3(0, 0, i) + 0x280;
    case 5:
        return (u & 2) ? csc_idx3(0, i, l) + 0x200 : csc_idx3(i, j, l);
    case 6:
        return (u & 1) ? csc_idx3(0, i, j) + 0x200 : csc_idx3(i, j, l);
    default:
        return csc_idx3(i, j, l);
    }
}

/* csc[] index of each node of table 0, and its bank (built once) */
static uint32_t csc_node_off[17 * 17 * 17];
static uint8_t csc_node_bank[17 * 17 * 17];

static void csc_build_layout(void)
{
    for (int i = 0; i < 17; i++) {
        for (int j = 0; j < 17; j++) {
            for (int l = 0; l < 17; l++) {
                int n = (i * 17 + j) * 17 + l, b;
                uint32_t w = csc_bank_word(i, j, l, &b);

                csc_node_off[n] = (0x40000 + 0x4000 * b) / 4 + w;
                csc_node_bank[n] = b;
            }
        }
    }
}

/* grid word of node (i, j, l) of table t: bytes C, M, Y, K (MSB first) */
static uint32_t csc_node(HPNeptuneVideoState *s, int t, int i, int j, int l)
{
    int n = (i * 17 + j) * 17 + l;

    return s->csc[csc_node_off[n] + t * bank_words[csc_node_bank[n]]];
}

static bool csc_loaded(HPNeptuneVideoState *s)
{
    for (int i = 0; i < 256; i++) {
        if (s->csc[(0x40000 / 4) + i]) {
            return true;
        }
    }
    return false;
}

/*
 * The table for object tag n: CSCPipeConfig bits 2n+1:2n (V).
 * Without
 * `tags` every pixel is tag 0.
 */
static int csc_table(HPNeptuneVideoState *s, uint32_t tag)
{
    return MIN((s->csc[0x804 / 4] >> (2 * (tag & 3))) & 3, 2);
}

/* station-order: the CSC colorant (0..3 = C, M, Y, K) of print station k */
static int csc_colorant(HPNeptuneVideoState *s, int k)
{
    static const uint8_t station[VNCOL] = { 2, 1, 0, 3 };

    return s->station_order ? station[k & 3] : k;
}

/*
 * RGB -> colorant k of the page (V):
 * input shaper c (+0x1000 + 0x400c + 0x100t) per input, values
 * >= 0xf8 + 1 so that 255 lands on node 16, node = v >> 4, fraction
 * f = v & 15; 16-step tetrahedral interpolation: sample s = 1..16 takes
 * the cube corner whose axis bits are (f_axis >= s), the result is
 * (sum + 8) >> 4; then the output shaper k (+0x2000 + 0x400k + 0x100t).
 */
static uint8_t csc_convert(HPNeptuneVideoState *s, int k, uint32_t tag,
                           uint8_t r, uint8_t g, uint8_t b)
{
    const int t = csc_table(s, tag);
    uint32_t in[3] = { r, g, b }, f[3], n[3], sum = 0;

    for (int c = 0; c < 3; c++) {
        uint32_t v = csc_byte(s, 0x1000 + 0x400 * c + 0x100 * t + in[c]);

        v += v >= 0xf8;
        n[c] = v >> 4;
        f[c] = v & 15;
    }
    /* the corner changes only after a sample that is one of the fractions */
    for (uint32_t st = 1, last; st <= 16; st = last + 1) {
        uint32_t w = csc_node(s, t, n[0] + (f[0] >= st), n[1] + (f[1] >= st),
                              n[2] + (f[2] >= st));

        last = 16;
        for (int c = 0; c < 3; c++) {
            if (f[c] >= st) {
                last = MIN(last, f[c]);
            }
        }
        sum += (last - st + 1) * ((w >> (24 - 8 * k)) & 0xff);
    }
    return csc_byte(s, 0x2000 + 0x400 * k + 0x100 * t + ((sum + 8) >> 4));
}

/* no tables loaded: plain undercolour removal (I) */
static uint8_t naive_convert(int k, uint8_t r, uint8_t g, uint8_t b)
{
    uint8_t c = 255 - r, m = 255 - g, y = 255 - b;
    uint8_t kk = MIN(c, MIN(m, y));

    switch (k) {
    case 0: return c - kk;
    case 1: return m - kk;
    case 2: return y - kk;
    default: return kk;
    }
}

static void csc_trace_corners(HPNeptuneVideoState *s)
{
    for (int c = 0; c < 8; c++) {
        int i = c & 4 ? 16 : 0, j = c & 2 ? 16 : 0, l = c & 1 ? 16 : 0;

        trace_hpn_video_csc_node(i, j, l, csc_node(s, 0, i, j, l));
    }
}

/* -------------------------------------------------------------- the bands */

static void colour_reset(VColour *c)
{
    g_free(c->pix);
    memset(c, 0, sizeof(*c));
}

/*
 * give back a colour's pixels once its page has ended (captured or
 * not). The rows, width and counters stay: the channel tick still compares
 * rows with idle_rows, and the next band of the colour starts a new page with
 * colour_reset anyway. Nothing here is guest-visible (the rasters are not
 * migrated and the guest never reads them). Without this every colour kept
 * its last page, VWIDTH_MAX bytes a row (4 x 128 MiB resident for a Madrid
 * page of 6848 lines), from its first page until the process ended.
 */
static void colour_drop_pixels(VColour *c)
{
    g_clear_pointer(&c->pix, g_free);
    c->cap_rows = 0;
}

static void colour_grow(VColour *c, uint32_t rows)
{
    if (!c->pix && !c->stride) {
        c->stride = VWIDTH_MAX;
    }
    rows = MIN(rows, VROWS_MAX);
    if (rows > c->cap_rows) {
        uint32_t nr = MAX(rows, c->cap_rows * 2);

        nr = MIN(MAX(nr, 256), VROWS_MAX);
        c->pix = g_realloc(c->pix, (size_t)nr * c->stride);
        memset(c->pix + (size_t)c->cap_rows * c->stride, 0,
               (size_t)(nr - c->cap_rows) * c->stride);
        c->cap_rows = nr;
    }
}

/* one QGF1 strip: header fields, or false */
static bool qgf_head(const uint8_t *in, size_t len, size_t pos, uint32_t *w,
                     uint32_t *rows, uint32_t *np, uint32_t *mode,
                     uint32_t *plen)
{
    const uint8_t *h = in + pos;

    if (len < pos + QGF_HDR || memcmp(h, "QGF1", 4)) {
        return false;
    }
    *w = lduw_be_p(h + 4);
    *rows = lduw_be_p(h + 6);
    *np = h[8];
    *mode = h[9];
    *plen = ldl_be_p(h + 12);
    return *w && *rows && *np && *np <= 3 && *mode <= 1 &&
           *plen <= len - pos - QGF_HDR;
}

static bool unpack_row(const uint8_t *in, size_t end, size_t *q, uint8_t *row,
                       uint32_t n)
{
    uint32_t x = 0;

    while (x < n) {
        int8_t c;

        if (*q >= end) {
            return false;
        }
        c = (int8_t)in[(*q)++];
        if (c >= 0) {
            uint32_t k = (uint32_t)c + 1;

            if (x + k > n || *q + k > end) {
                return false;
            }
            memcpy(row + x, in + *q, k);
            *q += k;
            x += k;
        } else if (c != -128) {
            uint32_t k = 1 - c;

            if (x + k > n || *q >= end) {
                return false;
            }
            memset(row + x, in[(*q)++], k);
            x += k;
        }
    }
    return true;
}

/* ----------------------------------------------- screening (Opal AHT) */

static DeviceState *video_opal(HPNeptuneVideoState *s)
{
    if (!s->opal) {
        Object *o = object_resolve_path_type("", TYPE_HP_NEPTUNE_OPAL, NULL);

        s->opal = o ? DEVICE(o) : NULL;
    }
    return s->opal;
}

/*
 * Take colour k's screen for the strip about to run. The four programs
 * share the block and load the tables on column 0 only: when no table word
 * was written since the previous strip (of any colour), the tables in the
 * block may be another colour's and the copy taken at k's last load is
 * used.
 * Returns true when AHTConfig0 bit 31 was written since the previous
 * strip (of any colour): this strip's program reset the block.
 */
static bool aht_latch(HPNeptuneVideoState *s, int k)
{
    DeviceState *op = video_opal(s);
    const uint32_t *cfg, *ev, *od, *hi, *po;
    g_autofree VAht *n = NULL;
    VAht *a;
    uint32_t wr, used, rs;
    bool rst;

    if (!op) {
        return false;
    }
    rs = hpn_opal_aht_resets(op);
    rst = rs != s->aht_resets;
    s->aht_resets = rs;
    if (!s->aht) {
        s->aht = g_new0(VAht, VNCOL);
    }
    a = &s->aht[k];
    cfg = hpn_opal_words(op, AHT_CFG, 8);
    ev = hpn_opal_words(op, AHT_EVEN, AHT_RAM_WORDS);
    od = hpn_opal_words(op, AHT_ODD, AHT_RAM_WORDS);
    hi = hpn_opal_words(op, AHT_HITONE, AHT_RAM_WORDS);
    po = hpn_opal_words(op, AHT_POS, 256);
    if (!cfg || !ev || !od || !hi || !po) {
        return rst;
    }
    wr = hpn_opal_aht_writes(op);
    if (a->loads && wr == s->aht_writes) {
        return rst;
    }
    s->aht_writes = wr;
    n = g_new0(VAht, 1);
    memcpy(n->cfg, cfg, sizeof(n->cfg));
    n->w = cfg[4] >> 20;
    n->shift = (cfg[4] >> 10) & 0x3ff;
    n->h = cfg[4] & 0x3ff;
    n->cell = cfg[5] & 0x3ff;
    n->valid = n->w && n->h && n->w * n->h == n->cell &&
               n->cell <= AHT_CELL_MAX;
    /*
     * A load writes the colour's own rows only (36 and 35 of `cell` bytes,
     * `cell` position codes): what lies behind them in the RAMs is another
     * colour's and is left out (zero).
     */
    used = n->valid ? n->cell : 0;
    for (uint32_t i = 0; i < used * ((AHT_LEVELS + 1) / 2); i++) {
        n->even[i] = ev[i >> 2] >> (8 * (i & 3));
    }
    for (uint32_t i = 0; i < used * (AHT_LEVELS / 2); i++) {
        n->odd[i] = od[i >> 2] >> (8 * (i & 3));
    }
    for (uint32_t i = 0; i < used; i++) {
        n->pos[i] = po[i] & 3;
    }
    memcpy(n->hit, hi, sizeof(n->hit));
    n->loads = a->loads + 1;
    n->changes = a->changes;
    if (a->loads && (a->valid != n->valid ||
                     memcmp(a->cfg + 3, n->cfg + 3, 5 * 4) ||
                     memcmp(a->even, n->even, sizeof(n->even)) ||
                     memcmp(a->odd, n->odd, sizeof(n->odd)) ||
                     memcmp(a->pos, n->pos, sizeof(n->pos)) ||
                     memcmp(a->hit, n->hit, sizeof(n->hit)))) {
        n->changes++;               /* the page's screen is not one screen */
    }
    *a = *n;
    trace_hpn_video_aht(k, a->cfg[4], a->cfg[5], a->cfg[3], a->w, a->h,
                        a->shift, a->cell, a->loads, a->changes);
    return rst;
}

/* rows [row0, row0 + rows) x columns [xa, xb) of colour k through its screen */
static void screen_rows(HPNeptuneVideoState *s, int k, uint32_t row0,
                        uint32_t rows, uint32_t xa, uint32_t xb)
{
    VColour *c = &s->col[k], *o = &s->scr[k];
    const VAht *a = s->aht ? &s->aht[k] : NULL;
    uint8_t lv[256], fr[256], gain[256];
    uint32_t org = 0;

    if (!o->pix) {
        o->stride = c->stride;
    }
    for (uint32_t i = s->screen_restart ? s->aht_nrst[k] : 0; i > 0; i--) {
        if (s->aht_rst[k][i - 1] <= row0) {     /* the strip's reset */
            org = s->aht_rst[k][i - 1];
            break;
        }
    }
    colour_grow(o, row0 + rows);
    xb = MIN(xb, MIN(c->stride, o->stride));
    for (int t = 0; t < 256; t++) {
        uint32_t l16 = (t * (AHT_LEVELS - 1) * 16 + 127) / 255;

        lv[t] = l16 >> 4;
        fr[t] = l16 & 15;
        gain[t] = a ? a->hit[t] & 15 : 15;
    }
    for (uint32_t r = 0; r < rows; r++) {
        uint32_t y = row0 + r, yp = y - org, base, ph;
        const uint8_t *in;
        uint8_t *out;

        if (y >= c->cap_rows || y >= o->cap_rows) {
            break;
        }
        in = c->pix + (size_t)y * c->stride;
        out = o->pix + (size_t)y * o->stride;
        if (!a || !a->valid) {          /* no screen loaded: plain PWM (I) */
            for (uint32_t x = xa; x < xb; x++) {
                out[x] = in[x] >> 2;
            }
            continue;
        }
        base = (yp % a->h) * a->w;
        ph = (uint32_t)(((uint64_t)a->shift * (yp / a->h)) % a->w);
        for (uint32_t x = xa; x < xb; x++) {
            uint32_t i = base + (x + ph) % a->w, t = in[x], l = lv[t];
            uint32_t p0, p1, pw;

            p0 = (l & 1 ? a->odd : a->even)[(l >> 1) * a->cell + i];
            if (fr[t]) {
                p1 = (l & 1 ? a->even : a->odd)[((l + 1) >> 1) * a->cell + i];
                p0 = (p0 * (16 - fr[t]) + p1 * fr[t] + 8) >> 4;
            }
            pw = ((p0 & 0x3f) * gain[t] + 7) / 15;
            out[x] = a->pos[i] << 6 | pw;
        }
    }
    o->rows = MIN(MAX(o->rows, row0 + rows), o->cap_rows);
    o->width = MIN(MAX(o->width, xb), o->stride);
}

/*
 * JpegD colour transform. A colour copy's strips are compressed
 * in the Grafit block's JPEG mode from the planes of /dev/mult3x3_2, which
 * turns R, G, B into (R+G+B)/3, (R-G)/2 + 128, (R+G)/4 - B/2 + 128 (V).
 * For such a page the video's page setup the firmware (compression types
 * 0x1a..0x1f) has the TDMP load the decoder's 3x3 matrix JpegDCSCK11..K33
 * (0xE1854000.., 4096 = 1.0) and offsets JpegDCSCRed/Green/Blue
 * (+0x24..+0x2c, 9-bit signed), sets JpegDControl3 (0xE1860010) = 1 and
 * JpegDTopControl (DataDMA +0x20) bit 0.
 * Every band's program writes
 * JpegDTopControl 1 and then 0 before it starts DataDMA (V),
 * but only once per band row while the row's two columns each run
 * DataDMA (V: m29, taking the flag per DataDMA run left every other
 * column unconverted). So bit 0 marks the page as JPEG until the next
 * GrafitD register write, which a Grafit-compressed (print) band makes
 * and a JPEG band does not (I); its planes go through the matrix before
 * the CSC block when JpegDControl3 is 1 (I: the routing).
 * out = (sum K * plane) >> 12 + offset, clamped (I).
 */
static bool jpegd_csc_on(HPNeptuneVideoState *s)
{
    return s->jpeg_cur && s->jctl[0x10 / 4] == 1;
}

static void jpegd_csc(HPNeptuneVideoState *s, uint8_t *R, uint8_t *G,
                      uint8_t *B)
{
    const int32_t p[3] = { *R, *G, *B };
    uint8_t o[3];

    for (int k = 0; k < 3; k++) {
        int64_t acc = 0;

        for (int j = 0; j < 3; j++) {
            acc += (int64_t)sextract32(s->jcsc[3 * k + j], 0, 16) * p[j];
        }
        acc = (acc >> 12) + sextract32(s->jcsc[9 + k], 0, 9);
        o[k] = acc < 0 ? 0 : acc > 255 ? 255 : acc;
    }
    *R = o[0];
    *G = o[1];
    *B = o[2];
}

/*
 * How many pixels from x on (up to xe) have the colour and the tag of pixel
 * x. Looked at eight at a time: a page is mostly paper and solid ink, and
 * the printer's clock stands still for as long as this takes. tr: the row's
 * tags, four pixels a byte from the left, or NULL; tw: its bytes, tag 0
 * behind them.
 */
static uint32_t same_pixels(const uint8_t *r, const uint8_t *g,
                            const uint8_t *b, const uint8_t *tr, uint32_t tw,
                            uint32_t t, uint32_t x, uint32_t xe)
{
    const uint64_t ones = 0x0101010101010101ull;
    const uint64_t r8 = r[x] * ones, g8 = g[x] * ones, b8 = b[x] * ones;
    uint32_t n = x + 1;

    while (n < xe) {
        uint32_t i = n >> 2;

        if (!(n & 7) && n + 8 <= xe &&
            !((ldq_he_p(r + n) ^ r8) | (ldq_he_p(g + n) ^ g8) |
              (ldq_he_p(b + n) ^ b8)) &&
            (!tr || ((i < tw ? tr[i] : 0) == t * 0x55 &&
                     (i + 1 < tw ? tr[i + 1] : 0) == t * 0x55))) {
            n += 8;
            continue;
        }
        if (r[n] != r[x] || g[n] != g[x] || b[n] != b[x] ||
            (tr && (i < tw ? (tr[i] >> (6 - 2 * (n & 3))) & 3 : 0) != t)) {
            break;
        }
        n++;
    }
    return n - x;
}

/*
 * decode one strip into colour k at (row0, x0), each pixel through the CSC
 * table of its tag (tg NULL: tag 0); returns bytes consumed
 */
static size_t band_strip(HPNeptuneVideoState *s, int k, const uint8_t *in,
                         size_t len, size_t pos, uint32_t row0, uint32_t x0,
                         uint32_t clip_l, uint32_t clip_r, uint32_t *out_w,
                         const VTags *tg)
{
    VColour *c = &s->col[k];
    VColour *tagc = tg && s->capture_dir && k == 0 ? &s->tagc : NULL;
    const int cb = csc_colorant(s, k);
    uint32_t w, rows, np, mode, plen, r, p, x;
    size_t q, end;
    g_autofree uint8_t *rgb = NULL;
    bool tables = csc_loaded(s);
    VColour *rgbc = s->capture_rgb && s->capture_dir && k == 0 ? &s->rgb : NULL;
    uint32_t last_key = 0;
    uint8_t last_v = 0;
    uint32_t seen[256] = { 0 };     /* colours converted already, by hash */
    uint8_t seen_v[256];
    bool jcsc = jpegd_csc_on(s);

    if (!qgf_head(in, len, pos, &w, &rows, &np, &mode, &plen)) {
        return 0;
    }
    q = pos + QGF_HDR;
    end = q + plen;
    rgb = g_malloc0((size_t)w * 3);
    if (clip_r == 0 || clip_r > w) {
        clip_r = w;
    }
    if (clip_l >= clip_r) {
        clip_l = 0;
    }
    *out_w = clip_r - clip_l;
    colour_grow(c, row0 + rows);
    if (rgbc) {
        if (!rgbc->pix) {
            rgbc->stride = VRGB_WIDTH * 3;
        }
        colour_grow(rgbc, row0 + rows);
    }
    if (tagc) {
        if (!tagc->pix) {
            tagc->stride = c->stride;
        }
        colour_grow(tagc, row0 + rows);
    }
    for (r = 0; r < rows; r++) {
        /* one row of a mode 1 stream is four rows of the page */
        const bool again = mode == 1 && (r & 3);

        for (p = 0; p < np && !again; p++) {
            uint8_t *row = rgb + (size_t)p * w;

            if (mode == 0) {
                if (!unpack_row(in, end, &q, row, w)) {
                    return 0;
                }
            } else {
                size_t bw = DIV_ROUND_UP(w, 4);
                size_t base = pos + QGF_HDR +
                              (size_t)p * DIV_ROUND_UP(rows, 4) * bw +
                              (size_t)(r / 4) * bw;

                if (base + bw > end) {
                    return 0;
                }
                for (x = 0; x + 4 <= w; x += 4) {
                    stl_he_p(row + x, in[base + x / 4] * 0x01010101u);
                }
                for (; x < w; x++) {
                    row[x] = in[base + x / 4];
                }
            }
        }
        if (row0 + r >= c->cap_rows) {
            continue;
        }
        if (!rgbc && !jcsc) {
            const uint8_t *Rp = rgb, *Gp = np > 1 ? rgb + w : Rp,
                          *Bp = np > 2 ? rgb + 2 * (size_t)w : Rp;
            const uint8_t *tr = tg && r < tg->rows ?
                                tg->b + (size_t)r * tg->w : NULL;
            uint32_t xe = x0 < c->stride ?
                          MIN(clip_r, c->stride - x0 + clip_l) : clip_l, n;
            const uint8_t *above = again && tr ? tr - tg->w : NULL;
            uint8_t *out = c->pix + (size_t)(row0 + r) * c->stride + x0;
            uint8_t *tout = tagc && row0 + r < tagc->cap_rows ?
                            tagc->pix + (size_t)(row0 + r) * tagc->stride + x0
                            : NULL;

            if (again && xe > clip_l && (!tg || (r >= tg->rows && r - 1 >=
                                                 tg->rows) ||
                                         (tr && !memcmp(tr, above, tg->w)))) {
                memcpy(out, out - c->stride, xe - clip_l);
                if (tout && x0 < tagc->stride) {
                    memcpy(tout, tout - tagc->stride,
                           MIN(xe - clip_l, tagc->stride - x0));
                }
                continue;
            }
            for (x = clip_l; x < xe; x += n) {
                uint32_t t = tr && (x >> 2) < tg->w ?
                             (tr[x >> 2] >> (6 - 2 * (x & 3))) & 3 : 0;
                uint32_t key = 1u << 31 | t << 24 | Rp[x] << 16 |
                               Gp[x] << 8 | Bp[x];

                uint32_t h = (key * 0x9e3779b1u) >> 24;

                if (seen[h] != key) {
                    seen[h] = key;
                    seen_v[h] = tables ?
                                csc_convert(s, cb, t, Rp[x], Gp[x], Bp[x]) :
                                naive_convert(cb, Rp[x], Gp[x], Bp[x]);
                }
                n = same_pixels(Rp, Gp, Bp, tr, tr ? tg->w : 0, t, x, xe);
                memset(out + x - clip_l, seen_v[h], n);
                if (tout && x0 + x - clip_l < tagc->stride) {
                    memset(tout + x - clip_l, t,
                           MIN(n, tagc->stride - (x0 + x - clip_l)));
                }
            }
            continue;
        }
        for (x = clip_l; x < clip_r && x0 + x - clip_l < c->stride; x++) {
            uint8_t R = rgb[x], G = np > 1 ? rgb[w + x] : R,
                    B = np > 2 ? rgb[2 * w + x] : R;

            uint32_t t = 0, key;

            if (jcsc && np == 3) {
                jpegd_csc(s, &R, &G, &B);
            }

            if (tg && r < tg->rows && (x >> 2) < tg->w) {
                t = (tg->b[(size_t)r * tg->w + (x >> 2)] >>
                     (6 - 2 * (x & 3))) & 3;
            }
            key = 1u << 31 | t << 24 | R << 16 | G << 8 | B;
            if (key != last_key) {
                last_key = key;
                last_v = tables ? csc_convert(s, cb, t, R, G, B)
                                : naive_convert(cb, R, G, B);
            }
            c->pix[(size_t)(row0 + r) * c->stride + x0 + x - clip_l] = last_v;
            if (tagc && row0 + r < tagc->cap_rows &&
                x0 + x - clip_l < tagc->stride) {
                tagc->pix[(size_t)(row0 + r) * tagc->stride + x0 + x -
                          clip_l] = t;
            }
            if (rgbc && row0 + r < rgbc->cap_rows &&
                x0 + x - clip_l < VRGB_WIDTH) {
                uint8_t *o = rgbc->pix + (size_t)(row0 + r) * rgbc->stride +
                             3 * (x0 + x - clip_l);
                o[0] = R;
                o[1] = G;
                o[2] = B;
            }
        }
    }
    if (rgbc) {
        rgbc->rows = MIN(MAX(rgbc->rows, row0 + rows), rgbc->cap_rows);
        rgbc->width = MIN(MAX(rgbc->width, 3 * (x0 + *out_w)), rgbc->stride);
    }
    if (tagc) {
        tagc->rows = MIN(MAX(tagc->rows, row0 + rows), tagc->cap_rows);
        tagc->width = MIN(MAX(tagc->width, x0 + *out_w), tagc->stride);
    }
    c->rows = MIN(MAX(c->rows, row0 + rows), c->cap_rows);
    c->width = MIN(MAX(c->width, x0 + *out_w), c->stride);
    if (s->screen) {
        screen_rows(s, k, row0, rows, x0, x0 + *out_w);
    }
    trace_hpn_video_strip(k, row0, x0, w, rows, mode, clip_l, clip_r, tables);
    return ROUND_UP(end, 4) - pos;
}

/*
 * the BM clip window [*cl, *cr) of a strip w pixels wide, in the
 * strip's own pixel order and resolution (see "Strip clips" above)
 */
static void strip_clip(HPNeptuneVideoState *s, int k, uint32_t w,
                       uint32_t *cl, uint32_t *cr)
{
    uint32_t l = *cl, r = *cr, t;

    if (!s->strip_clip) {
        return;
    }
    if (s->vmul[k] == 2) {
        l /= 2;
        r /= 2;
    }
    if (r == 0 || r > w) {
        r = w;
    }
    if (l >= r) {
        l = 0;
    }
    if ((s->bm[BM_PACK / 4] & 0xf0u) == 0xf0u) {
        t = w - l;
        l = w - r;
        r = t;
    }
    *cl = l;
    *cr = r;
}

static void band_run(HPNeptuneVideoState *s)
{
    uint32_t *d = s->small[R_DDMA];
    uint32_t a = d[D_DESC / 4] & ~0xfu;
    int k = s->bm[BM_PACK / 4] & 3;
    VColour *c = &s->col[k];
    g_autofree uint8_t *buf = NULL;
    uint32_t w[4] = { 0, 0, 0, 0 }, sw, rows, np, mode, plen, ow = 0;
    uint32_t ci, xs, key, x0, cl, cr, clip;
    size_t len = 0;
    bool rst = false;

    if (a && dma_memory_read(&address_space_memory, a, w, sizeof(w),
                             MEMTXATTRS_UNSPECIFIED) == MEMTX_OK) {
        for (int i = 0; i < 4; i++) {
            w[i] = be32_to_cpu(w[i]);
        }
    }
    trace_hpn_video_ddma_desc(k, a, w[0], w[1], w[2], w[3]);
    s->jpeg_cur = s->jpeg_band;
    d[D_DESC / 4] = (w[2] & ~0xfu) ? (w[2] & ~0xfu) : 2;
    d[D_CONTROL / 4] &= ~1u;
    if (w[1] && w[1] <= VIN_MAX) {
        buf = g_malloc(w[1]);
        if (dma_memory_read(&address_space_memory, w[0] & 0x3fffffffu, buf,
                            w[1], MEMTXATTRS_UNSPECIFIED) == MEMTX_OK) {
            len = w[1];
        }
    }
    if (s->ended[k] || c->captured) {   /* a new page for this colour */
        s->ended[k] = false;
        s->vmul[k] = 0;
        colour_reset(c);
        colour_reset(&s->scr[k]);
        if (s->aht) {
            s->aht[k].loads = s->aht[k].changes = 0;
        }
        s->aht_nrst[k] = 0;
        if (k == 0) {
            colour_reset(&s->tagc);
            s->tag_strips = s->tag_errors = 0;
        }
    }
    g_clear_pointer(&s->pend_buf, g_free);
    if (s->screen) {
        rst = aht_latch(s, k);
    }
    if (!s->corners_traced && csc_loaded(s)) {
        s->corners_traced = true;
        csc_trace_corners(s);
    }
    c->bands++;
    if (s->bm[BM_PACK / 4] & BM_PACK_REVERSE) {
        c->rev_bands++;
    }
    clip = s->bm[BM_CLIPLEFT / 4] << 16 | (s->bm[BM_CLIPRIGHT / 4] & 0xffff);
    if (!w[0] && w[1]) {
        /*
         * A blank band: descriptor address
         * 0 with the band's full byte count (0x9c000 = 64 rows x 2496 px x 4
         * at 600 dpi; V at run time). With Madrid the BM image height is the
         * whole page (0x1abf for A4) and the white bands below the content
         * come as such descriptors; with Epic the image height ends at the
         * last band with content (0x73f) and they never occur. Meaning I: no
         * data, background. The band's column (by its BM clip) moves down by
         * a strip height of empty rows.
         */
        for (ci = 0; ci < c->ncols && c->col_clip[ci] != clip; ci++) {
        }
        if (ci == c->ncols) {
            if (ci == VNCOL) {
                return;
            }
            c->col_w[ci] = 0;           /* key unknown until a strip comes */
            c->col_x[ci] = UINT32_MAX;
            c->col_rows[ci] = 0;
            c->col_clip[ci] = clip;
            c->ncols++;
        }
        rows = c->strip_rows ? c->strip_rows : 64;
        colour_grow(c, c->col_rows[ci] + rows);
        c->col_rows[ci] += rows;
        c->rows = MIN(MAX(c->rows, c->col_rows[ci]), c->cap_rows);
        c->blank_bands++;
        trace_hpn_video_band(k, a, (uint32_t)len, c->bands, c->rows, c->width);
        return;
    }
    if (!qgf_head(buf, len, 0, &sw, &rows, &np, &mode, &plen)) {
        trace_hpn_video_band(k, a, (uint32_t)len, c->bands, c->rows, c->width);
        return;
    }
    c->strip_rows = rows;
    /*
     * Columns: the strip's start column in the band is in its QGF1 header.
 *
     * Streams without it (start 0 on a later strip) are placed after the
     * previous column, as before.
     */
    /*
     * Doubled raster: the firmware doubles the BM
     * image height, line length, clips and strip height when the page is
     * 300 dpi (V), so the BM counts 600-dpi lines while the strips carry
     * 300-dpi rows. Only the page-end count uses the factor; the raster is
     * kept at the strips' resolution (I: the hardware replicates pixels).
     * The first and last bands have other strip heights, so
     * the factor sticks for the rest of the page once seen.
     */
    if (s->bm[BM_STRIPHEIGHT / 4] == 2 * rows) {
        s->vmul[k] = 2;
    }
    xs = lduw_be_p(buf + 10);
    key = xs << 16 | sw;
    for (ci = 0; ci < c->ncols && c->col_w[ci] != key; ci++) {
    }
    if (ci == c->ncols) {
        /* a column that so far had only blank bands*/
        for (ci = 0; ci < c->ncols &&
             (c->col_w[ci] || c->col_clip[ci] != clip); ci++) {
        }
        if (ci < c->ncols) {
            c->col_w[ci] = key;
            c->col_x[ci] = UINT32_MAX;
        }
    }
    if (ci == c->ncols) {
        if (ci == VNCOL) {
            return;
        }
        c->col_w[ci] = key;
        c->col_x[ci] = (xs || ci == 0) ? UINT32_MAX : c->width;
        c->col_rows[ci] = 0;
        c->col_clip[ci] = clip;
        c->ncols++;
    }
    if (!c->col_clip[ci]) {
        c->col_clip[ci] = clip;
    }
    cl = s->bm[BM_CLIPLEFT / 4];
    cr = s->bm[BM_CLIPRIGHT / 4];
    strip_clip(s, k, sw, &cl, &cr);
    x0 = c->col_x[ci] == UINT32_MAX ? xs + cl : c->col_x[ci];
    if (rst && s->aht_nrst[k] < AHT_RST_MAX) {
        s->aht_rst[k][s->aht_nrst[k]++] = c->col_rows[ci];
    }
    if (band_strip(s, k, buf, len, 0, c->col_rows[ci], x0, cl, cr, &ow,
                   NULL)) {
        if (s->tags) {                  /* converted again at the DeltaD go */
            s->pend_k = k;
            s->pend_row0 = c->col_rows[ci];
            s->pend_x0 = x0;
            s->pend_cl = cl;
            s->pend_cr = cr;
            s->pend_len = len;
            s->pend_buf = g_steal_pointer(&buf);
        }
        c->col_rows[ci] += rows;
    }
    trace_hpn_video_band(k, a, (uint32_t)len, c->bands, c->rows, c->width);
}

/*
 * tags=on, DeltaDDMAControl bit 0: move the descriptor at DeltaDDMADesc,
 * decode its delta-row stream to the strip's tag rows and convert the strip
 * DataDMA delivered just before through the tables of its tags.
 */
static void tag_run(HPNeptuneVideoState *s)
{
    uint32_t *d = s->small[R_DD];
    uint32_t a = d[DD_DESC / 4] & ~0xfu, cc = d[DD_COUNTS / 4];
    uint32_t tw = cc & 0x1ffff, trows = (cc >> 17) & 0x1fff, done = 0, ow;
    uint32_t w[4] = { 0, 0, 0, 0 };
    g_autofree uint8_t *buf = NULL, *tags = NULL;
    VTags tg;
    bool ok = false;

    if (a && dma_memory_read(&address_space_memory, a, w, sizeof(w),
                             MEMTXATTRS_UNSPECIFIED) == MEMTX_OK) {
        for (int i = 0; i < 4; i++) {
            w[i] = be32_to_cpu(w[i]);
        }
    }
    d[DD_DESC / 4] = (w[2] & ~0xfu) ? (w[2] & ~0xfu) : 2;
    d[DD_CONTROL / 4] &= ~1u;
    if (w[1] && w[1] <= VIN_MAX && tw && trows &&
        (uint64_t)tw * trows <= VIN_MAX) {
        buf = g_malloc(w[1]);
        tags = g_malloc0((size_t)tw * trows);
        if (dma_memory_read(&address_space_memory, w[0] & 0x3fffffffu, buf,
                            w[1], MEMTXATTRS_UNSPECIFIED) == MEMTX_OK) {
            ok = hpn_delta_unpack(buf, w[1], tags, tw, trows, &done);
        }
    }
    s->tag_strips++;
    s->tag_errors += !ok;
    trace_hpn_video_dd_desc(s->pend_buf ? s->pend_k : -1, a, w[0], w[1],
                            w[2], tw, trows, done, ok);
    if (s->pend_buf) {                  /* rows not decoded stay tag 0 */
        tg = (VTags){ .b = tags, .w = tw, .rows = tags ? done : 0 };
        band_strip(s, s->pend_k, s->pend_buf, s->pend_len, 0, s->pend_row0,
                   s->pend_x0, s->pend_cl, s->pend_cr, &ow, &tg);
        g_clear_pointer(&s->pend_buf, g_free);
    }
}

/* ---------------------------------------------------------------- capture */

uint32_t hpn_video_pages_done(Object *obj)
{
    HPNeptuneVideoState *s = HP_NEPTUNE_VIDEO(obj);
    uint32_t n = s->pages[0];

    for (int k = 1; k < VNCOL; k++) {
        n = MIN(n, s->pages[k]);
    }
    return n;
}

/*
 * Colour k's page has ended. When it was the last colour of that page the
 * page is complete, and page<n>-end.txt says so: a page without some
 * colour has fewer planes, and nothing else tells it from an unfinished one.
 */
static void hpn_video_page_over(HPNeptuneVideoState *s, int k)
{
    uint32_t was = hpn_video_pages_done(OBJECT(s));
    g_autofree char *mark = NULL;
    FILE *f;

    s->ended[k] = true;
    s->pages[k]++;
    if (!s->capture_dir || hpn_video_pages_done(OBJECT(s)) == was) {
        return;
    }
    mark = g_strdup_printf("%s/page%u-end.txt", s->capture_dir, was);
    f = fopen(mark, "w");
    if (f) {
        fclose(f);
    }
}

static void capture_plane(const char *path, const VColour *c)
{
    FILE *f = fopen(path, "wb");

    if (!f) {
        return;
    }
    for (uint32_t r = 0; r < c->rows; r++) {
        if (fwrite(c->pix + (size_t)r * c->stride, 1, c->width, f) !=
            c->width) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "hp-neptune-video: short write %s\n", path);
            break;
        }
    }
    fclose(f);
}

/* the screened plane, the screen as loaded and the tag plane */
static void hpn_video_capture_more(HPNeptuneVideoState *s, int k)
{
    static const char names[2][VNCOL + 1] = { "CMYK", "YMCK" };
    const char col = names[s->station_order][k];
    VColour *o = &s->scr[k];
    FILE *f;

    if (s->screen && o->pix) {
        const VAht *a = s->aht ? &s->aht[k] : NULL;
        g_autofree char *raw = g_strdup_printf("%s/page%u-ch%d-scr.raw",
                                               s->capture_dir, s->pages[k], k);
        g_autofree char *txt = g_strdup_printf("%s/page%u-ch%d-scr.txt",
                                               s->capture_dir, s->pages[k], k);
        g_autofree char *ab = g_strdup_printf("%s/page%u-ch%d-aht.bin",
                                              s->capture_dir, s->pages[k], k);

        capture_plane(raw, o);
        f = fopen(txt, "w");
        if (f) {
            fprintf(f, "lines %u pixels_per_line %u bytes_per_pixel 1 "
                    "pulse_bits 6 position_shift 6 colour %d colorant %c "
                    "aht %d cell %u w %u h %u shift %u vperiod %u "
                    "seed 0x%x cfg0 0x%08x cfg1 0x%08x config0 0x%08x "
                    "config1 0x%08x loads %u changes %u levels %d "
                    "restart %d resets %u reset_rows ",
                    o->rows, o->width, k, col, a && a->valid,
                    a ? a->cell : 0, a ? a->w : 0, a ? a->h : 0,
                    a ? a->shift : 0, a ? a->cfg[5] >> 10 : 0,
                    a ? a->cfg[3] : 0, a ? a->cfg[4] : 0, a ? a->cfg[5] : 0,
                    a ? a->cfg[0] : 0, a ? a->cfg[1] : 0, a ? a->loads : 0,
                    a ? a->changes : 0, AHT_LEVELS, s->screen_restart,
                    s->aht_nrst[k]);
            /* first rows of the strips whose program reset the block */
            for (uint32_t i = 0; i < s->aht_nrst[k]; i++) {
                fprintf(f, "%s%u", i ? "," : "", s->aht_rst[k][i]);
            }
            fprintf(f, "%s\n", s->aht_nrst[k] ? "" : "-");
            fclose(f);
        }
        f = a ? fopen(ab, "wb") : NULL;
        if (f) {
            /*
             * "AHT1", 8 config words (BE, from 0xE400E800), then 256
             * position codes, the Even and Odd RAMs in cell byte order
             * (8 KiB each; the colour's own rows, zero behind them) and
             * the Hitone RAM (2048 BE words)
             */
            fwrite("AHT1", 1, 4, f);
            for (int i = 0; i < 8; i++) {
                uint32_t be = cpu_to_be32(a->cfg[i]);

                fwrite(&be, 4, 1, f);
            }
            fwrite(a->pos, 1, sizeof(a->pos), f);
            fwrite(a->even, 1, sizeof(a->even), f);
            fwrite(a->odd, 1, sizeof(a->odd), f);
            for (int i = 0; i < AHT_RAM_WORDS; i++) {
                uint32_t be = cpu_to_be32(a->hit[i]);

                fwrite(&be, 4, 1, f);
            }
            fclose(f);
        }
        colour_reset(o);
    }
    if (s->tags && k == 0 && s->tagc.pix) {
        g_autofree char *raw = g_strdup_printf("%s/page%u-tag.raw",
                                               s->capture_dir, s->pages[k]);
        g_autofree char *txt = g_strdup_printf("%s/page%u-tag.txt",
                                               s->capture_dir, s->pages[k]);

        /* the size of the page: a strip without a DeltaD go is tag 0 */
        colour_grow(&s->tagc, s->col[0].rows);
        s->tagc.rows = MIN(s->col[0].rows, s->tagc.cap_rows);
        s->tagc.width = MIN(s->col[0].width, s->tagc.stride);
        capture_plane(raw, &s->tagc);
        f = fopen(txt, "w");
        if (f) {
            fprintf(f, "lines %u pixels_per_line %u bytes_per_pixel 1 "
                    "values 0..3 (object tag) strips %u errors %u "
                    "csc_pipe 0x%08x\n", s->tagc.rows, s->tagc.width,
                    s->tag_strips, s->tag_errors, s->csc[0x804 / 4]);
            fclose(f);
        }
        colour_reset(&s->tagc);
    }
}

static void hpn_video_capture(HPNeptuneVideoState *s, int n, int k)
{
    VColour *c = &s->col[k];
    g_autofree char *raw = NULL, *txt = NULL;
    g_autofree uint8_t *line = NULL;
    FILE *f;
    uint32_t r;
    bool mirror;

    if (!s->capture_dir || !c->pix || c->captured) {
        return;
    }
    raw = g_strdup_printf("%s/page%u-ch%d.raw", s->capture_dir, s->pages[k], k);
    txt = g_strdup_printf("%s/page%u-ch%d.txt", s->capture_dir, s->pages[k], k);
    mirror = s->bm_mirror && c->rev_bands;
    if (mirror) {
        line = g_malloc(c->width);
    }
    f = fopen(raw, "wb");
    if (f) {
        for (r = 0; r < c->rows; r++) {
            const uint8_t *src = c->pix + (size_t)r * c->stride;

            if (mirror) {
                for (uint32_t x = 0; x < c->width; x++) {
                    line[x] = src[c->width - 1 - x];
                }
                src = line;
            }
            if (fwrite(src, 1, c->width, f) != c->width) {
                qemu_log_mask(LOG_GUEST_ERROR,
                              "hp-neptune-video: short write %s\n", raw);
                break;
            }
        }
        fclose(f);
    }
    f = fopen(txt, "w");
    if (f) {
        fprintf(f, "bytes %u lines %u bytes_per_line %u pixels_per_line %u "
                "colour %d video_channel %d bands %u csc_tables %d "
                "video_bytes_per_line %u video_pixels_per_line %u "
                "video_lines %u", c->rows * c->width, c->rows, c->width,
                c->width, k, n, c->bands, csc_loaded(s), CREG(s, n, C_DMABPL),
                CREG(s, n, C_PIXELS), CREG(s, n, C_LINES));
        if (c->rev_bands) {             /* on the same line */
            fprintf(f, " bm_reverse_bands %u mirrored %d", c->rev_bands,
                    mirror);
        }
        if (s->station_order) {
            fprintf(f, " colorant %c", "YMCK"[k]);
        }
        fputc('\n', f);
        fclose(f);
    }
    if (k == 0 && s->rgb.pix) {
        g_autofree char *rr = g_strdup_printf("%s/page%u-rgb.raw",
                                              s->capture_dir, s->pages[k]);
        g_autofree char *rt = g_strdup_printf("%s/page%u-rgb.txt",
                                              s->capture_dir, s->pages[k]);

        f = fopen(rr, "wb");
        if (f) {
            for (r = 0; r < s->rgb.rows; r++) {
                if (fwrite(s->rgb.pix + (size_t)r * s->rgb.stride, 1,
                           s->rgb.width, f) != s->rgb.width) {
                    break;
                }
            }
            fclose(f);
        }
        f = fopen(rt, "w");
        if (f) {
            fprintf(f, "lines %u pixels_per_line %u bytes_per_pixel 3 "
                    "order RGB (the CSC input)\n", s->rgb.rows,
                    s->rgb.width / 3);
            fclose(f);
        }
        colour_reset(&s->rgb);
    }
    {
        /* the CSC block as the firmware loaded it (BE words from 0xE4100000) */
        g_autofree char *cb = g_strdup_printf("%s/page%u-csc.bin",
                                              s->capture_dir, s->pages[k]);

        f = fopen(cb, "wb");
        if (f) {
            for (r = 0; r < VCSC_NREGS; r++) {
                uint32_t be = cpu_to_be32(s->csc[r]);

                if (fwrite(&be, 4, 1, f) != 1) {
                    break;
                }
            }
            fclose(f);
        }
    }
    hpn_video_capture_more(s, k);
    c->captured = true;
}

/* ------------------------------------------------------- video channels */

static int channel_colour(HPNeptuneVideoState *s, int n)
{
    uint32_t ring = CREG(s, n, C_DMADESC) & ~0xfu;

    for (int k = 0; k < VNCOL; k++) {
        if (ring && (s->bm[OD_PREVDESC(k) / 4] & ~0xfu) == ring) {
            return k;
        }
    }
    return n / 2;                       /* I: channels 2k, 2k+1 */
}

static void hpn_video_try_start(HPNeptuneVideoState *s, int n);

/*
 * engine-top: colour k's page has ended. A colour whose channels got this
 * /TOP but were never started (state topped, none streaming) is not imaged
 * on this page: its page ends empty and its topped channels go idle, so the
 * next page can arm them.
 * Without it the page count of all colours, the one the timed
 * engine bridge reports, never moves.
 * a colour whose channels are already armed again for the next
 * page also ends this page empty, provided it has ended fewer pages than
 * colour k (it is one page behind: nothing of it streamed on this page).
 * The formatter sets up the next page before the K planes of a fast mono
 * page have ended (two K-only pages in a row at the start of a job: a
 * black-only PDF, an AirPrint URF job of grey W8 pages); the colours it
 * re-armed counted as busy, never ended page 1, the timed engine never saw
 * the page's video end, the second sheet was never picked and the job hung
 * after page 1 (V: trace, run dt/tr/mix-w8-w8). Armed channels keep their
 * state: they start at the next page's /TOP.
 * a colour whose last page has ended (no band of a new page since,
 * so nothing of it is on this page) and that is not streaming ends this page
 * empty too when it is behind colour k, whatever its channels' state (idle,
 * armed or topped). The rules above skipped every "ended" colour: after the
 * first mono copy after power-on (0119 ends its C, M and Y pages empty) those
 * colours stayed "ended" for every later K-only page, so the page count of
 * all colours stayed one short, the timed engine never saw the page's video
 * end, the sheet was never delivered and the copy job never ended.
 */
static void hpn_video_blank_colours(HPNeptuneVideoState *s, int k)
{
    for (int kk = 0; kk < VNCOL; kk++) {
        bool topped = false, armed = false, streaming = false;
        uint32_t states = 0;

        if (kk == k) {
            continue;
        }
        for (int m = 0; m < VNCH; m++) {
            if (channel_colour(s, m) != kk) {
                continue;
            }
            states = states << 4 | s->state[m];
            topped |= s->state[m] == VS_TOPPED;
            armed |= s->state[m] == VS_ARMED;
            streaming |= s->state[m] == VS_STREAM;
        }
        if (s->ended[kk]) {
            /*
             * no band of a new page since its last page ended,
             * not streaming, behind colour k: nothing of it is on this
             * page; topped channels go idle as below
             */
            if (streaming || s->pages[kk] >= s->pages[k]) {
                continue;
            }
            for (int m = 0; m < VNCH; m++) {
                if (channel_colour(s, m) == kk && s->state[m] == VS_TOPPED) {
                    timer_del(s->timer[m]);
                    s->state[m] = VS_IDLE;
                }
            }
            hpn_video_page_over(s, kk);
            trace_hpn_video_page_idle(kk, s->pages[kk],
                                      hpn_video_pages_done(OBJECT(s)),
                                      states);
            continue;
        }
        if (streaming || !(topped || (armed && s->pages[kk] < s->pages[k]))) {
            trace_hpn_video_page_blank_skip(kk, k, states, s->pages[kk],
                                            s->pages[k]);
            continue;
        }
        for (int m = 0; m < VNCH; m++) {
            if (channel_colour(s, m) == kk && s->state[m] == VS_TOPPED) {
                timer_del(s->timer[m]);
                s->state[m] = VS_IDLE;
            }
        }
        hpn_video_page_over(s, kk);
        trace_hpn_video_page_blank(kk, s->pages[kk],
                                   hpn_video_pages_done(OBJECT(s)), states);
    }
}

static void hpn_video_tick(HPNeptuneVideoState *s, int n)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    bool page_end;
    int k;

    switch (s->state[n]) {
    case VS_ARMED:
        CREG(s, n, C_LINECOUNTER) = 0;
        s->state[n] = VS_TOPPED;
        hpn_video_raise(s, n, IRQ_TOP);
        /*
         * A plane enabled before its /TOP
         * starts streaming at the /TOP.
         */
        if (s->state[n] == VS_TOPPED) {
            hpn_video_try_start(s, n);
        }
        break;
    case VS_STREAM:
        k = channel_colour(s, n);
        if (s->col[k].rows == 0 || s->col[k].rows != s->idle_rows[n]) {
            s->idle_rows[n] = s->col[k].rows;
            timer_mod(s->timer[n], now + s->idle_ns);
            break;
        }
        s->state[n] = VS_IDLE;
        CREG(s, n, C_LINECOUNTER) = CREG(s, n, C_LINES);
        CREG(s, n, C_DMACTRL) &= ~DMA_GO;
        page_end = s->bm[BM_IMAGEHEIGHT / 4] &&
                   s->col[k].rows * MAX(s->vmul[k], 1u) >
                   s->bm[BM_IMAGEHEIGHT / 4];
        trace_hpn_video_plane_done(n, k, s->col[k].rows, s->col[k].width,
                                   page_end);
        if (page_end) {
            s->bm[BM_CURRLINE / 4] = s->bm[BM_IMAGEHEIGHT / 4] + 1;
            if (!s->ended[k]) {
                hpn_video_capture(s, n, k);
                colour_drop_pixels(&s->col[k]);
                colour_drop_pixels(&s->scr[k]);
                if (k == 0) {
                    colour_drop_pixels(&s->tagc);
                    colour_drop_pixels(&s->rgb);
                }
                hpn_video_page_over(s, k);
                trace_hpn_video_page_end(k, s->pages[k],
                                         hpn_video_pages_done(OBJECT(s)));
            }
        }
        s->planes_done[n]++;
        /*
         * The page ends with bit 11 alone. Bit 6 is not a
         * page-done event: its handler aborts video for
         * every colour group still past state 1 (EI flag +1, error count
         * +0x154, return 1 = the video ISR leaves the IRQ masked), and
         * bit 11 is ignored while that flag is set, so group 0 stayed in
         * state 2 and the next page's pick failed in the firmware
         * (0x60483101). Bit 6 is only raised by the linecount-irq
         * property (the AO/AX behaviour, for comparison).
         */
        hpn_video_raise(s, n, IRQ_PLANE_DONE |
                        (page_end && s->linecount_irq ?
                         CREG(s, n, C_IRQEN) & IRQ_LINECOUNT : 0));
        if (page_end && s->engine_top) {
            /*
             * engine-top: channels start at different times after the
             * engine's /TOP, but the first page-end interrupt stops video
             * on all colours; every streaming
             * channel whose colour is complete ends its page with it (I;
             * with the model's own /TOP they end in the same tick).
             */
            for (int m = 0; m < VNCH; m++) {
                int km = channel_colour(s, m);

                if (s->state[m] == VS_STREAM &&
                    s->col[km].rows * MAX(s->vmul[km], 1u) >
                    s->bm[BM_IMAGEHEIGHT / 4]) {
                    timer_del(s->timer[m]);
                    s->idle_rows[m] = s->col[km].rows;
                    hpn_video_tick(s, m);
                }
            }
            hpn_video_blank_colours(s, k);
        }
        break;
    default:
        break;
    }
}

static void hpn_video_timer_cb(void *opaque)
{
    HPNeptuneVideoState *s = opaque;

    for (int n = 0; n < VNCH; n++) {
        if (s->state[n] != VS_IDLE && !timer_pending(s->timer[n]) &&
            !(s->engine_top && s->state[n] == VS_ARMED)) {
            hpn_video_tick(s, n);
        }
    }
}

/* engine-top: the engine's /TOP reaches every armed channel at once */
static void hpn_video_top_cb(void *opaque)
{
    HPNeptuneVideoState *s = opaque;
    uint32_t armed = 0;

    s->top_at = 0;
    for (int n = 0; n < VNCH; n++) {
        if (s->state[n] == VS_ARMED) {
            armed |= 1u << n;
            hpn_video_tick(s, n);
        }
    }
    /*
     * No channel armed yet (the next page's video is set up later): keep
     * the /TOP until the first channel arms (I: on the printer the engine
     * waits for the formatter's video-ready before feeding the sheet).
     */
    s->top_latched = !armed;
    if (armed) {
        s->tops++;
    }
    trace_hpn_video_engine_top(s->tops, armed);
}

bool hpn_video_madrid(Object *obj)
{
    HPNeptuneVideoState *s = HP_NEPTUNE_VIDEO(obj);

    for (int n = 0; n < VNCH; n++) {
        if (CREG(s, n, C_CONTROL) & CTL_ARM_FIELD8) {
            return true;
        }
    }
    return false;
}

void hpn_video_engine_top(Object *obj, int64_t at)
{
    HPNeptuneVideoState *s = HP_NEPTUNE_VIDEO(obj);

    if (!s->engine_top) {
        return;
    }
    s->top_at = MAX(at, 1);
    timer_mod(s->top_timer, s->top_at);
}

static void hpn_video_try_start(HPNeptuneVideoState *s, int n)
{
    uint32_t ctl = CREG(s, n, C_CONTROL);
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (s->state[n] == VS_IDLE && CTL_ARMED(ctl) &&
        !(ctl & CTL_ENABLE) && (CREG(s, n, C_IRQEN) & IRQ_TOP) &&
        (s->top_mask >> n & 1)) {
        s->state[n] = VS_ARMED;
        if (!s->engine_top) {
            timer_mod(s->timer[n], now + s->top_delay_ns);
        } else if (s->top_latched) {
            /* a latched /TOP: every channel armed within top-delay-ns */
            s->top_latched = false;
            s->top_at = now + s->top_delay_ns;
            timer_mod(s->top_timer, s->top_at);
        }
        return;
    }
    if (s->state[n] != VS_STREAM && s->state[n] != VS_ARMED &&
        (ctl & CTL_ENABLE) && (CREG(s, n, C_DMACTRL) & DMA_GO)) {
        /*
         * Started after its /TOP (page 1: the bit-4 handler enables the
         * plane), or enabled without the arm bits. An armed plane that is
         * enabled first (the next page, set up and started by the bit-11
         * handler of the previous one) waits for its own /TOP, the next
         * sheet's.
         */
        trace_hpn_video_start(n, CREG(s, n, C_DMADESC), CREG(s, n, C_LINES),
                              CREG(s, n, C_DMABPL));
        s->state[n] = VS_STREAM;
        s->idle_rows[n] = UINT32_MAX;
        timer_mod(s->timer[n], now + s->idle_ns);
    }
}

/* ------------------------------------------------------------------ MMIO */

static uint64_t hpn_video_top_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneVideoState *s = opaque;
    uint32_t v = TREG(s, off);

    trace_hpn_video_top_read(off, v);
    return v;
}

static void hpn_video_top_write(void *opaque, hwaddr off, uint64_t val,
                                unsigned size)
{
    HPNeptuneVideoState *s = opaque;
    uint32_t v = val;

    trace_hpn_video_top_write(off, v);
    switch (off) {
    case T_GLOBALIRQ:
        break;
    case T_PBDIRQ:
    case T_BDMIRQ:
        TREG(s, off) &= ~v;
        break;
    default:
        TREG(s, off) = v;
        break;
    }
    hpn_video_update_irq(s);
}

static uint64_t hpn_video_ch_read(void *opaque, hwaddr addr, unsigned size)
{
    HPNeptuneVideoState *s = opaque;
    int n = addr / VCH_SIZE;
    hwaddr off = addr % VCH_SIZE;
    uint32_t v = CREG(s, n, off);

    if (off == C_DMACTRL) {
        v = (v & ~DMA_BUSY) | (s->state[n] == VS_STREAM ? DMA_BUSY : 0);
    }
    trace_hpn_video_ch_read(n, off, v);
    return v;
}

static void hpn_video_ch_write(void *opaque, hwaddr addr, uint64_t val,
                               unsigned size)
{
    HPNeptuneVideoState *s = opaque;
    int n = addr / VCH_SIZE;
    hwaddr off = addr % VCH_SIZE;
    uint32_t v = val;

    trace_hpn_video_ch_write(n, off, v);
    switch (off) {
    case C_IRQ:
        CREG(s, n, off) &= ~v;
        break;
    case C_DMACTRL:
        if (v & DMA_RESET) {
            timer_del(s->timer[n]);
            s->state[n] = VS_IDLE;
            v &= ~(DMA_RESET | DMA_GO);
        }
        CREG(s, n, off) = v & ~DMA_BUSY;
        hpn_video_try_start(s, n);
        break;
    case C_CONTROL:
        CREG(s, n, off) = v;
        if ((v & 1) || !(v & (CTL_ARM | CTL_ARM_FIELD8 | CTL_ENABLE))) {   /* reset / off */
            timer_del(s->timer[n]);
            s->state[n] = VS_IDLE;
        }
        hpn_video_try_start(s, n);
        break;
    case C_IRQEN:
        CREG(s, n, off) = v;
        hpn_video_try_start(s, n);
        break;
    default:
        CREG(s, n, off) = v;
        break;
    }
    hpn_video_update_irq(s);
}

/* the four small front-end units: storage, DataDMA go runs a band */
static uint64_t hpn_video_small_read(HPNeptuneVideoState *s, int u, hwaddr off)
{
    uint32_t v = s->small[u][off >> 2];

    trace_hpn_video_unit_read(u, off, v);
    return v;
}

static void hpn_video_small_write(HPNeptuneVideoState *s, int u, hwaddr off,
                                  uint32_t v)
{
    trace_hpn_video_unit_write(u, off, v);
    s->small[u][off >> 2] = v;
    if (u == R_DDMA && off == DDMA_JPEG && (v & 1)) {
        s->jpeg_band = true;
    } else if (u == R_GD) {
        s->jpeg_band = false;           /* a GrafitD band (print page) */
    }
    if (u == R_DDMA && off == D_CONTROL && (v & 1)) {
        band_run(s);
    }
    if (s->tags && u == R_DD && off == DD_CONTROL && (v & 1)) {
        tag_run(s);
    }
}

#define SMALL_OPS(u, name)                                                  \
static uint64_t name##_read(void *o, hwaddr off, unsigned size)             \
{                                                                           \
    return hpn_video_small_read(o, u, off);                                 \
}                                                                           \
static void name##_write(void *o, hwaddr off, uint64_t v, unsigned size)    \
{                                                                           \
    hpn_video_small_write(o, u, off, v);                                    \
}

SMALL_OPS(R_DDMA, hpn_ddma)
SMALL_OPS(R_GD, hpn_gd)
SMALL_OPS(R_DD, hpn_dd)
SMALL_OPS(R_SCU, hpn_scu)

static uint64_t hpn_bm_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneVideoState *s = opaque;

    trace_hpn_video_unit_read(4, off, s->bm[off >> 2]);
    return s->bm[off >> 2];
}

static void hpn_bm_write(void *opaque, hwaddr off, uint64_t val, unsigned size)
{
    HPNeptuneVideoState *s = opaque;

    trace_hpn_video_unit_write(4, off, val);
    s->bm[off >> 2] = val;
}

static uint64_t hpn_csc_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneVideoState *s = opaque;

    return s->csc[off >> 2];
}

static void hpn_csc_write(void *opaque, hwaddr off, uint64_t val,
                          unsigned size)
{
    HPNeptuneVideoState *s = opaque;

    if (off < 0x1000 && s->csc[off >> 2] != (uint32_t)val) {
        trace_hpn_video_csc_cfg(off, val);
    }
    s->csc[off >> 2] = val;
}

#define VOPS(rd, wr) {                                                      \
    .read = rd,                                                             \
    .write = wr,                                                            \
    .endianness = DEVICE_BIG_ENDIAN,                                        \
    .valid.min_access_size = 4,                                             \
    .valid.max_access_size = 4,                                             \
    .impl.min_access_size = 4,                                              \
    .impl.max_access_size = 4,                                              \
}

static const MemoryRegionOps hpn_video_top_ops =
    VOPS(hpn_video_top_read, hpn_video_top_write);
static const MemoryRegionOps hpn_video_ch_ops =
    VOPS(hpn_video_ch_read, hpn_video_ch_write);
static const MemoryRegionOps hpn_small_ops[4] = {
    VOPS(hpn_ddma_read, hpn_ddma_write),
    VOPS(hpn_gd_read, hpn_gd_write),
    VOPS(hpn_dd_read, hpn_dd_write),
    VOPS(hpn_scu_read, hpn_scu_write),
};
static const MemoryRegionOps hpn_bm_ops = VOPS(hpn_bm_read, hpn_bm_write);
static const MemoryRegionOps hpn_csc_ops = VOPS(hpn_csc_read, hpn_csc_write);

static uint64_t hpn_jcsc_read(void *opaque, hwaddr off, unsigned size)
{
    return ((HPNeptuneVideoState *)opaque)->jcsc[off >> 2];
}

static void hpn_jcsc_write(void *opaque, hwaddr off, uint64_t val,
                           unsigned size)
{
    trace_hpn_video_unit_write(8, off, val);
    ((HPNeptuneVideoState *)opaque)->jcsc[off >> 2] = val;
}

static uint64_t hpn_jctl_read(void *opaque, hwaddr off, unsigned size)
{
    return ((HPNeptuneVideoState *)opaque)->jctl[off >> 2];
}

static void hpn_jctl_write(void *opaque, hwaddr off, uint64_t val,
                           unsigned size)
{
    trace_hpn_video_unit_write(9, off, val);
    ((HPNeptuneVideoState *)opaque)->jctl[off >> 2] = val;
}

static const MemoryRegionOps hpn_jcsc_ops = VOPS(hpn_jcsc_read,
                                                 hpn_jcsc_write);
static const MemoryRegionOps hpn_jctl_ops = VOPS(hpn_jctl_read,
                                                 hpn_jctl_write);

/* ---------------------------------------------------------------- device */

static void hpn_video_reset(DeviceState *dev)
{
    HPNeptuneVideoState *s = HP_NEPTUNE_VIDEO(dev);

    for (int n = 0; n < VNCH; n++) {
        timer_del(s->timer[n]);
        s->state[n] = VS_IDLE;
        s->planes_done[n] = 0;
        s->idle_rows[n] = 0;
    }
    for (int k = 0; k < VNCOL; k++) {
        colour_reset(&s->col[k]);
        s->pages[k] = 0;
        s->ended[k] = false;
        s->vmul[k] = 0;
    }
    colour_reset(&s->rgb);
    colour_reset(&s->tagc);
    for (int k = 0; k < VNCOL; k++) {
        colour_reset(&s->scr[k]);
    }
    g_clear_pointer(&s->pend_buf, g_free);
    g_clear_pointer(&s->aht, g_free);
    s->aht_writes = s->aht_resets = 0;
    memset(s->aht_nrst, 0, sizeof(s->aht_nrst));
    s->tag_strips = s->tag_errors = 0;
    timer_del(s->top_timer);
    s->top_at = 0;
    s->tops = 0;
    s->top_latched = false;
    s->corners_traced = false;
    memset(s->top, 0, sizeof(s->top));
    memset(s->ch, 0, sizeof(s->ch));
    memset(s->small, 0, sizeof(s->small));
    memset(s->bm, 0, sizeof(s->bm));
    memset(s->csc, 0, sizeof(s->csc));
    memset(s->jcsc, 0, sizeof(s->jcsc));
    memset(s->jctl, 0, sizeof(s->jctl));
    s->jpeg_band = s->jpeg_cur = false;
    qemu_set_irq(s->irq, 0);
}

static void hpn_video_init(Object *obj)
{
    static const char *const names[4] = {
        "hp-neptune-video-datadma", "hp-neptune-video-grafitd",
        "hp-neptune-video-deltad", "hp-neptune-video-scu",
    };
    HPNeptuneVideoState *s = HP_NEPTUNE_VIDEO(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->top_io, obj, &hpn_video_top_ops, s,
                          "hp-neptune-video-top", VTOP_SIZE);
    memory_region_init_io(&s->ch_io, obj, &hpn_video_ch_ops, s,
                          "hp-neptune-video-ch", VNCH * VCH_SIZE);
    sysbus_init_mmio(sbd, &s->top_io);
    sysbus_init_mmio(sbd, &s->ch_io);
    for (int u = 0; u < 4; u++) {
        memory_region_init_io(&s->small_io[u], obj, &hpn_small_ops[u], s,
                              names[u], VSMALL_SIZE);
        sysbus_init_mmio(sbd, &s->small_io[u]);
    }
    memory_region_init_io(&s->bm_io, obj, &hpn_bm_ops, s,
                          "hp-neptune-video-bm", VBM_SIZE);
    sysbus_init_mmio(sbd, &s->bm_io);
    memory_region_init_io(&s->csc_io, obj, &hpn_csc_ops, s,
                          "hp-neptune-video-csc", VCSC_SIZE);
    sysbus_init_mmio(sbd, &s->csc_io);
    /* additive: mmio 8 = JpegD CSC, 9 = JpegD control */
    memory_region_init_io(&s->jcsc_io, obj, &hpn_jcsc_ops, s,
                          "hp-neptune-video-jpegd-csc", VJCSC_SIZE);
    sysbus_init_mmio(sbd, &s->jcsc_io);
    memory_region_init_io(&s->jctl_io, obj, &hpn_jctl_ops, s,
                          "hp-neptune-video-jpegd", VJCTL_SIZE);
    sysbus_init_mmio(sbd, &s->jctl_io);
    sysbus_init_irq(sbd, &s->irq);
    for (int n = 0; n < VNCH; n++) {
        s->timer[n] = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_video_timer_cb, s);
    }
    s->top_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_video_top_cb, s);
}

static bool hpn_video_ended_needed(void *opaque)
{
    HPNeptuneVideoState *s = opaque;

    for (int k = 0; k < VNCOL; k++) {
        if (s->ended[k]) {
            return true;
        }
    }
    return false;
}

static bool hpn_video_vmul_needed(void *opaque)
{
    HPNeptuneVideoState *s = opaque;

    for (int k = 0; k < VNCOL; k++) {
        if (s->vmul[k]) {
            return true;
        }
    }
    return false;
}

static int hpn_video_pre_load(void *opaque)
{
    HPNeptuneVideoState *s = opaque;

    memset(s->ended, 0, sizeof(s->ended));
    memset(s->vmul, 0, sizeof(s->vmul));
    memset(s->jcsc, 0, sizeof(s->jcsc));
    memset(s->jctl, 0, sizeof(s->jctl));
    s->jpeg_band = s->jpeg_cur = false;
    s->top_at = 0;
    s->tops = 0;
    s->top_latched = false;
    return 0;
}

static int hpn_video_post_load(void *opaque, int version_id)
{
    HPNeptuneVideoState *s = opaque;

    if (s->top_at < 0) {
        return -EINVAL;
    }
    if (s->top_at) {
        timer_mod(s->top_timer, s->top_at);
    } else {
        timer_del(s->top_timer);
    }
    return 0;
}

static bool hpn_video_top_needed(void *opaque)
{
    HPNeptuneVideoState *s = opaque;

    return s->top_at || s->tops || s->top_latched;
}

static const VMStateDescription vmstate_hpn_video_top = {
    .name = TYPE_HP_NEPTUNE_VIDEO "/engine-top",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = hpn_video_top_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_INT64(top_at, HPNeptuneVideoState),
        VMSTATE_UINT32(tops, HPNeptuneVideoState),
        VMSTATE_BOOL(top_latched, HPNeptuneVideoState),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn_video_ended = {
    .name = TYPE_HP_NEPTUNE_VIDEO "/ended",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = hpn_video_ended_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL_ARRAY(ended, HPNeptuneVideoState, VNCOL),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn_video_vmul = {
    .name = TYPE_HP_NEPTUNE_VIDEO "/vmul",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = hpn_video_vmul_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(vmul, HPNeptuneVideoState, VNCOL),
        VMSTATE_END_OF_LIST()
    }
};

static bool hpn_video_jpegd_needed(void *opaque)
{
    HPNeptuneVideoState *s = opaque;

    /* the band flags matter only once the JpegD registers were written */
    for (int i = 0; i < VJCSC_NREGS; i++) {
        if (s->jcsc[i]) {
            return true;
        }
    }
    for (int i = 0; i < VJCTL_NREGS; i++) {
        if (s->jctl[i]) {
            return true;
        }
    }
    return false;
}

static const VMStateDescription vmstate_hpn_video_jpegd = {
    .name = TYPE_HP_NEPTUNE_VIDEO "/jpegd",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = hpn_video_jpegd_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(jcsc, HPNeptuneVideoState, VJCSC_NREGS),
        VMSTATE_UINT32_ARRAY(jctl, HPNeptuneVideoState, VJCTL_NREGS),
        VMSTATE_BOOL(jpeg_band, HPNeptuneVideoState),
        VMSTATE_BOOL(jpeg_cur, HPNeptuneVideoState),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn_video = {
    .name = TYPE_HP_NEPTUNE_VIDEO,
    .pre_load = hpn_video_pre_load,
    .post_load = hpn_video_post_load,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(top, HPNeptuneVideoState, VTOP_NREGS),
        VMSTATE_UINT32_2DARRAY(ch, HPNeptuneVideoState, VNCH, VCH_NREGS),
        VMSTATE_UINT32_ARRAY(state, HPNeptuneVideoState, VNCH),
        VMSTATE_UINT32_ARRAY(planes_done, HPNeptuneVideoState, VNCH),
        VMSTATE_UINT32_ARRAY(idle_rows, HPNeptuneVideoState, VNCH),
        VMSTATE_UINT32_2DARRAY(small, HPNeptuneVideoState, 4, VSMALL_NREGS),
        VMSTATE_UINT32_ARRAY(bm, HPNeptuneVideoState, VBM_NREGS),
        VMSTATE_UINT32_ARRAY(csc, HPNeptuneVideoState, VCSC_NREGS),
        VMSTATE_UINT32_ARRAY(pages, HPNeptuneVideoState, VNCOL),
        VMSTATE_TIMER_PTR_ARRAY(timer, HPNeptuneVideoState, VNCH),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_hpn_video_ended,
        &vmstate_hpn_video_top,
        &vmstate_hpn_video_vmul,
        &vmstate_hpn_video_jpegd,
        NULL
    }
};

static const Property hpn_video_props[] = {
    DEFINE_PROP_STRING("capture-dir", HPNeptuneVideoState, capture_dir),
    DEFINE_PROP_BOOL("capture-rgb", HPNeptuneVideoState, capture_rgb, false),
    DEFINE_PROP_UINT32("top-delay-ns", HPNeptuneVideoState, top_delay_ns,
                       1000000),
    DEFINE_PROP_UINT32("top-mask", HPNeptuneVideoState, top_mask, 0xff),
    DEFINE_PROP_BOOL("engine-top", HPNeptuneVideoState, engine_top, false),
    DEFINE_PROP_UINT32("idle-ns", HPNeptuneVideoState, idle_ns, 20000000),
    DEFINE_PROP_BOOL("linecount-irq", HPNeptuneVideoState, linecount_irq,
                     false),
    DEFINE_PROP_BOOL("tags", HPNeptuneVideoState, tags, true),
    DEFINE_PROP_BOOL("strip-clip", HPNeptuneVideoState, strip_clip, true),
    DEFINE_PROP_BOOL("screen", HPNeptuneVideoState, screen, false),
    DEFINE_PROP_BOOL("bm-mirror", HPNeptuneVideoState, bm_mirror, false),
    DEFINE_PROP_BOOL("station-order", HPNeptuneVideoState, station_order,
                     true),
    DEFINE_PROP_BOOL("screen-restart", HPNeptuneVideoState, screen_restart,
                     true),
};

/* host bytes held for page rasters (read-only, for tests) */
static void hpn_video_get_raster_bytes(Object *obj, Visitor *v,
                                       const char *name, void *opaque,
                                       Error **errp)
{
    HPNeptuneVideoState *s = HP_NEPTUNE_VIDEO(obj);
    uint64_t n = (uint64_t)s->rgb.cap_rows * s->rgb.stride +
                 (uint64_t)s->tagc.cap_rows * s->tagc.stride;

    for (int k = 0; k < VNCOL; k++) {
        n += (uint64_t)s->col[k].cap_rows * s->col[k].stride +
             (uint64_t)s->scr[k].cap_rows * s->scr[k].stride;
    }
    visit_type_uint64(v, name, &n, errp);
}

/*
 * for tests: the page count the timed engine bridge reports
 * (read-only), and the engine's /TOP that bridge schedules (write: due that
 * many ns from now). Neither is guest-visible.
 */
static void hpn_video_get_pages_done(Object *obj, Visitor *v,
                                     const char *name, void *opaque,
                                     Error **errp)
{
    uint32_t n = hpn_video_pages_done(obj);

    visit_type_uint32(v, name, &n, errp);
}

static void hpn_video_set_engine_top_in(Object *obj, Visitor *v,
                                        const char *name, void *opaque,
                                        Error **errp)
{
    uint64_t ns;

    if (!visit_type_uint64(v, name, &ns, errp)) {
        return;
    }
    hpn_video_engine_top(obj, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + ns);
}

static void hpn_video_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    object_class_property_add(oc, "raster-bytes", "uint64", &uint64_type_info,
                              hpn_video_get_raster_bytes, NULL, NULL, NULL);
    object_class_property_add(oc, "pages-done", "uint32", &uint32_type_info,
                              hpn_video_get_pages_done, NULL, NULL, NULL);
    object_class_property_add(oc, "engine-top-in", "uint64", &uint64_type_info,
                              NULL, hpn_video_set_engine_top_in, NULL, NULL);

    csc_build_layout();
    device_class_set_legacy_reset(dc, hpn_video_reset);
    device_class_set_props(dc, hpn_video_props);
    dc->vmsd = &vmstate_hpn_video;
    dc->desc = "HP neptune print-video path (video, decompress front end, CSC)";
}

static const TypeInfo hpn_video_info = {
    .name = TYPE_HP_NEPTUNE_VIDEO,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneVideoState),
    .instance_init = hpn_video_init,
    .class_init = hpn_video_class_init,
};

static void hpn_video_register_types(void)
{
    type_register_static(&hpn_video_info);
}

type_init(hpn_video_register_types)
