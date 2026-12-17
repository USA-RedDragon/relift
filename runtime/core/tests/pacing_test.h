#ifndef RELIFT_PACING_TEST_H
#define RELIFT_PACING_TEST_H

#include <relift/pacing.h>

#define PACING_TEST_SECOND 1000000000ull
#define PACING_TEST_FRAMES 3600u

/* A nonblocking PCM sink consumes against elapsed host time, not the number
 * of frames presented. PS1 also uses this with its real runner and PCM. */
static inline uint64_t pacing_test_played(uint64_t elapsed_ns, uint64_t hold_ns, uint32_t rate)
{
    return elapsed_ns > hold_ns ? (elapsed_ns - hold_ns) * rate / PACING_TEST_SECOND : 0;
}

static inline uint32_t pacing_test_queued(uint64_t written, uint64_t played)
{
    return played >= written ? 0 : (uint32_t)(written - played);
}

typedef struct pacing_test_sink {
    uint64_t now_ns, elapsed_guest_ns, written, silence;
    uint32_t rate, drops, underruns, wrong_deadlines;
} pacing_test_sink;

static inline pacing_test_sink pacing_test_start(uint32_t rate, uint32_t primed)
{
    return (pacing_test_sink){.now_ns = 1, .rate = rate, .written = primed};
}

/* The source writes the next hardware frame's PCM before sleeping, as the
 * players do. Playback begins after priming. Measure missing samples once,
 * rather than counting the same underrun again at every subsequent frame. */
static inline void pacing_test_frame(pacing_test_sink *sink, uint64_t wait_ns, uint64_t elapsed_guest_ns)
{
    uint64_t played = pacing_test_played(sink->now_ns - 1, 0, sink->rate);
    uint32_t batch = (uint32_t)(pacing_test_played(elapsed_guest_ns, 0, sink->rate) -
                                pacing_test_played(sink->elapsed_guest_ns, 0, sink->rate));
    uint32_t queued = pacing_test_queued(sink->written + sink->silence, played);
    if (rl_pacing_audio_wait_ns(false, queued, sink->rate))
        sink->drops += batch;
    else
        sink->written += batch;
    sink->now_ns += wait_ns;
    played = pacing_test_played(sink->now_ns - 1, 0, sink->rate);
    if (played > sink->written + sink->silence) {
        sink->silence = played - sink->written;
        sink->underruns++;
    }
    sink->wrong_deadlines += sink->now_ns - 1 != elapsed_guest_ns;
    sink->elapsed_guest_ns = elapsed_guest_ns;
}

#endif
