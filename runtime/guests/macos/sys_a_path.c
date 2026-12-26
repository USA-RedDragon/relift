/**
 * @file sys_a_path.c
 * @brief The path calls that name a file relative to the working directory, as xnu's vfs_syscalls.c answers them:
 * link, unlink, mknod, chmod, chown, symlink, readlink, rename, mkfifo, mkdir and rmdir are their *at forms with
 * AT_FDCWD (xnu's own implementation), answered by sys_b_at.c; fchmod and fchown act on a descriptor's file (a pipe
 * or socket's mode and owner are its own on the Mac, refused here with EINVAL as a descriptor with no vnode); pwrite
 * writes at an offset without moving the file position (ESPIPE on a pipe or socket, EINVAL for a negative offset,
 * EBADF for a descriptor not open for writing).
 */
#include "mhost.h"
#include "mhost_a.h"
#include "sys_a.h"

#include <string.h>

enum {
    E_BADF = 9,
    E_FAULT = 14,
    E_INVAL = 22,
    E_SPIPE = 29,
    D_AT_FDCWD = -2,
    D_AT_REMOVEDIR = 0x80,
};

static int at(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t r[2])
{
    const uint64_t b[8] = { a0, a1, a2, a3, a4, 0, 0, 0 };
    return mac_sys_b_at(nr, b, r);
}

static const uint64_t CWD = (uint64_t)(int64_t)D_AT_FDCWD;

static int do_fdmode(bool own, uint64_t fd, uint64_t x, uint64_t y)
{
    mac_fd *f = mac_fd_of(fd);
    if (!f)
        return E_BADF;
    if (f->mem || f->host < 0 || f->dtype != MAC_DTYPE_VNODE)
        return E_INVAL;
    int64_t rc = own ? mh_fchown(f->host, (uint32_t)x, (uint32_t)y) : mh_fchmod(f->host, (uint32_t)x & 07777);
    return rc < 0 ? (int)-rc : 0;
}

static int do_pwrite(uint64_t fd, uint64_t buf, uint64_t n, int64_t off, uint64_t r[2])
{
    mac_fd *f = mac_fd_of(fd);
    if (!f)
        return E_BADF;
    if (f->dtype == MAC_DTYPE_PIPE || f->dtype == MAC_DTYPE_SOCKET)
        return E_SPIPE;
    if (f->mem || f->host < 0 || mh_fd_access(f->host) == 0)
        return E_BADF;
    if (off < 0)
        return E_INVAL;
    if (!mac_user_span(buf, n, RL_VM_R))
        return E_FAULT;
    int64_t k = mh_pwrite(f->host, n ? (const void *)mac_host(buf) : (const void *)"", n, (uint64_t)off);
    if (k < 0)
        return (int)-k;
    r[0] = (uint64_t)k;
    return 0;
}

int mac_sys_a_path(uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    r[0] = 0;
    switch (nr) {
    case 9:
        return at(471, CWD, a[0], CWD, a[1], 0, r);
    case 10:
        return at(472, CWD, a[0], 0, 0, 0, r);
    case 137:
        return at(472, CWD, a[0], D_AT_REMOVEDIR, 0, 0, r);
    case 14:
        return at(554, CWD, a[0], a[1], a[2], 0, r);
    case 132:
        return at(553, CWD, a[0], a[1], 0, 0, r);
    case 15:
        return at(467, CWD, a[0], a[1], 0, 0, r);
    case 16:
        return at(468, CWD, a[0], a[1], a[2], 0, r);
    case 57:
        return at(474, a[0], CWD, a[1], 0, 0, r);
    case 58:
        return at(473, CWD, a[0], a[1], a[2], 0, r);
    case 128:
        return at(465, CWD, a[0], CWD, a[1], 0, r);
    case 136:
        return at(475, CWD, a[0], a[1], 0, 0, r);
    case 123:
        return do_fdmode(true, a[0], a[1], a[2]);
    case 124:
        return do_fdmode(false, a[0], a[1], 0);
    case 154:
        return do_pwrite(a[0], a[1], a[2], (int64_t)a[3], r);
    default:
        return E_INVAL;
    }
}
