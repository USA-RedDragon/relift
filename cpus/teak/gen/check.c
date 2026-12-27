#include <relift/arm64/abi.h>
#include <stdio.h>
#include <stdlib.h>

extern const rl_fn cases[65536];
uint64_t teak_regs[47];
static unsigned target, access_kind, access_addr, data;
uint16_t teak_data_read(uint16_t addr) {
    if ((access_kind != 1 && access_kind != 3) || addr != access_addr) abort();
    access_kind &= 2;
    return (uint16_t)data;
}
void teak_data_write(uint16_t addr, uint16_t value) {
    if (access_kind != 2 || addr != access_addr) abort();
    access_kind = 0;
    data = value;
}
uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { (void)mem; target = c->pc; return RL_OK; }
uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }
_Noreturn void rl_bad_resume(rl_ctx *c, uint8_t *mem, uint64_t fn) { (void)c; (void)mem; (void)fn; abort(); }
void rl_preempt(rl_ctx *c) { (void)c; abort(); }

int main(void) {
    unsigned word, rows = 0;
    static uint8_t mem[16];
    while (scanf("%u", &word) == 1) {
        if (word > 65535 || !cases[word]) return 1;
        rl_ctx c = {0};
        enum { slots = 47 };
        unsigned long long values[2 * slots + 1];
        for (unsigned i = 0; i < 2 * slots + 1; i++) if (scanf("%llu", &values[i]) != 1) return 2;
        for (unsigned i = 0; i < slots; i++) teak_regs[i] = values[i];
        unsigned after;
        if (scanf("%u%u%u%u", &access_kind, &access_addr, &data, &after) != 4) return 5;
        target = 0;
        if (cases[word](&c, mem) != RL_OK || target != values[2 * slots]) return 3;
        for (unsigned i = 0; i < slots; i++) {
            if (teak_regs[i] != values[slots + i]) {
                fprintf(stderr, "%04x slot %u: expected %llu, got %llu\n", word, i, values[slots+i], (unsigned long long)teak_regs[i]);
                return 4;
            }
        }
        if (access_kind || data != after) return 6;
        ++rows;
    }
    printf("%u random states compared\n", rows);
    return rows != 51336;
}
