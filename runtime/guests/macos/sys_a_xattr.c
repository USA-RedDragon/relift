/**
 * @file sys_a_xattr.c
 * @brief Extended attributes as xnu's vfs_syscalls.c and vfs_xattr.c answer them: getxattr, fgetxattr, setxattr,
 * fsetxattr, removexattr, fremovexattr, listxattr and flistxattr. The checks are xnu's, in its order: XATTR_NOSECURITY
 * and XATTR_NODEFAULT are EINVAL, the path, a name of more than XATTR_MAXNAMELEN (127) bytes ENAMETOOLONG, an empty
 * name EINVAL, XATTR_CREATE with XATTR_REPLACE EINVAL, a position only for the resource fork, com.apple.FinderInfo
 * exactly 32 bytes; the host keeps the attributes (mhost_a.h mh_xattr), the resource fork's positioned reads and
 * writes are spliced here.
 */
#include "mhost.h"
#include "mhost_a.h"
#include "sys_a.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    E_BADF = 9,
    E_NOMEM = 12,
    E_FAULT = 14,
    E_INVAL = 22,
    E_RANGE = 34,
    E_NAMETOOLONG = 63,
    E_NOATTR = 93,
    E_2BIG = 7,
    XATTR_NOFOLLOW = 0x1,
    XATTR_CREATE = 0x2,
    XATTR_REPLACE = 0x4,
    XATTR_NOSECURITY = 0x8,
    XATTR_NODEFAULT = 0x10,
    XATTR_MAXNAMELEN = 127,
    FINDERINFO_SIZE = 32,
    E_PERM = 1,
    NO_HOST = -1,
};

#define RESOURCEFORK "com.apple.ResourceFork"
#define FINDERINFO "com.apple.FinderInfo"

typedef struct target {
    int fd;
    char host[1024];
    bool nofollow;
} target;

static int target_of(bool by_fd, uint64_t arg, uint32_t options, target *t)
{
    t->nofollow = (options & XATTR_NOFOLLOW) != 0;
    t->fd = -1;
    t->host[0] = 0;
    if (by_fd) {
        if (arg >= MAC_FDS || !mac.fds[arg].used)
            return E_BADF;
        mac_fd *f = &mac.fds[arg];
        if (f->mem || f->host < 0)
            return NO_HOST;
        t->fd = f->host;
        return 0;
    }
    char path[1024];
    if (!mac_get_str(path, arg, sizeof path))
        return E_FAULT;
    const char *h = mac_host_path(path, t->host, sizeof t->host);
    if (h != t->host)
        snprintf(t->host, sizeof t->host, "%s", h);
    mh_file st;
    int64_t rc = mh_stat(MH_CWD, t->host, t->nofollow, &st);
    return rc < 0 ? (int)-rc : 0;
}

static int64_t host_op(int op, const target *t, const char *name, void *buf, size_t n, uint32_t flags)
{
    return mh_xattr(op, t->fd, t->fd >= 0 ? NULL : t->host, t->nofollow, name, buf, n, flags);
}

static int name_of(uint64_t at, char name[XATTR_MAXNAMELEN + 1])
{
    for (size_t i = 0; i <= XATTR_MAXNAMELEN; i++) {
        if (!mac_copyin(&name[i], at + i, 1))
            return E_FAULT;
        if (!name[i])
            return i ? 0 : E_INVAL;
    }
    return E_NAMETOOLONG;
}

static int do_get(bool by_fd, const uint64_t a[8], uint64_t r[2])
{
    uint32_t options = (uint32_t)a[5];
    uint64_t value = a[2], size = a[3];
    uint32_t pos = (uint32_t)a[4];
    if (options & (XATTR_NOSECURITY | XATTR_NODEFAULT))
        return E_INVAL;
    target t;
    int err = target_of(by_fd, a[0], options, &t);
    if (err)
        return err == NO_HOST ? E_NOATTR : err;
    char name[XATTR_MAXNAMELEN + 1];
    if ((err = name_of(a[1], name)))
        return err;
    bool fork = strcmp(name, RESOURCEFORK) == 0;
    if (pos && value && !fork)
        return E_INVAL;
    int64_t len = host_op(MH_XATTR_GET, &t, name, NULL, 0, 0);
    if (len < 0)
        return (int)-len;
    if (!value || size == UINT64_MAX || (uint32_t)size == 0xffffffffu) {
        r[0] = (uint64_t)len;
        return 0;
    }
    uint8_t *b = malloc(len ? (size_t)len : 1);
    if (!b)
        return E_NOMEM;
    int64_t got = host_op(MH_XATTR_GET, &t, name, b, (size_t)len, 0);
    if (got < 0) {
        free(b);
        return (int)-got;
    }
    uint64_t from = fork ? pos : 0;
    uint64_t avail = (uint64_t)got > from ? (uint64_t)got - from : 0;
    if (!fork && avail > size) {
        free(b);
        return E_RANGE;
    }
    uint64_t n = avail < size ? avail : size;
    bool ok = mac_copyout(value, b + from, n);
    free(b);
    if (!ok)
        return E_FAULT;
    r[0] = n;
    return 0;
}

static int do_set(bool by_fd, const uint64_t a[8], uint64_t r[2])
{
    (void)r;
    uint32_t options = (uint32_t)a[5];
    uint64_t value = a[2], size = a[3];
    uint32_t pos = (uint32_t)a[4];
    if (options & (XATTR_NOSECURITY | XATTR_NODEFAULT))
        return E_INVAL;
    char name[XATTR_MAXNAMELEN + 1];
    int err = name_of(a[1], name);
    if (err)
        return err;
    if (size && !value)
        return E_INVAL;
    if (size > 0x7fffffff)
        return E_2BIG;
    target t;
    if ((err = target_of(by_fd, a[0], options, &t)))
        return err == NO_HOST ? E_PERM : err;
    if ((options & (XATTR_CREATE | XATTR_REPLACE)) == (XATTR_CREATE | XATTR_REPLACE))
        return E_INVAL;
    bool fork = strcmp(name, RESOURCEFORK) == 0;
    if (pos && !fork)
        return E_INVAL;
    if (strcmp(name, FINDERINFO) == 0 && size != FINDERINFO_SIZE)
        return E_RANGE;
    uint8_t *in = malloc(size ? (size_t)size : 1);
    if (!in)
        return E_NOMEM;
    if (!mac_copyin(in, value, size)) {
        free(in);
        return E_FAULT;
    }
    int64_t rc;
    if (fork && pos) {
        int64_t old = host_op(MH_XATTR_GET, &t, name, NULL, 0, 0);
        if (old < 0 && old != -E_NOATTR) {
            free(in);
            return (int)-old;
        }
        uint64_t have = old < 0 ? 0 : (uint64_t)old, total = pos + size > have ? pos + size : have;
        uint8_t *all = calloc(1, (size_t)total ? (size_t)total : 1);
        if (!all) {
            free(in);
            return E_NOMEM;
        }
        if (have)
            host_op(MH_XATTR_GET, &t, name, all, (size_t)have, 0);
        memcpy(all + pos, in, (size_t)size);
        rc = host_op(MH_XATTR_SET, &t, name, all, (size_t)total, options & (XATTR_CREATE | XATTR_REPLACE));
        free(all);
    } else {
        rc = host_op(MH_XATTR_SET, &t, name, in, (size_t)size, options & (XATTR_CREATE | XATTR_REPLACE));
    }
    free(in);
    return rc < 0 ? (int)-rc : 0;
}

static int do_remove(bool by_fd, const uint64_t a[8])
{
    uint32_t options = (uint32_t)a[2];
    if (options & (XATTR_NOSECURITY | XATTR_NODEFAULT))
        return E_INVAL;
    char name[XATTR_MAXNAMELEN + 1];
    target t;
    int err;
    if (by_fd) {
        if ((err = target_of(true, a[0], options, &t)))
            return err == NO_HOST ? E_NOATTR : err;
        if ((err = name_of(a[1], name)))
            return err;
    } else {
        if ((err = name_of(a[1], name)))
            return err;
        if ((err = target_of(false, a[0], options, &t)))
            return err;
    }
    int64_t rc = host_op(MH_XATTR_REMOVE, &t, name, NULL, 0, 0);
    return rc < 0 ? (int)-rc : 0;
}

static int do_list(bool by_fd, const uint64_t a[8], uint64_t r[2])
{
    uint32_t options = (uint32_t)a[3];
    uint64_t buf = a[1], size = a[2];
    if (options & (XATTR_NOSECURITY | XATTR_NODEFAULT))
        return E_INVAL;
    target t;
    int err = target_of(by_fd, a[0], options, &t);
    if (err == NO_HOST) {
        r[0] = 0;
        return 0;
    }
    if (err)
        return err;
    int64_t len = host_op(MH_XATTR_LIST, &t, NULL, NULL, 0, 0);
    if (len < 0)
        return (int)-len;
    if (!buf || !size) {
        r[0] = (uint64_t)len;
        return 0;
    }
    if ((uint64_t)len > size)
        return E_RANGE;
    uint8_t *b = malloc(len ? (size_t)len : 1);
    if (!b)
        return E_NOMEM;
    int64_t got = host_op(MH_XATTR_LIST, &t, NULL, b, (size_t)len, 0);
    if (got < 0) {
        free(b);
        return (int)-got;
    }
    bool ok = mac_copyout(buf, b, (uint64_t)got);
    free(b);
    if (!ok)
        return E_FAULT;
    r[0] = (uint64_t)got;
    return 0;
}

int mac_sys_a_xattr(uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    r[0] = 0;
    switch (nr) {
    case 234:
    case 235:
        return do_get(nr == 235, a, r);
    case 236:
    case 237:
        return do_set(nr == 237, a, r);
    case 238:
    case 239:
        return do_remove(nr == 239, a);
    case 240:
    case 241:
        return do_list(nr == 241, a, r);
    default:
        return E_INVAL;
    }
}
