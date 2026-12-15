/**
 * @file test_audio.c
 * @brief DMA, timing and interrupts on the GameCube audio buses.
 */
#include "runner.h"
#include "gc.h"

#include <string.h>

#define DSP 0xcc005000u
#define CSR (DSP + 10)

TEST(gc_aram_transfers_both_ways_and_interrupts_after_the_last_line)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    uint8_t *ram = rl_gc_mem1(m);
    for (unsigned i = 0; i < 64; i++)
        ram[0x100 + i] = (uint8_t)(i + 1);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, 0x40);
    rl_gc_write(m, DSP + 0x20, 4, 0x8000011f);
    rl_gc_write(m, DSP + 0x24, 4, 0xfffe0);
    rl_gc_write(m, DSP + 0x28, 4, 65);
    CHECK_EQ(rl_gc_read(m, CSR, 2) & 0x200, 0x200);
    CHECK_EQ(rl_gc_read(m, DSP + 0x16, 2), 1);
    CHECK_EQ(rl_gc_read(m, DSP + 0x20, 4), 0x140);
    CHECK_EQ(rl_gc_read(m, DSP + 0x24, 4), 0x100020);
    CHECK_EQ(rl_gc_read(m, DSP + 0x28, 4), 0);
    rl_gc_set_now(m, 40);
    CHECK_EQ(rl_gc_read(m, CSR, 2) & 0x220, 0x200);
    rl_gc_set_now(m, 41);
    CHECK_EQ(rl_gc_read(m, CSR, 2) & 0x220, 0x20);
    CHECK(!rl_gc_external(m));
    rl_gc_write(m, CSR, 2, 0x40);
    CHECK(rl_gc_external(m));
    rl_gc_write(m, CSR, 2, 0x60);
    CHECK(!rl_gc_external(m));
    rl_gc_write(m, DSP + 0x22, 2, 0x200);
    rl_gc_write(m, DSP + 0x24, 4, 0xfffe0);
    rl_gc_write(m, DSP + 0x28, 2, 0x8000);
    rl_gc_write(m, DSP + 0x2a, 2, 64);
    rl_gc_set_now(m, 82);
    CHECK(rl_gc_external(m));
    CHECK_EQ(memcmp(ram + 0x100, ram + 0x200, 64), 0);
    CHECK_EQ(ram[0x240], 0);
    rl_gc_destroy(m);
}
