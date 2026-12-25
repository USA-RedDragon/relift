/**
 * @file hostns_wasi.c
 * @brief Namespace files and kcmp on a WASI host: there are no namespace
 * files, and whether two descriptors share one open file cannot be told.
 */
#include "hostns.h"

#if defined(__wasi__)

#include "abi.h"

int64_t hns_type(int fd)
{
    (void)fd;
    return -L_EINVAL;
}

bool hns_own(int fd)
{
    (void)fd;
    return false;
}

int64_t hns_same_file(int a, int b)
{
    (void)a;
    (void)b;
    return -L_ENOSYS;
}

int64_t hns_epoll_target(int fd, int ep, int tfd, uint32_t off)
{
    (void)fd;
    (void)ep;
    (void)tfd;
    (void)off;
    return -L_ENOSYS;
}

#endif
