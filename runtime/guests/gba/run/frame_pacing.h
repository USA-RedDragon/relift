#ifndef RELIFT_GBA_FRAME_PACING_H
#define RELIFT_GBA_FRAME_PACING_H

#include "gba.h"

#include <relift/pacing.h>

static inline uint64_t gba_frame_wait(rl_pacing_frame_clock *clock, uint64_t now_ns)
{
    return rl_pacing_frame_wait_ratio_ns(clock, now_ns, RL_GBA_FRAME_CYCLES * 1000000000ull, RL_GBA_HZ);
}

#endif
