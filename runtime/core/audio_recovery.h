/** @file audio_recovery.h
 * @brief Rate steering after a playback device misses pulls.
 */
#ifndef RL_AUDIO_RECOVERY_H
#define RL_AUDIO_RECOVERY_H

#include <relift/audio.h>

typedef struct rl_audio_recovery {
    double baseline;
    double settled;
    double checkpoint;
    double predicted;
    uint64_t since;
    uint32_t previous;
    bool active;
} rl_audio_recovery;

/**
 * @brief Recover a step in queued input after device pulls stop while the writer continues.
 *
 * Compare like points, just before each pull. Ignore a long device period, a paused
 * stream, or a gap without a backlog. Freeze the pre-gap level and learned rate while
 * catching up. Leave one millisecond of margin and taper the last ten milliseconds
 * over successive pulls, never asking for more than one percent extra. Ignore
 * startup fills. A writer paced by queue depth can refill everything we drain:
 * every three seconds require at least half the predicted reduction or stop.
 */
static inline double rl_audio_pull_ratio(rl_audio_recovery *r, rl_audio_drift *d, uint64_t asked,
                                         uint64_t now, uint32_t held, uint32_t request)
{
    if (!d->started || d->paused || !d->rate) {
        *r = (rl_audio_recovery){ .baseline = held, .previous = request };
        return rl_audio_drift_ratio(d, asked, now);
    }
    double elapsed = now > d->last_ns ? (double)(now - d->last_ns) / 1e9 : 0;
    double excess = (double)held - r->baseline;
    bool gap = elapsed * d->rate > r->previous + d->rate * 0.1;
    if (gap && r->settled >= 2 && excess > d->rate * 0.05) {
        r->active = true;
        r->since = now;
        r->checkpoint = held;
        r->predicted = 0;
    }
    r->previous = request;
    if (r->active) {
        rl_audio_drift_pause(d);
        double ratio = rl_audio_drift_ratio(d, asked, now);
        if (now >= r->since && now - r->since >= UINT64_C(3000000000)) {
            if (r->checkpoint - held < r->predicted * 0.5) {
                r->baseline = held;
                r->active = false;
                return ratio;
            }
            r->since = now;
            r->checkpoint = held;
            r->predicted = 0;
        }
        if (excess > d->rate * 0.001 && held > request * 1.01) {
            double extra = excess / d->rate;
            if (extra > 0.01)
                extra = 0.01;
            r->predicted += extra * request;
            return ratio + extra;
        }
        r->active = false;
        return ratio;
    }
    if (r->settled < 2) {
        if (gap)
            r->baseline = held;
        else
            r->settled += elapsed;
    }
    r->baseline += ((double)held - r->baseline) / 32;
    return rl_audio_drift_ratio(d, asked, now);
}

#endif
