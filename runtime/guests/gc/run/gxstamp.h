/** @file gxstamp.h
 * @brief The GPU's write stamps across both Wii memory banks.
 */
#ifndef RELIFT_GC_GXSTAMP_H
#define RELIFT_GC_GXSTAMP_H
#include "core.h"
#include "gc.h"

typedef struct rl_gc_gx_stamps {
    rl_wstamp *mem1, *mem2;
} rl_gc_gx_stamps;

static inline uint64_t rl_gc_gx_stamp(void *user, uint32_t addr, uint32_t len)
{
    rl_gc_gx_stamps *w = user;
    uint64_t off = addr & 0x3fffffffu;
    if (off >= RL_GC_MEM2_PHYS) {
        off -= RL_GC_MEM2_PHYS;
        if (off >= RL_GC_MEM2_SIZE || len > RL_GC_MEM2_SIZE - off || !w->mem2)
            return 0;
        return rl_wstamp_arm(w->mem2, RL_GC_MEM2_CACHED + off, len);
    }
    if (off >= RL_GC_MEM1_SIZE || len > RL_GC_MEM1_SIZE - off || !w->mem1)
        return 0;
    return rl_wstamp_arm(w->mem1, RL_GC_MEM1_CACHED + off, len);
}
#endif
