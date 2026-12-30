#ifndef RELIFT_ORBIS_PS_DESC_RECORD_H
#define RELIFT_ORBIS_PS_DESC_RECORD_H

#include <stdint.h>

typedef enum rl_ps_desc_state {
    RL_PS_DESC_UNKNOWN = 0, RL_PS_DESC_READY = 1, RL_PS_DESC_INVALID = 2
} rl_ps_desc_state;

/** @brief Common six words of binding 136 image and buffer records. Zero the payload separately for UNKNOWN. */
static inline void rl_ps_desc_write(uint32_t out[6], rl_ps_desc_state state, uint64_t epoch,
                                    uint32_t attempt, uint32_t node, uint32_t version)
{
    out[0] = state;
    out[1] = state ? (uint32_t)epoch : 0;
    out[2] = state ? (uint32_t)(epoch >> 32) : 0;
    out[3] = state ? attempt : 0;
    out[4] = state ? node : 0;
    out[5] = state ? version : 0;
}

#endif
