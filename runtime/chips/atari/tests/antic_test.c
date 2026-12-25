/**
 * @file antic_test.c
 * @brief ANTIC and GTIA on a 64 KiB test machine: VCOUNT, the VBI and DLI
 * NMIs, DMA halts per mode, WSYNC, the playfield and a player with its
 * collision.
 */
#include "antic.h"
#include "gtia.h"
#include "runner.h"

#include <string.h>

static uint8_t ram[65536];
static rl_antic antic;
static rl_gtia gtia;
static uint64_t nmis[16];
static unsigned nnmi;

static uint8_t rd(void *user, uint16_t addr, uint64_t cycle)
{
    (void)user;
    (void)cycle;
    return ram[addr];
}

static void nmi(void *user, uint64_t cycle)
{
    (void)user;
    if (nnmi < 16)
        nmis[nnmi++] = cycle;
}

static void machine(void)
{
    memset(ram, 0, sizeof ram);
    nnmi = 0;
    rl_antic_bus bus = {.read = rd, .nmi = nmi};
    rl_antic_reset(&antic, RL_ATARI_NTSC, &bus, &gtia);
    rl_gtia_reset(&gtia, RL_GTIA_KIND_GTIA, RL_ATARI_NTSC, &antic);
}

static uint64_t at(uint32_t line, uint32_t x) { return (uint64_t)line * RL_ANTIC_LINE + x; }

static unsigned halts(uint32_t line)
{
    unsigned n = 0;
    for (uint32_t x = 0; x < RL_ANTIC_LINE; x++)
        if (rl_antic_cpu_free(&antic, at(line, x)) != at(line, x))
            n++;
    return n;
}

static void text_screen(void)
{
    uint16_t dl = 0x2000;
    unsigned i = 0;
    ram[dl + i++] = 0x70;
    ram[dl + i++] = 0x70;
    ram[dl + i++] = 0x70;
    ram[dl + i++] = 0x42;
    ram[dl + i++] = 0x00;
    ram[dl + i++] = 0x30;
    ram[dl + i++] = 0x82;
    ram[dl + i++] = 0x41;
    ram[dl + i++] = 0x00;
    ram[dl + i++] = 0x20;
    ram[0x3000] = 0x01;
    for (unsigned r = 0; r < 8; r++)
        ram[0xE000 + 8 + r] = 0xF0;
    rl_antic_write(&antic, 0, RL_ANTIC_DLISTL, 0x00);
    rl_antic_write(&antic, 0, RL_ANTIC_DLISTH, 0x20);
    rl_antic_write(&antic, 0, RL_ANTIC_CHBASE, 0xE0);
    rl_antic_write(&antic, 0, RL_ANTIC_DMACTL, 0x22);
}

TEST(vcount_counts_line_pairs_and_turns_at_cycle_111)
{
    machine();
    CHECK_EQ(rl_antic_read(&antic, at(9, 110), RL_ANTIC_VCOUNT, 0), 4);
    CHECK_EQ(rl_antic_read(&antic, at(9, 111), RL_ANTIC_VCOUNT, 0), 5);
    CHECK_EQ(rl_antic_read(&antic, at(261, 111), RL_ANTIC_VCOUNT, 0), 0x83);
    CHECK_EQ(rl_antic_read(&antic, at(261, 112), RL_ANTIC_VCOUNT, 0), 0);
}

TEST(vbi_nmi_at_line_248_cycle_8_and_nmist)
{
    machine();
    rl_antic_write(&antic, 0, RL_ANTIC_NMIEN, RL_ANTIC_NMI_VBI);
    CHECK_EQ(rl_antic_next_nmi(&antic, 1), at(248, 8));
    rl_antic_catch_up(&antic, at(249, 0));
    CHECK_EQ(nnmi, 1u);
    CHECK_EQ(nmis[0], at(248, 8));
    CHECK_EQ(rl_antic_read(&antic, at(249, 0), RL_ANTIC_NMIST, 0) & 0xE0, RL_ANTIC_NMI_VBI);
    rl_antic_write(&antic, at(249, 1), RL_ANTIC_NMIRES, 0);
    CHECK_EQ(rl_antic_read(&antic, at(249, 2), RL_ANTIC_NMIST, 0) & 0xE0, 0);
}

TEST(dli_fires_on_the_last_line_of_its_mode_line)
{
    machine();
    text_screen();
    rl_antic_write(&antic, 0, RL_ANTIC_NMIEN, RL_ANTIC_NMI_DLI);
    rl_antic_catch_up(&antic, at(262, 0));
    CHECK(nnmi >= 1);
    CHECK_EQ(nmis[0], at(8 + 24 + 8 + 7, 8));
}

TEST(mode_2_halts_names_and_data_then_data_only)
{
    machine();
    text_screen();
    rl_antic_catch_up(&antic, at(32, 0));
    unsigned first = halts(32);
    rl_antic_catch_up(&antic, at(33, 0));
    unsigned next = halts(33);
    CHECK(first >= 40 + 40 + 1 + 2 + 1 && first <= 40 + 40 + 1 + 2 + 2);
    CHECK_EQ(next, 40u + 9u);
}

TEST(blank_lines_halt_only_for_refresh)
{
    machine();
    text_screen();
    rl_antic_catch_up(&antic, at(9, 0));
    CHECK_EQ(halts(9), 9u);
}

TEST(wsync_releases_at_cycle_104)
{
    machine();
    uint32_t w = rl_antic_write(&antic, at(2, 50), RL_ANTIC_WSYNC, 0);
    CHECK_EQ(at(2, 51) + w, at(2, 104));
    w = rl_antic_write(&antic, at(3, 104), RL_ANTIC_WSYNC, 0);
    CHECK_EQ(at(3, 105) + w, at(4, 104));
}

TEST(cpu_after_skips_halted_cycles)
{
    machine();
    text_screen();
    rl_antic_catch_up(&antic, at(33, 0));
    uint64_t end = rl_antic_cpu_after(&antic, at(33, 0), RL_ANTIC_LINE - 49);
    CHECK_EQ(end, at(34, 0));
}

TEST(mode_2_draws_pf1_luminance_on_pf2)
{
    machine();
    text_screen();
    rl_gtia_write(&gtia, 0, RL_GTIA_COLPF1, 0x0E);
    rl_gtia_write(&gtia, 0, RL_GTIA_COLPF2, 0x94);
    rl_gtia_write(&gtia, 0, RL_GTIA_COLBK, 0x00);
    rl_antic_catch_up(&antic, at(262, 0));
    const uint8_t *row = gtia.done[32];
    CHECK_EQ(row[2 * 48], 0x9E);
    CHECK_EQ(row[2 * 48 + 3], 0x9E);
    CHECK_EQ(row[2 * 48 + 4], 0x94);
    CHECK_EQ(row[2 * 47], 0x00);
    CHECK_EQ(row[2 * 52], 0x94);
}

TEST(player_draws_and_collides_with_the_playfield)
{
    machine();
    text_screen();
    rl_gtia_write(&gtia, 0, RL_GTIA_COLPF1, 0x0E);
    rl_gtia_write(&gtia, 0, RL_GTIA_COLPM0, 0x46);
    rl_gtia_write(&gtia, 0, RL_GTIA_GRAFP0, 0x80);
    rl_gtia_write(&gtia, 0, RL_GTIA_HPOSP0, 49);
    rl_gtia_write(&gtia, 0, RL_GTIA_PRIOR, 0x01);
    rl_antic_catch_up(&antic, at(262, 0));
    CHECK_EQ(gtia.done[32][2 * 49], 0x46 | 0x0E);
    CHECK_EQ(gtia.done[20][2 * 49], 0x46);
    CHECK_EQ(rl_gtia_read(&gtia, at(262, 1), RL_GTIA_P0PF, 0) & 0x0F, 0x04);
    rl_gtia_write(&gtia, at(262, 2), RL_GTIA_HITCLR, 0);
    CHECK_EQ(rl_gtia_read(&gtia, at(262, 3), RL_GTIA_P0PF, 0) & 0x0F, 0);
}

TEST(triggers_latch_while_gractl_bit_2_is_set)
{
    machine();
    rl_gtia_write(&gtia, 0, RL_GTIA_GRACTL, 4);
    rl_gtia_set_trigger(&gtia, 10, 0, true);
    CHECK_EQ(rl_gtia_read(&gtia, 11, RL_GTIA_TRIG0, 0) & 1, 0);
    rl_gtia_set_trigger(&gtia, 12, 0, false);
    CHECK_EQ(rl_gtia_read(&gtia, 13, RL_GTIA_TRIG0, 0) & 1, 0);
    rl_gtia_write(&gtia, 14, RL_GTIA_GRACTL, 0);
    CHECK_EQ(rl_gtia_read(&gtia, 15, RL_GTIA_TRIG0, 0) & 1, 1);
}
