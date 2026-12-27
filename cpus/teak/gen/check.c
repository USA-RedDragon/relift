#include <relift/arm64/abi.h>
#include <stdio.h>
#include <stdlib.h>

extern const rl_fn cases[65536];
uint64_t teak_regs[57];
static unsigned target, accesses, word;
void teak_check_minus_modulo(unsigned unsupported) { if (unsupported) abort(); }
static unsigned access_bus(unsigned address, unsigned writing) {
    unsigned op, addr, data;
    if (!accesses || scanf("%u%u%u", &op, &addr, &data) != 3) abort();
    if (op != writing || addr != address) {
        fprintf(stderr, "%04x bus expected %u:%04x got %u:%04x\n", word, op, addr, writing, address);
        abort();
    }
    --accesses;
    return data;
}
uint16_t teak_program_read(uint32_t addr) { return (uint16_t)access_bus(addr, 2); }
void teak_program_write(uint32_t addr, uint16_t value) {
    if (access_bus(addr, 3) != value) abort();
}
uint16_t teak_data_read(uint16_t addr) { return (uint16_t)access_bus(addr, 0); }
void teak_data_write(uint16_t addr, uint16_t value) {
    if (access_bus(addr, 1) != value) { fprintf(stderr, "%04x write mismatch\n", word); abort(); }
}
uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { (void)mem; target = c->pc; return RL_OK; }
uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }
_Noreturn void rl_bad_resume(rl_ctx *c, uint8_t *mem, uint64_t fn) { (void)c; (void)mem; (void)fn; abort(); }
void rl_preempt(rl_ctx *c) { (void)c; abort(); }

int main(void) {
    unsigned rows = 0;
    static uint8_t mem[16];
    while (scanf("%u", &word) == 1) {
        if (word > 65535 || !cases[word]) return 1;
        rl_ctx c = {0};
        enum { slots = 57 };
        unsigned long long values[2 * slots + 1];
        for (unsigned i = 0; i < 2 * slots + 1; i++) if (scanf("%llu", &values[i]) != 1) return 2;
        for (unsigned i = 0; i < slots; i++) teak_regs[i] = values[i];
        if (scanf("%u", &accesses) != 1) return 5;
        target = 0;
        if (cases[word](&c, mem) != RL_OK || target != values[2 * slots]) return 3;
        for (unsigned i = 0; i < slots; i++) {
            if (teak_regs[i] != values[slots + i]) {
                fprintf(stderr, "%04x slot %u: expected %llu, got %llu\n", word, i, values[slots+i], (unsigned long long)teak_regs[i]);
                return 4;
            }
        }
        if (accesses) return 6;
        ++rows;
    }
    printf("%u random states compared\n", rows);
    return rows != 136136;
}
