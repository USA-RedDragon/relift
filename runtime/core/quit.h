/** @file quit.h
 * @brief Private interface between host quit requests and process exit.
 */
#ifndef RELIFT_QUIT_H
#define RELIFT_QUIT_H

#include <stdbool.h>
#include <stdint.h>
#include <relift/window.h>

/** @brief Deliver a signal or console request from an ordinary host thread. */
void rl_quit_request(uint32_t code);
/** @brief Claim dispatch if idle. The first request must arm even during cleanup. */
struct rl_quit_dispatch {
    bool arm, dispatch;
    uint32_t grace_ms;
    rl_window_event_fn *listener;
    void *user;
};
struct rl_quit_dispatch rl_quit_begin(uint32_t code);
struct rl_quit_dispatch rl_quit_begin_close(void);
struct rl_quit_event {
    struct rl_quit_event *next;
    uintptr_t owner;
};
struct rl_quit_dispatch rl_quit_begin_event(struct rl_quit_event *event);
void rl_quit_end_event(struct rl_quit_event *event);
/** @brief Release dispatch after the listener (or intercepted exit) returns. */
void rl_quit_end(void);
/** @brief End the process without invoking guest code. */
_Noreturn void rl_quit_stop(uint32_t code);

#endif