#include <relift/mod.h>

RL_HOOK(rom, 0x196) {
    uint8_t ink = relift_setting_bool("grid.wide") ? 0xCC : 0xAA;
    if (rl_u8(0x8000) == ink)
        return;
    for (uint16_t row = 0; row < 8; row++)
        rl_put_u8(0x8000 + 2 * row, row % 2 ? 0 : ink);
}
