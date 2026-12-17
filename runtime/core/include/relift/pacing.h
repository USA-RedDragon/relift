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

/** @brief Advance an accumulated deadline (zero means unset) by the current frame interval.
 * Re-anchor only when strictly more than four of those intervals late. A zero
 * return means no sleep; a zero interval is valid and still updates the deadline.
 */
static inline uint64_t rl_pacing_frame_wait_ns(uint64_t *deadline_ns, uint64_t now_ns, uint64_t interval_ns)
{
    if (!*deadline_ns || now_ns > *deadline_ns + 4 * interval_ns)
        *deadline_ns = now_ns;
    *deadline_ns += interval_ns;
    return *deadline_ns > now_ns ? *deadline_ns - now_ns : 0;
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
