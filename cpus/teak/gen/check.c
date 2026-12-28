#include <relift/arm64/abi.h>
#include <relift/teak/icu.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const rl_fn cases[65539];
uint32_t teak_irq_return, teak_irq_vector;
uint64_t teak_regs[RL_TEAK_SLOTS];
static unsigned target, accesses, word;
void teak_check_loop(unsigned invalid) { if (invalid) abort(); }
void teak_check_minus_modulo(unsigned unsupported) { if (unsupported) { fprintf(stderr,"%04x unsupported modulo\n",word); abort(); } }
static unsigned access_bus(unsigned address, unsigned writing) {
    unsigned op, addr, data;
    if (!accesses || scanf("%u%u%u", &op, &addr, &data) != 3) { fprintf(stderr,"%04x unexpected %u:%x\n",word,writing,address); abort(); }
    if (op != writing || addr != address) {
        fprintf(stderr, "%04x bus expected %u:%04x got %u:%04x\n", word, op, addr, writing, address);
        abort();
    }
    --accesses;
    return data;
}
uint16_t teak_program_read(uint32_t addr) { return (uint16_t)access_bus(addr, 2); }
void teak_program_write(uint32_t addr, uint16_t value) {
    if (access_bus(addr, 3) != value) { fprintf(stderr,"%04x program write mismatch\n",word); abort(); }
}
uint16_t teak_data_read(uint16_t addr) { return (uint16_t)access_bus(addr, 0); }
void teak_data_write(uint16_t addr, uint16_t value) {
    if (access_bus(addr, 1) != value) { fprintf(stderr, "%04x write mismatch\n", word); abort(); }
}
uint16_t teak_read_if(unsigned active, uint16_t addr) { return active ? teak_data_read(addr) : 0; }
void teak_store_if(unsigned active, uint16_t addr, uint16_t value) {
    if (active) teak_data_write(addr, value);
}
uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { (void)mem; target = c->pc; return RL_OK; }
uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }
_Noreturn void rl_bad_resume(rl_ctx *c, uint8_t *mem, uint64_t fn) { (void)c; (void)mem; (void)fn; fprintf(stderr,"%04x bad resume\n",word); abort(); }
void rl_preempt(rl_ctx *c) { (void)c; fprintf(stderr,"%04x preempt\n",word); abort(); }

int main(void) {
    unsigned rows = 0, paged = 0;
    static uint8_t mem[16];
    while (scanf("%u", &word) == 1) {
        if (word > 65537 || !cases[word]) return 1;
        unsigned lines, vector;
        if (scanf("%u%u", &lines, &vector) != 2) return 11;
        rl_ctx c = {0};
        enum { slots = 102 };
        unsigned long long values[2 * slots + 1];
        for (unsigned i = 0; i < 2 * slots + 1; i++) if (scanf("%llu", &values[i]) != 1) return 2;
        for (unsigned i = 0; i < slots; i++) teak_regs[i] = values[i];
        if (scanf("%u", &accesses) != 1) return 5;
        target = 0;
        rl_teak_icu icu = {0};
        if (lines) {
            uint16_t source = 0x4000;
            uint16_t hi = (uint16_t)(vector >> 16) | 0x7ffc, lo = (uint16_t)vector;
            for (unsigned line = 0; line < 4; ++line) {
                if (lines & (1u << line)) {
                    if (!rl_teak_icu_mmio(&icu, 0x206 + line * 2, true, &source)) return 12;
                }
            }
            if (!rl_teak_icu_mmio(&icu, 0x24a, true, &hi) || !rl_teak_icu_mmio(&icu, 0x24c, true, &lo)) return 13;
            if (!rl_teak_icu_mmio(&icu, 0x204, true, &source)) return 14;
            uint16_t value = 0;
            if (!rl_teak_icu_mmio(&icu, 0x200, false, &value) || value != source) return 15;
            if (!rl_teak_icu_mmio(&icu, 0x202, true, &source) || icu.request) return 16;
        }
        rl_teak_icu_latch(&icu, teak_regs);
        if (cases[word](&c, mem) != RL_OK) return 17;
        if (teak_regs[RL_TEAK_STT2] & 15) {
            teak_irq_return = target;
            teak_irq_vector = icu.vector;
            if (cases[65538](&c, mem) != RL_OK) return 18;
        }
        if (target != values[2 * slots]) { fprintf(stderr,"%04x pc expected %llu got %u\n",word,values[2*slots],target); return 3; }
        for (unsigned i = 0; i < slots; i++) {
            if (teak_regs[i] != values[slots + i]) {
                fprintf(stderr, "%04x slot %u: expected %llu, got %llu\n", word, i, values[slots+i], (unsigned long long)teak_regs[i]);
                return 4;
            }
        }
        if (accesses) return 6;
        if (word == 0x5dd1) {
            uint32_t address = 0;
            if (rl_teak_fetch(teak_regs, target, 0, &address) || address != 0x40001) return 7;
            if (strcmp(rl_teak_fetch(teak_regs, target, 1, &address), "teak.interrupt.pending")) return 8;
            if (strcmp(rl_teak_fetch(teak_regs, 0x40000, 0, &address), "teak.fetch.pc-range")) return 9;
            teak_regs[RL_TEAK_PRPAGE] = 0xa55a;
            if (strcmp(rl_teak_fetch(teak_regs, target, 0, &address), "teak.fetch.page-range")) return 10;
            ++paged;
        }
        ++rows;
    }
    printf("%u states compared\n", rows);
    return rows != 147787 || paged != 8;
}