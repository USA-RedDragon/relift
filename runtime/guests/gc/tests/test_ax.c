/**
 * @file test_ax.c
 * @brief Command lists on the AX DSP task mailbox.
 */
#include "runner.h"
#include "gc_int.h"

#include <string.h>

#define DSP 0xcc005000u

static void send(rl_gc *m, uint32_t list, unsigned words)
{
    rl_gc_write(m, DSP, 4, 0xbabe0000 | words);
    rl_gc_write(m, DSP, 4, list);
}

TEST(gc_ax_plays_a_looping_pcm_voice_and_yields_to_the_cpu)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    m->dsp_hash = 0x3ad3b7ac;
    rl_gc_write(m, DSP + 10, 2, 0x100);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, 0x40);
    const uint8_t commands[] = {0,0, 0,0, 2,0, 0,2, 0,0, 3,0, 0,3, 0,14, 0,0, 4,0, 0,0, 8,0, 0,15};
    memcpy(m->mem1 + 0x100, commands, sizeof commands);
    uint8_t *pb = m->mem1 + 0x300;
    pb[9] = 2; /* no SRC */
    pb[13] = 3;
    pb[15] = 1;
    pb[18] = 0x80;
    pb[22] = 0x40;
    pb[100] = 0x40;
    pb[111] = 1;
    pb[113] = 10;
    pb[121] = 1; /* inclusive end at sample 1 */
    pb[158] = 8;
    m->aram[0] = 0x40;
    m->aram[2] = 0xc0;
    send(m, 0x100, 13);
    const uint8_t expect[] = {0x10,0, 0x20,0, 0xf0,0, 0xe0,0};
    CHECK_EQ(memcmp(m->mem1 + 0x800, expect, sizeof expect), 0);
    CHECK_EQ(memcmp(m->mem1 + 0x800 + 632, expect, sizeof expect), 0);
    CHECK_EQ(pb[125], 0);
    CHECK_EQ(pb[82], 0xe0); /* last mixed left sample for depopping */
    rl_gc_set_now(m, 209);
    CHECK(rl_gc_external(m));
    CHECK_EQ(rl_gc_read(m, DSP + 4, 2), 0xdcd1);
    CHECK_EQ(rl_gc_read(m, DSP + 6, 2), 2);
    rl_gc_write(m, DSP + 10, 2, 0x180);
    rl_gc_write(m, DSP, 4, 0xcdd10003);
    CHECK(!rl_gc_external(m));
    send(m, 0x100, 13);
    rl_gc_set_now(m, 418);
    CHECK(rl_gc_external(m));
    rl_gc_destroy(m);
}

TEST(gc_ax_updates_mixer_words_each_millisecond_and_runs_the_lowpass)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    m->dsp_hash = 0xe2136399;
    const uint8_t list[] = {0,2, 0,0, 3,0, 0,3, 0,15};
    memcpy(m->mem1 + 0x100, list, sizeof list);
    uint8_t *p = m->mem1 + 0x300;
    p[9] = 2;
    p[13] = 0x13; /* main stereo and AUXA L */
    p[15] = 1;
    p[18] = 0x80;
    p[22] = 0x40;
    p[26] = 0x80;
    p[71] = 1;
    p[80] = 4; /* one update at ms 1, address 0x400 */
    p[100] = 0x40;
    p[111] = 1;
    p[113] = 10;
    p[158] = 8;
    p[187] = 1;
    p[190] = p[192] = 0x40; /* y = x/2 + last/2 */
    m->mem1[0x401] = 9;
    m->mem1[0x402] = 0x20;
    m->aram[0] = 0x40;
    send(m, 0x100, sizeof list / 2);
    CHECK_EQ(m->ax_bus[0][0], 4096);
    CHECK_EQ(m->ax_bus[0][1], 6144);
    CHECK_EQ(m->ax_bus[3][0], 4096);
    CHECK_EQ(m->ax_bus[0][31], 8191);
    CHECK_EQ(m->ax_bus[0][32], 2047);
    CHECK_EQ(p[18], 0x20);
    rl_gc_destroy(m);
}

TEST(gc_ax_more_replaces_the_list_but_keeps_the_buses)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    const uint8_t first[] = {0,7, 0,0, 8,0, 0,13, 0,0, 2,0, 0,4};
    const uint8_t second[] = {0,9, 0,0, 16,0, 0,15};
    memcpy(m->mem1 + 0x100, first, sizeof first);
    memcpy(m->mem1 + 0x200, second, sizeof second);
    m->mem1[0x803] = 11;
    m->mem1[0x1003] = 7;
    m->mem1[0x1283] = 9;
    m->ax_bus[2][0] = 10;
    CHECK(rl_gc_ax_list(m, 0x100, 7));
    CHECK_EQ(m->ax_bus[0][0], 18);
    CHECK_EQ(m->ax_bus[1][0], 20);
    CHECK_EQ(m->ax_bus[2][0], 0);
    CHECK(!rl_gc_ax_list(m, 0x100, 6));
    memcpy(m->mem1 + 0x200, first + 6, 8);
    CHECK(!rl_gc_ax_list(m, 0x200, 4)); /* circular MORE */
    rl_gc_destroy(m);
}

TEST(gc_ax_split_sends_read_back_after_both_uploads)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    const uint8_t list[] = {0,19, 0,0, 8,0, 0,0, 16,0, 0,0, 8,0, 0,0, 10,128,
                            0,0, 13,0, 0,0, 16,0, 0,15};
    memcpy(m->mem1 + 0x100, list, sizeof list);
    for (unsigned i = 0; i < 9; i++)
        m->ax_bus[i][159] = (int)i + 1;
    CHECK(rl_gc_ax_list(m, 0x100, 14));
    CHECK_EQ(m->ax_bus[0][159], 5);
    CHECK_EQ(m->ax_bus[1][159], 7);
    CHECK_EQ(m->ax_bus[6][159], 13);
    CHECK_EQ(m->ax_bus[7][159], 17);
    rl_gc_destroy(m);
}
