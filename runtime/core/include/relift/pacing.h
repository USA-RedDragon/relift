/** @file relift/pacing.h
 * @brief Host-neutral player pacing decisions. Callers own clocks, sleep and guest work.
 */
#ifndef RELIFT_PACING_H
#define RELIFT_PACING_H

#include <assert.h>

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

/** @brief Wait after the caller's deadline until only frames submitted since draining began remain. */
static inline bool rl_pacing_audio_drained(rl_audio_out *out, uint64_t newer_frames)
{
    return rl_audio_queued(out) <= newer_frames;
}

/** @brief Budget a drain from the observed backlog and nominal time left, plus a device-stall margin. */
static inline uint64_t rl_pacing_audio_drain_budget(rl_audio_out *out, uint32_t rate, uint64_t nominal_ns)
{
    uint64_t queued_ns = (UINT64_C(1000000000) * rl_audio_queued(out) + rate - 1) / rate;
    uint64_t play_ns = queued_ns > nominal_ns ? queued_ns : nominal_ns;
    return (play_ns > UINT64_C(2000000000) ? UINT64_C(2000000000) : play_ns) + UINT64_C(250000000);
}

#ifdef __SIZEOF_INT128__
typedef rl_u128 rl_pacing_fraction;
#else
typedef uint64_t rl_pacing_fraction;
#endif

typedef struct rl_pacing_frame_clock {
    uint64_t deadline_ns;
    rl_pacing_fraction remainder, denominator;
} rl_pacing_frame_clock;

/** @brief Increase a zero-initialized deadline by numerator_ns/denominator.
 * Keep the exact sub-nanosecond phase as a rational, even on rate changes.
 * The denominator must be nonzero and the LCM of denominators with nonzero
 * fractional contributions must fit in rl_pacing_fraction (64 bits on PPC32; enough for two uint32_t rates).
 * Re-anchor only when strictly more than recovery_ns late, or four intervals
 * when recovery_ns is zero. Zero return means no sleep.
 */
static inline uint64_t rl_pacing_frame_wait_bounded_ns(rl_pacing_frame_clock *clock, uint64_t now_ns,
                                                       uint64_t numerator_ns, uint32_t denominator, uint64_t recovery_ns)
{
    uint64_t interval = numerator_ns / denominator;
    uint32_t fraction = (uint32_t)(numerator_ns % denominator);
    if (fraction) {
        if (!clock->remainder) {
            clock->denominator = denominator;
            clock->remainder = fraction;
        } else {
            rl_pacing_fraction add = fraction;
            /* Expand both fractions to the LCM. Once the clock has seen both
             * modes, switching between them no longer changes its timebase. */
            if (clock->denominator != denominator) {
                uint32_t a = denominator, b = (uint32_t)(clock->denominator % denominator);
                while (b) {
                    uint32_t r = a % b;
                    a = b;
                    b = r;
                }
                uint32_t scale = denominator / a;
                assert(clock->denominator <= ~(rl_pacing_fraction)0 / scale);
                clock->denominator *= scale;
                clock->remainder *= scale;
                add *= clock->denominator / denominator;
            }
            /* Check for a carry before adding so the sum cannot overflow. */
            if (clock->remainder >= clock->denominator - add) {
                clock->remainder -= clock->denominator - add;
                interval++;
            } else {
                clock->remainder += add;
            }
        }
    } else if (!clock->denominator) {
        clock->denominator = 1;
    }
    if (!clock->deadline_ns || now_ns > clock->deadline_ns + (recovery_ns ? recovery_ns : 4 * interval))
        clock->deadline_ns = now_ns;
    clock->deadline_ns += interval;
    return clock->deadline_ns > now_ns ? clock->deadline_ns - now_ns : 0;
}

/** @brief Keep the default four-interval re-anchor for callers without a recovery budget. */
static inline uint64_t rl_pacing_frame_wait_ratio_ns(rl_pacing_frame_clock *clock, uint64_t now_ns,
                                                      uint64_t numerator_ns, uint32_t denominator)
{
    return rl_pacing_frame_wait_bounded_ns(clock, now_ns, numerator_ns, denominator, 0);
}

/** @brief While catching up, leave three quarters of a picture between handoffs.
 * After a missed picture, leave the same gap from the end of the stall.
 * Feed the audio before this wait so that recovery cannot starve the device.
 */
static inline uint64_t rl_pacing_recovery_wait_ns(const rl_pacing_frame_clock *clock, uint64_t now_ns,
                                                 uint64_t last_ns, uint64_t picture_ns)
{
    if (!last_ns)
        return 0;
    if (now_ns > clock->deadline_ns + picture_ns && now_ns > last_ns + 2 * picture_ns)
        last_ns = now_ns;
    uint64_t earliest = last_ns + picture_ns * 3 / 4;
    return earliest > now_ns ? earliest - now_ns : 0;
}

/** @brief Index of the latest boundary at or before elapsed_ns on a fixed rational grid.
 * Boundary i is floor(i * numerator_ns / denominator). Downward rounding of a
 * fractional boundary still makes it visible in that nanosecond. The period
 * must be at least one nanosecond and the denominator nonzero.
 */
static inline uint64_t rl_pacing_period_index_ns(uint64_t elapsed_ns, uint64_t numerator_ns, uint32_t denominator)
{
    return rl_muladddiv64(elapsed_ns, denominator, denominator - 1u, numerator_ns);
}

/** @brief Elapsed nanoseconds of boundary index on the same rational grid. */
static inline uint64_t rl_pacing_period_elapsed_ns(uint64_t index, uint64_t numerator_ns, uint32_t denominator)
{
    return rl_muldiv64(index, numerator_ns, denominator);
}

#endif
