#ifndef RELIFT_TEAK_ICU_H
#define RELIFT_TEAK_ICU_H

#include <relift/teak/sequence.h>
#include <stdbool.h>

enum { RL_TEAK_STT2 = 45 };

typedef struct {
    uint16_t request, disable, edge, invert, aux[2];
    uint16_t manual, pipeline[3], active, signals;
    bool sampled;
    uint16_t routes[4];
    uint32_t vectors[16];
    uint16_t pending;
    uint32_t vector;
} rl_teak_icu;

static inline void rl_teak_icu_raise(rl_teak_icu *icu, uint16_t sources) {
    icu->request |= sources;
    for (unsigned line = 0; line < 3; ++line) {
        if (sources & icu->routes[line]) icu->pending |= (uint16_t)(1u << line);
    }
    uint16_t vectored = sources & icu->routes[3];
    for (unsigned source = 0; source < 16; ++source) {
        if (vectored & (1u << source)) {
            icu->pending |= 8;
            icu->vector = icu->vectors[source];
        }
    }
}

static inline void rl_teak_icu_reset_sampled(rl_teak_icu *icu) {
    *icu = (rl_teak_icu){.sampled = true, .edge = 0x2000, .invert = 0x2000, .active = 0x2000};
    for (unsigned i = 0; i < 16; ++i) icu->vectors[i] = 0x3fc00;
}

static inline void rl_teak_icu_sample(rl_teak_icu *icu, uint16_t signals) {
    icu->signals = signals;
    uint16_t state = ((signals ^ icu->invert) | icu->pipeline[2]) & ~icu->disable;
    rl_teak_icu_raise(icu, state & ~icu->active);
    icu->active = state;
}

static inline void rl_teak_icu_trigger(rl_teak_icu *icu, uint16_t sources) {
    if (!icu->sampled) {
        rl_teak_icu_raise(icu, sources);
        return;
    }
    uint16_t held = icu->signals;
    rl_teak_icu_sample(icu, held | sources);
    rl_teak_icu_sample(icu, held);
}

static inline void rl_teak_icu_tick(rl_teak_icu *icu) {
    if (!icu->sampled) return;
    icu->pipeline[2] = icu->pipeline[1];
    icu->pipeline[1] = icu->pipeline[0];
    icu->pipeline[0] = icu->manual;
    rl_teak_icu_sample(icu, icu->signals);
}

static inline void rl_teak_icu_latch(rl_teak_icu *icu, uint64_t *regs) {
    regs[RL_TEAK_STT2] |= icu->pending;
    icu->pending = 0;
}

static inline bool rl_teak_icu_mmio(rl_teak_icu *icu, uint16_t offset, bool write, uint16_t *word) {
    if (offset & 1) return false;
    if (!icu->sampled && (offset == 0x20e || offset == 0x210 || offset >= 0x252)) return false;
    if (offset >= 0x258 && offset <= 0x27e) offset = 0x200;
    switch (offset) {
    case 0x200:
        if (write) return false;
        *word = icu->request;
        return true;
    case 0x202:
        if (write && !icu->sampled) icu->request &= (uint16_t)~*word;
        else if (write) icu->request &= (uint16_t)(~*word | (icu->active & ~icu->edge));
        else *word = 0;
        return true;
    case 0x204:
        if (icu->sampled) {
            if (write) icu->manual = *word;
            else *word = icu->manual;
        } else if (write) rl_teak_icu_trigger(icu, *word);
        else *word = 0;
        return true;
    case 0x20e:
        if (write) icu->edge = *word;
        else *word = icu->edge;
        return true;
    case 0x210:
    case 0x252: {
        uint16_t *reg = offset == 0x210 ? &icu->invert : &icu->disable;
        if (write) {
            *reg = *word;
            rl_teak_icu_sample(icu, icu->signals);
        } else *word = *reg;
        return true;
    }
    case 0x254:
    case 0x256:
        if (write) icu->aux[(offset - 0x254) / 2] = *word & 0x5555;
        else *word = icu->aux[(offset - 0x254) / 2];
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
