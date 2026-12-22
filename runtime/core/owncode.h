#ifndef RELIFT_OWNCODE_H
#define RELIFT_OWNCODE_H

#include "core.h"

/** @brief Register a process-lifetime host code range [lo, hi). False if empty, reversed or full. */
RL_RUNTIME_API bool rl_own_code_add(uintptr_t lo, uintptr_t hi);
/** @brief Is pc in a registered range? Safe to call from a fault handler. */
RL_RUNTIME_API bool rl_own_code_contains(uintptr_t pc);

#endif
