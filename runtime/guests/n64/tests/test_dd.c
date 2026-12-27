/**
 * @file test_dd.c
 * @brief The 64DD behind the PI: the ASIC registers and commands, the MECHA
 * and BM interrupts on IP3, a sector read and write through the data buffer
 * in the order the drive's library drives them, the C2 and MSEQ buffers, the
 * IPL ROM view, the RTC and the disk save.
 */
#include "runner.h"

#include "n64.h"
#include "n64_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
    ASIC_DATA = 0x05000500u,
    ASIC_STATUS = 0x05000508u,
    ASIC_CMD = 0x05000508u,
    ASIC_CUR_TK = 0x0500050Cu,
    ASIC_BM_CTL = 0x05000510u,
    ASIC_SEQ_CTL = 0x05000518u,
    ASIC_HARD_RESET = 0x05000520u,
    ASIC_HOST_SECBYTE = 0x05000528u,
    ASIC_C1_S2 = 0x0500052Cu,
    ASIC_SEC_BYTE = 0x05000530u,
    ASIC_ID = 0x05000540u,
    DS = 0x05000400u,
    C2 = 0x05000000u,
    MS = 0x05000580u,
    IPL = 0x06000000u,
    ST_MECHA = 1u << 25,
    ST_BM = 1u << 26,
    ST_BUSY = 1u << 23,
    ST_HEAD_RETRACTED = 1u << 19,
    ST_SPINDLE_STOPPED = 1u << 20,
    ST_PRESENT = 1u << 24,
    ST_REQ_USER = 1u << 30,
    ST_REQ_C2 = 1u << 28,
    ST_ERROR = 1u << 17,
    ST_WP = 1u << 18,
    ST_CHANGED = 1u << 16,
};

typedef struct mach {
    rl_sched *s;
    rl_sched_cpu *k;
    rl_n64 *m;
    uint8_t rom[0x2000];
} mach;

static uint8_t *g_disk;

static void mach_new(mach *t, const uint8_t *ipl, size_t ipl_len, bool disk)
{
    memset(t->rom, 0x55, sizeof t->rom);
    t->s = rl_sched_create(NULL);
    t->k = rl_sched_add_cpu(t->s, 1);
    t->m = rl_n64_create(t->rom, sizeof t->rom);
    rl_n64_attach(t->m, t->s, t->k);
    rl_n64_mi_lower(t->m, RL_N64_IRQ_ALL);
    rl_n64_dd_attach(t->m, ipl, ipl_len);
    if (disk) {
        if (!g_disk)
            g_disk = calloc(1, RL_N64_DD_DISK_SIZE);
        rl_n64_dd_insert(t->m, g_disk, NULL);
    }
}

static void mach_free(mach *t)
{
    rl_n64_destroy(t->m);
    rl_sched_destroy(t->s);
}

static void advance(mach *t, uint64_t n)
{
    rl_sched_stall(t->k, n);
    rl_sched_run(t->k);
}

static void wr(mach *t, uint32_t a, uint32_t v)
{
    rl_n64_write(t->m, a, 4, v);
    advance(t, 200);
}

static uint32_t rd(mach *t, uint32_t a) { return (uint32_t)rl_n64_read(t->m, a, 4); }

/** @brief Runs a drive command with data and waits for MECHA, which it acknowledges. */
static uint32_t cmd(mach *t, uint32_t c, uint32_t data)
{
    wr(t, ASIC_DATA, data << 16);
    wr(t, ASIC_CMD, c << 16);
    uint64_t waited = 0;
    while (!(rd(t, ASIC_STATUS) & ST_MECHA) && waited < 300000000u) {
        advance(t, 100000);
        waited += 100000;
    }
    uint32_t status = rd(t, ASIC_STATUS);
    wr(t, ASIC_BM_CTL, 0x0100u << 16);
    return status;
}

/** @brief Waits for the BM interrupt; returns the status read (which acknowledges it). */
static uint32_t wait_bm(mach *t)
{
    uint64_t waited = 0;
    while (!rl_n64_dd_irq(t->m) && waited < 10000000u) {
        advance(t, 1000);
        waited += 1000;
    }
    return rd(t, ASIC_STATUS);
}

TEST(n64_dd_answers_its_id_version_and_flags)
{
    mach t;
    mach_new(&t, NULL, 0, false);
    CHECK_EQ(rd(&t, ASIC_ID) >> 16, 3u);
    uint32_t s = rd(&t, ASIC_STATUS);
    CHECK(s & (1u << 22));
    CHECK(s & (1u << 16));
    CHECK(!(s & ST_PRESENT));
    CHECK(!rl_n64_dd_irq(t.m));
    s = cmd(&t, 0x0A, 0);
    CHECK(s & ST_MECHA);
    CHECK_EQ(rd(&t, ASIC_DATA) >> 16, 0x0114u);
    cmd(&t, 0x0A, 1);
    CHECK_EQ(rd(&t, ASIC_DATA) >> 16, 0x5300u);
    cmd(&t, 0x1B, 0);
    CHECK_EQ(rd(&t, ASIC_DATA) >> 16, 3u);
    CHECK(!rl_n64_dd_irq(t.m));
    cmd(&t, 0x09, 0);
    s = rd(&t, ASIC_STATUS);
    CHECK(!(s & (1u << 22)));
    CHECK(!(s & (1u << 16)));
    wr(&t, ASIC_HARD_RESET, 0xAAAAu << 16);
    CHECK(rd(&t, ASIC_STATUS) & (1u << 22));
    mach_free(&t);
}

TEST(n64_dd_seek_without_a_disk_and_a_bad_command_report_errors)
{
    mach t;
    mach_new(&t, NULL, 0, false);
    uint32_t s = cmd(&t, 0x01, 0x10);
    CHECK(s & ST_ERROR);
    s = cmd(&t, 0x1F, 0);
    CHECK(s & ST_ERROR);
    s = cmd(&t, 0x0C, 0x7F);
    CHECK(!(s & ST_ERROR));
    CHECK_EQ((rd(&t, ASIC_DATA) >> 16) & 0x7Fu, 0u);
    mach_free(&t);
}

TEST(n64_dd_nop_completes_without_changing_track_motor_or_data)
{
    mach t;
    mach_new(&t, NULL, 0, false);
    uint32_t before = rd(&t, ASIC_STATUS);
    uint32_t track = rd(&t, ASIC_CUR_TK);
    const uint32_t mask = ST_HEAD_RETRACTED | ST_SPINDLE_STOPPED | ST_PRESENT | ST_CHANGED;
    uint32_t status = cmd(&t, 0x00, 0xA542);
    CHECK_EQ(status & (ST_MECHA | ST_BUSY | ST_ERROR), ST_MECHA);
    CHECK_EQ(status & mask, before & mask);
    CHECK_EQ(rd(&t, ASIC_CUR_TK), track);
    CHECK_EQ(rd(&t, ASIC_DATA), 0xA5420000u);
    CHECK(!rl_n64_dd_irq(t.m));
    mach_free(&t);
}

TEST(n64_dd_recalibrate_and_start_seek_track_zero)
{
    mach t;
    mach_new(&t, NULL, 0, true);
    const uint32_t mask = ST_HEAD_RETRACTED | ST_SPINDLE_STOPPED | ST_MECHA | ST_BUSY | ST_ERROR;
    const uint32_t commands[] = {0x03, 0x05};
    for (unsigned i = 0; i < sizeof commands / sizeof commands[0]; i++) {
        CHECK_EQ(cmd(&t, 0x01, 0x1016) & mask, ST_MECHA);
        CHECK_EQ(rd(&t, ASIC_CUR_TK) >> 16, 0x7016u);
        CHECK_EQ(cmd(&t, commands[i], 0x1032) & mask, ST_MECHA);
        CHECK_EQ(rd(&t, ASIC_CUR_TK) >> 16, 0x6000u);
    }
    mach_free(&t);
}

TEST(n64_dd_sleep_stops_the_spindle_and_standby_leaves_it_spinning)
{
    mach t;
    mach_new(&t, NULL, 0, true);
    const uint32_t motor = ST_HEAD_RETRACTED | ST_SPINDLE_STOPPED;
    const uint32_t mask = motor | ST_MECHA | ST_BUSY | ST_ERROR;
    CHECK_EQ(cmd(&t, 0x05, 0) & mask, ST_MECHA);
    CHECK_EQ(cmd(&t, 0x0D, 0) & mask, ST_MECHA | ST_HEAD_RETRACTED);
    CHECK_EQ(cmd(&t, 0x04, 0) & mask, ST_MECHA | motor);
    CHECK_EQ(cmd(&t, 0x05, 0) & mask, ST_MECHA);
    advance(&t, 600000000u);
    CHECK_EQ(rd(&t, ASIC_STATUS) & motor, ST_HEAD_RETRACTED);
    advance(&t, 200000000u);
    CHECK_EQ(rd(&t, ASIC_STATUS) & motor, motor);
    mach_free(&t);
}

TEST(n64_dd_programs_and_disables_each_motor_timer)
{
    mach t;
    mach_new(&t, NULL, 0, true);
    const uint32_t motor = ST_HEAD_RETRACTED | ST_SPINDLE_STOPPED;
    const uint64_t second = 93750000u;
    CHECK_EQ(cmd(&t, 0x06, 0x0101) & (ST_MECHA | ST_ERROR), ST_MECHA);
    CHECK_EQ(cmd(&t, 0x07, 0x0101) & (ST_MECHA | ST_ERROR), ST_MECHA);
    CHECK_EQ(cmd(&t, 0x05, 0) & motor, 0u);
    advance(&t, 4 * second);
    CHECK_EQ(rd(&t, ASIC_STATUS) & motor, 0u);
    CHECK_EQ(cmd(&t, 0x0D, 0) & motor, ST_HEAD_RETRACTED);
    advance(&t, 4 * second);
    CHECK_EQ(rd(&t, ASIC_STATUS) & motor, ST_HEAD_RETRACTED);

    CHECK_EQ(cmd(&t, 0x06, 1) & (ST_MECHA | ST_ERROR), ST_MECHA);
    CHECK_EQ(cmd(&t, 0x07, 2) & (ST_MECHA | ST_ERROR), ST_MECHA);
    CHECK_EQ(cmd(&t, 0x05, 0) & motor, 0u);
    advance(&t, second / 2);
    CHECK_EQ(rd(&t, ASIC_STATUS) & motor, 0u);
    advance(&t, second);
    CHECK_EQ(rd(&t, ASIC_STATUS) & motor, ST_HEAD_RETRACTED);
    advance(&t, second);
    CHECK_EQ(rd(&t, ASIC_STATUS) & motor, ST_HEAD_RETRACTED);
    advance(&t, second);
    CHECK_EQ(rd(&t, ASIC_STATUS) & motor, motor);
    mach_free(&t);
}

TEST(n64_dd_led_command_programs_nonzero_halves_independently)
{
    mach t;
    mach_new(&t, NULL, 0, false);
    CHECK_EQ(rl_n64_dd_light(t.m).on_units, 4);
    CHECK_EQ(rl_n64_dd_light(t.m).off_units, 4);
    CHECK_EQ(cmd(&t, 0x15, 0x0305) & (ST_MECHA | ST_ERROR), ST_MECHA);
    CHECK_EQ(rl_n64_dd_light(t.m).on_units, 3);
    CHECK_EQ(rl_n64_dd_light(t.m).off_units, 5);
    CHECK_EQ(cmd(&t, 0x15, 0x0007) & (ST_MECHA | ST_ERROR), ST_MECHA);
    CHECK_EQ(rl_n64_dd_light(t.m).on_units, 3);
    CHECK_EQ(rl_n64_dd_light(t.m).off_units, 7);
    CHECK_EQ(cmd(&t, 0x15, 0x0200) & (ST_MECHA | ST_ERROR), ST_MECHA);
    CHECK_EQ(rl_n64_dd_light(t.m).on_units, 2);
    CHECK_EQ(rl_n64_dd_light(t.m).off_units, 7);
    wr(&t, ASIC_HARD_RESET, 0xAAAAu << 16);
    CHECK_EQ(rl_n64_dd_light(t.m).on_units, 4);
    CHECK_EQ(rl_n64_dd_light(t.m).off_units, 4);
    CHECK(!rl_n64_dd_light(t.m).active);
    mach_free(&t);
    mach_new(&t, NULL, 0, true);
    wr(&t, ASIC_DATA, 0x1000u << 16);
    wr(&t, ASIC_CMD, 1u << 16);
    CHECK(rl_n64_dd_light(t.m).active);
    advance(&t, 250000000u);
    CHECK(rd(&t, ASIC_STATUS) & ST_MECHA);
    CHECK(!rl_n64_dd_light(t.m).active);
    rl_n64_dd_eject(t.m);
    CHECK(!rl_n64_dd_light(t.m).active);
    mach_free(&t);
}

TEST(n64_dd_index_lock_retry_requires_a_disk_without_moving_the_heads)
{
    mach t;
    mach_new(&t, NULL, 0, true);
    CHECK_EQ(cmd(&t, 0x01, 0x123) & (ST_MECHA | ST_ERROR), ST_MECHA);
    uint32_t before = rd(&t, ASIC_STATUS);
    uint32_t track = rd(&t, ASIC_CUR_TK);
    uint32_t status = cmd(&t, 0x0E, 0x1CA);
    const uint32_t motor = ST_HEAD_RETRACTED | ST_SPINDLE_STOPPED;
    CHECK_EQ(status & (ST_MECHA | ST_BUSY | ST_ERROR), ST_MECHA);
    CHECK_EQ(status & motor, before & motor);
    CHECK_EQ(rd(&t, ASIC_CUR_TK), track);
    rl_n64_dd_eject(t.m);
    CHECK_EQ(cmd(&t, 0x0E, 0) & (ST_MECHA | ST_BUSY | ST_ERROR), ST_MECHA | ST_ERROR);
    mach_free(&t);
}

TEST(n64_dd_block_transfer_continues_into_the_other_block)
{
    mach t;
    mach_new(&t, NULL, 0, true);
    uint32_t first, next, ignored;
    CHECK(rl_n64_dd_block_span(0x44u, &first, &ignored));
    CHECK(rl_n64_dd_block_span(0x45u, &next, &ignored));
    g_disk[first + 0x54u * 0xE8u] = 0x5Au;
    g_disk[next] = 0xC7u;
    CHECK_EQ(cmd(&t, 0x01, 0x22) & (ST_MECHA | ST_ERROR), ST_MECHA);
    wr(&t, ASIC_HOST_SECBYTE, (0xE8u - 1u) << 16);
    const uint32_t user = ST_BM | ST_REQ_USER;
    const uint32_t c2 = ST_BM | ST_REQ_C2;
    const uint32_t flags = user | c2;
    for (unsigned transfer = 0; transfer < 2; transfer++) {
        wr(&t, ASIC_BM_CTL, (0xC054u | transfer << 9) << 16);
        CHECK_EQ(wait_bm(&t) & flags, user);
        CHECK_EQ(rd(&t, DS) >> 24, 0x5Au);
        for (unsigned i = 0; i < 3; i++)
            CHECK_EQ(wait_bm(&t) & flags, ST_BM);
        CHECK_EQ(wait_bm(&t) & flags, c2);
        if (transfer) {
            CHECK_EQ(wait_bm(&t) & flags, user);
            CHECK_EQ(rd(&t, DS) >> 24, 0xC7u);
        } else {
            advance(&t, 200000u);
            CHECK(!rl_n64_dd_irq(t.m));
        }
    }
    mach_free(&t);
}

TEST(n64_dd_buffer_manager_reset_clears_a_pending_sector)
{
    mach t;
    mach_new(&t, NULL, 0, true);
    CHECK_EQ(cmd(&t, 0x01, 0x20) & (ST_MECHA | ST_ERROR), ST_MECHA);
    wr(&t, ASIC_BM_CTL, 0xC000u << 16);
    advance(&t, 100000u);
    CHECK(rl_n64_dd_irq(t.m));
    CHECK(rd(&t, ASIC_BM_CTL) & (1u << 31));
    wr(&t, ASIC_BM_CTL, 0x5000u << 16);
    CHECK(rl_n64_dd_irq(t.m));
    wr(&t, ASIC_BM_CTL, 0x4000u << 16);
    CHECK(!rl_n64_dd_irq(t.m));
    CHECK_EQ(rd(&t, ASIC_BM_CTL) & (1u << 31), 0u);
    CHECK_EQ(rd(&t, ASIC_STATUS) & (ST_BM | ST_REQ_USER | ST_REQ_C2), 0u);
    advance(&t, 100000u);
    CHECK(!rl_n64_dd_irq(t.m));
    wr(&t, ASIC_BM_CTL, 0xC000u << 16);
    CHECK_EQ(wait_bm(&t) & (ST_BM | ST_REQ_USER), ST_BM | ST_REQ_USER);
    mach_free(&t);
}

TEST(n64_dd_reads_a_sector_through_the_data_buffer)
{
    mach t;
    mach_new(&t, NULL, 0, true);
    uint32_t off, len;
    CHECK(rl_n64_dd_block_span(2u * 0x10u, &off, &len));
    CHECK_EQ(len, 0x4D08u);
    for (uint32_t i = 0; i < 0xE8u * 2u; i++)
        g_disk[off + i] = (uint8_t)(i * 7u + 1u);
    cmd(&t, 0x0B, 0);
    uint32_t s = cmd(&t, 0x01, 0x10);
    CHECK(!(s & ST_ERROR));
    CHECK_EQ(rd(&t, ASIC_CUR_TK) >> 16, 0x6010u);
    wr(&t, ASIC_HOST_SECBYTE, (0xE8u - 1u) << 16);
    wr(&t, ASIC_C1_S2, ((0xE8u - 1u) | 0x59u << 8) << 16);
    wr(&t, ASIC_BM_CTL, 0x1000u << 16);
    wr(&t, ASIC_BM_CTL, 0);
    wr(&t, ASIC_BM_CTL, (0x8000u | 0x4000u) << 16);
    s = wait_bm(&t);
    CHECK(s & ST_REQ_USER);
    CHECK(s & ST_BM);
    CHECK(!rl_n64_dd_irq(t.m));
    CHECK_EQ(rd(&t, DS), 0x01080F16u);
    s = wait_bm(&t);
    CHECK(s & ST_REQ_USER);
    CHECK_EQ(rd(&t, DS) >> 24, (uint8_t)(0xE8u * 7u + 1u));
    mach_free(&t);
}

TEST(n64_dd_writes_the_ram_area_and_saves_what_it_wrote)
{
    mach t;
    mach_new(&t, NULL, 0, true);
    memset(g_disk, 0, RL_N64_DD_DISK_SIZE);
    cmd(&t, 0x0B, 0);
    uint32_t s = cmd(&t, 0x02, 0x10);
    CHECK(s & ST_WP);
    s = cmd(&t, 0x02, 0x400);
    CHECK(!(s & ST_WP));
    wr(&t, ASIC_HOST_SECBYTE, (0x70u - 1u) << 16);
    wr(&t, ASIC_BM_CTL, 0x1000u << 16);
    wr(&t, ASIC_BM_CTL, 0);
    wr(&t, ASIC_BM_CTL, 0x8000u << 16);
    s = wait_bm(&t);
    CHECK(s & ST_REQ_USER);
    for (uint32_t i = 0; i < 0x70u; i += 4)
        wr(&t, DS + i, 0xC0DE0000u | i);
    s = wait_bm(&t);
    CHECK(s & ST_REQ_USER);
    CHECK(rl_n64_dd_dirty(t.m));
    uint32_t block = 0x400u * 2u, off, len;
    CHECK(rl_n64_dd_block_span(block, &off, &len));
    CHECK(rl_n64_dd_block_dirty(t.m, block));
    CHECK_EQ(g_disk[off], 0xC0);
    CHECK_EQ(g_disk[off + 0x6F], 0x6C);
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "dd-save-XXXXXX"));
    char path[PATH_MAX + 16];
    snprintf(path, sizeof path, "%s/disk.ndr", dir.path);
    CHECK_EQ(rl_n64_dd_save_write(t.m, path, 1000), 1);
    CHECK(!rl_n64_dd_dirty(t.m));
    mach_free(&t);

    memset(g_disk, 0, RL_N64_DD_DISK_SIZE);
    mach u;
    mach_new(&u, NULL, 0, true);
    CHECK_EQ(rl_n64_dd_save_load(u.m, path, 1000), 1);
    CHECK_EQ(g_disk[off], 0xC0);
    CHECK_EQ(g_disk[off + 0x6F], 0x6C);
    mach_free(&u);
    remove(path);
}

TEST(n64_dd_rtc_is_set_read_and_counts_seconds)
{
    mach t;
    mach_new(&t, NULL, 0, false);
    cmd(&t, 0x0F, 0x9912);
    cmd(&t, 0x10, 0x3123);
    cmd(&t, 0x11, 0x5959);
    cmd(&t, 0x12, 0);
    CHECK_EQ(rd(&t, ASIC_DATA) >> 16, 0x9912u);
    cmd(&t, 0x14, 0);
    CHECK_EQ(rd(&t, ASIC_DATA) >> 16, 0x5959u);
    uint8_t r[6];
    rl_n64_dd_rtc_get(t.m, r);
    rl_n64_dd_rtc_second(r);
    const uint8_t want[6] = {0x00, 0x01, 0x01, 0x00, 0x00, 0x00};
    CHECK(!memcmp(r, want, 6));
    const uint8_t leap[6] = {0x24, 0x02, 0x28, 0x23, 0x59, 0x59};
    memcpy(r, leap, 6);
    rl_n64_dd_rtc_second(r);
    CHECK_EQ(r[2], 0x29);
    const uint8_t bad[6] = {0x24, 0x13, 0x01, 0x00, 0x00, 0x00};
    CHECK(!rl_n64_dd_rtc_valid(bad));
    mach_free(&t);
}

TEST(n64_dd_maps_the_ipl_rom_and_the_buffers)
{
    static uint8_t ipl[0x100];
    for (unsigned i = 0; i < sizeof ipl; i++)
        ipl[i] = (uint8_t)i;
    mach t;
    mach_new(&t, ipl, sizeof ipl, false);
    CHECK_EQ(rd(&t, IPL + 0x10), 0x10111213u);
    wr(&t, C2 + 0x3FC, 0xAABBCCDDu);
    CHECK_EQ(rd(&t, C2 + 0x3FC), 0xAABBCCDDu);
    wr(&t, MS + 0x3C, 0x11223344u);
    CHECK_EQ(rd(&t, MS + 0x3C), 0x11223344u);
    wr(&t, ASIC_SEQ_CTL, 0x4000u << 16);
    mach_free(&t);
    mach u;
    mach_new(&u, NULL, 0, false);
    CHECK_EQ(rd(&u, IPL + 0x10), 0x00100010u);
    mach_free(&u);
}
TEST(n64_pi_dma_reads_the_ipl_window_into_rdram)
{
    static uint8_t ipl[0x2000];
    for (unsigned i = 0; i < sizeof ipl; i++)
        ipl[i] = (uint8_t)(i * 5u + 1u);
    mach t;
    mach_new(&t, ipl, sizeof ipl, false);
    wr(&t, 0x04600000u, 0x2000u);
    wr(&t, 0x04600004u, IPL + 0x1000u);
    wr(&t, 0x0460000Cu, 0x7Fu);
    uint8_t got[8];
    rl_n64_rdram_get(t.m, 0x2000u, got, 8);
    CHECK(!memcmp(got, ipl + 0x1000, 8));
    CHECK_EQ(rl_n64_get_stats(t.m)->pi_dmas, 1);
    mach_free(&t);
}
TEST(n64_dd_high_level_boot_copies_the_boot_load_to_rdram)
{
    mach t;
    mach_new(&t, NULL, 0, true);
    for (uint32_t i = 0; i < 0x200u; i++)
        g_disk[0x1000u + i] = (uint8_t)(i ^ 0x5Au);
    const rl_n64_dd_boot_copy copies[] = {{0x1000u, 0x100u, 0x80000400u}, {0x1100u, 0x100u, 0x00000600u}};
    CHECK(rl_n64_dd_boot(t.m, copies, 2));
    uint8_t b[4];
    rl_n64_rdram_get(t.m, 0x400u, b, 4);
    CHECK_EQ(b[1], (uint8_t)(1u ^ 0x5Au));
    rl_n64_rdram_get(t.m, 0x6FFu, b, 1);
    CHECK_EQ(b[0], (uint8_t)(0x1FFu ^ 0x5Au));
    rl_n64_rdram_get(t.m, 0x318u, b, 4);
    CHECK_EQ(b[1], 0x80);
    const rl_n64_dd_boot_copy bad[] = {{RL_N64_DD_DISK_SIZE - 4u, 8u, 0}};
    CHECK(!rl_n64_dd_boot(t.m, bad, 1));
    rl_n64_dd_eject(t.m);
    CHECK(!rl_n64_dd_boot(t.m, copies, 1));
    CHECK(!(rd(&t, ASIC_STATUS) & ST_PRESENT));
    mach_free(&t);
}
static const char *g_hook_path;
static unsigned g_hook_calls;

static void swap_hook(void *user, rl_n64 *m)
{
    (void)user;
    g_hook_calls++;
    CHECK(rl_n64_dd_save_load(m, g_hook_path, 5) >= 0);
}

TEST(n64_dd_swap_shows_no_disk_then_the_next_with_the_changed_flag)
{
    mach t;
    mach_new(&t, NULL, 0, true);
    uint8_t *next = calloc(1, RL_N64_DD_DISK_SIZE);
    CHECK(next != NULL);
    cmd(&t, 0x09, 0);
    uint32_t s = rd(&t, ASIC_STATUS);
    CHECK(s & ST_PRESENT);
    CHECK(!(s & ST_CHANGED));
    CHECK_EQ(rl_n64_dd_swap(t.m, next, NULL, 1000000), 0);
    CHECK(rl_n64_dd_swapping(t.m));
    s = rd(&t, ASIC_STATUS);
    CHECK(!(s & ST_PRESENT));
    CHECK(s & ST_CHANGED);
    s = cmd(&t, 0x01, 0x10);
    CHECK(s & ST_ERROR);
    advance(&t, 2000000);
    CHECK(!rl_n64_dd_swapping(t.m));
    s = rd(&t, ASIC_STATUS);
    CHECK(s & ST_PRESENT);
    CHECK(s & ST_CHANGED);
    cmd(&t, 0x08, 0);
    s = rd(&t, ASIC_STATUS);
    CHECK(s & ST_PRESENT);
    CHECK(!(s & ST_CHANGED));
    CHECK_EQ(t.m->dd->disk, next);
    mach_free(&t);
    free(next);
}

TEST(n64_dd_swap_during_a_command_ends_it_with_a_mecha_error)
{
    mach t;
    mach_new(&t, NULL, 0, true);
    uint8_t *next = calloc(1, RL_N64_DD_DISK_SIZE);
    CHECK(next != NULL);
    cmd(&t, 0x0B, 0);
    wr(&t, ASIC_DATA, 0x400u << 16);
    wr(&t, ASIC_CMD, 0x01u << 16);
    CHECK(rd(&t, ASIC_STATUS) & ST_BUSY);
    CHECK_EQ(rl_n64_dd_swap(t.m, next, NULL, 1000000), 0);
    CHECK(rd(&t, ASIC_STATUS) & ST_ERROR);
    advance(&t, 2000000);
    mach_free(&t);
    free(next);
}

TEST(n64_dd_swapped_disks_keep_their_own_saves)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "dd-swap-XXXXXX"));
    char first[PATH_MAX + 32], second[PATH_MAX + 32], again[PATH_MAX + 32];
    CHECK(rl_n64_dd_save_name(first, sizeof first, "base.ndr", NULL));
    CHECK(!strcmp(first, "base.ndr"));
    CHECK(rl_n64_dd_save_name(again, sizeof again, "base.ndr", "0123456789abcdef0123"));
    CHECK(!strcmp(again, "base.0123456789ab.ndr"));
    char small[8];
    CHECK(!rl_n64_dd_save_name(small, sizeof small, "base.ndr", "0123456789abcdef"));
    snprintf(first, sizeof first, "%s/a.ndr", dir.path);
    snprintf(second, sizeof second, "%s/b.ndr", dir.path);
    uint32_t block = 5u, off, len;
    CHECK(rl_n64_dd_block_span(block, &off, &len));

    mach t;
    mach_new(&t, NULL, 0, true);
    uint8_t *a = g_disk, *b = calloc(1, RL_N64_DD_DISK_SIZE);
    CHECK(b != NULL);
    memset(a, 0, RL_N64_DD_DISK_SIZE);
    a[off] = 0xA1;
    t.m->dd->touched[block / 8u] |= (uint8_t)(1u << (block % 8u));
    t.m->dd->any_dirty = true;
    CHECK_EQ(rl_n64_dd_save_write(t.m, first, 10), 1);
    CHECK_EQ(rl_n64_dd_swap(t.m, b, NULL, 1000), 0);
    advance(&t, 3000);
    CHECK_EQ(t.m->dd->disk, b);
    CHECK(!(t.m->dd->touched[block / 8u] >> (block % 8u) & 1u));
    b[off] = 0xB2;
    t.m->dd->touched[block / 8u] |= (uint8_t)(1u << (block % 8u));
    CHECK_EQ(rl_n64_dd_save_write(t.m, second, 10), 1);
    mach_free(&t);

    mach u;
    mach_new(&u, NULL, 0, true);
    memset(a, 0, RL_N64_DD_DISK_SIZE);
    memset(b, 0, RL_N64_DD_DISK_SIZE);
    CHECK_EQ(rl_n64_dd_save_load(u.m, first, 10), 1);
    CHECK_EQ(a[off], 0xA1);
    g_hook_path = second;
    g_hook_calls = 0;
    rl_n64_dd_swap_hook(u.m, swap_hook, NULL);
    CHECK_EQ(rl_n64_dd_swap(u.m, b, NULL, 1000), 0);
    advance(&u, 3000);
    CHECK_EQ(g_hook_calls, 1u);
    CHECK_EQ(b[off], 0xB2);
    CHECK_EQ(a[off], 0xA1);
    mach_free(&u);
    free(b);
    remove(first);
    remove(second);
}
