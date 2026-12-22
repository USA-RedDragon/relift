/** @file relift/finish.h
 * @brief Process boundary shared by generated entry points and guest exits.
 */
#ifndef RELIFT_FINISH_H
#define RELIFT_FINISH_H

#include <relift/abi_core.h>
#include <stdbool.h>

/** @brief Register a process-lifetime runtime output sink. Called once per
 * completed run, in reverse registration order. On a forced stop, remaining
 * sinks may run concurrently with a bounded drain; never depend on completion.
 * Re-registering a sink is harmless. Returns false after finalization begins
 * or when all eight slots are taken. Never register guest teardown here. */
RL_RUNTIME_API bool rl_at_runtime_finish(void (*fn)(void));

/** @brief Last step of main, after guest teardown. Wait for outstanding cleanup.
 * Returns only on an uncontested host return, never into a guest callback.
 * The first committed status survives later terminal and CRT calls. */
RL_RUNTIME_API int rl_finish_main(int status);
/** @brief Terminal exit after guest teardown (including from an exit hook).
 * Unlike rl_process_exit this cannot be intercepted or return to a caller. */
RL_RUNTIME_API _Noreturn void rl_finish_exit(uint32_t code);
RL_RUNTIME_API _Noreturn void rl_check_fail(const char *kind, const char *what);
RL_RUNTIME_API _Noreturn void rl_stop(const char *kind, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#endif
