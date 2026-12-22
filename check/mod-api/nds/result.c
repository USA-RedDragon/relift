#include <relift/mod.h>

RL_HOOK_RETURN(arm9, 0x1C0, RL_RET(uint32_t, result)) {
    result *= 2;
    rl_set_flag(C, 1);
}
