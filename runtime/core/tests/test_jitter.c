/**
 * @file test_jitter.c
 * @brief The temporal upscaler's camera jitter (relift/jitter.h): the sequence, its length, and the offer.
 */
#include "runner.h"

#include <relift/frame.h>
#include <relift/jitter.h>
#include <relift/scene_upscale.h>
#include <relift/upscale.h>
#include <relift/settings.h>

#include <math.h>
#include <string.h>

static void fresh(void)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_frame_reset();
    rl_jitter_withdraw();
    rl_scene_upscale_drop();
}

TEST(jitter_halton_is_the_radical_inverse)
{
    CHECK(rl_jitter_halton(0, 2) == 0.0f);
    CHECK(rl_jitter_halton(1, 2) == 0.5f);
    CHECK(rl_jitter_halton(2, 2) == 0.25f);
    CHECK(rl_jitter_halton(3, 2) == 0.75f);
    CHECK(fabsf(rl_jitter_halton(1, 3) - 1.0f / 3.0f) < 1e-7f);
    CHECK(fabsf(rl_jitter_halton(5, 3) - 7.0f / 9.0f) < 1e-7f);
    CHECK(rl_jitter_halton(7, 1) == 0.0f);
}

TEST(jitter_offsets_stay_in_the_pixel_and_cover_it_evenly)
{
    for (uint32_t phases = 8; phases <= 64; phases *= 2) {
        double sx = 0.0, sy = 0.0;
        uint32_t quadrant[4] = { 0 };
        for (uint64_t f = 0; f < phases; f++) {
            float o[2];
            rl_jitter_pixels(f, phases, o);
            CHECK(o[0] >= -0.5f && o[0] < 0.5f && o[1] >= -0.5f && o[1] < 0.5f);
            sx += o[0];
            sy += o[1];
            quadrant[(o[0] >= 0.0f) + 2 * (o[1] >= 0.0f)]++;
        }
        CHECK(fabs(sx / phases) < 0.07 && fabs(sy / phases) < 0.07);
        for (int q = 0; q < 4; q++)
            CHECK(quadrant[q] >= phases / 8);
        float a[2], b[2];
        rl_jitter_pixels(3, phases, a);
        rl_jitter_pixels(3 + phases, phases, b);
        CHECK(a[0] == b[0] && a[1] == b[1]);
    }
    float first[2];
    rl_jitter_pixels(0, 8, first);
    CHECK(first[0] == 0.0f && fabsf(first[1] - (1.0f / 3.0f - 0.5f)) < 1e-7f);
}

TEST(jitter_phases_follow_the_upscale)
{
    CHECK_EQ(rl_jitter_phases(1920, 1080, 1920, 1080), 8);
    CHECK_EQ(rl_jitter_phases(1440, 810, 1920, 1080), 14);
    CHECK_EQ(rl_jitter_phases(960, 540, 1920, 1080), 32);
    CHECK_EQ(rl_jitter_phases(640, 360, 3840, 2160), 64);
    CHECK_EQ(rl_jitter_phases(0, 0, 1920, 1080), 8);
}

TEST(jitter_is_none_without_an_offer)
{
    fresh();
    rl_jitter j;
    j.pixels[0] = 9.0f;
    CHECK_EQ(rl_jitter_now(&j), 0);
    CHECK(j.pixels[0] == 0.0f && j.width == 0 && j.phases == 0);
    rl_jitter_offer(0, 1080, 1920, 1080);
    CHECK_EQ(rl_jitter_now(&j), 0);
}

TEST(jitter_follows_the_frame_while_offered)
{
    fresh();
    rl_jitter_offer(960, 540, 1920, 1080);
    rl_jitter a, b;
    CHECK_EQ(rl_jitter_now(&a), 1);
    CHECK_EQ(rl_jitter_now(&b), 1);
    CHECK(a.pixels[0] == b.pixels[0] && a.pixels[1] == b.pixels[1]);
    CHECK_EQ(a.width, 960);
    CHECK_EQ(a.height, 540);
    CHECK_EQ(a.phases, 32);
    float want[2];
    rl_jitter_pixels(0, 32, want);
    CHECK(a.pixels[0] == want[0] && a.pixels[1] == want[1]);
    CHECK(fabsf(a.ndc[0] - 2.0f * want[0] / 960.0f) < 1e-9f && fabsf(a.ndc[1] - 2.0f * want[1] / 540.0f) < 1e-9f);
    rl_frame_presented();
    CHECK_EQ(rl_jitter_now(&b), 1);
    rl_jitter_pixels(1, 32, want);
    CHECK(b.pixels[0] == want[0] && b.pixels[1] == want[1]);
    CHECK(b.pixels[0] != a.pixels[0] || b.pixels[1] != a.pixels[1]);
    rl_jitter_withdraw();
    CHECK_EQ(rl_jitter_now(&b), 0);
    fresh();
}

TEST(jitter_sgsr2_and_smaa_t2x_use_reduced_scene_lod)
{
    CHECK(rl_upscale_lod_bias_for(RL_UPSCALE_SGSR2, 0.5f, 1.0f) == -1.0f);
    CHECK(rl_upscale_lod_bias_for(RL_UPSCALE_SMAA_T2X, 0.5f, 1.0f) == -1.0f);
    CHECK(rl_upscale_lod_bias_for(RL_UPSCALE_AUTO, 0.5f, 1.0f) == 0.0f);
}

TEST(jitter_smaa_t2x_requests_the_reference_camera_pair)
{
    for (int aa = 0; aa < 2; aa++) {
        fresh();
        CHECK(rl_settings_set(aa ? "picture.aa" : "picture.upscaler", "smaa_t2x") == RL_SETTING_OK);
        rl_jitter_offer(1920, 1080, 1920, 1080);
        for (int frame = 0; frame < 4; frame++) {
            rl_jitter j;
            CHECK(rl_jitter_now(&j));
            CHECK_EQ(j.phases, 2);
            float offset = frame % 2 ? -0.25f : 0.25f;
            CHECK(j.pixels[0] == offset && j.pixels[1] == offset);
            rl_frame_presented();
        }
    }
    fresh();
}

TEST(jitter_offer_runs_out_when_the_stage_stops)
{
    fresh();
    rl_jitter_offer(1920, 1080, 1920, 1080);
    rl_jitter j;
    for (int i = 0; i < 30; i++)
        rl_frame_presented();
    CHECK_EQ(rl_jitter_now(&j), 1);
    CHECK_EQ(j.phases, 8);
    rl_frame_presented();
    CHECK_EQ(rl_jitter_now(&j), 0);
    rl_jitter_offer(1920, 1080, 1920, 1080);
    CHECK_EQ(rl_jitter_now(&j), 1);
    fresh();
}

TEST(scene_upscale_ask_lasts_while_the_mod_asks)
{
    fresh();
    rl_scene_upscale got;
    CHECK_EQ(rl_scene_upscale_asked(&got), 0);
    rl_scene_upscale d = { .program = "fd029a31", .color_texture = 1, .out_image = 0,
                           .color_transfer = RL_UPSCALE_TRANSFER_SQRT,
                           .camera = { 0, 3, 0x30, 0x70, 0x120 }, .clip_y_up = true, .depth_minus_one = true };
    rl_scene_upscale_ask(&d);
    CHECK_EQ(rl_scene_upscale_asked(&got), 1);
    CHECK(!memcmp(&got, &d, sizeof d));
    d.out_image = 2;
    rl_scene_upscale_ask(&d);
    CHECK_EQ(rl_scene_upscale_asked(&got), 1);
    CHECK_EQ(got.out_image, 2);
    CHECK_EQ(got.camera.target_size, 0x120);
    for (int i = 0; i < 31; i++)
        rl_frame_presented();
    CHECK_EQ(rl_scene_upscale_asked(&got), 0);
    rl_scene_upscale_ask(&d);
    CHECK_EQ(rl_scene_upscale_asked(&got), 1);
    rl_scene_upscale_drop();
    CHECK_EQ(rl_scene_upscale_asked(&got), 0);
    fresh();
}
