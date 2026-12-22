#ifndef RELIFT_HOST_WASM_SCHEDULED_H
#define RELIFT_HOST_WASM_SCHEDULED_H

#include "core.h"
#include <relift/sched.h>

static inline void rl_wasm_scheduled_break(bool *stop, rl_sched_cpu *cpu)
{
    *stop = true;
    rl_sched_break(cpu);
}

static inline void rl_wasm_scheduled_check(void *user, rl_ctx *c)
{
    const bool *stop = user;
    (void)c;
    if (*stop)
        rl_process_exit(0);
}

#endif
