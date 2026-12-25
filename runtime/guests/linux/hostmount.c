/**
 * @file hostmount.c
 * @brief hostmount.h: read-only quota queries and /proc/filesystems on
 * Linux and Android hosts; -ENOSYS on every other host, which has no Linux
 * quotas.
 */
#include "hostmount.h"
#include "abi.h"
#include "hostio.h"

#if defined(__linux__)

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

int lx_errno(int e);

enum { NR_QUOTACTL_FD = 443 };

static int64_t ret(long r) { return r < 0 ? -(int64_t)lx_errno(errno) : r; }

int64_t hmt_quota_read(uint32_t cmd, int dir, const char *path, int32_t id, void *addr)
{
    char buf[4200];
    const char *p = path;
    if (path && dir != HIO_CWD && path[0] != '/') {
        snprintf(buf, sizeof buf, "/proc/self/fd/%d/%s", dir, path);
        p = buf;
    }
    return ret(syscall(SYS_quotactl, (int)cmd, p, (int)id, addr));
}

int64_t hmt_quota_read_fd(int fd, uint32_t cmd, int32_t id, void *addr) { return ret(syscall(NR_QUOTACTL_FD, fd, cmd, id, addr)); }

int64_t hmt_filesystems(char *buf, size_t cap)
{
    FILE *f = fopen("/proc/filesystems", "re");
    if (!f)
        return -(int64_t)lx_errno(errno);
    char line[256];
    size_t used = 0;
    int64_t n = 0;
    while (fgets(line, sizeof line, f)) {
        char *name = strchr(line, '\t');
        name = name ? name + 1 : line;
        name[strcspn(name, "\n")] = 0;
        size_t len = strlen(name) + 1;
        if (len < 2 || used + len > cap)
            continue;
        memcpy(buf + used, name, len);
        used += len;
        n++;
    }
    fclose(f);
    return n;
}

#else

int64_t hmt_quota_read(uint32_t cmd, int dir, const char *path, int32_t id, void *addr)
{
    (void)cmd;
    (void)dir;
    (void)path;
    (void)id;
    (void)addr;
    return -L_ENOSYS;
}

int64_t hmt_quota_read_fd(int fd, uint32_t cmd, int32_t id, void *addr)
{
    (void)fd;
    (void)cmd;
    (void)id;
    (void)addr;
    return -L_ENOSYS;
}

int64_t hmt_filesystems(char *buf, size_t cap)
{
    (void)buf;
    (void)cap;
    return -L_ENOSYS;
}

#endif
