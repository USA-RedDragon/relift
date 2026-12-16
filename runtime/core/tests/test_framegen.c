/**
 * @file test_framegen.c
 * @brief Frame generation's timing (framegen.h): frames per set, the lead, due times on the game's timeline, the
 * smoothed frame time. The GPU side is in test_upscale_images.c.
 */
#include "runner.h"
#include "framegen.h"

#include <math.h>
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

TEST(framegen_dlss_takes_a_still_frame_as_a_field)
{
    /* DLSS gets zero motion for a still frame; FidelityFX and FSR 4 keep optical flow for it. */
    CHECK(rl_fg_still_is_field(RL_FG_METHOD_DLSSG));
    CHECK(!rl_fg_still_is_field(RL_FG_METHOD_AUTO));
    CHECK(!rl_fg_still_is_field(RL_FG_METHOD_FSR3));
    CHECK(!rl_fg_still_is_field(RL_FG_METHOD_FSR4));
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
                if (shown == 1)
                    continue;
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

TEST(framegen_off_never_drops_a_game_frame_on_a_fixed_display)
{
    const int64_t mhz[] = { 165000, 164960, 144000, 120000, 60000 };
    const int64_t rates[] = { 60, 30, 28 };
    for (int i = 0; i < 5; i++)
        for (int r = 0; r < 3; r++) {
            int64_t refresh = 1000000000000ll / mhz[i], frame = 1000000000ll / rates[r];
            int64_t period = rl_fg_display_period(frame, refresh, 1, false);
            CHECK_EQ(period % refresh, 0);
            /* A cadence longer than the game's frame would drop game frames. */
            CHECK(period <= frame + frame / 200);
            int64_t next = 0, shown = 0, game = 600;
            for (int k = 1; k <= game; k++) {
                int64_t due[8];
                float phase[8];
                if (!period)
                    shown++;
                else if (rl_fg_grid(&next, k * frame, frame, period, due, phase))
                    shown++;
            }
            CHECK_EQ(shown, game);
        }
}

TEST(framegen_fixed_display_has_one_interval_across_game_frame_boundaries)
{
    const int64_t mhz[] = { 164960, 144000, 120000, 60000 };
    const int64_t frames[] = { 33333333, 22222222 };
    /* Without interpolation keep exact divisors only. With 2x choose the closest display rate. */
    const int ticks[4][2][2] = { { { 0, 3 }, { 0, 2 } }, { { 0, 2 }, { 0, 2 } },
                                 { { 4, 2 }, { 0, 2 } }, { { 2, 1 }, { 0, 1 } } };
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 2; j++)
            for (int fg = 0; fg < 2; fg++) {
                int64_t refresh = 1000000000000ll / mhz[i], frame = frames[j];
                int64_t period = rl_fg_period(frame, refresh, fg ? 2 : 1);
                CHECK_EQ(period, refresh * ticks[i][j][fg]);
                if (!period)
                    continue;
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

/* A row major view-projection: projection (focal lengths, depth row a, b, w = view z) times a view that turns about
 * y by 30 degrees and moves. */
static void view_projection(float fx, float fy, float a, float b, float out[16])
{
    const float c = cosf(0.5235988f), s = sinf(0.5235988f);
    const float view[16] = { c, 0, s, 3, 0, 1, 0, -2, -s, 0, c, 7, 0, 0, 0, 1 };
    const float proj[16] = { fx, 0, 0, 0, 0, fy, 0, 0, 0, 0, a, b, 0, 0, 1, 0 };
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++) {
            out[r * 4 + k] = 0;
            for (int j = 0; j < 4; j++)
                out[r * 4 + k] += proj[r * 4 + j] * view[j * 4 + k];
        }
}

static bool near4(const float *a, const float *b, float tol)
{
    for (int i = 0; i < 16; i++)
        if (fabsf(a[i] - b[i]) > tol)
            return false;
    return true;
}

TEST(framegen_camera_takes_the_projection_out_of_a_view_projection)
{
    const float id[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    float vp[16];
    rl_fg_camera cam;
    /* Reversed infinite depth, 0 to 1, a pure rotation and move in the view. */
    view_projection(1.5f, 2.0f, 0.0f, 0.1f, vp);
    CHECK(rl_fg_camera_from(vp, id, false, &cam));
    const float want[16] = { 1.5f, 0, 0, 0, 0, 2.0f, 0, 0, 0, 0, 0, 0.1f, 0, 0, 1, 0 };
    CHECK(near4(cam.view_to_clip, want, 1e-5f));
    CHECK(near4(cam.clip_to_prev, id, 1e-6f));
    CHECK(near4(cam.prev_to_clip, id, 1e-6f));
    CHECK(fabsf(cam.near_plane - 0.1f) < 1e-5f);
    CHECK(cam.far_plane >= 1e6f);
    CHECK(fabsf(cam.fov_y - 2.0f * atanf(0.5f)) < 1e-5f);
    float prod[16] = { 0 };
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++)
            for (int j = 0; j < 4; j++)
                prod[r * 4 + k] += cam.view_to_clip[r * 4 + j] * cam.clip_to_view[j * 4 + k];
    CHECK(near4(prod, id, 1e-4f));
    /* A game whose clip depth runs from -1 to 1 (NVN's default): the depth row is read as 0 to 1. */
    const float n = 0.5f, f = 200.0f;
    view_projection(1.0f, 1.0f, (f + n) / (f - n), -2.0f * f * n / (f - n), vp);
    CHECK(rl_fg_camera_from(vp, id, true, &cam));
    CHECK(fabsf(cam.view_to_clip[10] - f / (f - n)) < 1e-4f);
    CHECK(fabsf(cam.view_to_clip[11] + f * n / (f - n)) < 1e-4f);
    CHECK(fabsf(cam.near_plane - n) < 1e-3f);
    CHECK(fabsf(cam.far_plane - f) < 0.1f);
    /* The reprojection of a clip space that is -1 to 1 deep is carried into the 0 to 1 one. */
    float re[16] = { 1, 0, 0, 0.1f, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    CHECK(rl_fg_camera_from(vp, re, true, &cam));
    float back[16] = { 0 };
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++)
            for (int j = 0; j < 4; j++)
                back[r * 4 + k] += cam.clip_to_prev[r * 4 + j] * cam.prev_to_clip[j * 4 + k];
    CHECK(near4(back, id, 1e-4f));
    CHECK(fabsf(cam.clip_to_prev[3] - 0.1f) < 1e-5f);
    /* Not a perspective, or a singular reprojection: no camera. */
    CHECK(!rl_fg_camera_from(id, id, false, &cam));
    const float zero[16] = { 0 };
    view_projection(1.5f, 2.0f, 0.0f, 0.1f, vp);
    CHECK(!rl_fg_camera_from(vp, zero, false, &cam));
}
