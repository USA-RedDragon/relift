#include <relift/mod.h>

RL_HOOK_ENTRY(rom, 0x180) {
    if (rl_u8(0xC010) == 0)
        rl_return_u64(1);
}

RL_HOOK(rom, 0x4123, RL_REG(hl, uint16_t, counter)) {
    if (FLAG(C))
        counter += 2;
}
