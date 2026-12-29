/**
 * @file keep_awake.h
 * @brief Hold desktop idle protection only for an unpaused game, including its startup and shader compilation.
 *
 * SDL's Linux idle request covers KDE PowerDevil and unlocked GNOME. A manually locked GNOME session may sleep;
 * we do not request a suspend lock because the user's own decision to sleep must always win.
 * Windows can cancel its system request on manual sleep. A loop gap over ten seconds refreshes it once while playing;
 * a shorter sleep can require pausing and resuming the game to reacquire it.
 */
#ifndef RL_KEEP_AWAKE_H
#define RL_KEEP_AWAKE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool wanted, held, warned;
    uint64_t last_ms;
} rl_keep_awake;

static inline void rl_keep_awake_update(rl_keep_awake *state, bool onscreen, bool running, bool paused,
                                       bool (*request)(bool), void (*warn)(void))
{
    const bool wanted = onscreen && running && !paused;
    if (wanted == state->wanted && (running || !state->held))
        return;
    state->wanted = wanted;
    if (wanted) {
        if (state->held)
            return;
        state->held = request(true);
        if (state->held)
            return;
    } else {
        if (!state->held)
            return;
        state->held = !request(false);
        if (!state->held)
            return;
    }
    if (!state->warned) {
        state->warned = true;
        warn();
    }
}

static inline void rl_keep_awake_tick(rl_keep_awake *state, bool onscreen, bool running, bool paused, uint64_t now_ms,
                                     bool (*request)(bool), void (*warn)(void))
{
    const bool gap = state->last_ms && now_ms - state->last_ms > 10000;
    state->last_ms = now_ms;
    if (gap && onscreen && running && !paused && state->held)
        rl_keep_awake_update(state, false, false, false, request, warn);
    rl_keep_awake_update(state, onscreen, running, paused, request, warn);
}
#endif
