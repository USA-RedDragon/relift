/**
 * @file sys_mount.c
 * @brief The mount family for every architecture: mount, umount2 (and
 * i386's umount), pivot_root, swapon, swapoff, the mount API (fsopen,
 * fspick, fsconfig, fsmount, move_mount, mount_setattr) and sysfs. Each
 * checks its arguments in the kernel's order. mount and umount2 of a guest
 * with CAP_SYS_ADMIN change the guest's own mount table (mnt.c), which only
 * relift's view of the guest file system sees; others answer EPERM, as the
 * kernel does for a process that may not mount. None of these calls ever
 * reaches the host's mounts, swap or quotas, whatever relift's own
 * privileges. Quota reads (quotactl's queries) may read the host.
 * Also i386's statfs and fstatfs on its 32-bit struct statfs.
 */
#include "sys_fs.h"
#include "arch.h"
#include "hostfs2.h"
#include "hostmount.h"
#include "linux_priv.h"
#include "sys_proc.h"
#include "mnt.h"

#include "gorder.h"

#include <stdio.h>
#include <string.h>

enum {
    PATH_CAP = 4096,
    TYPE_CAP = 4096,
    CAP_SYS_ADMIN = 21,
    MS_RDONLY_ = 1,
    MS_REMOUNT = 32,
    MS_BIND_ = 4096,
    MS_MOVE_ = 8192,
    MS_REC_ = 16384,
    MS_PROPAGATION_ = (1 << 17) | (1 << 18) | (1 << 19) | (1 << 20),
    MS_MNT_FLAGS = 1 | 2 | 4 | 8 | 1024 | 2048 | (1 << 21) | (1 << 24),
    MS_NOUSER = 1u << 31,
    UMOUNT_FLAGS = 0xf,
    UMOUNT_NOFOLLOW = 8,
    SWAP_FLAGS = 0x7ffff,
    FSMOUNT_CLOEXEC = 1,
    FSPICK_CLOEXEC = 1,
    FSPICK_SYMLINK_NOFOLLOW = 2,
    FSPICK_FLAGS = 0xf,
    FSMOUNT_ATTR_FLAGS = LX_MS_RDONLY | LX_MS_NOSUID | LX_MS_NODEV | LX_MS_NOEXEC,
    MOVE_MOUNT_F_EMPTY_PATH = 4,
    MOVE_MOUNT_T_SYMLINKS = 0x10,
    MOVE_MOUNT_FLAGS = 0x377,
    AT_NOFOLLOW = 0x100,
    AT_NO_AUTOMOUNT = 0x800,
    AT_EMPTY = 0x1000,
    AT_RECURSIVE = 0x8000,
    MOUNT_ATTR_SIZE0 = 32,
    FSOPEN_CLOEXEC = 1,
    FSCONFIG_SET_FLAG = 0,
    FSCONFIG_SET_STRING = 1,
    FSCONFIG_SET_BINARY = 2,
    FSCONFIG_SET_PATH = 3,
    FSCONFIG_SET_PATH_EMPTY = 4,
    FSCONFIG_SET_FD = 5,
    FSCONFIG_CMD_CREATE = 6,
    FSCONFIG_CMD_RECONFIGURE = 7,
    FSCONFIG_CMD_CREATE_EXCL = 8,
    FSCONFIG_BINARY_MAX = 1024 * 1024,
    FS_LIST_CAP = 4096,
};

/** @brief Refuses host-changing operations and guest mount operations the table does not yet implement. */
static int64_t refused(void) { return -L_EPERM; }

/**
 * @brief Looks up the guest path at addr relative to dirfd, as user_path_at
 * does: its host directory and path, -EFAULT, -ENOENT (an empty path unless
 * empty is set, or a missing component), -ENOTDIR (a component, or the last
 * one when dir is set, that is not a directory), or the host's error.
 */
static int64_t lookup(int64_t dirfd, uint64_t addr, bool follow, bool dir, bool empty, char *hp, int *hdir)
{
    char path[PATH_CAP];
    int64_t rc = lx_cstr(addr, path, sizeof path);
    if (rc < 0)
        return rc;
    if (!path[0] && !empty)
        return -L_ENOENT;
    if ((rc = lx_dir_arg(dirfd, path[0] ? path : ".", hdir)) < 0)
        return rc;
    if (!path[0]) {
        strcpy(hp, ".");
    } else if ((rc = lx_host_path_at(path, hp, PATH_CAP, follow)) < 0) {
        return rc;
    }
    l_stat st;
    if ((rc = hio_stat(*hdir, hp, !follow, &st)) < 0)
        return rc;
    if (dir && (st.st_mode & L_S_IFMT) != L_S_IFDIR)
        return -L_ENOTDIR;
    return 0;
}

/** @brief A mount string argument (type or source) copied as copy_mount_string does: NULL stays NULL (*out NULL), else -EFAULT or the string. */
static int64_t mount_string(uint64_t addr, char *buf, const char **out)
{
    *out = NULL;
    if (!addr)
        return 0;
    int64_t rc = lx_cstr(addr, buf, TYPE_CAP);
    if (rc < 0)
        return rc;
    *out = buf;
    return 0;
}

/** @brief The mount data page copied as copy_mount_options does: up to a page, as much as can be read; NULL stays NULL; nothing readable is -EFAULT. */
static int64_t mount_data(uint64_t addr, uint8_t *page, const void **out)
{
    *out = NULL;
    if (!addr)
        return 0;
    memset(page, 0, L_PAGE);
    uint64_t n = L_PAGE - (addr & (L_PAGE - 1));
    if (!lx_get(page, addr, n))
        return -L_EFAULT;
    if (n < L_PAGE)
        lx_get(page + n, addr + n, L_PAGE - n);
    *out = page;
    return 0;
}

/** @brief mount(2), checked in ksys_mount's order: the strings, the target, MS_NOUSER, then the privilege. */
static int64_t sys_mount(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char type_buf[TYPE_CAP], dev_buf[TYPE_CAP];
    static _Thread_local uint8_t page[L_PAGE];
    const char *type, *dev;
    const void *data;
    int64_t rc = mount_string(a[2], type_buf, &type);
    if (rc < 0 || (rc = mount_string(a[0], dev_buf, &dev)) < 0 || (rc = mount_data(a[4], page, &data)) < 0)
        return rc;
    char hp[PATH_CAP];
    int dir;
    if ((rc = lookup(L_AT_FDCWD, a[1], true, false, false, hp, &dir)) < 0)
        return rc;
    uint64_t flags = a[3];
    if ((flags & 0xffff0000u) == 0xC0ED0000u)
        flags &= ~(uint64_t)0xffff0000u;
    if (flags & MS_NOUSER)
        return -L_EINVAL;
    if (!lx_cred_capable(CAP_SYS_ADMIN))
        return refused();
    char target[PATH_CAP], host[PATH_CAP];
    char guest[PATH_CAP];
    if ((rc = lx_cstr(a[1], guest, sizeof guest)) < 0 || (rc = lx_mnt_activate()) < 0 || (rc = lx_mnt_resolve(guest, true, target, host, sizeof host)) < 0)
        return rc;
    uint32_t f = (uint32_t)flags;
    if (f & MS_REMOUNT)
        return lx_mnt_remount(target, f & MS_MNT_FLAGS, (f & MS_BIND_) != 0, (const char *)data);
    if (f & MS_BIND_) {
        if (!dev)
            return -L_EFAULT;
        char src[PATH_CAP], sh[PATH_CAP];
        if ((rc = lx_mnt_resolve(dev, true, src, sh, sizeof sh)) < 0)
            return rc;
        l_stat ss, ds;
        if ((rc = hio_stat(HIO_CWD, sh, false, &ss)) < 0 || (rc = hio_stat(HIO_CWD, host, false, &ds)) < 0)
            return rc;
        return lx_mnt_bind(src, target, (f & MS_REC_) != 0, (ds.st_mode & L_S_IFMT) == L_S_IFDIR, (ss.st_mode & L_S_IFMT) == L_S_IFDIR);
    }
    if (f & MS_PROPAGATION_)
        return lx_mnt_propagation(target, f);
    if (f & MS_MOVE_) {
        if (!dev)
            return -L_EFAULT;
        char src[PATH_CAP], sh[PATH_CAP];
        if ((rc = lx_mnt_resolve(dev, true, src, sh, sizeof sh)) < 0)
            return rc;
        return lx_mnt_move(src, target);
    }
    l_stat ds;
    if ((rc = hio_stat(HIO_CWD, host, false, &ds)) < 0)
        return rc;
    if ((ds.st_mode & L_S_IFMT) != L_S_IFDIR)
        return -L_ENOTDIR;
    return lx_mnt_new(type, dev, target, f & MS_MNT_FLAGS, (const char *)data, NULL);
}

/** @brief umount2(2): flags, then the path (not followed with UMOUNT_NOFOLLOW), then the privilege. */
static int64_t umount_path(uint64_t addr, uint32_t flags)
{
    if (flags & ~(uint32_t)UMOUNT_FLAGS)
        return -L_EINVAL;
    char hp[PATH_CAP];
    int dir;
    int64_t rc = lookup(L_AT_FDCWD, addr, !(flags & UMOUNT_NOFOLLOW), false, false, hp, &dir);
    if (rc < 0)
        return rc;
    if (!lx_cred_capable(CAP_SYS_ADMIN))
        return refused();
    char guest[PATH_CAP], target[PATH_CAP], host[PATH_CAP];
    if ((rc = lx_cstr(addr, guest, sizeof guest)) < 0 || (rc = lx_mnt_activate()) < 0 || (rc = lx_mnt_resolve(guest, !(flags & UMOUNT_NOFOLLOW), target, host, sizeof host)) < 0)
        return rc;
    return lx_mnt_umount(target, flags);
}

static int64_t sys_umount2(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return umount_path(a[0], (uint32_t)a[1]);
}

int64_t lx_fs_umount(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    return lx_dispatch(c, mem, NR_umount2, (const uint64_t[6]){ a[0] });
}

/** @brief pivot_root(2): both directories looked up, the new root first, then the privilege; then the guest's mount table pivots (lx_mnt_pivot). */
static int64_t sys_pivot_root(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char nhp[PATH_CAP], ohp[PATH_CAP];
    int nd, od;
    int64_t rc = lookup(L_AT_FDCWD, a[0], true, true, false, nhp, &nd);
    if (rc < 0 || (rc = lookup(L_AT_FDCWD, a[1], true, true, false, ohp, &od)) < 0)
        return rc;
    if (!lx_cred_capable(CAP_SYS_ADMIN))
        return refused();
    char ng[PATH_CAP], og[PATH_CAP], nt[PATH_CAP], ot[PATH_CAP], host[PATH_CAP];
    if ((rc = lx_cstr(a[0], ng, sizeof ng)) < 0 || (rc = lx_cstr(a[1], og, sizeof og)) < 0 || (rc = lx_mnt_activate()) < 0)
        return rc;
    if ((rc = lx_mnt_resolve(ng, true, nt, host, sizeof host)) < 0 || (rc = lx_mnt_resolve(og, true, ot, host, sizeof host)) < 0)
        return rc;
    return lx_mnt_pivot(nt, ot);
}

/** @brief swapon(2): the flags, then the privilege (CAP_SYS_ADMIN is checked before the path); swap is the host's, so it is refused. */
static int64_t sys_swapon(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if ((uint32_t)a[1] & ~(uint32_t)SWAP_FLAGS)
        return -L_EINVAL;
    return refused();
}

/** @brief swapoff(2): the privilege comes first; swap is the host's, so it is refused. */
static int64_t sys_swapoff(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    return refused();
}

typedef struct fs_context {
    uint32_t lock;
    uint32_t mode;
    uint64_t picked_id;
    uint64_t picked_table;
    int readonly;
    bool ramfs;
    bool ready;
    bool taken;
    bool failed;
} fs_context;

typedef struct detached_mount {
    uint32_t lock;
    uint64_t attached_id;
    uint64_t snapshot[];
} detached_mount;

static size_t detached_size(void) { return sizeof(detached_mount) + lx_mnt_clone_size(); }

static void context_destroy(void *ctx) { hio_shared_free(ctx, sizeof(fs_context)); }

uint64_t lx_detached_id(const void *data)
{
    const detached_mount *mount = data;
    return __atomic_load_n(&mount->attached_id, __ATOMIC_ACQUIRE);
}

void lx_detached_ref(void *data, bool acquire)
{
    const detached_mount *mount = data;
    lx_mnt_clone_ref(mount->snapshot, acquire);
}

static void detached_destroy(void *data)
{
    lx_detached_ref(data, false);
    hio_shared_free(data, detached_size());
}

bool lx_mount_restore_anchor(int fd, int backing, const char *path)
{
    void *data = hio_shared_alloc(detached_size(), &backing);
    return data && lx_fd_restore_mount_anchor(fd, data, detached_destroy, backing, path);
}

bool lx_mount_restore(int fd, unsigned type, int backing)
{
    bool context = type == LX_FD_FS_CONTEXT;
    if (!context && type != LX_FD_DETACHED_MOUNT)
        return false;
    void *data = hio_shared_alloc(context ? sizeof(fs_context) : detached_size(), &backing);
    if (!data)
        return false;
    if (fd == LX_MAX_FDS) {
        detached_destroy(data);
        hio_close(backing);
        return true;
    }
    return lx_fd_install_object(type, data, context ? context_destroy : detached_destroy, false, backing, fd) == fd;
}

static void object_lock(uint32_t *lock)
{
    while (__atomic_exchange_n(lock, 1, __ATOMIC_ACQUIRE))
        hio_yield();
}

static void object_unlock(uint32_t *lock) { __atomic_store_n(lock, 0, __ATOMIC_RELEASE); }

/** @brief Creates a guest memory-backed filesystem recipe; no host file-system context is opened. */
static int64_t sys_fsopen(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (!lx_cred_capable(CAP_SYS_ADMIN))
        return refused();
    uint32_t flags = (uint32_t)a[1];
    if (flags & ~(uint32_t)FSOPEN_CLOEXEC)
        return -L_EINVAL;
    char name[64];
    int64_t rc = lx_cstr(a[0], name, sizeof name);
    if (rc < 0)
        return rc;
    bool ramfs = !strcmp(name, "ramfs");
    if (strcmp(name, "tmpfs") && !ramfs)
        return -L_ENODEV;
    int backing = -1;
    fs_context *ctx = hio_shared_alloc(sizeof *ctx, &backing);
    if (!ctx)
        return -L_ENOMEM;
    ctx->ramfs = ramfs;
    ctx->mode = ramfs ? 0755 : 01777;
    return lx_fd_install_object(LX_FD_FS_CONTEXT, ctx, context_destroy, (flags & FSOPEN_CLOEXEC) != 0, backing, 0);
}

int64_t lx_detached_map(void *data, const char *path, char *out, size_t cap, lx_mnt_hit *hit)
{
    detached_mount *mount = data;
    object_lock(&mount->lock);
    uint64_t id = lx_detached_id(mount);
    int64_t rc = id ? lx_mnt_map_from(id, path, out, cap, hit) : -L_ENOENT;
    if (rc == -L_ENOENT)
        rc = lx_mnt_clone_map(mount->snapshot, path, out, cap, hit);
    object_unlock(&mount->lock);
    return rc;
}

bool lx_detached_inspect(void *data, lx_mnt_view *view, bool *attached)
{
    detached_mount *mount = data;
    object_lock(&mount->lock);
    uint64_t id = lx_detached_id(mount);
    *attached = id != 0;
    bool found = id ? lx_mnt_inspect(id, view) : lx_mnt_clone_inspect(mount->snapshot, view);
    object_unlock(&mount->lock);
    return found;
}

static int64_t named_mount_path(int32_t dirfd, uint64_t addr, bool follow, char guest[PATH_CAP], bool *directory);

/** @brief Opens a reconfiguration context for a named guest tmpfs or ramfs mount. */
static int64_t sys_fspick(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (!lx_cred_capable(CAP_SYS_ADMIN))
        return refused();
    uint32_t flags = (uint32_t)a[2];
    if (flags & ~(uint32_t)FSPICK_FLAGS)
        return -L_EINVAL;
    if (flags & ~(uint32_t)(FSPICK_CLOEXEC | FSPICK_SYMLINK_NOFOLLOW))
        return -L_ENOTSUP;
    int64_t rc = lx_mnt_activate();
    if (rc < 0)
        return rc;
    char path[PATH_CAP];
    rc = named_mount_path((int32_t)a[0], a[1], !(flags & FSPICK_SYMLINK_NOFOLLOW), path, NULL);
    if (rc < 0)
        return rc;
    uint64_t id;
    uint64_t table;
    rc = lx_mnt_pick_memory_fs(path, &id, &table);
    if (rc < 0)
        return rc;
    int backing = -1;
    fs_context *ctx = hio_shared_alloc(sizeof *ctx, &backing);
    if (!ctx)
        return -L_ENOMEM;
    ctx->picked_id = id;
    ctx->picked_table = table;
    ctx->readonly = -1;
    return lx_fd_install_object(LX_FD_FS_CONTEXT, ctx, context_destroy, (flags & FSPICK_CLOEXEC) != 0, backing, 0);
}

static int64_t context_config(fs_context *ctx, uint32_t cmd, uint64_t key, uint64_t value)
{
    uint32_t mode = 0;
    if (cmd == FSCONFIG_SET_STRING) {
        char name[64], text[64];
        int64_t rc = lx_cstr(key, name, sizeof name);
        if (rc < 0 || (rc = lx_cstr(value, text, sizeof text)) < 0)
            return rc;
        if (strcmp(name, "mode"))
            return -L_ENOTSUP;
        if (!text[0])
            return -L_EINVAL;
        for (const char *p = text; *p; p++) {
            if (*p < '0' || *p > '7')
                return -L_EINVAL;
            mode = (mode << 3) | (uint32_t)(*p - '0');
            if (mode > 07777)
                return -L_EINVAL;
        }
    } else if (cmd != FSCONFIG_CMD_CREATE && cmd != FSCONFIG_CMD_CREATE_EXCL) {
        return -L_ENOTSUP;
    }
    object_lock(&ctx->lock);
    int64_t rc = 0;
    if (ctx->ready)
        rc = -L_EBUSY;
    else if (cmd == FSCONFIG_SET_STRING)
        ctx->mode = mode;
    else
        ctx->ready = true;
    object_unlock(&ctx->lock);
    return rc;
}

static int64_t context_reconfigure(fs_context *ctx, uint32_t cmd, uint64_t key)
{
    int readonly = -1;
    if (cmd == FSCONFIG_SET_FLAG) {
        char name[16];
        int64_t rc = lx_cstr(key, name, sizeof name);
        if (rc < 0)
            return rc;
        if (!strcmp(name, "ro"))
            readonly = 1;
        else if (!strcmp(name, "rw"))
            readonly = 0;
        else
            return -L_ENOTSUP;
    } else if (cmd != FSCONFIG_CMD_RECONFIGURE) {
        return cmd == FSCONFIG_CMD_CREATE || cmd == FSCONFIG_CMD_CREATE_EXCL ? -L_EBUSY : -L_ENOTSUP;
    }
    object_lock(&ctx->lock);
    int64_t rc = 0;
    if (ctx->failed) {
        rc = -L_EBUSY;
    } else if (cmd == FSCONFIG_SET_FLAG) {
        ctx->readonly = readonly;
    } else {
        if (!lx_cred_capable(CAP_SYS_ADMIN)) {
            rc = -L_EPERM;
        } else {
            lx_mutex_lock(&lx_big);
            rc = lx_mnt_reconfigure_memory_fs(ctx->picked_id, ctx->picked_table, ctx->readonly);
            lx_mutex_unlock(&lx_big);
        }
        ctx->failed = rc < 0;
        ctx->readonly = -1;
    }
    object_unlock(&ctx->lock);
    return rc;
}

/** @brief Validates the command and applies the supported memory-filesystem context options. */
static int64_t sys_fsconfig(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int fd = (int32_t)a[0];
    uint32_t cmd = (uint32_t)a[1];
    uint64_t key = a[2], value = a[3];
    int aux = (int32_t)a[4];
    if (fd < 0)
        return -L_EINVAL;
    switch (cmd) {
    case FSCONFIG_SET_FLAG:
        if (!key || value || aux)
            return -L_EINVAL;
        break;
    case FSCONFIG_SET_STRING:
        if (!key || !value || aux)
            return -L_EINVAL;
        break;
    case FSCONFIG_SET_BINARY:
        if (!key || !value || aux <= 0 || aux > (int)FSCONFIG_BINARY_MAX)
            return -L_EINVAL;
        break;
    case FSCONFIG_SET_PATH:
    case FSCONFIG_SET_PATH_EMPTY:
        if (!key || !value || (aux != L_AT_FDCWD && aux < 0))
            return -L_EINVAL;
        break;
    case FSCONFIG_SET_FD:
        if (!key || value || aux < 0)
            return -L_EINVAL;
        break;
    case FSCONFIG_CMD_CREATE:
    case FSCONFIG_CMD_RECONFIGURE:
    case FSCONFIG_CMD_CREATE_EXCL:
        if (key || value || aux)
            return -L_EINVAL;
        break;
    default:
        return -L_ENOTSUP;
    }
    void *object = NULL;
    int64_t rc = lx_fd_get_object(fd, LX_FD_FS_CONTEXT, &object);
    if (rc < 0)
        return rc;
    fs_context *ctx = object;
    return ctx->picked_id ? context_reconfigure(ctx, cmd, key) : context_config(ctx, cmd, key, value);
}

static int64_t sys_fsmount(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[1], attr = (uint32_t)a[2];
    if (flags & ~(uint32_t)FSMOUNT_CLOEXEC)
        return -L_EINVAL;
    if (!lx_cred_capable(CAP_SYS_ADMIN))
        return refused();
    if (attr & ~(uint32_t)FSMOUNT_ATTR_FLAGS)
        return -L_EINVAL;
    void *object = NULL;
    int64_t rc = lx_fd_get_object((int32_t)a[0], LX_FD_FS_CONTEXT, &object);
    if (rc < 0)
        return rc;
    fs_context *ctx = object;
    object_lock(&ctx->lock);
    if (!ctx->ready || ctx->taken || ctx->picked_id) {
        rc = ctx->taken || ctx->picked_id ? -L_EBUSY : -L_EINVAL;
        object_unlock(&ctx->lock);
        return rc;
    }
    int backing = -1;
    detached_mount *mount = hio_shared_alloc(detached_size(), &backing);
    if (!mount) {
        object_unlock(&ctx->lock);
        return -L_ENOMEM;
    }
    rc = lx_mnt_new_detached(ctx->ramfs, ctx->mode, attr, mount->snapshot);
    if (rc < 0) {
        detached_destroy(mount);
        if (backing >= 0)
            hio_close(backing);
        object_unlock(&ctx->lock);
        return rc;
    }
    rc = lx_fd_install_object(LX_FD_DETACHED_MOUNT, mount, detached_destroy, (flags & FSMOUNT_CLOEXEC) != 0, backing, 0);
    if (rc >= 0)
        ctx->taken = true;
    object_unlock(&ctx->lock);
    return rc;
}

static int64_t named_mount_text(int32_t dirfd, const char *text, bool follow, char guest[PATH_CAP], bool *directory)
{
    char path[PATH_CAP], host[PATH_CAP];
    int64_t rc;
    if (!text[0])
        return -L_ENOENT;
    const char *start = text;
    if (text[0] != '/' && dirfd != L_AT_FDCWD) {
        int h = lx_host_fd(dirfd);
        if (h < 0)
            return -L_EBADF;
        l_stat st;
        if ((rc = hio_fstat(h, &st)) < 0)
            return rc;
        if ((st.st_mode & L_S_IFMT) != L_S_IFDIR)
            return -L_ENOTDIR;
        char base[PATH_CAP];
        if ((rc = lx_fd_guest_dir(dirfd, base, sizeof base)) < 0)
            return rc;
        int n = snprintf(path, sizeof path, "%s%s%s", base, base[0] == '/' && !base[1] ? "" : "/", text);
        if (n < 0 || (size_t)n >= sizeof path)
            return -L_ENAMETOOLONG;
        start = path;
    }
    rc = lx_mnt_resolve(start, follow, guest, host, sizeof host);
    if (rc < 0)
        return rc;
    l_stat st;
    rc = hio_stat(HIO_CWD, host, !follow, &st);
    if (rc == 0 && directory)
        *directory = (st.st_mode & L_S_IFMT) == L_S_IFDIR;
    return rc;
}

static int64_t named_mount_path(int32_t dirfd, uint64_t addr, bool follow, char guest[PATH_CAP], bool *directory)
{
    char text[PATH_CAP];
    int64_t rc = lx_cstr(addr, text, sizeof text);
    return rc < 0 ? rc : named_mount_text(dirfd, text, follow, guest, directory);
}

int64_t lx_open_tree_clone(int32_t dirfd, uint64_t addr, bool follow, bool cloexec, bool recursive, bool empty)
{
    if (!lx_cred_capable(CAP_SYS_ADMIN))
        return refused();
    int64_t rc = lx_mnt_activate();
    if (rc < 0)
        return rc;
    char path[PATH_CAP], text[PATH_CAP];
    rc = lx_cstr(addr, text, sizeof text);
    if (rc < 0)
        return rc;
    rc = named_mount_text(dirfd, !*text && empty ? "." : text, follow, path, NULL);
    if (rc < 0)
        return rc;
    int backing = -1;
    detached_mount *mount = hio_shared_alloc(detached_size(), &backing);
    if (!mount)
        return -L_ENOMEM;
    rc = lx_mnt_clone_tree(path, recursive, mount->snapshot);
    if (rc < 0) {
        detached_destroy(mount);
        if (backing >= 0)
            hio_close(backing);
        return rc;
    }
    return lx_fd_install_object(LX_FD_DETACHED_MOUNT, mount, detached_destroy, cloexec, backing, 0);
}

/** @brief Attaches a detached mount once, or leaves it detached if the target fails. */
static int64_t attach_detached(const uint64_t a[6], bool follow_target)
{
    char source[PATH_CAP];
    int64_t rc = lx_cstr(a[1], source, sizeof source);
    if (rc < 0)
        return rc;
    if (source[0])
        return refused();
    void *object = NULL;
    rc = lx_fd_get_object((int32_t)a[0], LX_FD_DETACHED_MOUNT, &object);
    if (rc < 0)
        return rc;
    if ((rc = lx_mnt_activate()) < 0)
        return rc;
    char target[PATH_CAP];
    bool directory = false;
    rc = named_mount_path((int32_t)a[2], a[3], follow_target, target, &directory);
    if (rc < 0)
        return rc;
    if (!directory)
        return -L_EINVAL;
    detached_mount *mount = object;
    object_lock(&mount->lock);
    if (lx_detached_id(mount)) {
        object_unlock(&mount->lock);
        return -L_EINVAL;
    }
    rc = lx_mnt_attach_clone(mount->snapshot, target, &mount->attached_id);
    object_unlock(&mount->lock);
    return rc;
}

/** @brief Moves an attached mount by path or attaches a detached mount by descriptor. */
static int64_t sys_move_mount(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (!lx_cred_capable(CAP_SYS_ADMIN))
        return refused();
    uint32_t flags = (uint32_t)a[4];
    if (flags & ~(uint32_t)MOVE_MOUNT_FLAGS)
        return -L_EINVAL;
    if ((flags & MOVE_MOUNT_F_EMPTY_PATH) && !(flags & ~(uint32_t)(MOVE_MOUNT_F_EMPTY_PATH | MOVE_MOUNT_T_SYMLINKS)))
        return attach_detached(a, (flags & MOVE_MOUNT_T_SYMLINKS) != 0);
    if (flags)
        return refused();
    int32_t fromfd = (int32_t)a[0], tofd = (int32_t)a[2];
    char from[PATH_CAP], to[PATH_CAP];
    int64_t rc;
    if (!lx_mnt_active()) {
        int dir;
        if ((rc = lookup(fromfd, a[1], false, false, false, from, &dir)) < 0 ||
            (rc = lookup(tofd, a[3], false, false, false, to, &dir)) < 0)
            return rc;
        return -L_EINVAL;
    }
    bool from_dir = false, to_dir = false;
    if ((rc = named_mount_path(fromfd, a[1], false, from, &from_dir)) < 0 ||
        (rc = named_mount_path(tofd, a[3], false, to, &to_dir)) < 0)
        return rc;
    if (from_dir != to_dir)
        return -L_ENOTDIR;
    return lx_mnt_move(from, to);
}

static int64_t set_fd_attrs(int fd, uint64_t path, uint32_t set, uint32_t clear, bool recursive)
{
    char first;
    if (!lx_get(&first, path, 1))
        return -L_EFAULT;
    if (first)
        return refused();
    const lx_fd *file = lx_io_fd(fd);
    if (file && file->host >= 0) {
        if (recursive)
            return refused();
        return file->at_mount_root ? lx_mnt_set_basic_attrs_by_id(file->mount_id, set, clear) : -L_EINVAL;
    }
    void *data = NULL;
    int64_t rc = lx_fd_get_object(fd, LX_FD_DETACHED_MOUNT, &data);
    if (rc < 0)
        return rc;
    detached_mount *mount = data;
    object_lock(&mount->lock);
    if (lx_detached_id(mount))
        rc = refused();
    else
        lx_mnt_clone_set_attrs(mount->snapshot, set, clear, recursive);
    object_unlock(&mount->lock);
    return rc;
}

/** @brief mount_setattr(2): the flags, the size, the privilege, then the attributes and the path. */
static int64_t sys_mount_setattr(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t flags = (uint32_t)a[2];
    uint64_t size = a[4];
    if (flags & ~(uint32_t)(AT_EMPTY | AT_RECURSIVE | AT_NOFOLLOW | AT_NO_AUTOMOUNT))
        return -L_EINVAL;
    if (size > L_PAGE)
        return -L_E2BIG;
    if (size < MOUNT_ATTR_SIZE0)
        return -L_EINVAL;
    if (!lx_cred_capable(CAP_SYS_ADMIN) || (flags && flags != AT_EMPTY && flags != (AT_EMPTY | AT_RECURSIVE)))
        return refused();
    uint64_t attr[4];
    if (!lx_get_u64s(a[3], attr, 4))
        return -L_EFAULT;
    if (size > MOUNT_ATTR_SIZE0) {
        uint8_t extra[L_PAGE - MOUNT_ATTR_SIZE0];
        size_t n = (size_t)size - MOUNT_ATTR_SIZE0;
        if (!lx_get(extra, a[3] + MOUNT_ATTR_SIZE0, n))
            return -L_EFAULT;
        for (size_t i = 0; i < n; ++i)
            if (extra[i])
                return -L_E2BIG;
    }
    uint64_t changed = attr[0] | attr[1];
    if (changed & ~UINT64_C(0x003000ff))
        return -L_EINVAL;
    if (attr[2] || (changed & ~(uint64_t)(LX_MS_RDONLY | LX_MS_NOSUID | LX_MS_NODEV | LX_MS_NOEXEC)))
        return refused();
    int32_t dirfd = (int32_t)a[0];
    if (flags & AT_EMPTY)
        return set_fd_attrs(dirfd, a[1], (uint32_t)attr[0], (uint32_t)attr[1], (flags & AT_RECURSIVE) != 0);
    char path[PATH_CAP];
    int64_t rc;
    if (!lx_mnt_active()) {
        int dir;
        rc = lookup(dirfd, a[1], true, false, false, path, &dir);
        return rc < 0 ? rc : -L_EINVAL;
    }
    rc = named_mount_path(dirfd, a[1], true, path, NULL);
    return rc < 0 ? rc : lx_mnt_set_basic_attrs(path, (uint32_t)attr[0], (uint32_t)attr[1]);
}

/** @brief The file systems sysfs lists when the host kernel does not say: the ones a guest meets through the runtime. */
static const char FALLBACK_FS[] = "sysfs\0tmpfs\0proc\0devtmpfs\0devpts\0ext4\0";

/** @brief The registered file system names, NUL-separated, into buf: how many. */
static int fs_list(char *buf, size_t cap)
{
    int64_t n = hmt_filesystems(buf, cap);
    if (n > 0)
        return (int)n;
    memcpy(buf, FALLBACK_FS, sizeof FALLBACK_FS);
    return 6;
}

/** @brief The i-th name of the list in buf of n names, or NULL. */
static const char *fs_name(const char *buf, int n, int i)
{
    if (i < 0 || i >= n)
        return NULL;
    while (i--)
        buf += strlen(buf) + 1;
    return buf;
}

int64_t lx_fs_sysfs(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char list[FS_LIST_CAP];
    int n = fs_list(list, sizeof list);
    switch ((int32_t)a[0]) {
    case 1: {
        char name[256];
        int64_t rc = lx_cstr(a[1], name, sizeof name);
        if (rc < 0)
            return rc;
        for (int i = 0; i < n; i++)
            if (!strcmp(fs_name(list, n, i), name))
                return i;
        return -L_EINVAL;
    }
    case 2: {
        const char *name = fs_name(list, n, (int)(uint32_t)a[1]);
        if (!name || a[1] > 0x7fffffffu)
            return -L_EINVAL;
        return lx_put(a[2], name, strlen(name) + 1) ? 0 : -L_EFAULT;
    }
    case 3:
        return n;
    default:
        return -L_EINVAL;
    }
}

enum {
    Q_SUBCMD_SHIFT = 8,
    Q_TYPE_MASK = 0xff,
    Q_TYPES = 3,
    Q_SYNC = 0x800001,
    Q_QUOTAON = 0x800002,
    Q_QUOTAOFF = 0x800003,
    Q_GETFMT = 0x800004,
    Q_GETINFO = 0x800005,
    Q_SETINFO = 0x800006,
    Q_GETQUOTA = 0x800007,
    Q_SETQUOTA = 0x800008,
    Q_GETNEXTQUOTA = 0x800009,
    Q_XQUOTA = 'X' << 8,
    Q_XGETQSTAT = Q_XQUOTA + 5,
    Q_XQUOTASYNC = Q_XQUOTA + 7,
    Q_XGETQSTATV = Q_XQUOTA + 8,
    Q_XGETNEXTQUOTA = Q_XQUOTA + 9,
    Q_FMT_BYTES = 4,
    Q_INFO_BYTES = 24,
    Q_DQBLK_BYTES = 72,
    Q_NEXTDQBLK_BYTES = 76,
    CAP_SYS_ADMIN_Q = 21,
    S_IFBLK_ = 0060000,
    L_ENOTBLK_ = 15,
};

/** @brief Whether quotactl subcommand cmd on id needs CAP_SYS_ADMIN, as check_quotactl_permission decides: the reads of one's own quota, the format, the info and sync are open to all. */
static bool quota_needs_admin(uint32_t cmd, int32_t id, uint32_t type)
{
    switch (cmd) {
    case Q_GETFMT:
    case Q_SYNC:
    case Q_GETINFO:
    case Q_XGETQSTAT:
    case Q_XGETQSTATV:
    case Q_XQUOTASYNC:
        return false;
    case Q_GETQUOTA:
    case Q_XQUOTA + 3:
        if ((type == 0 && (uint32_t)id == lx_cred_cur()->euid) || (type == 1 && (uint32_t)id == lx_cred_cur()->egid))
            return false;
        return true;
    default:
        return true;
    }
}

/** @brief How many bytes the buffer of quotactl subcommand cmd holds, or -1 for one the host's layout fills that relift passes as is (the buffer is in guest memory either way). */
static int64_t quota_bytes(uint32_t cmd)
{
    switch (cmd) {
    case Q_GETFMT: return Q_FMT_BYTES;
    case Q_GETINFO:
    case Q_SETINFO: return Q_INFO_BYTES;
    case Q_GETQUOTA:
    case Q_SETQUOTA: return Q_DQBLK_BYTES;
    case Q_GETNEXTQUOTA: return Q_NEXTDQBLK_BYTES;
    default: return 0;
    }
}

/** @brief Whether quotactl subcommand cmd only reads: the queries and the syncs, which may run on the host. Every other one changes quotas and never reaches it. */
static bool quota_read(uint32_t cmd)
{
    switch (cmd) {
    case Q_SYNC:
    case Q_GETFMT:
    case Q_GETINFO:
    case Q_GETQUOTA:
    case Q_GETNEXTQUOTA:
    case Q_XGETQSTAT:
    case Q_XGETQSTATV:
    case Q_XQUOTASYNC:
    case Q_XQUOTA + 3:
    case Q_XGETNEXTQUOTA:
        return true;
    default:
        return false;
    }
}

/** @brief The known quotactl subcommands that change quotas (on, off, set quota, set info and their XFS forms). */
static bool quota_write(uint32_t cmd) { return cmd == Q_QUOTAON || cmd == Q_QUOTAOFF || cmd == Q_SETINFO || cmd == Q_SETQUOTA || (cmd >= Q_XQUOTA + 1 && cmd <= Q_XQUOTA + 4 && cmd != Q_XQUOTA + 3) || cmd == Q_XQUOTA + 6; }

/** @brief A quota read on the host: a host without Linux quotas answers as the kernel does for a file system whose quotas are off (ESRCH). */
static int64_t quota_host(int64_t rc) { return rc == -L_ENOSYS ? -L_ESRCH : rc; }

/** @brief What a quotactl subcommand that is not a read gets after the permission check: a change of quotas is refused (EPERM, the host's quotas are not the guest's to change); an unknown one is EINVAL, as the kernel answers a privileged caller. */
static int64_t quota_refused(uint32_t cmd) { return quota_write(cmd) ? -L_EPERM : -L_EINVAL; }

/** @brief The guest buffer of a quotactl call: a host pointer to it after checking it holds the subcommand's bytes, or NULL with *rc -EFAULT. */
static void *quota_buf(uint8_t *mem, uint32_t cmd, uint64_t addr, int64_t *rc)
{
    int64_t n = quota_bytes(cmd);
    *rc = 0;
    if (n <= 0 || !addr)
        return addr && lx_ok(addr, 1, RL_VM_R) ? mem + addr : NULL;
    if (!lx_ok(addr, (uint64_t)n, RL_VM_R | RL_VM_W)) {
        *rc = -L_EFAULT;
        return NULL;
    }
    return mem + addr;
}

/** @brief quotactl(2): the type, Q_SYNC without a device, the device path (a block device: ENOTBLK otherwise), then the permission and the host. */
static int64_t sys_quotactl(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    uint32_t full = (uint32_t)a[0], cmd = full >> Q_SUBCMD_SHIFT, type = full & Q_TYPE_MASK;
    int32_t id = (int32_t)a[2];
    if (type >= Q_TYPES)
        return -L_EINVAL;
    if (!a[1]) {
        if (cmd == Q_SYNC)
            return 0;
        return -L_ENODEV;
    }
    char hp[PATH_CAP];
    int dir;
    int64_t rc = lookup(L_AT_FDCWD, a[1], true, false, false, hp, &dir);
    if (rc < 0)
        return rc;
    l_stat st;
    if ((rc = hio_stat(dir, hp, false, &st)) < 0)
        return rc;
    if ((st.st_mode & L_S_IFMT) != S_IFBLK_)
        return -L_ENOTBLK_;
    if (quota_needs_admin(cmd, id, type) && !lx_cred_capable(CAP_SYS_ADMIN_Q))
        return -L_EPERM;
    if (!quota_read(cmd))
        return quota_refused(cmd);
    void *buf = quota_buf(mem, cmd, a[3], &rc);
    if (rc < 0)
        return rc;
    return quota_host(hmt_quota_read(full, dir, hp, id, buf));
}

/** @brief quotactl_fd(2): the descriptor, the type, then the permission and the host. */
static int64_t sys_quotactl_fd(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    int h = lx_host_fd((int32_t)a[0]);
    if (h < 0)
        return -L_EBADF;
    uint32_t full = (uint32_t)a[1], cmd = full >> Q_SUBCMD_SHIFT, type = full & Q_TYPE_MASK;
    int32_t id = (int32_t)a[2];
    if (type >= Q_TYPES)
        return -L_EINVAL;
    if (quota_needs_admin(cmd, id, type) && !lx_cred_capable(CAP_SYS_ADMIN_Q))
        return -L_EPERM;
    if (!quota_read(cmd))
        return quota_refused(cmd);
    int64_t rc;
    void *buf = quota_buf(mem, cmd, a[3], &rc);
    if (rc < 0)
        return rc;
    return quota_host(hmt_quota_read_fd(h, full, id, buf));
}

/** @brief Writes st as i386's struct statfs, 32-bit words: -EOVERFLOW for a count that does not fit, as do_statfs_native gives it. */
static int64_t put_statfs32(uint64_t addr, int64_t rc, const l_statfs *st)
{
    if (rc < 0)
        return rc;
    uint64_t wide = st->f_blocks | st->f_bfree | st->f_bavail | (uint64_t)st->f_bsize | (uint64_t)st->f_frsize;
    if (wide >> 32)
        return -L_EOVERFLOW;
    if (st->f_files != UINT64_MAX && (st->f_files >> 32))
        return -L_EOVERFLOW;
    if (st->f_ffree != UINT64_MAX && (st->f_ffree >> 32))
        return -L_EOVERFLOW;
    const uint32_t w[16] = {
        (uint32_t)st->f_type, (uint32_t)st->f_bsize, (uint32_t)st->f_blocks, (uint32_t)st->f_bfree, (uint32_t)st->f_bavail, (uint32_t)st->f_files, (uint32_t)st->f_ffree, (uint32_t)st->f_fsid[0],
        (uint32_t)st->f_fsid[1], (uint32_t)st->f_namelen, (uint32_t)st->f_frsize, (uint32_t)st->f_flags, 0, 0, 0, 0,
    };
    return lx_put_u32s(addr, w, 16) ? 0 : -L_EFAULT;
}

int64_t lx_fs_statfs32(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    l_statfs st;
    return put_statfs32(a[1], lx_statfs_path(a[0], &st), &st);
}

int64_t lx_fs_fstatfs32(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    l_statfs st;
    return put_statfs32(a[1], lx_statfs_fd((int)a[0], &st), &st);
}

lx_sys_fn *lx_sys_mount_call(uint32_t nr)
{
    switch (nr) {
    case NR_mount: return sys_mount;
    case NR_umount2: return sys_umount2;
    case NR_pivot_root: return sys_pivot_root;
    case NR_swapon: return sys_swapon;
    case NR_swapoff: return sys_swapoff;
    case NR_fsopen: return sys_fsopen;
    case NR_fspick: return sys_fspick;
    case NR_fsconfig: return sys_fsconfig;
    case NR_fsmount: return sys_fsmount;
    case NR_move_mount: return sys_move_mount;
    case NR_mount_setattr: return sys_mount_setattr;
    case NR_quotactl: return sys_quotactl;
    case NR_quotactl_fd: return sys_quotactl_fd;
    default: return NULL;
    }
}
