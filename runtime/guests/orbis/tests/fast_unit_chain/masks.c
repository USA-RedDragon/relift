/** @file masks.c
 * @brief Exercise the collector directly, independently of pairing and catalog rejection. */
#include "../../fast_unit_run_internal.h"
#include "runner.h"
#include <stdio.h>
#include <string.h>

TEST(orbis_fast_unit_tail_masks)
{
    const rl_fast_unit_group group = { .declared = { 3, 1 }, .reserved = { 3, 1 }, .primitives = 1,
                                       .indices = { 0, 1, 2 } };
    uint32_t scratch[7696] = {
        [6] = 3, [8] = 1, [16] = 1, 1 << 10 | 2 << 20, [656] = 15, [661] = 15, [666] = 15,
    };
    uint32_t position[12], param[24];
    for (unsigned n = 1; n <= 2; ++n) {
        rl_fast_candidate c = { .link_key = { 2, 0, n, n == 1 ? 1 : 17 } };
        for (unsigned vertex = 0; vertex < 3; ++vertex)
            scratch[16 + 640 * (2 + n) + 5 * vertex] = 1;
        CHECK(!rl_fast_unit_scratch(&group, &c, param, scratch, position));
        uint32_t *packed[] = { &c.link_key[3], &c.link_key[4], &c.link_extension[0], &c.link_extension[1] };
        for (unsigned i = n; i < 32; ++i) {
            uint32_t bit = 1u << (4 * (i % 8));
            *packed[i / 8] ^= bit;
            const char *why = rl_fast_unit_scratch(&group, &c, param, scratch, position);
            *packed[i / 8] ^= bit;
            CHECK(why && !strcmp(why, "FAST unit parameter mask"));
        }
        fprintf(stderr, "CHAIN MASK %u trailing writes refused\n", n);
    }
}
