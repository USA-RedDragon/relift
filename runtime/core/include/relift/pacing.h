/** @file relift/pacing.h
 * @brief Host-neutral player pacing decisions. Callers own clocks, sleep and guest work.
 */
#ifndef RELIFT_PACING_H
#define RELIFT_PACING_H

#include <relift/audio.h>

/** @brief Poll in 1 ms only while more than three nominal 60 Hz frames of PCM are queued. */
static inline uint64_t rl_pacing_audio_wait_ns(bool quit, uint32_t queued_frames, uint32_t sample_rate_hz)
{
    return !quit && queued_frames > 3u * sample_rate_hz / 60u ? 1000000ull : 0;
}

/** @brief Sample the output once per poll, never after the caller observed quit. */
static inline uint64_t rl_pacing_audio_wait(bool quit, rl_audio_out *out, uint32_t sample_rate_hz)
{
    return rl_pacing_audio_wait_ns(quit, quit ? 0 : rl_audio_queued(out), sample_rate_hz);
}

typedef struct rl_pacing_frame_clock {
    uint64_t deadline_ns;
    uint32_t remainder, denominator;
} rl_pacing_frame_clock;

/** @brief Advance a zero-initialized deadline by numerator_ns/denominator; denominator must be nonzero.
 * Keep sub-nanosecond phase across frames instead of rounding each frame. A change of denominator
 * starts a new fractional phase but does not discard the existing presentation deadline.
 * Re-anchor only when strictly more than four intervals late. Zero return means no sleep.
 */
static inline uint64_t rl_pacing_frame_wait_ratio_ns(rl_pacing_frame_clock *clock, uint64_t now_ns,
                                                      uint64_t numerator_ns, uint32_t denominator)
{
    if (clock->denominator != denominator) {
        clock->denominator = denominator;
        clock->remainder = 0;
    }
    uint64_t interval = numerator_ns / denominator;
    uint64_t fraction = numerator_ns % denominator + clock->remainder;
    if (fraction >= denominator) {
        interval++;
        fraction -= denominator;
    }
    clock->remainder = (uint32_t)fraction;
    if (!clock->deadline_ns || now_ns > clock->deadline_ns + 4 * interval)
        clock->deadline_ns = now_ns;
    clock->deadline_ns += interval;
    return clock->deadline_ns > now_ns ? clock->deadline_ns - now_ns : 0;
}

/** @brief Compatibility entry point for callers that only supply whole nanoseconds. */
static inline uint64_t rl_pacing_frame_wait_ns(uint64_t *deadline_ns, uint64_t now_ns, uint64_t interval_ns)
{
    rl_pacing_frame_clock clock = {.deadline_ns = *deadline_ns};
    uint64_t wait = rl_pacing_frame_wait_ratio_ns(&clock, now_ns, interval_ns, 1u);
    *deadline_ns = clock.deadline_ns;
    return wait;
}

/** @brief Index of the latest boundary at or before elapsed_ns on a fixed rational grid.
 * Boundary i is floor(i * numerator_ns / denominator). Downward rounding of a
 * fractional boundary still makes it visible in that nanosecond. The period
 * must be at least one nanosecond and the denominator nonzero.
 */
static inline uint64_t rl_pacing_period_index_ns(uint64_t elapsed_ns, uint64_t numerator_ns, uint32_t denominator)
{
    return (uint64_t)(((rl_u128)elapsed_ns * denominator + denominator - 1u) / numerator_ns);
}

/** @brief Elapsed nanoseconds of boundary index on the same rational grid. */
static inline uint64_t rl_pacing_period_elapsed_ns(uint64_t index, uint64_t numerator_ns, uint32_t denominator)
{
    return (uint64_t)((rl_u128)index * numerator_ns / denominator);
}

/** @brief Boundary of a fixed presentation clock, not an accumulated simulation deadline.
 * With next=true, ask for the strictly following boundary even when now is on it.
 * The caller supplies a nonzero period. Keep elapsed time unsigned as on the host clock.
 */
static inline uint64_t rl_pacing_period_boundary_ns(uint64_t epoch_ns, uint64_t now_ns, uint64_t period_ns, bool next)
{
    return epoch_ns + ((now_ns - epoch_ns) / period_ns + next) * period_ns;
}

#endif
