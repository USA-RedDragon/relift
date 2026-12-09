/**
 * @file gpustate.h
 * @brief Generation stamps for a GPU replay's shadow state, for every guest: a bind copies the bytes of a state object
 * into the shadow and stamps it with a new generation only when the bytes differ, so whatever was derived from those
 * bytes (a pipeline key, a decoded getter answer) is reused while the stamp is unchanged. Knows no guest, no CPU and
 * no graphics API. Header-only.
 *
 * Stamps come from one clock the caller owns, shared by every shadow it keeps: a stamp is never reused, so a shadow
 * cleared to zero or copied whole cannot match a derived value made from other bytes. 0 is never a stamp.
 */
#ifndef RELIFT_CORE_GPUSTATE_H
#define RELIFT_CORE_GPUSTATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** @brief A generation stamp; 0 means none (no bytes stored yet). */
typedef uint64_t rl_gen;

/** @brief The clock stamps come from (zero-initialised is ready). */
typedef struct rl_gen_clock {
    uint64_t next;
} rl_gen_clock;

/** @brief A new stamp, never 0 and never one handed out before by clock. Safe from several threads. */
static inline rl_gen rl_gen_next(rl_gen_clock *clock)
{
    return __atomic_add_fetch(&clock->next, 1, __ATOMIC_RELAXED);
}

/**
 * @brief Stores n bytes of src into dst. When *gen is 0 (nothing stored) or the bytes differ, *gen takes a new stamp
 * and the result is true; the same bytes again keep the stamp.
 */
static inline bool rl_gen_store(rl_gen_clock *clock, rl_gen *gen, void *dst, const void *src, size_t n)
{
    if (*gen && !memcmp(dst, src, n))
        return false;
    memcpy(dst, src, n);
    *gen = rl_gen_next(clock);
    return true;
}

/**
 * @brief A value derived from stamped state: valid for as long as the stamp it was made at is the state's stamp.
 * Embed one per derived value next to the value.
 */
typedef struct rl_gen_memo {
    rl_gen at;
} rl_gen_memo;

/** @brief Whether the value m keeps was made from the state now stamped gen. */
static inline bool rl_gen_memo_hit(const rl_gen_memo *m, rl_gen gen) { return gen && m->at == gen; }

/** @brief Says the value m keeps was made from the state stamped gen. */
static inline void rl_gen_memo_set(rl_gen_memo *m, rl_gen gen) { m->at = gen; }

#endif
