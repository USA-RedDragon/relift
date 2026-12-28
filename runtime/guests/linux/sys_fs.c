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
#include "mnt.h"

#include "compat.h"
#include "gorder.h"

#include <stdlib.h>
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
    int64_t ro = lx_mnt_write_ok();
    l_stat st;
    rc = hio_stat(dir, hp, false, &st);
    if (rc < 0)
        return rc;
    if ((st.st_mode & L_S_IFMT) == L_S_IFDIR)
        return -L_EISDIR;
    if (ro < 0)
        return ro;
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
    if (t != L_S_IFDIR)
        return -L_ENOTDIR;
    int64_t rc = hio_fchdir(h);
    char guest[PATH_CAP];
    if (rc == 0 && lx_mnt_active() && lx_fd_guest_dir((int)a[0], guest, sizeof guest) == 0)
        lx_mnt_set_cwd(guest);
    return rc;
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
        rc = lx_mnt_write_ok();
    uint64_t from = lx_mnt_last().id;
    if (rc == 0)
        rc = at_path(a[2], a[3], false, np, hn, &nd);
    if (rc == 0)
        rc = lx_mnt_write_ok();
    if (rc == 0 && lx_mnt_active() && lx_mnt_last().id != from)
        rc = -L_EXDEV;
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

/** @brief Serializes 32-bit statfs64, packed or with ABI tail padding. */
static int64_t put_statfs64(bool aligned, uint64_t addr, int64_t rc, const l_statfs *st)
{
    if (rc < 0)
        return rc;
    uint8_t o[88] = { 0 };
    uint32_t w0[2] = { (uint32_t)st->f_type, (uint32_t)st->f_bsize };
    uint64_t q[5] = { st->f_blocks, st->f_bfree, st->f_bavail, st->f_files, st->f_ffree };
    uint32_t w1[9] = { (uint32_t)st->f_fsid[0], (uint32_t)st->f_fsid[1], (uint32_t)st->f_namelen, (uint32_t)st->f_frsize, (uint32_t)st->f_flags, 0, 0, 0, 0 };
    memcpy(o, w0, 8);
    memcpy(o + 8, q, 40);
    memcpy(o + 48, w1, 36);
    return lx_put_as(addr, o, aligned ? "2w5q10w" : "2w5q9w") ? 0 : -L_EFAULT;
}

static int64_t statfs64_word32(const uint64_t a[6], bool fd, bool aligned)
{
    if ((uint32_t)a[1] != (aligned ? 88u : 84u))
        return -L_EINVAL;
    l_statfs st;
    int64_t rc = fd ? lx_statfs_fd((int)a[0], &st) : lx_statfs_path(a[0], &st);
    return put_statfs64(aligned, a[2], rc, &st);
}

int64_t lx_fs_statfs64(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return statfs64_word32(a, false, false);
}

int64_t lx_fs_fstatfs64(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return statfs64_word32(a, true, false);
}

int64_t lx_fs_statfs64_aligned(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return statfs64_word32(a, false, true);
}

int64_t lx_fs_fstatfs64_aligned(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return statfs64_word32(a, true, true);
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

enum {
    RWF_ALL = 0x1ff,
    RWF_NOWAIT_ = 8,
    RWF_ATOMIC_ = 0x40,
    O_ACCESS = 3,
};

/** @brief The vectored transfers: preadv, pwritev, preadv2 and pwritev2 (v2, with pos -1 for the file position and RWF_ flags). */
static int64_t rw_vec(rl_ctx *c, uint8_t *mem, int fd, uint64_t iov, uint64_t cnt, int64_t pos, uint32_t flags, bool write, bool v2)
{
    if (pos < (v2 ? -1 : 0))
        return -L_EINVAL;
    bool virt = lx_virt_fd(fd) != NULL;
    int h = lx_host_fd(fd);
    if (h < 0 && !virt)
        return -L_EBADF;
    if (lx_vdir_fd(fd))
        return write ? -L_EBADF : -L_EISDIR;
    int64_t t = virt ? L_S_IFREG : fd_type(h);
    if (t < 0)
        return t;
    bool stream = t == L_S_IFIFO || t == L_S_IFSOCK;
    if (pos >= 0 && stream)
        return -L_ESPIPE;
    if (virt && write)
        return -L_EBADF;
    if (!virt) {
        int64_t fl = hio_get_status_flags(h);
        if (fl < 0)
            return fl;
        if ((fl & O_ACCESS) == (write ? L_O_RDONLY : L_O_WRONLY))
            return -L_EBADF;
    }
    uint64_t v[1024][2], total;
    int64_t rc = lx_iov_get(iov, cnt, v, &total, write ? RL_VM_R : RL_VM_W);
    if (rc < 0)
        return rc;
    if (flags & ~(uint32_t)RWF_ALL)
        return -L_ENOTSUP;
    if ((flags & RWF_ATOMIC_) && !write)
        return -L_ENOTSUP;
    if (virt || stream || (t != L_S_IFREG && t != L_S_IFDIR && t != L_S_IFBLK && pos == -1)) {
        if ((flags & RWF_NOWAIT_) && stream) {
            int64_t r = hio_poll(h, write ? L_POLLOUT : L_POLLIN, 0);
            if (r < 0)
                return r;
            if (!(r & (write ? L_POLLOUT | L_POLLERR : L_POLLIN | L_POLLHUP | L_POLLERR)))
                return -L_EAGAIN;
        }
        if (pos == -1)
            return lx_dispatch(c, mem, write ? NR_writev : NR_readv, (uint64_t[6]){ (uint64_t)fd, iov, cnt, 0, 0, 0 });
        int64_t done = 0;
        for (uint64_t i = 0; i < cnt; i++) {
            if (!v[i][1])
                continue;
            int64_t r = lx_dispatch(c, mem, write ? NR_pwrite64 : NR_pread64, (uint64_t[6]){ (uint64_t)fd, v[i][0], v[i][1], (uint64_t)(pos + done), 0, 0 });
            if (r < 0)
                return done ? done : r;
            done += r;
            if ((uint64_t)r < v[i][1])
                break;
        }
        return done;
    }
    hio_iov hv[1024];
    for (uint64_t i = 0; i < cnt; i++)
        hv[i] = (hio_iov){ mem + v[i][0], (size_t)v[i][1] };
    return hio_rw2(h, write, hv, (int)cnt, pos, flags);
}

static int64_t sys_preadv(rl_ctx *c, uint8_t *mem, const uint64_t a[6]) { return rw_vec(c, mem, (int)a[0], a[1], a[2], (int64_t)a[3], 0, false, false); }

static int64_t sys_pwritev(rl_ctx *c, uint8_t *mem, const uint64_t a[6]) { return rw_vec(c, mem, (int)a[0], a[1], a[2], (int64_t)a[3], 0, true, false); }

static int64_t sys_preadv2(rl_ctx *c, uint8_t *mem, const uint64_t a[6]) { return rw_vec(c, mem, (int)a[0], a[1], a[2], (int64_t)a[3], (uint32_t)a[5], false, true); }

static int64_t sys_pwritev2(rl_ctx *c, uint8_t *mem, const uint64_t a[6]) { return rw_vec(c, mem, (int)a[0], a[1], a[2], (int64_t)a[3], (uint32_t)a[5], true, true); }

enum {
    RES_NO_XDEV = 1,
    RES_NO_MAGICLINKS = 2,
    RES_NO_SYMLINKS = 4,
    RES_BENEATH = 8,
    RES_IN_ROOT = 0x10,
    RES_CACHED = 0x20,
    OPEN_VALID = 0xffffc3,
};

/** @brief Whether host path p is one of procfs's magic links: a process's exe, cwd or root, or an entry of its fd, ns or map_files directory. */
static bool magic_link(const char *p)
{
    if (strncmp(p, "/proc/", 6) != 0)
        return false;
    const char *slash = strrchr(p, '/');
    const char *name = slash + 1;
    if (!strcmp(name, "exe") || !strcmp(name, "cwd") || !strcmp(name, "root"))
        return true;
    size_t dir = (size_t)(slash - p);
    return (dir >= 3 && !strncmp(slash - 3, "/fd", 3)) || (dir >= 3 && !strncmp(slash - 3, "/ns", 3)) || (dir >= 10 && !strncmp(slash - 10, "/map_files", 10));
}

/** @brief Drops the last component of host path p, never shortening it below floor bytes. */
static void pop(char *p, size_t floor)
{
    size_t n = strlen(p);
    while (n > floor && p[n - 1] != '/')
        n--;
    if (n > floor)
        n--;
    if (n < floor)
        n = floor;
    if (!n) {
        strcpy(p, "/");
        return;
    }
    p[n] = 0;
}

/** @brief Whether host path p is root or lies below it. */
static bool under(const char *p, const char *root, size_t rl)
{
    return rl == 1 || (strncmp(p, root, rl) == 0 && (p[rl] == 0 || p[rl] == '/'));
}

/**
 * @brief openat2's walk with RESOLVE_ flags: resolves path from host
 * directory base under scope root (both host paths) as the kernel's
 * path walk does, one component at a time, into out. 0 or -errno.
 */
static int64_t resolve_walk(const char *base, const char *root, const char *path, uint64_t res, bool follow_last, bool may_create, char *out)
{
    char rest[PATH_CAP], next[PATH_CAP], target[PATH_CAP];
    size_t rl = strlen(root);
    bool scoped = (res & (RES_BENEATH | RES_IN_ROOT)) != 0;
    if (strlen(path) >= sizeof rest || strlen(base) >= PATH_CAP)
        return -L_ENAMETOOLONG;
    if (path[0] == '/') {
        if (res & RES_BENEATH)
            return -L_EXDEV;
        strcpy(out, root);
    } else {
        strcpy(out, base);
    }
    if (!out[0])
        strcpy(out, "/");
    strcpy(rest, path);
    l_stat st;
    int64_t rc = hio_stat(HIO_CWD, out, false, &st);
    if (rc < 0)
        return rc;
    uint64_t dev = st.st_dev;
    int links = 0;
    const char *p = rest;
    for (;;) {
        while (*p == '/')
            p++;
        if (!*p)
            return 0;
        size_t len = strcspn(p, "/");
        bool last = p[len] == 0 || strspn(p + len, "/") == strlen(p + len);
        if (len == 1 && p[0] == '.') {
            p += len;
            continue;
        }
        if (len == 2 && p[0] == '.' && p[1] == '.') {
            bool inside = under(out, root, rl);
            if (inside && strlen(out) <= rl) {
                if (res & RES_BENEATH)
                    return -L_EXDEV;
            } else {
                pop(out, inside || scoped ? rl : 1);
            }
            if ((res & RES_NO_XDEV) && hio_stat(HIO_CWD, out, false, &st) == 0 && st.st_dev != dev)
                return -L_EXDEV;
            p += len;
            continue;
        }
        size_t ol = strlen(out);
        if (ol + 1 + len >= sizeof next)
            return -L_ENAMETOOLONG;
        memcpy(next, out, ol);
        size_t at = ol;
        if (!ol || next[ol - 1] != '/')
            next[at++] = '/';
        memcpy(next + at, p, len);
        next[at + len] = 0;
        p += len;
        rc = hio_stat(HIO_CWD, next, true, &st);
        if (rc == -L_ENOENT && last && may_create) {
            strcpy(out, next);
            return 0;
        }
        if (rc < 0)
            return rc;
        if ((st.st_mode & L_S_IFMT) == L_S_IFLNK && (!last || follow_last)) {
            if (res & RES_NO_SYMLINKS)
                return -L_ELOOP;
            if ((res & RES_NO_MAGICLINKS) && magic_link(next))
                return -L_ELOOP;
            if (++links > 40)
                return -L_ELOOP;
            int64_t n = hio_readlink(HIO_CWD, next, target, sizeof target - 1);
            if (n < 0)
                return n;
            target[n] = 0;
            if (magic_link(next) && target[0] != '/') {
                strcpy(out, next);
                if (last)
                    return 0;
                continue;
            }
            if (target[0] == '/') {
                if (res & RES_BENEATH)
                    return -L_EXDEV;
                strcpy(out, root);
            }
            size_t tail = strlen(p);
            if ((size_t)n + 1 + tail >= sizeof rest)
                return -L_ENAMETOOLONG;
            memmove(rest + n + 1, p, tail + 1);
            memcpy(rest, target, (size_t)n);
            rest[n] = '/';
            p = rest;
            continue;
        }
        if (!last && (st.st_mode & L_S_IFMT) != L_S_IFDIR)
            return -L_ENOTDIR;
        if ((res & RES_NO_XDEV) && st.st_dev != dev)
            return -L_EXDEV;
        strcpy(out, next);
    }
}

int64_t lx_openat2(rl_ctx *c, uint8_t *mem, const uint64_t a[6], uint32_t (*flags_in)(uint32_t))
{
    (void)mem;
    uint64_t size = a[3];
    if (size < 24)
        return -L_EINVAL;
    if (size > L_PAGE)
        return -L_E2BIG;
    uint64_t how[3];
    if (!lx_get_u64s(a[2], how, 3))
        return -L_EFAULT;
    for (uint64_t at = 24; at < size; at++) {
        uint8_t b;
        if (!lx_get(&b, a[2] + at, 1))
            return -L_EFAULT;
        if (b)
            return -L_E2BIG;
    }
    if (how[0] >> 32)
        return -L_EINVAL;
    uint32_t flags = flags_in ? flags_in((uint32_t)how[0]) : (uint32_t)how[0];
    if (flags & ~(uint32_t)OPEN_VALID)
        return -L_EINVAL;
    if (how[1] & ~(uint64_t)07777)
        return -L_EINVAL;
    bool creating = (flags & L_O_CREAT) || (flags & L_O_TMPFILE) == L_O_TMPFILE;
    if (how[1] && !creating)
        return -L_EINVAL;
    if ((flags & L_O_PATH) && (flags & ~(uint32_t)(L_O_PATH | L_O_DIRECTORY | L_O_NOFOLLOW | L_O_CLOEXEC)))
        return -L_EINVAL;
    if ((flags & L_O_TMPFILE) == L_O_TMPFILE && ((flags & L_O_CREAT) || (flags & O_ACCESS) == L_O_RDONLY))
        return -L_EINVAL;
    uint64_t res = how[2];
    if (res & ~(uint64_t)0x3f)
        return -L_EINVAL;
    if ((res & RES_BENEATH) && (res & RES_IN_ROOT))
        return -L_EINVAL;
    if ((res & RES_CACHED) && (flags & (L_O_CREAT | L_O_TRUNC | L_O_TMPFILE)))
        return -L_EAGAIN;
    char path[PATH_CAP];
    int64_t rc = lx_cstr(a[1], path, sizeof path);
    if (rc < 0)
        return rc;
    res &= ~(uint64_t)RES_CACHED;
    if (!res)
        return lx_open_str(c, (int64_t)(int32_t)a[0], path, flags, (uint32_t)how[1]);
    int dir = HIO_CWD;
    if ((int32_t)a[0] != L_AT_FDCWD && (path[0] != '/' || (res & RES_IN_ROOT))) {
        dir = lx_host_fd((int)a[0]);
        if (dir < 0)
            return -L_EBADF;
    }
    char base[PATH_CAP], root[PATH_CAP], hp[PATH_CAP];
    if (dir == HIO_CWD) {
        rc = hio_getcwd(base, sizeof base);
        if (rc < 0)
            return rc;
    } else {
        rc = hio_fd_path(dir, base, sizeof base);
        if (rc < 0)
            return rc;
    }
    if (res & (RES_BENEATH | RES_IN_ROOT))
        strcpy(root, base);
    else if (lx.root)
        snprintf(root, sizeof root, "%s", lx.root);
    else
        strcpy(root, "/");
    bool excl = (flags & (L_O_CREAT | L_O_EXCL)) == (L_O_CREAT | L_O_EXCL);
    rc = resolve_walk(base, root, path, res, !(flags & L_O_NOFOLLOW) && !excl, (flags & L_O_CREAT) != 0, hp);
    if (rc < 0)
        return rc;
    int64_t h = hio_open(HIO_CWD, hp, flags, (flags & L_O_CREAT) ? (uint32_t)how[1] & ~lx.umask : 0);
    if (h < 0)
        return h;
    return lx_fd_install((int)h, (flags & L_O_CLOEXEC) != 0);
}

static int64_t sys_openat2(rl_ctx *c, uint8_t *mem, const uint64_t a[6]) { return lx_openat2(c, mem, a, NULL); }

enum {
    SPLICE_NONBLOCK = 2,
    SPLICE_ALL = 0xf,
    PIPE_CHUNK = 65536,
    MAX_RW = 0x7ffff000,
};

/** @brief What a guest descriptor is for the splice calls: its host descriptor, S_IF type and access mode (L_O_ACCMODE bits, -1 for a program file, which reads only). */
typedef struct sp_end {
    int h;
    int64_t type;
    int64_t acc;
    bool append;
    bool nonblock;
} sp_end;

/** @brief Fills e for guest descriptor fd: 0, or -EBADF when it is not open. */
static int64_t sp_end_of(int fd, sp_end *e)
{
    e->h = lx_host_fd(fd);
    if (e->h < 0)
        return lx_virt_fd(fd) || lx_vdir_fd(fd) ? -L_EINVAL : -L_EBADF;
    e->type = fd_type(e->h);
    if (e->type < 0)
        return e->type;
    int64_t fl = hio_get_status_flags(e->h);
    if (fl < 0)
        return fl;
    e->acc = fl & O_ACCESS;
    e->append = (fl & L_O_APPEND) != 0;
    e->nonblock = (fl & L_O_NONBLOCK) != 0;
    return 0;
}

static bool readable(const sp_end *e) { return e->acc != L_O_WRONLY; }

static bool writable(const sp_end *e) { return e->acc != L_O_RDONLY; }

/** @brief Waits until host descriptor h is ready for events, or at once with nonblock: 0, -EAGAIN or -ERESTARTSYS. */
static int64_t sp_wait(int h, uint32_t events, bool nonblock)
{
    for (;;) {
        int64_t r = hio_poll(h, events, 0);
        if (r < 0)
            return r;
        if (r & (events | L_POLLHUP | L_POLLERR))
            return 0;
        if (nonblock)
            return -L_EAGAIN;
        if (lx_wait(h, events, -1) == -L_EINTR)
            return -L_ERESTARTSYS;
    }
}

/** @brief Reads up to n bytes from e at *off (NULL for its position) into buf, waiting as a pipe or socket read would: bytes or -errno. */
static int64_t sp_read(const sp_end *e, uint8_t *buf, uint64_t n, int64_t *off, bool nonblock)
{
    if (e->type == L_S_IFIFO || e->type == L_S_IFSOCK) {
        int64_t w = sp_wait(e->h, L_POLLIN, nonblock || e->nonblock);
        if (w < 0)
            return w;
        return hio_read(e->h, buf, n);
    }
    int64_t r = off ? hio_pread(e->h, buf, n, (uint64_t)*off) : hio_read(e->h, buf, n);
    if (r > 0 && off)
        *off += r;
    return r;
}

/** @brief Writes n bytes of buf to e at *off (NULL for its position), as a pipe or socket write would: bytes or -errno. */
static int64_t sp_write(int fd, const sp_end *e, const uint8_t *buf, uint64_t n, int64_t *off, bool nonblock)
{
    if (e->type == L_S_IFIFO || e->type == L_S_IFSOCK) {
        if (nonblock || e->nonblock) {
            int64_t w = sp_wait(e->h, L_POLLOUT, true);
            if (w < 0)
                return w;
            return hio_write(e->h, buf, n);
        }
        return lx_fd_write(fd, buf, n);
    }
    int64_t r = off ? hio_pwrite(e->h, buf, n, (uint64_t)*off) : hio_write(e->h, buf, n);
    if (r > 0 && off)
        *off += r;
    return r;
}

static bool same_file(int a, int b);

/** @brief Moves up to len bytes from in to out through a buffer, one pipe's worth at most when either side is a pipe: bytes or -errno. */
static int64_t sp_move(const sp_end *in, int64_t *off_in, int out_fd, const sp_end *out, int64_t *off_out, uint64_t len, bool nonblock)
{
    if (len > PIPE_CHUNK)
        len = PIPE_CHUNK;
    uint8_t *buf = malloc((size_t)len);
    if (!buf)
        return -L_ENOMEM;
    if (out->type == L_S_IFIFO && !nonblock && !out->nonblock) {
        int64_t w = sp_wait(out->h, L_POLLOUT, false);
        if (w < 0) {
            free(buf);
            return w;
        }
    } else if (out->type == L_S_IFIFO) {
        int64_t w = sp_wait(out->h, L_POLLOUT, true);
        if (w < 0) {
            free(buf);
            return w;
        }
    }
    int64_t r = sp_read(in, buf, len, off_in, nonblock);
    if (r > 0) {
        int64_t w = sp_write(out_fd, out, buf, (uint64_t)r, off_out, nonblock);
        if (w >= 0 && w < r && in->type != L_S_IFIFO && in->type != L_S_IFSOCK) {
            if (off_in)
                *off_in -= r - w;
            else
                hio_lseek(in->h, w - r, 1);
        }
        r = w;
    }
    free(buf);
    return r;
}

/** @brief Whether host descriptors a and b are the same file (the two ends of one pipe are). */
static bool same_file(int a, int b)
{
    l_stat x, y;
    return hio_fstat(a, &x) == 0 && hio_fstat(b, &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}

/** @brief Reads an optional loff_t at addr into *v: 0, or -EFAULT. */
static int64_t get_off(uint64_t addr, int64_t *v)
{
    if (!addr)
        return 0;
    return lx_get_u64(addr, (uint64_t *)v) ? 0 : -L_EFAULT;
}

enum { PIPES_KEPT = 256 };

/** @brief The host descriptors of the pipes the guest made, read end and write end, so tee can find an input's write end on hosts whose two pipe ends are different files. */
static int pipes[PIPES_KEPT][2];
static int pipes_n;
static lx_mutex pipes_lock = LX_MUTEX_INIT;

void lx_pipe_made(int r, int w)
{
    lx_mutex_lock(&pipes_lock);
    int slot = -1;
    for (int i = 0; i < pipes_n; i++) {
        if (pipes[i][0] == r || pipes[i][0] == w || pipes[i][1] == r || pipes[i][1] == w)
            pipes[i][0] = pipes[i][1] = -1;
        if (pipes[i][0] < 0 && slot < 0)
            slot = i;
    }
    if (slot < 0 && pipes_n < PIPES_KEPT)
        slot = pipes_n++;
    if (slot >= 0) {
        pipes[slot][0] = r;
        pipes[slot][1] = w;
    }
    lx_mutex_unlock(&pipes_lock);
}

/** @brief Whether host descriptors a and b are ends of the same pipe: the same file, or the two ends of a pipe the guest made. */
static bool same_pipe(int a, int b)
{
    if (same_file(a, b))
        return true;
    bool hit = false;
    lx_mutex_lock(&pipes_lock);
    for (int i = 0; i < pipes_n && !hit; i++)
        hit = (pipes[i][0] == a && pipes[i][1] == b) || (pipes[i][0] == b && pipes[i][1] == a);
    lx_mutex_unlock(&pipes_lock);
    return hit;
}

/** @brief The host write end of the pipe whose read end is host descriptor r, if the guest made it and still holds it, or -1. */
static int pipe_writer(int r)
{
    int w = -1;
    lx_mutex_lock(&pipes_lock);
    for (int i = 0; i < pipes_n && w < 0; i++)
        if (pipes[i][0] == r)
            w = pipes[i][1];
    lx_mutex_unlock(&pipes_lock);
    if (w < 0)
        return -1;
    for (int fd = 0; fd < LX_MAX_FDS; fd++)
        if (lx_host_fd(fd) == w)
            return w;
    return -1;
}

/** @brief splice(2), checked in the kernel's order (do_splice): then a pipe end feeds a file or socket, or the reverse, through a buffer. */
static int64_t sys_splice(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int in_fd = (int)a[0], out_fd = (int)a[2];
    uint64_t len = a[4];
    uint32_t flags = (uint32_t)a[5];
    if (!len)
        return 0;
    if (flags & ~(uint32_t)SPLICE_ALL)
        return -L_EINVAL;
    sp_end in, out;
    int64_t rc = sp_end_of(in_fd, &in);
    if (rc == -L_EINVAL)
        rc = -L_EBADF;
    if (rc == 0)
        rc = sp_end_of(out_fd, &out);
    if (rc < 0)
        return rc == -L_EINVAL ? -L_EBADF : rc;
    if (!readable(&in) || !writable(&out))
        return -L_EBADF;
    bool ip = in.type == L_S_IFIFO, op = out.type == L_S_IFIFO, nb = (flags & SPLICE_NONBLOCK) != 0;
    int64_t oin = 0, oout = 0;
    if (ip && op) {
        if (a[1] || a[3])
            return -L_ESPIPE;
        if (in_fd == out_fd || same_pipe(in.h, out.h))
            return -L_EINVAL;
        return sp_move(&in, NULL, out_fd, &out, NULL, len, nb);
    }
    if (ip) {
        if (a[1])
            return -L_ESPIPE;
        if (a[3]) {
            if (out.type != L_S_IFREG && out.type != L_S_IFBLK)
                return -L_EINVAL;
            if ((rc = get_off(a[3], &oout)) < 0)
                return rc;
            if (oout < 0)
                return -L_EINVAL;
        }
        if (out.append)
            return -L_EINVAL;
        int64_t r = sp_move(&in, NULL, out_fd, &out, a[3] ? &oout : NULL, len, nb);
        if (a[3] && r >= 0 && !lx_put_u64(a[3], (uint64_t)oout))
            return -L_EFAULT;
        return r;
    }
    if (op) {
        if (a[3])
            return -L_ESPIPE;
        if (a[1]) {
            if (in.type != L_S_IFREG && in.type != L_S_IFBLK)
                return -L_EINVAL;
            if ((rc = get_off(a[1], &oin)) < 0)
                return rc;
            if (oin < 0)
                return -L_EINVAL;
        }
        if (in.type == L_S_IFDIR)
            return -L_EISDIR;
        int64_t r = sp_move(&in, a[1] ? &oin : NULL, out_fd, &out, NULL, len, nb);
        if (a[1] && r >= 0 && !lx_put_u64(a[1], (uint64_t)oin))
            return -L_EFAULT;
        return r;
    }
    return -L_EINVAL;
}

/** @brief tee(2): both ends pipes and not the same pipe; the bytes stay in the input. Linux and Android hosts run the host's tee, Windows peeks the pipe, and macOS reads the bytes out and puts them back through the process's write end of the input. */
static int64_t sys_tee(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t len = a[2];
    uint32_t flags = (uint32_t)a[3];
    if (flags & ~(uint32_t)SPLICE_ALL)
        return -L_EINVAL;
    if (!len)
        return 0;
    sp_end in, out;
    int64_t rc = sp_end_of((int)a[0], &in);
    if (rc == 0)
        rc = sp_end_of((int)a[1], &out);
    if (rc < 0)
        return rc == -L_EINVAL ? -L_EBADF : rc;
    if (!readable(&in) || !writable(&out))
        return -L_EBADF;
    if (in.type != L_S_IFIFO || out.type != L_S_IFIFO || same_pipe(in.h, out.h))
        return -L_EINVAL;
    bool nb = (flags & SPLICE_NONBLOCK) != 0;
    int64_t w = sp_wait(in.h, L_POLLIN, nb);
    if (w < 0)
        return w;
    w = sp_wait(out.h, L_POLLOUT, nb);
    if (w < 0)
        return w;
    int writer = pipe_writer(in.h);
    for (int fd = 0; fd < LX_MAX_FDS && writer < 0; fd++) {
        int h = lx_host_fd(fd);
        sp_end e;
        if (h >= 0 && h != in.h && sp_end_of(fd, &e) == 0 && e.type == L_S_IFIFO && writable(&e) && same_file(h, in.h))
            writer = h;
    }
    return hio_tee(in.h, out.h, writer, len > MAX_RW ? MAX_RW : len, flags);
}

/** @brief vmsplice(2): the guest's buffers into a pipe's write end or out of its read end, copied as the kernel copies them. */
static int64_t sys_vmsplice(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    uint32_t flags = (uint32_t)a[3];
    if (flags & ~(uint32_t)SPLICE_ALL)
        return -L_EINVAL;
    sp_end e;
    int64_t rc = sp_end_of((int)a[0], &e);
    if (rc < 0)
        return -L_EBADF;
    uint64_t v[1024][2], total;
    bool to_pipe = writable(&e);
    rc = lx_iov_get(a[1], a[2], v, &total, to_pipe ? RL_VM_R : RL_VM_W);
    if (rc < 0)
        return rc;
    if (!total)
        return 0;
    if (e.type != L_S_IFIFO)
        return -L_EBADF;
    if (flags & SPLICE_NONBLOCK) {
        int64_t w = sp_wait(e.h, to_pipe ? L_POLLOUT : L_POLLIN, true);
        if (w < 0)
            return w;
    }
    return lx_dispatch(c, mem, to_pipe ? NR_writev : NR_readv, (uint64_t[6]){ a[0], a[1], a[2], 0, 0, 0 });
}

/** @brief copy_file_range(2), checked as vfs_copy_file_range checks: then copied through a buffer from the input's offset to the output's, either the given ones (updated) or the file positions. */
static int64_t sys_copy_file_range(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    sp_end in, out;
    int64_t rc = sp_end_of((int)a[0], &in);
    if (rc == 0)
        rc = sp_end_of((int)a[2], &out);
    if (rc < 0)
        return rc == -L_EINVAL ? -L_EBADF : rc;
    int64_t oin = 0, oout = 0;
    if ((rc = get_off(a[1], &oin)) < 0 || (rc = get_off(a[3], &oout)) < 0)
        return rc;
    if (a[5])
        return -L_EINVAL;
    if (in.type == L_S_IFDIR || out.type == L_S_IFDIR)
        return -L_EISDIR;
    if (in.type != L_S_IFREG || out.type != L_S_IFREG)
        return -L_EINVAL;
    if (!readable(&in) || !writable(&out) || out.append)
        return -L_EBADF;
    if (!a[1] && (oin = hio_lseek(in.h, 0, 1)) < 0)
        return oin;
    if (!a[3] && (oout = hio_lseek(out.h, 0, 1)) < 0)
        return oout;
    uint64_t len = a[4];
    if ((uint64_t)oin + len < (uint64_t)oin || (uint64_t)oout + len < (uint64_t)oout)
        return -L_EOVERFLOW;
    if (len > MAX_RW)
        len = MAX_RW;
    l_stat si, so;
    if ((rc = hio_fstat(in.h, &si)) < 0 || (rc = hio_fstat(out.h, &so)) < 0)
        return rc;
    if (oin < 0 || oout < 0)
        return -L_EINVAL;
    if (si.st_dev == so.st_dev && si.st_ino == so.st_ino && oin + (int64_t)len > oout && oout + (int64_t)len > oin)
        return -L_EINVAL;
    if (!len)
        return 0;
    uint8_t *buf = malloc(PIPE_CHUNK);
    if (!buf)
        return -L_ENOMEM;
    uint64_t done = 0;
    rc = 0;
    while (done < len) {
        uint64_t n = len - done < PIPE_CHUNK ? len - done : PIPE_CHUNK;
        int64_t r = hio_pread(in.h, buf, n, (uint64_t)(oin + (int64_t)done));
        if (r <= 0) {
            rc = r;
            break;
        }
        int64_t w = hio_pwrite(out.h, buf, (uint64_t)r, (uint64_t)(oout + (int64_t)done));
        if (w <= 0) {
            rc = w;
            break;
        }
        done += (uint64_t)w;
        if (w < r)
            break;
    }
    free(buf);
    if (done) {
        oin += (int64_t)done;
        oout += (int64_t)done;
        if (a[1] ? !lx_put_u64(a[1], (uint64_t)oin) : hio_lseek(in.h, oin, 0) < 0)
            return a[1] ? -L_EFAULT : (int64_t)done;
        if (a[3] ? !lx_put_u64(a[3], (uint64_t)oout) : hio_lseek(out.h, oout, 0) < 0)
            return a[3] ? -L_EFAULT : (int64_t)done;
        return (int64_t)done;
    }
    return rc;
}

enum { EP_EVENTS_MAX = 1024, SIGSET_BYTES = 8, SFD_TICK_NS = 1000000 };

/** @brief SIGKILL and SIGSTOP, which no mask blocks. */
static const uint64_t UNBLOCKABLE = (1ull << 8) | (1ull << 18);

int64_t lx_epoll_wait_masked(rl_ctx *c, uint8_t *mem, const uint64_t a[6], int64_t timeout)
{
    uint64_t set = 0;
    bool masked = a[4] != 0;
    if (masked) {
        if (a[5] != SIGSET_BYTES)
            return -L_EINVAL;
        if (!lx_get_sigset(a[4], &set))
            return -L_EFAULT;
    }
    int64_t max = (int32_t)a[2];
    if (max <= 0 || max > EP_EVENTS_MAX)
        return -L_EINVAL;
    if (!lx_ok(a[1], (uint64_t)max * lx_epoll_event_bytes(), RL_VM_W))
        return -L_EFAULT;
    int ep = lx_host_fd((int)a[0]);
    if (ep < 0)
        return -L_EBADF;
    uint64_t old = lx_cur()->blocked;
    if (masked)
        lx_cur()->blocked = set & ~UNBLOCKABLE;
    int64_t end = timeout < 0 ? 0 : (int64_t)rl_clock_ns() + timeout;
    hio_epoll_event ev[EP_EVENTS_MAX];
    int64_t r;
    for (;;) {
        int64_t left = timeout < 0 ? -1 : end - (int64_t)rl_clock_ns();
        if (timeout >= 0 && left < 0)
            left = 0;
        bool sfd = lx_signalfd_active();
        if (sfd) {
            lx_signalfd_sync();
            if (left < 0 || left > SFD_TICK_NS)
                left = SFD_TICK_NS;
        }
        r = lx_epoll_wait(ep, ev, (int)max, left);
        if (r == 0 && sfd && (timeout < 0 || (int64_t)rl_clock_ns() < end))
            continue;
        if (r == -L_EINTR) {
            if (!masked) {
                r = -L_ERESTARTNOHAND;
                break;
            }
            int rc = lx_signal_deliver(c, mem);
            lx_cur()->blocked = old;
            return rc != RL_OK ? LX_PENDING : -L_EINTR;
        }
        if (r != 0 || (timeout >= 0 && (int64_t)rl_clock_ns() >= end))
            break;
    }
    if (masked)
        lx_cur()->blocked = old;
    if (r <= 0)
        return r;
    for (int64_t i = 0; i < r; i++)
        if (!lx_put_epoll_event(a[1], (uint64_t)i, ev[i].events, ev[i].data))
            return -L_EFAULT;
    return r;
}

/** @brief epoll_pwait2(2): epoll_pwait with a timespec timeout (NULL waits without end), checked before the descriptor as the kernel checks it. */
static int64_t sys_epoll_pwait2(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    int64_t timeout = -1;
    if (a[3]) {
        l_timespec ts;
        if (!lx_get_timespec(a[3], &ts))
            return -L_EFAULT;
        if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
            return -L_EINVAL;
        timeout = ts.sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX : ts.sec * 1000000000 + ts.nsec;
    }
    return lx_epoll_wait_masked(c, mem, a, timeout);
}

lx_sys_fn *lx_sys_fs_call(uint32_t nr)
{
    lx_sys_fn *aio = lx_sys_aio_call(nr);
    if (!aio)
        aio = lx_sys_signalfd_call(nr);
    if (!aio)
        aio = lx_sys_pidfd_call(nr);
    if (!aio)
        aio = lx_sys_mount_call(nr);
    if (!aio)
        aio = lx_sys_fsat_call(nr);
    if (!aio)
        aio = lx_sys_fsmisc_call(nr);
    if (aio)
        return aio;
    switch (nr) {
    case NR_epoll_pwait2: return sys_epoll_pwait2;
    case NR_splice: return sys_splice;
    case NR_tee: return sys_tee;
    case NR_vmsplice: return sys_vmsplice;
    case NR_copy_file_range: return sys_copy_file_range;
    case NR_preadv: return sys_preadv;
    case NR_pwritev: return sys_pwritev;
    case NR_preadv2: return sys_preadv2;
    case NR_pwritev2: return sys_pwritev2;
    case NR_openat2: return sys_openat2;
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
