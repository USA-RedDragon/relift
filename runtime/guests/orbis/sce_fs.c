/**
 * @file sce_fs.c
 * @brief SCE libkernel filesystem imports over a pinned, read-only app0.
 *
 * orbkit-dev/orbdata 6f2b24249767, names/libkernel.yaml identifies the BSD
 * stat/fstat wrappers. Use the pre-inode64 amd64 record (FreeBSD 9
 * sys/sys/{stat,_types}.h and sys/amd64/include/_types.h), not host stat.
 */
#include "orbis_int.h"
#include "hle_handlers.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#else
#include <sys/statvfs.h>
#include <unistd.h>
#endif

#define FS_GUEST_PATH 255u
#include "fs_host.h"

enum {
    PATH_BYTES = 1024, STAT_BYTES = 120,
    FB_O_ACCMODE = 3, FB_O_NONBLOCK = 4, FB_O_APPEND = 8,
    FB_O_NOFOLLOW = 0x100, FB_O_CREAT = 0x200, FB_O_TRUNC = 0x400, FB_O_EXCL = 0x800,
    FB_O_DIRECTORY = 0x20000, FB_O_CLOEXEC = 0x100000,
    FB_ELOOP = 62,
};

static pthread_mutex_t g_mount_lock = PTHREAD_MUTEX_INITIALIZER;
static fs_handle g_root = FS_HANDLE_INVALID;

void rl_orbis_sce_fs_mount(const char *app0)
{
    pthread_mutex_lock(&g_mount_lock);
    if (g_root != FS_HANDLE_INVALID)
        fs_host_close(g_root);
    g_root = app0 ? fs_host_root(app0) : FS_HANDLE_INVALID;
    pthread_mutex_unlock(&g_mount_lock);
}


static int guest_errno(int e)
{
#ifdef ELOOP
    if (e == ELOOP)
        return FB_ELOOP;
#endif
    return rl_orbis_errno_from_host(e);
}

static int named_error(const char *api, const char *reason, int e)
{
    fprintf(stderr, "orbis: %s: %s\n", api, reason);
    return e;
}

static int copy_guest_path(uint64_t addr, char path[PATH_BYTES], const char *api)
{
    for (size_t i = 0; i < PATH_BYTES; i++) {
        if (!addr || addr + i < addr || !rl_orbis_guest_accessible(addr + i, 1, RL_VM_R) ||
            !rl_orbis_read(addr + i, path + i, 1))
            return RL_ORBIS_EFAULT;
        if (!path[i])
            return 0;
    }
    return named_error(api, "path too long", RL_ORBIS_ENAMETOOLONG);
}

static bool is_app0(const char path[PATH_BYTES])
{
    return !strncmp(path, "/app0", 5) && (path[5] == 0 || path[5] == '/');
}

static int read_path(uint64_t addr, char path[PATH_BYTES], const char *api)
{
    int e = copy_guest_path(addr, path, api);
    if (e || is_app0(path))
        return e;
    return named_error(api, "unsupported path", RL_ORBIS_ENOENT);
}

static int resolve(char path[PATH_BYTES], const char *api, fs_handle *out, const char **leaf, bool *directory)
{
    *directory = false;
    for (const char *p = path + 5; *p;) {
        const char *start = ++p;
        while (*p && *p != '/')
            p++;
        size_t len = (size_t)(p - start);
        if (len > FS_GUEST_PATH)
            return named_error(api, "component too long", RL_ORBIS_ENAMETOOLONG);
        if ((len == 2 && !memcmp(start, "..", len)) || memchr(start, '\\', len) || memchr(start, ':', len))
            return named_error(api, "unsupported path component", RL_ORBIS_EACCES);
    }
    pthread_mutex_lock(&g_mount_lock);
    fs_handle dir = g_root == FS_HANDLE_INVALID ? FS_HANDLE_INVALID : fs_host_directory(g_root, ".");
    int e = g_root == FS_HANDLE_INVALID ? RL_ORBIS_ENOENT : guest_errno(errno);
    pthread_mutex_unlock(&g_mount_lock);
    if (dir == FS_HANDLE_INVALID)
        return e;
    char *p = path + 5;
    while (*p == '/')
        p++;
    while (*p) {
        char *sep = strchr(p, '/');
        if (sep) {
            *sep++ = 0;
            while (*sep == '/')
                sep++;
        }
        if (!strcmp(p, ".")) {
            if (!sep)
                break;
        } else {
            if (!sep || !*sep) {
                *out = dir;
                *leaf = p;
                *directory = sep != NULL;
                return 0;
            }
            fs_handle next = fs_host_directory(dir, p);
            e = guest_errno(errno);
            fs_host_close(dir);
            if (next == FS_HANDLE_INVALID)
                return e;
            dir = next;
        }
        p = sep;
    }
    *out = dir;
    *leaf = ".";
    *directory = true;
    return 0;
}

static void put16(uint8_t *p, uint16_t v) { memcpy(p, &v, sizeof v); }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, sizeof v); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, sizeof v); }

#ifdef _WIN32
static int copy_stat(fs_handle h, uint8_t b[STAT_BYTES], bool path)
{
    BY_HANDLE_FILE_INFORMATION st;
    if (!GetFileInformationByHandle(h, &st))
        return guest_errno(fs_win_error(GetLastError()));
    bool dir = (st.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (path && (st.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return RL_ORBIS_EACCES;
    put32(b, st.dwVolumeSerialNumber);
    put32(b + 4, st.nFileIndexLow);
    put16(b + 8, dir ? 040555 : 0100444);
    put16(b + 10, (uint16_t)st.nNumberOfLinks);
    put64(b + 24, fs_win_time(st.ftLastAccessTime));
    put64(b + 40, fs_win_time(st.ftLastWriteTime));
    put64(b + 72, (uint64_t)st.nFileSizeHigh << 32 | st.nFileSizeLow);
    put64(b + 104, fs_win_time(st.ftCreationTime));
    return 0;
}

static int copy_path_stat(fs_handle parent, const char *leaf, uint8_t b[STAT_BYTES])
{
    if (!strcmp(leaf, "."))
        return copy_stat(parent, b, true);
    fs_handle h;
    if (fs_win_open(parent, leaf, FILE_READ_ATTRIBUTES, FILE_OPEN, 0, &h))
        return guest_errno(errno);
    int e = copy_stat(h, b, true);
    fs_host_close(h);
    return e;
}

static fs_handle fd_handle(int h) { return (fs_handle)_get_osfhandle(h); }
#else
static int put_stat(const struct stat *st, uint8_t b[STAT_BYTES], bool path)
{
    if (path && !(S_ISDIR(st->st_mode) || S_ISREG(st->st_mode)))
        return S_ISLNK(st->st_mode) ? FB_ELOOP : RL_ORBIS_EACCES;
    put32(b, (uint32_t)st->st_dev);
    put32(b + 4, (uint32_t)st->st_ino);
    put16(b + 8, (uint16_t)st->st_mode);
    put16(b + 10, (uint16_t)st->st_nlink);
    put32(b + 12, (uint32_t)st->st_uid);
    put32(b + 16, (uint32_t)st->st_gid);
    put32(b + 20, (uint32_t)st->st_rdev);
    put64(b + 24, (uint64_t)st->st_atime);
    put64(b + 40, (uint64_t)st->st_mtime);
    put64(b + 56, (uint64_t)st->st_ctime);
#if defined(__APPLE__)
    put64(b + 32, (uint64_t)st->st_atimespec.tv_nsec);
    put64(b + 48, (uint64_t)st->st_mtimespec.tv_nsec);
    put64(b + 64, (uint64_t)st->st_ctimespec.tv_nsec);
    put64(b + 104, (uint64_t)st->st_birthtimespec.tv_sec);
    put64(b + 112, (uint64_t)st->st_birthtimespec.tv_nsec);
#else
    put64(b + 32, (uint64_t)st->st_atim.tv_nsec);
    put64(b + 48, (uint64_t)st->st_mtim.tv_nsec);
    put64(b + 64, (uint64_t)st->st_ctim.tv_nsec);
#endif
    put64(b + 72, (uint64_t)st->st_size);
    put64(b + 80, (uint64_t)st->st_blocks);
    put32(b + 88, (uint32_t)st->st_blksize);
    return 0;
}

static int copy_stat(fs_handle h, uint8_t b[STAT_BYTES], bool path)
{
    struct stat st;
    return fstat(h, &st) ? guest_errno(errno) : put_stat(&st, b, path);
}

static int copy_path_stat(fs_handle parent, const char *leaf, uint8_t b[STAT_BYTES])
{
    struct stat st;
    return fstatat(parent, leaf, &st, AT_SYMLINK_NOFOLLOW) ? guest_errno(errno) : put_stat(&st, b, true);
}

static fs_handle fd_handle(int h) { return h; }
#endif

static unsigned stat_type(const uint8_t b[STAT_BYTES])
{
    uint16_t mode;
    memcpy(&mode, b + 8, sizeof mode);
    return mode & 0170000u;
}

static int open_directory(fs_handle parent, const char *leaf)
{
    fs_handle dir = fs_host_directory(parent, leaf);
    if (dir == FS_HANDLE_INVALID)
        return -1;
#ifdef _WIN32
    int h = _open_osfhandle((intptr_t)dir, _O_BINARY | _O_NOINHERIT | _O_RDONLY);
    if (h < 0)
        fs_host_close(dir);
    return h;
#else
    return dir;
#endif
}

typedef struct sce_dir {
    fs_iter iter;
    bool started, pending, eof;
    char name[FS_GUEST_PATH + 1];
} sce_dir;

static void drop_dir(void *data)
{
    sce_dir *d = data;
    if (d->started)
        fs_iter_end(&d->iter);
    free(d);
}

static int read_only_path(uint64_t addr, const char *api)
{
    char path[PATH_BYTES];
    int e = copy_guest_path(addr, path, api);
    if (e)
        return e;
    if (!is_app0(path))
        rl_orbis_stop("orbis-fs", "%s: no writable guest mount registered", api);
    fs_handle parent;
    const char *leaf;
    bool directory;
    e = resolve(path, api, &parent, &leaf, &directory);
    if (!e)
        fs_host_close(parent);
    return e;
}

static int refuse_app0_write(rl_orbis_call *k, const char *api, bool rename, bool utimes)
{
    int e = read_only_path(k->a[0], api);
    if (!e && rename)
        e = read_only_path(k->a[1], api);
    if (!e && utimes && k->a[1]) {
        uint8_t times[32];
        if (!rl_orbis_guest_accessible(k->a[1], sizeof times, RL_VM_R) || !rl_orbis_read(k->a[1], times, sizeof times))
            e = RL_ORBIS_EFAULT;
        else if (rl_ld64(times, 8) > 999999 || rl_ld64(times, 24) > 999999)
            e = RL_ORBIS_EINVAL;
    }
    return e ? e : named_error(api, "app0 is read-only", RL_ORBIS_EROFS);
}

uint64_t h_sceKernelUnlink(rl_orbis_call *k) { return rl_orbis_sce_error(refuse_app0_write(k, "sceKernelUnlink", false, false)); }
uint64_t h_sceKernelRename(rl_orbis_call *k) { return rl_orbis_sce_error(refuse_app0_write(k, "sceKernelRename", true, false)); }
uint64_t h_sceKernelUtimes(rl_orbis_call *k) { return rl_orbis_sce_error(refuse_app0_write(k, "sceKernelUtimes", false, true)); }
uint64_t h_sceKernelMkdir(rl_orbis_call *k) { return rl_orbis_sce_error(refuse_app0_write(k, "sceKernelMkdir", false, false)); }
uint64_t h_sceKernelRmdir(rl_orbis_call *k) { return rl_orbis_sce_error(refuse_app0_write(k, "sceKernelRmdir", false, false)); }
uint64_t h_rmdir(rl_orbis_call *k) { return rl_orbis_fail(refuse_app0_write(k, "rmdir", false, false)); }
uint64_t h_unlink(rl_orbis_call *k) { return rl_orbis_fail(refuse_app0_write(k, "unlink", false, false)); }

uint64_t h_sceKernelOpen(rl_orbis_call *k)
{
    const char *api = "sceKernelOpen";
    char path[PATH_BYTES];
    int e = read_path(k->a[0], path, api);
    if (e)
        return rl_orbis_sce_error(e);
    unsigned flags = (uint32_t)k->a[1];
    const unsigned write = FB_O_ACCMODE | FB_O_APPEND | FB_O_CREAT | FB_O_TRUNC;
    const unsigned known = write | FB_O_EXCL | FB_O_NONBLOCK | FB_O_DIRECTORY | FB_O_CLOEXEC | FB_O_NOFOLLOW;
    if ((flags & FB_O_ACCMODE) == FB_O_ACCMODE || (flags & ~known) ||
        ((flags & FB_O_EXCL) && !(flags & FB_O_CREAT)))
        return rl_orbis_sce_error(named_error(api, "unsupported open flags", RL_ORBIS_EINVAL));
    if (flags & write)
        return rl_orbis_sce_error(named_error(api, "app0 is read-only", RL_ORBIS_EROFS));
    fs_handle parent;
    const char *leaf;
    bool directory;
    e = resolve(path, api, &parent, &leaf, &directory);
    if (e)
        return rl_orbis_sce_error(e);
    uint8_t b[STAT_BYTES] = { 0 };
    e = copy_path_stat(parent, leaf, b);
    int h = -1;
    if (!e && stat_type(b) == 040000)
        h = open_directory(parent, leaf);
    else if (!e && (directory || (flags & FB_O_DIRECTORY)))
        e = RL_ORBIS_ENOTDIR;
    else if (!e)
        h = fs_host_file(parent, leaf, O_RDONLY);
    if (!e && h < 0)
        e = guest_errno(errno);
    fs_host_close(parent);
    if (e)
        return rl_orbis_sce_error(e);
    e = copy_stat(fd_handle(h), b, true);
    if (!e && (directory || (flags & FB_O_DIRECTORY)) && stat_type(b) != 040000)
        e = RL_ORBIS_ENOTDIR;
    sce_dir *d = NULL;
    if (!e && stat_type(b) == 040000) {
        d = calloc(1, sizeof *d);
        if (!d)
            e = RL_ORBIS_ENOMEM;
    }
    int fd = e ? -1 : rl_orbis_fd_install(h, d, d ? drop_dir : NULL);
    if (fd < 0) {
        free(d);
        close(h);
        return rl_orbis_sce_error(e ? e : RL_ORBIS_EMFILE);
    }
    return (uint64_t)fd;
}

uint64_t h__open(rl_orbis_call *k)
{
    uint64_t rc = h_sceKernelOpen(k);
    return rc >= UINT64_C(0x80020000) ? rl_orbis_fail((int)(rc - UINT64_C(0x80020000))) : rc;
}

uint64_t h__close(rl_orbis_call *k) { return h_close(k); }

uint64_t h_sceKernelClose(rl_orbis_call *k)
{
    int e = rl_orbis_fd_close((int32_t)k->a[0]);
    return rl_orbis_sce_error(e);
}

static int path_stat(rl_orbis_call *k, const char *api)
{
    char path[PATH_BYTES];
    const char *leaf;
    fs_handle parent;
    bool directory;
    int e = read_path(k->a[0], path, api);
    if (!e)
        e = resolve(path, api, &parent, &leaf, &directory);
    if (e)
        return e;
    uint8_t b[STAT_BYTES] = { 0 };
    e = copy_path_stat(parent, leaf, b);
    fs_host_close(parent);
    if (!e && directory && stat_type(b) != 040000)
        e = RL_ORBIS_ENOTDIR;
    if (!e && (!rl_orbis_guest_accessible(k->a[1], sizeof b, RL_VM_W) || !rl_orbis_write(k->a[1], b, sizeof b)))
        e = RL_ORBIS_EFAULT;
    return e;
}

uint64_t h_sceKernelStat(rl_orbis_call *k)
{
    return rl_orbis_sce_error(path_stat(k, "sceKernelStat"));
}

uint64_t h_stat(rl_orbis_call *k)
{
    int e = path_stat(k, "stat");
    return e ? rl_orbis_fail(e) : 0;
}

uint64_t h_sceKernelFstat(rl_orbis_call *k)
{
    int h = rl_orbis_fd_dup((int32_t)k->a[0]);
    if (h < 0)
        return rl_orbis_sce_error(guest_errno(errno));
    uint8_t b[STAT_BYTES] = { 0 };
    int e = copy_stat(fd_handle(h), b, false);
    close(h);
    if (!e && (!rl_orbis_guest_accessible(k->a[1], sizeof b, RL_VM_W) || !rl_orbis_write(k->a[1], b, sizeof b)))
        e = RL_ORBIS_EFAULT;
    return rl_orbis_sce_error(e);
}

static int positional_handle(int fd)
{
#ifdef _WIN32
    HANDLE h = ReOpenFile(fd_handle(fd), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
    if (h == INVALID_HANDLE_VALUE) {
        errno = fs_win_error(GetLastError());
        return -1;
    }
    int independent = _open_osfhandle((intptr_t)h, _O_BINARY | _O_NOINHERIT | _O_RDONLY);
    if (independent < 0)
        CloseHandle(h);
    return independent;
#else
    return fd;
#endif
}

static int64_t positional_read(int fd, void *buf, size_t n, uint64_t offset)
{
#ifdef _WIN32
    if (_lseeki64(fd, (int64_t)offset, SEEK_SET) < 0)
        return -1;
    return read(fd, buf, (unsigned)n);
#else
    return pread(fd, buf, n, (off_t)offset);
#endif
}

static int64_t read_bytes(rl_orbis_call *k, bool positional, const char *api)
{
    uint64_t n = k->a[2], addr = k->a[1], done = 0, offset = positional ? k->a[3] : 0;
    if (n > INT64_MAX)
        return -named_error(api, "unsupported byte count", RL_ORBIS_EINVAL);
    if (positional && offset > INT64_MAX)
        return -RL_ORBIS_EINVAL;
    int h = rl_orbis_fd_dup((int32_t)k->a[0]);
    if (h < 0)
        return -guest_errno(errno);
    int e = 0;
    if (positional) {
        uint8_t st[STAT_BYTES] = { 0 };
        e = copy_stat(fd_handle(h), st, false);
        if (!e && stat_type(st) == 040000)
            e = RL_ORBIS_EISDIR;
        if (!e && stat_type(st) != 0100000)
            e = RL_ORBIS_ESPIPE;
        if (!e) {
            int independent = positional_handle(h);
            if (independent < 0)
                e = guest_errno(errno);
            else if (independent != h) {
                close(h);
                h = independent;
            }
        }
    }
    uint8_t buf[8192];
    if (!e && (n > SIZE_MAX || !rl_orbis_guest_accessible(addr, (size_t)n, RL_VM_W)))
        e = RL_ORBIS_EFAULT;
    while (!e && done < n) {
        size_t part = n - done < sizeof buf ? (size_t)(n - done) : sizeof buf;
        if (positional && done > INT64_MAX - offset)
            break;
        int64_t r = positional ? positional_read(h, buf, part, offset + done) : read(h, buf, part);
        if (r <= 0) {
            e = r < 0 ? guest_errno(errno) : 0;
            break;
        }
        if (!rl_orbis_write(addr + done, buf, (size_t)r)) {
            e = RL_ORBIS_EFAULT;
            break;
        }
        done += (uint64_t)r;
        if ((size_t)r < part || (!positional && (int32_t)k->a[0] < 3))
            break;
    }
    close(h);
    return done || !e ? (int64_t)done : -e;
}

static uint64_t sce_read(rl_orbis_call *k, bool positional, const char *api)
{
    int64_t n = read_bytes(k, positional, api);
    return n < 0 ? rl_orbis_sce_error((int)-n) : (uint64_t)n;
}

uint64_t h_sceKernelRead(rl_orbis_call *k) { return sce_read(k, false, "sceKernelRead"); }
uint64_t h_sceKernelPread(rl_orbis_call *k) { return sce_read(k, true, "sceKernelPread"); }

uint64_t h__read(rl_orbis_call *k)
{
    int64_t n = read_bytes(k, false, "_read");
    return n < 0 ? rl_orbis_fail((int)-n) : (uint64_t)n;
}

static int64_t read_dirents(int h, void *data, void *arg)
{
    sce_dir *d = data;
    rl_orbis_call *k = arg;
    size_t cap = (uint32_t)k->a[2], done = 0;
    uint64_t addr = k->a[1];
    if (!d)
        return -RL_ORBIS_ENOTDIR;
    if (!rl_orbis_guest_accessible(addr, cap, RL_VM_W))
        return -RL_ORBIS_EFAULT;
    fs_handle dir = fd_handle(h);
    if (!d->started) {
        if (fs_iter_start(dir, &d->iter))
            return -guest_errno(errno);
        d->started = true;
    }
    while (!d->eof) {
        if (!d->pending) {
            int result = fs_iter_next(dir, &d->iter, d->name);
            if (result < 0)
                return done ? (int64_t)done : -guest_errno(errno);
            if (!result) {
                d->eof = true;
                break;
            }
        }
        d->pending = false;
        if (!strcmp(d->name, ".") || !strcmp(d->name, "..") || strpbrk(d->name, "/\\:"))
            continue;
        uint8_t st[STAT_BYTES] = { 0 };
        if (copy_path_stat(dir, d->name, st))
            continue;
        size_t len = strlen(d->name);
        size_t bytes = 8 + ((len + 4) & ~(size_t)3);
        if (bytes > cap - done) {
            d->pending = true;
            return done ? (int64_t)done : -RL_ORBIS_EINVAL;
        }
        uint8_t record[8 + FS_GUEST_PATH + 1] = { 0 };
        memcpy(record, st + 4, 4);
        put16(record + 4, (uint16_t)bytes);
        record[6] = (uint8_t)(stat_type(st) >> 12);
        record[7] = (uint8_t)len;
        memcpy(record + 8, d->name, len);
        if (!rl_orbis_write(addr + done, record, bytes)) {
            d->pending = true;
            return done ? (int64_t)done : -RL_ORBIS_EFAULT;
        }
        done += bytes;
    }
    return (int64_t)done;
}

uint64_t h_sceKernelGetdents(rl_orbis_call *k)
{
    if ((uint32_t)k->a[2] > INT_MAX)
        return rl_orbis_sce_error(named_error("sceKernelGetdents", "unsupported byte count", RL_ORBIS_EINVAL));
    int64_t result = rl_orbis_fd_visit((int32_t)k->a[0], read_dirents, k);
    return result < 0 ? rl_orbis_sce_error((int)-result) : (uint64_t)result;
}

static int64_t seek_file(int h, void *dir, void *arg)
{
    const rl_orbis_call *k = arg;
    int whence;
    switch ((int32_t)k->a[2]) {
    case 0: whence = SEEK_SET; break;
    case 1: whence = SEEK_CUR; break;
    case 2: whence = SEEK_END; break;
    default: return -RL_ORBIS_EINVAL;
    }
    if (dir)
        return -RL_ORBIS_ESPIPE;
    int64_t offset = (int64_t)k->a[1];
#ifdef _WIN32
    int64_t result = _lseeki64(h, offset, whence);
#else
    int64_t result = lseek(h, (off_t)offset, whence);
#endif
    return result < 0 ? -(int64_t)guest_errno(errno) : result;
}

uint64_t h_sceKernelLseek(rl_orbis_call *k)
{
    int64_t result = rl_orbis_fd_visit((int32_t)k->a[0], seek_file, k);
    return result < 0 ? rl_orbis_sce_error((int)-result) : (uint64_t)result;
}

uint64_t h_sceKernelTruncate(rl_orbis_call *k)
{
    if ((int64_t)k->a[1] < 0)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    return rl_orbis_sce_error(refuse_app0_write(k, "sceKernelTruncate", false, false));
}

uint64_t h_sceKernelChmod(rl_orbis_call *k)
{
    return rl_orbis_sce_error(refuse_app0_write(k, "sceKernelChmod", false, false));
}
