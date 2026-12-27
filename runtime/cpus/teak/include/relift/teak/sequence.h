#ifndef RELIFT_TEAK_SEQUENCE_H
#define RELIFT_TEAK_SEQUENCE_H

#include <stdint.h>

enum {
    RL_TEAK_REPC = 22,
    RL_TEAK_LC = 40,
    RL_TEAK_STT2 = 45,
    RL_TEAK_REP = 86,
    RL_TEAK_LOOP0 = 87,
    RL_TEAK_LOOP1 = 90,
    RL_TEAK_SLOTS = 102
};

static inline uint32_t rl_teak_sequence(uint64_t *regs, uint32_t next) {
    if (regs[RL_TEAK_REP]) {
        if (regs[RL_TEAK_REPC]) {
            --regs[RL_TEAK_REPC];
            --next;
        } else {
            regs[RL_TEAK_REP] = 0;
        }
    }
    unsigned status = (unsigned)regs[RL_TEAK_STT2];
    unsigned depth = (status >> 12) & 7;
    if ((status & 0x8000) && depth && depth <= 4) {
        unsigned base = depth == 1 ? RL_TEAK_LOOP0 : RL_TEAK_LOOP1 + (depth - 2) * 4;
        unsigned high = (unsigned)regs[base + 2];
        unsigned end = (unsigned)regs[base + 1] | ((high & 0x300) << 8);
        if (end + 1 == next) {
            unsigned count = depth == 1 ? RL_TEAK_LC : base + 3;
            if (regs[count]) {
                --regs[count];
                next = (unsigned)regs[base] | ((high & 3) << 16);
            } else {
                --depth;
                regs[RL_TEAK_STT2] = (status & 0xfff) | (depth ? 0x8000 | (depth << 12) : 0);
            }
        }
    }
    return next & 0x3ffff;
}

#endif
