/*
 * HP "neptune" SoC (Color LaserJet MFP M477) "Grafit" contone image
 * compression engine, "/dev/grafit/0" (BSP device 0x5f, IRQ source 0x3d =
 * controller line 26 on board 0xf), 256 KiB of registers at 0xE1700000.
 *
 * The video block holds the matching "GrafitD"
 * decompressor (register names GrafitDControl/ImageSize/OTSize/Threshold/
 * LUT1-4/Dict1-4/TestBlockHeader/CRC, GrafitJpegDIRQ), so the real format is
 * a block codec with per-block headers, a threshold, LUTs and dictionaries.
 *
 * THE BITSTREAM IS NOT HP's. The firmware has no software Grafit codec
 * (method 0x2a has no CPU fallback; 0x2d is zlib, 0x2b is delta) and the
 * only consumers of the stream are hardware (the GrafitD unit in the video
 * path and this engine's own decompress mode). Software only uses the
 * per-strip {address, length} pairs
 * and the total size. This model therefore
 * writes a QEMU-private, documented, lossless stream ("QGF1", below) that
 * its own decompress mode reads back, so a later video model can recover
 * the raster bit for bit.
 *
 * Job as programmed by the firmware (compress, PDF/PS band of 64 rows):
 *   +0x10008 = 0x1400 (row bytes per plane), +0x1000c = 0x40 (rows),
 *   +0x10010/+0x10014 = 0xa40/0x9c0,
 *   +0x10080/+0x10084 =
 *   output buffer/capacity, +0x1004c/50/54 = the three 8-bit planes,
 *   +0x30000/34000/38000 = 0x40f, +0x10040 = 0x3f28, +0x20000.. geometry and
 *   coefficients, +0x21000 table, +0x10088 = 0x409, +0x10004 = 0x417 (go).
 *
 * Registers (offsets; 32-bit, big-endian; V = seen in code, I = inferred):
 *   +0x00000..  raster-side unit. Written only for decompress jobs: +0x00 =
 *               ((bpp/8) << 1) | 1 | planes << 5 | flag << 16, +0x04 = 8x8
 *               blocks, +0x0c = 0x11, +0x90 = 0x7f (V); storage
 *   +0x10000    soft reset: |= 3 then 0 before every job (V); writing bit 0
 *               or 1 aborts a job in flight (I)
 *   +0x10004    CTRL bit 0 go (I: cleared at completion), bit 1 = compress
 * (V), bits 3:2
 *               strips - 1, bit 4 always set (V),
 *               bit 5 = one plane (else 3), bit 7 = reverse
 *               (bottom-up, plane addresses point at the last row), bit 10
 *               always set (V)
 *   +0x10008    row bytes per plane (V)
 *   +0x1000c    rows (V)
 *   +0x10010    strip width in bytes when strips > 1, common to all
 *               strips (V)
 *   +0x10014..1c start column (bytes) of strip 1..3 (V)
 *   +0x10020+8i strip i output address, +0x10024+8i strip i length, written
 *               at completion (V)
 *   +0x10040    IEN: 0x3f28 compress, 0x3f77 decompress (V)
 *   +0x10044    STATUS, W1C (0xffffffff before a job) (V). 0xf30 = error
 *               bits (V). Done = bit 3
 *               (compress) / bits 2:0 (decompress) (I: the only enabled
 *               non-error bits specific to each mode); error = bit 8 (I)
 *   +0x1004c/50/54 plane addresses (V)
 *   +0x10080    compressed-side address; advances: at completion = start +
 *               bytes written (V)
 *   +0x10084    compressed-side capacity; counts down: result size =
 *               capacity - final value (V)
 *   +0x10088    0x401 | compress << 3 | reverse << 2 (V); bit 0 = enable
 *               (I: the job starts when this and CTRL bit 0 are both set -
 *               compress writes +0x10088 first, decompress +0x10004 first);
 *               bit 1 = reset, bit 14 = busy (V)
 *   +0x18000..  colour statistics unit (V);
 *               storage, results read 0 (not modelled)
 *   +0x20000..  coder geometry/coefficients (+0x20000 = 8x8 blocks,
 *               +0x20020..2c "dictionaries"?, +0x20034 = 1000 threshold?) (V);
 *               storage
 *   +0x21000..  256-entry value -> class table, 0..15 (V); storage
 *   +0x30000/+0x34000/+0x38000  per-component units, 0x40f (V); bit 11 =
 *               reset pulse (V); reads report bits 15:14 = idle (I);
 *               storage
 *
 * QGF1 stream (QEMU-private; one per strip, each padded to 4 bytes):
 *   0  'Q' 'G' 'F' '1'
 *   4  u16 strip width (bytes per row per plane), u16 rows
 *   8  u8 planes, u8 mode (0 = PackBits, 1 = 4x4 means), u16 start column
 *      of the strip in the band (0 for strip 0; 0 in streams before track
 *      AX: then the strip follows the previous one)
 *   12 u32 payload bytes
 *   16 payload. Mode 0: for each row, for each plane: the row's bytes
 *      PackBits-coded (n = 0..127: n + 1 literal bytes follow; n = -1..-127:
 *      the next byte repeats 1 - n times; -128 unused). Mode 1 (lossy,
 *      used only when the lossless streams would not fit the buffer): for
 *      each plane, ceil(rows/4) x ceil(width/4) bytes, each the truncated
 *      mean of its (up to) 4x4 source pixels.
 * Decompress jobs read consecutive QGF1 streams from +0x10080 (length
 * +0x10084) and place each at its header's start column (overlaps are
 * written twice with the same data), or after the previous one.
 *
 * JPEG mode. With CTRL bit 4 clear the same engine is the
 * "/dev/jpeg2/0" compressor of bsp/jpegCol.
 * Its completion the firmware takes
 * the result as good only if STATUS has bit 3 and bit 0 (one plane) or
 * bit 2 (three planes)  (V); the model sets bits 0-3 (I: plane
 * done flags). With strips > 1 it then overwrites the low half of the last
 * word of every strip with 0xffd9 (a JPEG EOI marker, V), so each strip
 * gets 4 zero bytes after its padded QGF1 stream, included in the strip
 * length (QGF1's payload length makes readers skip them). The stream is
 * still QGF1, not JPEG (the video's JpegD is not modelled: I).
 *
 * Timing: completion 10 us + ns-per-byte * raster bytes after the start, on
 * QEMU_CLOCK_VIRTUAL; registers are latched and the data moved at
 * completion.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qemu/bswap.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "qom/object.h"
#include "trace.h"

#define TYPE_HP_NEPTUNE_GRAFIT "hp-neptune-grafit"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneGrafitState, HP_NEPTUNE_GRAFIT)

#define HPN_GRAFIT_MMIO_SIZE  0x40000
#define HPN_GRAFIT_MAXSTRIP   4
#define HPN_GRAFIT_MAXPLANE   3
#define HPN_GRAFIT_MAXIN      (64 * 1024 * 1024)
#define HPN_GRAFIT_HDR        16

/* register banks: offset, words */
#define BANK_RAS    0x00000
#define BANK_RAS_N  64
#define BANK_TOP    0x10000
#define BANK_TOP_N  64
#define BANK_STAT   0x18000
#define BANK_STAT_N 256
#define BANK_COD    0x20000
#define BANK_COD_N  64
#define BANK_LUT    0x21000
#define BANK_LUT_N  256
#define BANK_CMP    0x30000     /* three units, 0x4000 apart */
#define BANK_CMP_N  16

#define R_RESET    0x10000
#define R_CTRL     0x10004
#define R_ROWB     0x10008
#define R_ROWS     0x1000c
#define R_STRIPW   0x10010
#define R_STRIPOUT 0x10020
#define R_IEN      0x10040
#define R_STATUS   0x10044
#define R_PLANE    0x1004c
#define R_CADDR    0x10080
#define R_CCOUNT   0x10084
#define R_ENG      0x10088

#define CTRL_GO       0x1
#define CTRL_COMPRESS 0x2
#define CTRL_GRAFIT   0x10
#define CTRL_ONEPLANE 0x20
#define CTRL_REVERSE  0x80
#define ENG_EN        0x1
#define ENG_RESET     0x2
#define ENG_BUSY      0x4000
#define CMP_IDLE      0xc000
#define ST_CDONE      0x8
#define ST_DDONE      0x7
#define ST_JPLANES    0x7
#define JPEG_TRAILER  4
#define ST_ERR        0x100

enum { OP_IDLE = 0, OP_COMPRESS = 1, OP_DECOMPRESS = 2 };

struct HPNeptuneGrafitState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    QEMUTimer *timer;

    uint32_t ras[BANK_RAS_N];
    uint32_t top[BANK_TOP_N];
    uint32_t stat[BANK_STAT_N];
    uint32_t cod[BANK_COD_N];
    uint32_t lut[BANK_LUT_N];
    uint32_t cmp[3][BANK_CMP_N];
    uint32_t op;
    uint32_t jobs;

    uint32_t ns_per_byte;
};

/* ---------------------------------------------------------------- codec */

typedef struct GBuf {
    uint8_t *buf;
    size_t len, cap;
} GBuf;

static void gput(GBuf *o, const uint8_t *p, size_t n)
{
    if (o->len + n > o->cap) {
        o->cap = MAX(o->cap * 2, o->len + n + 256);
        o->buf = g_realloc(o->buf, o->cap);
    }
    memcpy(o->buf + o->len, p, n);
    o->len += n;
}

static void gput8(GBuf *o, uint8_t b)
{
    gput(o, &b, 1);
}

/* PackBits, greedy: runs of >= 3 equal bytes become run codes */
static void packbits_row(GBuf *o, const uint8_t *s, uint32_t n)
{
    uint32_t i = 0;

    while (i < n) {
        uint32_t r = 1;

        while (i + r < n && r < 128 && s[i + r] == s[i]) {
            r++;
        }
        if (r >= 3) {
            gput8(o, (uint8_t)(1 - (int)r));
            gput8(o, s[i]);
            i += r;
        } else {
            uint32_t j = i, lit;

            /* literal up to the next run of 3 or 128 bytes */
            while (j < n && j - i < 128) {
                if (j + 2 < n && s[j] == s[j + 1] && s[j] == s[j + 2]) {
                    break;
                }
                j++;
            }
            lit = j - i;
            gput8(o, (uint8_t)(lit - 1));
            gput(o, s + i, lit);
            i = j;
        }
    }
}

/* decode one row; returns false on malformed input */
static bool unpackbits_row(const uint8_t *in, size_t inlen, size_t *pos,
                           uint8_t *row, uint32_t n)
{
    uint32_t x = 0;

    while (x < n) {
        int8_t c;

        if (*pos >= inlen) {
            return false;
        }
        c = (int8_t)in[(*pos)++];
        if (c >= 0) {
            uint32_t k = (uint32_t)c + 1;

            if (x + k > n || *pos + k > inlen) {
                return false;
            }
            memcpy(row + x, in + *pos, k);
            *pos += k;
            x += k;
        } else if (c != -128) {
            uint32_t k = 1 - c;

            if (x + k > n || *pos >= inlen) {
                return false;
            }
            memset(row + x, in[(*pos)++], k);
            x += k;
        }
    }
    return true;
}

static void qgf_header(GBuf *o, uint32_t w, uint32_t x0, uint32_t rows,
                       uint32_t planes,
                       uint32_t mode, uint32_t payload)
{
    uint8_t h[HPN_GRAFIT_HDR] = { 'Q', 'G', 'F', '1' };

    stw_be_p(h + 4, w);
    stw_be_p(h + 6, rows);
    h[8] = planes;
    h[9] = mode;
    stw_be_p(h + 10, x0);
    stl_be_p(h + 12, payload);
    gput(o, h, sizeof(h));
}

/*
 * Encode one strip. pix[p] is plane p's strip (rows x w bytes, row stride
 * w). Mode 0 = lossless, 1 = 4x4 means.
 */
static void qgf_encode(GBuf *o, uint8_t *const *pix, uint32_t planes,
                       uint32_t w, uint32_t x0, uint32_t rows, uint32_t mode)
{
    GBuf pl = { 0 };
    uint32_t p, r, x;

    if (mode == 0) {
        for (r = 0; r < rows; r++) {
            for (p = 0; p < planes; p++) {
                packbits_row(&pl, pix[p] + (size_t)r * w, w);
            }
        }
    } else {
        for (p = 0; p < planes; p++) {
            for (r = 0; r < rows; r += 4) {
                for (x = 0; x < w; x += 4) {
                    uint32_t sum = 0, cnt = 0, rr, xx;

                    for (rr = r; rr < MIN(r + 4, rows); rr++) {
                        for (xx = x; xx < MIN(x + 4, w); xx++) {
                            sum += pix[p][(size_t)rr * w + xx];
                            cnt++;
                        }
                    }
                    gput8(&pl, sum / cnt);
                }
            }
        }
    }
    qgf_header(o, w, x0, rows, planes, mode, pl.len);
    gput(o, pl.buf, pl.len);
    g_free(pl.buf);
}

/*
 * Decode one stream at in[*pos]; the strip lands at column xoff of planes
 * out[p] (row stride ostride, at most orows rows / ostride - xoff columns).
 * Returns the strip width, 0 on error.
 */
static uint32_t qgf_decode(const uint8_t *in, size_t inlen, size_t *pos,
                           uint8_t *const *out, uint32_t planes,
                           uint32_t ostride, uint32_t orows, uint32_t *xoff)
{
    const uint8_t *h = in + *pos;
    uint32_t w, rows, np, mode, plen, p, r, x;
    size_t q, end;
    uint8_t *row;

    if (inlen - *pos < HPN_GRAFIT_HDR || memcmp(h, "QGF1", 4)) {
        return 0;
    }
    w = lduw_be_p(h + 4);
    rows = lduw_be_p(h + 6);
    np = h[8];
    mode = h[9];
    plen = ldl_be_p(h + 12);
    if (lduw_be_p(h + 10)) {
        *xoff = lduw_be_p(h + 10);      /* strip start (overlapping strips) */
    }
    q = *pos + HPN_GRAFIT_HDR;
    if (w == 0 || np == 0 || np > HPN_GRAFIT_MAXPLANE || mode > 1 ||
        plen > inlen - q) {
        return 0;
    }
    end = q + plen;
    row = g_malloc(w);
    for (r = 0; r < rows; r++) {
        for (p = 0; p < np; p++) {
            if (mode == 0) {
                if (!unpackbits_row(in, end, &q, row, w)) {
                    g_free(row);
                    return 0;
                }
            } else {
                size_t bw = DIV_ROUND_UP(w, 4);
                size_t base = *pos + HPN_GRAFIT_HDR +
                              (size_t)p * DIV_ROUND_UP(rows, 4) * bw +
                              (size_t)(r / 4) * bw;

                if (base + bw > end) {
                    g_free(row);
                    return 0;
                }
                for (x = 0; x < w; x++) {
                    row[x] = in[base + x / 4];
                }
            }
            if (p < planes && r < orows && *xoff < ostride) {
                memcpy(out[p] + (size_t)r * ostride + *xoff, row,
                       MIN(w, ostride - *xoff));
            }
        }
    }
    g_free(row);
    *pos = ROUND_UP(end, 4);
    return w;
}

/* ---------------------------------------------------------------- device */

static uint32_t *hpn_grafit_reg(HPNeptuneGrafitState *s, hwaddr off)
{
    if (off < BANK_RAS + BANK_RAS_N * 4) {
        return &s->ras[off >> 2];
    }
    if (off >= BANK_TOP && off < BANK_TOP + BANK_TOP_N * 4) {
        return &s->top[(off - BANK_TOP) >> 2];
    }
    if (off >= BANK_STAT && off < BANK_STAT + BANK_STAT_N * 4) {
        return &s->stat[(off - BANK_STAT) >> 2];
    }
    if (off >= BANK_COD && off < BANK_COD + BANK_COD_N * 4) {
        return &s->cod[(off - BANK_COD) >> 2];
    }
    if (off >= BANK_LUT && off < BANK_LUT + BANK_LUT_N * 4) {
        return &s->lut[(off - BANK_LUT) >> 2];
    }
    if (off >= BANK_CMP && off < BANK_CMP + 3 * 0x4000 &&
        (off & 0x3fff) < BANK_CMP_N * 4) {
        return &s->cmp[(off - BANK_CMP) >> 14][(off & 0x3fff) >> 2];
    }
    return NULL;
}

#define REG(s, off) (*hpn_grafit_reg((s), (off)))

static void hpn_grafit_update_irq(HPNeptuneGrafitState *s)
{
    qemu_set_irq(s->irq, (REG(s, R_STATUS) & REG(s, R_IEN)) != 0);
}

static uint32_t hpn_grafit_planes(HPNeptuneGrafitState *s)
{
    return REG(s, R_CTRL) & CTRL_ONEPLANE ? 1 : HPN_GRAFIT_MAXPLANE;
}

/* address of row r of plane p (reverse: the address is the last row) */
static uint64_t hpn_grafit_row_addr(HPNeptuneGrafitState *s, uint32_t p,
                                    uint32_t r, uint32_t stride)
{
    uint64_t a = REG(s, R_PLANE + 4 * p);

    return REG(s, R_CTRL) & CTRL_REVERSE ? a - (uint64_t)r * stride
                                         : a + (uint64_t)r * stride;
}

static void hpn_grafit_compress(HPNeptuneGrafitState *s)
{
    uint32_t ctrl = REG(s, R_CTRL);
    uint32_t planes = hpn_grafit_planes(s);
    uint32_t nstrip = ((ctrl >> 2) & 3) + 1;
    uint32_t stride = REG(s, R_ROWB), rows = REG(s, R_ROWS);
    uint32_t dst = REG(s, R_CADDR), cap = REG(s, R_CCOUNT);
    uint32_t w[HPN_GRAFIT_MAXSTRIP], xoff[HPN_GRAFIT_MAXSTRIP];
    uint8_t *raster[HPN_GRAFIT_MAXPLANE] = { 0 };
    GBuf out[HPN_GRAFIT_MAXSTRIP] = { 0 };
    uint32_t i, p, r, end = 0, mode, off = 0;
    bool err = false, geom_ok = true;
    /* JPEG mode: /dev/jpeg2*/
    uint32_t tail = ctrl & CTRL_GRAFIT ? 0 : JPEG_TRAILER;

    /* one common strip width, strip i >= 1 starts at +0x10010 + 4i */
    for (i = 0; i < nstrip; i++) {
        w[i] = nstrip == 1 ? stride : REG(s, R_STRIPW);
        xoff[i] = i == 0 ? 0 : REG(s, R_STRIPW + 4 * i);
        if ((i && xoff[i] <= xoff[i - 1]) || xoff[i] + w[i] > stride) {
            geom_ok = false;
        }
        end = MAX(end, xoff[i] + w[i]);
    }
    for (i = 0; i < HPN_GRAFIT_MAXSTRIP; i++) {
        REG(s, R_STRIPOUT + 8 * i) = 0;
        REG(s, R_STRIPOUT + 8 * i + 4) = 0;
    }
    if (!geom_ok || end != stride || stride == 0 || rows == 0 ||
        (uint64_t)rows * stride * planes > HPN_GRAFIT_MAXIN ||
        stride > 0xffff || rows > 0xffff) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-grafit: bad geometry: "
                      "%u rows x 0x%x bytes x %u planes, strips end 0x%x\n",
                      rows, stride, planes, end);
        REG(s, R_STATUS) |= ST_ERR | ST_CDONE;
        trace_hpn_grafit_done(1, rows, stride, 0, 1);
        return;
    }
    for (p = 0; p < planes; p++) {
        raster[p] = g_malloc((size_t)rows * stride);
        for (r = 0; r < rows; r++) {
            dma_memory_read(&address_space_memory,
                            hpn_grafit_row_addr(s, p, r, stride),
                            raster[p] + (size_t)r * stride, stride,
                            MEMTXATTRS_UNSPECIFIED);
        }
    }

    for (mode = 0; mode < 2; mode++) {
        uint64_t total = 0;

        for (i = 0; i < nstrip; i++) {
            uint8_t *pix[HPN_GRAFIT_MAXPLANE];

            for (p = 0; p < planes; p++) {
                uint32_t rr;

                pix[p] = g_malloc((size_t)rows * w[i]);
                for (rr = 0; rr < rows; rr++) {
                    memcpy(pix[p] + (size_t)rr * w[i],
                           raster[p] + (size_t)rr * stride + xoff[i], w[i]);
                }
            }
            out[i].len = 0;
            qgf_encode(&out[i], pix, planes, w[i], xoff[i], rows, mode);
            total += ROUND_UP(out[i].len, 4) + tail;
            for (p = 0; p < planes; p++) {
                g_free(pix[p]);
            }
        }
        if (total <= cap) {
            break;
        }
        if (mode == 0) {
            qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-grafit: lossless "
                          "streams (0x%" PRIx64 " bytes) exceed capacity 0x%x, "
                          "using 4x4 means\n", total, cap);
        }
    }
    if (mode == 2) {
        err = true;
        mode = 1;
    }

    for (i = 0; i < nstrip; i++) {
        size_t len = out[i].len, plen = ROUND_UP(len, 4) + tail;
        static const uint8_t zero[4 + JPEG_TRAILER];

        if (off + plen > cap) {
            err = true;
        }
        trace_hpn_grafit_strip(i, w[i], dst + off, len, mode);
        if (!err) {
            dma_memory_write(&address_space_memory, dst + off, out[i].buf, len,
                             MEMTXATTRS_UNSPECIFIED);
            dma_memory_write(&address_space_memory, dst + off + len, zero,
                             plen - len, MEMTXATTRS_UNSPECIFIED);
            REG(s, R_STRIPOUT + 8 * i) = dst + off;
            REG(s, R_STRIPOUT + 8 * i + 4) = plen;
            off += plen;
        }
        g_free(out[i].buf);
    }
    if (err) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-grafit: output exceeds "
                      "capacity 0x%x\n", cap);
        off = cap;
        REG(s, R_STATUS) |= ST_ERR;
    }
    REG(s, R_CADDR) = dst + off;
    REG(s, R_CCOUNT) = cap - off;
    REG(s, R_STATUS) |= ST_CDONE | (tail ? ST_JPLANES : 0);
    trace_hpn_grafit_done(1, rows, stride, off, err);
    for (p = 0; p < planes; p++) {
        g_free(raster[p]);
    }
}

static void hpn_grafit_decompress(HPNeptuneGrafitState *s)
{
    uint32_t planes = hpn_grafit_planes(s);
    uint32_t bpp = (REG(s, BANK_RAS) >> 1) & 0xf;
    uint32_t bps = MAX(1u, bpp / planes);
    uint32_t stride = REG(s, R_ROWB) * bps, rows = REG(s, R_ROWS);
    uint32_t src = REG(s, R_CADDR), len = REG(s, R_CCOUNT);
    uint8_t *raster[HPN_GRAFIT_MAXPLANE] = { 0 };
    uint8_t *in;
    uint32_t p, r, x = 0;
    size_t pos = 0;
    bool err = false;

    if (stride == 0 || rows == 0 || len > HPN_GRAFIT_MAXIN ||
        (uint64_t)rows * stride * planes > HPN_GRAFIT_MAXIN) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-grafit: bad decompress "
                      "job %u rows x 0x%x, input 0x%x\n", rows, stride, len);
        REG(s, R_STATUS) |= ST_ERR | ST_DDONE;
        trace_hpn_grafit_done(0, rows, stride, 0, 1);
        return;
    }
    in = g_malloc(len ? len : 1);
    dma_memory_read(&address_space_memory, src, in, len,
                    MEMTXATTRS_UNSPECIFIED);
    for (p = 0; p < planes; p++) {
        raster[p] = g_malloc0((size_t)rows * stride);
    }
    while (x < stride && pos < len) {
        uint32_t x0 = x;
        uint32_t w = qgf_decode(in, len, &pos, raster, planes, stride, rows,
                                &x0);

        if (w == 0) {
            err = true;
            break;
        }
        x = x0 + w;
    }
    if (err || x != stride) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-grafit: %s at input byte "
                      "0x%zx (decoded width 0x%x of 0x%x)\n",
                      err ? "malformed stream" : "short stream", pos, x,
                      stride);
        err = true;
    }
    for (p = 0; p < planes; p++) {
        for (r = 0; r < rows; r++) {
            dma_memory_write(&address_space_memory,
                             hpn_grafit_row_addr(s, p, r, stride),
                             raster[p] + (size_t)r * stride, stride,
                             MEMTXATTRS_UNSPECIFIED);
        }
        g_free(raster[p]);
    }
    pos = MIN(pos, (size_t)len);
    REG(s, R_CADDR) = src + pos;
    REG(s, R_CCOUNT) = len - pos;
    REG(s, R_STATUS) |= ST_DDONE | (err ? ST_ERR : 0);
    trace_hpn_grafit_done(0, rows, stride, (uint32_t)pos, err);
    g_free(in);
}

static void hpn_grafit_complete(void *opaque)
{
    HPNeptuneGrafitState *s = opaque;
    uint32_t op = s->op;

    s->op = OP_IDLE;
    REG(s, R_CTRL) &= ~CTRL_GO;
    REG(s, R_ENG) &= ~ENG_EN;
    if (op == OP_COMPRESS) {
        hpn_grafit_compress(s);
    } else if (op == OP_DECOMPRESS) {
        hpn_grafit_decompress(s);
    }
    hpn_grafit_update_irq(s);
}

static void hpn_grafit_abort(HPNeptuneGrafitState *s, const char *why)
{
    if (s->op != OP_IDLE) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-grafit: job aborted (%s)\n",
                      why);
        timer_del(s->timer);
        s->op = OP_IDLE;
    }
    REG(s, R_CTRL) &= ~CTRL_GO;
    REG(s, R_ENG) &= ~ENG_EN;
}

static void hpn_grafit_try_start(HPNeptuneGrafitState *s)
{
    uint32_t ctrl = REG(s, R_CTRL);
    uint64_t bytes;
    bool compress;

    if (!(ctrl & CTRL_GO) || !(REG(s, R_ENG) & ENG_EN)) {
        return;
    }
    if (s->op != OP_IDLE) {
        qemu_log_mask(LOG_GUEST_ERROR, "hp-neptune-grafit: start while busy "
                      "ignored\n");
        return;
    }
    compress = ctrl & CTRL_COMPRESS;
    bytes = (uint64_t)REG(s, R_ROWB) * REG(s, R_ROWS) * hpn_grafit_planes(s);
    s->op = compress ? OP_COMPRESS : OP_DECOMPRESS;
    s->jobs++;
    trace_hpn_grafit_start(compress, ctrl, REG(s, R_ROWB), REG(s, R_ROWS),
                           REG(s, R_PLANE), REG(s, R_CADDR), REG(s, R_CCOUNT));
    timer_mod(s->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 10000 +
              MIN(bytes, (uint64_t)HPN_GRAFIT_MAXIN) * s->ns_per_byte);
}

static uint64_t hpn_grafit_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneGrafitState *s = opaque;
    uint32_t *p = hpn_grafit_reg(s, off);
    uint32_t v;

    if (!p) {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-grafit: read of +0x%" HWADDR_PRIx
                      "\n", off);
        return 0;
    }
    v = *p;
    if (off == R_ENG) {
        v = (v & ~ENG_BUSY) | (s->op != OP_IDLE ? ENG_BUSY : 0);
    } else if (off >= BANK_CMP && (off & 0x3fff) == 0) {
        v |= s->op == OP_IDLE ? CMP_IDLE : 0;
    }
    trace_hpn_grafit_read(off, v);
    return v;
}

static void hpn_grafit_write(void *opaque, hwaddr off, uint64_t val,
                             unsigned size)
{
    HPNeptuneGrafitState *s = opaque;
    uint32_t *p = hpn_grafit_reg(s, off);
    uint32_t v = val;

    trace_hpn_grafit_write(off, v);
    if (!p) {
        qemu_log_mask(LOG_UNIMP, "hp-neptune-grafit: write of +0x%" HWADDR_PRIx
                      " = 0x%x\n", off, v);
        return;
    }
    switch (off) {
    case R_STATUS:
        *p &= ~v;
        hpn_grafit_update_irq(s);
        return;
    case R_IEN:
        *p = v;
        hpn_grafit_update_irq(s);
        return;
    case R_RESET:
        *p = v;
        if (v & 3) {
            hpn_grafit_abort(s, "soft reset");
        }
        return;
    case R_ENG:
        *p = v & ~ENG_BUSY;
        if (v & ENG_RESET) {
            hpn_grafit_abort(s, "engine reset");
            return;
        }
        hpn_grafit_try_start(s);
        return;
    case R_CTRL:
        *p = v;
        hpn_grafit_try_start(s);
        return;
    default:
        *p = v;
        return;
    }
}

static const MemoryRegionOps hpn_grafit_ops = {
    .read = hpn_grafit_read,
    .write = hpn_grafit_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void hpn_grafit_reset(DeviceState *dev)
{
    HPNeptuneGrafitState *s = HP_NEPTUNE_GRAFIT(dev);

    timer_del(s->timer);
    memset(s->ras, 0, sizeof(s->ras));
    memset(s->top, 0, sizeof(s->top));
    memset(s->stat, 0, sizeof(s->stat));
    memset(s->cod, 0, sizeof(s->cod));
    memset(s->lut, 0, sizeof(s->lut));
    memset(s->cmp, 0, sizeof(s->cmp));
    s->op = OP_IDLE;
    s->jobs = 0;
    qemu_set_irq(s->irq, 0);
}

static void hpn_grafit_init(Object *obj)
{
    HPNeptuneGrafitState *s = HP_NEPTUNE_GRAFIT(obj);

    memory_region_init_io(&s->iomem, obj, &hpn_grafit_ops, s,
                          TYPE_HP_NEPTUNE_GRAFIT, HPN_GRAFIT_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_grafit_complete, s);
}

static const VMStateDescription vmstate_hpn_grafit = {
    .name = TYPE_HP_NEPTUNE_GRAFIT,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(ras, HPNeptuneGrafitState, BANK_RAS_N),
        VMSTATE_UINT32_ARRAY(top, HPNeptuneGrafitState, BANK_TOP_N),
        VMSTATE_UINT32_ARRAY(stat, HPNeptuneGrafitState, BANK_STAT_N),
        VMSTATE_UINT32_ARRAY(cod, HPNeptuneGrafitState, BANK_COD_N),
        VMSTATE_UINT32_ARRAY(lut, HPNeptuneGrafitState, BANK_LUT_N),
        VMSTATE_UINT32_2DARRAY(cmp, HPNeptuneGrafitState, 3, BANK_CMP_N),
        VMSTATE_UINT32(op, HPNeptuneGrafitState),
        VMSTATE_UINT32(jobs, HPNeptuneGrafitState),
        VMSTATE_TIMER_PTR(timer, HPNeptuneGrafitState),
        VMSTATE_END_OF_LIST()
    },
};

static const Property hpn_grafit_props[] = {
    DEFINE_PROP_UINT32("ns-per-byte", HPNeptuneGrafitState, ns_per_byte, 2),
};

static void hpn_grafit_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_legacy_reset(dc, hpn_grafit_reset);
    device_class_set_props(dc, hpn_grafit_props);
    dc->vmsd = &vmstate_hpn_grafit;
    dc->desc = "HP neptune Grafit image compression engine (/dev/grafit)";
}

static const TypeInfo hpn_grafit_info = {
    .name = TYPE_HP_NEPTUNE_GRAFIT,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneGrafitState),
    .instance_init = hpn_grafit_init,
    .class_init = hpn_grafit_class_init,
};

static void hpn_grafit_register_types(void)
{
    type_register_static(&hpn_grafit_info);
}

type_init(hpn_grafit_register_types)
