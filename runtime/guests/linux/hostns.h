/**
 * @file hostns.h
 * @brief What setns and kcmp ask of the host about its descriptors
 * (hostns_posix.c, hostns_win.c). Results are values or -errno in Linux
 * values.
 */
#ifndef RL_LINUX_HOSTNS_H
#define RL_LINUX_HOSTNS_H

#include <stdbool.h>
#include <stdint.h>

/** @brief The CLONE_NEW* type of the namespace host descriptor fd refers to, or -EINVAL when it is no namespace file (every descriptor on hosts without namespaces). */
int64_t hns_type(int fd);
/** @brief Whether namespace descriptor fd refers to the runtime's own namespace of its type. */
bool hns_own(int fd);
/**
 * @brief kcmp(KCMP_FILE) of two host descriptors of this process: 0 when
 * they share one open file description, 1 or 2 by a fixed order otherwise,
 * or -ENOSYS on hosts that cannot tell (the caller orders them itself).
 */
int64_t hns_same_file(int a, int b);
/** @brief kcmp(KCMP_EPOLL_TFD) of host descriptor fd against target tfd at offset off of host epoll ep, or -ENOSYS on hosts that cannot see epoll registrations. */
int64_t hns_epoll_target(int fd, int ep, int tfd, uint32_t off);

#endif
