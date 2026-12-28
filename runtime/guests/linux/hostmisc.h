/**
 * @file hostmisc.h
 * @brief The host calls of the memory, time, IPC and socket batch files
 * (lxmisc.h): page locks, residency, write-back, process barriers and file
 * advice. hostmisc_posix.c serves Linux, Android, macOS and iOS;
 * hostmisc_win.c serves Windows. Each returns 0 or a negative Linux errno.
 */
#ifndef RL_LINUX_HOSTMISC_H
#define RL_LINUX_HOSTMISC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The host's page size, a power of two. */
size_t hmx_page(void);
/** @brief Fork-inherited zeroed storage behind a robust process-shared mutex. */
void *hmx_futex_table(size_t bytes);
/** @brief Lock the table, recovering from a process that exited in the critical section. */
void hmx_futex_lock(void);
/** @brief Release the table lock. */
void hmx_futex_unlock(void);
/** @brief Sleep only while the gate has not advanced; negative duration means no timeout. */
int hmx_futex_park(uint32_t *gate, uint32_t generation, int64_t ns);
/** @brief Advance and wake a process-shared gate. */
void hmx_futex_ring(uint32_t *gate);
/** @brief Locks (on) or unlocks the host pages of [p, p + n) in memory; both host page aligned. */
int64_t hmx_lock(void *p, size_t n, bool on);
/** @brief Writes the host pages of [p, p + n) that map a shared file back to it; sync waits for the writes. */
int64_t hmx_sync(void *p, size_t n, bool sync);
/** @brief Sets bit 0 of out[i] when host page i of [p, p + n) is resident; p host page aligned. */
int64_t hmx_resident(void *p, size_t n, uint8_t *out);
/** @brief Whether the host has a process barrier (hmx_barrier): every thread of the process runs a full memory barrier. */
bool hmx_has_barrier(void);
/** @brief Runs a full memory barrier on every running thread of the process. */
int64_t hmx_barrier(void);
/** @brief Whether the host barrier also reaches other processes that registered (hmx_barrier_global). */
bool hmx_has_global(void);
/** @brief Registers the process for, or runs, the host's barrier over every registered process. */
int64_t hmx_barrier_global(bool reg);
/** @brief Whether the host has a barrier over every thread of every process (membarrier's MEMBARRIER_CMD_GLOBAL). */
bool hmx_has_system(void);
/** @brief Runs it. */
int64_t hmx_barrier_system(void);
/** @brief posix_fadvise's advice (0 to 5, Linux numbering) for [off, off + len) of host descriptor fd; len 0 is to the end. */
int64_t hmx_fadvise(int fd, int64_t off, int64_t len, int advice);
/** @brief The fields hmx_timex reads, in struct __kernel_timex order after modes. */
enum {
    HMX_TIMEX_OFFSET, HMX_TIMEX_FREQ, HMX_TIMEX_MAXERROR, HMX_TIMEX_ESTERROR, HMX_TIMEX_STATUS, HMX_TIMEX_CONSTANT,
    HMX_TIMEX_PRECISION, HMX_TIMEX_TOLERANCE, HMX_TIMEX_SEC, HMX_TIMEX_USEC, HMX_TIMEX_TICK, HMX_TIMEX_PPSFREQ,
    HMX_TIMEX_JITTER, HMX_TIMEX_SHIFT, HMX_TIMEX_STABIL, HMX_TIMEX_JITCNT, HMX_TIMEX_CALCNT, HMX_TIMEX_ERRCNT,
    HMX_TIMEX_STBCNT, HMX_TIMEX_TAI, HMX_TIMEX_FIELDS
};
/**
 * @brief Reads the host clock's NTP state as Linux's adjtimex reports it
 * (with adjtime_left, the remaining adjtime as ADJ_OFFSET_SS_READ reads it,
 * in HMX_TIMEX_OFFSET): the clock state (TIME_OK to TIME_ERROR). A host with
 * no NTP view answers as an unsynchronized Linux clock does (STA_UNSYNC,
 * TIME_ERROR).
 */
int64_t hmx_timex(bool adjtime_left, int64_t v[HMX_TIMEX_FIELDS]);
/** @brief The process's user and system processor time and its waited-for children's, in nanoseconds. */
void hmx_times(int64_t ns[4]);
/** @brief A handle for the calling thread's processor clock, for hmx_thread_cpu_ns from another thread; 0 when the host has none. */
uint64_t hmx_thread_self(void);
/**
 * @brief The processor time of a thread in nanoseconds: the calling thread
 * when host and handle are both 0 (user only when user), else the thread whose
 * runtime host handle (rl_thread.host) is host, or whose hmx_thread_self
 * handle is handle (user and system together for those). 0 or -EINVAL.
 */
int64_t hmx_thread_cpu_ns(const void *host, uint64_t handle, bool user, int64_t *ns);
/** @brief The processor time of process pid (0: this one) in nanoseconds: user only when user, else user and system. 0, -ESRCH or -EINVAL. */
int64_t hmx_proc_cpu_ns(int32_t pid, bool user, int64_t *ns);
/** @brief The host's clock tick (the resolution of its coarse clocks) in nanoseconds. */
int64_t hmx_tick_ns(void);
/**
 * @brief How another host process looks to a memory call aimed at it
 * (mm_access): 0 for a live process of the same user, -ESRCH for one that is
 * gone or a zombie (it has no memory left), -EACCES for one of another user.
 */
int64_t hmx_proc_peer(int32_t pid);
/** @brief Makes [off, off + len) of host descriptor fd read as zeros, freeing its blocks where the host can (MADV_REMOVE). */
int64_t hmx_punch(int fd, uint64_t off, uint64_t len);
/**
 * @brief The page cache state of [off, off + len) of host descriptor fd, in
 * pages of size page (len 0: to the end of the file): out[0] cached, out[1]
 * dirty, out[2] under write-back, out[3] evicted, out[4] recently evicted.
 */
int64_t hmx_cachestat(int fd, uint64_t off, uint64_t len, uint64_t page, uint64_t out[5]);

/**
 * @brief The directory of the IPC namespace, created when missing:
 * RELIFT_IPC_DIR when set, else relift-ipc-<uid> in the user's runtime
 * directory (Linux and Android: XDG_RUNTIME_DIR, else TMPDIR, else the
 * platform's temporary directory; macOS and iOS: TMPDIR; Windows: the user's
 * temporary directory). 0 or -errno.
 */
int64_t hmx_ipc_dir(char *out, size_t cap);
/** @brief Opens (creating) the namespace file path, makes it at least size bytes and maps it shared: its host descriptor in *fd and the mapping in *base. 0 or -errno. */
int64_t hmx_ns_map(const char *path, size_t size, int *fd, void **base);
/** @brief Takes (on) or releases the namespace file's lock, waiting for it: other processes' holds end with them. */
void hmx_ns_lock(int fd, bool on);
/** @brief Sleeps while *addr (in the shared namespace) holds val, at most ns nanoseconds (a short slice on hosts without a shared address wait). */
void hmx_ns_wait(uint32_t *addr, uint32_t val, int64_t ns);
/** @brief Wakes every process sleeping in hmx_ns_wait on addr. */
void hmx_ns_wake(uint32_t *addr);
/** @brief Maps size bytes of host file fd over guest [addr, addr + size) shared with every other mapping of it, inaccessible until rl_vm_set: 0, or -1 (misaligned for the host or a host failure). */
int64_t hmx_shm_map(uint64_t addr, uint64_t size, int fd);
/** @brief Makes the host object of a POSIX message queue description at path: a named pipe where the host has them. 0 or -errno. */
int64_t hmx_mq_obj_make(const char *path);
/** @brief Opens the description's host object for the guest's descriptor (close-on-exec on the host). The host descriptor or -errno. */
int64_t hmx_mq_obj_open(const char *path, bool nonblock);
/** @brief Makes the object poll as the queue does: level 0 writable only (empty), 1 readable and writable, 2 readable only (full). */
void hmx_mq_obj_level(const char *path, int level);
/** @brief Whether any process still holds the object open. */
bool hmx_mq_obj_alive(const char *path);

#endif