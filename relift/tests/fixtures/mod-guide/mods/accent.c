#include <relift/mod.h>

RL_HOOK(rom, 0x196) {
    uint8_t ink = rl_u8(0x8000) ^ 0xFF;
    if (rl_u8(0x8002) != ink)
        rl_put_u8(0x8002, ink);
}
