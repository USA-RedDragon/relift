#ifndef RL_FINISH_FILE_LOCK_H
#define RL_FINISH_FILE_LOCK_H

#include "core.h"
#include <errno.h>
#include <pthread.h>

static inline bool rl_finish_file_lock(pthread_mutex_t *lock)
{
    const uint64_t start = rl_clock_ns();
    for (unsigned attempt = 0;; ++attempt) {
        const int rc = pthread_mutex_trylock(lock);
        if (!rc)
            return true;
        if (rc != EBUSY || attempt == 50 || rl_clock_ns() - start >= UINT64_C(50000000))
            return false;
        rl_sleep_ns(UINT64_C(1000000));
    }
}

#endif
