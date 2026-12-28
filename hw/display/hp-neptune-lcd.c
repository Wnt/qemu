/*
 * HP "neptune" SoC (Color LaserJet MFP M477) LCD controller, driving the
 * 4.3-inch 480x272 colour panel.
 *
 * Not an ARM PL110/PL111: nothing reads PrimeCell ids and the register
 * layout differs. Two blocks (offsets below are from each block's base;
 * 32-bit registers, big-endian as the BE8 firmware sees them; V = seen in
 * code, I = inferred):
 *
 * Timing generator, 0xE0D00000.
 * Written as 16-bit halves with read-modify-write,
 * only when "new style" config 9 = 1:
 *   +0x00 HTOTAL<<16 | HACTIVE          = 525 | 480   (V)
 *   +0x04 HSYNC_START<<16 | HSYNC_W     = 496 | 16    (V)
 *   +0x08 VSYNC_W<<16 | VTOTAL          0x00080120 = 8 | 288     (V)
 *   +0x0c VSTART<<16 | VACTIVE          0x00000110 = 0 | 272     (V)
 *   +0x10 VSYNC_START<<16 | CTRL        0x0116xxxx = 278; bit 0 = timing
 *                                       enable (stage 2 sets it 1 G insns
 *                                       after programming), bits 13,4,3..1
 *                                       from the firmware (all 0 here) (V)
 *   +0x18 0x29 or 0x2f (I: output bus mode), +0x1c lo 6 / 0x18 / 0x24,
 *   +0x20 hi same (I: data width / swizzle), +0x34,
 *   +0x54/+0x58/+0x5c panel interface bit fields:
 *   stored only.
 *
 * Display DMA, 0xE0D0E000:
 *   +0x04 line size seen by the panel (0x5a0 = 480*3 in stage 2, 480 in
 *         main), stored only (V)
 *   +0x18 active lines (0x110 = 272) (V)
 *   +0x20 DMA enable: 0 at stage 2 start, 1 when the splash is
 *         set up (V)
 *   +0x28 source bytes per line
 *         (V)
 *   +0x30 pixel clock divider (only in "old style" mode), +0x34/+0x38 6
 *         (0x18 / 0x24 on other panels), +0x50 1: stored only
 *   +0x3c source pixel format (V):
 *         0x0 24 bpp packed, 0x1 16 bpp, 0x8 12 bpp, 0xc 1 bpp, 0xd 2 bpp,
 *         0xf 4 bpp (the last three through the LUT)
 *   +0x1008..+0x102c plane registers, zeroed at init (V):
 *   +0x1008 top band buffer
 *           (V)
 *   +0x100c left band buffer, stored only (0 on the M477 screens)
 *   +0x1010 frame buffer bus address (stage 2: 0x40080480, the uncached
 *           RAM alias; main: its buffer + 0x40000000): the middle band (V)
 *   +0x1014 the middle band's next page
 *           (V).
 *           The middle band is a window on a canvas of screen-sized
 *           pages; see +0x1028.
 *   +0x1018 stored only (0 on every M477 screen tried)
 *   +0x101c bottom band buffer (0 = none) (V)
 *   +0x1020 band split: middle lines << 12 | top lines;
 *           bottom lines = active lines - both (V). The display shows
 *           rows [0, top) of the top buffer, then rows [0, middle) of the
 *           middle buffer, then rows [0, rest) of the bottom buffer; all
 *           bands share format and stride (I). 0 (stage 2) = the middle
 *           buffer over the whole height.
 *   +0x1028 scroll offset of the middle band in bytes.
 *           A whole number of lines scrolls down: the
 *           band starts that many lines further in the middle buffer and
 *           runs on into the next page, which follows it in memory (I).
 *           The rest scrolls sideways, n*3 for n pixels: a display line
 *           is the rest of the line in the middle buffer, then the start
 *           of the same line in the next page (V on the home screen's
 *           tray: canvas 960 pixels, scroll 0x4ad = 399 pixels after a
 *           swipe, tiles Copy/Scan/Jobs/Fax in the middle buffer and
 *           USB/Supplies/Apps/Setup at the same lines of the next page).
 *           With no next page (0) the line reads on in the middle buffer.
 *   +0x1030 bit 11 set by stage 2, stored only
 *   +0x1800..+0x182c colour LUT for 1/2/4 bpp:
 *           3 channels (R, G, B, I)
 *           of 16 bytes in memory (big-endian) order. A pixel p of b bits
 *           uses byte 16 - 2^b + p of each channel, i.e. the palette is
 *           right-aligned in the 16 bytes (I). Stage 2 loads the static
 * x 3: 1-bpp pixel 0 = byte 14
 *           = 0xff white, pixel 1 = byte 15 = 0x00 black. Checked on the
 *           splash: set bits are the ink of the HP logo (white "hp" in a
 *           dark disc) and of the ENERGY STAR mark (white lettering in a
 *           dark bar), as in both marks' standard artwork; the opposite
 *           order would draw them as negatives.
 *
 * No status bits are polled and no interrupt is used: main's scrolling
 * runs from timer 0xbc. Every register
 * reads back what was written, exactly as the MMIO logger's default "echo"
 * that answered this range before, so the guest sees no difference.
 *
 * Display: a graphic console. Every gfx_update (display refresh or QMP
 * screendump) renders the whole frame from guest memory when both the
 * timing generator (+0x10 bit 0) and the DMA (+0x20 bit 0) are enabled,
 * otherwise shows black. The frame is read only if it lies entirely in
 * RAM. Rendering reads guest memory and changes no guest-visible state, no
 * timer is used: guest execution is independent of the display.
 * By default the whole frame is then announced as changed, 30 times a
 * second with a display attached, whatever the panel shows. With property
 * dirty-rows=on each rendered row is compared with the row on the surface
 * and only runs of rows that differ are announced (none on an idle
 * panel), so a display that sends what changed (-display dbus to a
 * streaming daemon) is quiet while the picture stands still. The surface
 * holds the same pixels either way. Read-only counters: update-rows (rows
 * announced by the last update), updates (updates that announced any).
 * Bit order of sub-byte pixels: most significant first (I).
 * 24 bpp: bytes R, G, B in memory order (I).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/core/sysbus.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "ui/console.h"
#include "hw/display/hp-neptune-lcd.h"
#include "trace.h"

/* timing generator */
#define TG_H        (0x00 / 4)
#define TG_VACT     (0x0c / 4)
#define TG_CTRL     (0x10 / 4)
/* display DMA */
#define DMA_LINES   (0x18 / 4)
#define DMA_EN      (0x20 / 4)
#define DMA_STRIDE  (0x28 / 4)
#define DMA_FMT     (0x3c / 4)
#define DMA_TOP     (0x1008 / 4)
#define DMA_BASE    (0x1010 / 4)
#define DMA_NEXT    (0x1014 / 4)
#define DMA_BOTTOM  (0x101c / 4)
#define DMA_SPLIT   (0x1020 / 4)
#define DMA_SCROLL  (0x1028 / 4)
#define DMA_LUT     (0x1800 / 4)

enum {
    FMT_RGB888 = 0x0,
    FMT_RGB565 = 0x1,
    FMT_RGB444 = 0x8,
    FMT_LUT1 = 0xc,
    FMT_LUT2 = 0xd,
    FMT_LUT4 = 0xf,
};

static int hpn_lcd_bpp(uint32_t fmt)
{
    switch (fmt) {
    case FMT_RGB888: return 24;
    case FMT_RGB565: return 16;
    case FMT_RGB444: return 16;
    case FMT_LUT1: return 1;
    case FMT_LUT2: return 2;
    case FMT_LUT4: return 4;
    default: return 0;
    }
}

static void hpn_lcd_dims(HPNeptuneLCDState *s, int *w, int *h)
{
    int ww = s->tg[TG_H] & 0xffff;
    int hh = s->dma[DMA_LINES] & 0xffff;

    if (!hh) {
        hh = s->tg[TG_VACT] & 0xffff;
    }
    if (ww <= 0 || ww > HPN_LCD_MAX_DIM) {
        ww = HPN_LCD_DEF_WIDTH;
    }
    if (hh <= 0 || hh > HPN_LCD_MAX_DIM) {
        hh = HPN_LCD_DEF_HEIGHT;
    }
    *w = ww;
    *h = hh;
}

/* true if [addr, addr+len) lies in one RAM region (no MMIO side effects) */
static bool hpn_lcd_in_ram(hwaddr addr, uint64_t len)
{
    MemoryRegionSection sec;
    bool ok;

    sec = memory_region_find(get_system_memory(), addr, len);
    if (!sec.mr) {
        return false;
    }
    ok = memory_region_is_ram(sec.mr) && int128_get64(sec.size) >= len;
    memory_region_unref(sec.mr);
    return ok;
}

/* channel bytes of LUT byte index idx (0..15, memory order) */
static uint32_t hpn_lcd_lut(HPNeptuneLCDState *s, unsigned idx)
{
    uint32_t rgb = 0;

    for (int c = 0; c < 3; c++) {
        uint32_t wd = s->dma[DMA_LUT + 4 * c + (idx & 15) / 4];

        rgb = (rgb << 8) | ((wd >> (8 * (3 - (idx & 3)))) & 0xff);
    }
    return rgb;
}

static void hpn_lcd_draw_line(HPNeptuneLCDState *s, uint32_t fmt, int bpp,
                              const uint8_t *src, uint32_t *dst, int w)
{
    switch (fmt) {
    case FMT_RGB888:
        for (int x = 0; x < w; x++, src += 3) {
            dst[x] = (src[0] << 16) | (src[1] << 8) | src[2];
        }
        break;
    case FMT_RGB565:
        for (int x = 0; x < w; x++, src += 2) {
            uint32_t v = (src[0] << 8) | src[1];
            uint32_t r = (v >> 11) & 0x1f, g = (v >> 5) & 0x3f, b = v & 0x1f;

            dst[x] = (((r << 3) | (r >> 2)) << 16) |
                     (((g << 2) | (g >> 4)) << 8) | ((b << 3) | (b >> 2));
        }
        break;
    case FMT_RGB444:
        for (int x = 0; x < w; x++, src += 2) {
            uint32_t v = (src[0] << 8) | src[1];

            dst[x] = (((v >> 8) & 0xf) * 0x110000) |
                     (((v >> 4) & 0xf) * 0x1100) | ((v & 0xf) * 0x11);
        }
        break;
    default: {                          /* 1/2/4 bpp through the LUT */
        uint32_t pal[16];
        unsigned mask = (1u << bpp) - 1;

        for (unsigned i = 0; i <= mask; i++) {
            pal[i] = hpn_lcd_lut(s, 16 - (mask + 1) + i);
        }
        for (int x = 0; x < w; x++) {
            unsigned bit = x * bpp;
            unsigned sh = 8 - bpp - (bit & 7);

            dst[x] = pal[(src[bit >> 3] >> sh) & mask];
        }
        break;
    }
    }
}

static bool hpn_lcd_update(void *opaque)
{
    HPNeptuneLCDState *s = opaque;
    DisplaySurface *surface;
    int w, h, bpp;
    uint32_t fmt, stride;
    uint64_t need, total, here;
    hwaddr base, next, band_base[3];
    int band_end[3];
    bool active, ok, band_ok[3];
    int run = -1;               /* first row of a run of changed rows */
    uint32_t rows = 0;

    hpn_lcd_dims(s, &w, &h);
    surface = qemu_console_surface(s->con);
    if (!surface || surface_width(surface) != w ||
        surface_height(surface) != h) {
        qemu_console_resize(s->con, w, h);
        surface = qemu_console_surface(s->con);
        s->full = true;
    }
    if (surface_bits_per_pixel(surface) != 32) {
        return true;
    }
    if (s->dirty_rows && s->rowbuf_w < w) {
        g_free(s->rowbuf);
        s->rowbuf = g_new(uint32_t, w);
        s->rowbuf_w = w;
    }

    fmt = s->dma[DMA_FMT] & 0xf;
    bpp = hpn_lcd_bpp(fmt);
    active = (s->tg[TG_CTRL] & 1) && (s->dma[DMA_EN] & 1) && bpp;
    need = ((uint64_t)w * bpp + 7) / 8;
    stride = s->dma[DMA_STRIDE];
    if (!stride) {
        stride = need;
    }
    base = (hwaddr)(uint32_t)(s->dma[DMA_BASE] + s->dma[DMA_SCROLL]);
    /*
     * Middle band scrolled sideways: `here` bytes of a line come from the
     * middle buffer, the rest from the same line of the next page (+0x1014).
     */
    here = need;
    next = 0;
    if (s->dma[DMA_NEXT] && need <= stride &&
        s->dma[DMA_SCROLL] % stride > stride - need) {
        uint32_t col = s->dma[DMA_SCROLL] % stride;

        here = stride - col;
        next = (hwaddr)(uint32_t)(s->dma[DMA_NEXT] + s->dma[DMA_SCROLL] - col);
    }
    /* bands: top (+0x1008), middle (+0x1010 + scroll), bottom (+0x101c) */
    band_base[0] = (hwaddr)s->dma[DMA_TOP];
    band_base[1] = base;
    band_base[2] = (hwaddr)s->dma[DMA_BOTTOM];
    if (s->dma[DMA_SPLIT]) {
        band_end[0] = MIN((int)(s->dma[DMA_SPLIT] & 0xfff), h);
        band_end[1] = MIN(band_end[0] +
                          (int)((s->dma[DMA_SPLIT] >> 12) & 0xfff), h);
    } else {
        band_end[0] = 0;
        band_end[1] = h;
    }
    band_end[2] = h;
    ok = active;
    for (int b = 0; b < 3; b++) {
        int lines = band_end[b] - (b ? band_end[b - 1] : 0);

        total = (uint64_t)stride * (lines > 0 ? lines - 1 : 0);
        band_ok[b] = active && lines > 0 && band_base[b] &&
                     hpn_lcd_in_ram(band_base[b],
                                    total + (b == 1 ? here : need));
        if (b == 1 && here < need) {
            band_ok[b] = band_ok[b] &&
                         hpn_lcd_in_ram(next, total + need - here);
        }
    }

    if (ok && s->line_size < need) {
        g_free(s->line);
        s->line = g_malloc(need);
        s->line_size = need;
    }
    for (int y = 0; y < h; y++) {
        uint32_t *dst = (uint32_t *)((uint8_t *)surface_data(surface) +
                                     (size_t)y * surface_stride(surface));
        uint32_t *out = s->dirty_rows ? s->rowbuf : dst;

        int b = y < band_end[0] ? 0 : y < band_end[1] ? 1 : 2;
        int row = y - (b ? band_end[b - 1] : 0);

        if (!band_ok[b]) {
            memset(out, 0, (size_t)w * 4);
        } else {
            address_space_read(&address_space_memory,
                               band_base[b] + (hwaddr)row * stride,
                               MEMTXATTRS_UNSPECIFIED, s->line,
                               b == 1 ? here : need);
            if (b == 1 && here < need) {
                address_space_read(&address_space_memory,
                                   next + (hwaddr)row * stride,
                                   MEMTXATTRS_UNSPECIFIED, s->line + here,
                                   need - here);
            }
            hpn_lcd_draw_line(s, fmt, bpp, s->line, out, w);
        }
        if (!s->dirty_rows) {
            continue;
        }
        if (s->full || memcmp(dst, out, (size_t)w * 4)) {
            memcpy(dst, out, (size_t)w * 4);
            rows++;
            if (run < 0) {
                run = y;
            }
        } else if (run >= 0) {
            qemu_console_update(s->con, 0, run, w, y - run);
            run = -1;
        }
    }
    trace_hpn_lcd_update(w, h, fmt, base, stride, ok);
    if (!s->dirty_rows) {
        qemu_console_update(s->con, 0, 0, w, h);
        rows = h;
    } else if (run >= 0) {
        qemu_console_update(s->con, 0, run, w, h - run);
    }
    s->full = false;
    s->upd_rows = rows;
    if (rows) {
        s->upd_count++;
    }
    return true;
}

static void hpn_lcd_invalidate(void *opaque)
{
    HPNeptuneLCDState *s = opaque;

    /* without dirty-rows every update announces the whole frame anyway */
    s->full = true;
}

static const GraphicHwOps hpn_lcd_gfx_ops = {
    .invalidate = hpn_lcd_invalidate,
    .gfx_update = hpn_lcd_update,
};

/* registers are plain storage; sub-word accesses use big-endian lanes */
static uint64_t hpn_lcd_rd(uint32_t *regs, hwaddr off, unsigned size)
{
    uint32_t v = regs[off >> 2];
    unsigned sh = (4 - (off & 3) - size) * 8;

    return size == 4 ? v : (v >> sh) & ((1u << (size * 8)) - 1);
}

static void hpn_lcd_wr(uint32_t *regs, hwaddr off, uint64_t val,
                       unsigned size)
{
    uint32_t *r = &regs[off >> 2];

    if (size == 4) {
        *r = val;
    } else {
        unsigned sh = (4 - (off & 3) - size) * 8;
        uint32_t m = ((1u << (size * 8)) - 1) << sh;

        *r = (*r & ~m) | (((uint32_t)val << sh) & m);
    }
}

static uint64_t hpn_lcd_tg_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneLCDState *s = opaque;
    uint64_t v = hpn_lcd_rd(s->tg, off, size);

    trace_hpn_lcd_read("tg", off, v);
    return v;
}

static void hpn_lcd_tg_write(void *opaque, hwaddr off, uint64_t v,
                             unsigned size)
{
    HPNeptuneLCDState *s = opaque;

    trace_hpn_lcd_write("tg", off, v);
    hpn_lcd_wr(s->tg, off, v, size);
}

static uint64_t hpn_lcd_dma_read(void *opaque, hwaddr off, unsigned size)
{
    HPNeptuneLCDState *s = opaque;
    uint64_t v = hpn_lcd_rd(s->dma, off, size);

    trace_hpn_lcd_read("dma", off, v);
    return v;
}

static void hpn_lcd_dma_write(void *opaque, hwaddr off, uint64_t v,
                              unsigned size)
{
    HPNeptuneLCDState *s = opaque;

    trace_hpn_lcd_write("dma", off, v);
    hpn_lcd_wr(s->dma, off, v, size);
}

static const MemoryRegionOps hpn_lcd_tg_ops = {
    .read = hpn_lcd_tg_read,
    .write = hpn_lcd_tg_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
};

static const MemoryRegionOps hpn_lcd_dma_ops = {
    .read = hpn_lcd_dma_read,
    .write = hpn_lcd_dma_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
};

static void hpn_lcd_reset(DeviceState *dev)
{
    HPNeptuneLCDState *s = HP_NEPTUNE_LCD(dev);

    memset(s->tg, 0, sizeof(s->tg));
    memset(s->dma, 0, sizeof(s->dma));
}

static void hpn_lcd_init(Object *obj)
{
    HPNeptuneLCDState *s = HP_NEPTUNE_LCD(obj);

    memory_region_init_io(&s->tg_iomem, obj, &hpn_lcd_tg_ops, s,
                          TYPE_HP_NEPTUNE_LCD ".tg", HPN_LCD_TG_SIZE);
    memory_region_init_io(&s->dma_iomem, obj, &hpn_lcd_dma_ops, s,
                          TYPE_HP_NEPTUNE_LCD ".dma", HPN_LCD_DMA_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->tg_iomem);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->dma_iomem);
    object_property_add_uint32_ptr(obj, "update-rows", &s->upd_rows,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "updates", &s->upd_count,
                                   OBJ_PROP_FLAG_READ);
}

static void hpn_lcd_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneLCDState *s = HP_NEPTUNE_LCD(dev);

    s->con = qemu_graphic_console_create(dev, 0, &hpn_lcd_gfx_ops, s);
    qemu_console_resize(s->con, HPN_LCD_DEF_WIDTH, HPN_LCD_DEF_HEIGHT);
    s->full = true;
}

static void hpn_lcd_finalize(Object *obj)
{
    HPNeptuneLCDState *s = HP_NEPTUNE_LCD(obj);

    g_free(s->line);
    g_free(s->rowbuf);
}

static const Property hpn_lcd_props[] = {
    DEFINE_PROP_BOOL("dirty-rows", HPNeptuneLCDState, dirty_rows, false),
};

static const VMStateDescription vmstate_hpn_lcd = {
    .name = TYPE_HP_NEPTUNE_LCD,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(tg, HPNeptuneLCDState, HPN_LCD_TG_SIZE / 4),
        VMSTATE_UINT32_ARRAY(dma, HPNeptuneLCDState, HPN_LCD_DMA_SIZE / 4),
        VMSTATE_END_OF_LIST()
    },
};

static void hpn_lcd_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = hpn_lcd_realize;
    device_class_set_legacy_reset(dc, hpn_lcd_reset);
    device_class_set_props(dc, hpn_lcd_props);
    dc->vmsd = &vmstate_hpn_lcd;
    dc->desc = "HP neptune LCD controller (480x272 panel)";
}

static const TypeInfo hpn_lcd_info = {
    .name = TYPE_HP_NEPTUNE_LCD,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneLCDState),
    .instance_init = hpn_lcd_init,
    .instance_finalize = hpn_lcd_finalize,
    .class_init = hpn_lcd_class_init,
};

static void hpn_lcd_register_types(void)
{
    type_register_static(&hpn_lcd_info);
}

type_init(hpn_lcd_register_types)
