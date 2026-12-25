/**
 * @file upd765_test.c
 * @brief The uPD765 family on synthetic disks: a PC-98 2HD disk (MFM, 77
 * cylinders, 2 heads, 8 sectors of 1024 bytes, 360 rpm, 500 kbps) and a 2DD
 * disk (MFM, 9 sectors of 512 bytes, 300 rpm, 250 kbps) with one special track
 * holding a deleted sector, a data CRC sector, a sector without data mark and
 * a repeated ID. Specify, recalibrate, seek, sense interrupt, sense drive
 * status, read ID, read data (DMA and non-DMA, multi-sector, terminal count),
 * read deleted data, write data, format track, scan equal and the error bits
 * of ST0 to ST2, with expected times and result bytes derived from MAME's
 * constants and state machines.
 */
#include "runner.h"
#include "upd765.h"

#include <stdlib.h>
#include <string.h>

#define MS 1000000ull
#define MAX_EDGES 8192
#define HD_CYLS 77
#define DD_CYLS 5
#define SEC_MAX 9

typedef struct {
    uint64_t ns[MAX_EDGES];
    bool level[MAX_EDGES];
    unsigned count;
} edges;

typedef struct {
    rl_upd765 *c;
    rl_floppy_drive d[2];
    rl_floppy_image img[2];
    edges drq, irq;
    unsigned hdl_rises;
    int unit;
} fixture;

static fixture fx;
static rl_floppy_sector hd_secs[HD_CYLS * 2][SEC_MAX];
static rl_floppy_sector dd_secs[DD_CYLS][SEC_MAX];
static uint8_t pat[16][1024];

static void on_drq(void *user, uint64_t ns, bool level)
{
    (void)user;
    if (fx.drq.count < MAX_EDGES) {
        fx.drq.ns[fx.drq.count] = ns;
        fx.drq.level[fx.drq.count++] = level;
    }
}

static void on_irq(void *user, uint64_t ns, bool level)
{
    (void)user;
    if (fx.irq.count < MAX_EDGES) {
        fx.irq.ns[fx.irq.count] = ns;
        fx.irq.level[fx.irq.count++] = level;
    }
}

static void on_hdl(void *user, uint64_t ns, bool level)
{
    (void)user;
    (void)ns;
    fx.hdl_rises += level;
}

static void on_unit(void *user, uint64_t ns, int unit)
{
    (void)user;
    (void)ns;
    fx.unit = unit;
}

static unsigned rises(const edges *e)
{
    unsigned n = 0;
    for (unsigned i = 0; i < e->count; i++)
        n += e->level[i];
    return n;
}

static uint64_t last_rise(const edges *e)
{
    for (unsigned i = e->count; i > 0; i--)
        if (e->level[i - 1])
            return e->ns[i - 1];
    return 0;
}

static void fill_patterns(void)
{
    for (unsigned r = 0; r < 16; r++)
        for (unsigned i = 0; i < 1024; i++)
            pat[r][i] = (uint8_t)(r * 37 + i * 13 + 1);
}

static void make_track(rl_floppy_track *t, rl_floppy_sector *secs, unsigned count, uint32_t cell, uint8_t c, uint8_t h,
                       uint8_t n)
{
    memset(t, 0, sizeof *t);
    t->kind = RL_FLOPPY_TRACK_SECTORS;
    t->sec.encoding = RL_FLOPPY_MFM;
    t->sec.cell = cell;
    t->sec.gap4a = 80;
    t->sec.gap1 = 50;
    t->sec.gap2 = 22;
    t->sec.gap3 = 84;
    t->sec.filler = 0x4E;
    t->sec.count = (uint16_t)count;
    t->sec.sectors = secs;
    for (unsigned i = 0; i < count; i++) {
        rl_floppy_sector *s = &secs[i];
        memset(s, 0, sizeof *s);
        s->c = c;
        s->h = h;
        s->r = (uint8_t)(i + 1);
        s->n = n;
        s->copies = 1;
        s->position = -1;
        s->length = 128u << n;
        s->data = pat[i + 1];
    }
}

static void build_images(void)
{
    fill_patterns();
    memset(&fx.img, 0, sizeof fx.img);
    fx.img[0].cylinders = HD_CYLS;
    fx.img[0].heads = 2;
    fx.img[0].form = RL_FLOPPY_FORM_5_25;
    fx.img[0].rpm = 360;
    fx.img[0].tracks = calloc(HD_CYLS * 2, sizeof(rl_floppy_track));
    for (unsigned c = 0; c < HD_CYLS; c++)
        for (unsigned h = 0; h < 2; h++)
            make_track(&fx.img[0].tracks[c * 2 + h], hd_secs[c * 2 + h], 8, 1200, (uint8_t)c, (uint8_t)h, 3);
    fx.img[1].cylinders = DD_CYLS;
    fx.img[1].heads = 2;
    fx.img[1].form = RL_FLOPPY_FORM_3_5;
    fx.img[1].rpm = 300;
    fx.img[1].tracks = calloc(DD_CYLS * 2, sizeof(rl_floppy_track));
    for (unsigned c = 0; c < DD_CYLS; c++)
        make_track(&fx.img[1].tracks[c * 2], dd_secs[c], 9, 2000, (uint8_t)c, 0, 2);
    rl_floppy_track *sp = &fx.img[1].tracks[3 * 2];
    make_track(sp, dd_secs[3], 6, 2000, 3, 0, 2);
    dd_secs[3][1].flags = RL_FLOPPY_DELETED;
    dd_secs[3][3].flags = RL_FLOPPY_DATA_CRC;
    dd_secs[3][4].flags = RL_FLOPPY_NO_DAM;
    dd_secs[3][5].r = 1;
}

static void setup(rl_upd765_variant v, bool hd, bool both, bool motor)
{
    memset(&fx, 0, sizeof fx);
    build_images();
    rl_floppy_drive_init(&fx.d[0], hd ? &rl_floppy_525_hd : &rl_floppy_35_dd, 1);
    rl_floppy_drive_insert(&fx.d[0], 0, &fx.img[hd ? 0 : 1]);
    rl_floppy_drive_init(&fx.d[1], &rl_floppy_35_dd, 2);
    if (both)
        rl_floppy_drive_insert(&fx.d[1], 0, &fx.img[1]);
    if (motor) {
        rl_floppy_mon_w(&fx.d[0], 0, true);
        if (both)
            rl_floppy_mon_w(&fx.d[1], 0, true);
    }
    fx.c = rl_upd765_new(v, 8000000);
    rl_upd765_set_drive(fx.c, 0, 0, &fx.d[0]);
    if (both)
        rl_upd765_set_drive(fx.c, 0, 1, &fx.d[1]);
    rl_upd765_callbacks(fx.c, on_drq, on_irq, NULL);
    rl_upd765_select_callbacks(fx.c, on_hdl, on_unit);
    rl_upd765_set_rate(fx.c, 0, hd ? 500 : 250);
    rl_upd765_reset(fx.c, 0);
}

static void teardown(void)
{
    rl_upd765_free(fx.c);
    rl_floppy_drive_free(&fx.d[0]);
    rl_floppy_drive_free(&fx.d[1]);
    rl_floppy_image_free(&fx.img[0]);
    rl_floppy_image_free(&fx.img[1]);
}

static void put(uint64_t t, const uint8_t *b, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        rl_upd765_fifo_w(fx.c, t, b[i]);
}

static void res(uint64_t t, uint8_t *out, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        out[i] = rl_upd765_fifo_r(fx.c, t);
}

static uint64_t wait_irq(uint64_t t, uint64_t limit)
{
    while (!rl_upd765_irq(fx.c, t)) {
        uint64_t n = rl_upd765_next_event(fx.c, t);
        if (n > limit)
            return UINT64_MAX;
        t = n;
    }
    return t;
}

static unsigned sis(uint64_t t, uint8_t *out)
{
    static const uint8_t cmd[1] = {0x08};
    put(t, cmd, 1);
    res(t, out, 1);
    if (out[0] == 0x80)
        return 1;
    res(t, out + 1, 1);
    return 2;
}

static void drain_sis(uint64_t t)
{
    uint8_t r[2];
    while (sis(t, r) == 2) {
    }
}

static uint64_t start_at(uint64_t ready)
{
    rl_upd765_run(fx.c, ready);
    drain_sis(ready);
    return ready;
}

static void specify(uint64_t t, uint8_t srt_hut, uint8_t hlt_nd)
{
    const uint8_t cmd[3] = {0x03, srt_hut, hlt_nd};
    put(t, cmd, 3);
}

static uint64_t seek_to(uint64_t t, unsigned unit, uint8_t cyl)
{
    const uint8_t cmd[3] = {0x0f, (uint8_t)unit, cyl};
    put(t, cmd, 3);
    t = wait_irq(t, t + 2000 * MS);
    uint8_t r[2];
    sis(t, r);
    return t;
}

static unsigned dma_run(uint64_t *t, uint64_t limit, uint8_t *in, const uint8_t *out, unsigned cap, unsigned tc_after)
{
    unsigned n = 0;
    while (!rl_upd765_irq(fx.c, *t)) {
        if (rl_upd765_drq(fx.c, *t)) {
            if (in) {
                uint8_t v = rl_upd765_dma_r(fx.c, *t);
                if (n < cap)
                    in[n] = v;
            } else
                rl_upd765_dma_w(fx.c, *t, n < cap ? out[n] : 0xAA);
            n++;
            if (n == tc_after)
                rl_upd765_tc_w(fx.c, *t, true);
            continue;
        }
        uint64_t next = rl_upd765_next_event(fx.c, *t);
        if (next > limit)
            break;
        *t = next;
    }
    return n;
}

static void finish(uint64_t t, uint8_t *r, unsigned n)
{
    rl_upd765_tc_w(fx.c, t, false);
    res(t, r, n);
}

static uint64_t after_index(rl_floppy_drive *d, uint64_t t, uint64_t off) { return rl_floppy_next_index(d, t) + off; }

static bool same(const uint8_t *a, const uint8_t *b, unsigned n) { return memcmp(a, b, n) == 0; }

#define READ_CMD(var, op, unit, c, h, r, n, eot) uint8_t var[9] = {op, unit, c, h, r, n, eot, 0x1b, 0xff}

TEST(invalid_command_and_idle_sense_interrupt_give_st0_80)
{
    setup(RL_UPD765A, true, false, true);
    uint64_t t = 700 * MS;
    rl_upd765_run(fx.c, t);
    uint8_t r[2];
    CHECK_EQ(rl_upd765_irq(fx.c, t), 1);
    CHECK_EQ(sis(t, r), 2);
    CHECK_EQ(r[0], 0xC0);
    CHECK_EQ(r[1], 0x00);
    CHECK_EQ(rl_upd765_irq(fx.c, t), 0);
    CHECK_EQ(sis(t, r), 1);
    CHECK_EQ(r[0], 0x80);
    CHECK_EQ(rl_upd765_msr_r(fx.c, t), 0x80);
    rl_upd765_fifo_w(fx.c, t, 0x1f);
    CHECK_EQ(rl_upd765_msr_r(fx.c, t), 0xD0);
    CHECK_EQ(rl_upd765_fifo_r(fx.c, t), 0x80);
    CHECK_EQ(rl_upd765_msr_r(fx.c, t), 0x80);
    teardown();
}

TEST(recalibrate_at_track_0_interrupts_20_us_later_and_sense_interrupt_reports_it)
{
    setup(RL_UPD765A, true, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    const uint8_t cmd[2] = {0x07, 0x00};
    fx.irq.count = 0;
    put(t, cmd, 2);
    CHECK_EQ(rl_upd765_msr_r(fx.c, t) & 0x01, 0x01);
    uint64_t done = wait_irq(t, t + 100 * MS);
    CHECK_EQ(done, t + 20000);
    CHECK_EQ(last_rise(&fx.irq), t + 20000);
    uint8_t r[2];
    CHECK_EQ(sis(done, r), 2);
    CHECK_EQ(r[0], 0x20);
    CHECK_EQ(r[1], 0x00);
    CHECK_EQ(rl_upd765_msr_r(fx.c, done) & 0x0f, 0x00);
    teardown();
}

TEST(seek_steps_at_srt_per_cylinder_then_interrupts_10_us_after_the_last)
{
    setup(RL_UPD765A, true, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    const uint8_t cmd[3] = {0x0f, 0x00, 0x05};
    put(t, cmd, 3);
    uint64_t done = wait_irq(t, t + 100 * MS);
    CHECK_EQ(done, t + 5 * (3 * MS + 2500) + 10000);
    CHECK_EQ(rl_floppy_cylinder(&fx.d[0]), 5u);
    uint8_t r[2];
    CHECK_EQ(sis(done, r), 2);
    CHECK_EQ(r[0], 0x20);
    CHECK_EQ(r[1], 0x05);
    const uint8_t back[3] = {0x0f, 0x00, 0x02};
    t = done + MS;
    put(t, back, 3);
    done = wait_irq(t, t + 100 * MS);
    CHECK_EQ(done, t + 3 * (3 * MS + 2500) + 10000);
    CHECK_EQ(rl_floppy_cylinder(&fx.d[0]), 2u);
    CHECK_EQ(sis(done, r), 2);
    CHECK_EQ(r[1], 0x02);
    teardown();
}

TEST(recalibrate_without_ready_fails_with_not_ready_and_seek_end)
{
    setup(RL_UPD765A, true, false, false);
    uint64_t t = start_at(700 * MS);
    const uint8_t cmd[2] = {0x07, 0x00};
    put(t, cmd, 2);
    CHECK_EQ(rl_upd765_irq(fx.c, t), 1);
    uint8_t r[2];
    CHECK_EQ(sis(t, r), 2);
    CHECK_EQ(r[0], 0x68);
    CHECK_EQ(r[1], 0x00);
    teardown();
}

TEST(sense_drive_status_reports_ready_track0_two_sided_and_write_protect)
{
    setup(RL_UPD765A, true, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    const uint8_t cmd[2] = {0x04, 0x00};
    uint8_t st3;
    put(t, cmd, 2);
    res(t, &st3, 1);
    CHECK_EQ(st3, 0x38);
    t = seek_to(t, 0, 5);
    put(t, cmd, 2);
    res(t, &st3, 1);
    CHECK_EQ(st3, 0x28);
    fx.img[0].write_protected = true;
    put(t, cmd, 2);
    res(t, &st3, 1);
    CHECK_EQ(st3, 0x68);
    teardown();
}

TEST(read_id_on_2hd_head_1_returns_the_ids_of_that_track)
{
    setup(RL_UPD765A, true, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    t = seek_to(t, 0, 10);
    const uint8_t cmd[2] = {0x4A, 0x04};
    put(t, cmd, 2);
    uint64_t done = wait_irq(t, t + 500 * MS);
    CHECK(done != UINT64_MAX);
    uint8_t r[7];
    res(done, r, 7);
    CHECK_EQ(r[0], 0x04);
    CHECK_EQ(r[1], 0x00);
    CHECK_EQ(r[2], 0x00);
    CHECK_EQ(r[3], 10);
    CHECK_EQ(r[4], 1);
    CHECK(r[5] >= 1 && r[5] <= 8);
    CHECK_EQ(r[6], 3);
    CHECK_EQ(fx.hdl_rises, 1u);
    CHECK_EQ(fx.unit, 0);
    teardown();
}

TEST(read_data_dma_three_sectors_on_2hd_stops_at_terminal_count)
{
    setup(RL_UPD765A, true, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    t = seek_to(t, 0, 76);
    READ_CMD(cmd, 0x46, 0x04, 76, 1, 1, 3, 8);
    put(t, cmd, 9);
    static uint8_t buf[3 * 1024 + 8];
    unsigned n = dma_run(&t, t + 800 * MS, buf, NULL, sizeof buf, 3 * 1024);
    CHECK_EQ(n, 3u * 1024);
    CHECK(rl_upd765_irq(fx.c, t));
    for (unsigned s = 0; s < 3; s++)
        CHECK(same(buf + s * 1024, pat[s + 1], 1024));
    uint8_t r[7];
    finish(t, r, 7);
    const uint8_t want[7] = {0x04, 0x00, 0x00, 76, 1, 4, 3};
    CHECK(same(r, want, 7));
    CHECK_EQ(rl_upd765_msr_r(fx.c, t), 0x80);
    teardown();
}

TEST(read_data_to_end_of_track_without_terminal_count_sets_end_of_cylinder)
{
    setup(RL_UPD765A, false, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    READ_CMD(cmd, 0x46, 0x00, 0, 0, 1, 2, 3);
    put(t, cmd, 9);
    static uint8_t buf[3 * 512 + 8];
    unsigned n = dma_run(&t, t + 800 * MS, buf, NULL, sizeof buf, 0);
    CHECK_EQ(n, 3u * 512);
    for (unsigned s = 0; s < 3; s++)
        CHECK(same(buf + s * 512, pat[s + 1], 512));
    uint8_t r[7];
    finish(t, r, 7);
    const uint8_t want[7] = {0x40, 0x80, 0x00, 0, 0, 3, 2};
    CHECK(same(r, want, 7));
    teardown();
}

TEST(read_data_non_dma_gives_an_interrupt_per_byte_and_exm_in_msr)
{
    setup(RL_UPD765A, false, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x03);
    READ_CMD(cmd, 0x46, 0x00, 0, 0, 2, 2, 2);
    put(t, cmd, 9);
    fx.irq.count = 0;
    static uint8_t buf[520];
    unsigned n = 0;
    uint64_t limit = t + 800 * MS;
    for (;;) {
        uint8_t m = rl_upd765_msr_r(fx.c, t);
        if ((m & 0xF0) == 0xF0) {
            uint8_t v = rl_upd765_fifo_r(fx.c, t);
            if (n < sizeof buf)
                buf[n] = v;
            n++;
            if (n == 512)
                rl_upd765_tc_w(fx.c, t, true);
            continue;
        }
        if ((m & 0xD0) == 0xD0 && !(m & 0x20))
            break;
        uint64_t next = rl_upd765_next_event(fx.c, t);
        CHECK(next <= limit);
        t = next;
    }
    CHECK_EQ(n, 512u);
    CHECK(same(buf, pat[2], 512));
    CHECK(rises(&fx.irq) >= 512);
    uint8_t r[7];
    finish(t, r, 7);
    const uint8_t want[7] = {0x00, 0x00, 0x00, 1, 0, 1, 2};
    CHECK(same(r, want, 7));
    teardown();
}

TEST(missing_sector_gives_no_data_without_wrong_cylinder)
{
    setup(RL_UPD765A, false, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    READ_CMD(cmd, 0x46, 0x00, 0, 0, 0x20, 2, 0x20);
    put(t, cmd, 9);
    uint64_t done = wait_irq(t, t + 2000 * MS);
    CHECK(done != UINT64_MAX);
    uint8_t r[7];
    res(done, r, 7);
    const uint8_t want[7] = {0x40, 0x04, 0x00, 0, 0, 0x20, 2};
    CHECK(same(r, want, 7));
    teardown();
}

TEST(wrong_cylinder_sets_wc_and_no_data)
{
    setup(RL_UPD765A, false, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    READ_CMD(cmd, 0x46, 0x00, 9, 0, 1, 2, 9);
    put(t, cmd, 9);
    uint64_t done = wait_irq(t, t + 2000 * MS);
    CHECK(done != UINT64_MAX);
    uint8_t r[7];
    res(done, r, 7);
    const uint8_t want[7] = {0x40, 0x04, 0x10, 9, 0, 1, 2};
    CHECK(same(r, want, 7));
    teardown();
}

TEST(data_crc_error_sets_de_and_dd_after_the_data_is_transferred)
{
    setup(RL_UPD765A, false, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    t = seek_to(t, 0, 3);
    READ_CMD(cmd, 0x46, 0x00, 3, 0, 4, 2, 4);
    put(t, cmd, 9);
    static uint8_t buf[520];
    unsigned n = dma_run(&t, t + 800 * MS, buf, NULL, sizeof buf, 0);
    CHECK_EQ(n, 512u);
    CHECK(same(buf, pat[4], 512));
    uint8_t r[7];
    finish(t, r, 7);
    const uint8_t want[7] = {0x40, 0x20, 0x20, 3, 0, 4, 2};
    CHECK(same(r, want, 7));
    teardown();
}

TEST(sector_without_data_mark_sets_ma_and_md)
{
    setup(RL_UPD765A, false, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    t = seek_to(t, 0, 3);
    READ_CMD(cmd, 0x46, 0x00, 3, 0, 5, 2, 5);
    put(t, cmd, 9);
    uint64_t done = wait_irq(t, t + 2000 * MS);
    CHECK(done != UINT64_MAX);
    uint8_t r[7];
    res(done, r, 7);
    const uint8_t want[7] = {0x40, 0x01, 0x01, 3, 0, 5, 2};
    CHECK(same(r, want, 7));
    teardown();
}

TEST(read_data_meeting_a_deleted_sector_stops_with_cm_unless_skipping)
{
    setup(RL_UPD765A, false, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    t = seek_to(t, 0, 3);
    static uint8_t buf[4 * 512];
    READ_CMD(cmd, 0x46, 0x00, 3, 0, 1, 2, 3);
    put(t, cmd, 9);
    unsigned n = dma_run(&t, t + 800 * MS, buf, NULL, sizeof buf, 0);
    CHECK_EQ(n, 2u * 512);
    uint8_t r[7];
    finish(t, r, 7);
    const uint8_t stop[7] = {0x00, 0x00, 0x40, 3, 0, 2, 2};
    CHECK(same(r, stop, 7));
    t += MS;
    READ_CMD(skip, 0x66, 0x00, 3, 0, 1, 2, 3);
    put(t, skip, 9);
    n = dma_run(&t, t + 800 * MS, buf, NULL, sizeof buf, 0);
    CHECK_EQ(n, 3u * 512);
    finish(t, r, 7);
    const uint8_t skipped[7] = {0x40, 0x80, 0x40, 3, 0, 3, 2};
    CHECK(same(r, skipped, 7));
    teardown();
}

TEST(read_deleted_data_reads_a_deleted_sector_and_stops_on_a_normal_one)
{
    setup(RL_UPD765A, false, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    t = seek_to(t, 0, 3);
    static uint8_t buf[2 * 512];
    READ_CMD(cmd, 0x4C, 0x00, 3, 0, 2, 2, 2);
    put(t, cmd, 9);
    unsigned n = dma_run(&t, t + 800 * MS, buf, NULL, sizeof buf, 512);
    CHECK_EQ(n, 512u);
    CHECK(same(buf, pat[2], 512));
    uint8_t r[7];
    finish(t, r, 7);
    const uint8_t deleted[7] = {0x00, 0x00, 0x00, 4, 0, 1, 2};
    CHECK(same(r, deleted, 7));
    t += MS;
    READ_CMD(normal, 0x4C, 0x00, 3, 0, 1, 2, 3);
    put(t, normal, 9);
    n = dma_run(&t, t + 800 * MS, buf, NULL, sizeof buf, 0);
    CHECK_EQ(n, 512u);
    finish(t, r, 7);
    const uint8_t cm[7] = {0x00, 0x00, 0x40, 3, 0, 1, 2};
    CHECK(same(r, cm, 7));
    teardown();
}

TEST(repeated_id_reads_the_copy_that_passes_the_head_first)
{
    setup(RL_UPD765A, false, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    t = seek_to(t, 0, 3);
    static uint8_t buf[512];
    READ_CMD(cmd, 0x46, 0x00, 3, 0, 1, 2, 1);
    t = after_index(&fx.d[0], t + 250 * MS, MS);
    put(t, cmd, 9);
    unsigned n = dma_run(&t, t + 800 * MS, buf, NULL, sizeof buf, 512);
    CHECK_EQ(n, 512u);
    CHECK(same(buf, pat[1], 512));
    uint8_t r[7];
    finish(t, r, 7);
    t = after_index(&fx.d[0], t + 250 * MS, 30 * MS);
    put(t, cmd, 9);
    n = dma_run(&t, t + 800 * MS, buf, NULL, sizeof buf, 512);
    CHECK_EQ(n, 512u);
    CHECK(same(buf, pat[6], 512));
    finish(t, r, 7);
    teardown();
}

TEST(write_data_then_read_it_back_leaves_the_neighbours_alone)
{
    setup(RL_UPD765A, false, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    t = seek_to(t, 0, 1);
    static uint8_t data[512], buf[512];
    for (unsigned i = 0; i < 512; i++)
        data[i] = (uint8_t)(i * 3 + 0x55);
    READ_CMD(wr, 0x45, 0x00, 1, 0, 3, 2, 3);
    put(t, wr, 9);
    unsigned n = dma_run(&t, t + 800 * MS, NULL, data, 512, 512);
    CHECK_EQ(n, 512u);
    uint8_t r[7];
    finish(t, r, 7);
    const uint8_t wrote[7] = {0x00, 0x00, 0x00, 2, 0, 1, 2};
    CHECK(same(r, wrote, 7));
    t += MS;
    for (unsigned s = 2; s <= 4; s++) {
        READ_CMD(rd, 0x46, 0x00, 1, 0, s, 2, s);
        put(t, rd, 9);
        n = dma_run(&t, t + 800 * MS, buf, NULL, sizeof buf, 512);
        CHECK_EQ(n, 512u);
        CHECK(same(buf, s == 3 ? data : pat[s], 512));
        finish(t, r, 7);
        const uint8_t ok[7] = {0x00, 0x00, 0x00, 2, 0, 1, 2};
        CHECK(same(r, ok, 7));
        t += MS;
    }
    teardown();
}

TEST(write_data_on_a_write_protected_disk_fails_with_nw)
{
    setup(RL_UPD765A, false, false, true);
    fx.img[1].write_protected = true;
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    READ_CMD(wr, 0x45, 0x00, 0, 0, 1, 2, 1);
    put(t, wr, 9);
    CHECK_EQ(rl_upd765_irq(fx.c, t), 1);
    uint8_t r[7];
    res(t, r, 7);
    const uint8_t want[7] = {0x40, 0x02, 0x00, 0, 0, 1, 2};
    CHECK(same(r, want, 7));
    teardown();
}

TEST(format_track_then_read_id_and_data_match_what_was_formatted)
{
    setup(RL_UPD765A, false, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    t = seek_to(t, 0, 2);
    static uint8_t ids[12] = {2, 0, 1, 2, 2, 0, 2, 2, 2, 0, 3, 2};
    const uint8_t fmt[6] = {0x4D, 0x00, 0x02, 0x03, 0x2A, 0xE5};
    put(t, fmt, 6);
    unsigned n = dma_run(&t, t + 1000 * MS, NULL, ids, sizeof ids, 0);
    CHECK(n >= 12);
    CHECK(rl_upd765_irq(fx.c, t));
    uint8_t r[7];
    res(t, r, 7);
    const uint8_t done[7] = {0x00, 0x00, 0x00, 0, 0, 0, 2};
    CHECK(same(r, done, 7));
    drain_sis(t);
    t += MS;

    const uint8_t rid[2] = {0x4A, 0x00};
    put(t, rid, 2);
    t = wait_irq(t, t + 500 * MS);
    CHECK(t != UINT64_MAX);
    res(t, r, 7);
    CHECK_EQ(r[0], 0x00);
    CHECK_EQ(r[1], 0x00);
    CHECK_EQ(r[3], 2);
    CHECK_EQ(r[4], 0);
    CHECK(r[5] >= 1 && r[5] <= 3);
    CHECK_EQ(r[6], 2);
    t += MS;

    static uint8_t buf[512], want[512];
    memset(want, 0xE5, sizeof want);
    READ_CMD(rd, 0x46, 0x00, 2, 0, 2, 2, 3);
    put(t, rd, 9);
    n = dma_run(&t, t + 800 * MS, buf, NULL, sizeof buf, 512);
    CHECK_EQ(n, 512u);
    CHECK(same(buf, want, 512));
    finish(t, r, 7);
    const uint8_t ok[7] = {0x00, 0x00, 0x00, 2, 0, 3, 2};
    CHECK(same(r, ok, 7));
    t += MS;

    READ_CMD(gone, 0x46, 0x00, 2, 0, 5, 2, 5);
    put(t, gone, 9);
    t = wait_irq(t, t + 2000 * MS);
    CHECK(t != UINT64_MAX);
    res(t, r, 7);
    const uint8_t nd[7] = {0x40, 0x04, 0x00, 2, 0, 5, 2};
    CHECK(same(r, nd, 7));
    teardown();
}

TEST(scan_equal_reports_hit_in_st2_and_a_mismatch_as_not_equal)
{
    setup(RL_UPD765A, false, false, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    static uint8_t data[512];
    memcpy(data, pat[2], 512);
    uint8_t cmd[9] = {0x51, 0x00, 0, 0, 2, 2, 2, 0x1b, 0x01};
    put(t, cmd, 9);
    unsigned n = dma_run(&t, t + 800 * MS, NULL, data, 512, 512);
    CHECK_EQ(n, 512u);
    uint8_t r[7];
    finish(t, r, 7);
    const uint8_t hit[7] = {0x00, 0x00, 0x08, 1, 0, 1, 2};
    CHECK(same(r, hit, 7));
    t += MS;
    data[5] ^= 0xFF;
    put(t, cmd, 9);
    n = dma_run(&t, t + 800 * MS, NULL, data, 512, 512);
    CHECK_EQ(n, 512u);
    finish(t, r, 7);
    const uint8_t miss[7] = {0x00, 0x00, 0x04, 1, 0, 1, 2};
    CHECK(same(r, miss, 7));
    teardown();
}

TEST(two_drives_at_two_rates_are_read_by_switching_unit_and_rate)
{
    setup(RL_UPD765A, true, true, true);
    uint64_t t = start_at(700 * MS);
    specify(t, 0xDF, 0x00);
    uint8_t r[7];
    const uint8_t id0[2] = {0x4A, 0x00};
    put(t, id0, 2);
    t = wait_irq(t, t + 500 * MS);
    CHECK(t != UINT64_MAX);
    res(t, r, 7);
    CHECK_EQ(r[0], 0x00);
    CHECK_EQ(r[6], 3);
    CHECK_EQ(fx.unit, 0);
    t += MS;
    rl_upd765_set_rate(fx.c, t, 250);
    const uint8_t id1[2] = {0x4A, 0x01};
    put(t, id1, 2);
    t = wait_irq(t, t + 500 * MS);
    CHECK(t != UINT64_MAX);
    res(t, r, 7);
    CHECK_EQ(r[0], 0x01);
    CHECK_EQ(r[1], 0x00);
    CHECK_EQ(r[6], 2);
    CHECK_EQ(fx.unit, 1);
    teardown();
}

TEST(recalibrate_gives_up_after_the_variants_step_count)
{
    rl_upd765_variant v[2] = {RL_UPD765A, RL_UPD72065};
    for (unsigned k = 0; k < 2; k++) {
        setup(v[k], false, false, true);
        uint64_t t = start_at(700 * MS);
        specify(t, 0xDF, 0x00);
        rl_floppy_stp_w(&fx.d[0], t, true);
        for (unsigned i = 0; i < 80; i++) {
            rl_floppy_dir_w(&fx.d[0], t, true);
            rl_floppy_stp_w(&fx.d[0], t, false);
            rl_floppy_stp_w(&fx.d[0], t, true);
        }
        CHECK_EQ(rl_floppy_cylinder(&fx.d[0]), 80u);
        const uint8_t cmd[2] = {0x07, 0x00};
        put(t, cmd, 2);
        t = wait_irq(t, t + 2000 * MS);
        CHECK(t != UINT64_MAX);
        uint8_t r[2];
        CHECK_EQ(sis(t, r), 2);
        if (k == 0) {
            CHECK_EQ(r[0], 0x70);
            CHECK_EQ(rl_floppy_cylinder(&fx.d[0]), 4u);
        } else {
            CHECK_EQ(r[0], 0x20);
            CHECK_EQ(rl_floppy_cylinder(&fx.d[0]), 0u);
        }
        teardown();
    }
}

TEST(upd72069_auxiliary_command_sets_the_data_rate_and_answers_80)
{
    setup(RL_UPD72069, true, false, true);
    uint64_t t = start_at(700 * MS);
    rl_upd765_set_rate(fx.c, t, 250);
    rl_upd765_auxcmd_w(fx.c, t, 0x4B);
    CHECK_EQ(rl_upd765_msr_r(fx.c, t), 0xD0);
    CHECK_EQ(rl_upd765_fifo_r(fx.c, t), 0x80);
    specify(t, 0xDF, 0x00);
    const uint8_t rid[2] = {0x4A, 0x00};
    put(t, rid, 2);
    t = wait_irq(t, t + 500 * MS);
    CHECK(t != UINT64_MAX);
    uint8_t r[7];
    res(t, r, 7);
    CHECK_EQ(r[0], 0x00);
    CHECK_EQ(r[3], 0);
    CHECK_EQ(r[6], 3);
    teardown();
}

TEST(next_event_is_idle_bounded_by_the_ready_poll_only)
{
    setup(RL_I8272A, true, false, true);
    uint64_t t = start_at(700 * MS);
    uint64_t n = rl_upd765_next_event(fx.c, t);
    CHECK(n > t);
    CHECK(n <= t + 2 * MS);
    teardown();
}
