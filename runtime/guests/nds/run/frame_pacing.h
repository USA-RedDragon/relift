#ifndef RELIFT_NDS_FRAME_PACING_H
#define RELIFT_NDS_FRAME_PACING_H

#include "nds.h"

#include <relift/pacing.h>

static inline uint64_t nds_frame_wait(rl_pacing_frame_clock *clock, uint64_t now_ns)
{
    return rl_pacing_frame_wait_ratio_ns(clock, now_ns, RL_NDS_FRAME_TICKS * 1000000000ull, RL_NDS_TICK_HZ);
}

#endif
