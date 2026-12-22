#ifndef RELIFT_PREFETCH_H
#define RELIFT_PREFETCH_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct rl_prefetch {
    pthread_t worker;
    uintptr_t code;
    bool running, stop;
} rl_prefetch;

/** Read ahead the executable image containing code without delaying startup. */
void rl_prefetch_start(rl_prefetch *job, uintptr_t code);
/** Cancel and join before the image can be unloaded. */
void rl_prefetch_stop(rl_prefetch *job);

#if defined(__linux__)
/** @brief Conservative available memory after Linux cgroup limits; zero means exhausted or unknown. */
uint64_t rl_linux_memory_available(void);
#endif

#if defined(__linux__)
/** Read the executable ELF segment containing code; return bytes read, or zero if skipped. */
uint64_t rl_prefetch_image(uintptr_t code, uint64_t available, const bool *stop);
#endif

#endif
