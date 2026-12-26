/**
 * @file machine_test.c
 * @brief The TRS-80 memory maps of the Model I, III and 4 (with the
 * Model 4 maps and 128K banks), the keyboard matrix, the heartbeat (25 ms
 * on the Model I; every second 60 Hz vertical sync on the III and a slow
 * 4, every one on a fast 4) and the
 * interrupt latches, and the cassette and sound outputs.
 */
#include <stdlib.h>
#include <string.h>

#include "runner.h"
#include "trs80.h"

static uint8_t rom[0x3800];

static void fill_rom(void)
{
    for (size_t i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(i * 13 + 5);
}

TEST(model1_memory_map)
{
    fill_rom();
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL1, rom, sizeof rom, NULL, 0, 0x4000));
    CHECK_EQ(rl_trs80_read(&m, 0x0000, 10), rom[0]);
    CHECK_EQ(rl_trs80_read(&m, 0x2FFF, 10), rom[0x2FFF]);
    CHECK_EQ(rl_trs80_read(&m, 0x3000, 10), 0xFF);
    rl_trs80_write(&m, 0x0100, 0x00, 20);
    CHECK_EQ(rl_trs80_read(&m, 0x0100, 20), rom[0x100]);
    CHECK_EQ(rl_trs80_read(&m, 0x37E8, 20), 0x30);
    rl_trs80_write(&m, 0x3C00, 0x41, 30);
    rl_trs80_write(&m, 0x3FFF, 0x5A, 30);
    CHECK_EQ(rl_trs80_read(&m, 0x3C00, 30), 0x41);
    CHECK_EQ(m.vram[0x3FF], 0x5A);
    rl_trs80_write(&m, 0x4000, 0x12, 40);
    rl_trs80_write(&m, 0x7FFF, 0x34, 40);
    CHECK_EQ(rl_trs80_read(&m, 0x4000, 40), 0x12);
    CHECK_EQ(rl_trs80_read(&m, 0x7FFF, 40), 0x34);
    CHECK_EQ(rl_trs80_read(&m, 0x8000, 40), 0xFF);
    CHECK_EQ(rl_trs80_in(&m, 0xFE, 50), 0xFF);
    CHECK_EQ(rl_trs80_in(&m, 0xFF, 50), 0x7F);
    rl_trs80_free(&m);
}

TEST(model3_memory_map_and_ports)
{
    fill_rom();
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL3, rom, sizeof rom, NULL, 0, 0xC000));
    CHECK_EQ(rl_trs80_read(&m, 0x3000, 1), rom[0x3000]);
    CHECK_EQ(rl_trs80_read(&m, 0x37FF, 1), rom[0x37FF]);
    CHECK_EQ(rl_trs80_read(&m, 0x37E8, 1), 0x30);
    rl_trs80_write(&m, 0x3C10, 0x77, 2);
    CHECK_EQ(rl_trs80_read(&m, 0x3C10, 2), 0x77);
    rl_trs80_write(&m, 0xFFFF, 0x99, 3);
    CHECK_EQ(rl_trs80_read(&m, 0xFFFF, 3), 0x99);
    CHECK_EQ(rl_trs80_in(&m, 0x84, 4), 0xFF);
    rl_trs80_out(&m, 0xEC, 0x0C, 5);
    CHECK_EQ(m.mode & (RL_TRS80_MODE_WIDE | RL_TRS80_MODE_ALT), RL_TRS80_MODE_WIDE | RL_TRS80_MODE_ALT);
    CHECK_EQ(rl_trs80_in(&m, 0xFF, 6), 0x0C);
    rl_trs80_free(&m);
}

TEST(model4_maps_pages_and_128k_banks)
{
    fill_rom();
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL4, rom, sizeof rom, NULL, 0, 0x20000));
    CHECK_EQ(rl_trs80_read(&m, 0x0010, 1), rom[0x10]);
    rl_trs80_write(&m, 0x3C00, 0xA1, 1);
    rl_trs80_out(&m, 0x84, 0x80, 2);
    rl_trs80_write(&m, 0x3C00, 0xB2, 2);
    CHECK_EQ(m.vram[0x000], 0xA1);
    CHECK_EQ(m.vram[0x400], 0xB2);
    CHECK_EQ(rl_trs80_read(&m, 0x3C00, 2), 0xB2);
    rl_trs80_out(&m, 0x84, 0x01, 3);
    rl_trs80_write(&m, 0x0010, 0x5C, 3);
    CHECK_EQ(rl_trs80_read(&m, 0x0010, 3), 0x5C);
    CHECK_EQ(rl_trs80_read(&m, 0x3C00, 3), 0xA1);
    rl_trs80_key(&m, 0, 1, true);
    CHECK_EQ(rl_trs80_read(&m, 0x3801, 3), 0x02);
    rl_trs80_out(&m, 0x84, 0x02, 4);
    CHECK_EQ(rl_trs80_read(&m, 0xF401, 4), 0x02);
    CHECK_EQ(rl_trs80_read(&m, 0xF800, 4), 0xA1);
    CHECK_EQ(rl_trs80_read(&m, 0xFC00, 4), 0xB2);
    rl_trs80_write(&m, 0x3C00, 0x66, 4);
    CHECK_EQ(m.vram[0], 0xA1);
    CHECK_EQ(rl_trs80_read(&m, 0x3C00, 4), 0x66);
    rl_trs80_out(&m, 0x84, 0x03, 5);
    rl_trs80_write(&m, 0xF800, 0x11, 5);
    CHECK_EQ(m.vram[0], 0xA1);
    CHECK_EQ(rl_trs80_read(&m, 0xF800, 5), 0x11);
    CHECK_EQ(rl_trs80_read(&m, 0x3801, 5), m.ram[0x3801]);
    rl_trs80_write(&m, 0x9000, 0xAA, 6);
    rl_trs80_out(&m, 0x84, 0x23, 7);
    CHECK_EQ(rl_trs80_read(&m, 0x9000, 7), 0x00);
    rl_trs80_write(&m, 0x9000, 0xBB, 7);
    CHECK_EQ(m.ram[0x11000], 0xBB);
    rl_trs80_out(&m, 0x84, 0x03, 8);
    CHECK_EQ(rl_trs80_read(&m, 0x9000, 8), 0xAA);
    rl_trs80_out(&m, 0x84, 0x63, 9);
    CHECK_EQ(rl_trs80_read(&m, 0x1000, 9), 0xBB);
    CHECK_EQ(rl_trs80_read(&m, 0x9000, 9), 0xAA);
    rl_trs80_out(&m, 0x84, 0x73, 10);
    rl_trs80_write(&m, 0x0000, 0xCD, 10);
    CHECK_EQ(m.ram[0x18000], 0xCD);
    rl_trs80_free(&m);
}

TEST(keyboard_matrix_ors_selected_rows)
{
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL1, NULL, 0, NULL, 0, 0x4000));
    rl_trs80_key(&m, 0, 1, true);
    rl_trs80_key(&m, 2, 0, true);
    rl_trs80_key(&m, 2, 7, true);
    rl_trs80_key(&m, 6, 0, true);
    rl_trs80_key(&m, 7, 0, true);
    CHECK_EQ(rl_trs80_read(&m, 0x3800, 1), 0x00);
    CHECK_EQ(rl_trs80_read(&m, 0x3801, 1), 0x02);
    CHECK_EQ(rl_trs80_read(&m, 0x3804, 1), 0x81);
    CHECK_EQ(rl_trs80_read(&m, 0x3805, 1), 0x83);
    CHECK_EQ(rl_trs80_read(&m, 0x3840, 1), 0x01);
    CHECK_EQ(rl_trs80_read(&m, 0x3880, 1), 0x01);
    CHECK_EQ(rl_trs80_read(&m, 0x38FF, 1), 0x83);
    CHECK_EQ(rl_trs80_read(&m, 0x3B01, 1), 0x02);
    rl_trs80_key(&m, 2, 0, false);
    CHECK_EQ(rl_trs80_read(&m, 0x3804, 1), 0x80);
    rl_trs80_free(&m);
}

TEST(model1_heartbeat_latches_every_25_ms_until_37e0_read)
{
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL1, NULL, 0, NULL, 0, 0x4000));
    uint64_t first = rl_trs80_cycle_at(&m, 25000000u);
    CHECK_EQ(first, 44353u);
    CHECK_EQ(rl_trs80_next_event(&m, 0), first);
    CHECK_EQ(rl_trs80_pending(&m, first - 1), 0);
    CHECK_EQ(rl_trs80_pending(&m, first), RL_TRS80_PEND_INT);
    CHECK_EQ(rl_trs80_pending(&m, 50000), RL_TRS80_PEND_INT);
    CHECK_EQ(rl_trs80_read(&m, 0x37E0, 50000), 0x80);
    CHECK_EQ(rl_trs80_pending(&m, 50001), 0);
    uint64_t next = rl_trs80_next_event(&m, 50001);
    CHECK(next > 50001u && next <= rl_trs80_cycle_at(&m, 50000000u));
    uint64_t forty = rl_trs80_cycle_at(&m, 1000000000u);
    CHECK_EQ(rl_trs80_pending(&m, forty - 1), RL_TRS80_PEND_INT);
    CHECK_EQ(rl_trs80_read(&m, 0x37E0, forty - 1), 0x80);
    CHECK_EQ(rl_trs80_pending(&m, forty - 1), 0);
    CHECK_EQ(rl_trs80_pending(&m, forty), RL_TRS80_PEND_INT);
    rl_trs80_free(&m);
}

TEST(model3_heartbeat_masked_cleared_by_ec_and_fast_model4)
{
    rl_trs80 m;
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL3, NULL, 0, NULL, 0, 0xC000));
    CHECK_EQ(rl_trs80_pending(&m, 67584), 0);
    rl_trs80_out(&m, 0xE0, RL_TRS80_IRQ_RTC, 67600);
    CHECK_EQ(rl_trs80_pending(&m, 2 * 67584 - 1), 0);
    CHECK_EQ(rl_trs80_pending(&m, 2 * 67584), RL_TRS80_PEND_INT);
    CHECK_EQ(rl_trs80_in(&m, 0xE0, 2 * 67584 + 10), 0xFB);
    CHECK_EQ(rl_trs80_pending(&m, 2 * 67584 + 20), RL_TRS80_PEND_INT);
    rl_trs80_in(&m, 0xEC, 2 * 67584 + 30);
    CHECK_EQ(rl_trs80_pending(&m, 2 * 67584 + 40), 0);
    CHECK_EQ(rl_trs80_in(&m, 0xE0, 2 * 67584 + 50), 0xFF);
    CHECK_EQ(rl_trs80_pending(&m, 3 * 67584 - 1), 0);
    CHECK_EQ(rl_trs80_pending(&m, 3 * 67584), RL_TRS80_PEND_INT);
    uint64_t a = rl_trs80_ns(&m, 0), b = rl_trs80_ns(&m, 67584);
    CHECK_EQ(b - a, 33333333u);
    rl_trs80_free(&m);

    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL4, NULL, 0, NULL, 0, 0x10000));
    rl_trs80_out(&m, 0xE0, RL_TRS80_IRQ_RTC, 100);
    rl_trs80_out(&m, 0xEC, 0x40, 1000);
    uint64_t v1 = 1000u + (rl_trs80_cycle_at(&m, 16666667u) - 1000u), v2 = rl_trs80_cycle_at(&m, 33333334u);
    CHECK_EQ(v2 - v1, 67584u);
    CHECK_EQ(rl_trs80_pending(&m, v1 - 1), 0);
    CHECK_EQ(rl_trs80_pending(&m, v1), RL_TRS80_PEND_INT);
    rl_trs80_in(&m, 0xEC, v1 + 10);
    CHECK_EQ(rl_trs80_pending(&m, v2 - 1), 0);
    CHECK_EQ(rl_trs80_pending(&m, v2), RL_TRS80_PEND_INT);
    rl_trs80_in(&m, 0xEC, v2 + 10);
    rl_trs80_out(&m, 0xEC, 0x00, v2 + 20);
    uint64_t v3 = rl_trs80_cycle_at(&m, 50000000u), v4 = rl_trs80_cycle_at(&m, 66666667u);
    CHECK_EQ(rl_trs80_pending(&m, v3), 0);
    CHECK_EQ(rl_trs80_pending(&m, v4 - 1), 0);
    CHECK_EQ(rl_trs80_pending(&m, v4), RL_TRS80_PEND_INT);
    rl_trs80_free(&m);
}

typedef struct {
    uint64_t cycle[16];
    int level[16];
    unsigned n;
} audio_log;

static void log_audio(void *user, uint64_t cycle, int level)
{
    audio_log *a = user;
    if (a->n < 16) {
        a->cycle[a->n] = cycle;
        a->level[a->n] = level;
        a->n++;
    }
}

TEST(cassette_output_transitions_and_model4_sound)
{
    rl_trs80 m;
    audio_log log = {0};
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL1, NULL, 0, NULL, 0, 0x4000));
    rl_trs80_set_audio(&m, log_audio, &log);
    rl_trs80_out(&m, 0xFF, 0x01, 100);
    rl_trs80_out(&m, 0xFF, 0x02, 200);
    rl_trs80_out(&m, 0xFF, 0x02, 250);
    rl_trs80_out(&m, 0xFF, 0x03, 300);
    rl_trs80_out(&m, 0xFF, 0x05, 400);
    CHECK_EQ(log.n, 4u);
    CHECK_EQ(log.cycle[0], 100u);
    CHECK_EQ(log.level[0], 1);
    CHECK_EQ(log.level[1], -1);
    CHECK_EQ(log.level[2], 0);
    CHECK_EQ(log.cycle[3], 400u);
    CHECK_EQ(log.level[3], 1);
    CHECK(m.cass_motor);
    rl_trs80_out(&m, 0xFF, 0x00, 500);
    CHECK(!m.cass_motor);
    rl_trs80_free(&m);

    audio_log log4 = {0};
    CHECK(rl_trs80_init(&m, RL_TRS80_MODEL4, NULL, 0, NULL, 0, 0x10000));
    rl_trs80_set_audio(&m, log_audio, &log4);
    rl_trs80_out(&m, 0x90, 0x00, 10);
    rl_trs80_out(&m, 0x90, 0x01, 20);
    rl_trs80_out(&m, 0xFF, 0x02, 30);
    CHECK_EQ(log4.n, 3u);
    CHECK_EQ(log4.level[0], 1);
    CHECK_EQ(log4.level[1], 0);
    CHECK_EQ(log4.level[2], -1);
    rl_trs80_out(&m, 0xEC, 0x02, 40);
    CHECK(m.cass_motor);
    rl_trs80_free(&m);
}
