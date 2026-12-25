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

#include "compat.h"
#include "gorder.h"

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

/** @brief setfsuid(2) and setfsgid(2): the previous id; -1 changes nothing and only reads it. */
static int64_t sys_setfsuid(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return hio_setfsid(false, (uint32_t)a[0]);
}

static int64_t sys_setfsgid(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return hio_setfsid(true, (uint32_t)a[0]);
}

/** @brief select(2) with a struct timeval of the guest's longs at tvp (0 for none), which gets the time that remains. */
static int64_t select_tv(int64_t n, const uint64_t sets[3], uint64_t tvp)
{
    if ((int32_t)n < 0)
        return -L_EINVAL;
    int64_t timeout = -1, left;
    if (tvp) {
        int64_t tv[2];
        if (!lx_get_longs(tvp, tv, 2))
            return -L_EFAULT;
        int64_t sec = tv[0] + tv[1] / 1000000, nsec = tv[1] % 1000000 * 1000;
        if (sec < 0 || nsec < 0)
            return -L_EINVAL;
        timeout = sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX : sec * 1000000000 + nsec;
    }
    int64_t r = lx_select((int)n, sets, timeout, &left);
    if (tvp && timeout > 0 && (r >= 0 || r == -L_ERESTARTNOHAND)) {
        const int64_t back[2] = { left / 1000000000, left % 1000000000 / 1000 };
        lx_put_longs(tvp, back, 2);
    }
    return r;
}

int64_t lx_fs_select(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    const uint64_t sets[3] = { a[1], a[2], a[3] };
    return select_tv((int64_t)a[0], sets, a[4]);
}

int64_t lx_fs_old_select(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t v[5];
    for (int i = 0; i < 5; i++)
        if (!lx_get_ptr(a[0] + (uint64_t)i * lx_arch_word, &v[i]))
            return -L_EFAULT;
    const uint64_t sets[3] = { v[1], v[2], v[3] };
    return select_tv((int64_t)(int32_t)v[0], sets, v[4]);
}

int64_t lx_fs_getdents(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    lx_mutex_lock(&lx_big);
    int64_t r = lx_getdents((int)a[0], a[1], (uint32_t)a[2], LX_DIRENT_OLD);
    lx_mutex_unlock(&lx_big);
    return r;
}

int64_t lx_fs_readdir(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    lx_mutex_lock(&lx_big);
    int64_t r = lx_getdents((int)a[0], a[1], 2 * lx_arch_word + 2 + 256, LX_DIRENT_READDIR);
    lx_mutex_unlock(&lx_big);
    return r;
}

/** @brief ustat(2): struct ustat is an int of free blocks, the guest's ino_t of free inodes and two 6-byte names the kernel leaves empty. */
int64_t lx_fs_ustat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t bfree, ffree;
    int64_t rc = hio_ustat((uint32_t)a[0], &bfree, &ffree);
    if (rc < 0)
        return rc;
    uint8_t o[32];
    memset(o, 0, sizeof o);
    uint32_t t = (uint32_t)bfree;
    memcpy(o, &t, 4);
    if (lx_arch_word == 8) {
        memcpy(o + 8, &ffree, 8);
        return lx_put_as(a[1], o, "w4bq12b4b") ? 0 : -L_EFAULT;
    }
    uint32_t i = ffree > 0xffffffffu ? 0xffffffffu : (uint32_t)ffree;
    memcpy(o + 4, &i, 4);
    return lx_put_as(a[1], o, "2w12b") ? 0 : -L_EFAULT;
}

/** @brief An id that does not fit 16 bits, as the kernel's high2lowuid gives it: the overflow id 65534. */
static uint16_t id16(uint32_t id) { return id > 0xffff ? 65534 : (uint16_t)id; }

/** @brief The kernel's old_encode_dev: an 8-bit major and minor in 16 bits. */
static uint16_t old_dev(uint64_t d) { return (uint16_t)((((d >> 8) & 0xfff) << 8) | (d & 0xff)); }

/** @brief Writes st as i386's struct __old_kernel_stat (32 bytes), with the kernel's EOVERFLOW checks. */
static int64_t put_old_stat(uint64_t addr, const l_stat *st)
{
    if (st->st_ino > 0xffff || st->st_nlink > 0xffff || (uint64_t)st->st_size > 0x7fffffff)
        return -L_EOVERFLOW;
    uint16_t h[7] = { old_dev(st->st_dev), (uint16_t)st->st_ino, (uint16_t)st->st_mode, (uint16_t)st->st_nlink, id16(st->st_uid), id16(st->st_gid), old_dev(st->st_rdev) };
    uint32_t w[4] = { (uint32_t)st->st_size, (uint32_t)st->st_atime_sec, (uint32_t)st->st_mtime_sec, (uint32_t)st->st_ctime_sec };
    uint8_t o[32];
    memset(o, 0, sizeof o);
    memcpy(o, h, 14);
    memcpy(o + 16, w, 16);
    return lx_put_as(addr, o, "7h2b4w") ? 0 : -L_EFAULT;
}

/** @brief Writes st as i386's struct stat (64 bytes, 32-bit fields and 16-bit ids), with the kernel's EOVERFLOW checks. */
static int64_t put_stat32(uint64_t addr, const l_stat *st)
{
    if (st->st_ino > 0xffffffffull || st->st_nlink > 0xffff || (uint64_t)st->st_size > 0x7fffffff)
        return -L_EOVERFLOW;
    uint8_t o[64];
    memset(o, 0, sizeof o);
    uint32_t w0[2] = { (uint32_t)st->st_dev, (uint32_t)st->st_ino };
    uint16_t h[4] = { (uint16_t)st->st_mode, (uint16_t)st->st_nlink, id16(st->st_uid), id16(st->st_gid) };
    uint32_t w1[12] = { (uint32_t)st->st_rdev, (uint32_t)st->st_size, (uint32_t)st->st_blksize, (uint32_t)st->st_blocks,
                        (uint32_t)st->st_atime_sec, (uint32_t)st->st_atime_ns, (uint32_t)st->st_mtime_sec, (uint32_t)st->st_mtime_ns,
                        (uint32_t)st->st_ctime_sec, (uint32_t)st->st_ctime_ns, 0, 0 };
    memcpy(o, w0, 8);
    memcpy(o + 8, h, 8);
    memcpy(o + 16, w1, 48);
    return lx_put_as(addr, o, "2w4h12w") ? 0 : -L_EFAULT;
}

/** @brief The path stat calls of i386's old layouts: put writes the layout. */
static int64_t stat_path_as(uint64_t path, uint64_t buf, bool nofollow, int64_t (*put)(uint64_t, const l_stat *))
{
    l_stat st;
    int64_t rc = lx_stat_at((int64_t)L_AT_FDCWD, path, nofollow ? AT_NOFOLLOW : 0, &st);
    return rc < 0 ? rc : put(buf, &st);
}

static int64_t stat_fd_as(int fd, uint64_t buf, int64_t (*put)(uint64_t, const l_stat *))
{
    l_stat st;
    int64_t rc = lx_stat_fd(fd, &st);
    return rc < 0 ? rc : put(buf, &st);
}

int64_t lx_fs_oldstat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return stat_path_as(a[0], a[1], false, put_old_stat);
}

int64_t lx_fs_oldlstat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return stat_path_as(a[0], a[1], true, put_old_stat);
}

int64_t lx_fs_oldfstat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return stat_fd_as((int)a[0], a[1], put_old_stat);
}

int64_t lx_fs_stat32(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return stat_path_as(a[0], a[1], false, put_stat32);
}

int64_t lx_fs_lstat32(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return stat_path_as(a[0], a[1], true, put_stat32);
}

int64_t lx_fs_fstat32(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return stat_fd_as((int)a[0], a[1], put_stat32);
}

/** @brief Writes st as i386's packed struct statfs64 after checking the size argument against its 84 bytes. */
static int64_t put_statfs64(uint64_t size, uint64_t addr, int64_t rc, const l_statfs *st)
{
    if (rc < 0)
        return rc;
    uint8_t o[84];
    uint32_t w0[2] = { (uint32_t)st->f_type, (uint32_t)st->f_bsize };
    uint64_t q[5] = { st->f_blocks, st->f_bfree, st->f_bavail, st->f_files, st->f_ffree };
    uint32_t w1[9] = { (uint32_t)st->f_fsid[0], (uint32_t)st->f_fsid[1], (uint32_t)st->f_namelen, (uint32_t)st->f_frsize, (uint32_t)st->f_flags, 0, 0, 0, 0 };
    (void)size;
    memcpy(o, w0, 8);
    memcpy(o + 8, q, 40);
    memcpy(o + 48, w1, 36);
    return lx_put_as(addr, o, "2w5q9w") ? 0 : -L_EFAULT;
}

int64_t lx_fs_statfs64(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if ((uint32_t)a[1] != 84)
        return -L_EINVAL;
    l_statfs st;
    return put_statfs64(a[1], a[2], lx_statfs_path(a[0], &st), &st);
}

int64_t lx_fs_fstatfs64(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if ((uint32_t)a[1] != 84)
        return -L_EINVAL;
    l_statfs st;
    return put_statfs64(a[1], a[2], lx_statfs_fd((int)a[0], &st), &st);
}

/** @brief i386's sendfile(2) with a 32-bit offset: the shared sendfile on a 64-bit copy of it, written back; an offset past 2 GiB - 1 is EOVERFLOW as the kernel gives it. */
int64_t lx_fs_sendfile32(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (!a[2])
        return lx_sendfile_run((int)a[0], (int)a[1], NULL, (uint32_t)a[3]);
    uint32_t o32;
    if (!lx_get_u32s(a[2], &o32, 1))
        return -L_EFAULT;
    int64_t off = (int32_t)o32;
    int64_t r = lx_sendfile_run((int)a[0], (int)a[1], &off, (uint32_t)a[3]);
    if (r == -L_EBADF || off < 0)
        return r;
    if (off > 0x7fffffff)
        return -L_EOVERFLOW;
    o32 = (uint32_t)off;
    return lx_put_u32s(a[2], &o32, 1) ? r : -L_EFAULT;
}

/** @brief uselib(2): the path must name a regular file the process may execute; then no binary format the kernel has (a.out alone had libraries) loads it, so ENOEXEC. */
int64_t lx_fs_uselib(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char path[PATH_CAP], hp[PATH_CAP];
    int dir;
    int64_t rc = at_path((uint64_t)(int64_t)L_AT_FDCWD, a[0], true, path, hp, &dir);
    if (rc < 0)
        return rc;
    l_stat st;
    rc = lx_stat_at((int64_t)L_AT_FDCWD, a[0], 0, &st);
    if (rc < 0)
        return rc;
    if ((st.st_mode & L_S_IFMT) != L_S_IFREG)
        return -L_EACCES;
    rc = hio_access(dir, hp, 5);
    return rc < 0 ? rc : -L_ENOEXEC;
}

lx_sys_fn *lx_sys_fs_call(uint32_t nr)
{
    switch (nr) {
    case NR_setfsuid: return sys_setfsuid;
    case NR_setfsgid: return sys_setfsgid;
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
