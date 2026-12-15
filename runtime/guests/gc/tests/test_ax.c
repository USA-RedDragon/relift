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
