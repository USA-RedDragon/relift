/**
 * @file fs.c
 * @brief The application's file system of SceIofilemgr and SceLibKernel on
 * host folders, as the 3DS layer's fs:USER keeps its SD card and save data
 * (runtime/guests/3ds/srv_fs.c):
 *
 * - app0: the application's own tree, read only: the app folder it was
 *   imported from, or the project's import folder (which holds eboot.bin)
 *   when the import was a single module.
 * - ux0:data/ (the memory card's data folder, which homebrew writes) and
 *   savedata0: (the application's save data), read and write: host folders
 *   per program under the save location (rl_file_save_path, the setting
 *   save.dir), made on first use.
 *
 * Paths are a device name and a colon, then components separated by '/'
 * (a leading '/' is optional, empty and "." components are skipped). ".."
 * goes up one component; a path that would leave its device's root is
 * refused with SCE_ERROR_ERRNO_EACCES, as is a component holding a
 * backslash or a colon (SCE_ERROR_ERRNO_EINVAL). Any other device stops the
 * program with a report naming the import and the path (io.c).
 *
 * Signatures, flags, modes and structures are vita-headers' (MIT)
 * psp2/io/fcntl.h, psp2/io/dirent.h, psp2/io/stat.h and
 * psp2common/kernel/iofilemgr.h: SceIoStat is 88 bytes (mode, attributes,
 * size, creation, access and modification time as SceDateTime in UTC, six
 * private words), SceIoDirent 352 (its SceIoStat, then a 256-byte name).
 * Errors are SCE_ERROR_ERRNO_* (vita.h). A file descriptor is a UID.
 */
#include "vita.h"

#include <relift/filesave.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#if !defined(_WIN32)
#include <sys/statvfs.h>
#endif
#define FS_GUEST_PATH 255u
#include "fs_host.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifndef O_BINARY
#define O_BINARY 0
#endif

/** @name Open flags and modes (psp2common/kernel/iofilemgr.h). */
/** @{ */
#define SCE_O_RDONLY 0x0001u
#define SCE_O_WRONLY 0x0002u
#define SCE_O_APPEND 0x0100u
#define SCE_O_CREAT 0x0200u
#define SCE_O_TRUNC 0x0400u
#define SCE_O_EXCL 0x0800u
#define SCE_S_IFDIR 0010000u
#define SCE_S_IFREG 0020000u
#define SCE_S_IRWXU 0000700u
#define SCE_S_IRUSR 0000400u
#define SCE_S_IWUSR 0000200u
#define SCE_S_IRWXS 0000007u
#define SCE_S_IRSYS 0000004u
#define SCE_S_IWSYS 0000002u
#define SCE_SO_IXOTH 0x0001u
#define SCE_SO_IWOTH 0x0002u
#define SCE_SO_IROTH 0x0004u
#define SCE_SO_IFDIR 0x0010u
#define SCE_SO_IFREG 0x0020u
/** @} */

#define STAT_SIZE 88u
#define DIRENT_SIZE 352u
#define NAME_SIZE 256u

/** @brief The devices fs.c serves. */
enum { DEV_APP0, DEV_UX0_DATA, DEV_SAVEDATA0, DEVS };

/** @brief An open file: its host descriptor and allowed operations. */
typedef struct vita_file {
    vita_obj o;
    int fd;
    bool read;
    bool write;
} vita_file;

/** @brief An open directory: its pinned host handle and iterator. */
typedef struct vita_dir {
    vita_obj o;
    fs_handle h;
    fs_iter it;
    bool ro;
} vita_dir;

static char g_app[PATH_MAX];
static char g_name[128] = "program";

void vita_fs_configure(const char *app_dir, const char *name)
{
    if (snprintf(g_app, sizeof g_app, "%s", app_dir ? app_dir : "") >= (int)sizeof g_app)
        g_app[0] = 0;
    size_t n = 0;
    for (const char *p = name && *name ? name : "program"; *p && n + 1 < sizeof g_name; p++) {
        char ch = *p;
        bool keep = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' ||
                    ch == '_' || ch == '.';
        g_name[n++] = keep ? ch : '_';
    }
    g_name[n] = 0;
}

static uint32_t host_error(int e)
{
    switch (e) {
    case ENOENT:
        return VITA_ENOENT;
    case ENOTDIR:
        return VITA_ENOTDIR;
    case EISDIR:
        return VITA_EISDIR;
    case EEXIST:
        return VITA_EEXIST;
    case ENOTEMPTY:
        return VITA_ENOTEMPTY;
    case ENOSPC:
        return VITA_ENOSPC;
    case ENAMETOOLONG:
        return VITA_ENAMETOOLONG;
    case ELOOP:
    case EACCES:
    case EPERM:
        return VITA_EACCES;
    case EROFS:
        return VITA_EROFS;
    case EMFILE:
    case ENFILE:
        return VITA_EMFILE;
    case ENOMEM:
        return VITA_ENOMEM;
    default:
        return VITA_EIO;
    }
}

/** @brief The device of path and where its own path starts; -1 when fs.c does not serve it. */
static int device(const char *path, const char **rest)
{
    static const char *const prefixes[] = { "app0:", "ux0:data", "ux0:/data", "savedata0:" };
    static const int devs[] = { DEV_APP0, DEV_UX0_DATA, DEV_UX0_DATA, DEV_SAVEDATA0 };
    for (unsigned i = 0; i < sizeof devs / sizeof devs[0]; i++) {
        size_t n = strlen(prefixes[i]);
        if (strncmp(path, prefixes[i], n))
            continue;
        if (devs[i] == DEV_UX0_DATA && path[n] && path[n] != '/')
            continue;
        *rest = path + n;
        return devs[i];
    }
    return -1;
}

bool vita_fs_serves(const char *path)
{
    const char *rest;
    return device(path, &rest) >= 0;
}

/** @brief The host folder of dev, made when it is a writable one; false when there is none. */
static bool root_of(int dev, char *out, size_t size)
{
    if (dev == DEV_APP0) {
        if (!*g_app)
            return false;
        snprintf(out, size, "%s", g_app);
        return true;
    }
    char name[sizeof g_name + 32];
    snprintf(name, sizeof name, "%s-%s", g_name, dev == DEV_UX0_DATA ? "ux0data" : "savedata0");
    if (!rl_file_save_path(out, size, name, ""))
        return false;
    char probe[PATH_MAX + 2];
    return snprintf(probe, sizeof probe, "%s/x", out) < (int)sizeof probe && rl_file_save_make_parents(probe);
}

/** @brief A single leaf below a pinned parent. The caller closes the parent. */
typedef struct location {
    fs_handle parent;
    char leaf[NAME_SIZE];
    bool ro;
} location;

static uint32_t locate(const char *path, location *out)
{
    const char *rest;
    int dev = device(path, &rest);
    if (dev < 0)
        return VITA_ENOENT;
    out->ro = dev == DEV_APP0;
    char root[PATH_MAX];
    if (!root_of(dev, root, sizeof root))
        return dev == DEV_APP0 ? VITA_ENOENT : VITA_EIO;
    char rel[PATH_MAX];
    size_t n = 0, depth = 0;
    size_t marks[PATH_MAX / 2];
    rel[0] = 0;
    for (const char *p = rest; *p;) {
        while (*p == '/')
            p++;
        const char *e = p;
        while (*e && *e != '/')
            e++;
        size_t len = (size_t)(e - p);
        if (len == 0)
            break;
        if (len == 1 && p[0] == '.') {
            p = e;
            continue;
        }
        if (len == 2 && p[0] == '.' && p[1] == '.') {
            if (depth == 0)
                return VITA_EACCES;
            n = marks[--depth];
            rel[n] = 0;
        } else {
            if (memchr(p, '\\', len) || memchr(p, ':', len))
                return VITA_EINVAL;
            if (len >= NAME_SIZE || n + len + 2 >= sizeof rel)
                return VITA_ENAMETOOLONG;
            marks[depth++] = n;
            rel[n++] = '/';
            memcpy(rel + n, p, len);
            n += len;
            rel[n] = 0;
        }
        p = e;
    }
    fs_handle parent = fs_host_root(root);
    if (parent == FS_HANDLE_INVALID)
        return host_error(errno);
    char *leaf = rel + (n != 0);
    for (char *sep; (sep = strchr(leaf, '/')) != NULL; leaf = sep + 1) {
        *sep = 0;
        fs_handle next = fs_host_directory(parent, leaf);
        int error = errno;
        fs_host_close(parent);
        if (next == FS_HANDLE_INVALID)
            return host_error(error);
        parent = next;
    }
    out->parent = parent;
    snprintf(out->leaf, sizeof out->leaf, "%s", n ? leaf : ".");
    return SCE_OK;
}

static uint32_t entry_of(const location *p, fs_entry *st)
{
    if (fs_host_stat(p->parent, p->leaf, st))
        return host_error(errno);
    return st->directory || st->regular ? SCE_OK : VITA_EACCES;
}

static uint32_t open_at(const location *p, uint32_t flags)
{
    uint32_t acc = flags & (SCE_O_RDONLY | SCE_O_WRONLY);
    if (!acc)
        return VITA_EINVAL;
    bool write = (acc & SCE_O_WRONLY) != 0;
    if (p->ro && (write || (flags & (SCE_O_CREAT | SCE_O_TRUNC | SCE_O_APPEND))))
        return VITA_EROFS;
    int of = O_BINARY | (acc == (SCE_O_RDONLY | SCE_O_WRONLY) ? O_RDWR : write ? O_WRONLY : O_RDONLY);
    if (flags & SCE_O_CREAT)
        of |= O_CREAT;
    if ((flags & SCE_O_TRUNC) && !write)
        return VITA_EINVAL;
    if (flags & SCE_O_EXCL)
        of |= O_EXCL;
    if (flags & SCE_O_APPEND)
        of |= O_APPEND;
    fs_entry entry;
    uint32_t e = entry_of(p, &entry);
    if (!e && entry.directory)
        return VITA_EISDIR;
    if (e && (e != VITA_ENOENT || !(flags & SCE_O_CREAT)))
        return e;
    int fd = fs_host_file(p->parent, p->leaf, of);
    if (fd < 0)
        return host_error(errno);
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || (write && st.st_nlink > 1)) {
        close(fd);
        return VITA_EACCES;
    }
    if ((flags & SCE_O_TRUNC) && ftruncate(fd, 0)) {
        e = host_error(errno);
        close(fd);
        return e;
    }
    vita_file *f = calloc(1, sizeof *f);
    if (!f || vita_obj_add(&f->o, VITA_K_FILE, p->leaf, 0) != 0) {
        free(f);
        close(fd);
        return VITA_EMFILE;
    }
    f->fd = fd;
    f->read = (acc & SCE_O_RDONLY) != 0;
    f->write = write;
    return f->o.uid;
}

uint32_t vita_fs_open(const char *path, uint32_t flags, uint32_t mode)
{
    (void)mode;
    location p;
    uint32_t e = locate(path, &p);
    if (e)
        return e;
    uint32_t result = open_at(&p, flags);
    fs_host_close(p.parent);
    return result;
}

static vita_file *file_of(uint32_t fd) { return (vita_file *)vita_obj_get(fd, VITA_K_FILE); }

bool vita_fs_read(uint32_t fd, uint32_t buf, uint32_t n, uint32_t *r)
{
    vita_file *f = file_of(fd);
    if (!f)
        return false;
    if (!f->read) {
        *r = VITA_EBADF;
        return true;
    }
    if ((int32_t)n < 0 || (n && !vita_mem_ok(buf, n, true))) {
        *r = VITA_EFAULT;
        return true;
    }
    uint8_t chunk[16384];
    uint32_t done = 0;
    while (done < n) {
        uint32_t k = n - done < sizeof chunk ? n - done : (uint32_t)sizeof chunk;
        ssize_t got = read(f->fd, chunk, k);
        if (got < 0) {
            *r = host_error(errno);
            return true;
        }
        if (got == 0)
            break;
        vita_write(buf + done, chunk, (uint32_t)got);
        done += (uint32_t)got;
    }
    *r = done;
    return true;
}

bool vita_fs_write(uint32_t fd, uint32_t buf, uint32_t n, uint32_t *r)
{
    vita_file *f = file_of(fd);
    if (!f)
        return false;
    if (!f->write) {
        *r = VITA_EBADF;
        return true;
    }
    if ((int32_t)n < 0 || (n && !vita_mem_ok(buf, n, false))) {
        *r = VITA_EFAULT;
        return true;
    }
    uint8_t chunk[16384];
    uint32_t done = 0;
    while (done < n) {
        uint32_t k = n - done < sizeof chunk ? n - done : (uint32_t)sizeof chunk;
        vita_read(buf + done, chunk, k);
        ssize_t put = write(f->fd, chunk, k);
        if (put <= 0) {
            *r = done ? done : put == 0 ? VITA_EIO : host_error(errno);
            return true;
        }
        done += (uint32_t)put;
    }
    *r = done;
    return true;
}

bool vita_fs_close(uint32_t fd, uint32_t *r)
{
    vita_obj *o = vita_obj_get(fd, VITA_K_FILE);
    if (o) {
        close(((vita_file *)o)->fd);
        vita_obj_remove(o);
        free(o);
        *r = SCE_OK;
        return true;
    }
    return false;
}

/** @brief The SceDateTime (UTC) of host time t. */
static void date_time(time_t t, uint8_t *out)
{
    struct tm tm;
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    uint16_t v[6] = { (uint16_t)(tm.tm_year + 1900), (uint16_t)(tm.tm_mon + 1), (uint16_t)tm.tm_mday,
                      (uint16_t)tm.tm_hour,          (uint16_t)tm.tm_min,       (uint16_t)tm.tm_sec };
    memcpy(out, v, sizeof v);
    memset(out + 12, 0, 4);
}

/** @brief SceIoStat of the host st into out (STAT_SIZE bytes); ro drops the write permissions. */
static void put_stat(const fs_entry *st, bool ro, uint8_t *out)
{
    memset(out, 0, STAT_SIZE);
    bool dir = st->directory;
    uint32_t mode = dir ? SCE_S_IFDIR | SCE_S_IRWXU | SCE_S_IRWXS
                        : SCE_S_IFREG | SCE_S_IRUSR | SCE_S_IWUSR | SCE_S_IRSYS | SCE_S_IWSYS;
    uint32_t attr = (dir ? SCE_SO_IFDIR | SCE_SO_IXOTH : SCE_SO_IFREG) | SCE_SO_IROTH | SCE_SO_IWOTH;
    if (ro) {
        mode &= ~(SCE_S_IWUSR | SCE_S_IWSYS);
        attr &= ~SCE_SO_IWOTH;
    }
    int64_t size = dir ? 0 : (int64_t)st->size;
    memcpy(out, &mode, 4);
    memcpy(out + 4, &attr, 4);
    memcpy(out + 8, &size, 8);
    date_time((time_t)st->created, out + 16);
    date_time((time_t)st->accessed, out + 32);
    date_time((time_t)st->modified, out + 48);
}

/** @brief The guest path of argument i in buf; false when it is not mapped. */
static bool path_arg(rl_ctx *c, unsigned i, char *buf, size_t n) { return vita_arg(c, i) && vita_read_str(vita_arg(c, i), buf, n); }

/**
 * @brief The host path of the guest path in argument 0, or an error in r0
 * (and false); stops the program for a device fs.c does not serve.
 */
static bool resolve_arg(rl_ctx *c, const char *import, location *p, int *rc)
{
    char path[PATH_MAX];
    *rc = RL_OK;
    if (!path_arg(c, 0, path, sizeof path)) {
        c->r[0] = VITA_EFAULT;
        return false;
    }
    if (!vita_fs_serves(path)) {
        char what[PATH_MAX + 256];
        snprintf(what, sizeof what, "import %s names \"%s\": devices other than app0:, ux0:data and savedata0: are not implemented",
                 import, path);
        *rc = vita_stop(c, what);
        return false;
    }
    uint32_t e = locate(path, p);
    if (e) {
        c->r[0] = e;
        return false;
    }
    return true;
}

static int io_getstat(rl_ctx *c, vita_thread *t)
{
    (void)t;
    location p;
    int rc;
    if (!resolve_arg(c, "sceIoGetstat", &p, &rc))
        return rc;
    uint32_t out = c->r[1];
    fs_entry st;
    uint32_t error = entry_of(&p, &st);
    fs_host_close(p.parent);
    if (error) {
        c->r[0] = error;
        return RL_OK;
    }
    uint8_t b[STAT_SIZE];
    put_stat(&st, p.ro, b);
    c->r[0] = out && vita_write(out, b, sizeof b) ? SCE_OK : VITA_EFAULT;
    return RL_OK;
}

static int io_getstat_by_fd(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_file *f = file_of(c->r[0]);
    if (!f) {
        c->r[0] = VITA_EBADF;
        return RL_OK;
    }
    struct stat st;
    if (fstat(f->fd, &st) != 0) {
        c->r[0] = host_error(errno);
        return RL_OK;
    }
    uint8_t b[STAT_SIZE];
    fs_entry entry = { .regular = true, .size = (uint64_t)st.st_size, .created = (uint64_t)st.st_ctime,
                       .accessed = (uint64_t)st.st_atime, .modified = (uint64_t)st.st_mtime };
    put_stat(&entry, !f->write, b);
    c->r[0] = c->r[1] && vita_write(c->r[1], b, sizeof b) ? SCE_OK : VITA_EFAULT;
    return RL_OK;
}

/** @brief Moves f's offset; the new offset, or an error sign-extended. */
static int64_t seek(vita_file *f, int64_t off, uint32_t whence)
{
    if (whence > 2u)
        return (int32_t)VITA_EINVAL;
    int w = whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END;
    off_t r = lseek(f->fd, (off_t)off, w);
    if (r < 0)
        return (int32_t)(errno == EINVAL ? VITA_EINVAL : host_error(errno));
    return (int64_t)r;
}

static int io_lseek(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_file *f = file_of(c->r[0]);
    int64_t off = (int64_t)((uint64_t)c->r[2] | (uint64_t)c->r[3] << 32);
    uint64_t r = (uint64_t)(f ? seek(f, off, vita_arg(c, 4)) : (int32_t)VITA_EBADF);
    c->r[0] = (uint32_t)r;
    c->r[1] = (uint32_t)(r >> 32);
    return RL_OK;
}

static int io_lseek32(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_file *f = file_of(c->r[0]);
    int64_t r = f ? seek(f, (int32_t)c->r[1], c->r[2]) : (int32_t)VITA_EBADF;
    c->r[0] = r > 0x7FFFFFFF ? VITA_EINVAL : (uint32_t)r;
    return RL_OK;
}

static int io_dopen(rl_ctx *c, vita_thread *t)
{
    (void)t;
    location p;
    int rc;
    if (!resolve_arg(c, "sceIoDopen", &p, &rc))
        return rc;
    fs_handle h = fs_host_directory(p.parent, p.leaf);
    int error = errno;
    fs_host_close(p.parent);
    if (h == FS_HANDLE_INVALID) {
        c->r[0] = host_error(error);
        return RL_OK;
    }
    vita_dir *d = calloc(1, sizeof *d);
    if (!d || fs_iter_start(h, &d->it)) {
        free(d);
        fs_host_close(h);
        c->r[0] = VITA_EMFILE;
        return RL_OK;
    }
    if (vita_obj_add(&d->o, VITA_K_DIR, p.leaf, 0) != 0) {
        fs_iter_end(&d->it);
        fs_host_close(h);
        free(d);
        c->r[0] = VITA_EMFILE;
        return RL_OK;
    }
    d->h = h;
    d->ro = p.ro;
    c->r[0] = d->o.uid;
    return RL_OK;
}

static int io_dread(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_dir *d = (vita_dir *)vita_obj_get(c->r[0], VITA_K_DIR);
    uint32_t out = c->r[1];
    if (!d) {
        c->r[0] = VITA_EBADF;
        return RL_OK;
    }
    if (!out || !vita_mem_ok(out, DIRENT_SIZE, true)) {
        c->r[0] = VITA_EFAULT;
        return RL_OK;
    }
    for (;;) {
        char name[NAME_SIZE];
        int n = fs_iter_next(d->h, &d->it, name);
        if (n <= 0) {
            c->r[0] = n ? host_error(errno) : 0;
            return RL_OK;
        }
        if (!strcmp(name, ".") || !strcmp(name, ".."))
            continue;
        fs_entry st;
        if (fs_host_stat(d->h, name, &st) || (!st.directory && !st.regular))
            continue;
        uint8_t b[DIRENT_SIZE] = { 0 };
        put_stat(&st, d->ro, b);
        memcpy(b + STAT_SIZE, name, strlen(name));
        uint32_t priv = 0;
        vita_read(out + STAT_SIZE + NAME_SIZE, &priv, 4);
        memcpy(b + STAT_SIZE + NAME_SIZE, &priv, 4);
        vita_write(out, b, sizeof b);
        c->r[0] = 1;
        return RL_OK;
    }
}

static int io_dclose(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_dir *d = (vita_dir *)vita_obj_get(c->r[0], VITA_K_DIR);
    if (!d) {
        c->r[0] = VITA_EBADF;
        return RL_OK;
    }
    fs_iter_end(&d->it);
    fs_host_close(d->h);
    vita_obj_remove(&d->o);
    free(d);
    c->r[0] = SCE_OK;
    return RL_OK;
}

enum path_action { MAKE_DIR, REMOVE_DIR, REMOVE_FILE };

static uint32_t change_at(const location *p, enum path_action action)
{
    if (p->ro)
        return VITA_EROFS;
    if (!strcmp(p->leaf, "."))
        return action == MAKE_DIR ? VITA_EEXIST : VITA_EACCES;
    if (action == MAKE_DIR)
        return fs_host_mkdir(p->parent, p->leaf) ? host_error(errno) : SCE_OK;
    fs_entry st;
    uint32_t error = entry_of(p, &st);
    if (error)
        return error;
    if (st.directory != (action == REMOVE_DIR))
        return st.directory ? VITA_EISDIR : VITA_ENOTDIR;
    return fs_host_unlink(p->parent, p->leaf, st.directory) ? host_error(errno) : SCE_OK;
}

static int path_op(rl_ctx *c, const char *import, enum path_action action)
{
    location p;
    int rc;
    if (!resolve_arg(c, import, &p, &rc))
        return rc;
    c->r[0] = change_at(&p, action);
    fs_host_close(p.parent);
    return RL_OK;
}

static int io_mkdir(rl_ctx *c, vita_thread *t)
{
    (void)t;
    return path_op(c, "sceIoMkdir", MAKE_DIR);
}

static int io_rmdir(rl_ctx *c, vita_thread *t)
{
    (void)t;
    return path_op(c, "sceIoRmdir", REMOVE_DIR);
}

static int io_remove(rl_ctx *c, vita_thread *t)
{
    (void)t;
    return path_op(c, "sceIoRemove", REMOVE_FILE);
}

/// coverage: vita/imports SceLibKernel:0xBCA5B623 SceLibKernel:0x57F8CD25 SceLibKernel:0x99BA173E SceIofilemgr:0x49252B9B SceLibKernel:0xA9283DD0 SceLibKernel:0x9C8B6624 SceIofilemgr:0x422A221A SceLibKernel:0x9670D39F SceLibKernel:0xE9F91EC8 SceLibKernel:0xE20ED0F3
const vita_hle vita_hle_fs[] = {
    { VITA_LIB_SCELIBKERNEL, 0xBCA5B623u, "sceIoGetstat", io_getstat },
    { VITA_LIB_SCELIBKERNEL, 0x57F8CD25u, "sceIoGetstatByFd", io_getstat_by_fd },
    { VITA_LIB_SCELIBKERNEL, 0x99BA173Eu, "sceIoLseek", io_lseek },
    { VITA_LIB_SCEIOFILEMGR, 0x49252B9Bu, "sceIoLseek32", io_lseek32 },
    { VITA_LIB_SCELIBKERNEL, 0xA9283DD0u, "sceIoDopen", io_dopen },
    { VITA_LIB_SCELIBKERNEL, 0x9C8B6624u, "sceIoDread", io_dread },
    { VITA_LIB_SCEIOFILEMGR, 0x422A221Au, "sceIoDclose", io_dclose },
    { VITA_LIB_SCELIBKERNEL, 0x9670D39Fu, "sceIoMkdir", io_mkdir },
    { VITA_LIB_SCELIBKERNEL, 0xE9F91EC8u, "sceIoRmdir", io_rmdir },
    { VITA_LIB_SCELIBKERNEL, 0xE20ED0F3u, "sceIoRemove", io_remove },
};
const uint32_t vita_hle_fs_count = sizeof vita_hle_fs / sizeof vita_hle_fs[0];