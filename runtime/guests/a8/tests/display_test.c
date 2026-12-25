/**
 * @file display_test.c
 * @brief A frame of a synthetic display list drawn through the machine:
 * ANTIC fetches the list, the screen and the character set through the
 * memory map (on the 130XE from the bank only ANTIC sees), GTIA colors the
 * frame, and the VBI NMI arrives.
 */
#include "machine.h"
#include "runner.h"

static rl_a8_machine m;

#define FRAME (262u * 114u)

static void boot(rl_a8_model model)
{
    rl_a8_config cfg = { model, RL_ATARI_NTSC, 0, false, false, NULL, 0, NULL, NULL, NULL, NULL };
    CHECK(rl_a8_power_on(&m, &cfg));
}

static void display_list(uint8_t *mem_dl, uint16_t dl, uint16_t screen)
{
    unsigned i = 0;
    mem_dl[i++] = 0x70;
    mem_dl[i++] = 0x70;
    mem_dl[i++] = 0x70;
    mem_dl[i++] = 0x42;
    mem_dl[i++] = (uint8_t)screen;
    mem_dl[i++] = (uint8_t)(screen >> 8);
    for (unsigned r = 0; r < 23; r++)
        mem_dl[i++] = 0x02;
    mem_dl[i++] = 0x41;
    mem_dl[i++] = (uint8_t)dl;
    mem_dl[i++] = (uint8_t)(dl >> 8);
}

static void start(uint8_t chbase)
{
    rl_a8_write(&m, 0xD402, 0x00, 1);
    rl_a8_write(&m, 0xD403, 0x20, 2);
    rl_a8_write(&m, 0xD409, chbase, 3);
    rl_a8_write(&m, 0xD018, 0x94, 4);
    rl_a8_write(&m, 0xD017, 0x0E, 5);
    rl_a8_write(&m, 0xD01A, 0x00, 6);
    rl_a8_write(&m, 0xD40E, 0x40, 7);
    rl_a8_write(&m, 0xD400, 0x22, 8);
}

static unsigned count(unsigned row, uint8_t code)
{
    unsigned n = 0;
    for (unsigned x = 0; x < RL_GTIA_WIDTH; x++)
        n += m.gtia.done[row][x] == code;
    return n;
}

TEST(display_mode_2_frame_through_the_memory_map)
{
    boot(RL_A8_800XL);
    display_list(&m.ram[0x2000], 0x2000, 0x3000);
    for (unsigned i = 0; i < 40 * 24; i++)
        m.ram[0x3000 + i] = 0x01;
    for (unsigned r = 0; r < 8; r++)
        m.ram[0x4000 + 8 + r] = 0xFF;
    start(0x40);
    rl_a8_run_to(&m, 3u * FRAME);
    CHECK_EQ(count(40, 0x9E), 320u);
    CHECK_EQ(count(20, 0x9E), 0u);
    CHECK(rl_a8_take_nmi(&m, 3u * FRAME));
}

TEST(display_130xe_antic_bank_shows_what_the_cpu_does_not_see)
{
    boot(RL_A8_130XE);
    display_list(&m.ram[0x2000], 0x2000, 0x3000);
    for (unsigned i = 0; i < 40 * 24; i++)
        m.ram[0x3000 + i] = 0x01;
    for (unsigned r = 0; r < 8; r++)
        m.xram[1 * 0x4000 + 8 + r] = 0xFF;
    rl_a8_write(&m, 0xD303, 0x30, 0);
    rl_a8_write(&m, 0xD301, 0xFF, 0);
    rl_a8_write(&m, 0xD303, 0x34, 0);
    rl_a8_write(&m, 0xD301, 0xD5, 0);
    CHECK_EQ(rl_a8_read(&m, 0x4008, 0), 0x00);
    start(0x40);
    rl_a8_run_to(&m, 3u * FRAME);
    CHECK_EQ(count(40, 0x9E), 320u);
}
