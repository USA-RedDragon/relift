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
/** @brief Makes [off, off + len) of host descriptor fd read as zeros, freeing its blocks where the host can (MADV_REMOVE). */
int64_t hmx_punch(int fd, uint64_t off, uint64_t len);
/**
 * @brief The page cache state of [off, off + len) of host descriptor fd, in
 * pages of size page (len 0: to the end of the file): out[0] cached, out[1]
 * dirty, out[2] under write-back, out[3] evicted, out[4] recently evicted.
 */
int64_t hmx_cachestat(int fd, uint64_t off, uint64_t len, uint64_t page, uint64_t out[5]);

#endif