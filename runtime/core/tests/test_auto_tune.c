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

TEST(auto_tune_window_leaves_match_window_in_control)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_render_sizes_register(sizes);
    rl_auto_tune_reset();
    CHECK_EQ(rl_settings_set("video.render_resolution", "-1"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("video.auto_resolution", "true"), RL_SETTING_OK);
    rl_auto_verdict v = RL_AUTO_WAIT;
    for (int i = 0; i < RL_AUTO_WINDOWS; i++)
        v = rl_auto_tune_window(20.0f, 200.0f, 45.0f);
    CHECK_EQ(rl_setting_int("video.render_resolution"), RL_RENDER_MATCH_WINDOW);
    CHECK_EQ(v, RL_AUTO_WAIT);
    rl_render_sizes_register(NULL);
    rl_settings_reset();
}

static void interrupted(const char *key, const char *pause, const char *resume, bool report)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_render_sizes_register(sizes);
    rl_auto_tune_reset();
    CHECK_EQ(rl_settings_set("video.auto_resolution", "true"), RL_SETTING_OK);
    for (int i = 1; i < RL_AUTO_WINDOWS; i++)
        CHECK_EQ(rl_auto_tune_window(20.0f, 200.0f, 45.0f), RL_AUTO_WAIT);
    CHECK_EQ(rl_settings_set(key, pause), RL_SETTING_OK);
    if (report)
        CHECK_EQ(rl_auto_tune_window(20.0f, 200.0f, 45.0f), RL_AUTO_WAIT);
    CHECK_EQ(rl_settings_set(key, resume), RL_SETTING_OK);
    for (int i = 1; i < RL_AUTO_WINDOWS; i++)
        CHECK_EQ(rl_auto_tune_window(20.0f, 200.0f, 45.0f), RL_AUTO_WAIT);
    CHECK_EQ(rl_render_resolution_lines(), 0u);
    CHECK_EQ(rl_auto_tune_window(20.0f, 200.0f, 45.0f), RL_AUTO_LIGHTER);
    CHECK_EQ(rl_render_resolution_lines(), 1080u);
    rl_render_sizes_register(NULL);
    rl_settings_reset();
}

TEST(auto_tune_window_discards_samples_across_match)
{
    interrupted("video.render_resolution", "-1", "0", true);
    interrupted("video.render_resolution", "-1", "0", false);
}

TEST(auto_tune_window_discards_samples_across_disable)
{
    interrupted("video.auto_resolution", "false", "true", true);
    interrupted("video.auto_resolution", "false", "true", false);
}

static size_t match_during_query(rl_render_size *out, size_t max)
{
    rl_settings_set("video.render_resolution", "-1");
    return sizes(out, max);
}

TEST(auto_tune_window_does_not_overwrite_match_selected_during_a_verdict)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_render_sizes_register(sizes);
    rl_auto_tune_reset();
    CHECK_EQ(rl_settings_set("video.auto_resolution", "true"), RL_SETTING_OK);
    for (int i = 1; i < RL_AUTO_WINDOWS; i++)
        CHECK_EQ(rl_auto_tune_window(20.0f, 200.0f, 45.0f), RL_AUTO_WAIT);
    rl_render_sizes_register(match_during_query);
    CHECK_EQ(rl_auto_tune_window(20.0f, 200.0f, 45.0f), RL_AUTO_WAIT);
    CHECK_EQ(rl_setting_int("video.render_resolution"), RL_RENDER_MATCH_WINDOW);
    rl_render_sizes_register(NULL);
    rl_settings_reset();
}

static size_t resume_during_query(rl_render_size *out, size_t max)
{
    rl_render_sizes_register(sizes);
    rl_settings_set("video.auto_resolution", "false");
    rl_settings_set("video.auto_resolution", "true");
    rl_auto_tune_window(0, 0, 0);
    return sizes(out, max);
}

TEST(auto_tune_window_rejects_a_stale_report_after_reentry)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_render_sizes_register(sizes);
    rl_auto_tune_reset();
    CHECK_EQ(rl_settings_set("video.auto_resolution", "true"), RL_SETTING_OK);
    for (int i = 1; i < RL_AUTO_WINDOWS; i++)
        CHECK_EQ(rl_auto_tune_window(20, 200, 45), RL_AUTO_WAIT);
    rl_render_sizes_register(resume_during_query);
    CHECK_EQ(rl_auto_tune_window(20, 200, 45), RL_AUTO_WAIT);
    for (int i = 1; i < RL_AUTO_WINDOWS; i++)
        CHECK_EQ(rl_auto_tune_window(20, 200, 45), RL_AUTO_WAIT);
    CHECK_EQ(rl_auto_tune_window(20, 200, 45), RL_AUTO_LIGHTER);
    rl_render_sizes_register(NULL);
    rl_settings_reset();
}

static void expect_busy_step(rl_auto_verdict verdict)
{
    for (int i = 1; i < RL_AUTO_WINDOWS; i++)
        CHECK_EQ(rl_auto_tune_window(20, 200, 45), RL_AUTO_WAIT);
    CHECK_EQ(rl_auto_tune_window(20, 200, 45), verdict);
}

static void tune_from_watcher(void *user, const char *key)
{
    bool *called = user;
    if (*called || strcmp(key, "video.render_resolution"))
        return;
    *called = true;
    CHECK_EQ(rl_render_resolution_lines(), 1080u);
    expect_busy_step(RL_AUTO_LIGHTER);
}

TEST(auto_tune_window_counts_steps_taken_inside_a_watcher)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_render_sizes_register(sizes);
    rl_auto_tune_reset();
    CHECK_EQ(rl_settings_set("video.auto_resolution", "true"), RL_SETTING_OK);
    bool called = false;
    CHECK_EQ(rl_settings_watch(tune_from_watcher, &called), 0);
    expect_busy_step(RL_AUTO_LIGHTER);
    CHECK(called);
    CHECK_EQ(rl_render_resolution_lines(), 720u);
    CHECK_EQ(rl_settings_set("video.render_resolution", "0"), RL_SETTING_OK);
    expect_busy_step(RL_AUTO_KEEP);
    CHECK_EQ(rl_render_resolution_lines(), 0u);
    rl_render_sizes_register(NULL);
    rl_settings_reset();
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
