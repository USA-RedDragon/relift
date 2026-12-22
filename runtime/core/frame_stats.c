#include "core.h"

#include <relift/frame_stats.h>
#include <relift/input.h>
#include <relift/settings.h>

#include <stdlib.h>
#include <time.h>

static bool cpu_sample(uint64_t *process, uint64_t *thread)
{
#if defined(CLOCK_PROCESS_CPUTIME_ID) && defined(CLOCK_THREAD_CPUTIME_ID)
    struct timespec p, h;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &p) || clock_gettime(CLOCK_THREAD_CPUTIME_ID, &h))
        return false;
    *process = (uint64_t)p.tv_sec * 1000000000ull + (uint64_t)p.tv_nsec;
    *thread = (uint64_t)h.tv_sec * 1000000000ull + (uint64_t)h.tv_nsec;
    return true;
#else
    (void)process;
    (void)thread;
    return false;
#endif
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

void rl_frame_stats_tick(rl_frame_stats *stats, uint64_t frame)
{
    if (!stats->configured) {
        int64_t v = rl_setting_int("stats.every");
        stats->every = v > 0 ? (uint64_t)v : 0;
        if (stats->every > RL_FRAME_STATS_WINDOW)
            stats->every = RL_FRAME_STATS_WINDOW;
        stats->configured = true;
    }
    if (!stats->every)
        return;

    uint64_t t = rl_clock_ns(), p = 0, h = 0;
    bool cpu = cpu_sample(&p, &h);
    if (stats->last_wall && stats->count < RL_FRAME_STATS_WINDOW)
        stats->deltas[stats->count++] = t - stats->last_wall;
    stats->last_wall = t;
    if (stats->first_frame && frame - stats->first_frame < stats->every)
        return;

    if (stats->first_frame && t > stats->first_wall) {
        double s = (double)(t - stats->first_wall) / 1e9, nf = (double)(frame - stats->first_frame);
        uint32_t n = stats->count;
        uint64_t *dt = stats->deltas;
        if (n) {
            qsort(dt, n, sizeof dt[0], cmp_u64);
            rl_frame_percentiles ns = rl_frame_percentiles_ns(dt, n);
            rl_log(RL_LOG_INFO, "stats",
                   "frames %llu-%llu: frame time median %.2f p95 %.2f p99 %.2f worst %.2f ms",
                   (unsigned long long)stats->first_frame, (unsigned long long)frame, (double)ns.median / 1e6,
                   (double)ns.p95 / 1e6, (double)ns.p99 / 1e6, (double)ns.worst / 1e6);
        }
        if (cpu && stats->first_cpu) {
            rl_log(RL_LOG_INFO, "stats",
                   "frames %llu-%llu: %.2f frames/s, process %.2f cores, presenting thread %.3f ms per frame, memory %llu MiB, "
                   "host input %llu events",
                   (unsigned long long)stats->first_frame, (unsigned long long)frame, nf / s,
                   (double)(p - stats->first_process) / 1e9 / s, (double)(h - stats->first_thread) / 1e6 / nf,
                   (unsigned long long)(rl_os_memory_bytes() >> 20),
                   (unsigned long long)rl_input_host_events(RL_INPUT_HOST_KINDS));
        } else {
            rl_log(RL_LOG_INFO, "stats",
                   "frames %llu-%llu: %.2f frames/s, process unavailable, presenting thread unavailable, memory %llu MiB, "
                   "host input %llu events",
                   (unsigned long long)stats->first_frame, (unsigned long long)frame, nf / s,
                   (unsigned long long)(rl_os_memory_bytes() >> 20),
                   (unsigned long long)rl_input_host_events(RL_INPUT_HOST_KINDS));
        }
        stats->count = 0;
    }
    stats->first_wall = t;
    stats->first_process = p;
    stats->first_thread = h;
    stats->first_cpu = cpu;
    stats->first_frame = frame;
}
