/**
 * @file loop.h
 * @brief A realm's event loop, as a browser runs one per window or worker: timers (setTimeout), animation frames
 * (requestAnimationFrame, run when the host presents), messages posted from other threads (postMessage), and the
 * microtasks after every task. One thread runs a loop; only rlw_loop_post and rlw_loop_signal may cross threads.
 */
#ifndef RELIFT_WASM_LOOP_H
#define RELIFT_WASM_LOOP_H

#include "value.h"

typedef struct rlw_loop rlw_loop;
typedef struct rlw_ticket rlw_ticket;
rlw_ticket *rlw_loop_defer(rlw_loop *l, rlw_val fn);
void rlw_loop_cancel(rlw_ticket *ticket);
void rlw_loop_signal(void *ticket);

/** @brief A loop for realm r; now gives milliseconds on a monotonic clock (NULL: the host's). */
rlw_loop *rlw_loop_new(rlw_realm *r, uint64_t (*now)(void *user), void *user);
/** @brief Frees the loop and the references it holds (not the realm). */
void rlw_loop_free(rlw_loop *l);
rlw_realm *rlw_loop_realm(rlw_loop *l);

/** @brief setTimeout(fn, ms): returns the timer's id (never 0). */
uint32_t rlw_loop_timeout(rlw_loop *l, rlw_val fn, uint64_t ms);
void rlw_loop_clear_timeout(rlw_loop *l, uint32_t id);
/** @brief The deadline of the earliest timer, or UINT64_MAX. */
uint64_t rlw_loop_next_deadline(rlw_loop *l);

/** @brief requestAnimationFrame(fn): fn runs at the next rlw_loop_frame. Returns its id. */
uint32_t rlw_loop_animation_frame(rlw_loop *l, rlw_val fn);
void rlw_loop_cancel_animation_frame(rlw_loop *l, uint32_t id);
/** @brief Runs the animation frame callbacks requested before this call with timestamp ms, then microtasks. */
void rlw_loop_frame(rlw_loop *l, double ms);

/** @brief The function messages go to (onmessage); it gets the value posted. */
void rlw_loop_on_message(rlw_loop *l, rlw_val fn);
/** @brief Posts a message to the loop from any thread. */
void rlw_loop_post(rlw_loop *l, double value, uint32_t port);

/** @brief Runs every due timer and every posted message, each followed by the microtasks. */
void rlw_loop_run_once(rlw_loop *l);
/** @brief Blocks until a message is posted or up to ms milliseconds pass; 1 when a message is waiting. */
int rlw_loop_wait(rlw_loop *l, uint64_t ms);

#endif
