/**
 * @file saa_oracle_test.c
 * @brief The SAA1099 against SAASound's output (BSD-3-Clause, stripwax
 * commit 3d923220, run unmodified by check/oracle/saa1099/saasound-step at
 * 8 MHz, one sample per 256 clocks): each case replays the oracle script's
 * register writes before their sample and hashes every sample's left and
 * right sums on SAASound's raw scale (relift's output divided by
 * RL_SAA1099_OUT_SCALE). The hashes in saa_oracle_cases.h are SAASound's
 * (gen-cases.py).
 */
#include <stdio.h>

#include "runner.h"
#include "saa1099.h"
#include "saa_oracle_cases.h"

static uint64_t fnv(uint64_t h, uint8_t b)
{
    return (h ^ b) * 0x100000001B3u;
}

static void run_case(const rl_saa_oracle_case *c)
{
    rl_saa1099 s;
    rl_saa1099_reset(&s);
    uint64_t h = 0xCBF29CE484222325u;
    unsigned op = 0, bad = 0;
    for (uint32_t t = 0; t < c->samples; t++) {
        for (; op < c->n_ops && c->ops[op].at <= t; op++) {
            if (c->ops[op].address)
                rl_saa1099_control_w(&s, c->ops[op].value);
            else
                rl_saa1099_data_w(&s, c->ops[op].value);
        }
        int16_t lr[2];
        rl_saa1099_generate(&s, lr, 1);
        for (int k = 0; k < 2; k++) {
            unsigned v = (unsigned)(uint16_t)lr[k];
            if (v % RL_SAA1099_OUT_SCALE)
                bad++;
            v /= RL_SAA1099_OUT_SCALE;
            h = fnv(fnv(h, (uint8_t)v), (uint8_t)(v >> 8));
        }
    }
    if (h != c->hash)
        fprintf(stderr, "saa oracle case %s: hash %016llx want %016llx\n", c->name, (unsigned long long)h,
                (unsigned long long)c->hash);
    CHECK_EQ(bad, 0u);
    CHECK_EQ(h, c->hash);
}

TEST(saa_oracle_saasound)
{
    for (size_t i = 0; i < sizeof saa_oracle_cases / sizeof saa_oracle_cases[0]; i++)
        run_case(&saa_oracle_cases[i]);
}
