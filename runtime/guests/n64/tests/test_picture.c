#include "runner.h"
#include "n64.h"

#include <relift/settings.h>

TEST(n64_the_picture_is_the_consoles_unless_the_program_or_the_run_picks_another)
{
    rl_settings_reset();
    rl_n64_declare_picture(NULL);
    rl_n64_picture p;
    rl_n64_picture_get(&p);
    CHECK(p.upscale == 1 && p.downscale_steps == 0 && !p.super_sampled_readback && !p.weave);
    CHECK(p.vi_aa && p.vi_resample && p.vi_serrate && p.dither_filter && p.divot && p.gamma_dither);
    CHECK(p.native_tex_rect && !p.native_texture_lod && p.crop_overscan == 0);

    static const char *const dev[] = {"mode=custom", "upscale=4x", "divot=false", "crop_overscan=8", "vi_aa=maybe",
                                      "nothing=1", NULL};
    rl_settings_reset();
    rl_n64_declare_picture(dev);
    rl_n64_picture_get(&p);
    CHECK(p.upscale == 4 && !p.divot && p.crop_overscan == 8 && p.vi_aa);

    CHECK(rl_settings_set("n64.picture.deinterlace", "weave") == RL_SETTING_OK);
    CHECK(rl_settings_set("n64.picture.upscale", "8x") == RL_SETTING_OK);
    rl_n64_picture_get(&p);
    CHECK(p.upscale == 8 && p.weave);

    CHECK(rl_settings_set("n64.picture.upscale", "auto") == RL_SETTING_OK);
    rl_n64_picture_set_screen(1080);
    rl_n64_picture_get(&p);
    CHECK(p.upscale == 4);
    rl_n64_picture_set_screen(0);
    rl_n64_picture_get(&p);
    CHECK(p.upscale == 1);

    CHECK(rl_settings_set("n64.picture.mode", "console") == RL_SETTING_OK);
    rl_n64_picture_get(&p);
    CHECK(p.upscale == 1 && p.divot && !p.weave && p.crop_overscan == 8);
    CHECK(rl_settings_set("n64.picture.upscale", "2x") == RL_SETTING_OK);
    rl_n64_picture_get(&p);
    CHECK(p.upscale == 2 && p.divot);
    rl_settings_reset();
}

TEST(n64_accuracy_settings_are_debug_fixes)
{
    rl_settings_reset();
    rl_n64_declare_picture(NULL);
    size_t visible_count = 0;
    for (size_t i = 0; i < rl_settings_count(); ++i) {
        const rl_setting_def *d = rl_settings_def_at(i);
        bool visible = !strcmp(d->key, "n64.picture.upscale") || !strcmp(d->key, "n64.picture.crop_overscan");
        CHECK((d->audience != RL_AUDIENCE_DEBUG) == visible);
        visible_count += visible;
    }
    CHECK_EQ(visible_count, 2u);
    rl_settings_reset();
}

TEST(n64_auto_upscale_is_the_power_of_two_nearest_the_screens_lines)
{
    CHECK(rl_n64_auto_upscale(0) == 1);
    CHECK(rl_n64_auto_upscale(240) == 1);
    CHECK(rl_n64_auto_upscale(339) == 1);
    CHECK(rl_n64_auto_upscale(340) == 2);
    CHECK(rl_n64_auto_upscale(480) == 2);
    CHECK(rl_n64_auto_upscale(720) == 4);
    CHECK(rl_n64_auto_upscale(1080) == 4);
    CHECK(rl_n64_auto_upscale(1440) == 8);
    CHECK(rl_n64_auto_upscale(2160) == 8);
    CHECK(rl_n64_auto_upscale(100000) == 8);
}
