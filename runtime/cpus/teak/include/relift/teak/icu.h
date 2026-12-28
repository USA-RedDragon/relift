#ifndef RELIFT_TEAK_ICU_H
#define RELIFT_TEAK_ICU_H

#include <relift/teak/sequence.h>
#include <stdbool.h>

enum { RL_TEAK_STT2 = 45 };

typedef struct {
    uint16_t request;
    uint16_t routes[4];
    uint32_t vectors[16];
    uint16_t pending;
    uint32_t pending_vector;
    uint32_t vector;
} rl_teak_icu;

static inline void rl_teak_icu_trigger(rl_teak_icu *icu, uint16_t sources) {
    icu->request |= sources;
    for (unsigned line = 0; line < 3; ++line) {
        if (sources & icu->routes[line]) icu->pending |= (uint16_t)(1u << line);
    }
    uint16_t vectored = sources & icu->routes[3];
    for (unsigned source = 0; source < 16; ++source) {
        if (vectored & (1u << source)) {
            icu->pending |= 8;
            icu->pending_vector = icu->vectors[source];
        }
    }
}

static inline void rl_teak_icu_latch(rl_teak_icu *icu, uint64_t *regs) {
    regs[RL_TEAK_STT2] |= icu->pending;
    if (icu->pending & 8) icu->vector = icu->pending_vector;
    icu->pending = 0;
}

static inline bool rl_teak_icu_mmio(rl_teak_icu *icu, uint16_t offset, bool write, uint16_t *word) {
    if (offset & 1) return false;
    switch (offset) {
    case 0x200:
        if (write) return false;
        *word = icu->request;
        return true;
    case 0x202:
        if (write) icu->request &= (uint16_t)~*word;
        else *word = 0;
        return true;
    case 0x204:
        if (write) rl_teak_icu_trigger(icu, *word);
        else *word = 0;
        return true;
    default:
        break;
    }
    if (offset >= 0x206 && offset <= 0x20c) {
        uint16_t *route = &icu->routes[(offset - 0x206) / 2];
        if (write) *route = *word;
        else *word = *route;
        return true;
    }
    if (offset < 0x212 || offset > 0x250) return false;
    uint32_t *vector = &icu->vectors[(offset - 0x212) / 4];
    unsigned shift = (offset & 2) ? 16 : 0;
    uint32_t mask = shift ? 0x8003 : 0xffff;
    if (write) *vector = (*vector & ~(mask << shift)) | ((*word & mask) << shift);
    else *word = (uint16_t)(*vector >> shift);
    return true;
}

#endif
