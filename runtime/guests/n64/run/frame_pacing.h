#ifndef RELIFT_N64_FRAME_PACING_H
#define RELIFT_N64_FRAME_PACING_H

#include "n64.h"

#include <relift/pacing.h>

static inline uint64_t n64_frame_wait(rl_pacing_frame_clock *clock, uint64_t now_ns, uint64_t cycles)
{
    return rl_pacing_frame_wait_ratio_ns(clock, now_ns, cycles * 1000000000ull, RL_N64_HZ);
}

#endif
