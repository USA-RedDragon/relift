#include <relift/teak/dispatch.h>
#include <assert.h>
#include <string.h>

extern const rl_teak_image demo;
int main(void)
{
    static uint16_t program[0x40012], data[0x20000];
    rl_teak_cpu c = {.program=program, .program_words=0x40012, .data=data, .data_words=0x20000};
    for (size_t i = 0; i < demo.count; ++i) {
        const rl_teak_entry *e = &demo.entries[i];
        memcpy(program + e->address, e->words, e->length * sizeof(uint16_t));
    }
    assert(!rl_teak_step(&c, &demo));
    assert(c.pc == 1 && c.regs[14] == 1);
    assert(rl_teak_send(&c, 0, 0x1234));
    assert(!rl_teak_send(&c, 0, 0x5678));
    assert(c.icu.request == 0x4000);
    for (unsigned i = 1; i <= 10; ++i) assert(!rl_teak_step(&c, &demo));
    uint16_t v = 0;
    assert(rl_teak_mailbox_recv(&c.apbp.to_host, 0, &v) && v == 0x1234);
    int16_t stereo[2];
    assert(rl_teak_audio(&c, 0, stereo));
    assert(stereo[0] == 0x12 && stereo[1] == -2);
    assert(c.icu.request == 0x4800);
    program[0x4000c] ^= 1;
    assert(!strcmp(rl_teak_step(&c, &demo), "teak.image.changed"));
    assert(c.pc == 11);
    program[0x4000c] ^= 1;
    c.stop = NULL;
    assert(!rl_teak_step(&c, &demo));
    assert(c.regs[21] == 0xabcd && c.pc == 13);
    assert(!strcmp(rl_teak_step(&c, &demo), "teak.image.missing"));
    c.stop = NULL;
    c.pc = 0x40000;
    assert(!strcmp(rl_teak_step(&c, &demo), "teak.fetch.pc-range"));
    c.stop = NULL;
    rl_teak_data_read(&c, 0x820e);
    rl_teak_data_write(&c, 0x0100, 0x7788);
    assert(c.stop && data[0x100] == 0);
    c.stop = NULL;
    c.pc = 1;
    c.regs[44] = 0x100;
    c.regs[8] = 1;
    c.regs[27] = 0x200;
    c.icu.routes[0] = 0x4000;
    assert(rl_teak_send(&c, 0, 0x42));
    assert(!rl_teak_step(&c, &demo));
    assert(c.pc == 6 && c.regs[8] == 0 && c.regs[27] == 0x1fe);
    assert(data[0x1ff] == 2 && data[0x1fe] == 0);
    return 0;
}
