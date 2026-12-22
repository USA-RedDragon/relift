/**
 * @file post_caps.c
 * @brief Renderer capabilities and display choices shared with portable menus and input.
 */
#include "core.h"
#include "framegen.h"
#include "aa_policy.h"
#include "present.h"

#include <relift/hwprofile.h>
#include <relift/sceneup.h>
#include <relift/upscale.h>

#include <relift/post.h>
#include <relift/settings.h>

static bool g_ssaa;

void rl_post_ssaa_support(bool supported) { __atomic_store_n(&g_ssaa, supported, __ATOMIC_RELEASE); }

bool rl_post_ssaa_supported(void) { return __atomic_load_n(&g_ssaa, __ATOMIC_ACQUIRE); }

uint32_t rl_post_ssaa_scale(void)
{
    if (!rl_post_ssaa_supported())
        return 0;
    static rl_setting_cache aa;
    switch (rl_setting_cached("picture.aa", RL_SETTING_ENUM, &aa)) {
    case RL_POST_AA_SSAA15: return 3;
    case RL_POST_AA_SSAA2: return 4;
    case RL_POST_AA_SSAA4: return 8;
    default: return 0;
    }
}

static uint32_t g_msaa_samples;

void rl_post_msaa_samples(uint32_t mask) { __atomic_store_n(&g_msaa_samples, mask, __ATOMIC_RELEASE); }

bool rl_post_msaa_supported(uint32_t count)
{
    return (__atomic_load_n(&g_msaa_samples, __ATOMIC_ACQUIRE) & count) != 0;
}

bool rl_post_integer(bool fit)
{
    rl_settings_declare_runtime();
    uint32_t f = rl_setting_enum("picture.filter");
    return f == RL_POST_FILTER_INTEGER || (f == RL_POST_FILTER_DEFAULT && !fit);
}

static int g_auto_filter = -1;

int rl_post_auto_filter(void)
{
    return __atomic_load_n(&g_auto_filter, __ATOMIC_RELAXED);
}

void rl_post_publish_auto_filter(int filter)
{
    __atomic_store_n(&g_auto_filter, filter, __ATOMIC_RELAXED);
}

static uint32_t g_auto_multiplier;

uint32_t rl_fg_auto_multiplier(void)
{
    return __atomic_load_n(&g_auto_multiplier, __ATOMIC_RELAXED);
}

void rl_fg_publish_auto_multiplier(uint32_t multiplier)
{
    __atomic_store_n(&g_auto_multiplier, multiplier, __ATOMIC_RELAXED);
}
static bool g_pixel_art;

bool rl_post_pixel_art(void) { return __atomic_load_n(&g_pixel_art, __ATOMIC_ACQUIRE); }

void rl_post_set_pixel_art(bool pixel_art)
{
    __atomic_store_n(&g_pixel_art, pixel_art, __ATOMIC_RELEASE);
}

#if defined(__wasi__)
static bool aa_filter(uint32_t choice, void *user)
{
    (void)user;
    return choice == RL_POST_AA_OFF;
}

static uint32_t aa_resolver(void *user)
{
    (void)user;
    return RL_POST_AA_OFF;
}
#else
static bool aa_in_frame(void)
{
    rl_scene_upscale scene;
    return rl_upscale_window_off() || rl_upscale_has_network() || rl_scene_upscale_asked(&scene);
}

static bool aa_filter(uint32_t choice, void *user)
{
    (void)user;
    if (rl_post_pixel_art())
        return false;
    if (choice >= RL_POST_AA_MSAA2X && choice <= RL_POST_AA_MSAA8X)
        return rl_post_msaa_supported(2u << (choice - RL_POST_AA_MSAA2X));
    uint32_t stage = rl_upscale_native_aa(choice);
    if (stage == RL_UPSCALE_OFF)
        return true;
    if (!aa_in_frame() || !rl_upscale_built(stage))
        return false;
    if (stage != RL_UPSCALE_DLSS)
        return true;
    rl_hw hw;
    return rl_hwprofile_get(&hw) && hw.dlss_ready;
}

static uint32_t aa_resolver(void *user)
{
    (void)user;
    if (rl_post_pixel_art())
        return RL_POST_AA_OFF;
    if (!aa_in_frame())
        return RL_POST_AA_CMAA2;
    rl_hw hw;
    if (!rl_hwprofile_get(&hw))
        return RL_POST_AA_FSR3;
    if (hw.dlss_ready)
        return rl_hw_tier(&hw) >= 4 ? RL_POST_AA_DLAA : RL_POST_AA_OFF;
    return hw.shared_memory ? RL_POST_AA_TAA : RL_POST_AA_FSR3;
}

#endif

void rl_aa_register(void)
{
    rl_settings_set_choice_filter("picture.aa", aa_filter, NULL);
    rl_settings_set_default_resolver("picture.aa", aa_resolver, NULL);
}

static bool g_screenfx_available;

bool rl_present_screenfx_available(void)
{
    return __atomic_load_n(&g_screenfx_available, __ATOMIC_ACQUIRE);
}

void rl_post_publish_screenfx(bool available)
{
    __atomic_store_n(&g_screenfx_available, available, __ATOMIC_RELEASE);
}
