/**
 * @file wd_test.c
 * @brief The WD floppy controllers on synthetic disks: type I timing per
 * step rate for the FD1793 and WD1772, track 0, verify, WD1772 spin-up and
 * spin-down, read and write sector (MFM and FM, inverted bus), record not
 * found, CRC and deleted marks, multiple sectors, read address, write
 * track, force interrupt and lost data, with expected times derived from
 * MAME's constants.
 */
#include "runner.h"
#include "wd.h"

#include <stdlib.h>
#include <string.h>

#define MS 1000000ull
#define REV_NS 200000000ull
#define MAX_EDGES 8192

#define FD179X_COMMAND_COMMIT 12u
#define FD179X_REGISTER_COMMIT 4u
#define FD1771_COMMAND_COMMIT 10u
#define WD1772_COMMAND_COMMIT 48u
#define DIGITAL_RATIO 4u
#define VERIFY_SETTLE 30000u
#define SPINUP_PULSES 6u
#define SPINDOWN_PULSES 8u
#define SCAN_PULSES 5u

static const unsigned FD179X_STEPS[4] = {6000, 12000, 20000, 30000};
static const unsigned FD1771_STEPS[4] = {12000, 12000, 20000, 40000};
static const unsigned WD1772_STEPS[4] = {12000, 24000, 4000, 6000};

typedef struct {
    uint64_t ns[MAX_EDGES];
    bool level[MAX_EDGES];
    unsigned count;
} edges;

typedef struct {
    rl_wd *w;
    rl_floppy_drive d;
    rl_floppy_image img;
    rl_floppy_sector secs[4][16];
    uint8_t data[4][16][512];
    edges drq, intrq;
} fixture;

static fixture fx;

static void log_edge(edges *e, uint64_t ns, bool level)
{
    if (e->count < MAX_EDGES) {
        e->ns[e->count] = ns;
        e->level[e->count] = level;
        e->count++;
    }
}

static void on_drq(void *user, uint64_t ns, bool level)
{
    (void)user;
    log_edge(&fx.drq, ns, level);
}

static void on_intrq(void *user, uint64_t ns, bool level)
{
    (void)user;
    log_edge(&fx.intrq, ns, level);
}

static uint64_t clocks_ns(unsigned clocks, uint32_t hz) { return (uint64_t)clocks * 1000000000ull / hz; }

static uint64_t last_rise(const edges *e)
{
    for (unsigned i = e->count; i > 0; i--)
        if (e->level[i - 1])
            return e->ns[i - 1];
    return 0;
}

static unsigned rises(const edges *e)
{
    unsigned n = 0;
    for (unsigned i = 0; i < e->count; i++)
        n += e->level[i];
    return n;
}

static void track_sectors(unsigned cyl, rl_floppy_encoding enc, unsigned count, uint8_t n, uint8_t id_c)
{
    rl_floppy_track *t = &fx.img.tracks[cyl];
    memset(t, 0, sizeof *t);
    t->kind = RL_FLOPPY_TRACK_SECTORS;
    t->sec.encoding = enc;
    t->sec.cell = enc == RL_FLOPPY_MFM ? 2000 : 4000;
    t->sec.gap4a = enc == RL_FLOPPY_MFM ? 80 : 40;
    t->sec.gap1 = enc == RL_FLOPPY_MFM ? 50 : 26;
    t->sec.gap2 = enc == RL_FLOPPY_MFM ? 22 : 11;
    t->sec.gap3 = enc == RL_FLOPPY_MFM ? 84 : 27;
    t->sec.filler = enc == RL_FLOPPY_MFM ? 0x4E : 0xFF;
    t->sec.count = (uint16_t)count;
    t->sec.sectors = fx.secs[cyl];
    for (unsigned i = 0; i < count; i++) {
        rl_floppy_sector *s = &fx.secs[cyl][i];
        memset(s, 0, sizeof *s);
        s->c = id_c;
        s->h = 0;
        s->r = (uint8_t)(i + 1);
        s->n = n;
        s->copies = 1;
        s->position = -1;
        s->length = 128u << n;
        s->data = fx.data[cyl][i];
        for (unsigned b = 0; b < s->length; b++)
            fx.data[cyl][i][b] = (uint8_t)(cyl * 89 + i * 31 + b * 7 + 3);
    }
}

static void setup(rl_wd_model model, uint32_t hz, bool motor)
{
    memset(&fx, 0, sizeof fx);
    fx.img.cylinders = 4;
    fx.img.heads = 1;
    fx.img.form = RL_FLOPPY_FORM_3_5;
    fx.img.rpm = 300;
    fx.img.tracks = calloc(4, sizeof *fx.img.tracks);
    track_sectors(0, RL_FLOPPY_MFM, 9, 2, 0);
    track_sectors(1, RL_FLOPPY_MFM, 9, 2, 1);
    track_sectors(2, RL_FLOPPY_MFM, 9, 2, 7);
    track_sectors(3, RL_FLOPPY_FM, 8, 0, 3);
    rl_floppy_drive_init(&fx.d, &rl_floppy_35_dd, 1);
    rl_floppy_drive_insert(&fx.d, 0, &fx.img);
    if (motor)
        rl_floppy_mon_w(&fx.d, 0, true);
    fx.w = rl_wd_new(model, hz, 7);
    rl_wd_set_drive(fx.w, 0, &fx.d);
    rl_wd_callbacks(fx.w, on_drq, on_intrq, NULL);
    rl_wd_reset(fx.w, 0);
}

static void teardown(void)
{
    rl_wd_free(fx.w);
    rl_floppy_drive_free(&fx.d);
    rl_floppy_image_free(&fx.img);
}

static uint64_t wait_intrq(uint64_t t, uint64_t limit)
{
    while (!rl_wd_intrq(fx.w, t)) {
        uint64_t n = rl_wd_next_event(fx.w, t);
        if (n > limit)
            return UINT64_MAX;
        t = n;
    }
    return t;
}

static uint64_t command(uint64_t t, uint8_t cmd, uint64_t limit)
{
    rl_wd_read(fx.w, t, RL_WD_STATUS);
    fx.intrq.count = 0;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, cmd);
    return wait_intrq(t, t + limit);
}

static unsigned transfer(uint64_t *t, uint64_t limit, uint8_t *in, const uint8_t *out, unsigned cap, uint8_t inv)
{
    unsigned n = 0;
    while (!rl_wd_intrq(fx.w, *t)) {
        uint64_t next = rl_wd_next_event(fx.w, *t);
        if (next > limit)
            break;
        *t = next;
        if (rl_wd_drq(fx.w, *t)) {
            if (in) {
                uint8_t v = rl_wd_read(fx.w, *t, RL_WD_DATA) ^ inv;
                if (n < cap)
                    in[n] = v;
            } else
                rl_wd_write(fx.w, *t, RL_WD_DATA, (uint8_t)((n < cap ? out[n] : 0x4E) ^ inv));
            n++;
        }
    }
    return n;
}

static uint64_t index_at_or_after(uint64_t t) { return (t + REV_NS - 1) / REV_NS * REV_NS; }

TEST(fd1793_reset_restores_at_track_0_after_one_step_time)
{
    setup(RL_WD_FD1793, 1000000, true);
    uint64_t t = wait_intrq(0, 100 * MS);
    CHECK_EQ(t, clocks_ns(FD179X_STEPS[3], 1000000));
    CHECK_EQ(rises(&fx.intrq), 1u);
    CHECK_EQ(last_rise(&fx.intrq), clocks_ns(FD179X_STEPS[3], 1000000));
    uint8_t st = rl_wd_read(fx.w, t, RL_WD_STATUS);
    CHECK_EQ(st & 0x05, 0x04);
    teardown();
}

TEST(fd1771_reset_restore_without_a_drive_gives_up_after_255_steps)
{
    memset(&fx, 0, sizeof fx);
    fx.w = rl_wd_new(RL_WD_FD1771, 1000000, 7);
    rl_wd_callbacks(fx.w, on_drq, on_intrq, NULL);
    rl_wd_set_ready_line(fx.w, 0, false);
    rl_wd_reset(fx.w, 0);
    uint64_t end = 255ull * clocks_ns(FD1771_STEPS[3], 1000000);
    CHECK_EQ(rl_wd_read(fx.w, end - 1, RL_WD_STATUS) & 0x01, 0);
    CHECK(!rl_wd_intrq(fx.w, end - 1));
    CHECK_EQ(wait_intrq(end - 1, 20000 * MS), end);
    CHECK_EQ(rises(&fx.intrq), 1u);
    CHECK_EQ(rl_wd_read(fx.w, end, RL_WD_STATUS) & 0x01, 0x01);
    CHECK_EQ(rl_wd_peek(fx.w, RL_WD_TRACK), 0xFF);
    rl_wd_free(fx.w);
}

TEST(picosecond_register_writes_start_commands_between_nanoseconds)
{
    setup(RL_WD_FD1793, 1000000, true);
    uint64_t t = 50 * MS;
    rl_wd_read(fx.w, t, RL_WD_STATUS);
    fx.intrq.count = 0;
    rl_wd_write_ps(fx.w, t * 1000 + 999, RL_WD_COMMAND, 0x00);
    uint64_t done = wait_intrq(t, t + 100 * MS);
    CHECK_EQ(done, t + 1 + clocks_ns(FD179X_COMMAND_COMMIT + FD179X_STEPS[0], 1000000));
    CHECK_EQ(rl_wd_read_ps(fx.w, done * 1000, RL_WD_STATUS) & 0x05, 0x04);
    teardown();
}

TEST(fd1793_seek_and_restore_take_one_step_time_per_cylinder_for_each_rate)
{
    for (unsigned r = 0; r < 4; r++) {
        setup(RL_WD_FD1793, 1000000, true);
        uint64_t t = 50 * MS;
        rl_wd_write(fx.w, t, RL_WD_DATA, 3);
        uint64_t done = command(t, (uint8_t)(0x10 | r), 1000 * MS);
        uint64_t want = t + clocks_ns(FD179X_COMMAND_COMMIT, 1000000) + 3 * clocks_ns(FD179X_STEPS[r], 1000000);
        CHECK_EQ(last_rise(&fx.intrq), want);
        CHECK_EQ(done, want);
        CHECK_EQ(rl_floppy_cylinder(&fx.d), 3u);
        CHECK_EQ(rl_wd_read(fx.w, done, RL_WD_TRACK), 3);
        CHECK_EQ(rl_wd_read(fx.w, done, RL_WD_STATUS) & 0x05, 0);
        t = done + MS;
        done = command(t, (uint8_t)(0x00 | r), 1000 * MS);
        want = t + clocks_ns(FD179X_COMMAND_COMMIT, 1000000) + 3 * clocks_ns(FD179X_STEPS[r], 1000000);
        CHECK_EQ(last_rise(&fx.intrq), want);
        CHECK_EQ(rl_floppy_cylinder(&fx.d), 0u);
        CHECK_EQ(rl_wd_read(fx.w, done, RL_WD_TRACK), 0);
        CHECK_EQ(rl_wd_read(fx.w, done, RL_WD_STATUS) & 0x05, 0x04);
        teardown();
    }
}

TEST(fd1793_step_in_and_out_with_update_move_one_cylinder)
{
    setup(RL_WD_FD1793, 1000000, true);
    uint64_t t = 50 * MS;
    command(t, 0x51, 100 * MS);
    CHECK_EQ(last_rise(&fx.intrq), t + clocks_ns(FD179X_COMMAND_COMMIT, 1000000) + clocks_ns(FD179X_STEPS[1], 1000000));
    CHECK_EQ(rl_floppy_cylinder(&fx.d), 1u);
    CHECK_EQ(rl_wd_read(fx.w, t + 20 * MS, RL_WD_TRACK), 1);
    t += 40 * MS;
    command(t, 0x40, 100 * MS);
    CHECK_EQ(rl_floppy_cylinder(&fx.d), 2u);
    CHECK_EQ(rl_wd_read(fx.w, t + 20 * MS, RL_WD_TRACK), 1);
    t += 40 * MS;
    command(t, 0x70, 100 * MS);
    CHECK_EQ(rl_floppy_cylinder(&fx.d), 1u);
    CHECK_EQ(rl_wd_read(fx.w, t + 20 * MS, RL_WD_TRACK), 0);
    t += 40 * MS;
    command(t, 0x20, 100 * MS);
    CHECK_EQ(rl_floppy_cylinder(&fx.d), 0u);
    CHECK_EQ(rl_wd_read(fx.w, t + 20 * MS, RL_WD_STATUS) & 0x04, 0x04);
    teardown();
}

TEST(fd1793_seek_with_verify_finds_matching_id)
{
    setup(RL_WD_FD1793, 1000000, true);
    uint64_t t = 50 * MS;
    rl_wd_write(fx.w, t, RL_WD_DATA, 1);
    uint64_t done = command(t, 0x1C, 1000 * MS);
    CHECK(done != UINT64_MAX);
    uint64_t settled =
        t + clocks_ns(FD179X_COMMAND_COMMIT, 1000000) + clocks_ns(FD179X_STEPS[0], 1000000) + clocks_ns(VERIFY_SETTLE, 1000000);
    CHECK(done > settled);
    CHECK(done < settled + REV_NS);
    uint8_t st = rl_wd_read(fx.w, done, RL_WD_STATUS);
    CHECK_EQ(st & 0x18, 0);
    CHECK_EQ(st & 0x20, 0x20);
    teardown();
}

TEST(fd1793_seek_with_verify_on_mismatched_id_sets_rnf_after_5_index_pulses)
{
    setup(RL_WD_FD1793, 1000000, true);
    uint64_t t = 50 * MS + 123;
    rl_wd_write(fx.w, t, RL_WD_DATA, 2);
    uint64_t done = command(t, 0x14, 2000 * MS);
    uint64_t scan =
        t + clocks_ns(FD179X_COMMAND_COMMIT, 1000000) + 2 * clocks_ns(FD179X_STEPS[0], 1000000) + clocks_ns(VERIFY_SETTLE, 1000000);
    uint64_t want = index_at_or_after(scan) + (SCAN_PULSES - 1) * REV_NS;
    CHECK_EQ(done, want);
    CHECK_EQ(rl_wd_read(fx.w, done, RL_WD_STATUS) & 0x10, 0x10);
    teardown();
}

TEST(wd1772_step_rates_are_6_12_2_3_ms_at_8_mhz)
{
    static const uint64_t want_ms[4] = {6, 12, 2, 3};
    for (unsigned r = 0; r < 4; r++) {
        CHECK_EQ(clocks_ns(WD1772_STEPS[r] * DIGITAL_RATIO, 8000000), want_ms[r] * MS);
        setup(RL_WD_WD1772, 8000000, false);
        uint64_t t = MS;
        rl_wd_write(fx.w, t, RL_WD_DATA, 3);
        uint64_t done = command(t, (uint8_t)(0x18 | r), 1000 * MS);
        uint64_t want = t + clocks_ns(WD1772_COMMAND_COMMIT * DIGITAL_RATIO, 8000000) + 3 * want_ms[r] * MS;
        CHECK_EQ(done, want);
        CHECK_EQ(rl_floppy_cylinder(&fx.d), 3u);
        teardown();
    }
}

TEST(wd1772_motor_spins_up_6_index_pulses_then_stops_after_idle_revolutions)
{
    setup(RL_WD_WD1772, 8000000, false);
    CHECK(!rl_wd_motor(fx.w, 0));
    uint64_t t = MS;
    uint64_t done = command(t, 0x03, 3000 * MS);
    uint64_t on = t + clocks_ns(WD1772_COMMAND_COMMIT * DIGITAL_RATIO, 8000000);
    uint64_t want = on + (SPINUP_PULSES - 1) * REV_NS + clocks_ns(WD1772_STEPS[3] * DIGITAL_RATIO, 8000000);
    CHECK_EQ(done, want);
    CHECK(rl_wd_motor(fx.w, done));
    CHECK(fx.d.motor);
    uint8_t st = rl_wd_read(fx.w, done, RL_WD_STATUS);
    CHECK_EQ(st & 0xA4, 0xA4);
    uint64_t off = on + (SPINUP_PULSES - 1 + SPINDOWN_PULSES) * REV_NS;
    CHECK(rl_wd_motor(fx.w, off - 1));
    CHECK(!rl_wd_motor(fx.w, off));
    CHECK(!fx.d.motor);
    teardown();
}

TEST(fd1793_read_sector_mfm_512_delivers_every_byte_with_crc_ok)
{
    setup(RL_WD_FD1793, 1000000, true);
    uint64_t t = 50 * MS;
    rl_wd_write(fx.w, t, RL_WD_SECTOR, 3);
    t += MS;
    rl_wd_read(fx.w, t, RL_WD_STATUS);
    fx.drq.count = 0;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0x80);
    static uint8_t buf[600];
    unsigned n = transfer(&t, t + 1000 * MS, buf, NULL, sizeof buf, 0);
    CHECK_EQ(n, 512u);
    CHECK_EQ(rises(&fx.drq), 512u);
    CHECK(memcmp(buf, fx.data[0][2], 512) == 0);
    CHECK_EQ(rl_wd_read(fx.w, t, RL_WD_STATUS), 0);
    teardown();
}

TEST(fd1793_read_missing_sector_sets_rnf_after_5_index_pulses)
{
    setup(RL_WD_FD1793, 1000000, true);
    uint64_t t = 50 * MS + 7;
    rl_wd_write(fx.w, t, RL_WD_SECTOR, 20);
    t += MS;
    uint64_t done = command(t, 0x80, 2000 * MS);
    uint64_t scan = t + clocks_ns(FD179X_COMMAND_COMMIT, 1000000);
    CHECK_EQ(done, index_at_or_after(scan) + (SCAN_PULSES - 1) * REV_NS);
    CHECK_EQ(rl_wd_read(fx.w, done, RL_WD_STATUS) & 0x11, 0x10);
    teardown();
}

TEST(fd1793_read_sector_with_data_crc_error_sets_crc)
{
    setup(RL_WD_FD1793, 1000000, true);
    fx.secs[0][4].flags = RL_FLOPPY_DATA_CRC;
    uint64_t t = 50 * MS;
    rl_wd_write(fx.w, t, RL_WD_SECTOR, 5);
    t += MS;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0x80);
    static uint8_t buf[600];
    unsigned n = transfer(&t, t + 1000 * MS, buf, NULL, sizeof buf, 0);
    CHECK_EQ(n, 512u);
    CHECK_EQ(rl_wd_read(fx.w, t, RL_WD_STATUS) & 0x18, 0x08);
    teardown();
}

TEST(fd1793_read_deleted_sector_sets_record_type)
{
    setup(RL_WD_FD1793, 1000000, true);
    fx.secs[0][1].flags = RL_FLOPPY_DELETED;
    uint64_t t = 50 * MS;
    rl_wd_write(fx.w, t, RL_WD_SECTOR, 2);
    t += MS;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0x80);
    static uint8_t buf[600];
    unsigned n = transfer(&t, t + 1000 * MS, buf, NULL, sizeof buf, 0);
    CHECK_EQ(n, 512u);
    CHECK(memcmp(buf, fx.data[0][1], 512) == 0);
    CHECK_EQ(rl_wd_read(fx.w, t, RL_WD_STATUS) & 0x38, 0x20);
    teardown();
}

TEST(fd1793_read_multiple_sectors_runs_to_rnf_past_the_last)
{
    setup(RL_WD_FD1793, 1000000, true);
    uint64_t t = 50 * MS;
    rl_wd_write(fx.w, t, RL_WD_SECTOR, 7);
    t += MS;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0x90);
    static uint8_t buf[3 * 512];
    unsigned n = transfer(&t, t + 3000 * MS, buf, NULL, sizeof buf, 0);
    CHECK_EQ(n, 3u * 512u);
    CHECK(memcmp(buf, fx.data[0][6], 512) == 0);
    CHECK(memcmp(buf + 1024, fx.data[0][8], 512) == 0);
    CHECK_EQ(rl_wd_read(fx.w, t, RL_WD_SECTOR), 10);
    CHECK_EQ(rl_wd_read(fx.w, t, RL_WD_STATUS) & 0x10, 0x10);
    teardown();
}

TEST(fd1771_reads_fm_through_its_inverted_bus)
{
    setup(RL_WD_FD1771, 1000000, true);
    uint64_t t = wait_intrq(0, 100 * MS);
    CHECK_EQ(t, clocks_ns(FD1771_STEPS[3], 1000000));
    t += MS;
    rl_wd_write(fx.w, t, RL_WD_DATA, (uint8_t)~3);
    uint64_t done = command(t, (uint8_t)~0x10, 1000 * MS);
    CHECK_EQ(done, t + clocks_ns(FD1771_COMMAND_COMMIT * 2, 1000000) + 3 * clocks_ns(FD1771_STEPS[0], 1000000));
    CHECK_EQ((uint8_t)~rl_wd_read(fx.w, done, RL_WD_TRACK), 3);
    t = done + MS;
    rl_wd_write(fx.w, t, RL_WD_SECTOR, (uint8_t)~4);
    t += MS;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, (uint8_t)~0x88);
    static uint8_t buf[200];
    unsigned n = transfer(&t, t + 1000 * MS, buf, NULL, sizeof buf, 0xff);
    CHECK_EQ(n, 128u);
    CHECK(memcmp(buf, fx.data[3][3], 128) == 0);
    CHECK_EQ((uint8_t)~rl_wd_read(fx.w, t, RL_WD_STATUS) & 0x1C, 0);
    teardown();
}

TEST(fd1793_read_address_returns_id_and_sets_sector_to_c)
{
    setup(RL_WD_FD1793, 1000000, true);
    uint64_t t = 50 * MS;
    rl_wd_write(fx.w, t, RL_WD_DATA, 2);
    t = command(t, 0x10, 1000 * MS) + MS;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0xC0);
    uint8_t id[8];
    unsigned n = transfer(&t, t + 1000 * MS, id, NULL, sizeof id, 0);
    CHECK_EQ(n, 6u);
    CHECK_EQ(id[0], 7);
    CHECK_EQ(id[1], 0);
    CHECK(id[2] >= 1 && id[2] <= 9);
    CHECK_EQ(id[3], 2);
    CHECK_EQ(rl_wd_read(fx.w, t, RL_WD_SECTOR), 7);
    CHECK_EQ(rl_wd_read(fx.w, t, RL_WD_STATUS) & 0x1C, 0);
    teardown();
}

TEST(fd1793_write_sector_then_read_it_back)
{
    setup(RL_WD_FD1793, 1000000, true);
    static uint8_t out[512], back[600];
    for (unsigned i = 0; i < 512; i++)
        out[i] = (uint8_t)(i * 13 + 5);
    uint64_t t = 50 * MS;
    rl_wd_write(fx.w, t, RL_WD_SECTOR, 4);
    t += MS;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0xA0);
    unsigned n = transfer(&t, t + 1000 * MS, NULL, out, sizeof out, 0);
    CHECK_EQ(n, 512u);
    CHECK_EQ(rl_wd_read(fx.w, t, RL_WD_STATUS) & 0x5C, 0);
    t += MS;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0x80);
    n = transfer(&t, t + 1000 * MS, back, NULL, sizeof back, 0);
    CHECK_EQ(n, 512u);
    CHECK(memcmp(back, out, 512) == 0);
    CHECK_EQ(rl_wd_read(fx.w, t, RL_WD_STATUS) & 0x1C, 0);
    t += MS;
    rl_wd_write(fx.w, t, RL_WD_SECTOR, 5);
    t += MS;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0x80);
    n = transfer(&t, t + 1000 * MS, back, NULL, sizeof back, 0);
    CHECK_EQ(n, 512u);
    CHECK(memcmp(back, fx.data[0][4], 512) == 0);
    teardown();
}

static unsigned put(uint8_t *p, unsigned at, uint8_t v, unsigned count)
{
    for (unsigned i = 0; i < count; i++)
        p[at + i] = v;
    return at + count;
}

static unsigned format_stream(uint8_t *p, bool fm, uint8_t c, unsigned sectors)
{
    unsigned at = 0;
    uint8_t gap = fm ? 0xFF : 0x4E;
    at = put(p, at, gap, fm ? 40 : 80);
    at = put(p, at, 0x00, fm ? 6 : 12);
    if (!fm)
        at = put(p, at, 0xF6, 3);
    at = put(p, at, 0xFC, 1);
    at = put(p, at, gap, fm ? 26 : 50);
    for (unsigned s = 0; s < sectors; s++) {
        at = put(p, at, 0x00, fm ? 6 : 12);
        if (!fm)
            at = put(p, at, 0xF5, 3);
        at = put(p, at, 0xFE, 1);
        at = put(p, at, c, 1);
        at = put(p, at, 0, 1);
        at = put(p, at, (uint8_t)(s + 1), 1);
        at = put(p, at, 0, 1);
        at = put(p, at, 0xF7, 1);
        at = put(p, at, gap, fm ? 11 : 22);
        at = put(p, at, 0x00, fm ? 6 : 12);
        if (!fm)
            at = put(p, at, 0xF5, 3);
        at = put(p, at, 0xFB, 1);
        for (unsigned b = 0; b < 128; b++)
            p[at++] = (uint8_t)(s ^ b);
        at = put(p, at, 0xF7, 1);
        at = put(p, at, gap, fm ? 27 : 54);
    }
    return at;
}

static void write_track_then_read_address(bool fm)
{
    setup(RL_WD_FD1793, 1000000, true);
    uint64_t t = 50 * MS;
    if (fm)
        rl_wd_set_single_density(fx.w, t, true);
    rl_wd_write(fx.w, t, RL_WD_DATA, 1);
    t = command(t, 0x10, 1000 * MS) + MS;
    static uint8_t stream[8000];
    unsigned len = format_stream(stream, fm, 0x21, 4);
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0xF0);
    unsigned n = transfer(&t, t + 1000 * MS, NULL, stream, len, 0);
    CHECK(n >= len);
    CHECK_EQ(rl_wd_read(fx.w, t, RL_WD_STATUS) & 0x44, 0);
    t += MS;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0xC0);
    uint8_t id[8];
    n = transfer(&t, t + 1000 * MS, id, NULL, sizeof id, 0);
    CHECK_EQ(n, 6u);
    CHECK_EQ(id[0], 0x21);
    CHECK(id[2] >= 1 && id[2] <= 4);
    CHECK_EQ(id[3], 0);
    CHECK_EQ(rl_wd_read(fx.w, t, RL_WD_STATUS) & 0x1C, 0);
    t += MS;
    rl_wd_write(fx.w, t, RL_WD_TRACK, 0x21);
    rl_wd_write(fx.w, t, RL_WD_SECTOR, 3);
    t += MS;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0x80);
    uint8_t back[200];
    n = transfer(&t, t + 1000 * MS, back, NULL, sizeof back, 0);
    CHECK_EQ(n, 128u);
    for (unsigned b = 0; b < 128; b++)
        CHECK_EQ(back[b], (uint8_t)(2 ^ b));
    CHECK_EQ(rl_wd_read(fx.w, t, RL_WD_STATUS) & 0x1C, 0);
    teardown();
}

TEST(fd1793_write_track_mfm_then_read_address_and_sector) { write_track_then_read_address(false); }

TEST(fd1793_write_track_fm_then_read_address_and_sector) { write_track_then_read_address(true); }

TEST(fd1793_force_interrupt_immediate_and_on_index)
{
    setup(RL_WD_FD1793, 1000000, true);
    uint64_t t = 50 * MS + 11;
    rl_wd_read(fx.w, t, RL_WD_STATUS);
    fx.intrq.count = 0;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0xD8);
    uint64_t at = wait_intrq(t, t + MS);
    CHECK_EQ(at, t + clocks_ns(FD179X_REGISTER_COMMIT, 1000000));
    rl_wd_read(fx.w, at + 10, RL_WD_STATUS);
    CHECK(rl_wd_intrq(fx.w, at + 20));
    t = at + 1000;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0xD0);
    CHECK(!rl_wd_intrq(fx.w, t));
    t += MS;
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0xD4);
    at = wait_intrq(t, t + 400 * MS);
    CHECK_EQ(at, index_at_or_after(t));
    t = at + MS;
    rl_wd_write(fx.w, t, RL_WD_DATA, 3);
    rl_wd_write(fx.w, t, RL_WD_COMMAND, 0x13);
    CHECK(rl_wd_read(fx.w, t + 10 * MS, RL_WD_STATUS) & 0x01);
    rl_wd_write(fx.w, t + 10 * MS, RL_WD_COMMAND, 0xD0);
    uint64_t later = t + 10 * MS + clocks_ns(FD179X_REGISTER_COMMIT, 1000000);
    CHECK_EQ(rl_wd_read(fx.w, later, RL_WD_STATUS) & 0x01, 0);
    CHECK(!rl_wd_intrq(fx.w, later + 200 * MS));
    teardown();
}

TEST(fd1793_unserviced_drq_sets_lost_data)
{
    setup(RL_WD_FD1793, 1000000, true);
    uint64_t t = 50 * MS;
    rl_wd_write(fx.w, t, RL_WD_SECTOR, 1);
    t += MS;
    fx.drq.count = 0;
    uint64_t done = command(t, 0x80, 1000 * MS);
    CHECK(done != UINT64_MAX);
    CHECK_EQ(rises(&fx.drq), 1u);
    CHECK_EQ(rl_wd_read(fx.w, done, RL_WD_STATUS) & 0x07, 0x04);
    CHECK(!rl_wd_drq(fx.w, done));
    teardown();
}

TEST(state_save_and_load_round_trip)
{
    setup(RL_WD_FD1793, 1000000, true);
    uint64_t t = 50 * MS;
    rl_wd_write(fx.w, t, RL_WD_TRACK, 0x42);
    rl_wd_run(fx.w, t + MS);
    size_t n = rl_wd_state_size();
    uint8_t *buf = malloc(n);
    rl_wd_save(fx.w, buf);
    rl_wd_write(fx.w, t + 2 * MS, RL_WD_TRACK, 0x10);
    rl_wd_run(fx.w, t + 3 * MS);
    CHECK(rl_wd_load(fx.w, buf, n));
    CHECK_EQ(rl_wd_peek(fx.w, RL_WD_TRACK), 0x42);
    CHECK(!rl_wd_load(fx.w, buf, n - 1));
    free(buf);
    teardown();
}
