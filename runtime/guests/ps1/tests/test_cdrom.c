/**
 * @file test_cdrom.c
 * @brief Disc images (cue sheet layout, sector reads, the region) and the
 * CD-ROM controller: the banked registers, acknowledge and second response
 * timing, the response queue, the error responses, Setloc, ReadN with INT1
 * and the data FIFO, GetlocL, GetTN, GetTD, a seek past the lead-out and
 * DMA channel 3.
 */
#include "runner.h"

#include "ps1_int.h"

#include <relift/sched.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { ACK = 0xC4E1, FIRST_1X = 784104, SECTOR_1X = 451584, PAUSE_1X = 0x21181C, SPIN_UP = 33868800, ACK_STOPPED = 0x5CF4 };

TEST(cdrom_sound_map_indexed_registers_latch_data_and_mask_coding)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    CHECK(rl_ps1_write(m, RL_PS1_CDROM, 1, 1));
    CHECK(rl_ps1_write(m, RL_PS1_CDROM + 1, 1, 0x12));
    CHECK(rl_ps1_write(m, RL_PS1_CDROM + 1, 1, 0x34));
    CHECK_EQ(m->cd.smap_count, 2u);
    CHECK_EQ(m->cd.smap_last, 0x34u);
    CHECK(rl_ps1_write(m, RL_PS1_CDROM, 1, 2));
    CHECK(rl_ps1_write(m, RL_PS1_CDROM + 1, 1, 0xFF));
    CHECK_EQ(m->cd.smap_coding, 0x55u);
    CHECK_EQ(m->cd.smap_count, 2u);
    CHECK_EQ(m->cd.smap_last, 0x34u);
    rl_ps1_destroy(m);
}

static char g_dir[PATH_MAX];
static char g_cue[PATH_MAX + sizeof "/d.cue"];
static char g_bin[PATH_MAX + sizeof "/d.bin"];

static uint8_t bcd(uint32_t v) { return (uint8_t)(((v / 10u) << 4) | (v % 10u)); }

/** @brief A Mode 2 Form 1 sector at position pos: its header, and data bytes (pos + i) & 0xFF, or text for the license sector. */
static void sector(uint8_t *s, uint32_t pos, const char *text)
{
    memset(s, 0, RL_PS1_SECTOR_SIZE);
    memset(s + 1, 0xFF, 10);
    s[12] = bcd(pos / 4500u);
    s[13] = bcd(pos / 75u % 60u);
    s[14] = bcd(pos % 75u);
    s[15] = 2;
    s[18] = s[22] = 0x08;
    for (uint32_t i = 0; i < 0x800; i++)
        s[24 + i] = (uint8_t)(pos + i);
    if (text)
        memcpy(s + 24, text, strlen(text));
}

/** @brief Writes a disc of frames sectors and a cue sheet naming it; extra is more cue text after track 1. */
static bool make_disc_image(uint32_t frames, const char *extra, bool cdda, const char *license)
{
    if (!t_fixture_mkdtemp(g_dir, sizeof g_dir, "rl_cd_XXXXXX"))
        return false;
    snprintf(g_bin, sizeof g_bin, "%s/d.bin", g_dir);
    snprintf(g_cue, sizeof g_cue, "%s/d.cue", g_dir);
    FILE *f = fopen(g_bin, "wb");
    if (!f)
        return false;
    uint8_t s[RL_PS1_SECTOR_SIZE];
    for (uint32_t i = 0; i < frames; i++) {
        if (cdda) {
            /* Unique stereo tone level per sector: 1024, 2048, ... */
            for (size_t j = 0; j < sizeof s; j += 2) {
                s[j] = 0;
                s[j + 1] = (uint8_t)(4u * (i + 1u));
            }
        } else {
            sector(s, 150 + i, i == 4 ? license : NULL);
        }
        fwrite(s, 1, sizeof s, f);
    }
    fclose(f);
    f = fopen(g_cue, "wb");
    if (!f)
        return false;
    fprintf(f, "FILE \"d.bin\" BINARY\r\n  TRACK 01 %s\r\n    INDEX 01 00:00:00\r\n%s",
            cdda ? "AUDIO" : "MODE2/2352", extra ? extra : "");
    fclose(f);
    return true;
}

static bool make_disc_with_license(uint32_t frames, const char *extra, const char *license)
{
    return make_disc_image(frames, extra, false, license);
}

static bool make_disc(uint32_t frames, const char *extra)
{
    return make_disc_with_license(frames, extra, "          Licensed  by          Sony Computer Entertainment Amer  ica ");
}
static void remove_disc(void)
{
    remove(g_bin);
    remove(g_cue);
    rmdir(g_dir);
}

TEST(cue_sheet_lays_out_tracks_and_gaps)
{
    CHECK(make_disc(30, "  TRACK 02 AUDIO\r\n    INDEX 00 00:00:20\r\n    INDEX 01 00:00:22\r\n"));
    char err[200];
    rl_ps1_disc *d = rl_ps1_disc_open_cue(g_cue, err, sizeof err);
    CHECK(d);
    CHECK_EQ(rl_ps1_disc_tracks(d), 2u);
    rl_ps1_track t;
    CHECK(rl_ps1_disc_track(d, 1, &t));
    CHECK_EQ(t.type, RL_PS1_TRACK_MODE2);
    CHECK_EQ(t.index1, 150u);
    CHECK_EQ(t.end, 170u);
    CHECK(rl_ps1_disc_track(d, 2, &t));
    CHECK_EQ(t.type, RL_PS1_TRACK_AUDIO);
    CHECK_EQ(t.index0, 170u);
    CHECK_EQ(t.index1, 172u);
    CHECK_EQ(t.end, 180u);
    CHECK_EQ(rl_ps1_disc_leadout(d), 180u);
    CHECK_EQ(rl_ps1_disc_track_at(d, 171), 2u);
    CHECK_EQ(rl_ps1_disc_track_at(d, 180), 0u);
    uint8_t s[RL_PS1_SECTOR_SIZE];
    CHECK(rl_ps1_disc_read(d, 160, s));
    CHECK_EQ(s[14], 0x10u);
    CHECK_EQ(s[24], (uint8_t)160u);
    CHECK(rl_ps1_disc_read(d, 10, s));
    CHECK_EQ(s[15], 0u);
    CHECK(!rl_ps1_disc_read(d, 180, s));
    CHECK_EQ(rl_ps1_disc_region(d), 'A');
    rl_ps1_disc_close(d);
    remove_disc();
}

TEST(cue_sheet_pregap_and_a_second_file)
{
    CHECK(make_disc(20, "FILE \"d.bin\" BINARY\r\n  TRACK 02 MODE2/2352\r\n    PREGAP 00:02:00\r\n    INDEX 01 00:00:00\r\n"));
    char err[200];
    rl_ps1_disc *d = rl_ps1_disc_open_cue(g_cue, err, sizeof err);
    CHECK(d);
    rl_ps1_track t;
    CHECK(rl_ps1_disc_track(d, 2, &t));
    CHECK_EQ(t.index0, 170u);
    CHECK_EQ(t.index1, 320u);
    CHECK_EQ(t.end, 340u);
    uint8_t s[RL_PS1_SECTOR_SIZE];
    CHECK(rl_ps1_disc_read(d, 200, s));
    CHECK_EQ(s[15], 0u);
    CHECK(rl_ps1_disc_read(d, 321, s));
    CHECK_EQ(s[24], (uint8_t)151u);
    rl_ps1_disc_close(d);
    remove_disc();
}

TEST(cue_sheet_errors_name_the_problem)
{
    char err[200] = {0};
    CHECK(!rl_ps1_disc_open_cue("no-such-dir/x.cue", err, sizeof err));
    CHECK(strstr(err, "cannot open") != NULL);
}

TEST(raw_bin_opens_as_one_track_without_cue_metadata)
{
    CHECK(make_disc(10, NULL));
    char err[200] = {0};
    rl_ps1_disc *d = rl_ps1_disc_open(g_bin, err, sizeof err);
    CHECK(d != NULL);
    CHECK_EQ(rl_ps1_disc_tracks(d), 1u);
    CHECK_EQ(rl_ps1_disc_leadout(d), 160u);
    CHECK_EQ(rl_ps1_disc_region(d), 'A');
    rl_ps1_track t;
    CHECK(rl_ps1_disc_track(d, 1, &t));
    CHECK_EQ(t.type, RL_PS1_TRACK_MODE2);
    uint8_t bytes[RL_PS1_SECTOR_SIZE];
    CHECK(rl_ps1_disc_read(d, 151, bytes));
    CHECK_EQ(bytes[24], 151u);
    rl_ps1_disc_close(d);
    remove_disc();
}

TEST(cooked_iso_exposes_mode1_sector_header_and_2048_byte_payload)
{
    CHECK(make_disc(1, NULL));
    char path[PATH_MAX + sizeof "/d.ISO"];
    snprintf(path, sizeof path, "%s/d.ISO", g_dir);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    uint8_t payload[2048];
    memset(payload, 0x42, sizeof payload);
    for (unsigned i = 0; i < 5; i++) {
        if (i == 4) {
            memset(payload, 0, sizeof payload);
            memcpy(payload, "Sony Computer Entertainment Europe", sizeof "Sony Computer Entertainment Europe");
        }
        CHECK_EQ(fwrite(payload, 1, sizeof payload, f), sizeof payload);
    }
    CHECK_EQ(fclose(f), 0);
    char err[200] = {0};
    rl_ps1_disc *d = rl_ps1_disc_open(path, err, sizeof err);
    CHECK(d != NULL);
    CHECK_EQ(rl_ps1_disc_leadout(d), 155u);
    uint8_t bytes[RL_PS1_SECTOR_SIZE];
    CHECK(rl_ps1_disc_read(d, 152, bytes));
    CHECK_EQ(bytes[1], 0xFFu);
    CHECK_EQ(bytes[12], 0u);
    CHECK_EQ(bytes[13], 2u);
    CHECK_EQ(bytes[14], 2u);
    CHECK_EQ(bytes[15], 1u);
    CHECK_EQ(bytes[16], 0x42u);
    CHECK_EQ(bytes[16 + 2047], 0x42u);
    CHECK_EQ(rl_ps1_disc_region(d), 'E');
    rl_ps1_disc_close(d);
    CHECK_EQ(remove(path), 0);
    remove_disc();
}

typedef struct cd {
    rl_ps1 *m;
    rl_sched *s;
    rl_sched_cpu *k;
    rl_ps1_disc *d;
} cd;

static bool cd_open_image(cd *c)
{
    memset(c, 0, sizeof *c);
    c->m = rl_ps1_create();
    c->s = rl_sched_create(NULL);
    c->k = c->s ? rl_sched_add_cpu(c->s, 1) : NULL;
    char err[200];
    c->d = rl_ps1_disc_open_cue(g_cue, err, sizeof err);
    if (!c->m || !c->k || !c->d)
        return false;
    rl_ps1_attach(c->m, c->s, c->k);
    rl_ps1_set_disc(c->m, c->d);
    rl_ps1_write(c->m, RL_PS1_I_MASK, 4, RL_PS1_IRQ_CDROM);
    rl_ps1_write(c->m, RL_PS1_CDROM, 1, 1);
    rl_ps1_write(c->m, RL_PS1_CDROM + 2, 1, 0x1F);
    return true;
}

static bool cd_open_extra(cd *c, uint32_t frames, const char *extra)
{
    return make_disc(frames, extra) && cd_open_image(c);
}

static bool cd_open(cd *c, uint32_t frames)
{
    return cd_open_extra(c, frames, NULL);
}

static void cd_close(cd *c)
{
    rl_ps1_destroy(c->m);
    rl_sched_destroy(c->s);
    rl_ps1_disc_close(c->d);
    remove_disc();
}

static void advance(cd *c, uint64_t cycles)
{
    rl_sched_stall(c->k, cycles);
    rl_sched_run(c->k);
}

/* Playback tests follow the scheduled first sector rather than asserting a seek length. */
static uint64_t first_audio_delay(const cd *c)
{
    return c->m->cd.due[CD_SEEKED] + SECTOR_1X - ps1_now(c->m);
}

static uint8_t rd8(cd *c, uint32_t a)
{
    uint32_t v = 0;
    rl_ps1_read(c->m, a, 1, &v);
    return (uint8_t)v;
}

static void wr8(cd *c, uint32_t a, uint8_t v) { rl_ps1_write(c->m, a, 1, v); }

static void command(cd *c, uint8_t cmd, const uint8_t *p, uint32_t n)
{
    wr8(c, RL_PS1_CDROM, 0);
    for (uint32_t i = 0; i < n; i++)
        wr8(c, RL_PS1_CDROM + 2, p[i]);
    wr8(c, RL_PS1_CDROM + 1, cmd);
}

static uint8_t int_type(cd *c)
{
    wr8(c, RL_PS1_CDROM, 1);
    return rd8(c, RL_PS1_CDROM + 3) & 7u;
}

static void ack(cd *c)
{
    wr8(c, RL_PS1_CDROM, 1);
    wr8(c, RL_PS1_CDROM + 3, 0x1F);
    rl_ps1_write(c->m, RL_PS1_I_STAT, 4, 0);
}

static uint32_t results(cd *c, uint8_t *out)
{
    uint32_t n = 0;
    while (n < 16 && (rd8(c, RL_PS1_CDROM) & 0x20u))
        out[n++] = rd8(c, RL_PS1_CDROM + 1);
    return n;
}

/** A pending SPU event must not skip CD-DA sectors when the CPU crosses five deadlines. */
TEST(cdda_mixes_each_sector_in_its_own_deadline_interval)
{
    cd c;
    CHECK(make_disc_image(6, NULL, true, NULL));
    CHECK(cd_open_image(&c));
    const uint8_t mode = 1, track = 1;
    command(&c, 0x0E, &mode, 1);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    ack(&c);
    command(&c, 0x03, &track, 1);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    ack(&c);

    int16_t samples[2 * RL_PS1_SPU_OUT];
    /* Half CD volume and half main volume produce 256, 512, ... */
    CHECK(rl_ps1_write(c.m, 0x1F801D80u, 4, 0x20002000u));
    CHECK(rl_ps1_write(c.m, 0x1F801DB0u, 4, 0x40004000u));
    rl_ps1_spu_samples(c.m, samples, RL_PS1_SPU_OUT);
    CHECK(rl_ps1_write(c.m, 0x1F801DAAu, 2, 1));
    uint64_t start = rl_sched_cycles(c.k), first = first_audio_delay(&c);
    uint32_t silence = (uint32_t)((start + first) / 768u - start / 768u);
    advance(&c, first + 4u * SECTOR_1X);
    CHECK_EQ(c.m->cd.audio.n, 588u);
    CHECK_EQ(rl_ps1_spu_samples(c.m, samples, RL_PS1_SPU_OUT), silence + 4u * 588u);
    for (uint32_t i = 0; i < silence + 4u * 588u; i++) {
        int16_t expected = i < silence ? 0 : (int16_t)(256u * (1u + (i - silence) / 588u));
        CHECK_EQ(samples[2u * i], expected);
        CHECK_EQ(samples[2u * i + 1u], expected);
    }
    cd_close(&c);
}

static uint8_t getstat(cd *c)
{
    uint8_t r[16] = {0};
    command(c, 0x01, NULL, 0);
    advance(c, ACK);
    results(c, r);
    ack(c);
    return r[0];
}

TEST(cdrom_lid_stops_the_read_and_disc_swap_changes_getid)
{
    cd c;
    CHECK(cd_open(&c, 30));
    uint8_t loc[3] = {0x00, 0x02, 0x05};
    command(&c, 0x02, loc, 3);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    ack(&c);
    command(&c, 0x06, NULL, 0);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    ack(&c);
    advance(&c, FIRST_1X);
    CHECK_EQ(int_type(&c), 1u);
    wr8(&c, RL_PS1_CDROM, 0);
    wr8(&c, RL_PS1_CDROM + 3, 0x80);
    CHECK_EQ(rd8(&c, RL_PS1_CDROM + 2), 155u);

    rl_ps1_cd_open_shell(c.m);
    advance(&c, SECTOR_1X);
    CHECK_EQ(int_type(&c), 0u);
    CHECK_EQ(getstat(&c), 0x10u);
    CHECK_EQ(getstat(&c), 0u);
    uint8_t r[16];
    command(&c, 0x06, NULL, 0);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 5u);
    CHECK_EQ(results(&c, r), 2u);
    CHECK_EQ(r[1], 0x80u);
    ack(&c);

    rl_ps1_disc_close(c.d);
    remove_disc();
    CHECK(make_disc_with_license(20, NULL, "Licensed by Sony Computer Entertainment Europe"));
    c.d = rl_ps1_disc_open_cue(g_cue, NULL, 0);
    CHECK(c.d);
    rl_ps1_cd_close_shell(c.m, c.d);
    CHECK_EQ(getstat(&c), 0x10u);
    advance(&c, SPIN_UP - ACK);
    CHECK_EQ(getstat(&c), 0x02u);
    wr8(&c, RL_PS1_CDROM, 0);
    wr8(&c, RL_PS1_CDROM + 3, 0x80);
    CHECK_EQ(rd8(&c, RL_PS1_CDROM) & 0x40u, 0u);
    CHECK_EQ(rd8(&c, RL_PS1_CDROM + 2), 0u);
    command(&c, 0x1A, NULL, 0);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    ack(&c);
    advance(&c, 0x4A00u);
    CHECK_EQ(int_type(&c), 2u);
    CHECK_EQ(results(&c, r), 8u);
    CHECK(memcmp(r + 4, "SCEE", 4) == 0);
    cd_close(&c);
}

TEST(cdrom_lid_spinup_is_ready_at_the_deadline_and_restarts)
{
    cd c;
    CHECK(cd_open(&c, 20));
    rl_ps1_cd_open_shell(c.m);
    rl_ps1_cd_close_shell(c.m, c.d);
    advance(&c, SPIN_UP / 2);
    rl_ps1_cd_open_shell(c.m);
    rl_ps1_cd_close_shell(c.m, c.d);
    advance(&c, SPIN_UP - ACK_STOPPED - 1);
    uint8_t r[16];
    command(&c, 0x13, NULL, 0);
    advance(&c, ACK_STOPPED);
    CHECK_EQ(int_type(&c), 5u);
    CHECK_EQ(results(&c, r), 2u);
    CHECK_EQ(r[0], 0x11u);
    CHECK_EQ(r[1], 0x80u);
    ack(&c);
    advance(&c, 1);
    command(&c, 0x13, NULL, 0);
    advance(&c, ACK - 1);
    CHECK_EQ(int_type(&c), 0u);
    advance(&c, 1);
    CHECK_EQ(int_type(&c), 3u);
    CHECK_EQ(results(&c, r), 3u);
    CHECK_EQ(r[0], 0x12u);
    cd_close(&c);
}

TEST(cdrom_test_reports_scex_counter_and_region)
{
    cd c;
    CHECK(cd_open(&c, 20));
    uint8_t r[16], sub = 0x04;
    command(&c, 0x19, &sub, 1);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    CHECK_EQ(results(&c, r), 1u);
    CHECK_EQ(r[0], 0x02u);
    ack(&c);
    sub = 0x05;
    command(&c, 0x19, &sub, 1);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    CHECK_EQ(results(&c, r), 3u);
    CHECK_EQ(r[1], 0u);
    CHECK_EQ(r[2], 0u);
    ack(&c);
    sub = 0x22;
    command(&c, 0x19, &sub, 1);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    CHECK_EQ(results(&c, r), 7u);
    CHECK(memcmp(r, "for U/C", 7) == 0);
    cd_close(&c);
}

TEST(cdrom_test21_reports_the_door_switch)
{
    cd c;
    CHECK(cd_open(&c, 20));
    uint8_t sub = 0x21, r[16];
    command(&c, 0x19, &sub, 1);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    CHECK_EQ(results(&c, r), 1u);
    CHECK_EQ(r[0], 0u);
    ack(&c);
    rl_ps1_cd_open_shell(c.m);
    command(&c, 0x19, &sub, 1);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    CHECK_EQ(results(&c, r), 1u);
    CHECK_EQ(r[0], 2u);
    cd_close(&c);
}

static const char *const unlock_parts[] = {"", "Licensed by", "Sony", "Computer", "Entertainment", "of America", "", ""};

static void drive_unlock_param(cd *c, uint8_t part, const char *param)
{
    uint8_t r[16];
    command(c, (uint8_t)(0x50 + part), (const uint8_t *)param, (uint32_t)strlen(param));
    advance(c, ACK);
    CHECK_EQ(int_type(c), 5u);
    CHECK_EQ(results(c, r), 2u);
    CHECK_EQ(r[1], 0x40u);
    ack(c);
}

static void drive_unlock_command(cd *c, uint8_t part)
{
    drive_unlock_param(c, part, unlock_parts[part]);
}

TEST(cdrom_rejects_same_length_invalid_parameter)
{
    cd c;
    CHECK(cd_open(&c, 20));
    for (uint8_t i = 0; i < 7; i++) {
        drive_unlock_param(&c, i, i == 2 ? "xxxx" : unlock_parts[i]);
        CHECK(!c.m->cd.unlocked);
    }
    cd_close(&c);
}

TEST(cdrom_unlock_requires_order_and_locks_again)
{
    cd c;
    CHECK(cd_open(&c, 20));
    drive_unlock_command(&c, 0);
    drive_unlock_command(&c, 2);
    for (uint8_t i = 1; i < 7; i++) {
        drive_unlock_command(&c, i);
        CHECK(!c.m->cd.unlocked);
    }
    for (uint8_t i = 0; i < 7; i++) {
        drive_unlock_command(&c, i);
        CHECK_EQ(c.m->cd.unlocked, i == 6);
    }
    drive_unlock_command(&c, 7);
    CHECK(!c.m->cd.unlocked);
    cd_close(&c);
}

static void expect_data_read(cd *c, uint8_t cmd, bool allowed)
{
    uint8_t r[16];
    command(c, cmd, NULL, 0);
    advance(c, ACK);
    CHECK_EQ(int_type(c), allowed ? 3u : 5u);
    CHECK_EQ(results(c, r), allowed ? 1u : 2u);
    if (!allowed)
        CHECK_EQ(r[1], 0x80u);
    ack(c);
}

TEST(cdrom_readn_and_reads_require_license_or_unlock_for_each_disc)
{
    cd c;
    CHECK(cd_open(&c, 20));
    expect_data_read(&c, 0x06, true);
    expect_data_read(&c, 0x1B, true);
    cd_close(&c);

    CHECK(cd_open(&c, 3)); /* No license sector. */
    expect_data_read(&c, 0x06, false);
    expect_data_read(&c, 0x1B, false);
    for (uint8_t i = 0; i < 7; i++)
        drive_unlock_command(&c, i);
    expect_data_read(&c, 0x06, true);
    expect_data_read(&c, 0x1B, true);
    rl_ps1_cd_open_shell(c.m);
    rl_ps1_cd_close_shell(c.m, c.d);
    advance(&c, SPIN_UP);
    expect_data_read(&c, 0x06, false);
    expect_data_read(&c, 0x1B, false);
    cd_close(&c);
}

TEST(cdrom_nop_acknowledges_after_the_response_time)
{
    cd c;
    CHECK(cd_open(&c, 20));
    command(&c, 0x01, NULL, 0);
    CHECK_EQ(rd8(&c, RL_PS1_CDROM) & 0x80u, 0x80u);
    advance(&c, ACK - 1);
    CHECK_EQ(int_type(&c), 0u);
    CHECK_EQ(rl_ps1_irq_stat(c.m) & RL_PS1_IRQ_CDROM, 0u);
    advance(&c, 1);
    CHECK_EQ(int_type(&c), 3u);
    CHECK_EQ(rl_ps1_irq_stat(c.m) & RL_PS1_IRQ_CDROM, RL_PS1_IRQ_CDROM);
    CHECK_EQ(rd8(&c, RL_PS1_CDROM) & 0x80u, 0u);
    uint8_t r[16];
    CHECK_EQ(results(&c, r), 1u);
    CHECK_EQ(r[0], 0x02u);
    CHECK_EQ(rd8(&c, RL_PS1_CDROM + 1), 0u);
    wr8(&c, RL_PS1_CDROM, 1);
    CHECK_EQ(rd8(&c, RL_PS1_CDROM + 3), 0xE3u);
    ack(&c);
    CHECK_EQ(int_type(&c), 0u);
    cd_close(&c);
}

TEST(cdrom_errors_answer_int5_with_the_error_byte)
{
    cd c;
    CHECK(cd_open(&c, 20));
    uint8_t r[16];
    uint8_t bad[3] = {0x00, 0x02, 0x7A};
    command(&c, 0x02, bad, 3);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 5u);
    CHECK_EQ(results(&c, r), 2u);
    CHECK_EQ(r[0], 0x03u);
    CHECK_EQ(r[1], 0x10u);
    ack(&c);
    command(&c, 0x02, bad, 2);
    advance(&c, ACK);
    CHECK_EQ(results(&c, r), 2u);
    CHECK_EQ(r[1], 0x20u);
    ack(&c);
    command(&c, 0x60, NULL, 0);
    advance(&c, ACK);
    CHECK_EQ(results(&c, r), 2u);
    CHECK_EQ(r[1], 0x40u);
    ack(&c);
    command(&c, 0x10, NULL, 0);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 5u);
    CHECK_EQ(results(&c, r), 2u);
    CHECK_EQ(r[1], 0x80u);
    ack(&c);
    cd_close(&c);
}

TEST(cdrom_readn_delivers_sectors_into_the_data_fifo)
{
    cd c;
    CHECK(cd_open(&c, 30));
    uint8_t r[16];
    /* ps1-tests cdrom/timing/main.cpp:290,305 reads from 00:02:16 right after Init; FIRST_1X is its average */
    uint8_t loc[3] = {0x00, 0x02, 0x16};
    command(&c, 0x02, loc, 3);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    ack(&c);
    command(&c, 0x06, NULL, 0);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    CHECK_EQ(results(&c, r), 1u);
    ack(&c);
    command(&c, 0x01, NULL, 0);
    advance(&c, ACK);
    CHECK_EQ(results(&c, r), 1u);
    CHECK_EQ(r[0], 0x42u);
    ack(&c);
    advance(&c, FIRST_1X - ACK - 1);
    CHECK_EQ(int_type(&c), 0u);
    advance(&c, 1);
    CHECK_EQ(int_type(&c), 1u);
    CHECK_EQ(results(&c, r), 1u);
    CHECK_EQ(r[0], 0x22u);
    wr8(&c, RL_PS1_CDROM, 0);
    wr8(&c, RL_PS1_CDROM + 3, 0x80);
    CHECK_EQ(rd8(&c, RL_PS1_CDROM) & 0x40u, 0x40u);
    ack(&c);
    uint32_t w = 0;
    rl_ps1_read(c.m, RL_PS1_CDROM + 2, 4, &w);
    CHECK_EQ(w, 166u | 167u << 8 | 168u << 16 | 169u << 24);
    for (uint32_t i = 4; i < 0x800; i++)
        CHECK_EQ(rd8(&c, RL_PS1_CDROM + 2), (uint8_t)(166u + i));
    CHECK_EQ(rd8(&c, RL_PS1_CDROM) & 0x40u, 0u);
    CHECK_EQ(rd8(&c, RL_PS1_CDROM + 2), (uint8_t)(166u + 0x7F8u));
    advance(&c, SECTOR_1X);
    CHECK_EQ(int_type(&c), 1u);
    ack(&c);
    command(&c, 0x10, NULL, 0);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    CHECK_EQ(results(&c, r), 8u);
    CHECK_EQ(r[0], 0x00u);
    CHECK_EQ(r[1], 0x02u);
    CHECK_EQ(r[2], 0x17u);
    CHECK_EQ(r[3], 0x02u);
    CHECK_EQ(r[6], 0x08u);
    ack(&c);
    cd_close(&c);
}

TEST(cdrom_pause_answers_twice_and_queues_the_second)
{
    cd c;
    CHECK(cd_open(&c, 30));
    command(&c, 0x06, NULL, 0);
    advance(&c, ACK);
    ack(&c);
    advance(&c, SECTOR_1X * 3);
    ack(&c);
    command(&c, 0x09, NULL, 0);
    advance(&c, ACK);
    while (int_type(&c) == 1) {
        ack(&c);
        advance(&c, 1);
    }
    CHECK_EQ(int_type(&c), 3u);
    uint8_t r[16];
    CHECK_EQ(results(&c, r), 1u);
    CHECK_EQ(r[0] & 0x20u, 0x20u);
    advance(&c, PAUSE_1X + 10);
    CHECK_EQ(int_type(&c), 3u);
    ack(&c);
    CHECK_EQ(int_type(&c), 2u);
    CHECK_EQ(results(&c, r), 1u);
    CHECK_EQ(r[0], 0x02u);
    ack(&c);
    cd_close(&c);
}

static uint64_t seek_to(cd *c, uint32_t sector)
{
    uint8_t loc[3] = {bcd(sector / 4500u), bcd(sector / 75u % 60u), bcd(sector % 75u)};
    command(c, 0x02, loc, 3);
    advance(c, ACK);
    ack(c);
    command(c, 0x15, NULL, 0);
    advance(c, ACK);
    if (int_type(c) != 3u)
        return 0;
    ack(c);
    return c->m->cd.due[CD_SEEKED] - ps1_now(c->m);
}

static uint64_t seek_duration_and_check_header(uint32_t from, uint32_t to)
{
    cd c;
    if (!cd_open(&c, 1200))
        return 0;
    uint64_t initial = seek_to(&c, from);
    if (!initial || initial > FIRST_1X * 2) {
        cd_close(&c);
        return 0;
    }
    advance(&c, initial);
    if (int_type(&c) != 2u) {
        cd_close(&c);
        return 0;
    }
    ack(&c);
    uint64_t duration = seek_to(&c, to);
    if (duration && duration <= FIRST_1X * 2) {
        advance(&c, duration - 1);
        if (int_type(&c) == 0u) {
            advance(&c, 1);
            if (int_type(&c) == 2u) {
                ack(&c);
                command(&c, 0x10, NULL, 0);
                advance(&c, ACK);
                uint8_t r[16];
                if (int_type(&c) == 3u && results(&c, r) == 8 && r[0] == bcd(to / 4500u) &&
                    r[1] == bcd(to / 75u % 60u) && r[2] == bcd(to % 75u)) {
                    cd_close(&c);
                    return duration;
                }
            }
        }
    }
    cd_close(&c);
    return 0;
}

TEST(cdrom_seek_reference_is_16_sectors_from_the_reset_head)
{
    cd c;
    CHECK(cd_open(&c, 60));
    uint64_t duration = seek_to(&c, 166); /* reset head at 00:02:00, target 00:02:16 */
    CHECK_EQ(duration, FIRST_1X - SECTOR_1X);
    advance(&c, duration);
    CHECK_EQ(int_type(&c), 2u);
    CHECK_EQ(c.m->cd.head, 166u);
    cd_close(&c);
}

TEST(cdrom_first_seek_after_lid_cycle_matches_cold_reset)
{
    cd c;
    CHECK(cd_open(&c, 60));
    const uint32_t target = 166; /* 00:02:16 */
    uint64_t cold = seek_to(&c, target);
    CHECK_EQ(cold, FIRST_1X - SECTOR_1X);
    advance(&c, cold - 1);
    CHECK_EQ(int_type(&c), 0u);
    advance(&c, 1);
    CHECK_EQ(int_type(&c), 2u);
    ack(&c);

    rl_ps1_cd_open_shell(c.m);
    rl_ps1_cd_close_shell(c.m, c.d);
    advance(&c, SPIN_UP);
    uint64_t after_lid = seek_to(&c, target);
    CHECK_EQ(after_lid, cold);
    advance(&c, after_lid - 1);
    CHECK_EQ(int_type(&c), 0u);
    advance(&c, 1);
    CHECK_EQ(int_type(&c), 2u);
    cd_close(&c);
}

TEST(cdrom_seek_deadline_depends_on_distance_from_completed_head)
{
    uint64_t forward = seek_duration_and_check_header(200, 400);
    uint64_t backward = seek_duration_and_check_header(600, 400);
    uint64_t farther = seek_duration_and_check_header(600, 1200);
    CHECK(forward > 0);
    CHECK_EQ(forward, backward);
    CHECK(farther > forward + 40000u);
}

/** @brief ps1-tests cdrom/timing/psx.log on a real console (decoded for its wrapping 16-bit timer): Pause's second response comes 2060496 cycles after its acknowledge at single speed and 1036808 at double speed; Init's acknowledge takes 75012. */
static void pause_second_after(uint8_t mode, uint32_t want)
{
    cd c;
    CHECK(cd_open(&c, 30));
    if (mode) {
        uint8_t p[1] = {mode};
        command(&c, 0x0E, p, 1);
        advance(&c, ACK);
        ack(&c);
    }
    command(&c, 0x06, NULL, 0);
    advance(&c, ACK);
    ack(&c);
    advance(&c, SECTOR_1X * 3);
    while (int_type(&c)) {
        ack(&c);
        advance(&c, 1);
    }
    command(&c, 0x09, NULL, 0);
    advance(&c, ACK);
    while (int_type(&c) == 1) {
        ack(&c);
        advance(&c, 1);
    }
    CHECK_EQ(int_type(&c), 3u);
    ack(&c);
    advance(&c, want - 1);
    CHECK_EQ(int_type(&c), 0u);
    advance(&c, 1);
    CHECK_EQ(int_type(&c), 2u);
    cd_close(&c);
}

TEST(cdrom_pause_second_response_matches_the_console_log)
{
    pause_second_after(0, 2060496);
    pause_second_after(0x80, 1036808);
}

TEST(cdrom_pause_when_already_idle_has_the_short_delay)
{
    cd c;
    CHECK(cd_open(&c, 20));
    command(&c, 0x09, NULL, 0);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    ack(&c);
    advance(&c, 0x1DF2u - 1);
    CHECK_EQ(int_type(&c), 0u);
    advance(&c, 1);
    CHECK_EQ(int_type(&c), 2u);
    cd_close(&c);
}

TEST(cdrom_init_acknowledge_matches_the_console_log)
{
    cd c;
    CHECK(cd_open(&c, 30));
    command(&c, 0x0A, NULL, 0);
    advance(&c, 75012 - 1);
    CHECK_EQ(int_type(&c), 0u);
    advance(&c, 1);
    CHECK_EQ(int_type(&c), 3u);
    cd_close(&c);
}

TEST(cdrom_toc_test_and_a_seek_past_the_end)
{
    cd c;
    CHECK(cd_open(&c, 30));
    uint8_t r[16];
    command(&c, 0x13, NULL, 0);
    advance(&c, ACK);
    CHECK_EQ(results(&c, r), 3u);
    CHECK_EQ(r[1], 0x01u);
    CHECK_EQ(r[2], 0x01u);
    ack(&c);
    uint8_t t0 = 0;
    command(&c, 0x14, &t0, 1);
    advance(&c, ACK);
    CHECK_EQ(results(&c, r), 3u);
    CHECK_EQ(r[1], 0x00u);
    CHECK_EQ(r[2], 0x02u);
    ack(&c);
    uint8_t sub = 0x20;
    command(&c, 0x19, &sub, 1);
    advance(&c, ACK);
    CHECK_EQ(results(&c, r), 4u);
    CHECK_EQ(r[3], 0xC2u);
    ack(&c);
    uint8_t loc[3] = {0x74, 0x30, 0x00};
    command(&c, 0x02, loc, 3);
    advance(&c, ACK);
    ack(&c);
    command(&c, 0x15, NULL, 0);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    ack(&c);
    advance(&c, FIRST_1X);
    CHECK_EQ(int_type(&c), 5u);
    CHECK_EQ(results(&c, r), 2u);
    CHECK_EQ(r[0], 0x04u);
    CHECK_EQ(r[1], 0x04u);
    ack(&c);
    cd_close(&c);
}

TEST(cdrom_dma_channel_3_reads_the_sector)
{
    cd c;
    CHECK(cd_open(&c, 30));
    uint8_t loc[3] = {0x00, 0x02, 0x03};
    command(&c, 0x02, loc, 3);
    advance(&c, ACK);
    ack(&c);
    command(&c, 0x06, NULL, 0);
    advance(&c, ACK);
    ack(&c);
    advance(&c, FIRST_1X);
    CHECK_EQ(int_type(&c), 1u);
    wr8(&c, RL_PS1_CDROM, 0);
    wr8(&c, RL_PS1_CDROM + 3, 0x80);
    ack(&c);
    rl_ps1_write(c.m, 0x1F8010F0u, 4, 0x0765C321u);
    rl_ps1_write(c.m, 0x1F8010B0u, 4, 0x10000);
    rl_ps1_write(c.m, 0x1F8010B4u, 4, 0x00010200u);
    rl_ps1_write(c.m, 0x1F8010B8u, 4, 0x11000000u);
    uint32_t w = 0;
    rl_ps1_read(c.m, 0x00010000u + 0x7FC, 4, &w);
    CHECK_EQ(w, (uint32_t)(uint8_t)(153u + 0x7FC) | (uint32_t)(uint8_t)(153u + 0x7FD) << 8 | (uint32_t)(uint8_t)(153u + 0x7FE) << 16 | (uint32_t)(uint8_t)(153u + 0x7FF) << 24);
    cd_close(&c);
}

/* P06: Play, Setmode report, auto-pause, CDDA bit, Forward/Backward, GetQ. */

/** @brief A disc of a data track (150..170) and an audio track 2 (index 1 at 170) to frame 210. */
static bool cd_audio(cd *c) { return cd_open_extra(c, 60, "  TRACK 02 AUDIO\r\n    INDEX 01 00:00:20\r\n"); }

/** @brief Runs command cmd to its acknowledge and acknowledges it. */
static void run_cmd(cd *c, uint8_t cmd, const uint8_t *p, uint32_t n)
{
    command(c, cmd, p, n);
    advance(c, ACK);
    CHECK_EQ(int_type(c), 3u);
    ack(c);
}

TEST(play_audio_only_with_the_cdda_bit)
{
    cd c;
    CHECK(cd_audio(&c));
    uint8_t mode = 0x01, tr = 0x02;
    run_cmd(&c, 0x0E, &mode, 1);
    run_cmd(&c, 0x03, &tr, 1);
    advance(&c, first_audio_delay(&c));
    CHECK_EQ(c.m->cd.audio.n, 588u); /* R407 consumes earlier sectors through SPU catch-up */
    cd_close(&c);
    CHECK(cd_audio(&c));
    mode = 0x00;
    run_cmd(&c, 0x0E, &mode, 1);
    run_cmd(&c, 0x03, &tr, 1);
    advance(&c, FIRST_1X + 4 * SECTOR_1X);
    CHECK_EQ(c.m->cd.audio.n, 0u);
    CHECK(c.m->cd.stat & 0x80u);
    cd_close(&c);
}

TEST(report_mode_follows_the_frame_tens_digit)
{
    cd c;
    CHECK(cd_audio(&c));
    uint8_t mode = 0x05, tr = 0x02;
    run_cmd(&c, 0x0E, &mode, 1);
    run_cmd(&c, 0x03, &tr, 1);
    advance(&c, first_audio_delay(&c));
    CHECK_EQ(int_type(&c), 1u);
    uint8_t r[16];
    CHECK_EQ(results(&c, r), 8u);
    CHECK_EQ(r[0], 0x82u);
    CHECK_EQ(r[1], 0x02u);
    CHECK_EQ(r[2], 0x01u);
    CHECK_EQ(r[3], 0x00u);
    CHECK_EQ(r[4], 0x02u); /* absolute 00:02:20: even frame tens digit */
    CHECK_EQ(r[5], 0x20u);
    ack(&c);
    advance(&c, 9 * SECTOR_1X);
    CHECK_EQ(int_type(&c), 0u);
    advance(&c, SECTOR_1X);
    CHECK_EQ(int_type(&c), 1u);
    CHECK_EQ(results(&c, r), 8u);
    CHECK_EQ(r[1], 0x02u);
    CHECK_EQ(r[3], 0x00u);
    CHECK_EQ(r[4], 0x80u); /* relative 00:00:10: odd frame tens digit */
    CHECK_EQ(r[5], 0x10u);
    cd_close(&c);
}

TEST(report_follows_the_frame_tens_digit_across_a_second)
{
    cd c;
    CHECK(make_disc_image(150, "  TRACK 02 AUDIO\r\n    INDEX 01 00:00:20\r\n", true, NULL));
    /* At the second rollover the device selects the right channel. Give it
     * a distinct peak, larger than any other sample in that sector. */
    FILE *bin = fopen(g_bin, "r+b");
    CHECK(bin);
    const uint8_t right_peak[] = {0x00, 0x70};
    CHECK_EQ(fseek(bin, 75 * RL_PS1_SECTOR_SIZE + 2, SEEK_SET), 0);
    CHECK_EQ(fwrite(right_peak, 1, sizeof right_peak, bin), sizeof right_peak);
    CHECK_EQ(fclose(bin), 0);
    CHECK(cd_open_image(&c));
    uint8_t mode = 0x05, tr = 0x02;
    run_cmd(&c, 0x0E, &mode, 1);
    run_cmd(&c, 0x03, &tr, 1);
    advance(&c, first_audio_delay(&c));
    uint8_t r[16];
    static const uint8_t seconds[] = {0x02, 0x80, 0x02, 0x80, 0x02, 0x80, 0x03};
    static const uint8_t frames[] = {0x20, 0x10, 0x40, 0x30, 0x60, 0x50, 0x00};
    for (uint32_t i = 0; i < sizeof frames; i++) {
        CHECK_EQ(int_type(&c), 1u);
        CHECK_EQ(results(&c, r), 8u);
        CHECK_EQ(r[1], 0x02u);
        CHECK_EQ(r[4], seconds[i]);
        CHECK_EQ(r[5], frames[i]);
        CHECK_EQ(r[7] >> 7, i == 6); /* selected channel follows the absolute second */
        if (i == 6)
            CHECK_EQ((uint32_t)r[6] | (uint32_t)r[7] << 8, 0xF000u);
        ack(&c);
        if (i + 1 < sizeof frames) {
            advance(&c, (i == 5 ? 4u : 9u) * SECTOR_1X);
            CHECK_EQ(int_type(&c), 0u);
            advance(&c, SECTOR_1X);
        }
    }
    cd_close(&c);
}

TEST(report_cadence_wraps_from_frame_70_to_00_after_five_sectors)
{
    cd c;
    CHECK(cd_open_extra(&c, 100, "  TRACK 02 AUDIO\r\n    INDEX 01 00:00:70\r\n"));
    uint8_t mode = 0x05, tr = 0x02;
    run_cmd(&c, 0x0E, &mode, 1);
    run_cmd(&c, 0x03, &tr, 1);
    advance(&c, first_audio_delay(&c));
    CHECK_EQ(int_type(&c), 1u);
    ack(&c);
    advance(&c, 4 * SECTOR_1X);
    CHECK_EQ(int_type(&c), 0u);
    advance(&c, SECTOR_1X);
    CHECK_EQ(int_type(&c), 1u);
    cd_close(&c);
}

TEST(report_off_gives_no_int1_while_playing)
{
    cd c;
    CHECK(cd_audio(&c));
    uint8_t mode = 0x01, tr = 0x02;
    run_cmd(&c, 0x0E, &mode, 1);
    run_cmd(&c, 0x03, &tr, 1);
    advance(&c, FIRST_1X + 12 * SECTOR_1X);
    CHECK_EQ(int_type(&c), 0u);
    cd_close(&c);
}

TEST(autopause_ends_the_track_with_int4_and_stops_playing)
{
    cd c;
    CHECK(make_disc_image(60, "  TRACK 02 AUDIO\r\n    INDEX 01 00:00:20\r\n", true, NULL));
    CHECK(cd_open_image(&c));
    uint8_t mode = 0x03, tr = 0x01;
    run_cmd(&c, 0x0E, &mode, 1);
    run_cmd(&c, 0x03, &tr, 1);
    advance(&c, first_audio_delay(&c) + 18 * SECTOR_1X);
    CHECK(c.m->cd.stat & 0x80u);
    CHECK_EQ(int_type(&c), 0u);
    advance(&c, SECTOR_1X);
    CHECK_EQ(int_type(&c), 4u);
    uint8_t r[16];
    CHECK_EQ(results(&c, r), 1u);
    CHECK_EQ(r[0] & 0x80u, 0u);
    CHECK_EQ(c.m->cd.stat & 0x80u, 0u);
    CHECK_EQ(c.m->cd.pos, 170u); /* track 2 starts here, well before lead-out */
    cd_close(&c);
}

TEST(without_autopause_play_runs_on_to_the_lead_out)
{
    cd c;
    CHECK(cd_audio(&c));
    uint8_t mode = 0x01, tr = 0x02;
    run_cmd(&c, 0x0E, &mode, 1);
    run_cmd(&c, 0x03, &tr, 1);
    advance(&c, FIRST_1X + 38 * SECTOR_1X);
    CHECK(c.m->cd.stat & 0x80u);
    cd_close(&c);
}

TEST(forward_and_backward_scan_while_playing)
{
    cd c;
    CHECK(make_disc_image(60, "  TRACK 02 AUDIO\r\n    INDEX 01 00:00:20\r\n", true, NULL));
    CHECK(cd_open_image(&c));
    uint8_t mode = 0x01, tr = 0x01;
    run_cmd(&c, 0x0E, &mode, 1);
    run_cmd(&c, 0x03, &tr, 1);
    advance(&c, first_audio_delay(&c));
    uint32_t p0 = c.m->cd.pos;
    CHECK_EQ(rl_ps1_disc_track_at(c.d, p0), 1u);
    run_cmd(&c, 0x04, NULL, 0);
    advance(&c, 3 * SECTOR_1X);
    CHECK_EQ(c.m->cd.pos, p0 + 3u * 12u);
    CHECK_EQ(rl_ps1_disc_track_at(c.d, c.m->cd.pos), 2u);
    uint32_t p1 = c.m->cd.pos;
    run_cmd(&c, 0x05, NULL, 0);
    advance(&c, 2 * SECTOR_1X);
    CHECK_EQ(c.m->cd.pos, p1 - 2u * 12u);
    CHECK_EQ(rl_ps1_disc_track_at(c.d, c.m->cd.pos), 1u);
    run_cmd(&c, 0x03, NULL, 0);
    uint32_t p2 = c.m->cd.pos;
    advance(&c, 3 * SECTOR_1X);
    CHECK_EQ(c.m->cd.pos, p2 + 3u);
    cd_close(&c);
}

TEST(forward_when_not_playing_is_an_error)
{
    cd c;
    CHECK(cd_audio(&c));
    uint8_t r[16];
    command(&c, 0x04, NULL, 0);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 5u);
    CHECK_EQ(results(&c, r), 2u);
    CHECK_EQ(r[1], 0x80u);
    cd_close(&c);
}

TEST(getq_answers_the_sub_q_of_the_position)
{
    cd c;
    CHECK(cd_audio(&c));
    uint8_t mode = 0x01, tr = 0x02, p[2] = {0, 0};
    run_cmd(&c, 0x0E, &mode, 1);
    run_cmd(&c, 0x03, &tr, 1);
    advance(&c, FIRST_1X + 2 * SECTOR_1X);
    command(&c, 0x1D, p, 2);
    advance(&c, ACK);
    CHECK_EQ(int_type(&c), 3u);
    uint8_t r[16];
    CHECK_EQ(results(&c, r), 10u);
    CHECK_EQ(r[0], 0x01u);
    CHECK_EQ(r[1], 0x02u);
    CHECK_EQ(r[2], 0x01u);
    cd_close(&c);
}