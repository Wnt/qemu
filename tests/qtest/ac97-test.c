/*
 * QTest testcase for AC97
 *
 * Copyright (c) 2014 SUSE LINUX Products GmbH
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qemu/module.h"
#include "libqos/qgraph.h"
#include "libqos/pci.h"

typedef struct QAC97 QAC97;

struct QAC97 {
    QOSGraphObject obj;
    QPCIDevice dev;
};

static void *ac97_get_driver(void *obj, const char *interface)
{
    QAC97 *ac97 = obj;

    if (!g_strcmp0(interface, "pci-device")) {
        return &ac97->dev;
    }

    fprintf(stderr, "%s not present in ac97\n", interface);
    g_assert_not_reached();
}

static void *ac97_create(void *pci_bus, QGuestAllocator *alloc, void *addr)
{
    QAC97 *ac97 = g_new0(QAC97, 1);
    QPCIBus *bus = pci_bus;

    qpci_device_init(&ac97->dev, bus, addr);
    ac97->obj.get_driver = ac97_get_driver;
    return &ac97->obj;
}

/*
 * This is rather a test of the audio subsystem and not an AC97 test. Test if
 * the audio subsystem can handle a 44100/1 upsample ratio. For some time this
 * used to trigger QEMU aborts.
 */
static void ac97_playback_upsample(void *obj, void *data, QGuestAllocator *alloc)
{
    QAC97 *ac97 = obj;
    QPCIDevice *dev = &ac97->dev;
    QPCIBar bar0;

    qpci_device_enable(dev);
    bar0 = qpci_iomap(dev, 0, NULL);
    /* IOBAR0 offset 0x2c: PCM Front DAC Rate */
    qpci_io_writew(dev, bar0, 0x2c, 0x1);
}

/*
 * This test is similar to the playback upsample test. QEMU shouldn't abort if
 * asked for a 1/44100 downsample ratio.
 */
static void ac97_record_downsample(void *obj, void *data, QGuestAllocator *alloc)
{
    QAC97 *ac97 = obj;
    QPCIDevice *dev = &ac97->dev;
    QPCIBar bar0;

    qpci_device_enable(dev);
    bar0 = qpci_iomap(dev, 0, NULL);
    /* IOBAR0 offset 0x32: PCM L/R ADC Rate */
    qpci_io_writew(dev, bar0, 0x32, 0x1);
}

/* Native audio bus master (IOBAR1): the PCM out registers */
#define PO_BDBAR 0x10
#define PO_CIV   0x14
#define PO_LVI   0x15
#define PO_SR    0x16
#define PO_PICB  0x18
#define PO_CR    0x1b
#define CR_RPBM  0x01
#define CR_RR    0x02
#define CR_START (0x10 | 0x04 | CR_RPBM) /* IOCE, LVBIE, RPBM */

/*
 * CR written again with RPBM still set must not move the engine to the next
 * buffer: Windows 98's AC97 drivers (Microsoft's sample driver and the codec
 * vendors' drivers built on it) rewrite CR after each new LVI, and every
 * rewrite used to skip the buffer being played. A pause (RPBM cleared without
 * a reset) resumes in the same buffer. The audio timer doesn't run here (the
 * virtual clock stands still), so nothing is transferred meanwhile.
 */
static void ac97_playback_cr_rewrite(void *obj, void *data,
                                     QGuestAllocator *alloc)
{
    QAC97 *ac97 = obj;
    QPCIDevice *dev = &ac97->dev;
    QPCIBar bar1;
    uint32_t bdl[4 * 2];
    uint64_t bdl_pa = guest_alloc(alloc, sizeof(bdl));
    uint64_t buf_pa = guest_alloc(alloc, 4 * 0x200);
    int i;

    for (i = 0; i < 4; i++) {
        bdl[2 * i] = cpu_to_le32(buf_pa + i * 0x200);
        bdl[2 * i + 1] = cpu_to_le32((1u << 31) | 0x100); /* IOC, 256 samples */
    }
    qtest_memwrite(dev->bus->qts, bdl_pa, bdl, sizeof(bdl));

    qpci_device_enable(dev);
    bar1 = qpci_iomap(dev, 1, NULL);
    qpci_io_writeb(dev, bar1, PO_CR, CR_RR);
    qpci_io_writel(dev, bar1, PO_BDBAR, bdl_pa);
    qpci_io_writeb(dev, bar1, PO_LVI, 3);
    qpci_io_writeb(dev, bar1, PO_CR, CR_START);
    g_assert_cmpuint(qpci_io_readb(dev, bar1, PO_CIV), ==, 0);
    g_assert_cmpuint(qpci_io_readw(dev, bar1, PO_PICB), ==, 0x100);
    g_assert_cmpuint(qpci_io_readw(dev, bar1, PO_SR) & 1, ==, 0); /* DCH */

    /* rewritten while running: the same buffer */
    for (i = 0; i < 3; i++) {
        qpci_io_writeb(dev, bar1, PO_CR, CR_START);
        g_assert_cmpuint(qpci_io_readb(dev, bar1, PO_CIV), ==, 0);
        g_assert_cmpuint(qpci_io_readw(dev, bar1, PO_PICB), ==, 0x100);
    }

    /* paused and resumed: the same buffer, running again */
    qpci_io_writeb(dev, bar1, PO_CR, CR_START & ~CR_RPBM);
    g_assert_cmpuint(qpci_io_readw(dev, bar1, PO_SR) & 1, ==, 1);
    qpci_io_writeb(dev, bar1, PO_CR, CR_START);
    g_assert_cmpuint(qpci_io_readb(dev, bar1, PO_CIV), ==, 0);
    g_assert_cmpuint(qpci_io_readw(dev, bar1, PO_PICB), ==, 0x100);
    g_assert_cmpuint(qpci_io_readw(dev, bar1, PO_SR) & 1, ==, 0);

    /* a reset and a start: the first descriptor again */
    qpci_io_writeb(dev, bar1, PO_CR, CR_RR);
    g_assert_cmpuint(qpci_io_readw(dev, bar1, PO_PICB), ==, 0);
    qpci_io_writel(dev, bar1, PO_BDBAR, bdl_pa);
    qpci_io_writeb(dev, bar1, PO_LVI, 3);
    qpci_io_writeb(dev, bar1, PO_CR, CR_START);
    g_assert_cmpuint(qpci_io_readb(dev, bar1, PO_CIV), ==, 0);
    g_assert_cmpuint(qpci_io_readw(dev, bar1, PO_PICB), ==, 0x100);

    qpci_io_writeb(dev, bar1, PO_CR, CR_RR);
    qpci_iounmap(dev, bar1);
    guest_free(alloc, buf_pa);
    guest_free(alloc, bdl_pa);
}

static void ac97_register_nodes(void)
{
    QOSGraphEdgeOptions opts = {
        .extra_device_opts = "addr=04.0,audiodev=snd0",
        .after_cmd_line = "-audiodev none,id=snd0"
                          ",out.frequency=44100,in.frequency=44100",
    };
    add_qpci_address(&opts, &(QPCIAddress) { .devfn = QPCI_DEVFN(4, 0) });

    qos_node_create_driver("AC97", ac97_create);
    qos_node_produces("AC97", "pci-device");
    qos_node_consumes("AC97", "pci-bus", &opts);

    qos_add_test("playback_upsample", "AC97", ac97_playback_upsample, NULL);
    qos_add_test("record_downsample", "AC97", ac97_record_downsample, NULL);
    qos_add_test("playback_cr_rewrite", "AC97", ac97_playback_cr_rewrite, NULL);
}

libqos_init(ac97_register_nodes);
