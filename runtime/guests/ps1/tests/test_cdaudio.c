/**
 * @file test_cdaudio.c
 * @brief CD audio into the SPU against psx-spx's pseudocode, worked
 * independently (decode_sector, decode_28_nibbles and the zigzag tables run
 * in a separate script over the same generated sector): XA-ADPCM stereo and
 * mono decode and resampling, the ATV volumes and the mutes, XA delivery
 * through a read with Setmode and Setfilter, and the capture buffers.
 */
#include "runner.h"

#include "ps1_int.h"

#include <relift/sched.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/** @brief The generated XA sector: file 1, channel 2, submode audio and real time; every block's header filter 1 (left/even) or 2 (right/odd) at shift 8; nibble j of block blk is (j + blk) & 15 low and (3j + blk) & 15 high. */
static void xa_sector(uint8_t *s, bool stereo, uint32_t pos)
{
    memset(s, 0, RL_PS1_SECTOR_SIZE);
    memset(s + 1, 0xFF, 10);
    s[12] = (uint8_t)(((pos / 4500u) / 10u) << 4 | (pos / 4500u) % 10u);
    s[13] = (uint8_t)(((pos / 75u % 60u) / 10u) << 4 | (pos / 75u % 60u) % 10u);
    s[14] = (uint8_t)(((pos % 75u) / 10u) << 4 | (pos % 75u) % 10u);
    s[15] = 2;
    s[16] = 1;
    s[17] = 2;
    s[18] = 0x64;
    s[19] = stereo ? 1 : 0;
    for (uint32_t i = 0; i < 18; i++) {
        uint8_t *base = s + 24 + 128 * i;
        for (uint32_t blk = 0; blk < 4; blk++)
            for (uint32_t nib = 0; nib < 2; nib++)
                base[4 + blk * 2 + nib] = (uint8_t)((nib ? 0x20 : 0x10) | 4);
        for (uint32_t j = 0; j < 28; j++)
            for (uint32_t blk = 0; blk < 4; blk++)
                base[16 + blk + j * 4] = (uint8_t)(((j + blk) & 15u) | ((3u * j + blk) & 15u) << 4);
    }
}

static rl_ps1 *fresh(void)
{
    rl_ps1 *m = rl_ps1_create();
    if (m)
        rl_ps1_set_now(m, 0);
    return m;
}

TEST(xa_stereo_sector_decodes_and_resamples)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    static uint8_t s[RL_PS1_SECTOR_SIZE];
    xa_sector(s, true, 150);
    ps1_cdaudio *a = &m->cd.audio;
    ps1_cdaudio_xa(a, s);
    CHECK_EQ(a->n, 2352u);
    static const int16_t l7[7] = {0, -1, -2, -2, -3, -2, -2};
    static const int16_t r7[7] = {0, -1, -2, -2, -2, -3, 0};
    for (uint32_t i = 0; i < 7; i++) {
        CHECK_EQ((uint16_t)a->frame[i].l, (uint16_t)l7[i]);
        CHECK_EQ((uint16_t)a->frame[i].r, (uint16_t)r7[i]);
    }
    CHECK_EQ((uint16_t)a->frame[100].l, 315u);
    CHECK_EQ((uint16_t)a->frame[2351].r, (uint16_t)-4906);
    CHECK(a->frame[0].xa);
    rl_ps1_destroy(m);
}

TEST(xa_mono_sector_feeds_both_sides)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    static uint8_t s[RL_PS1_SECTOR_SIZE];
    xa_sector(s, false, 150);
    ps1_cdaudio *a = &m->cd.audio;
    ps1_cdaudio_xa(a, s);
    CHECK_EQ(a->n, 4704u);
    CHECK_EQ((uint16_t)a->frame[4703].l, (uint16_t)-5986);
    CHECK_EQ(a->frame[4703].r, a->frame[4703].l);
    rl_ps1_destroy(m);
}

/** @brief An 8-bit XA sector: every sound group's four blocks with header filter 0, range 8 (shift 0) and sample j of block blk = (j * 5 + blk * 16) as a signed byte. */
static void xa8_sector(uint8_t *s, bool stereo)
{
    xa_sector(s, stereo, 150);
    s[19] = (uint8_t)((stereo ? 1 : 0) | 1u << 4);
    for (uint32_t i = 0; i < 18; i++) {
        uint8_t *base = s + 24 + 128 * i;
        for (uint32_t blk = 0; blk < 4; blk++)
            base[4 + blk] = 8;
        for (uint32_t j = 0; j < 28; j++)
            for (uint32_t blk = 0; blk < 4; blk++)
                base[16 + blk + j * 4] = (uint8_t)(j * 5 + blk * 16);
    }
}

TEST(xa_8bit_stereo_sector_decodes_blocks_to_alternate_channels)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    static uint8_t s[RL_PS1_SECTOR_SIZE];
    xa8_sector(s, true);
    ps1_cdaudio *a = &m->cd.audio;
    ps1_cdaudio_xa(a, s);
    /* 18 groups x 2 blocks x 28 samples per channel at 37800 Hz, seven values per six */
    CHECK_EQ(a->n, 1176u);
    bool nonzero = false;
    for (uint32_t i = 0; i < a->n; i++)
        nonzero |= a->frame[i].l != 0 || a->frame[i].r != 0;
    CHECK(nonzero);
    /* left carries blocks 0 and 2 (smaller values), right blocks 1 and 3 */
    CHECK(a->frame[300].l != a->frame[300].r);
    rl_ps1_destroy(m);
}

TEST(xa_8bit_mono_sector_feeds_both_sides)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    static uint8_t s[RL_PS1_SECTOR_SIZE];
    xa8_sector(s, false);
    ps1_cdaudio *a = &m->cd.audio;
    ps1_cdaudio_xa(a, s);
    CHECK_EQ(a->n, 2352u);
    CHECK_EQ(a->frame[1000].l, a->frame[1000].r);
    CHECK(a->frame[1000].l != 0);
    rl_ps1_destroy(m);
}

TEST(xa_8bit_pcm_preserves_the_predictor_across_sectors)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    uint8_t s[RL_PS1_SECTOR_SIZE];
    xa8_sector(s, true);
    for (uint32_t i = 0; i < 18; i++) {
        uint8_t *group = s + 24 + 128 * i;
        for (uint32_t j = 0; j < 112; j++)
            group[16 + j] = j & 1u ? 224 : 32; /* -32 right, +32 left; filter 0. */
    }
    ps1_cdaudio *a = &m->cd.audio;
    ps1_cdaudio_xa(a, s);
    CHECK_EQ(a->n, 1176u);
    for (uint32_t i = 0; i < 18; i++) {
        uint8_t *group = s + 24 + 128 * i;
        memset(group + 4, 0x28, 4); /* filter 2, zero shift */
        memset(group + 16, 0, 112);
    }
    ps1_cdaudio_xa(a, s);
    CHECK_EQ(a->n, 2352u);
    /* Reference: begin with +32/-32 in both history taps, apply filter 2's
     * (115*old - 52*older + 32) >> 6 recurrence and the psx-spx zigzag tables
     * to the first twelve samples of each channel. Clearing either PCM history
     * or the interpolation ring at the boundary changes this window. */
    static const int16_t expected[14][2] = {
        {17, -40}, {17, -41}, {16, -41}, {17, -41}, {17, -41}, {18, -41}, {18, -41},
        {17, -40}, {17, -41}, {16, -41}, {17, -41}, {17, -41}, {18, -41}, {18, -39},
    };
    for (uint32_t i = 0; i < 14; i++) {
        CHECK_EQ(a->frame[1176 + i].l, expected[i][0]);
        CHECK_EQ(a->frame[1176 + i].r, expected[i][1]);
    }
    rl_ps1_destroy(m);
}

static void cdreg(rl_ps1 *m, uint32_t bank, uint32_t r, uint32_t v)
{
    rl_ps1_write(m, RL_PS1_CDROM, 1, bank);
    rl_ps1_write(m, RL_PS1_CDROM + r, 1, v);
}

/** psx-spx ATV: L = (L * ATV0 + R * ATV3) >> 7, R = (R * ATV2 + L * ATV1) >> 7, applied only by ADPCTL bit 5; Mute zeroes everything, ADPCTL bit 0 zeroes XA only. */
TEST(cd_audio_volumes_and_mutes)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    static uint8_t s[RL_PS1_SECTOR_SIZE];
    memset(s, 0, sizeof s);
    for (uint32_t i = 0; i < RL_PS1_SECTOR_SIZE; i += 4) {
        s[i] = 0xE8;
        s[i + 1] = 0x03;
        s[i + 2] = 0x30;
        s[i + 3] = 0xF8;
    }
    ps1_cdaudio *a = &m->cd.audio;
    ps1_cdaudio_cdda(a, s);
    CHECK_EQ(a->n, 588u);
    int32_t l, r;
    CHECK(ps1_cdaudio_pop(m, &l, &r));
    CHECK_EQ((uint32_t)l, 1000u);
    CHECK_EQ((uint32_t)r, (uint32_t)-2000);
    cdreg(m, 2, 2, 0x40);
    cdreg(m, 2, 3, 0x40);
    cdreg(m, 3, 1, 0x40);
    cdreg(m, 3, 2, 0x40);
    CHECK(ps1_cdaudio_pop(m, &l, &r));
    CHECK_EQ((uint32_t)l, 1000u);
    cdreg(m, 3, 3, 0x20);
    CHECK(ps1_cdaudio_pop(m, &l, &r));
    CHECK_EQ((uint32_t)l, (uint32_t)-500);
    CHECK_EQ((uint32_t)r, (uint32_t)-500);
    cdreg(m, 3, 3, 0x01);
    CHECK(ps1_cdaudio_pop(m, &l, &r));
    CHECK_EQ((uint32_t)l, (uint32_t)-500);
    m->cd.muted = true;
    CHECK(ps1_cdaudio_pop(m, &l, &r));
    CHECK_EQ((uint32_t)l, 0u);
    m->cd.muted = false;
    static uint8_t x[RL_PS1_SECTOR_SIZE];
    xa_sector(x, true, 150);
    a->n = 0;
    ps1_cdaudio_xa(a, x);
    a->head = (a->head + 100u) % RL_PS1_CDAUDIO_FRAMES;
    a->n -= 100;
    CHECK(ps1_cdaudio_pop(m, &l, &r));
    CHECK_EQ((uint32_t)l, 0u);
    cdreg(m, 3, 3, 0x00);
    CHECK(ps1_cdaudio_pop(m, &l, &r));
    CHECK(l != 0);
    rl_ps1_destroy(m);
}

static char g_dir[PATH_MAX];
static char g_cue[PATH_MAX + sizeof "/d.cue"];
static char g_bin[PATH_MAX + sizeof "/d.bin"];

/** @brief A 1x stream: XA at sectors 1, 5, ...; sector 4 carries the license as data. */
static bool make_xa_disc(void)
{
    if (!t_fixture_mkdtemp(g_dir, sizeof g_dir, "rl_xa_XXXXXX"))
        return false;
    snprintf(g_bin, sizeof g_bin, "%s/d.bin", g_dir);
    snprintf(g_cue, sizeof g_cue, "%s/d.cue", g_dir);
    FILE *f = fopen(g_bin, "wb");
    if (!f)
        return false;
    static uint8_t s[RL_PS1_SECTOR_SIZE];
    for (uint32_t i = 0; i < 20; i++) {
        xa_sector(s, true, 150 + i);
        if ((i & 3u) != 1u) {
            s[18] = s[22] = 0x08;
            s[19] = s[23] = 0;
        }
        if (i == 4) {
            static const char license[] = "Licensed by Sony Computer Entertainment America";
            memcpy(s + 24, license, sizeof license - 1);
        }
        fwrite(s, 1, sizeof s, f);
    }
    fclose(f);
    f = fopen(g_cue, "wb");
    if (!f)
        return false;
    fprintf(f, "FILE \"d.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n");
    fclose(f);
    return true;
}

static void cmd(rl_ps1 *m, rl_sched_cpu *k, uint8_t c, const uint8_t *p, uint32_t n)
{
    rl_ps1_write(m, RL_PS1_CDROM, 1, 0);
    for (uint32_t i = 0; i < n; i++)
        rl_ps1_write(m, RL_PS1_CDROM + 2, 1, p[i]);
    rl_ps1_write(m, RL_PS1_CDROM + 1, 1, c);
    rl_sched_stall(k, 0xC4E1);
    rl_sched_run(k);
    rl_ps1_write(m, RL_PS1_CDROM, 1, 1);
    rl_ps1_write(m, RL_PS1_CDROM + 3, 1, 0x1F);
}

static uint32_t int_type(rl_ps1 *m)
{
    uint32_t v = 0;
    rl_ps1_write(m, RL_PS1_CDROM, 1, 1);
    rl_ps1_read(m, RL_PS1_CDROM + 3, 1, &v);
    return v & 7u;
}

/** One read per mode from an XA sector: decoded (Setmode 40h), dropped (48h with Setfilter not matching) or offered as data (00h). */
TEST(xa_sectors_go_to_the_decoder_by_setmode_and_setfilter)
{
    CHECK(make_xa_disc());
    static const uint8_t modes[3] = {0x40, 0x48, 0x00};
    static const uint8_t filt[3][2] = {{0, 0}, {1, 3}, {0, 0}};
    for (uint32_t t = 0; t < 3; t++) {
        rl_ps1 *m = rl_ps1_create();
        rl_sched *s = rl_sched_create(NULL);
        CHECK(m && s);
        rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
        char err[200];
        rl_ps1_disc *d = rl_ps1_disc_open_cue(g_cue, err, sizeof err);
        CHECK(k && d);
        rl_ps1_attach(m, s, k);
        rl_ps1_set_disc(m, d);
        rl_ps1_write(m, RL_PS1_CDROM, 1, 1);
        rl_ps1_write(m, RL_PS1_CDROM + 2, 1, 0x1F);
        cmd(m, k, 0x0E, &modes[t], 1);
        cmd(m, k, 0x0D, filt[t], 2);
        static const uint8_t loc[3] = {0x00, 0x02, 0x01};
        cmd(m, k, 0x02, loc, 3);
        cmd(m, k, 0x06, NULL, 0);
        rl_sched_stall(k, 784104);
        rl_sched_run(k);
        uint32_t it = int_type(m);
        uint32_t frames = m->cd.audio.n;
        if (t == 0) {
            CHECK_EQ(it, 0u);
            CHECK_EQ(frames, 2352u);
        } else if (t == 1) {
            CHECK_EQ(it, 0u);
            CHECK_EQ(frames, 0u);
        } else {
            CHECK_EQ(it, 1u);
            CHECK_EQ(frames, 0u);
        }
        rl_ps1_destroy(m);
        rl_sched_destroy(s);
        rl_ps1_disc_close(d);
    }
    remove(g_bin);
    remove(g_cue);
    rmdir(g_dir);
}

/** A late callback should consume nine samples from the new XA sector, not the old one. */
TEST(xa_audio_uses_the_sector_deadline_when_the_cpu_is_late)
{
    CHECK(make_xa_disc());
    rl_ps1 *m = rl_ps1_create();
    rl_sched *s = rl_sched_create(NULL);
    CHECK(m && s);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    char err[200];
    rl_ps1_disc *d = rl_ps1_disc_open_cue(g_cue, err, sizeof err);
    CHECK(k && d);
    rl_ps1_attach(m, s, k);
    rl_ps1_set_disc(m, d);
    static const uint8_t mode = 0x40;
    static const uint8_t loc[3] = {0x00, 0x02, 0x01};
    cmd(m, k, 0x0E, &mode, 1);
    cmd(m, k, 0x02, loc, 3);
    cmd(m, k, 0x06, NULL, 0);
    /* Anchor the late callback to this read's actual first-sector deadline. */
    uint64_t first = m->cd.due[CD_SEEKED] + 451584u;
    CHECK(first > ps1_now(m));
    rl_sched_stall(k, first - ps1_now(m));
    rl_sched_run(k);
    rl_ps1_spu_samples(m, NULL, 0);
    CHECK_EQ(m->cd.audio.n, 2352u);
    rl_sched_stall(k, (2352u + 9u) * 768u);
    rl_sched_run(k);
    rl_ps1_spu_samples(m, NULL, 0);
    CHECK_EQ(m->cd.audio.n, 2343u);
    rl_ps1_destroy(m);
    rl_sched_destroy(s);
    rl_ps1_disc_close(d);
    remove(g_bin);
    remove(g_cue);
    rmdir(g_dir);
}

/** The capture buffers: each step writes CD left at 000h + 2i (here 1000 after the default ATV); STATX bit 11 shows the second half once i reaches 100h, only with RAM_CTRL bit 2 or 3. */
TEST(spu_capture_buffers_take_cd_audio)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    static uint8_t s[RL_PS1_SECTOR_SIZE];
    for (uint32_t i = 0; i < RL_PS1_SECTOR_SIZE; i += 4) {
        s[i] = 0xE8;
        s[i + 1] = 0x03;
        s[i + 2] = 0x30;
        s[i + 3] = 0xF8;
    }
    ps1_cdaudio_cdda(&m->cd.audio, s);
    rl_ps1_set_now(m, 768);
    uint32_t v = 0;
    rl_ps1_read(m, 0x1F801DAEu, 2, &v);
    const uint8_t *ram = rl_ps1_spu_ram(m);
    CHECK_EQ((uint32_t)(ram[0] | ram[1] << 8), 1000u);
    CHECK_EQ((uint32_t)(ram[0x400] | ram[0x401] << 8), 0xF830u);
    rl_ps1_set_now(m, 768u * 0x101u);
    rl_ps1_read(m, 0x1F801DAEu, 2, &v);
    CHECK_EQ(v & (1u << 11), 0u);
    rl_ps1_write(m, 0x1F801DACu, 2, 4);
    rl_ps1_read(m, 0x1F801DAEu, 2, &v);
    CHECK_EQ(v & (1u << 11), 1u << 11);
    rl_ps1_destroy(m);
}
