/**
 * @file state_test.c
 * @brief Save state: a machine saved in the middle of a floppy transfer, a
 * keyboard exchange and an audio run resumes to the same RAM, interrupt
 * state and samples as the original, and a state from another configuration
 * or a truncated one is refused. next_event is the minimum over devices.
 */
#include "fixture.h"

static rl_st a, b;
static fx_disk da, db;

static void drive_to(rl_st *m, uint64_t t)
{
    rl_st_run(m, t);
}

static void start_read(rl_st *m, uint64_t t)
{
    wr8(m, YM_SELECT, 7, t);
    wr8(m, YM_DATA, 0xC0, t);
    wr8(m, YM_SELECT, 14, t);
    wr8(m, YM_DATA, 0xFD, t);
    wr8(m, YM_SELECT, 0, t);
    wr8(m, YM_DATA, 0x20, t);
    wr8(m, YM_SELECT, 8, t);
    wr8(m, YM_DATA, 0x0C, t);
    wr8(m, YM_SELECT, 7, t);
    wr8(m, YM_DATA, 0xFE, t);
    wr8(m, 0xFF860D, 0x00, t);
    wr8(m, 0xFF860B, 0x00, t);
    wr8(m, 0xFF8609, 0x02, t);
    wr16(m, DMA_MODE, 0x90, t);
    wr16(m, DMA_MODE, 0x190, t);
    wr16(m, DMA_MODE, 0x90, t);
    wr16(m, DMA_DATA, 2, t);
    wr16(m, DMA_MODE, 0x84, t);
    wr16(m, DMA_DATA, 1, t);
    wr16(m, DMA_MODE, 0x80, t);
    wr16(m, DMA_DATA, 0x90, t);
    wr8(m, ACIA_KBD_CTL, 0x03, t);
    wr8(m, ACIA_KBD_CTL, 0x96, t);
}

TEST(save_load_round_trip_resumes_identically)
{
    CHECK(boot(&a, RL_ST_MODEL_ST, false, false, 512));
    CHECK(boot(&b, RL_ST_MODEL_ST, false, false, 512));
    fx_disk_make(&da);
    fx_disk_make(&db);
    rl_st_insert_disk(&a, 0, &da.img, 100);
    rl_st_insert_disk(&b, 0, &db.img, 100);
    start_read(&a, 1000);
    drive_to(&a, 40 * MS);
    CHECK_EQ(rd8(&a, 0x20000 + 1023, 40 * MS), 0);
    rl_st_mouse_move(&a, 40 * MS + 10, 3, 4);

    size_t n = rl_st_state_size(&a);
    CHECK(n > 512u * 1024u);
    uint8_t *buf = malloc(n);
    CHECK(buf != NULL);
    CHECK_EQ(rl_st_save(&a, buf, n), n);
    CHECK_EQ(rl_st_save(&a, buf, n - 1), 0u);
    CHECK(rl_st_load(&b, buf, n));
    free(buf);

    for (uint64_t t = 41 * MS; t < 2500 * MS; t += 7 * MS) {
        drive_to(&a, t);
        drive_to(&b, t);
        CHECK_EQ(rl_st_ipl(&a), rl_st_ipl(&b));
        CHECK_EQ(rd8(&a, MFP_REG(RL_MFP_GPIP), t), rd8(&b, MFP_REG(RL_MFP_GPIP), t));
        CHECK_EQ(rd8(&a, ACIA_KBD_CTL, t), rd8(&b, ACIA_KBD_CTL, t));
        if (rl_st_ipl(&a) == 4) {
            rl_st_iack(&a, 4, t);
            rl_st_iack(&b, 4, t);
        }
        if (rl_st_ipl(&a) == 2) {
            rl_st_iack(&a, 2, t);
            rl_st_iack(&b, 2, t);
        }
    }
    CHECK_EQ(memcmp(a.ram, b.ram, a.ram_size), 0);
    CHECK_EQ(rd8(&a, 0x20000, 2500 * MS), fx_byte(0, 1, 0));
    CHECK_EQ(rd8(&a, 0x20000 + 1023, 2500 * MS), fx_byte(0, 2, 511));
    CHECK_EQ(rl_st_next_event(&a, 2500 * MS), rl_st_next_event(&b, 2500 * MS));
    CHECK_EQ(rl_st_video_counter(&a, 2500 * MS), rl_st_video_counter(&b, 2500 * MS));
    CHECK_EQ(a.dma.addr, b.dma.addr);

    rl_ay_sample sa[2000], sb[2000];
    size_t na = rl_st_audio_drain(&a, sa, 2000);
    size_t nb = rl_st_audio_drain(&b, sb, 2000);
    CHECK_EQ(na, 2000u);
    CHECK_EQ(nb, 2000u);
    CHECK_EQ(memcmp(sa, sb, sizeof sa), 0);
    unsigned loud = 0;
    for (size_t i = 0; i < nb; i++) {
        if (sb[i].mix > 0x100)
            loud++;
    }
    CHECK(loud > 50u);
    rl_st_free(&a);
    rl_st_free(&b);
    fx_disk_free(&da);
    fx_disk_free(&db);
}

TEST(state_from_another_configuration_or_truncated_is_refused)
{
    CHECK(boot(&a, RL_ST_MODEL_ST, false, false, 512));
    CHECK(boot(&b, RL_ST_MODEL_STE, false, false, 512));
    size_t n = rl_st_state_size(&a);
    uint8_t *buf = malloc(n);
    CHECK_EQ(rl_st_save(&a, buf, n), n);
    CHECK(!rl_st_load(&b, buf, n));
    CHECK(!rl_st_load(&a, buf, n - 10));
    CHECK(!rl_st_load(&a, buf, 3));
    buf[0] ^= 1;
    CHECK(!rl_st_load(&a, buf, n));
    buf[0] ^= 1;
    CHECK(rl_st_load(&a, buf, n));
    free(buf);
    rl_st_free(&a);
    rl_st_free(&b);
}

TEST(state_refused_when_the_disk_set_differs)
{
    CHECK(boot(&a, RL_ST_MODEL_ST, false, false, 512));
    CHECK(boot(&b, RL_ST_MODEL_ST, false, false, 512));
    fx_disk_make(&da);
    rl_st_insert_disk(&a, 0, &da.img, 0);
    size_t n = rl_st_state_size(&a);
    uint8_t *buf = malloc(n);
    CHECK_EQ(rl_st_save(&a, buf, n), n);
    CHECK(!rl_st_load(&b, buf, n));
    free(buf);
    rl_st_free(&a);
    rl_st_free(&b);
    fx_disk_free(&da);
}

TEST(next_event_is_the_minimum_over_devices)
{
    CHECK(boot(&a, RL_ST_MODEL_ST, false, false, 512));
    uint64_t t = 50;
    uint64_t n = rl_st_next_event(&a, t);
    CHECK(n > t);
    CHECK(n <= rl_st_ns(&a, 508));
    n = rl_st_next_event(&a, rl_st_ns(&a, 510));
    CHECK(n <= rl_st_ns(&a, 1020));
    CHECK(n > rl_st_ns(&a, 510));
    uint64_t base = rl_st_ns(&a, 600);
    wr8(&a, MFP_REG(RL_MFP_TCDCR), 0x10, base);
    wr8(&a, MFP_REG(RL_MFP_TCDR), 2, base);
    uint64_t far = rl_st_ns(&a, 5000);
    n = rl_st_next_event(&a, far);
    CHECK(n > far);
    CHECK(n <= far + rl_st_ns(&a, 520));
    rl_st_free(&a);
}

TEST(reset_keeps_ram_and_restores_the_chips)
{
    CHECK(boot(&a, RL_ST_MODEL_ST, false, false, 512));
    wr8(&a, 0x3000, 0x99, 0);
    wr8(&a, 0xFF8240, 0x01, 0);
    wr8(&a, MFP_REG(RL_MFP_IERA), 0xFF, 100);
    rl_st_reset(&a, rl_st_ns(&a, 10000));
    CHECK_EQ(rd8(&a, 0x3000, rl_st_ns(&a, 10010)), 0x99);
    CHECK_EQ(rd8(&a, MFP_REG(RL_MFP_IERA), rl_st_ns(&a, 10010)), 0);
    CHECK_EQ(rd16(&a, 0xFF8240, rl_st_ns(&a, 10010)), 0);
    rl_st_free(&a);
}
