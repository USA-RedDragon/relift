/**
 * @file perf.h
 * @brief Where a guest's render and replay threads spend each present (dev builds; .work/design/gpu-accounting.md (c)).
 *
 * A thread that registers with rl_perf_thread has its wall time split exactly, from one present to the next, into
 * busy time by named phase, waits by class (on the GPU, on another thread, other) and reason, idle (outside any phase
 * or wait), and the tool's own bookkeeping, measured. Phases and waits nest (the innermost gets the time). Every
 * transition reads the clock twice; nothing is sampled. With RELIFT_PERF=1 the runtime logs, every
 * RELIFT_PERF_WINDOW presents (300), one line per registered thread: `perf <thread>: <ms>/present = busy ... (phase
 * ms, ...), gpu wait ... (reason ms, ...), thread wait ..., other wait ..., idle ..., perf tool ...`.
 *
 * Off (the default) every call is one branch; built out of player packages (RL_NO_DEBUG_STUB) they are empty inlines.
 */
#ifndef RELIFT_PERF_H
#define RELIFT_PERF_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stdint.h>

/** @brief What a wait waits on. */
typedef enum rl_perf_wait_class {
    RL_PERF_WAIT_GPU,
    RL_PERF_WAIT_THREAD,
    RL_PERF_WAIT_OTHER,
    RL_PERF_WAIT_N
} rl_perf_wait_class;

/** @brief One registered thread's totals since it registered, in ns (rl_perf_get). */
typedef struct rl_perf_totals {
    uint64_t busy, wait[RL_PERF_WAIT_N], idle, tool;
    /** @brief Per name id (rl_perf_name): time as a phase, time as a wait reason. */
    uint64_t phase[64], reason[64];
    uint64_t transitions;
} rl_perf_totals;

#if !defined(RL_NO_DEBUG_STUB)

RL_RUNTIME_API extern int rl_perf_enabled;

RL_RUNTIME_API void rl_perf_thread_(const char *name);
RL_RUNTIME_API uint32_t rl_perf_name_(const char *name);
RL_RUNTIME_API void rl_perf_push_(uint32_t kind, uint32_t id);
RL_RUNTIME_API void rl_perf_pop_(void);
RL_RUNTIME_API void rl_perf_present_(int from);

/** @brief Registers the calling thread under name (at most 16 threads). */
static inline void rl_perf_thread(const char *name)
{
    if (rl_perf_enabled)
        rl_perf_thread_(name);
}
/** @brief The id of a phase or wait reason name (interned, at most 63; 0 when off or full). Call once and keep it. */
static inline uint32_t rl_perf_name(const char *name) { return rl_perf_enabled ? rl_perf_name_(name) : 0; }
/** @brief The calling thread starts phase id (busy time). */
static inline void rl_perf_phase_begin(uint32_t id)
{
    if (rl_perf_enabled)
        rl_perf_push_(0, id);
}
static inline void rl_perf_phase_end(void)
{
    if (rl_perf_enabled)
        rl_perf_pop_();
}
/** @brief The calling thread starts waiting on cls for reason (an rl_perf_name id). */
static inline void rl_perf_wait_begin(rl_perf_wait_class cls, uint32_t reason)
{
    if (rl_perf_enabled)
        rl_perf_push_(1u + (uint32_t)cls, reason);
}
static inline void rl_perf_wait_end(void)
{
    if (rl_perf_enabled)
        rl_perf_pop_();
}
/** @brief One present from the core presenter; ignored once a guest frame (rl_perf_guest_frame) has ticked. */
static inline void rl_perf_present(void)
{
    if (rl_perf_enabled)
        rl_perf_present_(1);
}
/** @brief One present from the guest's own frame (rl_frame_presented calls it). */
static inline void rl_perf_guest_frame(void)
{
    if (rl_perf_enabled)
        rl_perf_present_(0);
}

/** @brief Reads registered thread i's totals; false when there is none. */
RL_RUNTIME_API bool rl_perf_get(uint32_t i, char *name, uint32_t name_size, rl_perf_totals *out);
/** @brief Tests: forgets every thread and name, sets the clock (NULL: rl_clock_ns), and turns it on or off. */
RL_RUNTIME_API void rl_perf_test_reset(uint64_t (*clock)(void), bool on, uint32_t window);
/** @brief Tests: hands every report line to fn too (NULL stops). */
RL_RUNTIME_API void rl_perf_test_sink(void (*fn)(const char *line));

#else

static inline void rl_perf_thread(const char *name) { (void)name; }
static inline uint32_t rl_perf_name(const char *name) { (void)name; return 0; }
static inline void rl_perf_phase_begin(uint32_t id) { (void)id; }
static inline void rl_perf_phase_end(void) {}
static inline void rl_perf_wait_begin(rl_perf_wait_class cls, uint32_t reason) { (void)cls, (void)reason; }
static inline void rl_perf_wait_end(void) {}
static inline void rl_perf_present(void) {}
static inline void rl_perf_guest_frame(void) {}

#endif

#endif
