/**
 * @file bsync.h
 * @brief The macOS layer's names for the core's mutex and condition variable (relift/mutex.h), used by its blocking
 * calls (ulock, psynch, threads, the workqueue). A wait takes a relative timeout in nanoseconds, negative for none, and
 * says whether it was woken before the timeout.
 */
#ifndef RL_MAC_BSYNC_H
#define RL_MAC_BSYNC_H

#include <relift/mutex.h>

#include <stdbool.h>
#include <stdint.h>

typedef rl_mutex mac_lock;
typedef rl_cond mac_cond;
#define MAC_LOCK_INIT RL_MUTEX_INIT
#define MAC_COND_INIT RL_COND_INIT
static inline void mac_lock_take(mac_lock *m) { rl_mutex_lock(m); }
static inline void mac_lock_drop(mac_lock *m) { rl_mutex_unlock(m); }
static inline void mac_cond_init(mac_cond *c) { rl_cond_init(c); }
static inline void mac_cond_fini(mac_cond *c) { rl_cond_destroy(c); }
static inline void mac_cond_wake(mac_cond *c) { rl_cond_broadcast(c); }
static inline bool mac_cond_wait(mac_cond *c, mac_lock *m, int64_t timeout_ns) { return rl_cond_wait(c, m, timeout_ns); }

#endif
