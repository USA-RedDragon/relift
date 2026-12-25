/**
 * @file lxsync.h
 * @brief The Linux layer's names for the core's mutex and condition variable (relift/mutex.h). A wait takes a relative
 * timeout in nanoseconds (negative: for ever) and returns false when it timed out.
 */
#ifndef RL_LINUX_SYNC_H
#define RL_LINUX_SYNC_H

#include <relift/mutex.h>

typedef rl_mutex lx_mutex;
typedef rl_cond lx_cond;
#define LX_MUTEX_INIT RL_MUTEX_INIT
#define LX_COND_INIT RL_COND_INIT
static inline void lx_mutex_lock(lx_mutex *m) { rl_mutex_lock(m); }
static inline void lx_mutex_unlock(lx_mutex *m) { rl_mutex_unlock(m); }
static inline void lx_cond_signal(lx_cond *c) { rl_cond_signal(c); }
static inline void lx_cond_broadcast(lx_cond *c) { rl_cond_broadcast(c); }
static inline bool lx_cond_wait(lx_cond *c, lx_mutex *m, int64_t timeout_ns) { return rl_cond_wait(c, m, timeout_ns); }

#endif
