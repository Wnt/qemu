/*
 * QTest: the sun4m NVRAM kept in an image
 *
 * The M48T08 of the sun4m machines takes a "drive" for its NVRAM. A blank
 * image gets the contents QEMU writes without one (OpenBIOS's partitions
 * and the IDPROM); an image that isn't blank is the NVRAM as the guest
 * left it, which QEMU doesn't overwrite, except the IDPROM, which comes
 * from the command line on every start, and OpenBIOS's partitions when
 * -prom-env is given. The guest's writes go to the image 100 ms after the
 * first of a batch and when the VM stops; the clock registers at the end
 * are never stored.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/cutils.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"

#define NVRAM_BASE      0x71200000ULL   /* SS-5 */
#define NVRAM_SIZE      0x2000
#define CLOCK_REGS      0x1ff8          /* M48T08: clock from here on */
#define IDPROM          0x1fd8
#define FLUSH_DELAY_NS  100000000LL     /* writes go to the image then */
#define IDPROM_LEN      16
#define MAC_A           "08:00:20:12:34:56"
#define MAC_B           "bc:24:11:00:00:07"

/* Bytes a Sun PROM could leave in the NVRAM: no OpenBIOS partition */
#define SUN_CHECKSUM    0x5a
#define SUN_DIAG        0x1
#define SUN_AUTO_BOOT   0x2a7
#define SUN_BOOT_DEVICE 0x2a8

static char *make_image(size_t size, const uint8_t *data)
{
    char *path;
    int fd;

    fd = g_file_open_tmp("sun4m-nvram-XXXXXX.raw", &path, NULL);
    g_assert(fd >= 0);
    if (data) {
        g_assert_cmpint(write(fd, data, size), ==, size);
    } else {
        g_assert_cmpint(ftruncate(fd, size), ==, 0);
    }
    close(fd);
    return path;
}

static void read_image(const char *path, uint8_t *buf)
{
    gchar *contents;
    gsize len;

    g_assert(g_file_get_contents(path, &contents, &len, NULL));
    g_assert_cmpuint(len, ==, NVRAM_SIZE);
    memcpy(buf, contents, NVRAM_SIZE);
    g_free(contents);
}

static QTestState *start(const char *path, const char *mac, const char *extra)
{
    return qtest_initf("-M SS-5 -nodefaults -net nic,model=lance,macaddr=%s "
                       "-drive if=none,id=nvram0,format=raw,file=%s "
                       "-global sysbus-m48t08.drive=nvram0 %s",
                       mac, path, extra ? extra : "");
}

static void read_nvram(QTestState *qts, uint8_t *buf, int start, int len)
{
    int i;

    for (i = 0; i < len; i++) {
        buf[i] = qtest_readb(qts, NVRAM_BASE + start + i);
    }
}

/* The IDPROM at `idprom` is valid and carries `mac` */
static void check_idprom(const uint8_t *idprom, const char *mac)
{
    uint8_t sum = 0;
    char got[18];
    int i;

    snprintf(got, sizeof(got), "%02x:%02x:%02x:%02x:%02x:%02x",
             idprom[2], idprom[3], idprom[4], idprom[5], idprom[6], idprom[7]);
    g_assert_cmpstr(got, ==, mac);
    g_assert_cmphex(idprom[0], ==, 0x01);               /* format */
    g_assert_cmphex(idprom[1], ==, 0x80);               /* SS-5 */
    g_assert_cmpmem(&idprom[12], 3, &idprom[5], 3);     /* host id serial */
    for (i = 0; i < IDPROM_LEN - 1; i++) {
        sum ^= idprom[i];
    }
    g_assert_cmphex(idprom[15], ==, sum);
}

/* OpenBIOS's system partition with `var` (or none) at the start of `buf` */
static void check_openbios_layout(const uint8_t *buf, const char *var)
{
    g_assert_cmphex(buf[0], ==, 0x70);
    g_assert_cmpstr((const char *)&buf[4], ==, "system");
    if (var) {
        g_assert_cmpstr((const char *)&buf[16], ==, var);
    } else {
        g_assert_cmphex(buf[16], ==, 0);
    }
}

/* What a Sun PROM's configuration looks like after `setenv`s */
static void sun_contents(uint8_t *buf)
{
    memset(buf, 0, NVRAM_SIZE);
    buf[0] = SUN_CHECKSUM;
    buf[SUN_DIAG] = 0x00;
    buf[SUN_AUTO_BOOT] = 0xff;
    buf[SUN_BOOT_DEVICE] = 4;
    memcpy(&buf[SUN_BOOT_DEVICE + 1], "disk", 4);
}

/* A blank image gets QEMU's contents, as without one, and keeps them */
static void test_blank(void)
{
    uint8_t live[NVRAM_SIZE], file[NVRAM_SIZE];
    char *path = make_image(NVRAM_SIZE, NULL);
    QTestState *qts;

    qts = start(path, MAC_A, NULL);
    read_nvram(qts, live, 0, CLOCK_REGS);
    qtest_quit(qts);

    check_openbios_layout(live, NULL);
    check_idprom(&live[IDPROM], MAC_A);

    read_image(path, file);
    g_assert_cmpmem(file, CLOCK_REGS, live, CLOCK_REGS);
    g_assert_true(buffer_is_zero(&file[CLOCK_REGS], NVRAM_SIZE - CLOCK_REGS));

    unlink(path);
    g_free(path);
}

/*
 * What the guest wrote is there at the next start, QEMU doesn't write its
 * contents over it, and the IDPROM follows the NIC's MAC address.
 */
static void test_persist(void)
{
    uint8_t sun[NVRAM_SIZE], live[NVRAM_SIZE], file[NVRAM_SIZE];
    char *path;
    QTestState *qts;

    sun_contents(sun);
    path = make_image(NVRAM_SIZE, sun);

    /* first start: the Sun bytes stay, the guest changes one */
    qts = start(path, MAC_A, NULL);
    read_nvram(qts, live, 0, IDPROM);
    g_assert_cmpmem(live, IDPROM, sun, IDPROM);
    read_nvram(qts, live, IDPROM, IDPROM_LEN);
    check_idprom(live, MAC_A);
    qtest_writeb(qts, NVRAM_BASE + SUN_DIAG, 0xff);
    qtest_writeb(qts, NVRAM_BASE + 0x1ff9, 0x80);       /* clock: stop */
    qtest_quit(qts);

    read_image(path, file);
    g_assert_cmphex(file[SUN_DIAG], ==, 0xff);
    check_idprom(&file[IDPROM], MAC_A);
    g_assert_true(buffer_is_zero(&file[CLOCK_REGS], NVRAM_SIZE - CLOCK_REGS));

    /* second start, another MAC address: only the IDPROM changes */
    qts = start(path, MAC_B, NULL);
    read_nvram(qts, live, 0, IDPROM);
    sun[SUN_DIAG] = 0xff;
    g_assert_cmpmem(live, IDPROM, sun, IDPROM);
    read_nvram(qts, live, IDPROM, IDPROM_LEN);
    check_idprom(live, MAC_B);
    qtest_quit(qts);

    read_image(path, file);
    g_assert_cmpmem(file, IDPROM, sun, IDPROM);
    check_idprom(&file[IDPROM], MAC_B);

    unlink(path);
    g_free(path);
}

/* -prom-env writes OpenBIOS's partitions on every start, image or not */
static void test_prom_env(void)
{
    uint8_t sun[NVRAM_SIZE], live[NVRAM_SIZE], file[NVRAM_SIZE];
    char *path;
    QTestState *qts;

    sun_contents(sun);
    path = make_image(NVRAM_SIZE, sun);

    qts = start(path, MAC_A, "-prom-env auto-boot?=false");
    read_nvram(qts, live, 0, CLOCK_REGS);
    qtest_quit(qts);

    check_openbios_layout(live, "auto-boot?=false");
    check_idprom(&live[IDPROM], MAC_A);
    read_image(path, file);
    g_assert_cmpmem(file, CLOCK_REGS, live, CLOCK_REGS);

    unlink(path);
    g_free(path);
}

/* A larger image: its first 8 KB are the NVRAM, the rest is left alone */
static void test_larger_image(void)
{
    uint8_t *big = g_malloc0(2 * NVRAM_SIZE);
    uint8_t live[NVRAM_SIZE];
    gchar *contents;
    gsize len;
    char *path;
    QTestState *qts;

    sun_contents(big);
    memset(&big[NVRAM_SIZE], 0xa5, NVRAM_SIZE);
    path = make_image(2 * NVRAM_SIZE, big);

    qts = start(path, MAC_A, NULL);
    read_nvram(qts, live, 0, IDPROM);
    g_assert_cmpmem(live, IDPROM, big, IDPROM);
    qtest_writeb(qts, NVRAM_BASE + SUN_DIAG, 0xff);
    qtest_quit(qts);

    g_assert(g_file_get_contents(path, &contents, &len, NULL));
    g_assert_cmpuint(len, ==, 2 * NVRAM_SIZE);
    g_assert_cmphex((uint8_t)contents[SUN_DIAG], ==, 0xff);
    g_assert_cmpmem(&contents[NVRAM_SIZE], NVRAM_SIZE,
                    &big[NVRAM_SIZE], NVRAM_SIZE);
    g_free(contents);

    unlink(path);
    g_free(path);
    g_free(big);
}

/*
 * Attached with -blockdev by node name (as Proxmox VE does): the guest's
 * writes reach the image, and query-block names the device by a fixed
 * path.
 */
static void test_blockdev(void)
{
    uint8_t sun[NVRAM_SIZE], file[NVRAM_SIZE];
    char *path;
    QTestState *qts;
    QDict *resp;
    QList *list;
    QListEntry *e;
    bool found = false;

    sun_contents(sun);
    path = make_image(NVRAM_SIZE, sun);

    qts = qtest_initf("-M SS-5 -nodefaults -net nic,model=lance,macaddr=%s "
                      "-blockdev driver=raw,node-name=drive-nvram0,"
                      "file.driver=file,file.filename=%s "
                      "-global sysbus-m48t08.drive=drive-nvram0", MAC_A, path);
    resp = qtest_qmp(qts, "{ 'execute': 'query-block' }");
    g_assert(qdict_haskey(resp, "return"));
    list = qdict_get_qlist(resp, "return");
    QLIST_FOREACH_ENTRY(list, e) {
        QDict *info = qobject_to(QDict, qlist_entry_obj(e));

        if (!g_strcmp0(qdict_get_try_str(info, "qdev"), "/machine/nvram")) {
            QDict *inserted = qdict_get_qdict(info, "inserted");

            g_assert(inserted);
            g_assert_cmpstr(qdict_get_str(inserted, "node-name"), ==,
                            "drive-nvram0");
            found = true;
        }
    }
    qobject_unref(resp);
    g_assert_true(found);

    qtest_writeb(qts, NVRAM_BASE + SUN_DIAG, 0xff);
    qtest_quit(qts);

    read_image(path, file);
    g_assert_cmphex(file[SUN_DIAG], ==, 0xff);
    g_assert_cmphex(file[0], ==, SUN_CHECKSUM);

    unlink(path);
    g_free(path);
}

/*
 * The guest's writes reach the image 100 ms after the first of a batch,
 * and a system reset in between does not lose them
 */
static void test_delayed_write(void)
{
    uint8_t sun[NVRAM_SIZE], file[NVRAM_SIZE];
    char *path;
    QTestState *qts;

    sun_contents(sun);
    path = make_image(NVRAM_SIZE, sun);

    qts = start(path, MAC_A, NULL);
    /* the IDPROM written at the start */
    qtest_clock_step(qts, FLUSH_DELAY_NS);

    qtest_writeb(qts, NVRAM_BASE + SUN_DIAG, 0xff);
    read_image(path, file);
    g_assert_cmphex(file[SUN_DIAG], ==, 0x00);
    qtest_clock_step(qts, FLUSH_DELAY_NS);
    read_image(path, file);
    g_assert_cmphex(file[SUN_DIAG], ==, 0xff);

    /* as "setenv" and then "reset" at the PROM's prompt */
    qtest_writeb(qts, NVRAM_BASE + SUN_AUTO_BOOT, 0x00);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readb(qts, NVRAM_BASE + SUN_AUTO_BOOT), ==, 0x00);
    qtest_clock_step(qts, FLUSH_DELAY_NS);
    read_image(path, file);
    g_assert_cmphex(file[SUN_AUTO_BOOT], ==, 0x00);
    g_assert_cmphex(file[SUN_DIAG], ==, 0xff);
    qtest_quit(qts);

    unlink(path);
    g_free(path);
}

/* A read-only image is loaded, and the guest's writes stay in memory */
static void test_read_only(void)
{
    uint8_t sun[NVRAM_SIZE], file[NVRAM_SIZE];
    char *path;
    QTestState *qts;

    sun_contents(sun);
    path = make_image(NVRAM_SIZE, sun);

    qts = qtest_initf("-M SS-5 -nodefaults -net nic,model=lance,macaddr=%s "
                      "-drive if=none,id=nvram0,format=raw,readonly=on,file=%s "
                      "-global sysbus-m48t08.drive=nvram0", MAC_B, path);
    g_assert_cmphex(qtest_readb(qts, NVRAM_BASE + SUN_AUTO_BOOT), ==, 0xff);
    qtest_writeb(qts, NVRAM_BASE + SUN_DIAG, 0xff);
    g_assert_cmphex(qtest_readb(qts, NVRAM_BASE + SUN_DIAG), ==, 0xff);
    qtest_quit(qts);

    read_image(path, file);
    g_assert_cmpmem(file, NVRAM_SIZE, sun, NVRAM_SIZE);

    unlink(path);
    g_free(path);
}

/* Without an image nothing changes: QEMU's contents on every start */
static void test_no_image(void)
{
    uint8_t live[NVRAM_SIZE];
    QTestState *qts;

    qts = qtest_initf("-M SS-5 -nodefaults -net nic,model=lance,macaddr="
                      MAC_A);
    read_nvram(qts, live, 0, CLOCK_REGS);
    qtest_quit(qts);

    check_openbios_layout(live, NULL);
    check_idprom(&live[IDPROM], MAC_A);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("sun4m-nvram/no-image", test_no_image);
    qtest_add_func("sun4m-nvram/blank", test_blank);
    qtest_add_func("sun4m-nvram/persist", test_persist);
    qtest_add_func("sun4m-nvram/prom-env", test_prom_env);
    qtest_add_func("sun4m-nvram/larger-image", test_larger_image);
    qtest_add_func("sun4m-nvram/blockdev", test_blockdev);
    qtest_add_func("sun4m-nvram/read-only", test_read_only);
    qtest_add_func("sun4m-nvram/delayed-write", test_delayed_write);

    return g_test_run();
}
