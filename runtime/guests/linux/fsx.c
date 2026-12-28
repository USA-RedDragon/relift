/**
 * @file fsx.c
 * @brief More file system calls: fchmod and fchmodat2, ownership (fchown,
 * fchownat), extended attributes, sendfile and pselect6. Paths resolve
 * under the guest root as in fs.c.
 */
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostio.h"
#include "linux_priv.h"
#include "mnt.h"
#include "sys_fs.h"

#include <stdlib.h>
#include <string.h>

enum {
    PATH_CAP = 4096,
    NAME_CAP = 256,
    XATTR_MAX = 65536,
    L_AT_SYMLINK_NOFOLLOW_ = 0x100,
    L_AT_EMPTY_PATH_ = 0x1000,
    L_POLLPRI_ = 2,
};

/** @brief The host path and directory of a guest *at path: 0 or -errno. */
static int64_t at_path(int64_t dirfd, uint64_t addr, bool follow, char *hp, int *dir)
{
    char path[PATH_CAP];
    if (lx_cstr(addr, path, sizeof path) < 0)
        return -L_EFAULT;
    int64_t rc = lx_dir_arg(dirfd, path, dir);
    if (rc == 0)
        rc = lx_host_path_at(path, hp, PATH_CAP, follow);
    return rc;
}

static int64_t sys_fchmod(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int h = lx_host_fd((int)a[0]);
    return h < 0 ? -L_EBADF : hio_fchmod(h, (uint32_t)a[1] & 07777);
}

/** @brief fchmodat2(2): fchmodat with AT_SYMLINK_NOFOLLOW (a symbolic link's mode cannot change: EOPNOTSUPP) and AT_EMPTY_PATH. */
static int64_t sys_fchmodat2(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t flags = a[3];
    if (flags & ~(uint64_t)(L_AT_SYMLINK_NOFOLLOW_ | L_AT_EMPTY_PATH_))
        return -L_EINVAL;
    char p0;
    if ((flags & L_AT_EMPTY_PATH_) && lx_get(&p0, a[1], 1) && p0 == 0) {
        int h = lx_host_fd((int)a[0]);
        return h < 0 ? -L_EBADF : hio_fchmod(h, (uint32_t)a[2] & 07777);
    }
    char hp[PATH_CAP];
    int dir;
    bool follow = !(flags & L_AT_SYMLINK_NOFOLLOW_);
    int64_t rc = at_path((int64_t)(int32_t)a[0], a[1], follow, hp, &dir);
    if (rc < 0)
        return rc;
    if (!follow) {
        l_stat st;
        rc = hio_stat(dir, hp, true, &st);
        if (rc < 0)
            return rc;
        if ((st.st_mode & L_S_IFMT) == L_S_IFLNK)
            return -L_ENOTSUP;
    }
    return hio_chmod(dir, hp, (uint32_t)a[2] & 07777);
}

static int64_t sys_fchownat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t flags = a[4];
    if (flags & ~(uint64_t)(L_AT_SYMLINK_NOFOLLOW_ | L_AT_EMPTY_PATH_))
        return -L_EINVAL;
    int64_t uid = (int32_t)a[2], gid = (int32_t)a[3];
    char p0;
    if ((flags & L_AT_EMPTY_PATH_) && lx_get(&p0, a[1], 1) && p0 == 0) {
        int h = lx_host_fd((int)a[0]);
        return h < 0 ? -L_EBADF : hio_fchown(h, uid, gid);
    }
    char hp[PATH_CAP];
    int dir;
    bool nofollow = (flags & L_AT_SYMLINK_NOFOLLOW_) != 0;
    int64_t rc = at_path((int64_t)(int32_t)a[0], a[1], !nofollow, hp, &dir);
    if (rc == 0)
        rc = lx_mnt_write_ok();
    return rc < 0 ? rc : hio_chown(dir, hp, uid, gid, nofollow);
}

static int64_t sys_fchown(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int h = lx_host_fd((int)a[0]);
    return h < 0 ? -L_EBADF : hio_fchown(h, (int32_t)a[1], (int32_t)a[2]);
}

/**
 * @brief The extended attribute calls: what is s, g, l or r; on is 'p'
 * (path, following links), 'l' (path, not following) or 'f' (descriptor).
 */
static int64_t xattr(char what, char on, const uint64_t a[6])
{
    char hp[PATH_CAP], name[NAME_CAP];
    const char *path = NULL;
    int fd = -1;
    if (on == 'f') {
        fd = lx_host_fd((int)a[0]);
        if (fd < 0)
            return -L_EBADF;
    } else {
        int dir;
        int64_t rc = at_path(-100, a[0], on == 'p', hp, &dir);
        if (rc < 0)
            return rc;
        if ((what == 's' || what == 'r') && (rc = lx_mnt_write_ok()) < 0)
            return rc;
        path = hp;
    }
    if (what != 'l') {
        int64_t n = lx_cstr(a[1], name, sizeof name);
        if (n < 0)
            return n == -L_ENAMETOOLONG ? -L_ERANGE : n;
        if (n == 0)
            return -L_ERANGE;
    }
    uint64_t vaddr = what == 'l' ? a[1] : a[2];
    uint64_t size = what == 'l' ? a[2] : what == 'r' ? 0 : a[3];
    if (what == 's' && ((uint32_t)a[4] & ~UINT32_C(3)))
        return -L_EINVAL;
    if (what == 's' && size > XATTR_MAX)
        return -L_E2BIG;
    if (size > XATTR_MAX)
        size = XATTR_MAX;
    void *buf = size ? malloc(size) : NULL;
    if (size && !buf)
        return -L_ENOMEM;
    if (what == 's' && size && !lx_get(buf, vaddr, size)) {
        free(buf);
        return -L_EFAULT;
    }
    int64_t r = hio_xattr(what, fd, path, on == 'l', name, buf, size, what == 's' ? (int)a[4] : 0);
    if (r > 0 && (what == 'g' || what == 'l') && size && !lx_put(vaddr, buf, (uint64_t)r))
        r = -L_EFAULT;
    free(buf);
    return r;
}

#define XATTR_CALL(fn, what, on)                                       \
    static int64_t fn(rl_ctx *c, uint8_t *mem, const uint64_t a[6]) \
    {                                                                  \
        (void)c;                                                       \
        (void)mem;                                                     \
        return xattr(what, on, a);                                     \
    }

XATTR_CALL(sys_setxattr, 's', 'p')
XATTR_CALL(sys_lsetxattr, 's', 'l')
XATTR_CALL(sys_fsetxattr, 's', 'f')
XATTR_CALL(sys_getxattr, 'g', 'p')
XATTR_CALL(sys_lgetxattr, 'g', 'l')
XATTR_CALL(sys_fgetxattr, 'g', 'f')
XATTR_CALL(sys_listxattr, 'l', 'p')
XATTR_CALL(sys_llistxattr, 'l', 'l')
XATTR_CALL(sys_flistxattr, 'l', 'f')
XATTR_CALL(sys_removexattr, 'r', 'p')
XATTR_CALL(sys_lremovexattr, 'r', 'l')
XATTR_CALL(sys_fremovexattr, 'r', 'f')

/** @brief sendfile(2): copies through a buffer, from the offset at a[2] (updated) or the input's position, with the output's write rules. */
int64_t lx_sendfile_run(int out_fd, int in_fd, int64_t *offp, uint64_t count, int64_t limit)
{
    int in = lx_host_fd(in_fd);
    if (in < 0 || lx_host_fd(out_fd) < 0)
        return -L_EBADF;
    int64_t off = offp ? *offp : -1;
    if (offp && off < 0)
        return -L_EINVAL;
    uint64_t want = count > 0x7ffff000u ? 0x7ffff000u : count;
    if (offp && want) {
        if (off >= limit)
            return -L_EOVERFLOW;
        uint64_t left = (uint64_t)(limit - off);
        if (want > left)
            want = left;
    }
    enum { CHUNK = 1 << 16 };
    uint8_t *buf = malloc(CHUNK);
    if (!buf)
        return -L_ENOMEM;
    /* The data goes out with write(2)'s rules on the output, so pipes and sockets keep their blocking and signal behavior. */
    uint64_t done = 0;
    int64_t rc = 0;
    while (done < want) {
        size_t n = want - done < CHUNK ? (size_t)(want - done) : CHUNK;
        int64_t r = off >= 0 ? hio_pread(in, buf, n, (uint64_t)off) : hio_read(in, buf, n);
        if (r <= 0) {
            rc = r;
            break;
        }
        int64_t w = lx_fd_write(out_fd, buf, (uint64_t)r);
        if (w <= 0) {
            rc = w;
            break;
        }
        if (off >= 0)
            off += w;
        done += (uint64_t)w;
        if (w < r) {
            if (off < 0)
                hio_lseek(in, w - r, 1);
            break;
        }
    }
    free(buf);
    if (offp)
        *offp = off;
    return done ? (int64_t)done : rc;
}

static int64_t sys_sendfile(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int64_t off = 0;
    if (a[2] && !lx_get_u64(a[2], (uint64_t *)&off))
        return -L_EFAULT;
    int64_t r = lx_sendfile_run((int)a[0], (int)a[1], a[2] ? &off : NULL, a[3], INT64_MAX);
    if (a[2] && r != -L_EBADF && !(r == -L_EINVAL && off < 0) && !lx_put_u64(a[2], (uint64_t)off))
        return -L_EFAULT;
    return r;
}

int64_t lx_select(int n, const uint64_t sets[3], int64_t timeout, int64_t *left_out)
{
    if (n < 0)
        return -L_EINVAL;
    if (n > LX_MAX_FDS)
        n = LX_MAX_FDS;
    *left_out = timeout;
    const uint64_t a[4] = { 0, sets[0], sets[1], sets[2] };
    size_t lw = lx_arch_word, bytes = ((size_t)n + 8 * lw - 1) / (8 * lw) * lw;
    uint64_t in[3][LX_MAX_FDS / 64], out[3][LX_MAX_FDS / 64];
    memset(in, 0, sizeof in);
    memset(out, 0, sizeof out);
    for (int s = 0; s < 3; s++)
        if (a[1 + s] && bytes && !lx_get_bitmap(a[1 + s], in[s], bytes))
            return -L_EFAULT;
    static const uint32_t ev[3] = { L_POLLIN, L_POLLOUT, L_POLLPRI_ };
    int64_t end = timeout < 0 ? 0 : (int64_t)rl_clock_ns() + timeout;
    int64_t ready;
    for (;;) {
        lx_signalfd_sync();
        ready = 0;
        memset(out, 0, sizeof out);
        int only = -1, valid = 0;
        uint32_t only_ev = 0;
        for (int fd = 0; fd < n; fd++) {
            uint32_t want = 0;
            for (int s = 0; s < 3; s++)
                if (in[s][fd / 64] & (1ull << (fd % 64)))
                    want |= ev[s];
            if (!want)
                continue;
            int h = lx_host_fd(fd);
            if (h < 0)
                return -L_EBADF;
            int64_t r = hio_poll(h, want, 0);
            if (r < 0)
                return r;
            valid++;
            only = h;
            only_ev = want;
            for (int s = 0; s < 3; s++) {
                bool hit = s == 0 ? (r & (L_POLLIN | L_POLLHUP | L_POLLERR)) : s == 1 ? (r & (L_POLLOUT | L_POLLERR)) : (r & 0x2);
                if ((in[s][fd / 64] & (1ull << (fd % 64))) && hit) {
                    out[s][fd / 64] |= 1ull << (fd % 64);
                    ready++;
                }
            }
        }
        int64_t left = timeout < 0 ? -1 : end - (int64_t)rl_clock_ns();
        if (timeout > 0)
            *left_out = left > 0 ? left : 0;
        if (ready || timeout == 0 || (timeout > 0 && left <= 0))
            break;
        bool sfd = lx_signalfd_active();
        int64_t w = valid == 1 && !sfd ? lx_wait(only, only_ev, left) : lx_wait(-1, 0, left < 0 || left > 1000000 ? 1000000 : left);
        if (w == -L_EINTR)
            return -L_ERESTARTNOHAND;
    }
    for (int s = 0; s < 3; s++)
        if (a[1 + s] && bytes && !lx_put_bitmap(a[1 + s], out[s], bytes))
            return -L_EFAULT;
    return ready;
}

/** @brief pselect6(2) over lx_select: the timespec, at a[4], gets the time that remains, as Linux updates it. The signal mask argument is not applied during the wait. */
static int64_t sys_pselect6(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if ((int)a[0] < 0)
        return -L_EINVAL;
    int64_t timeout = -1, left;
    if (a[4]) {
        l_timespec ts;
        if (!lx_get_timespec(a[4], &ts))
            return -L_EFAULT;
        if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
            return -L_EINVAL;
        timeout = ts.sec * 1000000000ll + ts.nsec;
    }
    const uint64_t sets[3] = { a[1], a[2], a[3] };
    int64_t r = lx_select((int)a[0], sets, timeout, &left);
    if (a[4] && timeout > 0 && (r >= 0 || r == -L_ERESTARTNOHAND))
        lx_put_timespec(a[4], left / 1000000000, left % 1000000000);
    return r;
}

/** @brief How long a blocking lock waits between tries; a signal ends the wait at the next one. */
#define LOCK_POLL_NS 2000000

/** @brief The field layout of the guest's struct flock: type, whence, padding, start, len, pid, padding. */
#define FLOCK_LAYOUT "2h4b2qw4b"

int64_t lx_record_lock(int h, uint32_t cmd, uint64_t addr)
{
    /* struct flock of the guest: type, whence, 4 bytes of padding, start, len, pid. */
    uint8_t f[32];
    if (!lx_get_as(f, addr, FLOCK_LAYOUT))
        return -L_EFAULT;
    int16_t type, whence;
    int64_t start, len;
    int32_t pid = 0;
    memcpy(&type, f, 2);
    memcpy(&whence, f + 2, 2);
    memcpy(&start, f + 8, 8);
    memcpy(&len, f + 16, 8);
    bool ofd = cmd >= 36, get = cmd == 5 || cmd == 36, wait = cmd == 7 || cmd == 38;
    if (type < 0 || type > 2 || whence < 0 || whence > 2)
        return -L_EINVAL;
    int64_t r;
    for (;;) {
        r = hio_lock(h, get, ofd, &type, whence, &start, &len, &pid);
        if (r != -L_EAGAIN || !wait)
            break;
        if (lx_wait(-1, 0, LOCK_POLL_NS) == -L_EINTR)
            return -L_ERESTARTSYS;
    }
    if (r < 0 || !get)
        return r;
    memcpy(f, &type, 2);
    memcpy(f + 8, &start, 8);
    memcpy(f + 16, &len, 8);
    memcpy(f + 24, &pid, 4);
    return lx_put_as(addr, f, FLOCK_LAYOUT) ? 0 : -L_EFAULT;
}

static int64_t sys_flock(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int h = lx_host_fd((int)a[0]);
    if (h < 0)
        return -L_EBADF;
    int op = (int)a[1];
    for (;;) {
        int64_t r = hio_flock(h, op);
        if (r != -L_EAGAIN || (op & 4))
            return r;
        if (lx_wait(-1, 0, LOCK_POLL_NS) == -L_EINTR)
            return -L_ERESTARTSYS;
    }
}

/** @brief memfd_create(2): MFD_CLOEXEC and MFD_ALLOW_SEALING; huge pages and the exec flags are refused. */
static int64_t sys_memfd_create(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char name[256];
    int64_t n = lx_cstr(a[0], name, sizeof name);
    if (n < 0)
        return n == -L_ENAMETOOLONG ? -L_EINVAL : n;
    if (n > 249)
        return -L_EINVAL;
    uint32_t flags = (uint32_t)a[1];
    if (flags & ~3u)
        return -L_EINVAL;
    int64_t h = hio_memfd(name, flags);
    return h < 0 ? h : lx_fd_install((int)h, (flags & 1) != 0);
}

lx_sys_fn *lx_fsx_call(uint32_t nr)
{
    /* coverage:region linux/syscalls-arm64 */
    switch (nr) {
    case NR_setxattr: return sys_setxattr;
    case NR_lsetxattr: return sys_lsetxattr;
    case NR_fsetxattr: return sys_fsetxattr;
    case NR_getxattr: return sys_getxattr;
    case NR_lgetxattr: return sys_lgetxattr;
    case NR_fgetxattr: return sys_fgetxattr;
    case NR_listxattr: return sys_listxattr;
    case NR_llistxattr: return sys_llistxattr;
    case NR_flistxattr: return sys_flistxattr;
    case NR_removexattr: return sys_removexattr;
    case NR_lremovexattr: return sys_lremovexattr;
    case NR_fremovexattr: return sys_fremovexattr;
    case NR_fchmod: return sys_fchmod;
    case NR_fchownat: return sys_fchownat;
    case NR_fchown: return sys_fchown;
    case NR_sendfile: return sys_sendfile;
    case NR_pselect6: return sys_pselect6;
    case NR_fchmodat2: return sys_fchmodat2;
    case NR_flock: return sys_flock;
    case NR_memfd_create: return sys_memfd_create;
    case NR_truncate:
    case NR_fchdir:
    case NR_chroot:
    case NR_sync:
    case NR_syncfs:
    case NR_sync_file_range:
    case NR_fallocate:
    case NR_renameat2:
    case NR_faccessat2:
    case NR_setfsuid:
    case NR_setfsgid:
    case NR_preadv:
    case NR_pwritev:
    case NR_preadv2:
    case NR_pwritev2:
    case NR_openat2:
    case NR_splice:
    case NR_tee:
    case NR_vmsplice:
    case NR_copy_file_range:
    case NR_epoll_pwait2:
    case NR_io_setup:
    case NR_io_destroy:
    case NR_io_submit:
    case NR_io_cancel:
    case NR_io_getevents:
    case NR_io_pgetevents:
    case NR_ioprio_get:
    case NR_ioprio_set:
    case NR_signalfd4:
    case NR_pidfd_open:
    case NR_pidfd_getfd:
    case NR_mount:
    case NR_umount2:
    case NR_pivot_root:
    case NR_swapon:
    case NR_swapoff:
    case NR_fsopen:
    case NR_fspick:
    case NR_fsconfig:
    case NR_fsmount:
    case NR_move_mount:
    case NR_mount_setattr:
    case NR_quotactl:
    case NR_quotactl_fd:
    case NR_name_to_handle_at:
    case NR_open_by_handle_at:
    case NR_open_tree:
    case NR_statmount:
    case NR_listmount:
    case NR_setxattrat:
    case NR_getxattrat:
    case NR_listxattrat:
    case NR_removexattrat:
    case NR_open_tree_attr:
    case NR_file_getattr:
    case NR_file_setattr:
    case NR_fanotify_init:
    case NR_fanotify_mark:
    case NR_process_vm_readv:
    case NR_process_vm_writev:
    case NR_userfaultfd:
    case NR_memfd_secret:
    case NR_perf_event_open:
    case NR_kexec_file_load:
    case NR_io_uring_setup:
    case NR_io_uring_enter:
    case NR_io_uring_register:
    case NR_landlock_create_ruleset:
    case NR_landlock_add_rule:
    case NR_landlock_restrict_self:
    case NR_lsm_get_self_attr:
    case NR_lsm_set_self_attr:
    case NR_lsm_list_modules: return lx_sys_fs_call(nr);
    default: return NULL;
    }
    /* coverage:end */
}
