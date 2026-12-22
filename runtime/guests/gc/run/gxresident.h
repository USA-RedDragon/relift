/* Optional provider: ABI4 archives without the extension still use the legacy sink. */
#pragma once
#include "gxvk.h"
#include <relift/settings.h>

static inline void gc_declare_resident(void)
{
    static const rl_setting_def def = {
        .key = "gpu.gc_resident",
        .type = RL_SETTING_BOOL,
        .label = "Resident EFB copies",
        .description = "Sample eligible GameCube texture copies directly on the GPU.",
        .def_int = 0,
        .scope = RL_SCOPE_GAME,
        .apply = RL_APPLY_START,
        .audience = RL_AUDIENCE_DEBUG,
    };
    rl_settings_declare(&def, 1);
}

static inline int gc_load_resident(int argc, char *const *argv)
{
    gc_declare_resident();
    const char *key = "gpu.gc_resident";
    if (!rl_settings_read_start_bool(key, argc, argv, false))
        return 0;
    return rl_settings_set(key, "true") == RL_SETTING_OK;
}

extern int rlfl_set_texture_views_v1(rlfl *, const rlfl_texture_views_v1 *) __attribute__((weak));
extern uint64_t rlfl_view_epoch_v1(const rlfl *) __attribute__((weak));

static inline void gc_register_resident(rlfl *fl, rl_gxvk *vk)
{
    if (!rl_setting_bool("gpu.gc_resident") || !rlfl_set_texture_views_v1 || !rlfl_view_epoch_v1)
        return;
    rlfl_texture_views_v1 views = rl_gxvk_views(vk);
#if defined(__linux__)
    if (!rl_gxvk_bind_views(vk, fl, &views, true))
#else
    if (!rlfl_set_texture_views_v1(fl, &views))
#endif
        rl_gxvk_copy_epoch(vk, rlfl_view_epoch_v1(fl));
}
