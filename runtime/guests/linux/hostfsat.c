/**
 * @file hostfsat.c
 * @brief hostfsat.h on every host: Linux and Android use the host's own
 * calls; macOS maps the file attributes to its file flags; Windows keeps no
 * file attributes and opens path descriptors for reading.
 */
#include "hostfsat.h"
#include "abi.h"
#include "hostio.h"

#include <string.h>

#if defined(__linux__)

#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

int lx_errno(int e);

enum {
    NR_STATMOUNT = 457,
    NR_LISTMOUNT = 458,
    NR_FILE_GETATTR = 468,
    NR_FILE_SETATTR = 469,
    H_AT_EMPTY_PATH = 0x1000,
    H_STATX_MNT_ID = 0x1000,
    H_STATX_MNT_ID_UNIQUE = 0x4000,
};

/** @brief struct fsxattr of FS_IOC_FSGETXATTR. */
struct h_fsxattr {
    uint32_t xflags, extsize, nextents, projid, cowextsize;
    unsigned char pad[8];
};

static int64_t fail(void) { return -(int64_t)lx_errno(errno); }

int64_t hfa_open_path(int dir, const char *path, bool nofollow)
{
    int r = openat(dir == HIO_CWD ? AT_FDCWD : dir, path, O_PATH | O_CLOEXEC | (nofollow ? O_NOFOLLOW : 0));
    return r < 0 ? fail() : r;
}

/** @brief FS_IOC_FSGETXATTR or FS_IOC_FSSETXATTR on fd or path, for kernels without file_getattr. */
static int64_t by_ioctl(bool set, int fd, const char *path, hfa_attr *a)
{
    int own = -1;
    if (fd < 0) {
        own = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (own < 0)
            return fail();
        fd = own;
    }
    struct h_fsxattr x;
    memset(&x, 0, sizeof x);
    int r;
    if (set) {
        x.xflags = (uint32_t)a->xflags;
        x.extsize = a->extsize;
        x.projid = a->projid;
        x.cowextsize = a->cowextsize;
        r = ioctl(fd, _IOW('X', 32, struct h_fsxattr), &x);
    } else {
        r = ioctl(fd, _IOR('X', 31, struct h_fsxattr), &x);
        a->xflags = x.xflags;
        a->extsize = x.extsize;
        a->nextents = x.nextents;
        a->projid = x.projid;
        a->cowextsize = x.cowextsize;
    }
    int64_t rc = r < 0 ? (errno == ENOTTY ? -L_ENOTSUP : fail()) : 0;
    if (own >= 0)
        close(own);
    return rc;
}

int64_t hfa_fileattr(bool set, int fd, const char *path, bool nofollow, hfa_attr *a)
{
    long r = fd >= 0 ? syscall(set ? NR_FILE_SETATTR : NR_FILE_GETATTR, fd, "", a, sizeof *a, H_AT_EMPTY_PATH)
                     : syscall(set ? NR_FILE_SETATTR : NR_FILE_GETATTR, AT_FDCWD, path, a, sizeof *a, nofollow ? AT_SYMLINK_NOFOLLOW : 0);
    if (r == 0)
        return 0;
    if (errno != ENOSYS)
        return fail();
    return by_ioctl(set, fd, path, a);
}

int64_t hfa_mnt_id(int fd, const char *path, bool follow, bool unique, uint64_t *id)
{
    struct statx sx;
    memset(&sx, 0, sizeof sx);
    unsigned mask = unique ? H_STATX_MNT_ID_UNIQUE : H_STATX_MNT_ID;
    long r = fd >= 0 ? syscall(SYS_statx, fd, "", H_AT_EMPTY_PATH, mask, &sx) : syscall(SYS_statx, AT_FDCWD, path, follow ? 0 : AT_SYMLINK_NOFOLLOW, mask, &sx);
    if (r < 0)
        return fail();
    if (!(sx.stx_mask & mask))
        return -L_ENOSYS;
    *id = sx.stx_mnt_id;
    return 0;
}

int64_t hfa_statmount(const void *req, void *buf, size_t size, uint32_t flags) { return syscall(NR_STATMOUNT, req, buf, size, flags) < 0 ? fail() : 0; }

int64_t hfa_listmount(const void *req, uint64_t *ids, size_t nr, uint32_t flags)
{
    long r = syscall(NR_LISTMOUNT, req, ids, nr, flags);
    return r < 0 ? fail() : r;
}

int64_t hfa_fanotify_init(uint32_t flags, uint32_t event_f_flags)
{
    long r = syscall(SYS_fanotify_init, flags, event_f_flags);
    return r < 0 ? fail() : r;
}

int64_t hfa_fanotify_mark(int fd, uint32_t flags, uint64_t mask, int dirfd, const char *path)
{
    return syscall(SYS_fanotify_mark, fd, flags, mask, dirfd < 0 ? AT_FDCWD : dirfd, path) < 0 ? fail() : 0;
}

#else

#if defined(__APPLE__)

#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

int lx_errno(int e);

enum { X_IMMUTABLE = 0x8, X_APPEND = 0x10, X_NODUMP = 0x80, X_KEPT = X_IMMUTABLE | X_APPEND | X_NODUMP };

int64_t hfa_fileattr(bool set, int fd, const char *path, bool nofollow, hfa_attr *a)
{
    struct stat st;
    int r = fd >= 0 ? fstat(fd, &st) : nofollow ? lstat(path, &st) : stat(path, &st);
    if (r < 0)
        return -(int64_t)lx_errno(errno);
    if (!set) {
        memset(a, 0, sizeof *a);
        a->xflags = ((st.st_flags & UF_IMMUTABLE) ? X_IMMUTABLE : 0) | ((st.st_flags & UF_APPEND) ? X_APPEND : 0) | ((st.st_flags & UF_NODUMP) ? X_NODUMP : 0);
        return 0;
    }
    if ((a->xflags & ~(uint64_t)X_KEPT) || a->extsize || a->projid || a->cowextsize)
        return -L_ENOTSUP;
    unsigned f = st.st_flags & ~(unsigned)(UF_IMMUTABLE | UF_APPEND | UF_NODUMP);
    f |= ((a->xflags & X_IMMUTABLE) ? UF_IMMUTABLE : 0) | ((a->xflags & X_APPEND) ? UF_APPEND : 0) | ((a->xflags & X_NODUMP) ? UF_NODUMP : 0);
    r = fd >= 0 ? fchflags(fd, f) : nofollow ? lchflags(path, f) : chflags(path, f);
    return r < 0 ? -(int64_t)lx_errno(errno) : 0;
}

#else

int64_t hfa_fileattr(bool set, int fd, const char *path, bool nofollow, hfa_attr *a)
{
    (void)fd;
    (void)path;
    (void)nofollow;
    if (!set) {
        memset(a, 0, sizeof *a);
        return 0;
    }
    return a->xflags || a->extsize || a->projid || a->cowextsize ? -L_ENOTSUP : 0;
}

#endif

int64_t hfa_open_path(int dir, const char *path, bool nofollow) { return hio_open(dir, path, L_O_RDONLY | (nofollow ? L_O_NOFOLLOW : 0), 0); }

int64_t hfa_fanotify_init(uint32_t flags, uint32_t event_f_flags)
{
    (void)flags;
    (void)event_f_flags;
    return -L_ENOSYS;
}

int64_t hfa_fanotify_mark(int fd, uint32_t flags, uint64_t mask, int dirfd, const char *path)
{
    (void)fd;
    (void)flags;
    (void)mask;
    (void)dirfd;
    (void)path;
    return -L_ENOSYS;
}

int64_t hfa_mnt_id(int fd, const char *path, bool follow, bool unique, uint64_t *id)
{
    (void)fd;
    (void)path;
    (void)follow;
    (void)unique;
    (void)id;
    return -L_ENOSYS;
}

int64_t hfa_statmount(const void *req, void *buf, size_t size, uint32_t flags)
{
    (void)req;
    (void)buf;
    (void)size;
    (void)flags;
    return -L_ENOSYS;
}

int64_t hfa_listmount(const void *req, uint64_t *ids, size_t nr, uint32_t flags)
{
    (void)req;
    (void)ids;
    (void)nr;
    (void)flags;
    return -L_ENOSYS;
}

#endif
