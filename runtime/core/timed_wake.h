#ifndef RELIFT_TIMED_WAKE_H
#define RELIFT_TIMED_WAKE_H

#include <relift/abi_core.h>

#if defined(_WIN32)
typedef struct rl_timed_wake rl_timed_wake;

RL_RUNTIME_API rl_timed_wake *rl_timed_wake_new(void);
RL_RUNTIME_API void rl_timed_wake_free(rl_timed_wake *wake);
RL_RUNTIME_API void rl_timed_wake_signal(rl_timed_wake *wake);
RL_RUNTIME_API void rl_timed_wake_wait(rl_timed_wake *wake, uint64_t ns);
#endif

#endif
