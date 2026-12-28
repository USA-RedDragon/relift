#include <relift/teak/icu.h>
#include <assert.h>

int main(void)
{
    uint64_t regs[RL_TEAK_SLOTS] = {0};
    rl_teak_icu icu = {.routes = {0, 0, 0, 3}, .vectors = {0x11111, 0x80022222}};
    rl_teak_icu_trigger(&icu, 1);
    assert(!regs[RL_TEAK_STT2]);
    rl_teak_icu_latch(&icu, regs);
    assert(regs[RL_TEAK_STT2] == 8 && icu.vector == 0x11111);
    rl_teak_icu_trigger(&icu, 2);
    assert(icu.vector == 0x80022222);
    regs[RL_TEAK_STT2] = 0;
    rl_teak_icu_latch(&icu, regs);
    assert(regs[RL_TEAK_STT2] == 8 && icu.vector == 0x80022222);
    regs[RL_TEAK_STT2] = 0;
    rl_teak_icu_latch(&icu, regs);
    assert(!regs[RL_TEAK_STT2]);
    return 0;
}
