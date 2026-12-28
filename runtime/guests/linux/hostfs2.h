/**
 * @file hostfs2.h
 * @brief Host file system operations for the Linux guest's file system calls
 * beyond hostio.h: device and socket nodes, the working directory of a
 * descriptor, flushing, space allocation, renames with flags and access
 * checks of a descriptor. Each returns 0 or a value, or a negated Linux
 * errno, as the Linux kernel would in the matching situation.
 */
#ifndef RL_LINUX_HOSTFS2_H
#define RL_LINUX_HOSTFS2_H

#include "hostio.h"

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Makes a character or block device node or a unix socket node at
 * path under dir (HIO_CWD or a host directory descriptor); mode holds the
 * Linux S_IF type and the permission bits after the umask.
 */
int64_t hio_mknod(int dir, const char *path, uint32_t mode, uint32_t major, uint32_t minor);

/** @brief Makes the directory host descriptor fd the working directory. */
int64_t hio_fchdir(int fd);

/** @brief Writes every file's changed data to its storage, as sync(2). */
void hio_sync(void);

/** @brief Writes the changed data of the file system holding host descriptor fd, as syncfs(2). */
int64_t hio_syncfs(int fd);

/** @brief sync_file_range(2) on host descriptor fd after the caller's checks: flags are the Linux SYNC_FILE_RANGE_ bits. */
int64_t hio_sync_range(int fd, int64_t off, int64_t n, uint32_t flags);

/**
 * @brief fallocate(2) on the regular file host descriptor fd after the
 * caller's checks of the arguments and the descriptor: mode holds the Linux
 * FALLOC_FL_ bits.
 */
int64_t hio_fallocate(int fd, uint32_t mode, int64_t off, int64_t len);

/** @brief renameat2(2) with flags RENAME_NOREPLACE (1), RENAME_EXCHANGE (2) or RENAME_WHITEOUT (4), the flags already checked. */
int64_t hio_rename2(int od, const char *op, int nd, const char *np, uint32_t flags);

/** @brief Whether the file of host descriptor fd allows access mode (R_OK 4, W_OK 2, X_OK 1) to the process, as faccessat2 with AT_EMPTY_PATH. */
int64_t hio_access_fd(int fd, uint32_t mode);

/** @brief The free blocks and free inodes of the mounted file system on device dev (Linux encoding, as a guest's st_dev shows it), as ustat(2) reports them: 0, or -EINVAL when no mounted file system has that device. */
int64_t hio_ustat(uint32_t dev, uint64_t *bfree, uint64_t *ffree);

/** @brief setfsuid(2) (group false) or setfsgid(2) (group true) of the calling thread: the previous id; a change the process may not make leaves the id as it is. */
int64_t hio_setfsid(bool group, uint32_t id);

/** @brief One buffer of a vectored transfer, in host memory. */
typedef struct hio_iov {
    void *base;
    size_t len;
} hio_iov;

/**
 * @brief preadv2(2) (write false) or pwritev2(2) of regular file host
 * descriptor fd at offset off (-1 for the file position) with the Linux
 * RWF_ flags, already checked against the known ones: bytes or -errno.
 */
int64_t hio_rw2(int fd, bool write, const hio_iov *v, int n, int64_t off, uint32_t flags);

/** @brief The host path of host descriptor fd, for walking a path from it: its length, or -errno. */
int64_t hio_fd_path(int fd, char *buf, size_t cap);

/** @brief tee(2) between pipe host descriptors in and out after the caller's checks and waits: bytes copied, which stay in the input, or -errno. in_writer is a host descriptor of the input pipe's write end the process holds, or -1; a host that cannot read a pipe without taking the bytes needs it to put them back. */
int64_t hio_tee(int in, int out, int in_writer, uint64_t len, uint32_t flags);

/** @brief Whether host descriptor fd is an eventfd (a Linux or Android eventfd; other hosts have none, so false). */
bool hio_is_eventfd(int fd);
/** @brief Store the guest O_NONBLOCK bit on an eventfd's open file description. */
int64_t hio_eventfd_set_nonblock(int fd, bool on);
/** @brief Return its guest O_NONBLOCK bit, or negative errno for an unmarked description or host error. */
int64_t hio_eventfd_get_nonblock(int fd);

/**
 * @brief ioprio_get (set false) or ioprio_set (set true) on the host for
 * the Linux IOPRIO_WHO_ which and who, value v for a set: the priority, 0,
 * or -errno; -ENOSYS on a host without I/O priorities.
 */
int64_t hio_ioprio(bool set, int which, int32_t who, uint32_t v);

/**
 * @brief A host descriptor that becomes readable when host process pid
 * ends, or with pid -1 one that never does: the descriptor, or -ESRCH when
 * no such process exists (a reaped one included).
 */
int64_t hio_pidfd_open(int32_t pid);

/** @brief Maps n shared bytes using an inherited backing descriptor, or creates one if *fd is -1. The caller owns the descriptor on success. */
void *hio_shared_alloc(size_t n, int *fd);
/** @brief Frees this process's view of n bytes from hio_shared_alloc; NULL is allowed. */
void hio_shared_free(void *p, size_t n);

typedef enum { HIO_BYTE_LOCK, HIO_BYTE_TRY, HIO_BYTE_UNLOCK, HIO_BYTE_BUSY } hio_byte_op;
enum { HIO_AIO_LEDGER_OFFSET = 65536, HIO_AIO_LEDGER_SIZE = 262148 };
int64_t hio_lock_byte(int fd, uint32_t byte, hio_byte_op op);
void *hio_shared_registry(size_t n, int *fd);
int64_t hio_aio_owner(int fd);
int64_t hio_aio_ledger(int fd, bool create, void **pages);

/** @brief Whether host process pid is still running (a process the caller may not signal counts as running). */
bool hio_pid_alive(int32_t pid);

/** @brief Gives the processor up to another thread for a moment (a spin lock's wait). */
void hio_yield(void);

#endif
