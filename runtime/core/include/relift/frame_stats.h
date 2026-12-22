#ifndef RELIFT_FRAME_STATS_H
#define RELIFT_FRAME_STATS_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct rl_frame_percentiles {
    uint64_t median, p95, p99, worst;
} rl_frame_percentiles;

static inline rl_frame_percentiles rl_frame_percentiles_ns(const uint64_t *deltas, size_t n)
{
    size_t q = n / 100, r = n % 100;
    rl_frame_percentiles result = {deltas[n / 2], deltas[q * 95 + r * 95 / 100],
                                   deltas[q * 99 + r * 99 / 100], deltas[n - 1]};
    return result;
}

#define RL_FRAME_STATS_WINDOW 65536u

typedef struct rl_frame_stats {
    uint64_t every, first_frame, first_wall, first_process, first_thread, last_wall;
    uint32_t count;
    bool configured, first_cpu;
    uint64_t deltas[RL_FRAME_STATS_WINDOW];
} rl_frame_stats;

#ifdef __cplusplus
extern "C" {
#endif

RL_RUNTIME_API void rl_frame_stats_tick(rl_frame_stats *stats, uint64_t frame);

#ifdef __cplusplus
}
#endif

#endif
