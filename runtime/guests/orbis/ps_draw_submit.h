#ifndef RELIFT_ORBIS_PS_DRAW_SUBMIT_H
#define RELIFT_ORBIS_PS_DRAW_SUBMIT_H

#include "ps_draw_owner.h"
#include "ps_refill.h"
#include <stdatomic.h>

/** @brief Private zero-initialized fixture record, single caller, never move
 * or copy. Keep it and both atomics alive until stop or commit. Begin before
 * the first PM4 walk in this process. All subsequent walks conflict, including
 * read-only walks. The fixture must account for every other holder (including
 * direct calls outside PM4 and deferred results) under the VM lock from before
 * submission through last access; unknown scope is not zero. Cancellation is
 * sticky. No live users. Enter all operations without locks. */
typedef struct {
    rl_ps_draw_owner owner;
    const atomic_uint *pending;
    const atomic_bool *cancelled;
    rl_ps_action action;
    unsigned repeats;
    bool restarted;
} rl_ps_submit;

/** @brief Begin before any read, then recheck after each fence with REPEAT
 * or COMPLETE. STOP abandons the command, including failed waits. A NULL
 * reason with RESTART from recheck or publish means discard all private
 * state and begin again with the same command and fresh spans. Only a
 * COMMITTED action means bytes were published. Never wait inside a sink. */
const char *rl_ps_submit_begin(rl_ps_submit *s, rl_ps_ownership mode, const rl_ps_draw_range *ranges,
                               unsigned count, const atomic_uint *pending, const atomic_bool *cancelled);
const char *rl_ps_submit_recheck(rl_ps_submit *s, rl_ps_action result);

/** @brief Under the versions lock: validate all destinations, sample sticky
 * cancellation and device loss at the commit decision, then only infallible
 * stores. No lock acquisition, Vulkan, waits or callbacks into submission. */
typedef const char *(*rl_ps_publish_locked)(void *arg, const rl_ps_draw_owner *owner, const atomic_bool *cancelled);
const char *rl_ps_submit_publish(rl_ps_submit *s, rl_ps_publish_locked sink, void *arg);

#endif
