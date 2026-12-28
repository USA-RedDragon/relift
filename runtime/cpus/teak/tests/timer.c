#include <relift/teak/dispatch.h>
#include <assert.h>
#include <string.h>

static uint64_t retire(rl_teak_cpu *cpu, uint8_t *mem)
{
    (void)cpu;
    (void)mem;
    return 0;
}

int main(void)
{
    uint16_t p = 0;
    rl_teak_cpu c = {.program = &p, .program_words = 1};
    const rl_teak_entry entry = {0, {0, 0}, 1, retire};
    const rl_teak_image image = {&entry, 1, retire};
    rl_teak_data_write(&c, 0x8024, 2);
    assert(!c.stop);
    rl_teak_data_write(&c, 0x8020, 0x604);
    assert(rl_teak_data_read(&c, 0x8020) == 0x204);
    assert(rl_teak_data_read(&c, 0x8028) == 2);
    c.icu.routes[1] = 0x400;
    assert(!rl_teak_step(&c, &image));
    assert(rl_teak_data_read(&c, 0x8028) == 1 && !c.icu.request);
    assert(!rl_teak_step(&c, &image));
    assert(c.icu.request == 0x400 && !c.regs[RL_TEAK_STT2]);
    assert(!rl_teak_step(&c, &image));
    assert(rl_teak_data_read(&c, 0x8028) == 2 && c.regs[RL_TEAK_STT2] == 2);
    rl_teak_data_write(&c, 0x8020, 0x304);
    rl_teak_data_write(&c, 0x8034, 1);
    rl_teak_data_write(&c, 0x8030, 0x60c);
    assert(!rl_teak_step(&c, &image));
    assert(rl_teak_data_read(&c, 0x8028) == 2 && rl_teak_data_read(&c, 0x8038) == 1);
    rl_teak_data_write(&c, 0x8032, 1);
    assert(c.icu.request == 0x600 && !rl_teak_data_read(&c, 0x8038));
    rl_teak_data_write(&c, 0x8030, 0x208);
    assert(!rl_teak_step(&c, &image));
    assert(rl_teak_data_read(&c, 0x803a) == 0xffff && rl_teak_data_read(&c, 0x8038) == 0xffff);
    rl_teak_data_write(&c, 0x8030, 0);
    assert(!rl_teak_step(&c, &image));
    assert(rl_teak_data_read(&c, 0x8038) == 0xffff);
    rl_teak_data_write(&c, 0x8030, 1);
    assert(c.stop && !strcmp(c.stop, "teak.mmio.unsupported"));
    return 0;
}
