/**
 * @file cdd_test.c
 * @brief The Sega CD drive against an in-memory disc: a 300-sector data
 * track at LBA 0 and a 150-sector audio track at LBA 300, lead-out at 450.
 * Covers the nibble checksums, the table of contents reports, the status
 * transitions, the seek latency, the 75 Hz level 4 interrupt and playback
 * into the controller and the DAC (ares md/mcd/cdd.cpp).
 */
#include "runner.h"
#include "cdd.h"

#include <string.h>

static segacd_cdd d;
static segacd_cdc c;
static segacd_cdda a;
static int reads;

static uint8_t bcd(int v)
{
    return (uint8_t)((v / 10) << 4 | (v % 10));
}

static bool disc_toc(void *user, segacd_toc *t)
{
    (void)user;
    memset(t, 0, sizeof *t);
    t->count = 2;
    t->track[0].lba = 0;
    t->track[0].type = SEGACD_TRACK_DATA;
    t->track[1].lba = 300;
    t->track[1].type = SEGACD_TRACK_AUDIO;
    t->lead_out = 450;
    return true;
}

static bool disc_read(void *user, int32_t lba, uint8_t *out, bool *edc_verified)
{
    (void)edc_verified;
    (void)user;
    reads++;
    if (lba < 0 || lba >= 450)
        return false;
    if (lba >= 300) {
        for (uint32_t i = 0; i < SEGACD_SECTOR; i += 4) {
            int16_t l = (int16_t)(lba * 16 + (int32_t)(i / 4));
            int16_t r = (int16_t)-l;
            out[i] = (uint8_t)l;
            out[i + 1] = (uint8_t)((uint16_t)l >> 8);
            out[i + 2] = (uint8_t)r;
            out[i + 3] = (uint8_t)((uint16_t)r >> 8);
        }
        return true;
    }
    memset(out, 0xFF, 12);
    out[0] = out[11] = 0;
    int32_t f = lba + 150;
    out[12] = bcd(f / 4500);
    out[13] = bcd(f / 75 % 60);
    out[14] = bcd(f % 75);
    out[15] = 1;
    for (uint32_t i = 16; i < SEGACD_SECTOR; i++)
        out[i] = (uint8_t)(lba + (int32_t)i);
    return true;
}

static const segacd_disc_ops disc = {.toc = disc_toc, .read_raw = disc_read};

static void command(const uint8_t n[9])
{
    uint8_t cmd[10];
    memcpy(cmd, n, 9);
    segacd_cdd_checksum(cmd);
    for (uint32_t i = 0; i < 10; i += 2)
        segacd_cdd_io_write(&d, 0x042 + i, (uint16_t)(cmd[i] << 8 | cmd[i + 1]), true, true);
}

static void status(uint8_t out[10])
{
    for (uint32_t i = 0; i < 10; i += 2) {
        uint16_t w = segacd_cdd_io_read(&d, 0x038 + i);
        out[i] = w >> 8 & 0xF;
        out[i + 1] = w & 0xF;
    }
}

static void boot(void)
{
    memset(&d, 0, sizeof d);
    d.cdc = &c;
    d.dac = &a;
    segacd_cdc_reset(&c);
    reads = 0;
    segacd_cdd_reset(&d, &disc);
    segacd_cdd_io_write(&d, 0x036, 4, false, true);
    d.irq.enable = true;
    d.irq.pending = false;
}

static void ready(void)
{
    boot();
    for (int i = 0; i < 8000 && d.status_code == SEGACD_CDD_READING_TOC; i++)
        segacd_cdd_tick(&d);
}

static void request(uint8_t kind, uint8_t t1, uint8_t t0, uint8_t out[10])
{
    uint8_t n[9] = { SEGACD_CDD_CMD_REQUEST, 0, 0, kind, t1, t0, 0, 0, 0 };
    command(n);
    status(out);
}

static bool preview_disc_read(void *user, int32_t lba, uint8_t *out, bool *edc_verified)
{
    if (!disc_read(user, lba, out, edc_verified))
        return false;
    if (lba == 11) {
        out[15] = 2;
        out[18] |= 0x20;
        out[22] = out[18];
    }
    return true;
}

static uint8_t decoder_reg(uint8_t r)
{
    segacd_cdc_io_write(&c, 4, r, false, true);
    return (uint8_t)segacd_cdc_io_read(&c, 6);
}

TEST(cdd_cdc_reports_next_raw_mode_separately_from_current_header)
{
    ready();
    d.disc.read_raw = preview_disc_read;
    d.sector = 10;
    d.status_code = SEGACD_CDD_PLAYING;
    c.address = 0xA;
    segacd_cdc_reg_write(&c, 0x84);
    segacd_cdd_tick(&d);
    CHECK_EQ(c.decoded, 1u);
    CHECK_EQ(decoder_reg(7), 1);
    CHECK_EQ(decoder_reg(0xE) & 0xF0u, 0x20);
    segacd_cdd_tick(&d);
    CHECK_EQ(c.decoded, 2u);
    CHECK_EQ(decoder_reg(7), 2);
    CHECK_EQ(decoder_reg(0xE) & 0xF0u, 0x10);
}

TEST(cdd_checksum_is_the_inverted_nibble_sum)
{
    uint8_t n[10] = { 2, 0, 0, 4, 0, 0, 0, 0, 0, 0 };
    segacd_cdd_checksum(n);
    CHECK_EQ(n[9], 0x9);
    CHECK(segacd_cdd_checksum_ok(n));
    n[9] ^= 1;
    CHECK(!segacd_cdd_checksum_ok(n));
    uint8_t z[10] = { 0 };
    segacd_cdd_checksum(z);
    CHECK_EQ(z[9], 0xF);
}

TEST(cdd_bad_command_checksum_reports_checksum_error)
{
    ready();
    segacd_cdd_io_write(&d, 0x042, 0x0200, true, true);
    segacd_cdd_io_write(&d, 0x044, 0x0000, true, true);
    segacd_cdd_io_write(&d, 0x046, 0x0000, true, true);
    segacd_cdd_io_write(&d, 0x048, 0x0000, true, true);
    segacd_cdd_io_write(&d, 0x04A, 0x0000, true, true);
    uint8_t s[10];
    status(s);
    CHECK_EQ(s[0], SEGACD_CDD_CHECKSUM_ERROR);
    CHECK(segacd_cdd_checksum_ok(s));
}

TEST(cdd_reads_the_toc_from_the_lead_in_then_pauses)
{
    boot();
    CHECK_EQ(d.status_code, SEGACD_CDD_READING_TOC);
    CHECK_EQ(d.sector, -7350);
    int ticks = 0;
    while (d.status_code == SEGACD_CDD_READING_TOC && ticks < 8000) {
        segacd_cdd_tick(&d);
        ticks++;
    }
    CHECK_EQ(ticks, 7200);
    CHECK_EQ(d.status_code, SEGACD_CDD_PAUSED);
    CHECK_EQ(d.sector, -150);
    CHECK_EQ(d.track, 1);
    CHECK(d.toc_read);
}

TEST(cdd_toc_reports_tracks_length_and_starts_in_nibbles)
{
    ready();
    uint8_t s[10];
    request(SEGACD_CDD_REQ_TRACKS, 0, 0, s);
    uint8_t want_tracks[9] = { SEGACD_CDD_PAUSED, 4, 0, 1, 0, 2, 0, 0, 0 };
    CHECK(memcmp(s, want_tracks, 9) == 0);
    CHECK(segacd_cdd_checksum_ok(s));

    request(SEGACD_CDD_REQ_LENGTH, 0, 0, s);
    uint8_t want_len[9] = { SEGACD_CDD_PAUSED, 3, 0, 0, 0, 8, 0, 0, 0 };
    CHECK(memcmp(s, want_len, 9) == 0);
    CHECK(segacd_cdd_checksum_ok(s));

    request(SEGACD_CDD_REQ_TRACK_START, 0, 1, s);
    uint8_t want_t1[9] = { SEGACD_CDD_PAUSED, 5, 0, 0, 0, 2, 8, 0, 1 };
    CHECK(memcmp(s, want_t1, 9) == 0);

    request(SEGACD_CDD_REQ_TRACK_START, 0, 2, s);
    uint8_t want_t2[9] = { SEGACD_CDD_PAUSED, 5, 0, 0, 0, 6, 0, 0, 2 };
    CHECK(memcmp(s, want_t2, 9) == 0);
    CHECK(segacd_cdd_checksum_ok(s));

    request(SEGACD_CDD_REQ_TRACK, 0, 0, s);
    CHECK_EQ(s[1], 2);
    CHECK_EQ(s[2], 0);
    CHECK_EQ(s[3], 1);

    request(SEGACD_CDD_REQ_ERROR, 0, 0, s);
    CHECK_EQ(s[1], 6);
    CHECK_EQ(s[2] | s[3] | s[4] | s[5] | s[6] | s[7] | s[8], 0);
}

TEST(cdd_seek_takes_ares_latency_then_plays_data_into_the_cdc)
{
    ready();
    segacd_cdc_io_write(&c, 0x004, 0x000A, false, true);
    segacd_cdc_io_write(&c, 0x006, 0x80, false, true);
    uint8_t seek[9] = { SEGACD_CDD_CMD_SEEK_PLAY, 0, 0, 0, 0, 2, 1, 3, 0 };
    command(seek);
    uint8_t s[10];
    status(s);
    CHECK_EQ(s[0], SEGACD_CDD_SEEKING);
    CHECK_EQ(s[1], 0xF);
    CHECK_EQ(d.sector, 10);
    CHECK_EQ(d.latency, 11);
    int ticks = 0;
    while (d.status_code == SEGACD_CDD_SEEKING && ticks < 100) {
        segacd_cdd_tick(&d);
        ticks++;
    }
    CHECK_EQ(ticks, 11);
    CHECK_EQ(d.status_code, SEGACD_CDD_PLAYING);
    CHECK_EQ(d.track, 1);
    CHECK_EQ(c.decoded, 0u);
    segacd_cdd_tick(&d);
    segacd_cdd_tick(&d);
    CHECK_EQ(c.decoded, 2u);
    CHECK_EQ(d.sector, 12);
    CHECK_EQ(c.header[0], 0x00);
    CHECK_EQ(c.header[1], 0x02);
    CHECK_EQ(c.header[2], 0x11);
    CHECK_EQ(c.header[3], 0x01);

    request(SEGACD_CDD_REQ_ABSOLUTE, 0, 0, s);
    uint8_t want_abs[9] = { SEGACD_CDD_PLAYING, 0, 0, 0, 0, 2, 1, 2, 4 };
    CHECK(memcmp(s, want_abs, 9) == 0);
    request(SEGACD_CDD_REQ_RELATIVE, 0, 0, s);
    uint8_t want_rel[9] = { SEGACD_CDD_PLAYING, 1, 0, 0, 0, 0, 1, 2, 4 };
    CHECK(memcmp(s, want_rel, 9) == 0);
    CHECK_EQ(segacd_cdd_io_read(&d, 0x036), 0x0104);
}

TEST(cdd_long_seek_latency_grows_with_radius)
{
    ready();
    uint8_t seek[9] = { SEGACD_CDD_CMD_SEEK_PAUSE, 0, 0, 6, 0, 0, 0, 0, 0 };
    command(seek);
    CHECK(d.latency > 11);
    CHECK(d.latency < 11 + 113);
    uint16_t far = d.latency;
    int ticks = 0;
    while (d.status_code == SEGACD_CDD_SEEKING && ticks < 1000) {
        segacd_cdd_tick(&d);
        ticks++;
    }
    CHECK_EQ(ticks, far);
    CHECK_EQ(d.status_code, SEGACD_CDD_PAUSED);
}

TEST(cdd_idle_after_seek_reports_track_like_ares)
{
    ready();
    uint8_t seek[9] = { SEGACD_CDD_CMD_SEEK_PAUSE, 0, 0, 0, 0, 2, 0, 3, 0 };
    command(seek);
    while (d.status_code == SEGACD_CDD_SEEKING)
        segacd_cdd_tick(&d);
    uint8_t idle[9] = { 0 };
    command(idle);
    uint8_t s[10];
    status(s);
    CHECK_EQ(s[0], SEGACD_CDD_PAUSED);
    CHECK_EQ(s[1], 2);
    CHECK_EQ(s[2], 0);
    CHECK_EQ(s[3], 1);
}

TEST(cdd_track_cue_reports_seek_then_plays_from_track_start)
{
    ready();
    uint8_t s[10];
    const uint8_t cue[9] = {SEGACD_CDD_CMD_TRACK_CUE, 0, 0, 2};
    command(cue);
    status(s);
    CHECK_EQ(s[0], SEGACD_CDD_SEEKING);
    CHECK_EQ(s[1], 0xF);
    for (unsigned i = 2; i < 9; i++)
        CHECK_EQ(s[i], 0);
    CHECK(segacd_cdd_checksum_ok(s));
    for (unsigned i = 0; i < 100 && d.status_code == SEGACD_CDD_SEEKING; i++)
        segacd_cdd_tick(&d);
    request(SEGACD_CDD_REQ_TRACK, 0, 0, s);
    CHECK_EQ(s[0], SEGACD_CDD_PLAYING);
    CHECK_EQ(s[3], 2);
    request(SEGACD_CDD_REQ_RELATIVE, 0, 0, s);
    CHECK_EQ(s[6], 0);
    CHECK_EQ(s[7], 0);
    segacd_cdd_sample(&d);
    CHECK_EQ(d.raw_lba, 300);
    const uint8_t missing[9] = {SEGACD_CDD_CMD_TRACK_CUE, 0, 0, 3};
    command(missing);
    status(s);
    CHECK_EQ(s[0], SEGACD_CDD_COMMAND_ERROR);
    CHECK_EQ(d.sector, 300);
}

TEST(cdd_reports_disc_end_at_the_lead_out_position)
{
    ready();
    d.sector = 449;
    d.track = 2;
    const uint8_t play[9] = {SEGACD_CDD_CMD_PLAY};
    command(play);
    for (unsigned i = 0; i < 588; i++)
        segacd_cdd_sample(&d);
    uint8_t s[10];
    request(SEGACD_CDD_REQ_TRACK, 0, 0, s);
    CHECK_EQ(s[0], 0xC);
    CHECK_EQ(s[2], 0xA);
    CHECK_EQ(s[3], 0xA);
    CHECK(segacd_cdd_checksum_ok(s));
    request(SEGACD_CDD_REQ_ABSOLUTE, 0, 0, s);
    CHECK_EQ(s[5], 8);
    CHECK_EQ(s[6], 0);
    CHECK_EQ(s[7], 0);
}

TEST(cdd_stop_pause_play_and_lead_out)
{
    ready();
    uint8_t play[9] = { SEGACD_CDD_CMD_PLAY };
    command(play);
    CHECK_EQ(d.status_code, SEGACD_CDD_PLAYING);
    uint8_t pause[9] = { SEGACD_CDD_CMD_PAUSE };
    command(pause);
    CHECK_EQ(d.status_code, SEGACD_CDD_PAUSED);
    uint8_t stop[9] = { SEGACD_CDD_CMD_STOP };
    command(stop);
    uint8_t s[10];
    status(s);
    CHECK_EQ(s[0], SEGACD_CDD_STOPPED);
    segacd_cdd_tick(&d);
    CHECK_EQ(d.status_code, SEGACD_CDD_READING_TOC);
    CHECK_EQ(d.sector, 0);
    segacd_cdd_tick(&d);
    CHECK_EQ(d.status_code, SEGACD_CDD_PAUSED);

    d.sector = 298;
    d.track = 1;
    command(play);
    segacd_cdd_tick(&d);
    segacd_cdd_tick(&d);
    CHECK_EQ(d.track, 2);
    CHECK_EQ(d.sector, 300);
    d.sector = 449;
    d.sample = 2348;
    segacd_cdd_sample(&d);
    CHECK_EQ(d.status_code, SEGACD_CDD_LEAD_OUT_AREA);
    CHECK_EQ(d.track, 0xAA);
    request(SEGACD_CDD_REQ_TRACK, 0, 0, s);
    CHECK_EQ(s[0], SEGACD_CDD_LEAD_OUT_AREA);
}

static bool mode2_read(void *user, int32_t lba, uint8_t *out, bool *edc_verified)
{
    if (!disc_read(user, lba, out, edc_verified))
        return false;
    out[15] = 2;
    return true;
}

TEST(cdd_delivers_the_raw_sector_mode_to_head3)
{
    ready();
    d.disc.read_raw = mode2_read;
    segacd_cdc_io_write(&c, 0x004, 0x000A, false, true);
    segacd_cdc_io_write(&c, 0x006, 0x0084, false, true);
    segacd_cdc_io_write(&c, 0x006, 0x0008, false, true);
    const uint8_t cue[9] = {SEGACD_CDD_CMD_TRACK_CUE, 0, 0, 1};
    command(cue);
    for (unsigned i = 0; i < 200 && d.status_code == SEGACD_CDD_SEEKING; i++)
        segacd_cdd_tick(&d);
    CHECK_EQ(d.status_code, SEGACD_CDD_PLAYING);
    segacd_cdd_tick(&d);
    CHECK_EQ(c.decoded, 1u);
    segacd_cdc_io_write(&c, 0x004, 0x0007, false, true);
    CHECK_EQ(segacd_cdc_io_read(&c, 0x006) & 0xFFu, 0x02u);
}

TEST(cdd_forward_and_reverse_scan_until_play)
{
    ready();
    d.sector = 100;
    uint8_t ff[9] = { SEGACD_CDD_CMD_FORWARD };
    command(ff);
    CHECK_EQ(d.status_code, SEGACD_CDD_SCANNING);
    segacd_cdd_tick(&d);
    segacd_cdd_tick(&d);
    CHECK_EQ(d.sector, 100 + 2 * SEGACD_CDD_SCAN_STEP);
    uint8_t rew[9] = { SEGACD_CDD_CMD_REVERSE };
    command(rew);
    segacd_cdd_tick(&d);
    CHECK_EQ(d.sector, 100 + SEGACD_CDD_SCAN_STEP);
    uint8_t play[9] = { SEGACD_CDD_CMD_PLAY };
    command(play);
    CHECK_EQ(d.status_code, SEGACD_CDD_PLAYING);
    d.sector = -100;
    command(rew);
    segacd_cdd_tick(&d);
    CHECK_EQ(d.sector, -130);
    segacd_cdd_tick(&d);
    CHECK_EQ(d.status_code, SEGACD_CDD_LEAD_IN_AREA);
}

TEST(cdd_tray_opens_and_closes_into_a_new_toc_read)
{
    ready();
    uint8_t open[9] = { SEGACD_CDD_CMD_DOOR_OPEN };
    command(open);
    CHECK_EQ(d.status_code, SEGACD_CDD_TRAY_MOVING);
    segacd_cdd_tick(&d);
    CHECK_EQ(d.status_code, SEGACD_CDD_DOOR_OPENED);
    uint8_t close[9] = { SEGACD_CDD_CMD_DOOR_CLOSE };
    command(close);
    CHECK_EQ(d.status_code, SEGACD_CDD_TRAY_MOVING);
    segacd_cdd_tick(&d);
    CHECK_EQ(d.status_code, SEGACD_CDD_READING_TOC);
    CHECK_EQ(d.sector, -7350);
    segacd_cdd_eject(&d);
    CHECK_EQ(d.status_code, SEGACD_CDD_NO_DISC);
    uint8_t s[10];
    request(SEGACD_CDD_REQ_TRACKS, 0, 0, s);
    CHECK_EQ(s[0], SEGACD_CDD_NO_DISC);
    uint8_t bad[9] = { 5 };
    command(bad);
    status(s);
    CHECK_EQ(s[0], SEGACD_CDD_COMMAND_ERROR);
}

TEST(cdd_irq4_follows_hock_and_the_75hz_tick)
{
    ready();
    segacd_cdd_io_write(&d, 0x036, 0, false, true);
    d.irq.pending = false;
    CHECK_EQ(segacd_cdd_io_read(&d, 0x036) & 4, 0);
    segacd_cdd_io_write(&d, 0x036, 4, false, true);
    CHECK(d.irq.pending);
    d.irq.pending = false;
    d.divider = 0;
    uint8_t n[9] = { SEGACD_CDD_CMD_REQUEST };
    command(n);
    uint64_t t0 = d.ticks;
    segacd_cdd_step(&d, SEGACD_CDD_TICK - 1);
    CHECK(!d.irq.pending);
    CHECK_EQ(d.ticks, t0);
    segacd_cdd_step(&d, 1);
    CHECK(d.irq.pending);
    CHECK_EQ(d.ticks, t0 + 1);
    d.irq.pending = false;
    segacd_cdd_step(&d, SEGACD_CDD_TICK);
    CHECK(!d.irq.pending);
    command(n);
    for (int i = 0; i < 75 * 2; i++)
        segacd_cdd_step(&d, SEGACD_SUB_HZ / 150);
    CHECK_EQ(d.ticks, t0 + 2 + 75);
    CHECK(d.irq.pending);
    segacd_cdd_io_write(&d, 0x036, 0, false, true);
    uint64_t t1 = d.ticks;
    segacd_cdd_step(&d, SEGACD_CDD_TICK * 3);
    CHECK_EQ(d.ticks, t1);
}

static bool audio_subcode(void *user, int32_t lba, uint8_t *out)
{
    (void)user;
    memset(out, 0, 96);
    out[0] = (uint8_t)(lba >> 8);
    out[1] = (uint8_t)lba;
    return true;
}

TEST(cdd_graphics_follow_each_audio_sector_even_between_drive_ticks)
{
    boot();
    d.disc.read_subcode = audio_subcode;
    d.track = 2;
    d.sector = 300;
    d.status_code = SEGACD_CDD_PLAYING;
    segacd_cdd_sample(&d);
    CHECK_EQ(d.subcode_address, 98);
    CHECK_EQ(segacd_cdd_io_read(&d, 0x162), 300);
    d.subcode_pending = false;
    segacd_cdd_tick(&d);
    for (unsigned i = 1; i < 588; ++i)
        segacd_cdd_sample(&d);
    CHECK(!d.subcode_pending);
    CHECK_EQ(d.sector, 301);
    segacd_cdd_sample(&d);
    CHECK(d.subcode_pending);
    CHECK_EQ(d.subcode_address, 68);
    CHECK_EQ(segacd_cdd_io_read(&d, 0x144), 301);
}

TEST(cdd_audio_track_feeds_the_dac_at_44100_hz)
{
    ready();
    segacd_cdda_reset(&a);
    d.sector = 300;
    d.track = 2;
    uint8_t play[9] = { SEGACD_CDD_CMD_PLAY };
    command(play);
    CHECK_EQ(d.status_code, SEGACD_CDD_PLAYING);
    CHECK_EQ(d.track, 2);
    CHECK_EQ(segacd_cdd_io_read(&d, 0x036) & 0x100, 0);
    d.pcm = 0;
    reads = 0;
    segacd_cdd_step(&d, SEGACD_SUB_HZ / 100);
    CHECK_EQ(reads, 1);
    CHECK_EQ(a.count, 441u);
    int16_t out[4];
    CHECK_EQ(segacd_cdda_drain(&a, out, 2), 2u);
    CHECK_EQ(out[0], (int16_t)(300 * 16 / 2));
    CHECK_EQ(out[1], (int16_t)(-300 * 16 / 2));
    CHECK_EQ(out[2], (int16_t)((300 * 16 + 1) / 2));
    CHECK_EQ(d.sector, 300 + 441 / 588);
    CHECK_EQ(d.sample, (441 % 588) * 4);
    segacd_cdd_step(&d, SEGACD_SUB_HZ / 100);
    CHECK_EQ(d.sector, 301);
    CHECK_EQ(d.sample, (882 - 588) * 4);
}
