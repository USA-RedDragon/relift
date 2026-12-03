/**
 * @file test_fps.c
 * @brief The frame counter (relift/fps.h): the summary of frame times, the kept history, the settings that turn the
 * card on and place it, the resolution lines and parts a guest layer reports, and the card's pixels in each corner.
 */
#include "runner.h"

#include <relift/fps.h>
#include <relift/settings.h>

#include "fps_int.h"
#include "png.h"

#include <math.h>
#include <stdlib.h>

#define VW 1920
#define VH 1080

TEST(fps_summary_is_count_over_time_median_and_the_slowest_percent)
{
    float ms[60];
    for (int i = 0; i < 60; i++)
        ms[i] = 16.0f;
    ms[10] = 40.0f;
    rl_fps_summary s;
    rl_fps_summarize(ms, 60, &s);
    CHECK_EQ(s.frames, 60);
    CHECK(fabsf(s.fps - 60.0f * 1000.0f / (59.0f * 16.0f + 40.0f)) < 0.01f);
    CHECK(fabsf(s.median_ms - 16.0f) < 1e-4f);
    CHECK(fabsf(s.slowest_ms - 40.0f) < 1e-4f);
    rl_fps_summarize(ms, 0, &s);
    CHECK_EQ(s.frames, 0);
    CHECK(s.fps == 0.0f);
}

TEST(fps_summary_takes_the_newest_window_of_a_longer_history)
{
    float ms[100];
    for (int i = 0; i < 100; i++)
        ms[i] = i < 40 ? 100.0f : 10.0f;
    rl_fps_summary s;
    rl_fps_summarize(ms, 100, &s);
    CHECK_EQ(s.frames, 60);
    CHECK(fabsf(s.fps - 100.0f) < 0.01f);
}

TEST(fps_frames_keep_the_times_between_presents)
{
    rl_fps_reset();
    uint64_t t = 1000000000ull;
    for (int i = 0; i < 90; i++) {
        rl_fps_frame(t);
        t += 20000000ull;
    }
    rl_fps_summary s;
    rl_fps_get(&s);
    CHECK_EQ(s.frames, 60);
    CHECK(fabsf(s.fps - 50.0f) < 0.1f);
    CHECK(fabsf(s.median_ms - 20.0f) < 0.01f);
}

static int lit(const uint8_t *px, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    int n = 0;
    for (int32_t y = y0; y < y1; y++)
        for (int32_t x = x0; x < x1; x++)
            if (px[((size_t)y * VW + (size_t)x) * 4 + 3])
                n++;
    return n;
}

TEST(fps_card_is_off_by_default_and_sits_in_the_chosen_corner)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_fps_reset();
    int32_t d[4];
    CHECK(rl_fps_pixels(0, VW, VH, d) == NULL);
    uint64_t t = 1000000000ull;
    for (int i = 0; i < 30; i++, t += 16666667ull)
        rl_fps_frame(t);
    CHECK(rl_settings_set("overlay.fps", "time") == RL_SETTING_OK);
    const uint8_t *px = rl_fps_pixels(0, VW, VH, d);
    CHECK(px != NULL);
    CHECK(d[2] > 100 && d[3] > 40);
    CHECK(lit(px, VW / 2, 0, VW, VH / 2) > 1000);
    CHECK_EQ(lit(px, 0, 0, VW / 2, VH), 0);
    CHECK_EQ(lit(px, 0, VH / 2, VW, VH), 0);
    static const char *const corners[] = { "top_left", "bottom_right", "bottom_left" };
    for (int c = 0; c < 3; c++) {
        CHECK(rl_settings_set("overlay.fps_corner", corners[c]) == RL_SETTING_OK);
        px = rl_fps_pixels(0, VW, VH, d);
        CHECK(px != NULL);
        int right = c == 1, bottom = c >= 1;
        CHECK(lit(px, right ? VW / 2 : 0, bottom ? VH / 2 : 0, right ? VW : VW / 2, bottom ? VH : VH / 2) > 1000);
        CHECK_EQ(lit(px, right ? 0 : VW / 2, 0, right ? VW / 2 : VW, VH), 0);
        CHECK_EQ(lit(px, 0, bottom ? 0 : VH / 2, VW, bottom ? VH / 2 : VH), 0);
    }
    CHECK(rl_settings_set("overlay.fps", "off") == RL_SETTING_OK);
    CHECK(rl_fps_pixels(0, VW, VH, d) == NULL);
    rl_settings_reset();
}

TEST(fps_card_grows_with_the_graph_the_parts_and_the_resolution_lines)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_fps_reset();
    uint64_t t = 1000000000ull;
    for (int i = 0; i < 120; i++, t += 16666667ull)
        rl_fps_frame(t);
    int32_t ext[4], d[4];
    int height[4];
    CHECK(rl_settings_set("overlay.fps", "rate") == RL_SETTING_OK);
    CHECK(rl_fps_pixels(0, VW, VH, d) != NULL);
    rl_fps_extent(ext);
    height[0] = ext[3] - ext[1];
    CHECK(rl_settings_set("overlay.fps", "graph") == RL_SETTING_OK);
    CHECK(rl_fps_pixels(0, VW, VH, d) != NULL);
    rl_fps_extent(ext);
    height[1] = ext[3] - ext[1];
    rl_fps_part(0, "GPU work", 6.0f, 0xf87171);
    rl_fps_part(1, "GPU waiting", 11.2f, 0x7d838e);
    rl_fps_pixels(0, VW, VH, d);
    CHECK(d[2] > 0);
    rl_fps_extent(ext);
    height[2] = ext[3] - ext[1];
    rl_fps_render(1440, 810, "fsr2", 1920, 1080);
    CHECK(rl_settings_set("overlay.fps_resolution", "true") == RL_SETTING_OK);
    CHECK(rl_fps_pixels(0, VW, VH, d) != NULL);
    rl_fps_extent(ext);
    height[3] = ext[3] - ext[1];
    CHECK(height[0] < height[1]);
    CHECK(height[1] < height[2]);
    CHECK(height[2] < height[3]);
    CHECK(ext[0] > VW / 2 && ext[2] <= VW);
    rl_fps_part(0, NULL, 0, 0);
    rl_settings_reset();
}

TEST(fps_card_is_drawn_again_only_when_its_numbers_change)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_fps_reset();
    uint64_t t = 1000000000ull;
    for (int i = 0; i < 70; i++, t += 16666667ull)
        rl_fps_frame(t);
    CHECK(rl_settings_set("overlay.fps", "time") == RL_SETTING_OK);
    int32_t d[4];
    CHECK(rl_fps_pixels(0, VW, VH, d) != NULL);
    CHECK(d[2] > 0);
    CHECK(rl_fps_pixels(0, VW, VH, d) != NULL);
    CHECK_EQ(d[2], 0);
    CHECK_EQ(d[3], 0);
    rl_settings_reset();
}

TEST(fps_card_is_written_as_a_picture_when_asked)
{
    const char *out = getenv("RELIFT_TEST_FPS_PNG");
    if (!out || !*out)
        return;
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_fps_reset();
    uint64_t t = 1000000000ull;
    for (int i = 0; i < 240; i++) {
        rl_fps_frame(t);
        t += (uint64_t)((i % 7 == 3 ? 20.0 : i % 5 == 1 ? 13.4 : 16.7) * 1e6);
    }
    CHECK(rl_settings_set("overlay.fps", "graph") == RL_SETTING_OK);
    CHECK(rl_settings_set("overlay.fps_resolution", "true") == RL_SETTING_OK);
    rl_fps_part(0, "GPU work", 6.0f, 0xf87171);
    rl_fps_part(1, "GPU waiting", 11.2f, 0x7d838e);
    rl_fps_render(1440, 810, "fsr2", 1920, 1080);
    int32_t d[4];
    const uint8_t *px = rl_fps_pixels(0, VW, VH, d);
    CHECK(px != NULL);
    static uint8_t rgb[VW * VH * 4];
    for (size_t i = 0; i < (size_t)VW * VH; i++) {
        uint32_t a = px[i * 4 + 3];
        for (int k = 0; k < 3; k++)
            rgb[i * 4 + (size_t)k] = (uint8_t)(px[i * 4 + (size_t)k] + (0x10 * (255 - a)) / 255);
        rgb[i * 4 + 3] = 255;
    }
    CHECK(rl_png_write_rgba(out, VW, VH, rgb, (size_t)VW * 4, false));
    rl_settings_reset();
}
