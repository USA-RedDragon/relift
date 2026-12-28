#ifndef RELIFT_TEAK_SEQUENCE_H
#define RELIFT_TEAK_SEQUENCE_H

#include <stdint.h>

enum {
    RL_TEAK_PRPAGE = 14,
    RL_TEAK_SLOTS = 102
};

static inline const char *rl_teak_fetch(const uint64_t *regs, uint32_t pc, unsigned interrupt_pending,
                                        uint32_t *address) {
    if (interrupt_pending) return "teak.interrupt.pending";
    if (pc > 0x3ffff) return "teak.fetch.pc-range";
    if (regs[RL_TEAK_PRPAGE] > 15) return "teak.fetch.page-range";
    *address = (uint32_t)regs[RL_TEAK_PRPAGE] << 18 | pc;
    return 0;
}

#endif
