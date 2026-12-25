/**
 * @file hostns_posix.c
 * @brief Namespace files and kcmp on a POSIX host. Linux and Android answer
 * with the kernel's own NS_GET_NSTYPE and kcmp; other hosts have no
 * namespace files and cannot tell whether two descriptors share one open
 * file.
 */
#include "hostns.h"

#if !defined(_WIN32) && !defined(__wasi__)

#include "abi.h"

#include <errno.h>
#include <unistd.h>

int lx_errno(int e);

#if defined(__linux__)

#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>

enum { NS_GET_NSTYPE_ = 0xb703, KCMP_FILE_ = 0, KCMP_EPOLL_TFD_ = 7 };

int64_t hns_type(int fd)
{
    int r = ioctl(fd, NS_GET_NSTYPE_);
    return r < 0 ? -L_EINVAL : r;
}

static const char *ns_name(int64_t type)
{
    switch (type) {
    case 0x00020000: return "/proc/self/ns/mnt";
    case 0x02000000: return "/proc/self/ns/cgroup";
    case 0x04000000: return "/proc/self/ns/uts";
    case 0x08000000: return "/proc/self/ns/ipc";
    case 0x10000000: return "/proc/self/ns/user";
    case 0x20000000: return "/proc/self/ns/pid";
    case 0x40000000: return "/proc/self/ns/net";
    case 0x00000080: return "/proc/self/ns/time";
    default: return NULL;
    }
}

bool hns_own(int fd)
{
    const char *path = ns_name(hns_type(fd));
    struct stat a, b;
    return path && fstat(fd, &a) == 0 && stat(path, &b) == 0 && a.st_ino == b.st_ino && a.st_dev == b.st_dev;
}

int64_t hns_same_file(int a, int b)
{
    pid_t me = getpid();
    long r = syscall(SYS_kcmp, me, me, KCMP_FILE_, a, b);
    return r < 0 ? (errno == ENOSYS ? -L_ENOSYS : -(int64_t)lx_errno(errno)) : r;
}

int64_t hns_epoll_target(int fd, int ep, int tfd, uint32_t off)
{
    struct {
        uint32_t efd, tfd, toff;
    } slot = { (uint32_t)ep, (uint32_t)tfd, off };
    pid_t me = getpid();
    long r = syscall(SYS_kcmp, me, me, KCMP_EPOLL_TFD_, fd, &slot);
    return r < 0 ? (errno == ENOSYS ? -L_ENOSYS : -(int64_t)lx_errno(errno)) : r;
}

#else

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

#endif
