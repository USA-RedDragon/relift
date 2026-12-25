/**
 * @file sys_fs.c
 * @brief File system calls shared by every architecture: truncate, fchdir,
 * chroot, sync, syncfs, sync_file_range, fallocate, renameat2 and
 * faccessat2. Each checks its arguments in the kernel's order, so the
 * errors match, and runs on the host through hostfs2.h. Paths resolve under
 * the guest root as in fs.c.
 */
#include "sys_fs.h"
#include "arch.h"
#include "hostfs2.h"
#include "linux_priv.h"

#include <string.h>

enum {
    PATH_CAP = 4096,
    AT_NOFOLLOW = 0x100,
    AT_EACCESS = 0x200,
    AT_EMPTY = 0x1000,
    L_RENAME_NOREPLACE = 1,
    L_RENAME_EXCHANGE = 2,
    L_RENAME_WHITEOUT = 4,
    FL_KEEP = 1,
    FL_PUNCH = 2,
    FL_COLLAPSE = 8,
    FL_ZERO = 0x10,
    FL_INSERT = 0x20,
    FL_UNSHARE = 0x40,
    FL_WRITE_ZEROES = 0x80,
};

/** @brief The host path and directory of a guest *at path (dirfd sign-extended from 32 bits): 0 or -errno. */
static int64_t at_path(uint64_t dirfd, uint64_t addr, bool follow, char *path, char *hp, int *dir)
{
    int64_t rc = lx_cstr(addr, path, PATH_CAP);
    if (rc < 0)
        return rc;
    rc = lx_dir_arg((int64_t)(int32_t)dirfd, path, dir);
    return rc < 0 ? rc : lx_host_path_at(path, hp, PATH_CAP, follow);
}

/** @brief The Linux S_IF type of host descriptor h, or -errno. */
static int64_t fd_type(int h)
{
    l_stat st;
    int64_t rc = hio_fstat(h, &st);
    return rc < 0 ? rc : (int64_t)(st.st_mode & L_S_IFMT);
}

/** @brief truncate(2) of the path at addr to len bytes. */
static int64_t truncate_path(uint64_t addr, int64_t len)
{
    if (len < 0)
        return -L_EINVAL;
    char path[PATH_CAP], hp[PATH_CAP];
    int dir;
    int64_t rc = at_path((uint64_t)(int64_t)L_AT_FDCWD, addr, true, path, hp, &dir);
    if (rc < 0)
        return rc;
    l_stat st;
    rc = hio_stat(dir, hp, false, &st);
    if (rc < 0)
        return rc;
    if ((st.st_mode & L_S_IFMT) == L_S_IFDIR)
        return -L_EISDIR;
    if ((st.st_mode & L_S_IFMT) != L_S_IFREG)
        return -L_EINVAL;
    int64_t h = hio_open(dir, hp, L_O_WRONLY, 0);
    if (h < 0)
        return h;
    rc = hio_ftruncate((int)h, (uint64_t)len);
    hio_close((int)h);
    return rc;
}

static int64_t sys_truncate(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return truncate_path(a[0], (int64_t)a[1]);
}

/** @brief fchdir(2): a host directory, or a directory of program files by its guest path. */
static int64_t sys_fchdir(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    const char *vdir = lx_vdir_fd((int)a[0]);
    if (vdir) {
        char hp[PATH_CAP];
        int64_t rc = lx_host_path(vdir, hp, sizeof hp);
        return rc < 0 ? rc : hio_chdir(hp);
    }
    if (lx_virt_fd((int)a[0]))
        return -L_ENOTDIR;
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    int64_t t = fd_type(h);
    if (t < 0)
        return t;
    return t == L_S_IFDIR ? hio_fchdir(h) : -L_ENOTDIR;
}

/** @brief chroot(2): the path must name a directory; then the guest lacks CAP_SYS_CHROOT, so EPERM. */
static int64_t sys_chroot(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char path[PATH_CAP], hp[PATH_CAP];
    int dir;
    int64_t rc = at_path((uint64_t)(int64_t)L_AT_FDCWD, a[0], true, path, hp, &dir);
    if (rc < 0)
        return rc;
    l_stat st;
    rc = hio_stat(dir, hp, false, &st);
    if (rc < 0)
        return rc;
    if ((st.st_mode & L_S_IFMT) != L_S_IFDIR)
        return -L_ENOTDIR;
    rc = hio_access(dir, hp, 1);
    return rc < 0 ? rc : -L_EPERM;
}

static int64_t sys_sync(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    hio_sync();
    return 0;
}

static int64_t sys_syncfs(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (lx_virt_fd((int)a[0]) || lx_vdir_fd((int)a[0]))
        return 0;
    int h = lx_host_fd((int)a[0]);
    return h < 0 ? -L_EBADF : hio_syncfs(h);
}

/** @brief sync_file_range(2) with its arguments in the generic order: descriptor, offset, count, flags. */
static int64_t sync_range(int fd, int64_t off, int64_t n, uint32_t flags)
{
    bool virt = lx_virt_fd(fd) || lx_vdir_fd(fd);
    int h = lx_host_fd(fd);
    if (h < 0 && !virt)
        return -L_EBADF;
    if (flags & ~7u)
        return -L_EINVAL;
    int64_t end;
    if (off < 0 || n < 0 || __builtin_add_overflow(off, n, &end))
        return -L_EINVAL;
    if (virt)
        return 0;
    int64_t t = fd_type(h);
    if (t < 0)
        return t;
    if (t != L_S_IFREG && t != L_S_IFDIR && t != L_S_IFLNK && t != L_S_IFBLK)
        return -L_ESPIPE;
    return hio_sync_range(h, off, n, flags);
}

static int64_t sys_sync_file_range(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return sync_range((int)a[0], (int64_t)a[1], (int64_t)a[2], (uint32_t)a[3]);
}

/** @brief fallocate(2): the mode and range checks, then the descriptor's access and type, then the size limit, in the kernel's order. */
static int64_t sys_fallocate(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t mode = (uint32_t)a[1];
    int64_t off = (int64_t)a[2], len = (int64_t)a[3];
    if (off < 0 || len <= 0)
        return -L_EINVAL;
    const uint32_t kinds = FL_PUNCH | FL_COLLAPSE | FL_ZERO | FL_INSERT | FL_UNSHARE | FL_WRITE_ZEROES;
    if (mode & ~(kinds | FL_KEEP))
        return -L_ENOTSUP;
    switch (mode & kinds) {
    case 0:
    case FL_UNSHARE:
    case FL_ZERO:
        break;
    case FL_PUNCH:
        if (!(mode & FL_KEEP))
            return -L_ENOTSUP;
        break;
    case FL_COLLAPSE:
    case FL_INSERT:
    case FL_WRITE_ZEROES:
        if (mode & FL_KEEP)
            return -L_ENOTSUP;
        break;
    default:
        return -L_ENOTSUP;
    }
    if (lx_virt_fd((int)a[0]) || lx_vdir_fd((int)a[0]))
        return -L_EBADF;
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    int64_t fl = hio_get_status_flags(h);
    if (fl < 0)
        return fl;
    if ((fl & L_O_ACCMODE) == L_O_RDONLY)
        return -L_EBADF;
    int64_t t = fd_type(h);
    if (t < 0)
        return t;
    if (t == L_S_IFIFO)
        return -L_ESPIPE;
    if (t == L_S_IFDIR)
        return -L_EISDIR;
    if (t != L_S_IFREG && t != L_S_IFBLK)
        return -L_ENODEV;
    int64_t end;
    if (__builtin_add_overflow(off, len, &end))
        return -L_EFBIG;
#if !defined(__linux__)
    if (mode & (FL_COLLAPSE | FL_INSERT | FL_WRITE_ZEROES))
        return -L_ENOTSUP;
    if (mode & FL_UNSHARE)
        return 0;
#endif
    return hio_fallocate(h, mode, off, len);
}

static int64_t sys_renameat2(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[4];
    if (flags & ~(uint32_t)(L_RENAME_NOREPLACE | L_RENAME_EXCHANGE | L_RENAME_WHITEOUT))
        return -L_EINVAL;
    if ((flags & L_RENAME_NOREPLACE) && (flags & L_RENAME_EXCHANGE))
        return -L_EINVAL;
    if ((flags & L_RENAME_WHITEOUT) && (flags & L_RENAME_EXCHANGE))
        return -L_EINVAL;
    if (!flags)
        return lx_dispatch(c, mem, NR_renameat, a);
    char op[PATH_CAP], np[PATH_CAP], ho[PATH_CAP], hn[PATH_CAP];
    int od, nd;
    int64_t rc = at_path(a[0], a[1], false, op, ho, &od);
    if (rc == 0)
        rc = at_path(a[2], a[3], false, np, hn, &nd);
    return rc < 0 ? rc : hio_rename2(od, ho, nd, hn, flags);
}

/** @brief faccessat2(2): faccessat with AT_EACCESS (the guest's real and effective ids are the same), AT_SYMLINK_NOFOLLOW and AT_EMPTY_PATH. */
static int64_t sys_faccessat2(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    uint64_t flags = a[3];
    if (flags & ~(uint64_t)(AT_NOFOLLOW | AT_EACCESS | AT_EMPTY))
        return -L_EINVAL;
    if (a[2] & ~7ull)
        return -L_EINVAL;
    char p0;
    if ((flags & AT_EMPTY) && lx_get(&p0, a[1], 1) && p0 == 0) {
        if (lx_virt_fd((int)a[0]) || lx_vdir_fd((int)a[0]))
            return (a[2] & 2) ? -L_EACCES : 0;
        if ((int32_t)a[0] == L_AT_FDCWD)
            return hio_access(HIO_CWD, ".", (uint32_t)a[2]);
        int h = lx_host_fd((int)a[0]);
        return h < 0 ? -L_EBADF : hio_access_fd(h, (uint32_t)a[2]);
    }
    if (flags & AT_NOFOLLOW) {
        char path[PATH_CAP], hp[PATH_CAP];
        int dir;
        int64_t rc = at_path(a[0], a[1], false, path, hp, &dir);
        if (rc < 0)
            return rc;
        l_stat st;
        rc = hio_stat(dir, hp, true, &st);
        if (rc < 0)
            return rc;
        if ((st.st_mode & L_S_IFMT) == L_S_IFLNK)
            return 0;
    }
    return lx_dispatch(c, mem, NR_faccessat, (uint64_t[6]){ a[0], a[1], a[2], 0, 0, 0 });
}

lx_sys_fn *lx_sys_fs_call(uint32_t nr)
{
    switch (nr) {
    case NR_truncate: return sys_truncate;
    case NR_fchdir: return sys_fchdir;
    case NR_chroot: return sys_chroot;
    case NR_sync: return sys_sync;
    case NR_syncfs: return sys_syncfs;
    case NR_sync_file_range: return sys_sync_file_range;
    case NR_fallocate: return sys_fallocate;
    case NR_renameat2: return sys_renameat2;
    case NR_faccessat2: return sys_faccessat2;
    default: return NULL;
    }
}
