/**
 * @file hostmount.h
 * @brief The only host reads of the mount family (sys_mount.c,
 * hostmount.c): read-only quota queries and the host's file system list.
 * No call here changes host state: no mount, unmount, swap or quota write
 * ever reaches the host, whatever relift's own privileges are.
 */
#ifndef RELIFT_LINUX_HOSTMOUNT_H
#define RELIFT_LINUX_HOSTMOUNT_H

#include <stddef.h>
#include <stdint.h>

/**
 * @brief A read-only quotactl(2) query (Q_SYNC, Q_GETFMT, Q_GETINFO,
 * Q_GETQUOTA and the XFS reads) on the block device dir/path, its buffer
 * addr in the host's layout: the result, -errno, or -ENOSYS on a host
 * without Linux quotas. The caller passes only those subcommands.
 */
int64_t hmt_quota_read(uint32_t cmd, int dir, const char *path, int32_t id, void *addr);

/** @brief As hmt_quota_read through quotactl_fd(2) on host descriptor fd. */
int64_t hmt_quota_read_fd(int fd, uint32_t cmd, int32_t id, void *addr);

/** @brief The names of the file systems the host kernel knows, in its order, NUL-separated into buf: how many, or -errno. */
int64_t hmt_filesystems(char *buf, size_t cap);

#endif
