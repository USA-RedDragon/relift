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
    uint16_t word = 0xffff;
    assert(!rl_teak_icu_mmio(&icu, 0x20e, true, &word));
    assert(!rl_teak_icu_mmio(&icu, 0x210, true, &word));
    for (unsigned i = 0x252; i <= 0x27e; i += 2) {
        assert(!rl_teak_icu_mmio(&icu, i, false, &word));
        assert(!rl_teak_icu_mmio(&icu, i, true, &word));
    }
    assert(rl_teak_icu_mmio(&icu, 0x202, true, &word) && !icu.request);
    assert(rl_teak_icu_mmio(&icu, 0x204, true, &word) && icu.request == 0xffff);
    assert(rl_teak_icu_mmio(&icu, 0x202, true, &word) && !icu.request);
    rl_teak_icu_trigger(&icu, 0x4000);
    assert(icu.request == 0x4000);
    rl_teak_icu_reset_sampled(&icu);
    rl_teak_icu_trigger(&icu, 3);
    assert(rl_teak_icu_mmio(&icu, 0x254, true, &word));
    assert(rl_teak_icu_mmio(&icu, 0x254, false, &word) && word == 0x5555);
    assert(rl_teak_icu_mmio(&icu, 0x256, false, &word) && !word);
    for (unsigned i = 0x258; i <= 0x27e; i += 2) {
        assert(rl_teak_icu_mmio(&icu, i, false, &word) && word == 3);
        assert(!rl_teak_icu_mmio(&icu, i, true, &word));
    }
    word = 0xffff;
    assert(rl_teak_icu_mmio(&icu, 0x202, true, &word));
    assert(rl_teak_icu_mmio(&icu, 0x252, true, &word));
    rl_teak_icu_trigger(&icu, 1);
    assert(!icu.request && !icu.pending);
    word = 3;
    assert(rl_teak_icu_mmio(&icu, 0x210, true, &word));
    assert(!icu.request);
    word = 0;
    assert(rl_teak_icu_mmio(&icu, 0x252, true, &word));
    assert(icu.request == 3);
    word = 1;
    assert(rl_teak_icu_mmio(&icu, 0x20e, true, &word));
    word = 3;
    assert(rl_teak_icu_mmio(&icu, 0x202, true, &word));
    assert(icu.request == 2);
    word = 0;
    assert(rl_teak_icu_mmio(&icu, 0x210, true, &word));
    word = 3;
    assert(rl_teak_icu_mmio(&icu, 0x202, true, &word));
    assert(!icu.request);
    rl_teak_icu_reset_sampled(&icu);
    assert(icu.vectors[15] == 0x3fc00);
    word = 1;
    assert(rl_teak_icu_mmio(&icu, 0x204, true, &word));
    assert(!icu.request);
    rl_teak_icu_tick(&icu);
    assert(!icu.request);
    rl_teak_icu_tick(&icu);
    assert(!icu.request);
    rl_teak_icu_tick(&icu);
    assert(icu.request == 1);
    word = 0;
    assert(rl_teak_icu_mmio(&icu, 0x204, true, &word));
    word = 1;
    for (unsigned i = 0; i < 2; ++i) {
        rl_teak_icu_tick(&icu);
        assert(rl_teak_icu_mmio(&icu, 0x202, true, &word) && icu.request == 1);
    }
    rl_teak_icu_tick(&icu);
    assert(rl_teak_icu_mmio(&icu, 0x202, true, &word) && !icu.request);
    assert(rl_teak_icu_mmio(&icu, 0x204, true, &word));
    for (unsigned i = 0; i < 3; ++i) rl_teak_icu_tick(&icu);
    assert(icu.request == 1);
    rl_teak_icu_reset_sampled(&icu);
    word = 0x4000;
    rl_teak_icu_sample(&icu, word);
    assert(rl_teak_icu_mmio(&icu, 0x202, true, &word) && icu.request == word);
    assert(rl_teak_icu_mmio(&icu, 0x252, true, &word));
    assert(rl_teak_icu_mmio(&icu, 0x202, true, &word) && !icu.request);
    word = 0;
    assert(rl_teak_icu_mmio(&icu, 0x252, true, &word) && icu.request == 0x4000);
    word = 0x6000;
    assert(rl_teak_icu_mmio(&icu, 0x210, true, &word));
    assert(rl_teak_icu_mmio(&icu, 0x202, true, &word) && !icu.request);
    word = 0x2000;
    assert(rl_teak_icu_mmio(&icu, 0x210, true, &word) && icu.request == 0x4000);
    rl_teak_icu_sample(&icu, 0);
    word = 0x4000;
    assert(rl_teak_icu_mmio(&icu, 0x202, true, &word) && !icu.request);
    return 0;
}
