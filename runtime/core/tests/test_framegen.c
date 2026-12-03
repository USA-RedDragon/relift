/**
 * @file test_framegen.c
 * @brief Frame generation's timing (framegen.h): frames per set, the lead, due times on the game's timeline, the
 * smoothed frame time. The GPU side is in test_upscale_images.c.
 */
#include "runner.h"
#include "framegen.h"

#define MS 1000000ll

TEST(framegen_shows_the_fixed_counts_and_none_off)
{
    CHECK_EQ(rl_fg_shown(RL_FG_OFF, 16 * MS, 0), 1u);
    for (uint32_t c = 2; c < RL_FG_CHOICES; c++)
        CHECK_EQ(rl_fg_shown(c, 16 * MS, 8 * MS), c);
    CHECK_EQ(rl_fg_shown(99, 16 * MS, 0), 1u);
}

TEST(framegen_auto_fills_the_refreshes_a_game_frame_spans)
{
    int64_t hz60 = 16666667, hz120 = 8333333, hz144 = 6944444;
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, hz60, hz60), 1u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, hz60, hz120), 2u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, hz60, 4166667), 4u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, hz60, hz144), 2u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, 22222222, hz60), 1u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, 33333333, hz60), 2u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, hz60, 0), 1u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, 100 * MS, 1 * MS), 8u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, 0, hz120), 1u);
}

TEST(framegen_sets_go_on_the_game_timeline_one_lead_late)
{
    int64_t due[8];
    int64_t frame = 16 * MS;
    CHECK_EQ(rl_fg_lead(frame, 1), 0);
    CHECK_EQ(rl_fg_lead(frame, 2), 8 * MS);
    CHECK_EQ(rl_fg_lead(frame, 4), 12 * MS);
    rl_fg_dues(100 * MS, 116 * MS, rl_fg_lead(frame, 2), 2, due);
    /* The made frame half way, the game's at its own time, both a lead later: the first is due when the game frame came. */
    CHECK_EQ(due[0], 116 * MS);
    CHECK_EQ(due[1], 124 * MS);
    rl_fg_dues(100 * MS, 116 * MS, rl_fg_lead(frame, 4), 4, due);
    CHECK_EQ(due[0], 116 * MS);
    CHECK_EQ(due[1], 120 * MS);
    CHECK_EQ(due[2], 124 * MS);
    CHECK_EQ(due[3], 128 * MS);
    /* A late game frame (20 ms after the one before) moves on its own timeline: its frames stay 5 ms apart. */
    rl_fg_dues(100 * MS, 120 * MS, rl_fg_lead(frame, 4), 4, due);
    CHECK_EQ(due[1] - due[0], 5 * MS);
    CHECK(due[0] >= 117 * MS);
}

TEST(framegen_smooths_the_frame_time)
{
    CHECK_EQ(rl_fg_smooth(0, 16 * MS), 16 * MS);
    CHECK_EQ(rl_fg_smooth(16 * MS, 24 * MS), 17 * MS);
    CHECK_EQ(rl_fg_smooth(16 * MS, 1 * MS), 16 * MS - 14 * MS / 8);
    CHECK_EQ(rl_fg_smooth(16 * MS, 900 * MS), 16 * MS + 84 * MS / 8);
}
