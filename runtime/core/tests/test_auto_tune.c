/**
 * @file test_auto_tune.c
 * @brief The auto render resolution's verdicts on windows of play.
 */
#include "runner.h"

#include <relift/auto_tune.h>
#include <relift/settings.h>

static bool g_early;

/** @brief Feeds one verdict's worth of windows; g_early is set if any but the last answered. */
static rl_auto_verdict feed(rl_auto_tune *t, float gpu, float fps, bool lighter, bool heavier)
{
    rl_auto_verdict v = RL_AUTO_WAIT;
    for (int i = 0; i < RL_AUTO_WINDOWS; i++) {
        v = rl_auto_tune_step(t, gpu, 200.0f, fps, 60.0f, lighter, heavier);
        if (i + 1 < RL_AUTO_WINDOWS && v != RL_AUTO_WAIT)
            g_early = true;
    }
    return v;
}

TEST(auto_tune_lowers_when_frames_are_missed_and_the_gpu_is_busy)
{
    rl_auto_tune t = { 0 };
    CHECK_EQ(feed(&t, 20.0f, 45.0f, true, true), RL_AUTO_LIGHTER);
    CHECK(!g_early);
    CHECK(t.went_down && t.steps == 1);
    CHECK_EQ(feed(&t, 20.0f, 45.0f, true, true), RL_AUTO_LIGHTER);
    CHECK_EQ(feed(&t, 20.0f, 45.0f, true, true), RL_AUTO_KEEP);
    CHECK(t.done);
    CHECK_EQ(rl_auto_tune_step(&t, 20.0f, 200.0f, 45.0f, 60.0f, true, true), RL_AUTO_WAIT);
}

TEST(auto_tune_keeps_a_pc_that_holds_its_cap_however_busy)
{
    rl_auto_tune t = { 0 };
    CHECK_EQ(feed(&t, 16.0f, 60.0f, true, true), RL_AUTO_KEEP);
}

TEST(auto_tune_leaves_a_cpu_bound_pc_alone)
{
    rl_auto_tune t = { 0 };
    CHECK_EQ(feed(&t, 8.0f, 40.0f, true, true), RL_AUTO_CPU_BOUND);
    CHECK(t.done && t.steps == 0);
}

TEST(auto_tune_raises_with_room_to_spare_and_never_after_a_step_down)
{
    rl_auto_tune t = { 0 };
    CHECK_EQ(feed(&t, 6.0f, 60.0f, true, true), RL_AUTO_HEAVIER);
    rl_auto_tune d = { 0 };
    CHECK_EQ(feed(&d, 20.0f, 45.0f, true, true), RL_AUTO_LIGHTER);
    CHECK_EQ(feed(&d, 6.0f, 60.0f, true, true), RL_AUTO_KEEP);
    rl_auto_tune c = { 0 };
    CHECK_EQ(feed(&c, 6.0f, 60.0f, true, false), RL_AUTO_KEEP);
}

TEST(auto_tune_counts_only_windows_of_play)
{
    rl_auto_tune t = { 0 };
    for (int i = 0; i < 40; i++)
        CHECK_EQ(rl_auto_tune_step(&t, 20.0f, 20.0f, 45.0f, 60.0f, true, true), RL_AUTO_WAIT);
    CHECK_EQ(t.n, 0);
    float v[5] = { 5, 1, 4, 2, 3 };
    CHECK(rl_auto_middle(v, 5) == 3.0f);
    float w[4] = { 4, 1, 3, 2 };
    CHECK(rl_auto_middle(w, 4) == 2.5f);
}

static size_t sizes(rl_render_size *out, size_t max)
{
    (void)max;
    out[0] = (rl_render_size){ 1440, "1440", true };
    out[1] = (rl_render_size){ 1080, "1080", false };
    out[2] = (rl_render_size){ 720, "720", false };
    return 3;
}

TEST(auto_tune_window_moves_the_render_resolution_one_size)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_render_sizes_register(sizes);
    rl_auto_tune_reset();
    for (int i = 0; i < RL_AUTO_WINDOWS; i++)
        CHECK_EQ(rl_auto_tune_window(20.0f, 200.0f, 45.0f), RL_AUTO_WAIT);
    CHECK_EQ(rl_render_resolution_lines(), 0u);
    CHECK_EQ(rl_settings_set("video.auto_resolution", "true"), RL_SETTING_OK);
    rl_auto_verdict v = RL_AUTO_WAIT;
    for (int i = 0; i < RL_AUTO_WINDOWS; i++)
        v = rl_auto_tune_window(20.0f, 200.0f, 45.0f);
    CHECK_EQ(v, RL_AUTO_LIGHTER);
    CHECK_EQ(rl_render_resolution_lines(), 1080u);
    for (int i = 0; i < RL_AUTO_WINDOWS; i++)
        v = rl_auto_tune_window(20.0f, 200.0f, 45.0f);
    CHECK_EQ(rl_render_resolution_lines(), 720u);
    rl_render_sizes_register(NULL);
    rl_settings_reset();
}
