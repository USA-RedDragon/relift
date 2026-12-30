/**
 * @file sce_fs.c
 * @brief SCE libkernel filesystem imports over pinned app0 and PS5 download mounts.
 *
 * orbkit-dev/orbdata 6f2b24249767, names/libkernel.yaml identifies the BSD
 * stat/fstat wrappers. Use the pre-inode64 amd64 record (FreeBSD 9
 * sys/sys/{stat,_types}.h and sys/amd64/include/_types.h), not host stat.
 */
#include "orbis_int.h"
#include "hle_handlers.h"
#include <relift/filesave.h>
#include <relift/settings.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#ifdef __linux__
#include <linux/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#endif
#ifdef _WIN32
#include <io.h>
#else
#include <sys/statvfs.h>
#include <unistd.h>
#endif

#define FS_GUEST_PATH 255u
#include "fs_host.h"
#include "save_journal.h"

enum {
    PATH_BYTES = 1024, STAT_BYTES = 120,
    FB_O_ACCMODE = 3, FB_O_NONBLOCK = 4, FB_O_APPEND = 8,
    FB_O_NOFOLLOW = 0x100, FB_O_CREAT = 0x200, FB_O_TRUNC = 0x400, FB_O_EXCL = 0x800,
    FB_O_DIRECTORY = 0x20000, FB_O_CLOEXEC = 0x100000,
    FB_ELOOP = 62,
};

static pthread_mutex_t g_mount_lock = PTHREAD_MUTEX_INITIALIZER;
static fs_handle g_root = FS_HANDLE_INVALID;

enum { APR_BATCH = 32, APR_FILES = 256 };
static pthread_mutex_t g_apr_lock = PTHREAD_MUTEX_INITIALIZER;
static struct apr_file {
    int fd;
    uint64_t device, inode;
} g_apr_files[APR_FILES];
static uint32_t g_apr_count;

static void apr_close(int fd)
{
#ifdef _WIN32
    _close(fd);
#else
    close(fd);
#endif
}

void rl_orbis_sce_fs_mount(const char *app0)
{
    rl_orbis_apr_reset();
    pthread_mutex_lock(&g_apr_lock);
    while (g_apr_count)
        apr_close(g_apr_files[--g_apr_count].fd);
    pthread_mutex_lock(&g_mount_lock);
    if (g_root != FS_HANDLE_INVALID)
        fs_host_close(g_root);
    g_root = app0 ? fs_host_user_base(app0) : FS_HANDLE_INVALID;
    pthread_mutex_unlock(&g_mount_lock);
    pthread_mutex_unlock(&g_apr_lock);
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

#include "download_mount.inc"
#include "trophy_catalog.inc"

static int sce_file_path(uint64_t addr, char path[PATH_BYTES], const char *api)
{
    int e = copy_guest_path(addr, path, api);
    if (e || is_app0(path) || is_writable_mount(path))
        return e;
    return named_error(api, "unsupported path", RL_ORBIS_ENOENT);
}

static int check_path_components(const char *path, const char *api)
{
    for (const char *p = path; *p;) {
        while (*p == '/')
            ++p;
        const char *start = p;
        while (*p && *p != '/')
            ++p;
        size_t len = (size_t)(p - start);
        if (len > FS_GUEST_PATH)
            return named_error(api, "component too long", RL_ORBIS_ENAMETOOLONG);
        if ((len == 2 && !memcmp(start, "..", len)) || memchr(start, '\\', len) || memchr(start, ':', len))
            return named_error(api, "unsupported path component", RL_ORBIS_EACCES);
    }
    return 0;
}

static int open_mount(const char *path, fs_handle *out)
{
    bool download = is_writable_mount(path);
    int error = ENOENT;
    fs_handle dir = download ? download_directory(path, &error) :
                    g_root == FS_HANDLE_INVALID ? FS_HANDLE_INVALID : fs_host_directory(g_root, ".");
    if (!download && g_root != FS_HANDLE_INVALID)
        error = errno;
    if (download && dir != FS_HANDLE_INVALID && download_same_directory(dir, g_root)) {
        fs_host_close(dir);
        dir = FS_HANDLE_INVALID;
        error = EACCES;
    }
    if (dir == FS_HANDLE_INVALID)
        return guest_errno(error);
    *out = dir;
    return 0;
}

static int resolve_locked(char path[PATH_BYTES], const char *api, fs_handle *out, const char **leaf, bool *directory)
{
    const bool download = is_writable_mount(path);
    const size_t mount_len = is_temp0(path) ? 6 : download ? 10 : 5;
    *directory = false;
    int e = check_path_components(path + mount_len, api);
    fs_handle dir;
    if (e || (e = open_mount(path, &dir)))
        return e;
    char *p = path + mount_len;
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
            if (download && download_same_directory(next, g_root)) {
                fs_host_close(next);
                return RL_ORBIS_EACCES;
            }
            dir = next;
        }
        p = sep;
    }
    *out = dir;
    *leaf = ".";
    *directory = true;
    return 0;
}

static int resolve(char path[PATH_BYTES], const char *api, fs_handle *out, const char **leaf, bool *directory)
{
    pthread_mutex_lock(&g_mount_lock);
    int e = resolve_locked(path, api, out, leaf, directory);
    pthread_mutex_unlock(&g_mount_lock);
    return e;
}

#ifndef _WIN32
static int resolve_raw_locked(char path[PATH_BYTES], const char *api, unsigned flags,
                              fs_handle *out, const char **leaf, bool *directory)
{
    const bool download = is_writable_mount(path);
    const size_t mount_len = is_temp0(path) ? 6 : download ? 10 : 5;
    int e = check_path_components(path + mount_len, api);
    fs_handle root;
    if (e || (e = open_mount(path, &root)))
        return e;
    fs_handle dir = root;
    unsigned links = 0;
    char pending[PATH_BYTES];
    memcpy(pending, path + mount_len, strlen(path + mount_len) + 1);
    char *part = pending;
    *directory = true;
    *leaf = ".";
    for (;;) {
        while (*part == '/')
            ++part;
        if (!*part)
            break;
        char *end = part + strcspn(part, "/");
        const size_t len = (size_t)(end - part);
        const bool slash = *end != 0;
        char *tail = end;
        while (*tail == '/')
            ++tail;
        const bool final = !*tail;
        if (len > FS_GUEST_PATH) {
            e = RL_ORBIS_ENAMETOOLONG;
            break;
        }
        if (memchr(part, '\\', len) || memchr(part, ':', len)) {
            e = RL_ORBIS_EACCES;
            break;
        }
        if (len == 2 && !memcmp(part, "..", 2)) {
            e = RL_ORBIS_EACCES;
            break;
        } else if (len != 1 || *part != '.') {
            char name[FS_GUEST_PATH + 1], target[PATH_BYTES];
            memcpy(name, part, len);
            name[len] = 0;
            const ssize_t bytes = readlinkat(dir, name, target, sizeof target);
            if (bytes >= 0) {
                if (is_temp0(path)) {
                    e = FB_ELOOP;
                    break;
                }
                if (final && !slash && (flags & FB_O_EXCL)) {
                    e = RL_ORBIS_EEXIST;
                    break;
                }
                if ((final && !slash && (flags & FB_O_NOFOLLOW)) || ++links > 32) {
                    e = FB_ELOOP;
                    break;
                }
                if ((size_t)bytes == sizeof target) {
                    e = RL_ORBIS_ENAMETOOLONG;
                    break;
                }
                target[bytes] = 0;
                const char *next = target;
                if (target[0] == '/') {
                    if (!(download ? is_download0(target) : is_app0(target))) {
                        e = FB_ELOOP;
                        break;
                    }
                    if (dir != root)
                        fs_host_close(dir);
                    dir = root;
                    next += mount_len;
                }
                e = check_path_components(next, api);
                if (e)
                    break;
                const size_t n = strlen(next), rest = strlen(end);
                if (n + rest >= sizeof pending) {
                    e = RL_ORBIS_ENAMETOOLONG;
                    break;
                }
                memmove(pending + n, end, rest + 1);
                memcpy(pending, next, n);
                part = pending;
                continue;
            }
            if (errno != EINVAL && !(final && errno == ENOENT)) {
                e = guest_errno(errno);
                break;
            }
            if (final) {
                memcpy(path, name, len + 1);
                *leaf = path;
                *directory = slash;
                break;
            }
            fs_handle next = fs_host_directory(dir, name);
            if (next == FS_HANDLE_INVALID) {
                e = guest_errno(errno);
                break;
            }
            if (download && download_same_directory(next, g_root)) {
                fs_host_close(next);
                e = RL_ORBIS_EACCES;
                break;
            }
            if (dir != root)
                fs_host_close(dir);
            dir = next;
        }
        part = tail;
    }
    if (!e)
        *out = dir;
    else if (dir != root)
        fs_host_close(dir);
    if (e || dir != root)
        fs_host_close(root);
    return e;
}
#endif

static int resolve_path(rl_orbis_call *k, char path[PATH_BYTES], const char *api, unsigned flags,
                        fs_handle *out, const char **leaf, bool *directory)
{
#ifndef _WIN32
    if (k->raw) {
        pthread_mutex_lock(&g_mount_lock);
        int e = resolve_raw_locked(path, api, flags, out, leaf, directory);
        pthread_mutex_unlock(&g_mount_lock);
        return e;
    }
#else
    (void)k;
    (void)flags;
#endif
    return resolve(path, api, out, leaf, directory);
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

#if defined(__linux__) && defined(SYS_statx)
static bool copy_linux_stat(fs_handle h, const char *leaf, uint8_t b[STAT_BYTES], bool path, int *error)
{
    struct statx sx;
    const int flags = AT_SYMLINK_NOFOLLOW | (leaf ? 0 : AT_EMPTY_PATH);
    if (syscall(SYS_statx, h, leaf ? leaf : "", flags, STATX_BASIC_STATS | STATX_BTIME, &sx) ||
        (sx.stx_mask & STATX_BASIC_STATS) != STATX_BASIC_STATS)
        return false;
    const struct stat st = {
        .st_dev = makedev(sx.stx_dev_major, sx.stx_dev_minor), .st_ino = sx.stx_ino,
        .st_mode = sx.stx_mode, .st_nlink = sx.stx_nlink, .st_uid = sx.stx_uid, .st_gid = sx.stx_gid,
        .st_rdev = makedev(sx.stx_rdev_major, sx.stx_rdev_minor),
        .st_atim = { sx.stx_atime.tv_sec, sx.stx_atime.tv_nsec },
        .st_mtim = { sx.stx_mtime.tv_sec, sx.stx_mtime.tv_nsec },
        .st_ctim = { sx.stx_ctime.tv_sec, sx.stx_ctime.tv_nsec },
        .st_size = sx.stx_size, .st_blocks = sx.stx_blocks, .st_blksize = sx.stx_blksize,
    };
    *error = put_stat(&st, b, path);
    if (!*error && (sx.stx_mask & STATX_BTIME)) {
        put64(b + 104, (uint64_t)sx.stx_btime.tv_sec);
        put64(b + 112, sx.stx_btime.tv_nsec);
    }
    return true;
}
#endif

static int copy_stat(fs_handle h, uint8_t b[STAT_BYTES], bool path)
{
#if defined(__linux__) && defined(SYS_statx)
    int error;
    if (copy_linux_stat(h, NULL, b, path, &error))
        return error;
#endif
    struct stat st;
    return fstat(h, &st) ? guest_errno(errno) : put_stat(&st, b, path);
}

static int copy_path_stat(fs_handle parent, const char *leaf, uint8_t b[STAT_BYTES])
{
#if defined(__linux__) && defined(SYS_statx)
    int error;
    if (copy_linux_stat(parent, leaf, b, true, &error))
        return error;
#endif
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

static int apr_open(char path[PATH_BYTES], const char *api, struct apr_file *file, uint64_t *size)
{
    fs_handle parent;
    const char *leaf;
    bool directory;
    int e = resolve(path, api, &parent, &leaf, &directory);
    if (e)
        return e;
    int fd = directory ? -1 : fs_host_file(parent, leaf, O_RDONLY);
    e = directory ? RL_ORBIS_ENOTDIR : fd < 0 ? guest_errno(errno) : 0;
    fs_host_close(parent);
    if (e)
        return e;
#ifdef _WIN32
    BY_HANDLE_FILE_INFORMATION st;
    if (!GetFileInformationByHandle(fd_handle(fd), &st))
        e = guest_errno(fs_win_error(GetLastError()));
    else if (st.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        e = RL_ORBIS_EACCES;
    else {
        *file = (struct apr_file){ fd, st.dwVolumeSerialNumber, (uint64_t)st.nFileIndexHigh << 32 | st.nFileIndexLow };
        *size = (uint64_t)st.nFileSizeHigh << 32 | st.nFileSizeLow;
    }
#else
    struct stat st;
    if (fstat(fd, &st))
        e = guest_errno(errno);
    else if (!S_ISREG(st.st_mode))
        e = RL_ORBIS_EACCES;
    else {
        *file = (struct apr_file){ fd, st.st_dev, st.st_ino };
        *size = (uint64_t)st.st_size;
    }
#endif
    if (e)
        apr_close(fd);
    return e;
}

static bool apr_array(uint64_t addr, size_t bytes, uint32_t perm)
{
    return addr && addr <= UINT64_MAX - bytes && rl_orbis_guest_accessible(addr, bytes, perm);
}

static bool apr_overlap(uint64_t a, size_t an, uint64_t b, size_t bn)
{
    return a < b + bn && b < a + an;
}

/** @brief Resolve confined app0 files.
 * obSCEne FW 12.40 observed a zero first word in the last output on first-entry
 * failure; interpreting it as an index is inferred. Its success value is
 * unmeasured, so successful calls leave that output untouched.
 */
uint64_t h_sceKernelAprResolveFilepathsWithPrefixToIdsAndFileSizes(rl_orbis_call *k)
{
    const char *api = "sceKernelAprResolveFilepathsWithPrefixToIdsAndFileSizes";
    const uint32_t count = (uint32_t)k->a[2];
    uint64_t entries[APR_BATCH], sizes[APR_BATCH];
    uint32_t ids[APR_BATCH];
    char paths[APR_BATCH][PATH_BYTES], prefix[PATH_BYTES];
    if (!count || count > APR_BATCH)
        rl_orbis_stop("orbis-apr", "%s: unsupported path count", api);
    const size_t wide = count * sizeof(uint64_t), narrow = count * sizeof(uint32_t);
    const uint64_t id_out = k->a[3], size_out = k->a[4], last_out = k->a[5];
    if (!apr_array(k->a[1], wide, RL_VM_R) || !apr_array(id_out, narrow, RL_VM_W) ||
        !apr_array(size_out, wide, RL_VM_W) || !apr_array(last_out, sizeof(uint32_t), RL_VM_W) ||
        !rl_orbis_read(k->a[1], entries, wide))
        rl_orbis_stop("orbis-apr", "%s: APR resolver arrays are not accessible", api);
    if (apr_overlap(id_out, narrow, size_out, wide) || apr_overlap(id_out, narrow, last_out, 4) ||
        apr_overlap(size_out, wide, last_out, 4))
        rl_orbis_stop("orbis-apr", "%s: overlapping outputs", api);
    if (copy_guest_path(k->a[0], prefix, api))
        rl_orbis_stop("orbis-apr", "%s: unsupported prefix storage", api);
    size_t prefix_len = strlen(prefix);
    bool ends = prefix_len && prefix[prefix_len - 1] == '/';
    int errors[APR_BATCH];
    for (uint32_t i = 0; i < count; i++) {
        char path[PATH_BYTES];
        errors[i] = copy_guest_path(entries[i], path, api);
        if (errors[i] == RL_ORBIS_EFAULT)
            rl_orbis_stop("orbis-apr", "%s: unreadable path storage", api);
        if (errors[i])
            continue;
        bool starts = path[0] == '/';
        if (!ends || (starts && !rl_orbis_local_control(api)))
            rl_orbis_stop("orbis-apr", "%s: unverified join (prefix ends in separator: %s, path starts with separator: %s)",
                          api, ends ? "yes" : "no", starts ? "yes" : "no");
        size_t len = strlen(path);
        if (len >= PATH_BYTES - prefix_len) {
            errors[i] = RL_ORBIS_ENAMETOOLONG;
            continue;
        }
        memcpy(paths[i], prefix, prefix_len);
        memcpy(paths[i] + prefix_len, path, len + 1);
        if (!is_app0(paths[i]))
            errors[i] = RL_ORBIS_EACCES;
    }
    pthread_mutex_lock(&g_apr_lock);
    const uint32_t before = g_apr_count;
    int error = 0;
    uint32_t i;
    for (i = 0; i < count; i++) {
        struct apr_file file;
        error = errors[i] ? errors[i] : apr_open(paths[i], api, &file, &sizes[i]);
        if (error)
            break;
        uint32_t j = 0;
        while (j < g_apr_count && (g_apr_files[j].device != file.device || g_apr_files[j].inode != file.inode))
            j++;
        if (j < g_apr_count) {
            apr_close(file.fd);
        } else if (g_apr_count == APR_FILES) {
            apr_close(file.fd);
            error = RL_ORBIS_EMFILE;
            break;
        } else {
            g_apr_files[g_apr_count++] = file;
        }
        ids[i] = j + 1;
    }
    if (error)
        while (g_apr_count > before)
            apr_close(g_apr_files[--g_apr_count].fd);
    bool wrote = error ? rl_orbis_write(last_out, &i, sizeof i) :
        (rl_orbis_write(id_out, ids, narrow) && rl_orbis_write(size_out, sizes, wide));
    pthread_mutex_unlock(&g_apr_lock);
    if (!wrote)
        rl_orbis_stop("orbis-apr", "%s: APR resolver output became inaccessible", api);
    return error ? rl_orbis_fail(error) : 0;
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

static int read_only_path(rl_orbis_call *k, unsigned index, const char *api)
{
    char path[PATH_BYTES];
    int e = copy_guest_path(k->a[index], path, api);
    if (e)
        return e;
    if (!is_app0(path))
        rl_orbis_stop_import_args_detail(k->a, "orbis-fs", api, "no writable guest mount registered", mutation_mount(path, index));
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
    int e = read_only_path(k, 0, api);
    if (!e && rename)
        e = read_only_path(k, 1, api);
    if (!e && utimes && k->a[1]) {
        uint8_t times[32];
        if (!rl_orbis_guest_accessible(k->a[1], sizeof times, RL_VM_R) || !rl_orbis_read(k->a[1], times, sizeof times))
            e = RL_ORBIS_EFAULT;
        else if (rl_ld64(times, 8) > 999999 || rl_ld64(times, 24) > 999999)
            e = RL_ORBIS_EINVAL;
    }
    return e ? e : named_error(api, "app0 is read-only", RL_ORBIS_EROFS);
}

static int download_file_leaf(fs_handle parent, const char *leaf, bool directory, bool allow_missing)
{
    uint8_t st[STAT_BYTES] = {0};
    int e = copy_path_stat(parent, leaf, st);
    if (directory && !e && stat_type(st) != 040000)
        return RL_ORBIS_ENOTDIR;
    if (allow_missing && !directory && e == RL_ORBIS_ENOENT)
        return 0;
    return e ? e : stat_type(st) == 040000 ? RL_ORBIS_EISDIR : 0;
}

static int temp_rename_new(fs_handle source, const char *old, fs_handle target, const char *name)
{
#if defined(__linux__) && defined(SYS_renameat2) && defined(RENAME_NOREPLACE)
    return (int)syscall(SYS_renameat2, source, old, target, name, RENAME_NOREPLACE);
#elif defined(__APPLE__) && defined(RENAME_EXCL)
    return renameatx_np(source, old, target, name, RENAME_EXCL);
#elif defined(_WIN32)
    return fs_host_rename_mode(source, old, target, name, false);
#else
    (void)source;
    (void)old;
    (void)target;
    (void)name;
    errno = ENOSYS;
    return -1;
#endif
}

static int mutate_file(rl_orbis_call *k, const char *api, bool rename)
{
    char from[PATH_BYTES], to[PATH_BYTES];
    int e = copy_guest_path(k->a[0], from, api);
    if (!e && rename)
        e = copy_guest_path(k->a[1], to, api);
    if (e)
        return e;
    bool temporary = is_temp0(from);
    if (rename && temporary != is_temp0(to))
        rl_orbis_stop("orbis-fs", "%s: cross-mount temporary rename", api);
    bool src_download = is_writable_mount(from), dst_download = rename && is_writable_mount(to);
    if (!src_download && !dst_download)
        return refuse_app0_write(k, api, rename, false);
    if (is_app0(from) || (rename && is_app0(to)))
        return named_error(api, "app0 is read-only", RL_ORBIS_EROFS);

    pthread_mutex_lock(&g_mount_lock);
    bool enabled = temporary ? temp_root != FS_HANDLE_INVALID : download_enabled && download_id[0] && rl_orbis_ps5_space();
    if (!src_download || (rename && !dst_download) || !enabled) {
        pthread_mutex_unlock(&g_mount_lock);
        unsigned index = src_download && rename && !dst_download;
        rl_orbis_stop_import_args_detail(k->a, "orbis-fs", api, "no writable guest mount registered",
                                         mutation_mount(index ? to : from, index));
    }

    fs_handle source, target;
    const char *old, *name;
    bool directory, target_directory;
    e = resolve_locked(from, api, &source, &old, &directory);
    if (e) {
        pthread_mutex_unlock(&g_mount_lock);
        return e;
    }
    e = download_file_leaf(source, old, directory, false);
    const bool directory_rename = k->raw && rename && e == RL_ORBIS_EISDIR;
    bool unsupported = temporary && e == RL_ORBIS_EISDIR;
    if (!rename) {
        if (!e && fs_host_unlink(source, old, false))
            e = guest_errno(errno);
        if (e == RL_ORBIS_EISDIR)
            e = RL_ORBIS_EPERM;
    } else if (!e && !(e = resolve_locked(to, api, &target, &name, &target_directory))) {
        e = download_file_leaf(target, name, target_directory, !temporary);
        if (temporary) {
            if (e == RL_ORBIS_ENOENT && !target_directory) {
                e = temp_rename_new(source, old, target, name) ? guest_errno(errno) : 0;
                unsupported = e != 0;
            } else if (!e || e == RL_ORBIS_EISDIR || target_directory) {
                unsupported = true;
            }
        } else if (!e && fs_host_rename_mode(source, old, target, name, true)) {
            e = guest_errno(errno);
        }
        fs_host_close(target);
    }
    fs_host_close(source);
    pthread_mutex_unlock(&g_mount_lock);
    if (directory_rename)
        rl_orbis_stop("orbis-fs", "%s: directory rename not modeled", api);
    if (unsupported)
        rl_orbis_stop("orbis-fs", "%s: unsupported temporary mutation", api);
    return e;
}

int64_t rl_orbis_sys_mutate_file(rl_orbis_call *k, bool rename)
{
    return -mutate_file(k, rename ? "sys_rename" : "sys_unlink", rename);
}

uint64_t h_sceKernelUnlink(rl_orbis_call *k) { return rl_orbis_sce_error(mutate_file(k, "sceKernelUnlink", false)); }
uint64_t h_sceKernelRename(rl_orbis_call *k) { return rl_orbis_sce_error(mutate_file(k, "sceKernelRename", true)); }
uint64_t h_sceKernelUtimes(rl_orbis_call *k) { return rl_orbis_sce_error(refuse_app0_write(k, "sceKernelUtimes", false, true)); }
int64_t rl_orbis_sys_mutate_directory(rl_orbis_call *k, bool remove_dir)
{
    const char *api = remove_dir ? "sys_rmdir" : "sys_mkdir";
    char path[PATH_BYTES];
    int e = sce_file_path(k->a[0], path, api);
    if (e)
        return -e;
    if (!is_writable_mount(path))
        return -RL_ORBIS_EROFS;
    if (!remove_dir)
        return -download_mkdir(k, path);

    const char *suffix = path + (is_temp0(path) ? 6 : 10);
    const bool root = !suffix[strspn(suffix, "/")];
    fs_handle parent;
    const char *leaf;
    bool directory;
    pthread_mutex_lock(&g_mount_lock);
    e = resolve_locked(path, api, &parent, &leaf, &directory);
    if (!e) {
        if (root)
            e = RL_ORBIS_EBUSY;
        else if (!strcmp(leaf, "."))
            e = RL_ORBIS_EINVAL;
        else if (fs_host_unlink(parent, leaf, true))
            e = errno == ENOTEMPTY || errno == EEXIST ? RL_ORBIS_ENOTEMPTY : guest_errno(errno);
        fs_host_close(parent);
    }
    pthread_mutex_unlock(&g_mount_lock);
    return -e;
}

uint64_t h_sceKernelMkdir(rl_orbis_call *k)
{
    const char *api = "sceKernelMkdir";
    char path[PATH_BYTES];
    int error = copy_guest_path(k->a[0], path, api);
    if (!error)
        error = is_writable_mount(path) ? download_mkdir(k, path) : refuse_app0_write(k, api, false, false);
    return rl_orbis_sce_error(error);
}
uint64_t h_sceKernelRmdir(rl_orbis_call *k) { return rl_orbis_sce_error(refuse_app0_write(k, "sceKernelRmdir", false, false)); }
uint64_t h_rmdir(rl_orbis_call *k) { return rl_orbis_fail(refuse_app0_write(k, "rmdir", false, false)); }
uint64_t h_unlink(rl_orbis_call *k)
{
    int e = mutate_file(k, "unlink", false);
    return e ? rl_orbis_fail(e) : 0;
}

static int download_writable_file(int fd, bool truncate)
{
#ifdef _WIN32
    HANDLE h = fd_handle(fd);
    BY_HANDLE_FILE_INFORMATION st;
    if (!GetFileInformationByHandle(h, &st))
        return guest_errno(fs_win_error(GetLastError()));
    if (st.nNumberOfLinks != 1)
        return RL_ORBIS_EACCES;
    if (truncate && !SetEndOfFile(h))
        return guest_errno(fs_win_error(GetLastError()));
#else
    struct stat st;
    if (fstat(fd, &st))
        return guest_errno(errno);
    if (st.st_nlink != 1)
        return RL_ORBIS_EACCES;
    if (truncate && ftruncate(fd, 0))
        return guest_errno(errno);
#endif
    return 0;
}

const char *rl_orbis_sys_utimes(rl_orbis_call *k, int64_t *result)
{
    int64_t tv[4];
    if (k->a[1]) {
        if (!rl_orbis_guest_accessible(k->a[1], sizeof tv, RL_VM_R) || !rl_orbis_read(k->a[1], tv, sizeof tv)) {
            *result = -RL_ORBIS_EFAULT;
            return NULL;
        }
        if (tv[1] < 0 || tv[1] >= 1000000 || tv[3] < 0 || tv[3] >= 1000000) {
            *result = -RL_ORBIS_EINVAL;
            return NULL;
        }
    }
    const char *api = "utimes";
    char path[PATH_BYTES];
    int e = sce_file_path(k->a[0], path, api);
    if (e) {
        *result = -e;
        return NULL;
    }
#if defined(__linux__) && defined(SYS_statx) && defined(O_PATH) && defined(AT_EMPTY_PATH)
    const bool writable = is_writable_mount(path);
    fs_handle parent;
    const char *leaf;
    bool directory;
    e = resolve_path(k, path, api, 0, &parent, &leaf, &directory);
    if (e) {
        *result = -e;
        return NULL;
    }
    const int fd = openat(parent, leaf, O_PATH | O_CLOEXEC | O_NOFOLLOW | (directory ? O_DIRECTORY : 0));
    e = fd < 0 ? guest_errno(errno) : 0;
    fs_host_close(parent);
    if (e) {
        *result = -e;
        return NULL;
    }
    const char *stop = NULL;
    struct statx sx;
    if (syscall(SYS_statx, fd, "", AT_EMPTY_PATH, STATX_TYPE | STATX_NLINK | STATX_BTIME, &sx) ||
        (sx.stx_mask & (STATX_TYPE | STATX_NLINK)) != (STATX_TYPE | STATX_NLINK)) {
        stop = "utimes: host file metadata unavailable";
    } else if (S_ISLNK(sx.stx_mode)) {
        stop = "utimes: final path changed during lookup";
    } else if (!writable) {
        e = RL_ORBIS_EROFS;
    } else if (!S_ISREG(sx.stx_mode)) {
        stop = "utimes: only regular writable mount files are modeled";
    } else if (sx.stx_nlink != 1) {
        e = RL_ORBIS_EACCES;
    } else {
        struct timespec times[2];
        if (!k->a[1]) {
            if (clock_gettime(CLOCK_REALTIME, &times[0]))
                e = guest_errno(errno);
            else
                times[1] = times[0];
        } else {
            times[0] = (struct timespec){ (time_t)tv[0], (long)tv[1] * 1000 };
            times[1] = (struct timespec){ (time_t)tv[2], (long)tv[3] * 1000 };
            if ((int64_t)times[0].tv_sec != tv[0] || (int64_t)times[1].tv_sec != tv[2])
                stop = "utimes: timestamp outside host range";
        }
        if (!e && !stop) {
            if (!(sx.stx_mask & STATX_BTIME) || times[1].tv_sec < sx.stx_btime.tv_sec ||
                (times[1].tv_sec == sx.stx_btime.tv_sec && times[1].tv_nsec < (long)sx.stx_btime.tv_nsec)) {
                stop = "utimes: birth time adjustment not modeled";
            } else if (utimensat(fd, "", times, AT_EMPTY_PATH)) {
                if (errno == EINVAL || errno == ENOSYS)
                    stop = "utimes: host cannot set timestamps on a pinned file";
                else
                    e = guest_errno(errno);
            }
        }
    }
    close(fd);
    *result = -e;
    return stop;
#else
    return "utimes: host cannot set timestamps on a pinned file";
#endif
}

static int open_path(rl_orbis_call *k, const char *api)
{
    char path[PATH_BYTES];
    int e = sce_file_path(k->a[0], path, api);
    if (e)
        return -e;
    bool download = is_writable_mount(path);
    unsigned flags = (uint32_t)k->a[1];
    const unsigned write = FB_O_ACCMODE | FB_O_APPEND | FB_O_CREAT | FB_O_TRUNC;
    const unsigned known = write | FB_O_EXCL | FB_O_NONBLOCK | FB_O_DIRECTORY | FB_O_CLOEXEC | FB_O_NOFOLLOW;
    if ((flags & FB_O_ACCMODE) == FB_O_ACCMODE || (flags & ~known) ||
        ((flags & FB_O_EXCL) && !(flags & FB_O_CREAT)))
        return -named_error(api, "unsupported open flags", RL_ORBIS_EINVAL);
#ifdef _WIN32
    if (k->raw && (flags & FB_O_NONBLOCK))
        return -named_error(api, "nonblocking descriptor status is not modeled", RL_ORBIS_ENOTSUP);
#endif
    bool writable = (flags & FB_O_ACCMODE) != 0;
    if (!download && (flags & write))
        return -named_error(api, "app0 is read-only", RL_ORBIS_EROFS);
    if (download && !writable && (flags & (FB_O_TRUNC | FB_O_APPEND)))
        return -RL_ORBIS_EINVAL;
    fs_handle parent;
    const char *leaf;
    bool directory;
    e = resolve_path(k, path, api, flags, &parent, &leaf, &directory);
    if (e)
        return -e;
    uint8_t b[STAT_BYTES] = { 0 };
#ifndef _WIN32
    struct stat before;
    if (k->raw)
        e = fstatat(parent, leaf, &before, AT_SYMLINK_NOFOLLOW) ? guest_errno(errno) : put_stat(&before, b, true);
    else
#endif
        e = copy_path_stat(parent, leaf, b);
#ifndef _WIN32
    const bool check_identity = k->raw && !e;
#endif
    int h = -1;
    if (!e && (flags & FB_O_CREAT) && (flags & FB_O_EXCL))
        e = RL_ORBIS_EEXIST;
    if (!e && stat_type(b) == 040000) {
        if (flags & write)
            e = RL_ORBIS_EISDIR;
        else
            h = open_directory(parent, leaf);
    } else if (!e && (directory || (flags & FB_O_DIRECTORY))) {
        e = RL_ORBIS_ENOTDIR;
    } else if (!e || (download && e == RL_ORBIS_ENOENT && (flags & FB_O_CREAT) &&
                      !directory && !(flags & FB_O_DIRECTORY))) {
        int host_flags = (flags & FB_O_ACCMODE) == 1 ? O_WRONLY : writable ? O_RDWR : O_RDONLY;
        if (flags & FB_O_CREAT)
            host_flags |= O_CREAT;
        if (flags & FB_O_EXCL)
            host_flags |= O_EXCL;
        if (flags & FB_O_APPEND)
            host_flags |= O_APPEND;
        const bool guarded_create = k->raw && (flags & FB_O_CREAT) && e == RL_ORBIS_ENOENT;
        if (k->raw && (flags & FB_O_CREAT)) {
            if (guarded_create)
                host_flags |= O_EXCL;
            else
                host_flags &= ~O_CREAT;
        }
        e = 0;
        h = fs_host_file_mode(parent, leaf, host_flags, rl_orbis_creation_mode((unsigned)k->a[2] & 0777));
        if (h < 0 && guarded_create && !(flags & FB_O_EXCL) && errno == EEXIST)
            e = RL_ORBIS_EAGAIN;
    }
    if (!e && h < 0)
        e = guest_errno(errno);
    fs_host_close(parent);
    if (e)
        return -e;
#ifndef _WIN32
    if (check_identity) {
        struct stat after;
        if (fstat(h, &after))
            e = guest_errno(errno);
        else if (before.st_dev != after.st_dev || before.st_ino != after.st_ino)
            e = RL_ORBIS_EAGAIN;
    }
#endif
    if (!e)
        e = copy_stat(fd_handle(h), b, true);
    if (!e && (directory || (flags & FB_O_DIRECTORY)) && stat_type(b) != 040000)
        e = RL_ORBIS_ENOTDIR;
#ifndef _WIN32
    if (!e && k->raw) {
        const int old = fcntl(h, F_GETFL);
        const int status = (old & ~O_NONBLOCK) | ((flags & FB_O_NONBLOCK) ? O_NONBLOCK : 0);
        if (old < 0 || (status != old && fcntl(h, F_SETFL, status) < 0))
            e = guest_errno(errno);
    }
#endif
    sce_dir *d = NULL;
    if (!e && stat_type(b) == 040000) {
        d = calloc(1, sizeof *d);
        if (!d)
            e = RL_ORBIS_ENOMEM;
    }
    if (!e && writable)
        e = stat_type(b) == 0100000 ? download_writable_file(h, (flags & FB_O_TRUNC) != 0) : RL_ORBIS_EISDIR;
    int fd = e ? -1 : rl_orbis_fd_install_flags(h, writable, (flags & FB_O_CLOEXEC) != 0, d, d ? drop_dir : NULL);
    if (fd < 0) {
        free(d);
        close(h);
        return -(e ? e : RL_ORBIS_EMFILE);
    }
    return fd;
}

int64_t rl_orbis_sys_open(rl_orbis_call *k) { return open_path(k, "sys_open"); }

uint64_t h_sceKernelOpen(rl_orbis_call *k)
{
    int fd = open_path(k, "sceKernelOpen");
    return fd < 0 ? rl_orbis_sce_error(-fd) : (uint64_t)fd;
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
    int e = sce_file_path(k->a[0], path, api);
    if (!e)
        e = resolve_path(k, path, api, 0, &parent, &leaf, &directory);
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

int64_t rl_orbis_sys_stat(rl_orbis_call *k) { return -path_stat(k, "sys_stat"); }

int64_t rl_orbis_sys_fstat(rl_orbis_call *k)
{
    const int fd = (int32_t)k->a[0];
    uint8_t b[STAT_BYTES] = { 0 };
    rl_orbis_ksem_stat sem;
    int e = 0;
    if (rl_orbis_ksem_stat_snapshot(fd, &sem)) {
        put16(b + 8, sem.mode);
        put32(b + 12, sem.uid);
        put32(b + 16, sem.gid);
        memcpy(b + 24, sem.access, sizeof sem.access);
        memcpy(b + 40, sem.birth, sizeof sem.birth);
        memcpy(b + 56, sem.change, sizeof sem.change);
        memcpy(b + 104, sem.birth, sizeof sem.birth);
    } else {
        int h = rl_orbis_fd_dup(fd, "fstat");
        if (h < 0)
            return -guest_errno(errno);
        e = copy_stat(fd_handle(h), b, false);
        close(h);
    }
    if (!e && (!rl_orbis_guest_accessible(k->a[1], sizeof b, RL_VM_W) || !rl_orbis_write(k->a[1], b, sizeof b)))
        e = RL_ORBIS_EFAULT;
    return -e;
}

uint64_t h_sceKernelFstat(rl_orbis_call *k) { return rl_orbis_sce_error((int)-rl_orbis_sys_fstat(k)); }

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

bool rl_orbis_apr_file_known(uint32_t id)
{
    pthread_mutex_lock(&g_apr_lock);
    bool known = id && id <= g_apr_count;
    pthread_mutex_unlock(&g_apr_lock);
    return known;
}

uint64_t h_sceKernelAprGetFileStat(rl_orbis_call *k)
{
    static atomic_bool warned;
    const char *name = "sceKernelAprGetFileStat";
    const uint32_t id = (uint32_t)k->a[0];
    const uint64_t out = k->a[1];
    uint8_t record[STAT_BYTES] = { 0 };
    if (!rl_orbis_local_control(name) || !rl_orbis_guest_accessible(out, sizeof record, RL_VM_W))
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "unverified APR file stat");
    pthread_mutex_lock(&g_apr_lock);
    const bool good = id && id <= g_apr_count && !copy_stat(fd_handle(g_apr_files[id - 1].fd), record, true);
    pthread_mutex_unlock(&g_apr_lock);
    if (!good || !rl_orbis_write(out, record, sizeof record))
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "unverified APR file stat");
    if (!atomic_exchange(&warned, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: inferred 120-byte stat record for a resolved APR file", name);
    return 0;
}

static const char *apr_check_read(int fd, uint64_t dst, uint64_t len, uint64_t offset)
{
#ifdef _WIN32
    const int64_t size = _filelengthi64(fd);
    if (size < 0)
        return "host file size unavailable";
#else
    struct stat st;
    if (fstat(fd, &st) || st.st_size < 0)
        return "host file size unavailable";
    const int64_t size = st.st_size;
#endif
    if (offset > (uint64_t)size || len > (uint64_t)size - offset)
        return "short read";
    if (len > SIZE_MAX || !rl_orbis_guest_accessible(dst, (size_t)len, RL_VM_W))
        return "destination is not writable";
    return NULL;
}

const char *rl_orbis_apr_read_file(uint32_t id, uint64_t dst, uint64_t len, uint64_t offset)
{
    pthread_mutex_lock(&g_apr_lock);
    const bool known = id && id <= g_apr_count;
    int fd = -1;
    if (known) {
#ifdef _WIN32
        fd = positional_handle(g_apr_files[id - 1].fd);
#else
        fd = fcntl(g_apr_files[id - 1].fd, F_DUPFD_CLOEXEC, 0);
#endif
    }
    pthread_mutex_unlock(&g_apr_lock);
    if (fd < 0)
        return known ? "cannot pin APR file descriptor" : "unresolved file ID";
    const char *error = apr_check_read(fd, dst, len, offset);
    enum { unit = 8192, batch = 128 * 1024 };
    uint8_t local[unit];
    size_t capacity = len < batch ? (size_t)len : batch;
    uint8_t *large = !error && capacity > unit ? malloc(capacity) : NULL;
    if (!large)
        capacity = unit;
    uint8_t *bytes = large ? large : local;
    while (!error && len) {
        const size_t n = len < capacity ? (size_t)len : capacity;
        size_t filled = 0, written = 0;
        while (!error && filled < n) {
            rl_orbis_wait_begin("file-read", id);
            int64_t got = positional_read(fd, bytes + filled, n - filled, offset + filled);
            rl_orbis_wait_end();
            if (got < 0 && errno == EINTR)
                continue;
            if (got <= 0) {
                error = got < 0 ? "host read failed" : "short read";
                break;
            }
            filled += (size_t)got;
            while (written < filled) {
                const size_t part = n - written < unit ? n - written : unit;
                if (filled - written < part)
                    break;
                if (!rl_orbis_guest_accessible(dst + written, part, RL_VM_W) ||
                    !rl_orbis_write(dst + written, bytes + written, part)) {
                    error = "destination is not writable";
                    break;
                }
                written += part;
            }
        }
        len -= written;
        dst += written;
        offset += written;
    }
    free(large);
    apr_close(fd);
    return error;
}

static int64_t read_bytes(rl_orbis_call *k, bool positional, const char *api)
{
    uint64_t n = k->a[2], addr = k->a[1], done = 0, offset = positional ? k->a[3] : 0;
    if (n > INT64_MAX)
        return -named_error(api, "unsupported byte count", RL_ORBIS_EINVAL);
    if (positional && offset > INT64_MAX)
        return -RL_ORBIS_EINVAL;
    int h = rl_orbis_fd_dup((int32_t)k->a[0], api);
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
        rl_orbis_wait_begin("file-read", (uint32_t)k->a[0]);
        int64_t r = positional ? positional_read(h, buf, part, offset + done) : read(h, buf, part);
        rl_orbis_wait_end();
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

int64_t rl_orbis_sys_pread(rl_orbis_call *k) { return read_bytes(k, true, "pread"); }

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
    int64_t result = rl_orbis_fd_visit((int32_t)k->a[0], "getdirentries", read_dirents, k);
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
    int64_t result = rl_orbis_fd_visit((int32_t)k->a[0], "sceKernelLseek", seek_file, k);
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
