/**
 * @file sys_fsat.c
 * @brief The *at file calls of newer kernels, for every architecture:
 * setxattrat, getxattrat, listxattrat and removexattrat; file_getattr and
 * file_setattr; name_to_handle_at and open_by_handle_at; open_tree and
 * open_tree_attr; statmount and listmount. Each checks its arguments in
 * the kernel's order. None changes host mounts: open_tree gives a path
 * descriptor or clones a guest tmpfs; statmount and listmount only read.
 */
#include "sys_fs.h"
#include "arch.h"
#include "hostfs2.h"
#include "hostfsat.h"
#include "linux_priv.h"
#include "mnt.h"
#include "sys_proc.h"

#include "gorder.h"

#include <stdlib.h>
#include <string.h>

enum {
    PATH_CAP = 4096,
    NAME_CAP = 256,
    XA_SIZE_MAX = 65536,
    XA_ARGS_SIZE0 = 16,
    FILE_ATTR_SIZE0 = 24,
    AT_NOFOLLOW = 0x100,
    AT_FOLLOW = 0x400,
    AT_NO_AUTOMOUNT = 0x800,
    AT_EMPTY = 0x1000,
    AT_RECURSIVE = 0x8000,
    AT_HANDLE_MNT_ID_UNIQUE = 0x1,
    AT_HANDLE_CONNECTABLE = 0x2,
    AT_HANDLE_FID = 0x200,
    XA_CREATE = 1,
    XA_REPLACE = 2,
    XFLAGS_KNOWN = 0x1fffb,
    XFLAG_IMMUTABLE = 0x8,
    XFLAG_APPEND = 0x10,
    CAP_DAC_READ_SEARCH = 2,
    CAP_LINUX_IMMUTABLE = 9,
    CAP_SYS_ADMIN = 21,
    FH_MAX_BYTES = 128,
    HANDLE_BYTES = 16,
    HANDLE_TYPE = 0x72,
    HANDLE_SLOTS = 4096,
    OPEN_TREE_CLONE = 1,
    OPEN_TREE_NAMESPACE = 2,
    OPEN_TREE_CLOEXEC = 02000000,
    MOUNT_ATTR_SIZE0 = 32,
    MNT_ID_REQ_SIZE0 = 24,
    LISTMOUNT_REVERSE = 1,
    STATMOUNT_BY_FD = 1,
    MAX_RW = 0x7ffff000,
    STATMOUNT_HEADER = 512,
};

/** @brief FS_XFLAG_HASATTR, which file_getattr reports and file_setattr ignores. */
static const uint64_t XFLAG_HASATTR = 0x80000000u;

/** @brief Unique mount IDs start above MNT_UNIQUE_ID_OFFSET. */
static const uint64_t MNT_UNIQUE_ID_OFFSET = 0x80000000u;

/** @brief LSMT_ROOT, listmount's id for the whole mount namespace. */
static const uint64_t LSMT_ROOT_ID = ~0ull;

/** @brief Where a path argument leads: a host descriptor (fd at least 0) or a host path (absolute, or relative to the working directory). */
typedef struct at_target {
    int fd;
    char path[PATH_CAP];
} at_target;

/**
 * @brief Resolves a dirfd, path and AT_ flags pair as the kernel's
 * getname_maybe_null and user_path_at do: an empty or (with AT_EMPTY_PATH)
 * NULL path names dirfd itself; otherwise the path is looked up under the
 * guest root, the last component followed when follow is set. 0 or -errno.
 */
static int64_t resolve(int64_t dirfd, uint64_t addr, uint32_t at_flags, bool follow, at_target *t)
{
    t->fd = -1;
    char path[PATH_CAP];
    bool empty_ok = (at_flags & AT_EMPTY) != 0;
    if (!addr && empty_ok) {
        path[0] = 0;
    } else {
        int64_t rc = lx_cstr(addr, path, sizeof path);
        if (rc < 0)
            return rc;
    }
    if (!path[0]) {
        if (!empty_ok)
            return -L_ENOENT;
        if ((int32_t)dirfd == L_AT_FDCWD) {
            strcpy(t->path, ".");
            return 0;
        }
        t->fd = lx_host_fd((int)dirfd);
        return t->fd < 0 ? -L_EBADF : 0;
    }
    int dir;
    char hp[PATH_CAP];
    int64_t rc = lx_dir_arg(dirfd, path, &dir);
    if (rc < 0 || (rc = lx_host_path_at(path, hp, sizeof hp, follow)) < 0)
        return rc;
    l_stat st;
    if ((rc = hio_stat(dir, hp, !follow, &st)) < 0)
        return rc;
    if (dir == HIO_CWD || hp[0] == '/') {
        snprintf(t->path, sizeof t->path, "%s", hp);
        return 0;
    }
    char base[PATH_CAP];
    if ((rc = hio_fd_path(dir, base, sizeof base)) < 0)
        return rc;
    if ((size_t)snprintf(t->path, sizeof t->path, "%s/%s", base, hp) >= sizeof t->path)
        return -L_ENAMETOOLONG;
    return 0;
}

/** @brief copy_struct_from_user: size bytes from addr into the struct out of ksize bytes, zero-filled; a larger user struct must be zero past ksize (E2BIG). 0, -EFAULT or -E2BIG. */
static int64_t struct_in(void *out, size_t ksize, uint64_t addr, uint64_t size)
{
    memset(out, 0, ksize);
    uint64_t n = size < ksize ? size : ksize;
    if (!lx_get(out, addr, n))
        return -L_EFAULT;
    for (uint64_t i = ksize; i < size; i++) {
        uint8_t b;
        if (!lx_get(&b, addr + i, 1))
            return -L_EFAULT;
        if (b)
            return -L_E2BIG;
    }
    return 0;
}

/** @brief copy_struct_to_user: the struct of ksize bytes into size bytes at addr, the rest zeroed. */
static bool struct_out(uint64_t addr, uint64_t size, const void *in, size_t ksize)
{
    uint64_t n = size < ksize ? size : ksize;
    if (!lx_put(addr, in, n))
        return false;
    static const uint8_t zero[64];
    for (uint64_t at = n; at < size; at += sizeof zero) {
        uint64_t k = size - at < sizeof zero ? size - at : sizeof zero;
        if (!lx_put(addr + at, zero, k))
            return false;
    }
    return true;
}

/** @brief The name of an extended attribute, as import_xattr_name copies it: -EFAULT, or -ERANGE when it is empty or longer than 255 bytes. */
static int64_t xattr_name(uint64_t addr, char *name)
{
    int64_t n = lx_cstr(addr, name, NAME_CAP);
    if (n == -L_ENAMETOOLONG || n == 0)
        return -L_ERANGE;
    return n < 0 ? n : 0;
}

/** @brief One extended attribute call on a resolved target; what as hio_xattr. A path descriptor is used through its path, as the kernel reaches the file. */
static int64_t xattr_on(char what, const at_target *t, bool nofollow, const char *name, void *buf, size_t size, int flags)
{
    if (t->fd < 0)
        return hio_xattr(what, -1, t->path, nofollow, name, buf, size, flags);
    int64_t r = hio_xattr(what, t->fd, NULL, false, name, buf, size, flags);
    if (r != -L_EBADF)
        return r;
    char p[PATH_CAP];
    if (hio_fd_path(t->fd, p, sizeof p) < 0)
        return r;
    return hio_xattr(what, -1, p, true, name, buf, size, flags);
}

/** @brief struct xattr_args of setxattrat and getxattrat. */
typedef struct x_args {
    uint64_t value;
    uint32_t size, flags;
} x_args;

/** @brief Copies struct xattr_args as setxattrat and getxattrat take it: its size, then the struct. */
static int64_t xargs_in(uint64_t addr, uint64_t usize, x_args *x)
{
    if (usize < XA_ARGS_SIZE0)
        return -L_EINVAL;
    if (usize > L_PAGE)
        return -L_E2BIG;
    int64_t rc = struct_in(x, sizeof *x, addr, usize);
    if (rc < 0)
        return rc;
    x->value = lx_g64(x->value);
    x->size = lx_g32(x->size);
    x->flags = lx_g32(x->flags);
    return 0;
}

static int64_t sys_setxattrat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    x_args x;
    int64_t rc = xargs_in(a[4], a[5], &x);
    if (rc < 0)
        return rc;
    uint32_t at = (uint32_t)a[2];
    if (at & ~(uint32_t)(AT_NOFOLLOW | AT_EMPTY))
        return -L_EINVAL;
    if (x.flags & ~(uint32_t)(XA_CREATE | XA_REPLACE))
        return -L_EINVAL;
    char name[NAME_CAP];
    if ((rc = xattr_name(a[3], name)) < 0)
        return rc;
    if (x.size > XA_SIZE_MAX)
        return -L_E2BIG;
    void *buf = x.size ? malloc(x.size) : NULL;
    if (x.size && !buf)
        return -L_ENOMEM;
    if (x.size && !lx_get(buf, x.value, x.size)) {
        free(buf);
        return -L_EFAULT;
    }
    at_target t;
    rc = resolve((int32_t)a[0], a[1], at, !(at & AT_NOFOLLOW), &t);
    if (rc == 0)
        rc = xattr_on('s', &t, (at & AT_NOFOLLOW) != 0, name, buf, x.size, (int)x.flags);
    free(buf);
    return rc;
}

static int64_t sys_getxattrat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    x_args x;
    int64_t rc = xargs_in(a[4], a[5], &x);
    if (rc < 0)
        return rc;
    if (x.flags)
        return -L_EINVAL;
    uint32_t at = (uint32_t)a[2];
    if (at & ~(uint32_t)(AT_NOFOLLOW | AT_EMPTY))
        return -L_EINVAL;
    char name[NAME_CAP];
    if ((rc = xattr_name(a[3], name)) < 0)
        return rc;
    at_target t;
    if ((rc = resolve((int32_t)a[0], a[1], at, !(at & AT_NOFOLLOW), &t)) < 0)
        return rc;
    size_t size = x.size > XA_SIZE_MAX ? XA_SIZE_MAX : x.size;
    void *buf = size ? malloc(size) : NULL;
    if (size && !buf)
        return -L_ENOMEM;
    rc = xattr_on('g', &t, (at & AT_NOFOLLOW) != 0, name, buf, size, 0);
    if (rc > 0 && size && !lx_put(x.value, buf, (uint64_t)rc))
        rc = -L_EFAULT;
    free(buf);
    return rc;
}

static int64_t sys_listxattrat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t at = (uint32_t)a[2];
    if (at & ~(uint32_t)(AT_NOFOLLOW | AT_EMPTY))
        return -L_EINVAL;
    at_target t;
    int64_t rc = resolve((int32_t)a[0], a[1], at, !(at & AT_NOFOLLOW), &t);
    if (rc < 0)
        return rc;
    size_t size = a[4] > XA_SIZE_MAX ? XA_SIZE_MAX : (size_t)a[4];
    void *buf = size ? malloc(size) : NULL;
    if (size && !buf)
        return -L_ENOMEM;
    rc = xattr_on('l', &t, (at & AT_NOFOLLOW) != 0, NULL, buf, size, 0);
    if (rc > 0 && size && !lx_put(a[3], buf, (uint64_t)rc))
        rc = -L_EFAULT;
    free(buf);
    return rc;
}

static int64_t sys_removexattrat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t at = (uint32_t)a[2];
    if (at & ~(uint32_t)(AT_NOFOLLOW | AT_EMPTY))
        return -L_EINVAL;
    char name[NAME_CAP];
    int64_t rc = xattr_name(a[3], name);
    if (rc < 0)
        return rc;
    at_target t;
    if ((rc = resolve((int32_t)a[0], a[1], at, !(at & AT_NOFOLLOW), &t)) < 0)
        return rc;
    return xattr_on('r', &t, (at & AT_NOFOLLOW) != 0, name, NULL, 0, 0);
}

/** @brief The flag and size checks file_getattr and file_setattr share. */
static int64_t fileattr_args(uint32_t at, uint64_t usize)
{
    if (at & ~(uint32_t)(AT_NOFOLLOW | AT_EMPTY))
        return -L_EINVAL;
    if (usize > L_PAGE)
        return -L_E2BIG;
    return usize < FILE_ATTR_SIZE0 ? -L_EINVAL : 0;
}

static int64_t sys_file_getattr(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t at = (uint32_t)a[4];
    int64_t rc = fileattr_args(at, a[3]);
    if (rc < 0)
        return rc;
    at_target t;
    if ((rc = resolve((int32_t)a[0], a[1], at, !(at & AT_NOFOLLOW), &t)) < 0)
        return rc;
    hfa_attr fa;
    if ((rc = hfa_fileattr(false, t.fd, t.path, (at & AT_NOFOLLOW) != 0, &fa)) < 0)
        return rc;
    uint8_t o[FILE_ATTR_SIZE0];
    memcpy(o, &fa.xflags, 8);
    const uint32_t w[4] = { fa.extsize, fa.nextents, fa.projid, fa.cowextsize };
    memcpy(o + 8, w, 16);
    lx_order(o, "q4w");
    return struct_out(a[2], a[3], o, sizeof o) ? 0 : -L_EFAULT;
}

/** @brief file_setattr(2): the sizes, the struct, its flags, the path, then CAP_LINUX_IMMUTABLE for a change of the immutable or append-only flag, which the guest's own credentials decide. */
static int64_t sys_file_setattr(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t at = (uint32_t)a[4];
    int64_t rc = fileattr_args(at, a[3]);
    if (rc < 0)
        return rc;
    uint8_t in[FILE_ATTR_SIZE0];
    if ((rc = struct_in(in, sizeof in, a[2], a[3])) < 0)
        return rc;
    lx_order(in, "q4w");
    hfa_attr want;
    memcpy(&want.xflags, in, 8);
    uint32_t w[4];
    memcpy(w, in + 8, 16);
    want.extsize = w[0];
    want.nextents = 0;
    want.projid = w[2];
    want.cowextsize = w[3];
    if (want.xflags & ~(uint64_t)(XFLAGS_KNOWN | XFLAG_HASATTR))
        return -L_EINVAL;
    at_target t;
    if ((rc = resolve((int32_t)a[0], a[1], at, !(at & AT_NOFOLLOW), &t)) < 0)
        return rc;
    bool nofollow = (at & AT_NOFOLLOW) != 0;
    hfa_attr now;
    if ((rc = hfa_fileattr(false, t.fd, t.path, nofollow, &now)) < 0)
        return rc;
    if (((now.xflags ^ want.xflags) & (XFLAG_IMMUTABLE | XFLAG_APPEND)) && !lx_cred_capable(CAP_LINUX_IMMUTABLE))
        return -L_EPERM;
    want.xflags &= ~(uint64_t)XFLAG_HASATTR;
    return hfa_fileattr(true, t.fd, t.path, nofollow, &want);
}

/** @brief A file a handle names: its identity and the host path it was found at. Handles last for the process, as relift keeps no file system index. */
typedef struct fh_slot {
    uint64_t dev, ino;
    char *path;
} fh_slot;

static fh_slot slots[HANDLE_SLOTS];
static uint32_t slot_count;
static lx_mutex fh_lock = LX_MUTEX_INIT;

/** @brief The slot of the file (dev, ino) at path, made when new: its index, or -ENOMEM. */
static int64_t slot_of(uint64_t dev, uint64_t ino, const char *path)
{
    int64_t r = -L_ENOMEM;
    lx_mutex_lock(&fh_lock);
    for (uint32_t i = 0; i < slot_count && r < 0; i++)
        if (slots[i].dev == dev && slots[i].ino == ino) {
            if (strcmp(slots[i].path, path)) {
                char *p = strdup(path);
                if (p) {
                    free(slots[i].path);
                    slots[i].path = p;
                }
            }
            r = i;
        }
    if (r < 0 && slot_count < HANDLE_SLOTS) {
        char *p = strdup(path);
        if (p) {
            slots[slot_count] = (fh_slot){ dev, ino, p };
            r = slot_count++;
        }
    }
    lx_mutex_unlock(&fh_lock);
    return r;
}

/** @brief name_to_handle_at(2): the flags, the path, then the handle's size (EINVAL past 128, EOVERFLOW with the size needed). */
static int64_t sys_name_to_handle_at(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[4];
    if (flags & ~(uint32_t)(AT_FOLLOW | AT_EMPTY | AT_HANDLE_FID | AT_HANDLE_MNT_ID_UNIQUE | AT_HANDLE_CONNECTABLE))
        return -L_EINVAL;
    if ((flags & AT_HANDLE_CONNECTABLE) && (flags & AT_HANDLE_FID))
        return -L_EINVAL;
    at_target t;
    bool follow = (flags & AT_FOLLOW) != 0;
    lx_mnt_note(&(lx_mnt_hit){ 0 });
    int64_t rc = resolve((int32_t)a[0], a[1], flags, follow, &t);
    if (rc < 0)
        return rc;
    uint32_t bytes;
    if (!lx_get_u32(a[2], &bytes))
        return -L_EFAULT;
    if (bytes > FH_MAX_BYTES)
        return -L_EINVAL;
    l_stat st;
    char path[PATH_CAP];
    if (t.fd >= 0) {
        if ((rc = hio_fstat(t.fd, &st)) < 0 || (rc = hio_fd_path(t.fd, path, sizeof path)) < 0)
            return rc;
    } else {
        if ((rc = hio_stat(HIO_CWD, t.path, !follow, &st)) < 0)
            return rc;
        snprintf(path, sizeof path, "%s", t.path);
    }
    bool unique = (flags & AT_HANDLE_MNT_ID_UNIQUE) != 0;
    uint64_t mnt;
    lx_mnt_hit hit = lx_mnt_last();
    if (lx_mnt_active() && (t.fd >= 0 ? lx_mnt_fd_hit(t.fd, &hit) : hit.id != 0))
        mnt = unique ? hit.id : hit.old;
    else
        mnt = unique ? LX_MNT_ROOT_ID : LX_MNT_ROOT_OLD;
    bool fits = bytes >= HANDLE_BYTES;
    uint8_t h[8 + HANDLE_BYTES];
    memset(h, 0, sizeof h);
    const uint32_t head[2] = { HANDLE_BYTES, fits ? HANDLE_TYPE : 0 };
    memcpy(h, head, 8);
    if (fits) {
        if (path[0] != '/' && path[1] != ':') {
            char cwd[PATH_CAP];
            rc = hio_getcwd(cwd, sizeof cwd);
            if (rc < 0)
                return rc;
            size_t n = strlen(cwd), len = strlen(path);
            if (n + len + 2 > sizeof path)
                return -L_ENAMETOOLONG;
            memmove(path + n + 1, path, len + 1);
            memcpy(path, cwd, n);
            path[n] = '/';
        }
        lx_guest_name(path, strlen(path));
        int64_t slot = slot_of(st.st_dev, st.st_ino, path);
        if (slot < 0)
            return slot;
        const uint32_t tail[2] = { (uint32_t)st.st_dev ^ (uint32_t)(st.st_dev >> 32), (uint32_t)slot };
        memcpy(h + 8, &st.st_ino, 8);
        memcpy(h + 16, tail, 8);
    }
    lx_order(h, "2w");
    bool ok = unique ? lx_put_u64s(a[3], &mnt, 1) : lx_put_u32(a[3], (uint32_t)mnt);
    if (!ok || !lx_put(a[2], h, fits ? sizeof h : 4))
        return -L_EFAULT;
    return fits ? 0 : -L_EOVERFLOW;
}

/** @brief open_by_handle_at(2): the mount descriptor, the handle's size, CAP_DAC_READ_SEARCH, then the file, which must still be the one the handle named (ESTALE otherwise). */
static int64_t sys_open_by_handle_at(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)mem;
    int32_t mfd = (int32_t)a[0];
    if (mfd != L_AT_FDCWD && lx_host_fd(mfd) < 0 && !lx_virt_fd(mfd) && !lx_vdir_fd(mfd))
        return -L_EBADF;
    uint32_t head[2];
    if (!lx_get_u32s(a[1], head, 2))
        return -L_EFAULT;
    if (!head[0] || head[0] > FH_MAX_BYTES)
        return -L_EINVAL;
    if (!lx_cred_capable(CAP_DAC_READ_SEARCH))
        return -L_EPERM;
    if (head[1] != HANDLE_TYPE || head[0] != HANDLE_BYTES)
        return -L_ESTALE;
    uint8_t f[HANDLE_BYTES];
    if (!lx_get(f, a[1] + 8, sizeof f))
        return -L_EFAULT;
    uint64_t ino;
    uint32_t tail[2];
    memcpy(&ino, f, 8);
    memcpy(tail, f + 8, 8);
    char path[PATH_CAP];
    path[0] = 0;
    lx_mutex_lock(&fh_lock);
    bool known = tail[1] < slot_count && slots[tail[1]].ino == ino;
    if (known)
        snprintf(path, sizeof path, "%s", slots[tail[1]].path);
    uint64_t dev = known ? slots[tail[1]].dev : 0;
    lx_mutex_unlock(&fh_lock);
    if (!known)
        return -L_ESTALE;
    return lx_reopen_path(c, path, (uint32_t)a[2], dev, ino);
}

/** @brief Installs a path descriptor for t (the last component not followed when nofollow). */
static int64_t install_path(const at_target *t, bool nofollow, bool cloexec)
{
    int64_t h;
    if (t->fd >= 0) {
        h = hio_dup(t->fd, 0);
    } else {
        h = hfa_open_path(HIO_CWD, t->path, nofollow);
    }
    if (h < 0)
        return h;
    int64_t g = lx_fd_install((int)h, cloexec);
    if (g >= 0) {
        lx_mutex_lock(&lx_big);
        lx.fds[g].records = LX_RECORDS_OPATH;
        lx_mutex_unlock(&lx_big);
    }
    return g;
}

static int64_t tree_flags(uint32_t flags)
{
    if (flags & ~(uint32_t)(AT_EMPTY | AT_NO_AUTOMOUNT | AT_RECURSIVE | AT_NOFOLLOW | OPEN_TREE_CLONE | OPEN_TREE_NAMESPACE | OPEN_TREE_CLOEXEC))
        return -L_EINVAL;
    if ((flags & (AT_RECURSIVE | OPEN_TREE_CLONE)) == AT_RECURSIVE)
        return -L_EINVAL;
    return flags & (OPEN_TREE_CLONE | OPEN_TREE_NAMESPACE) ? -L_EPERM : 0;
}

/** @brief open_tree(2) without a clone: a path descriptor of the file, as the kernel gives it. */
static int64_t open_tree_path(int64_t dirfd, uint64_t addr, uint32_t flags)
{
    at_target t;
    bool nofollow = (flags & AT_NOFOLLOW) != 0;
    int64_t rc = resolve(dirfd, addr, flags, !nofollow, &t);
    return rc < 0 ? rc : install_path(&t, nofollow, (flags & OPEN_TREE_CLOEXEC) != 0);
}

static int64_t sys_open_tree(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[2];
    if ((flags & OPEN_TREE_CLONE) &&
        !(flags & ~(uint32_t)(OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC | AT_NOFOLLOW | AT_RECURSIVE | AT_EMPTY | AT_NO_AUTOMOUNT)))
        return lx_open_tree_clone((int32_t)a[0], a[1], (flags & AT_NOFOLLOW) == 0, (flags & OPEN_TREE_CLOEXEC) != 0,
                                  (flags & AT_RECURSIVE) != 0, (flags & AT_EMPTY) != 0);
    int64_t rc = tree_flags(flags);
    return rc < 0 ? rc : open_tree_path((int32_t)a[0], a[1], flags);
}

/** @brief open_tree_attr(2): open_tree with a struct mount_attr; any attribute to change is a mount change, refused with EPERM. */
static int64_t sys_open_tree_attr(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[2];
    int64_t rc = tree_flags(flags);
    if (rc < 0)
        return rc;
    uint64_t usize = a[4];
    if (!a[3]) {
        if (usize)
            return -L_EINVAL;
    } else {
        if (usize < MOUNT_ATTR_SIZE0)
            return -L_EINVAL;
        if (usize > L_PAGE)
            return -L_E2BIG;
        if (!lx_cred_capable(CAP_SYS_ADMIN))
            return -L_EPERM;
        uint8_t attr[MOUNT_ATTR_SIZE0];
        rc = struct_in(attr, sizeof attr, a[3], usize);
        if (rc < 0)
            return -L_EPERM;
        for (size_t i = 0; i < sizeof attr; i++)
            if (attr[i])
                return -L_EPERM;
    }
    return open_tree_path((int32_t)a[0], a[1], flags);
}

static int64_t mnt_req(uint64_t addr, uint64_t r[4], uint32_t *fd, bool by_fd)
{
    uint32_t size;
    if (!lx_get_u32(addr, &size))
        return -L_EFAULT;
    if (size < MNT_ID_REQ_SIZE0)
        return -L_EINVAL;
    if (size > L_PAGE)
        return -L_E2BIG;
    int64_t rc = struct_in(r, 32, addr, size);
    if (rc < 0)
        return rc;
    uint32_t header[2];
    memcpy(header, r, sizeof header);
    *fd = lx_g32(header[1]);
    header[0] = lx_g32(header[0]);
    memcpy(r, header, sizeof header);
    for (size_t i = 1; i < 4; ++i)
        r[i] = lx_g64(r[i]);
    if ((by_fd && (r[1] || r[3])) || (!by_fd && *fd && r[3]))
        return -L_EINVAL;
    return 0;
}

static int64_t query_namespace(uint32_t fd, uint64_t id, void **data)
{
    *data = NULL;
    uint64_t current = lx_mnt_namespace_id();
    if (fd) {
        int64_t rc = lx_fd_get_object((int32_t)fd, LX_FD_MOUNT_NS, data);
        if (rc < 0)
            return rc;
        id = lx_mnt_query_id(*data);
    } else if (id && id != current) {
        *data = lx_fd_mount_ns_id(id);
        if (!*data)
            return -L_ENOENT;
    }
    return id && id != current && !lx_cred_capable(CAP_SYS_ADMIN) ? -L_EPERM : 0;
}

/** @brief The mount id checks before guest table activation: below the unique ids is EINVAL, any but the guest root's ENOENT. */
static int64_t own_mnt(uint64_t id)
{
    if (id <= MNT_UNIQUE_ID_OFFSET)
        return -L_EINVAL;
    return id == LX_MNT_ROOT_ID ? 0 : -L_ENOENT;
}

static int64_t sys_listmount(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[3];
    if (flags & ~(uint32_t)LISTMOUNT_REVERSE)
        return -L_EINVAL;
    uint64_t nr = a[2];
    if (nr > MAX_RW / 8)
        return -L_EOVERFLOW;
    if (nr && !lx_ok(a[1], nr * 8, RL_VM_W))
        return -L_EFAULT;
    uint64_t r[4];
    uint32_t fd;
    int64_t rc = mnt_req(a[0], r, &fd, false);
    if (rc < 0)
        return rc;
    void *data;
    rc = query_namespace(fd, r[3], &data);
    if (rc < 0)
        return rc;
    if (lx_mnt_query_active(data)) {
        uint64_t parent = r[1] == LSMT_ROOT_ID ? 0 : r[1];
        if (r[1] != LSMT_ROOT_ID && parent <= MNT_UNIQUE_ID_OFFSET)
            return -L_EINVAL;
        uint64_t guest_ids[LX_MNT_MAX];
        rc = lx_mnt_query_list(data, parent, r[2], (flags & LISTMOUNT_REVERSE) != 0, guest_ids, (size_t)nr);
        return rc > 0 && !lx_put_u64s(a[1], guest_ids, (size_t)rc) ? -L_EFAULT : rc;
    }
    if (r[1] != LSMT_ROOT_ID)
        return own_mnt(r[1]) < 0 ? own_mnt(r[1]) : 0;
    bool after = r[2] == 0 || ((flags & LISTMOUNT_REVERSE) ? r[2] > LX_MNT_ROOT_ID : r[2] < LX_MNT_ROOT_ID);
    if (!nr || !after)
        return 0;
    return lx_put_u64s(a[1], &(uint64_t){ LX_MNT_ROOT_ID }, 1) ? 1 : -L_EFAULT;
}

static void statmount_u32(uint8_t *o, uint32_t v)
{
    v = lx_g32(v);
    memcpy(o, &v, sizeof v);
}

static void statmount_u64(uint8_t *o, uint64_t v)
{
    v = lx_g64(v);
    memcpy(o, &v, sizeof v);
}

static uint64_t statmount_attr(uint32_t flags)
{
    uint64_t attr = flags & (LX_MS_RDONLY | LX_MS_NOSUID | LX_MS_NODEV | LX_MS_NOEXEC);
    if (flags & LX_MS_NOATIME)
        attr |= 0x10;
    else if (flags & LX_MS_STRICTATIME)
        attr |= 0x20;
    if (flags & LX_MS_NODIRATIME)
        attr |= 0x80;
    return attr;
}

/** @brief Serializes a guest mount snapshot, or the lone guest root before table activation. */
static int64_t render_statmount(const lx_mnt_view *m, uint64_t ns, uint64_t mask, uint64_t buf, uint64_t size)
{
    enum { SB_BASIC = 1, MNT_BASIC = 2, PROP_FROM = 4, MNT_ROOT = 8, MNT_POINT = 0x10, FS_TYPE = 0x20, NS_ID = 0x40, MNT_OPTS = 0x80, SB_SOURCE = 0x200, SUPPORTED = 0x1000 };
    const uint64_t have = SB_BASIC | MNT_BASIC | PROP_FROM | MNT_ROOT | MNT_POINT | FS_TYPE | MNT_OPTS | SB_SOURCE | SUPPORTED | (ns ? NS_ID : 0);
    uint8_t o[STATMOUNT_HEADER + sizeof m->point + sizeof m->root + sizeof m->fstype + sizeof m->options + sizeof m->source] = { 0 };
    uint32_t used = 0;
    char *strs = (char *)o + STATMOUNT_HEADER;
    uint64_t done = mask & have;
#define PUT_STR(off, s)                                  \
    do {                                                 \
        const char *s_ = (s);                            \
        size_t n_ = strlen(s_) + 1;                      \
        statmount_u32(o + (off), used);                   \
        memcpy(strs + used, s_, n_);                     \
        used += (uint32_t)n_;                            \
    } while (0)
    if (done & MNT_OPTS)
        PUT_STR(4, m ? m->options : "rw");
    if (done & SB_BASIC) {
        statmount_u64(o + 24, m && m->kind == LX_MNT_TMPFS ? 0x01021994u : 0);
        statmount_u32(o + 32, m ? m->sb_flags : 0);
    }
    if (done & FS_TYPE)
        PUT_STR(36, m && m->kind != LX_MNT_ROOT && m->kind != LX_MNT_BIND ? m->fstype : "relift");
    if (done & MNT_BASIC) {
        statmount_u64(o + 40, m ? m->id : LX_MNT_ROOT_ID);
        statmount_u64(o + 48, m ? m->parent : LX_MNT_ROOT_ID);
        statmount_u32(o + 56, m ? m->old : LX_MNT_ROOT_OLD);
        statmount_u32(o + 60, m ? m->parent_old : 1);
        statmount_u64(o + 64, m ? statmount_attr(m->flags) : 0);
        statmount_u64(o + 72, m ? m->prop : 1u << 18);
        statmount_u64(o + 80, m ? m->peer : 0);
    }
    if (done & MNT_ROOT)
        PUT_STR(104, m ? m->root : "/");
    if (done & MNT_POINT)
        PUT_STR(108, m ? m->point : "/");
    if (done & NS_ID)
        statmount_u64(o + 112, ns);
    if (done & SB_SOURCE)
        PUT_STR(124, m ? m->source : "none");
    if (done & SUPPORTED)
        statmount_u64(o + 160, have);
#undef PUT_STR
    uint32_t total = STATMOUNT_HEADER + used;
    if (size < total)
        return -L_EOVERFLOW;
    statmount_u32(o, total);
    statmount_u64(o + 8, done);
    return lx_put(buf, o, total) ? 0 : -L_EFAULT;
}

static int64_t sys_statmount(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[3];
    if (flags & ~(uint32_t)STATMOUNT_BY_FD)
        return -L_EINVAL;
    uint64_t r[4];
    uint32_t fd = 0;
    int64_t rc = mnt_req(a[0], r, &fd, flags != 0);
    if (rc < 0)
        return rc;
    if (a[2] && !lx_ok(a[1], a[2], RL_VM_W))
        return -L_EFAULT;
    uint64_t ns = lx_mnt_namespace_id();
    if (flags) {
        lx_mnt_view view;
        const lx_fd *file = lx_io_fd((int32_t)fd);
        if (!file)
            return -L_EBADF;
        bool attached = true;
        if (file->object && file->object->type == LX_FD_DETACHED_MOUNT) {
            if (!lx_detached_inspect(file->object->data, &view, &attached))
                return -L_ENOENT;
        } else {
            if (file->host < 0)
                return file->object || file->virt || file->vdir ? -L_ENOTSUP : -L_EBADF;
            if (!file->mount_id)
                return -L_ENOTSUP;
            if (!lx_mnt_inspect(file->mount_id, &view))
                return -L_ENOENT;
        }
        uint64_t mask = attached ? r[2] : r[2] & ~UINT64_C(0x10);
        return render_statmount(&view, attached ? ns : 0, mask, a[1], a[2]);
    }
    void *data;
    rc = query_namespace(fd, r[3], &data);
    if (rc < 0)
        return rc;
    ns = lx_mnt_query_id(data);
    if (lx_mnt_query_active(data)) {
        if (r[1] <= MNT_UNIQUE_ID_OFFSET)
            return -L_EINVAL;
        lx_mnt_view view;
        if (!lx_mnt_query_inspect(data, r[1], &view))
            return -L_ENOENT;
        return render_statmount(&view, ns, r[2], a[1], a[2]);
    }
    if (r[1] == LSMT_ROOT_ID)
        return -L_ENOENT;
    if ((rc = own_mnt(r[1])) < 0)
        return rc;
    return render_statmount(NULL, ns, r[2], a[1], a[2]);
}

lx_sys_fn *lx_sys_fsat_call(uint32_t nr)
{
    switch (nr) {
    case NR_setxattrat: return sys_setxattrat;
    case NR_getxattrat: return sys_getxattrat;
    case NR_listxattrat: return sys_listxattrat;
    case NR_removexattrat: return sys_removexattrat;
    case NR_file_getattr: return sys_file_getattr;
    case NR_file_setattr: return sys_file_setattr;
    case NR_name_to_handle_at: return sys_name_to_handle_at;
    case NR_open_by_handle_at: return sys_open_by_handle_at;
    case NR_open_tree: return sys_open_tree;
    case NR_open_tree_attr: return sys_open_tree_attr;
    case NR_statmount: return sys_statmount;
    case NR_listmount: return sys_listmount;
    default: return NULL;
    }
}
