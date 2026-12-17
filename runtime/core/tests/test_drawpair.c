/**
 * @file test_drawpair.c
 * @brief Pairing draws across frames for per-object motion (relift/drawpair.h).
 */
#include "runner.h"

#include <relift/drawpair.h>

static const rl_drawkey STONE = { .vbuf = 0x1000, .ibuf = 0x2000, .program = 0xabc, .count = 300, .base_vertex = 0 };
static const rl_drawkey TREE = { .vbuf = 0x5000, .ibuf = 0x6000, .program = 0xdef, .count = 900, .base_vertex = 12 };

static void add(rl_drawpair *t, const rl_drawkey *k, float x, float y, float z)
{
    float p[3] = { x, y, z };
    rl_drawpair_add(t, k, p);
}

TEST(drawpair_the_same_draw_next_frame_pairs)
{
    rl_drawpair *t = rl_drawpair_new(2.0f);
    CHECK(t);
    rl_drawpair_begin(t);
    add(t, &TREE, 0, 0, 0);
    add(t, &STONE, 5, 0, 0);
    rl_drawpair_begin(t);
    add(t, &STONE, 5.3f, 0, 0); /* moved a little, drawn first now */
    add(t, &TREE, 0, 0, 0);
    uint32_t before[2];
    CHECK_EQ(rl_drawpair_pair(t, before), 2);
    CHECK_EQ(before[0], 1);
    CHECK_EQ(before[1], 0);
    rl_drawpair_free(t);
}

TEST(drawpair_two_copies_swapped_in_order_pair_by_place)
{
    /* Two stones 2.3 apart, drawn in the other order this frame: by draw order each would take the other's place. */
    rl_drawpair *t = rl_drawpair_new(2.0f);
    CHECK(t);
    rl_drawpair_begin(t);
    add(t, &STONE, 0, 0, 0);
    add(t, &STONE, 2.3f, 0, 0);
    rl_drawpair_begin(t);
    add(t, &STONE, 2.4f, 0, 0);
    add(t, &STONE, 0.1f, 0, 0);
    uint32_t before[2];
    CHECK_EQ(rl_drawpair_pair(t, before), 2);
    CHECK_EQ(before[0], 1);
    CHECK_EQ(before[1], 0);
    rl_drawpair_free(t);
}

TEST(drawpair_draw_order_wins_when_nearest_first_would_swap_movers)
{
    /* Two copies 0.6 apart both moving 0.35 right: the first's new place is nearest the second's old one, but draw
     * order (0.35 each) is as many pairs over a shorter total than nearest first. */
    rl_drawpair *t = rl_drawpair_new(2.0f);
    CHECK(t);
    rl_drawpair_begin(t);
    add(t, &STONE, 0, 0, 0);
    add(t, &STONE, 0.6f, 0, 0);
    rl_drawpair_begin(t);
    add(t, &STONE, 0.35f, 0, 0);
    add(t, &STONE, 0.95f, 0, 0);
    uint32_t before[2];
    CHECK_EQ(rl_drawpair_pair(t, before), 2);
    CHECK_EQ(before[0], 0);
    CHECK_EQ(before[1], 1);
    rl_drawpair_free(t);
}

TEST(drawpair_a_missing_previous_copy_falls_back)
{
    /* A row of stones 2.3 apart; the middle one was not drawn the frame before. It must not take a neighbour's place
     * (they are paired with themselves) and gets no pair: the camera's motion. */
    rl_drawpair *t = rl_drawpair_new(2.0f);
    CHECK(t);
    rl_drawpair_begin(t);
    add(t, &STONE, 0, 0, 0);
    add(t, &STONE, 4.6f, 0, 0);
    rl_drawpair_begin(t);
    add(t, &STONE, 0, 0, 0);
    add(t, &STONE, 2.3f, 0, 0);
    add(t, &STONE, 4.6f, 0, 0);
    add(t, &TREE, 9, 9, 9); /* a new model: nothing to pair with */
    uint32_t before[4];
    CHECK_EQ(rl_drawpair_pair(t, before), 2);
    CHECK_EQ(before[0], 0);
    CHECK_EQ(before[1], RL_DRAWPAIR_NONE);
    CHECK_EQ(before[2], 1);
    CHECK_EQ(before[3], RL_DRAWPAIR_NONE);
    rl_drawpair_free(t);
}

TEST(drawpair_a_copy_beyond_the_reach_is_not_paired)
{
    rl_drawpair *t = rl_drawpair_new(2.0f);
    CHECK(t);
    rl_drawpair_begin(t);
    add(t, &STONE, 0, 0, 0);
    rl_drawpair_begin(t);
    add(t, &STONE, 0, 3, 0);
    uint32_t before[1];
    CHECK_EQ(rl_drawpair_pair(t, before), 0);
    CHECK_EQ(before[0], RL_DRAWPAIR_NONE);
    /* The first frame has nothing before it. */
    rl_drawpair *u = rl_drawpair_new(2.0f);
    CHECK(u);
    rl_drawpair_begin(u);
    add(u, &STONE, 0, 0, 0);
    CHECK_EQ(rl_drawpair_pair(u, before), 0);
    CHECK_EQ(before[0], RL_DRAWPAIR_NONE);
    rl_drawpair_free(u);
    rl_drawpair_free(t);
}

TEST(drawpair_repeated_pair_append_and_frame_reuse_preserve_indices)
{
    rl_drawpair *t = rl_drawpair_new(2.0f);
    CHECK(t);
    rl_drawpair_begin(t);
    add(t, &TREE, 0, 0, 0);
    add(t, &STONE, 5, 0, 0);
    add(t, &STONE, 5, 0, 0);
    rl_drawpair_begin(t);
    add(t, &STONE, 5, 0, 0);
    add(t, &TREE, 0, 0, 0);
    uint32_t before[4];
    for (int repeat = 0; repeat < 3; repeat++) {
        CHECK_EQ(rl_drawpair_pair(t, before), 2);
        CHECK_EQ(before[0], 1);
        CHECK_EQ(before[1], 0);
    }
    CHECK_EQ(rl_drawpair_add(t, &STONE, (float[3]){ 5, 0, 0 }), 2);
    CHECK_EQ(rl_drawpair_pair(t, before), 3);
    CHECK_EQ(before[0], 1);
    CHECK_EQ(before[1], 0);
    CHECK_EQ(before[2], 2);
    for (int frame = 0; frame < 4; frame++) {
        rl_drawpair_begin(t);
        add(t, &TREE, 0, 0, 0);
        add(t, &STONE, 5, 0, 0);
        add(t, &STONE, 5, 0, 0);
        CHECK_EQ(rl_drawpair_pair(t, before), 3);
        CHECK_EQ(before[0], frame ? 0 : 1);
        CHECK_EQ(before[1], frame ? 1 : 0);
        CHECK_EQ(before[2], 2);
    }
    rl_drawpair_begin(t);
    CHECK_EQ(rl_drawpair_pair(t, before), 0);
    add(t, &TREE, 0, 0, 0);
    CHECK_EQ(rl_drawpair_pair(t, before), 1);
    CHECK_EQ(before[0], 0);
    rl_drawpair_free(t);
}

TEST(drawpair_many_copies_pair_by_draw_order_within_the_reach)
{
    rl_drawpair *t = rl_drawpair_new(1.0f);
    CHECK(t);
    rl_drawpair_begin(t);
    for (int i = 0; i < 100; i++)
        add(t, &STONE, (float)i, 0, 0);
    rl_drawpair_begin(t);
    for (int i = 0; i < 100; i++)
        add(t, &STONE, (float)i + (i == 50 ? 5.0f : 0.1f), 0, 0);
    uint32_t before[100];
    CHECK_EQ(rl_drawpair_pair(t, before), 99);
    CHECK_EQ(before[49], 49);
    CHECK_EQ(before[50], RL_DRAWPAIR_NONE);
    rl_drawpair_free(t);
}
