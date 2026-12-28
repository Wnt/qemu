/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Sigma Designs LaserView Plus: an ISA monochrome display, 1664 x 1200.
 *
 * Sigma Designs showed the LaserView in 1987: a 15" or 19" monitor with
 * its own card, for desktop publishing and CAD, on the PC and the Mac.
 * References:
 * - Macworld Expo 1987, Sigma's text: 1664 x 1200, not interlaced
 *   https://32by32.com/macworld-expo-1987-boston/
 * - the brochure
 *   https://www.thecomputerarchive.com/archivemain/Displays/CRT/LaserView%20Monitor.pdf
 * - the card (1988, ISA 16-bit, also Hercules), photos
 *   http://www.vgamuseum.info/index.php/cpu/item/385-sigma-designs-53c101-53c280a-laserview-plus
 * - XFree86 3.3.2 XF86_Mono(1), which drove it too
 *   https://manned.org/XF86_Mono/b5dece6a
 *
 * Worked out from the INTERACTIVE UNIX 2.2 X server for it (liblvp.a,
 * vtio.o). The card holds a 2048 x 2048 bitmap, 256 bytes a line (512K);
 * the screen shows x 384-2047, y 848-2047 of it. A 64K window, at A0000,
 * B0000, C0000, D0000 or E0000, has four 16K parts. Each part shows one
 * 16K unit of the bitmap. The ports decode A0, A10, A11, A14 and A15:
 *
 *   248h + n * 4000h   part n: bit 7 on, bits 4-0 the unit
 *   249h               bit 7: the window on
 *   4249h, 8249h, C249h  bit 7 of each: window code (bit 0, 1, 2);
 *                      the segment is 0Fh - code (5 = A0000 ... 1 = E0000)
 *   649h               bit 7: video on
 *   A48h, 4649h        written, meaning unknown; kept
 *
 * The card had a monitor of its own. With shared=on (the default) its
 * screen takes the VGA's window (the first graphic console) while its
 * video is on: Xlvp turns the video on while its VT is active, and off
 * when it quits or another VT comes up. shared=off: a console of its own,
 * a second monitor.
 *
 * Xlvp puts the window where the fifth field of its Xconfig display
 * string says (a to e: A0000 to E0000). The default, A0000, covers the
 * VGA's memory, and the window stays on if Xlvp quits without its
 * vt_close: use e. The INTERACTIVE UNIX kd driver maps only the VGA's
 * memory until E0000-EFFFF is in kdvmemtab (/etc/conf/pack.d/kd/space.c).
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "hw/isa/isa.h"
#include "migration/vmstate.h"
#include "system/memory.h"
#include "ui/console.h"

#define TYPE_LASERVIEW "laserview"
OBJECT_DECLARE_SIMPLE_TYPE(LaserViewState, LASERVIEW)

#define LV_VRAM_SIZE    (512 * KiB)
#define LV_STRIDE       256
#define LV_WIDTH        1664
#define LV_HEIGHT       1200
#define LV_X0           384
#define LV_Y0           848
#define LV_PART         (16 * KiB)

typedef struct LaserViewPort {
    MemoryRegion mr;
    struct LaserViewState *s;
    uint16_t port;
} LaserViewPort;

struct LaserViewState {
    ISADevice parent_obj;
    QemuConsole *con;
    MemoryRegion vram;
    MemoryRegion window;
    MemoryRegion part[4];
    LaserViewPort ports[12];
    uint16_t iobase;
    bool shared;
    bool showing;        /* shared: the LaserView is in the VGA's window */
    const GraphicHwOps *vga_ops;
    void *vga_hw;
    bool full_update;
    uint8_t bank[4];     /* 248h + n * 4000h */
    uint8_t ctl[4];      /* 249h + n * 4000h */
    uint8_t video;       /* 649h */
    uint8_t misc[2];     /* A48h, 4649h */
};

static hwaddr lv_window_base(LaserViewState *s)
{
    unsigned code = (s->ctl[1] >> 7) | ((s->ctl[2] >> 7) << 1) |
                    ((s->ctl[3] >> 7) << 2);

    if (code < 1 || code > 5) {
        return 0;
    }
    return (hwaddr)(0xf - code) << 16;
}

static void lv_update_window(LaserViewState *s)
{
    hwaddr base = lv_window_base(s);
    bool on = (s->ctl[0] & 0x80) && base;
    int n;

    memory_region_transaction_begin();
    for (n = 0; n < 4; n++) {
        memory_region_set_alias_offset(&s->part[n],
                                       (s->bank[n] & 0x1f) * LV_PART);
        memory_region_set_enabled(&s->part[n], s->bank[n] & 0x80);
    }
    if (on) {
        memory_region_set_address(&s->window, base);
    }
    memory_region_set_enabled(&s->window, on);
    memory_region_transaction_commit();
}

static unsigned lv_reg(hwaddr port, unsigned *n)
{
    *n = (port >> 14) & 3;
    return port & 0xc01;  /* A11, A10, A0 */
}

static uint64_t lv_port_read(void *opaque, hwaddr addr, unsigned size)
{
    LaserViewPort *p = opaque;
    LaserViewState *s = p->s;
    unsigned n, reg = lv_reg(p->port + addr, &n);

    switch (reg) {
    case 0x000:
        return s->bank[n];
    case 0x001:
        return s->ctl[n];
    case 0x401:
        return n == 0 ? s->video : n == 1 ? s->misc[1] : 0xff;
    case 0x800:
        return n == 0 ? s->misc[0] : 0xff;
    }
    return 0xff;
}

static void lv_port_write(void *opaque, hwaddr addr, uint64_t val,
                          unsigned size)
{
    LaserViewPort *p = opaque;
    LaserViewState *s = p->s;
    unsigned n, reg = lv_reg(p->port + addr, &n);

    switch (reg) {
    case 0x000:
        s->bank[n] = val;
        lv_update_window(s);
        break;
    case 0x001:
        s->ctl[n] = val;
        lv_update_window(s);
        break;
    case 0x401:
        if (n == 0) {
            s->video = val;
            s->full_update = true;
        } else if (n == 1) {
            s->misc[1] = val;
        }
        break;
    case 0x800:
        if (n == 0) {
            s->misc[0] = val;
        }
        break;
    }
}

static const MemoryRegionOps lv_port_ops = {
    .read = lv_port_read,
    .write = lv_port_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 1 },
};

static void lv_invalidate(void *opaque)
{
    LaserViewState *s = opaque;

    s->full_update = true;
}

static bool lv_update_display(void *opaque)
{
    LaserViewState *s = opaque;
    DisplaySurface *surface = qemu_console_surface(s->con);
    const uint8_t *vram = memory_region_get_ram_ptr(&s->vram);
    DirtyBitmapSnapshot *snap = NULL;
    bool full = s->full_update;
    int y, y_start = -1;

    if (surface_width(surface) != LV_WIDTH ||
        surface_height(surface) != LV_HEIGHT) {
        qemu_console_resize(s->con, LV_WIDTH, LV_HEIGHT);
        surface = qemu_console_surface(s->con);
        full = true;
    }
    if (!full) {
        snap = memory_region_snapshot_and_clear_dirty(&s->vram,
                                                      LV_Y0 * LV_STRIDE,
                                                      LV_HEIGHT * LV_STRIDE,
                                                      DIRTY_MEMORY_VGA);
    }
    for (y = 0; y < LV_HEIGHT; y++) {
        hwaddr line = (hwaddr)(LV_Y0 + y) * LV_STRIDE;
        uint32_t *d;
        const uint8_t *p;
        int x;

        if (!full &&
            !memory_region_snapshot_get_dirty(&s->vram, snap, line,
                                              LV_STRIDE)) {
            if (y_start >= 0) {
                qemu_console_update(s->con, 0, y_start, LV_WIDTH, y - y_start);
                y_start = -1;
            }
            continue;
        }
        if (y_start < 0) {
            y_start = y;
        }
        d = (uint32_t *)((uint8_t *)surface_data(surface) +
                         y * surface_stride(surface));
        p = vram + line + LV_X0 / 8;
        for (x = 0; x < LV_WIDTH / 8; x++) {
            uint8_t v = (s->video & 0x80) ? p[x] : 0;
            int b;

            for (b = 7; b >= 0; b--) {
                *d++ = (v >> b) & 1 ? 0xffffffff : 0xff000000;
            }
        }
    }
    if (y_start >= 0) {
        qemu_console_update(s->con, 0, y_start, LV_WIDTH, LV_HEIGHT - y_start);
    }
    g_free(snap);
    s->full_update = false;
    return true;
}

static const GraphicHwOps lv_ops = {
    .invalidate = lv_invalidate,
    .gfx_update = lv_update_display,
};

/* shared=on: the VGA's console calls these, and the VGA's own when off. */
static bool lv_shared_on(LaserViewState *s)
{
    bool on = s->video & 0x80;

    if (on != s->showing) {
        s->showing = on;
        s->full_update = true;
        if (!on && s->vga_ops->invalidate) {
            s->vga_ops->invalidate(s->vga_hw);   /* resize, redraw */
        }
    }
    return on;
}

static int lv_shared_get_flags(void *opaque)
{
    LaserViewState *s = opaque;

    return s->vga_ops->get_flags ? s->vga_ops->get_flags(s->vga_hw) : 0;
}

static void lv_shared_invalidate(void *opaque)
{
    LaserViewState *s = opaque;

    s->full_update = true;
    if (s->vga_ops->invalidate) {
        s->vga_ops->invalidate(s->vga_hw);
    }
}

static bool lv_shared_update(void *opaque)
{
    LaserViewState *s = opaque;

    if (lv_shared_on(s)) {
        return lv_update_display(s);
    }
    return s->vga_ops->gfx_update ? s->vga_ops->gfx_update(s->vga_hw) : true;
}

static void lv_shared_text_update(void *opaque, uint32_t *text)
{
    LaserViewState *s = opaque;

    if (!lv_shared_on(s) && s->vga_ops->text_update) {
        s->vga_ops->text_update(s->vga_hw, text);
    }
}

static void lv_shared_ui_info(void *opaque, uint32_t head, QemuUIInfo *info)
{
    LaserViewState *s = opaque;

    if (s->vga_ops->ui_info) {
        s->vga_ops->ui_info(s->vga_hw, head, info);
    }
}

static void lv_shared_gl_block(void *opaque, bool block)
{
    LaserViewState *s = opaque;

    if (s->vga_ops->gl_block) {
        s->vga_ops->gl_block(s->vga_hw, block);
    }
}

static bool lv_shared_cursor_state(void *opaque, QemuCursorState *cs)
{
    LaserViewState *s = opaque;

    return !s->showing && s->vga_ops->cursor_state &&
           s->vga_ops->cursor_state(s->vga_hw, cs);
}

static const GraphicHwOps lv_shared_ops = {
    .get_flags = lv_shared_get_flags,
    .invalidate = lv_shared_invalidate,
    .gfx_update = lv_shared_update,
    .text_update = lv_shared_text_update,
    .ui_info = lv_shared_ui_info,
    .gl_block = lv_shared_gl_block,
    .cursor_state = lv_shared_cursor_state,
};

static QemuConsole *lv_vga_console(void)
{
    QemuConsole *con;
    int i;

    for (i = 0; (con = qemu_console_lookup_by_index(i)); i++) {
        if (qemu_console_is_graphic(con)) {
            return con;
        }
    }
    return NULL;
}

static void lv_reset(DeviceState *dev)
{
    LaserViewState *s = LASERVIEW(dev);

    memset(s->bank, 0, sizeof(s->bank));
    memset(s->ctl, 0, sizeof(s->ctl));
    memset(s->misc, 0, sizeof(s->misc));
    s->video = 0;
    s->full_update = true;
    lv_update_window(s);
}

static void lv_realize(DeviceState *dev, Error **errp)
{
    LaserViewState *s = LASERVIEW(dev);
    ISADevice *isa = ISA_DEVICE(dev);
    Object *obj = OBJECT(dev);
    char name[32];
    int n;

    if (s->iobase & 0x3c01) {
        error_setg(errp, "laserview: iobase must be even, below 0x400");
        return;
    }
    if (!memory_region_init_ram(&s->vram, obj, "laserview.vram",
                                LV_VRAM_SIZE, errp)) {
        return;
    }
    memory_region_set_log(&s->vram, true, DIRTY_MEMORY_VGA);

    /* Above the VGA's A0000-BFFFF (priority 1) while it is on. */
    memory_region_init(&s->window, obj, "laserview.window", 64 * KiB);
    for (n = 0; n < 4; n++) {
        snprintf(name, sizeof(name), "laserview.part%d", n);
        memory_region_init_alias(&s->part[n], obj, name, &s->vram, 0,
                                 LV_PART);
        memory_region_add_subregion(&s->window, n * LV_PART, &s->part[n]);
    }
    memory_region_add_subregion_overlap(isa_address_space(isa), 0xa0000,
                                        &s->window, 2);
    memory_region_set_enabled(&s->window, false);

    /* 248h-249h, 648h-649h and A48h-A49h, each with A14-A15 = 0-3. */
    for (n = 0; n < ARRAY_SIZE(s->ports); n++) {
        LaserViewPort *p = &s->ports[n];

        p->s = s;
        p->port = s->iobase + (n % 3) * 0x400 + (n / 3) * 0x4000;
        memory_region_init_io(&p->mr, obj, &lv_port_ops, p, "laserview", 2);
        memory_region_add_subregion(isa_address_space_io(isa), p->port,
                                    &p->mr);
    }
    s->con = s->shared ? lv_vga_console() : NULL;
    if (s->con) {
        /* The VGA, made before this card, keeps its console: take turns. */
        qemu_graphic_console_get_hwops(s->con, &s->vga_ops, &s->vga_hw);
        qemu_graphic_console_set_hwops(s->con, &lv_shared_ops, s);
    } else {
        s->con = qemu_graphic_console_create(dev, 0, &lv_ops, s);
        qemu_console_resize(s->con, LV_WIDTH, LV_HEIGHT);
    }
    s->full_update = true;
}

static int lv_post_load(void *opaque, int version_id)
{
    LaserViewState *s = opaque;

    lv_update_window(s);
    s->full_update = true;
    s->showing = !(s->video & 0x80);   /* shared: switch at the next update */
    return 0;
}

static const VMStateDescription lv_vmstate = {
    .name = TYPE_LASERVIEW,
    .version_id = 1,
    .post_load = lv_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_ARRAY(bank, LaserViewState, 4),
        VMSTATE_UINT8_ARRAY(ctl, LaserViewState, 4),
        VMSTATE_UINT8(video, LaserViewState),
        VMSTATE_UINT8_ARRAY(misc, LaserViewState, 2),
        VMSTATE_END_OF_LIST()
    }
};

static const Property lv_properties[] = {
    DEFINE_PROP_UINT16("iobase", LaserViewState, iobase, 0x248),
    DEFINE_PROP_BOOL("shared", LaserViewState, shared, true),
};

static void lv_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = lv_realize;
    dc->vmsd = &lv_vmstate;
    device_class_set_legacy_reset(dc, lv_reset);
    device_class_set_props(dc, lv_properties);
    set_bit(DEVICE_CATEGORY_DISPLAY, dc->categories);
}

static const TypeInfo lv_info = {
    .name = TYPE_LASERVIEW,
    .parent = TYPE_ISA_DEVICE,
    .instance_size = sizeof(LaserViewState),
    .class_init = lv_class_init,
};

static void lv_register_types(void)
{
    type_register_static(&lv_info);
}

type_init(lv_register_types)
