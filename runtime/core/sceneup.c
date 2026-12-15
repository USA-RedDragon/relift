/**
 * @file sceneup.c
 * @brief The scene upscale stage (sceneup.h): which temporal choice runs on a guest's scene and at what size.
 */
#include <relift/framegen.h>
#include <relift/sceneup.h>
#include <relift/settings.h>
#include <relift/upscale.h>

uint32_t rl_sceneup_choice(void)
{
    /* Motion checks this on every draw. The settings store publishes live changes to the cell. */
    static rl_setting_cache upscaler;
    uint32_t c = (uint32_t)rl_setting_cached("picture.upscaler", RL_SETTING_ENUM, &upscaler);
    /* TAA keeps the console's size; the others upscale. */
    return rl_upscale_temporal(c) && c != RL_UPSCALE_TAA ? c : RL_UPSCALE_OFF;
}

bool rl_sceneup_size(uint32_t w, uint32_t h, uint32_t win_w, uint32_t win_h, uint32_t *out_w, uint32_t *out_h)
{
    rl_settings_declare_runtime();
    int64_t scale = rl_setting_int("picture.upscale_scale");
    uint32_t ow = scale > 0 ? w * (uint32_t)scale : win_w, oh = scale > 0 ? h * (uint32_t)scale : win_h;
    if (!w || !h || ow <= w || oh <= h)
        return false;
    *out_w = ow;
    *out_h = oh;
    return true;
}

bool rl_motion_wanted(void) { return rl_fg_wanted() || rl_sceneup_choice() != RL_UPSCALE_OFF; }
