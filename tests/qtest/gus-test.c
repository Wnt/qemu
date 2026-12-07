/*
 * QTest: stereo order of the Gravis Ultrasound (GF1) output
 *
 * One voice plays a constant level from the GF1's DRAM, looping, at full
 * volume, panned hard left (pan position 0) and then, in a second case,
 * hard right (15). The output goes to a wav audiodev, whose frames are
 * left first: with pan 0 every frame must have the voice in the left
 * channel and nothing in the right, and the other way round with pan 15.
 *
 * The GF1 is programmed through its ports at 240h the way a DOS program
 * does it: reset and run (register 4Ch), the active voices (0Eh), the
 * samples written into DRAM one byte at a time through the DRAM I/O port
 * (address in 43h/44h, data at 347h), then the voice's loop points,
 * current position, frequency, volume, pan and its control registers.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"

#define GUS_BASE        0x240
#define GUS_VOICE_SEL   (GUS_BASE + 0x102)
#define GUS_REG_SEL     (GUS_BASE + 0x103)
#define GUS_DATA_LO     (GUS_BASE + 0x104)
#define GUS_DATA_HI     (GUS_BASE + 0x105)
#define GUS_DRAM        (GUS_BASE + 0x107)

/* Voice registers */
#define GF1_VOICE_CTRL  0x00
#define GF1_FREQ        0x01
#define GF1_START_HI    0x02
#define GF1_START_LO    0x03
#define GF1_END_HI      0x04
#define GF1_END_LO      0x05
#define GF1_CUR_VOL     0x09
#define GF1_CUR_HI      0x0a
#define GF1_CUR_LO      0x0b
#define GF1_PAN         0x0c
#define GF1_RAMP_CTRL   0x0d
/* Global registers */
#define GF1_VOICES      0x0e
#define GF1_DRAM_LO     0x43
#define GF1_DRAM_HI     0x44
#define GF1_RESET       0x4c

#define VOICE_LOOP      0x08            /* running, 8-bit, looping */
#define RAMP_STOPPED    0x03
#define RESET_RUN       0x01
#define RESET_DAC       0x02

#define SAMPLE_BYTE     0x40            /* 8-bit signed: 16384 in 16 bits */
#define LOOP_LEN        16              /* samples */
#define FULL_VOLUME     0xf000          /* 16384: half of the sample */
#define LEVEL           3840            /* 4096 * 15 / 16 in the panned slot */

#define RATE            44100
#define MIN_FRAMES      (RATE / 10)     /* 100 ms of sound at least */

static void gf1_byte(QTestState *qts, uint8_t reg, uint8_t val)
{
    qtest_outb(qts, GUS_REG_SEL, reg);
    qtest_outb(qts, GUS_DATA_HI, val);
}

static void gf1_word(QTestState *qts, uint8_t reg, uint16_t val)
{
    qtest_outb(qts, GUS_REG_SEL, reg);
    qtest_outb(qts, GUS_DATA_LO, val & 0xff);
    qtest_outb(qts, GUS_DATA_HI, val >> 8);
}

static void gf1_poke(QTestState *qts, uint32_t addr, uint8_t val)
{
    gf1_word(qts, GF1_DRAM_LO, addr & 0xffff);
    gf1_byte(qts, GF1_DRAM_HI, (addr >> 16) & 0x0f);
    qtest_outb(qts, GUS_DRAM, val);
}

/* Play voice 0 at the pan position for 300 ms into the wav file */
static void play(const char *wav, uint8_t pan)
{
    QTestState *qts;
    int i;

    qts = qtest_initf("-machine pc -device gus,audiodev=snd0 "
                      "-audiodev wav,id=snd0,path=%s,out.frequency=%d,"
                      "out.channels=2,out.format=s16", wav, RATE);

    gf1_byte(qts, GF1_RESET, 0);                       /* reset */
    gf1_byte(qts, GF1_RESET, RESET_RUN | RESET_DAC);
    gf1_byte(qts, GF1_VOICES, 0xc0 | 13);              /* 14 voices */

    /* A constant level, one more byte than the loop for interpolation */
    for (i = 0; i <= LOOP_LEN; i++) {
        gf1_poke(qts, i, SAMPLE_BYTE);
    }

    /* Positions are 20.9 fixed point: address << 9 */
    qtest_outb(qts, GUS_VOICE_SEL, 0);
    gf1_word(qts, GF1_START_HI, 0);
    gf1_word(qts, GF1_START_LO, 0);
    gf1_word(qts, GF1_END_HI, 0);
    gf1_word(qts, GF1_END_LO, LOOP_LEN << 9);
    gf1_word(qts, GF1_CUR_HI, 0);
    gf1_word(qts, GF1_CUR_LO, 0);
    gf1_word(qts, GF1_FREQ, 1024);                     /* a sample a frame */
    gf1_word(qts, GF1_CUR_VOL, FULL_VOLUME);
    gf1_byte(qts, GF1_RAMP_CTRL, RAMP_STOPPED);
    gf1_byte(qts, GF1_PAN, pan);
    gf1_byte(qts, GF1_VOICE_CTRL, VOICE_LOOP);

    for (i = 0; i < 30; i++) {
        qtest_clock_step(qts, 10 * 1000 * 1000);
    }
    qtest_quit(qts);
}

/*
 * The wav file's frames: after any silence before the voice starts, the
 * slot the voice is panned to holds the level and the other one nothing,
 * in every frame with sound.
 */
static void check_wav(const char *path, bool want_left)
{
    g_autofree uint8_t *wav = NULL;
    gsize len, frames, i, sound = 0;
    int16_t l, r, on, off;

    g_assert_true(g_file_get_contents(path, (gchar **)&wav, &len, NULL));
    g_assert_cmpuint(len, >, 44);
    g_assert_cmpmem(wav, 4, "RIFF", 4);
    g_assert_cmpuint(lduw_le_p(wav + 22), ==, 2);           /* channels */
    g_assert_cmpuint(ldl_le_p(wav + 24), ==, RATE);         /* Hz */
    g_assert_cmpuint(lduw_le_p(wav + 34), ==, 16);          /* bits */
    frames = (len - 44) / 4;

    for (i = 0; i < frames; i++) {
        l = lduw_le_p(wav + 44 + 4 * i);
        r = lduw_le_p(wav + 44 + 4 * i + 2);
        if (l == 0 && r == 0) {
            g_assert_cmpuint(sound, ==, 0);   /* no gap once it plays */
            continue;
        }
        on = want_left ? l : r;
        off = want_left ? r : l;
        g_assert_cmpint(off, ==, 0);
        g_assert_cmpint(on, >=, LEVEL - 16);
        g_assert_cmpint(on, <=, LEVEL);
        sound++;
    }
    g_assert_cmpuint(sound, >=, MIN_FRAMES);
}

static void test_pan(gconstpointer data)
{
    uint8_t pan = GPOINTER_TO_UINT(data);
    g_autofree char *wav = NULL;
    int fd;

    fd = g_file_open_tmp("gus-test-XXXXXX.wav", &wav, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    play(wav, pan);
    check_wav(wav, pan == 0);
    unlink(wav);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    if (!qtest_has_device("gus")) {
        g_test_skip("gus not built in");
        return g_test_run();
    }
    qtest_add_data_func("/gus/pan/left", GUINT_TO_POINTER(0), test_pan);
    qtest_add_data_func("/gus/pan/right", GUINT_TO_POINTER(15), test_pan);

    return g_test_run();
}
