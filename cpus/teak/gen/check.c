#include <relift/arm64/abi.h>
#include <stdio.h>
#include <stdlib.h>

extern const rl_fn cases[65536];
static unsigned target;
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
        enum { slots = 25 };
        unsigned values[2 * slots + 1];
        for (unsigned i = 0; i < 2 * slots + 1; i++) if (scanf("%u", &values[i]) != 1) return 2;
        for (unsigned i = 0; i < slots; i++) c.x[i] = values[i];
        target = 0;
        if (cases[word](&c, mem) != RL_OK || target != word * 2 + values[2 * slots]) return 3;
        for (unsigned i = 0; i < slots; i++) {
            if (c.x[i] != values[slots + i]) {
                fprintf(stderr, "%04x slot %u: expected %u, got %llu\n", word, i, values[slots+i], (unsigned long long)c.x[i]);
                return 4;
            }
        }
        ++rows;
    }
    printf("%u random states compared\n", rows);
    return rows != 22984;
}
