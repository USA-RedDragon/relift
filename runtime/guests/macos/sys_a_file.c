/**
 * @file sys_a_file.c
 * @brief File attribute calls as xnu's vfs_syscalls.c answers them: chflags and fchflags (the host keeps the Darwin
 * flags it can: all of them on a Mac, UF_NODUMP on Linux; another flag the volume cannot hold is ENOTSUP, as on a
 * volume without it), utimes and futimes (struct timeval pairs, NULL for now; microseconds carried into seconds as
 * the Mac stores them), revoke (only a character or block device, owner or root) and undelete (refused: no volume
 * relift serves keeps whiteouts).
 */
#include "mhost.h"
#include "mhost_a.h"
#include "sys_a.h"

#include <stdio.h>
#include <string.h>

enum {
    E_PERM = 1,
    E_BADF = 9,
    E_FAULT = 14,
    E_NOTSUP = 45,
};

static int host_of(uint64_t path_at, char *host, size_t n, mh_file *st)
{
    char path[1024];
    if (!mac_get_str(path, path_at, sizeof path))
        return E_FAULT;
    const char *h = mac_host_path(path, host, n);
    if (h != host)
        snprintf(host, n, "%s", h);
    int64_t rc = mh_stat(MH_CWD, host, false, st);
    return rc < 0 ? (int)-rc : 0;
}

static int fd_host(uint64_t fd, int *h)
{
    if (fd >= MAC_FDS || !mac.fds[fd].used)
        return E_BADF;
    mac_fd *f = &mac.fds[fd];
    if (f->mem || f->host < 0 || f->dtype != MAC_DTYPE_VNODE)
        return E_NOTSUP;
    *h = f->host;
    return 0;
}

static int do_utimes(bool by_fd, uint64_t arg, uint64_t tv_at)
{
    int64_t t[4], *tp = NULL;
    if (tv_at) {
        int64_t tv[4];
        if (!mac_copyin(tv, tv_at, sizeof tv))
            return E_FAULT;
        for (int i = 0; i < 2; i++) {
            int64_t sec = tv[2 * i], usec = (int32_t)tv[2 * i + 1];
            sec += usec / 1000000;
            usec %= 1000000;
            if (usec < 0) {
                usec += 1000000;
                sec--;
            }
            t[2 * i] = sec;
            t[2 * i + 1] = usec * 1000;
        }
        tp = t;
    }
    int64_t rc;
    if (by_fd) {
        int h;
        int err = fd_host(arg, &h);
        if (err)
            return err == E_NOTSUP ? E_BADF : err;
        rc = mh_utimes(h, NULL, tp);
    } else {
        char host[1024];
        mh_file st;
        int err = host_of(arg, host, sizeof host, &st);
        if (err)
            return err;
        rc = mh_utimes(-1, host, tp);
    }
    return rc < 0 ? (int)-rc : 0;
}

static bool privileged(void)
{
    mh_identity id;
    return (mh_ids(&id) == 0 || mh_cred_get(&id) == 0) && id.euid == 0;
}

static int do_chflags(bool by_fd, uint64_t arg, uint32_t flags)
{
    int64_t rc;
    int perm = (flags & 0xffff0000u) && !privileged() ? E_PERM : 0;
    if (by_fd) {
        int h;
        int err = fd_host(arg, &h);
        if (err)
            return err;
        if (perm)
            return perm;
        rc = mh_chflags(h, NULL, flags);
    } else {
        char host[1024];
        mh_file st;
        int err = host_of(arg, host, sizeof host, &st);
        if (err)
            return err;
        if (perm)
            return perm;
        rc = mh_chflags(-1, host, flags);
    }
    return rc < 0 ? (int)-rc : 0;
}

static int do_revoke(uint64_t path_at)
{
    char host[1024];
    mh_file st;
    int err = host_of(path_at, host, sizeof host, &st);
    if (err)
        return err;
    uint32_t type = st.mode & 0170000;
    if (type != 0020000 && type != 0060000)
        return E_NOTSUP;
    mh_identity id;
    if ((mh_ids(&id) != 0 && mh_cred_get(&id) != 0) || (id.euid != st.uid && id.euid != 0))
        return E_PERM;
    int64_t rc = mh_revoke(host);
    return rc < 0 ? (int)-rc : 0;
}

int mac_sys_a_file(uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    r[0] = 0;
    switch (nr) {
    case 34:
        return do_chflags(false, a[0], (uint32_t)a[1]);
    case 35:
        return do_chflags(true, (uint32_t)a[0], (uint32_t)a[1]);
    case 56:
        return do_revoke(a[0]);
    case 138:
        return do_utimes(false, a[0], a[1]);
    case 139:
        return do_utimes(true, (uint32_t)a[0], a[1]);
    case 205:
        return E_PERM;
    default:
        return 22;
    }
}
