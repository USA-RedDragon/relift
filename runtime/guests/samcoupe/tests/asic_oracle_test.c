/**
 * @file asic_oracle_test.c
 * @brief The ASIC against SimCoupe (GPL-2.0, commit 1f966036, run as an
 * oracle with the dump-only patch in check/oracle/simcoupe/patches): each
 * case replays a synthetic program's OUTs and memory writes at their
 * T-states and checks the memory and I/O wait states SimCoupe gave at
 * sampled T-states, the values of its status, HPEN, LPEN and keyboard
 * port reads, and its beeper edges. The values in asic_oracle_cases.h are SimCoupe's
 * (gen-cases.py).
 */
#include <stdio.h>

#include "asic_oracle_cases.h"
#include "runner.h"
#include "sam.h"

static const rl_sam_oracle_case *cur;
static unsigned beep_i, beep_bad;

static void on_beep(void *user, uint64_t cycle, int level)
{
    (void)user;
    if (beep_i >= cur->n_beeps)
        return;
    if (cycle != cur->beeps[beep_i].t || level != cur->beeps[beep_i].value)
        beep_bad++;
    beep_i++;
}

static void run_case(const rl_sam_oracle_case *c)
{
    rl_sam m;
    CHECK(rl_sam_init(&m, NULL, 0, 0x80000, 0));
    cur = c;
    beep_i = beep_bad = 0;
    rl_sam_set_beeper(&m, on_beep, NULL);
    unsigned o = 0, in = 0, w = 0, bad_wait = 0, bad_in = 0;
    bool filled = false;
    for (;;) {
        uint32_t to = o < c->n_outs ? c->outs[o].t : UINT32_MAX;
        uint32_t ti = in < c->n_ins ? c->ins[in].t : UINT32_MAX;
        uint32_t tw = w < c->n_waits ? c->waits[w].t : UINT32_MAX;
        uint32_t tf = filled ? UINT32_MAX : c->fill_t;
        uint32_t t = to < ti ? to : ti;
        t = tw < t ? tw : t;
        t = tf < t ? tf : t;
        if (t == UINT32_MAX)
            break;
        if (t == tf) {
            for (unsigned f = 0; f < c->n_fills; f++)
                for (uint32_t a = c->fills[f].from; a < c->fills[f].to; a++)
                    rl_sam_write(&m, (uint16_t)a, (uint8_t)(c->fills[f].k ^ (a & 0xFFu) ^ (a >> 8)), t);
            filled = true;
        } else if (t == to) {
            rl_sam_out(&m, c->outs[o].port, c->outs[o].value, t);
            o++;
        } else if (t == tw) {
            const rl_sam_oracle_wait *x = &c->waits[w++];
            unsigned got = x->section == 0xFF ? rl_sam_io_wait(&m, 0x00F8, t)
                                              : rl_sam_mem_wait(&m, (uint16_t)(x->section << 14), t);
            if (got != x->wait) {
                if (!bad_wait)
                    fprintf(stderr, "asic case %s: wait at %u section %u: %u want %u\n", c->name, t, x->section, got,
                            x->wait);
                bad_wait++;
            }
        } else {
            uint8_t got = rl_sam_in(&m, c->ins[in].port, t);
            if (got != c->ins[in].value) {
                if (!bad_in)
                    fprintf(stderr, "asic case %s: in %04x at %u: %02x want %02x\n", c->name, c->ins[in].port, t, got,
                            c->ins[in].value);
                bad_in++;
            }
            in++;
        }
    }
    CHECK_EQ(beep_i, c->n_beeps);
    CHECK_EQ(beep_bad, 0u);
    CHECK_EQ(bad_wait, 0u);
    CHECK_EQ(bad_in, 0u);
    rl_sam_free(&m);
}

TEST(asic_oracle_simcoupe)
{
    for (size_t i = 0; i < sizeof sam_oracle_cases / sizeof sam_oracle_cases[0]; i++)
        run_case(&sam_oracle_cases[i]);
}
