/**
 * @file test_gpustate.c
 * @brief Generation stamps: a store of changed bytes stamps anew, the same bytes keep the stamp, and a cleared or
 * copied shadow never matches a value made from other bytes.
 */
#include "gpustate.h"
#include "runner.h"

TEST(gpustate_same_bytes_keep_the_stamp_changed_bytes_take_a_new_one)
{
    rl_gen_clock clock = { 0 };
    uint8_t shadow[8] = { 0 }, a[8] = { 1, 2, 3, 4, 5, 6, 7, 8 }, b[8] = { 1, 2, 3, 4, 5, 6, 7, 9 };
    rl_gen gen = 0;
    CHECK(rl_gen_store(&clock, &gen, shadow, a, sizeof a));
    rl_gen first = gen;
    CHECK(first != 0);
    CHECK(!rl_gen_store(&clock, &gen, shadow, a, sizeof a));
    CHECK_EQ(gen, first);
    CHECK(rl_gen_store(&clock, &gen, shadow, b, sizeof b));
    CHECK(gen != first);
    CHECK(!memcmp(shadow, b, sizeof b));
}

TEST(gpustate_first_store_of_zero_bytes_still_stamps)
{
    rl_gen_clock clock = { 0 };
    uint8_t shadow[4] = { 0 }, z[4] = { 0 };
    rl_gen gen = 0;
    CHECK(rl_gen_store(&clock, &gen, shadow, z, sizeof z));
    CHECK(gen != 0);
}

TEST(gpustate_memo_misses_after_a_clear_or_another_shadow)
{
    rl_gen_clock clock = { 0 };
    uint8_t s1[4] = { 0 }, s2[4] = { 0 }, a[4] = { 1, 0, 0, 0 }, b[4] = { 2, 0, 0, 0 };
    rl_gen g1 = 0, g2 = 0;
    rl_gen_store(&clock, &g1, s1, a, sizeof a);
    rl_gen_memo m = { 0 };
    CHECK(!rl_gen_memo_hit(&m, g1));
    rl_gen_memo_set(&m, g1);
    CHECK(rl_gen_memo_hit(&m, g1));
    /* a cleared shadow has no stamp: nothing hits */
    CHECK(!rl_gen_memo_hit(&m, 0));
    /* the cleared shadow stores again: a new stamp, never the old one */
    rl_gen g1b = 0;
    rl_gen_store(&clock, &g1b, s1, b, sizeof b);
    CHECK(!rl_gen_memo_hit(&m, g1b));
    /* another shadow's stamps never equal this one's */
    rl_gen_store(&clock, &g2, s2, a, sizeof a);
    CHECK(g2 != g1 && g2 != g1b);
}
