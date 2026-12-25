/**
 * @file hostfsat.h
 * @brief The host side of sys_fsat.c: path-only descriptors (O_PATH),
 * file attributes (FS_IOC_FSGETXATTR's struct file_attr), mount ids, and
 * read-only statmount and listmount queries. Nothing here changes host
 * mounts; the file attribute set changes only the file it is given, which
 * the caller has resolved under the guest root.
 */
#ifndef RELIFT_LINUX_HOSTFSAT_H
#define RELIFT_LINUX_HOSTFSAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief struct file_attr of file_getattr(2), version 0 (24 bytes). */
typedef struct hfa_attr {
    uint64_t xflags;
    uint32_t extsize, nextents, projid, cowextsize;
} hfa_attr;

/**
 * @brief A descriptor that names dir/path without opening it for I/O, as
 * O_PATH does: Linux and Android open it O_PATH; other hosts open it for
 * reading, which needs read permission. The last component is not
 * followed when nofollow is set. Returns the host descriptor or -errno.
 */
int64_t hfa_open_path(int dir, const char *path, bool nofollow);

/**
 * @brief Reads (set false) or writes (set true) the file attributes of
 * host descriptor fd, or of path (absolute, or relative to the working
 * directory) when fd is negative, the last component followed unless
 * nofollow: 0 or -errno; -EOPNOTSUPP where the file system keeps none.
 */
int64_t hfa_fileattr(bool set, int fd, const char *path, bool nofollow, hfa_attr *a);

/** @brief The host mount id of host descriptor fd or path (as hfa_fileattr), the unique 64-bit one when unique is set: 0 or -errno; -ENOSYS on a host without Linux mount ids. */
int64_t hfa_mnt_id(int fd, const char *path, bool follow, bool unique, uint64_t *id);

/** @brief statmount(2) on the host with the request req (size bytes) into buf: 0 or -errno; -ENOSYS on a host without it. */
int64_t hfa_statmount(const void *req, void *buf, size_t size, uint32_t flags);

/** @brief listmount(2) on the host with the request req into ids (nr of them): the count or -errno; -ENOSYS on a host without it. */
int64_t hfa_listmount(const void *req, uint64_t *ids, size_t nr, uint32_t flags);

/** @brief fanotify_init(2) on the host for a group the caller has already checked: the host descriptor or -errno; -ENOSYS on a host without fanotify, as a kernel built without it. */
int64_t hfa_fanotify_init(uint32_t flags, uint32_t event_f_flags);

/** @brief fanotify_mark(2) on the host group fd for the absolute host path (NULL: host descriptor dirfd itself, or the working directory when dirfd is negative): 0 or -errno; -ENOSYS on a host without fanotify. */
int64_t hfa_fanotify_mark(int fd, uint32_t flags, uint64_t mask, int dirfd, const char *path);

#endif
