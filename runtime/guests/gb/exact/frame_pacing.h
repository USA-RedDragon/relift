#ifndef RELIFT_GB_FRAME_PACING_H
#define RELIFT_GB_FRAME_PACING_H

#include "../gbdev_abi.h"

#include <relift/pacing.h>

static inline uint64_t gb_frame_wait(rl_pacing_frame_clock *clock, uint64_t now_ns, uint32_t dot_hz)
{
    return rl_pacing_frame_wait_ratio_ns(clock, now_ns, RLGBD_FRAME_DOTS * 1000000000ull, dot_hz);
}

#endif
