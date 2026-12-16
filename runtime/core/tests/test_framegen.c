/**
 * @file test_framegen.c
 * @brief Frame generation's timing (framegen.h): frames per set, the lead, due times on the game's timeline, the
 * smoothed frame time. The GPU side is in test_upscale_images.c.
 */
#include "runner.h"
#include "framegen.h"

#include <stdlib.h>

#define MS 1000000ll

TEST(framegen_vendor_requires_a_contiguous_pair_and_the_same_motion_source)
{
    rl_fg_history h = { 0 };
    CHECK(rl_fg_vendor_seed(&h, 4, 5, false));
    CHECK(!rl_fg_vendor_seed(&h, 5, 6, false));
    CHECK(rl_fg_vendor_seed(&h, 6, 7, true));
    CHECK(rl_fg_vendor_seed(&h, 8, 9, true));
    rl_fg_history_skip(&h, RL_FG_HITCH);
    CHECK(rl_fg_vendor_seed(&h, 9, 10, true));
}

TEST(framegen_history_accounts_for_breaks_not_each_skipped_frame)
{
    rl_fg_history h = { 0 };
    CHECK_EQ(rl_fg_history_begin(&h, 1, true), RL_FG_START);
    rl_fg_history_end(&h, 2, true);
    CHECK_EQ(rl_fg_history_begin(&h, 2, true), RL_FG_CONTINUE);
    rl_fg_history_end(&h, 3, true);
    rl_fg_history_skip(&h, RL_FG_HITCH);
    rl_fg_history_skip(&h, RL_FG_HITCH);
    CHECK_EQ(rl_fg_history_begin(&h, 5, true), RL_FG_HITCH);
    rl_fg_history_end(&h, 6, true);
    CHECK_EQ(rl_fg_history_begin(&h, 6, false), RL_FG_SOURCE);
    rl_fg_history_end(&h, 7, false);
    CHECK_EQ(rl_fg_history_begin(&h, 9, false), RL_FG_MISSED);
    CHECK_EQ(h.breaks[RL_FG_HITCH], 1u);
    CHECK_EQ(h.breaks[RL_FG_SOURCE], 1u);
    CHECK_EQ(h.breaks[RL_FG_MISSED], 1u);
}

TEST(framegen_fsr3_paces_pairs_from_interpolation_completions)
{
    rl_fg_pacer p = { 0 };
    int64_t now = 1000 * MS;
    /* A fresh epoch has no interval. Wait for ten deltas before pacing. */
    CHECK_EQ(rl_fg_interval(&p, now), 0);
    for (int i = 1; i < 10; i++)
        CHECK_EQ(rl_fg_interval(&p, now += 20 * MS), 0);
    CHECK_EQ(rl_fg_interval(&p, now += 20 * MS), 9900000);
    /* Replace the entire history: mean 20 ms, population deviation 4 ms. */
    for (int i = 0; i < 9; i++)
        rl_fg_interval(&p, now += i % 2 ? 24 * MS : 16 * MS);
    CHECK_EQ(rl_fg_interval(&p, now += 24 * MS), 9500000);
    CHECK_EQ(rl_fg_interval(&p, now += 101 * MS), 0);
    CHECK_EQ(rl_fg_interval(&p, now += 20 * MS), 0);
}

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

TEST(framegen_vblank_or_variable_refresh)
{
    const int64_t mhz[] = { 164960, 144000, 120000, 60000 };
    for (int i = 0; i < 4; i++) {
        int64_t refresh = 1000000000000ll / mhz[i];
        for (int fps = 30; fps <= 45; fps += 15) {
            int64_t frame = 1000000000ll / fps;
            for (uint32_t shown = 1; shown <= 2; shown++) {
                CHECK_EQ(rl_fg_display_period(frame, refresh, shown, true), 0);
                int64_t period = rl_fg_display_period(frame, refresh, shown, false);
                CHECK_EQ(period % refresh, 0);
                if (shown == 1) {
                    CHECK(period >= frame - 10);
                    continue;
                }
                CHECK_EQ(period, refresh);
                int64_t next = 0, last = 0, due[8];
                float phase[8];
                for (int k = 1; k <= 600; k++) {
                    uint32_t n = rl_fg_grid(&next, k * frame, frame, period, due, phase);
                    for (uint32_t m = 0; m < n; m++) {
                        CHECK_EQ(due[m], last + refresh);
                        int64_t error = due[m] - (k - 1) * frame - (int64_t)(phase[m] * (float)frame);
                        CHECK(error >= -5 && error <= 5);
                        last = due[m];
                    }
                }
                CHECK_EQ(last / refresh, 600 * frame / refresh);
            }
        }
        CHECK(!rl_fg_tracks_ready(refresh * 3, refresh * 3, refresh));
        CHECK(!rl_fg_tracks_ready(refresh * 3 / 2, refresh * 2, refresh));
        CHECK(rl_fg_tracks_ready(refresh * 3 / 2, refresh * 3 / 2, refresh));
    }
}

TEST(framegen_fixed_display_has_one_interval_across_game_frame_boundaries)
{
    const int64_t mhz[] = { 164960, 144000, 120000, 60000 };
    const int64_t frames[] = { 33333333, 22222222 };
    /* Off uses the fastest divisor the source can supply. With 2x, choose the closest display rate. */
    const int ticks[4][2][2] = { { { 6, 3 }, { 4, 2 } }, { { 5, 2 }, { 4, 2 } },
                                 { { 4, 2 }, { 3, 2 } }, { { 2, 1 }, { 2, 1 } } };
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 2; j++)
            for (int fg = 0; fg < 2; fg++) {
                int64_t refresh = 1000000000000ll / mhz[i], frame = frames[j];
                int64_t period = rl_fg_period(frame, refresh, fg ? 2 : 1);
                CHECK_EQ(period, refresh * ticks[i][j][fg]);
                int64_t next = 0, last = 0;
                for (int k = 1; k <= 300; k++) {
                    int64_t due[8];
                    float phase[8];
                    uint32_t n = rl_fg_grid(&next, frame * k, frame, period, due, phase);
                    CHECK(n <= (fg ? 3u : 1u));
                    for (uint32_t m = 0; m < n; m++) {
                        if (last)
                            CHECK_EQ(due[m] - last, period);
                        CHECK(phase[m] > 0 && phase[m] <= 1);
                        last = due[m];
                    }
                }
                CHECK(last > frame * 300 - period);
            }
    CHECK_EQ(rl_fg_period(33333333, 0, 2), 0);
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

TEST(framegen_makes_one_frame_per_game_frame_with_no_other_interpolator_left)
{
    /* FidelityFX Frame Interpolation makes the frame half-way only; RELIFT_FG_LEGACY no longer picks another. */
    setenv("RELIFT_FG_LEGACY", "1", 1);
    CHECK_EQ(rl_fg_most(), 2u);
    unsetenv("RELIFT_FG_LEGACY");
    CHECK_EQ(rl_fg_most(), 2u);
}
