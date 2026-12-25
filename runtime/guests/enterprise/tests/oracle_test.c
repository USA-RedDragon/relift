/**
 * @file oracle_test.c
 * @brief Dave's sound generator and timer interrupts against ep128emu's
 * output (GPL-2.0, commit 9054a7bc, run unmodified by
 * check/oracle/ep128emu/dave-step): each case replays the oracle script's
 * port writes and reads at their T-states (an access at a tick's T-state
 * comes after that tick) and hashes every 16 T-state sound tick's left and
 * right levels, the IRQ line after that T-state's accesses, and the values
 * read.
 * The Nick cases replay a line parameter table and pattern through
 * rl_nick_line and hash every scanline; the first line of each VSYNC block,
 * which ep128emu draws in the border colour and relift blanks, is hashed
 * as the border colour (notes.tsv). The script's port writes come after
 * the first line, as in the oracle run. The hashes in oracle_cases.h are
 * ep128emu's (gen-cases.py).
 */
#include <stdio.h>
#include <string.h>

#include "ep.h"
#include "oracle_cases.h"
#include "runner.h"

static uint64_t fnv(uint64_t h, uint8_t b)
{
    return (h ^ b) * 0x100000001B3u;
}

static void run_case(const rl_ep_oracle_case *c)
{
    rl_ep m;
    CHECK(rl_ep_init(&m, RL_EP_128, NULL, 0, 0));
    uint64_t ticks = 0xCBF29CE484222325u, reads = ticks;
    unsigned n_reads = 0, op = 0;
    for (uint64_t t = RL_EP_TICK_T; t <= c->end; t += RL_EP_TICK_T) {
        unsigned l = 0, r = 0;
        for (int pass = 0; pass < 2; pass++) {
            if (pass) {
                rl_ep_catch_up(&m, t);
                rl_ep_levels(&m, &l, &r);
            }
            for (; op < c->n_ops && c->ops[op].t < t + (unsigned)pass; op++) {
                const rl_ep_oracle_op *o = &c->ops[op];
                if (o->read) {
                    reads = fnv(reads, rl_ep_in(&m, o->port, o->t));
                    n_reads++;
                } else {
                    rl_ep_out(&m, o->port, o->value, o->t);
                }
            }
        }
        ticks = fnv(fnv(fnv(ticks, (uint8_t)l), (uint8_t)r), rl_ep_int(&m, t));
    }
    if (ticks != c->ticks_hash || reads != c->reads_hash)
        fprintf(stderr, "oracle case %s: ticks %016llx want %016llx, reads %016llx want %016llx\n", c->name,
                (unsigned long long)ticks, (unsigned long long)c->ticks_hash, (unsigned long long)reads,
                (unsigned long long)c->reads_hash);
    CHECK_EQ(ticks, c->ticks_hash);
    CHECK_EQ(n_reads, c->n_reads);
    CHECK_EQ(reads, c->reads_hash);
    rl_ep_free(&m);
}

static void run_nick(const rl_ep_oracle_nick *c)
{
    rl_ep m;
    CHECK(rl_ep_init(&m, RL_EP_128, NULL, 0, 0));
    rl_nick_reset(&m.nick);
    uint8_t *v = m.ram + m.ram_size - 0x10000u;
    memcpy(v, c->lpt, sizeof c->lpt);
    uint32_t x = c->seed;
    for (unsigned i = 0; i < 0xB000u; i++) {
        x = (x * 1103515245u + 12345u) & 0x7FFFFFFFu;
        v[0x4000u + i] = (uint8_t)(x >> 16);
    }
    uint64_t h = 0xCBF29CE484222325u;
    unsigned skipped = 0;
    for (unsigned n = 0; n < c->lines; n++) {
        bool was_vsync = m.nick.vsync;
        rl_nick_line(&m.nick);
        if (n == 0)
            for (unsigned i = 0; i < c->n_writes; i++)
                rl_nick_write(&m.nick, c->writes[i][0] & 3u, c->writes[i][1]);
        const uint8_t *row = m.frame + (size_t)m.nick.render_line * RL_NICK_FRAME_W;
        bool first_vsync = n > 0 && m.nick.vsync && !was_vsync;
        skipped += first_vsync;
        for (unsigned i = 0; i < RL_NICK_FRAME_W; i++)
            h = fnv(h, first_vsync ? m.nick.border : row[i]);
    }
    if (h != c->lines_hash)
        fprintf(stderr, "oracle nick %s: %016llx want %016llx\n", c->name, (unsigned long long)h,
                (unsigned long long)c->lines_hash);
    CHECK_EQ(h, c->lines_hash);
    CHECK(skipped >= 1u);
    rl_ep_free(&m);
}

TEST(nick_matches_ep128emu)
{
    for (size_t i = 0; i < sizeof oracle_nick / sizeof oracle_nick[0]; i++)
        run_nick(&oracle_nick[i]);
}

TEST(dave_matches_ep128emu)
{
    for (size_t i = 0; i < sizeof oracle_cases / sizeof oracle_cases[0]; i++)
        run_case(&oracle_cases[i]);
}
