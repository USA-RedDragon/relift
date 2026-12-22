#include <relift/mod.h>

RL_PAD_FILTER(mask_second_button) {
    if (player == 0 && (pad->buttons & RL_PAD_L))
        pad->buttons &= ~RL_PAD_B;
}

RL_PROGRAM_CONST(scale_light, "01234567", 3, 0) {
    return value * 0.5f;
}

RL_ROMFS_STAND_IN(texture, "textures/old.zs", "textures/fallback.zs", RL_ROMFS_NOT_ZSTD)
