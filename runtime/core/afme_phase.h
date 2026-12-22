/** @file afme_phase.h
 * @brief One prediction per rendered frame, targeting half of the smoothed game period after it.
 */
#ifndef RELIFT_AFME_PHASE_H
#define RELIFT_AFME_PHASE_H
#include <stdint.h>

static inline float rl_afme_scale(int64_t gap, int64_t period, uint32_t shown)
{
    if (gap <= 0 || gap >= 100000000 || period <= 0 || period > 2 * gap || shown < 2)
        return 0;
    return (float)period / (2.0f * (float)gap);
}
#endif
