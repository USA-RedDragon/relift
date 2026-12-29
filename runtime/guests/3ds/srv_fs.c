/**
 * @file srv_fs.c
 * @brief fs:USER (3dbrew, Filesystem services, FS:USER, FS file and directory
 * sessions): archives on host files and directories.
 *
 * - RomFS (0x3): the program's level 3 RomFS image, read only, opened with
 *   the 12-byte binary path of zeros libctru's romfsInit sends; its
 *   directories list through OpenDirectory from the image's metadata.
 * - SD card (0x9, and 0xA write only): a host directory per program.
 * - Save data (0x4): a host directory mounted through the save journal; a
 *   program's changes become the committed state at ControlArchive's commit
 *   action, as on the console, and are dropped when it closes the archive
 *   without one.
 * - Extra data (0x6): a host directory per extra data id, which
 *   CreateExtSaveData makes and OpenArchive then finds.
 *
 * Paths are ASCII or UTF-16 (binary for the RomFS file), absolute inside the
 * archive; a component that is empty, "." or "..", or holds a backslash or
 * a colon, is an invalid path. Names match the host's case rules (the
 * console's FAT is case-insensitive). Each file and directory a program
 * opens is a session of its own with the FS file or directory commands.
 */
#include "srv_fs.h"

#include "ctrsvc.h"
#include "services.h"

#include <relift/filesave.h>
#include <relift/settings.h>
#include "save_journal.h"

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
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if !defined(_WIN32)
#include <sys/statvfs.h>
#endif
#include "hostio_win.h"
#define FS_GUEST_PATH 1023u
#include "fs_host.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifndef O_BINARY
#define O_BINARY 0
#endif

enum {
    AR_ROMFS = 0x3,
    AR_SAVEDATA = 0x4,
    AR_EXTDATA = 0x6,
    AR_SDMC = 0x9,
    AR_SDMC_WRITE_ONLY = 0xA,
    PATH_EMPTY = 1,
    PATH_BINARY = 2,
    PATH_ASCII = 3,
    PATH_UTF16 = 4,
    OPEN_READ = 1,
    OPEN_WRITE = 2,
    OPEN_CREATE = 4,
    ATTR_DIRECTORY = 1,
    ARCHIVES = 32,
    ENTRY_SIZE = 0x228
};

#define FS_NOT_FOUND 0xC8804478u
#define FS_EXISTS 0xC82044BEu
#define FS_NOT_EMPTY 0xC82044F0u
#define FS_NO_SPACE 0xC86044D2u
#define FS_INVALID_PATH 0xE0E046BEu
#define FS_PATH_TOO_LONG 0xE0E046BFu
#define FS_DENIED 0xC8A04554u
#define FS_IO 0xC8804464u
#define FS_BAD_ARCHIVE 0xC8804470u
#define FS_DIFFERENT_ARCHIVES 0xE0C046F8u
#define FS_UNSUPPORTED_OPEN_FLAGS 0xE0C046F8u
#define FS_WRITE_BEYOND_END 0xE0E046C1u

typedef struct fs_archive {
    bool used;
    uint32_t id;
    uint64_t handle;
    char root[PATH_MAX];
    rl_save_mount *mount;
    bool read_only, priority_set;
    uint32_t priority;
} fs_archive;

static struct {
    uint64_t boot;
    fs_archive ar[ARCHIVES];
    uint64_t next;
    uint32_t priority;
} F;

static char g_romfs[PATH_MAX];
static fs_handle g_base = FS_HANDLE_INVALID;
static char g_prefix[PATH_MAX];

void ctr_fs_configure(const char *romfs)
{
    const char *env = getenv("RELIFT_ROMFS");
    snprintf(g_romfs, sizeof g_romfs, "%s", env && *env ? env : romfs ? romfs : "");
    if (g_base != FS_HANDLE_INVALID)
        fs_host_close(g_base);
    g_base = FS_HANDLE_INVALID;
    g_prefix[0] = 0;
}

static void fresh(void)
{
    if (F.boot == ctr_p.boot_ns && F.boot)
        return;
    for (unsigned i = 0; i < ARCHIVES; i++)
        if (F.ar[i].used && F.ar[i].mount)
            rl_save_close(F.ar[i].mount);
    memset(&F, 0, sizeof F);
    F.boot = ctr_p.boot_ns;
    F.next = 0x100000001ull;
}

static uint32_t host_error(int e)
{
    switch (e) {
    case ENOENT:
    case ENOTDIR:
        return FS_NOT_FOUND;
    case EEXIST:
        return FS_EXISTS;
    case ENOTEMPTY:
        return FS_NOT_EMPTY;
    case ENOSPC:
        return FS_NO_SPACE;
    case ENAMETOOLONG:
        return FS_PATH_TOO_LONG;
    case EACCES:
    case EPERM:
    case EROFS:
        return FS_DENIED;
    default:
        return FS_IO;
    }
}

static fs_handle walk_host_root(const char *path, bool create);

static bool project_dir(const char *leaf, char *out, size_t size)
{
    const char *id = rl_settings_game();
    char name[128], root[PATH_MAX];
    if (!id || !*id || id[strspn(id, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-")] ||
        snprintf(name, sizeof name, "3ds-%s", id) >= (int)sizeof name ||
        !rl_file_save_path(root, sizeof root, name, "") || !rl_file_save_path_in(out, size, root, leaf))
        return false;
    size_t prefix = strlen(root) - strlen(name);
    if (!g_prefix[0]) {
        memcpy(g_prefix, root, prefix);
        g_prefix[prefix] = 0;
    } else if (strlen(g_prefix) != prefix || memcmp(g_prefix, root, prefix)) {
        return false;
    }
    return true;
}

static bool extra_dir(uint8_t media, uint32_t hi, uint32_t lo, char *out, size_t size)
{
    char leaf[48];
    snprintf(leaf, sizeof leaf, "extdata/%u-%08x%08x", (unsigned)media, hi, lo);
    return project_dir(leaf, out, size);
}

bool ctr_fs_host_dir(uint32_t archive, char *out, size_t size)
{
    switch (archive) {
    case AR_SDMC:
    case AR_SDMC_WRITE_ONLY:
        return project_dir("sdmc", out, size);
    case AR_SAVEDATA:
        return project_dir("savedata", out, size);
    default:
        return false;
    }
}

/** @brief Reads the path the request sent in static buffer index as type and size: UTF-8 text in out, or the bytes of a binary path. */
/** @brief Appends code point u as UTF-8 at out + *n, leaving room for a terminator in cap; false when it does not fit. */
static bool utf8_put(uint32_t u, char *out, size_t *n, size_t cap)
{
    char b[4];
    size_t m = 0;
    if (u < 0x80) {
        b[m++] = (char)u;
    } else if (u < 0x800) {
        b[m++] = (char)(0xC0 | u >> 6);
        b[m++] = (char)(0x80 | (u & 0x3F));
    } else if (u < 0x10000) {
        b[m++] = (char)(0xE0 | u >> 12);
        b[m++] = (char)(0x80 | ((u >> 6) & 0x3F));
        b[m++] = (char)(0x80 | (u & 0x3F));
    } else {
        b[m++] = (char)(0xF0 | u >> 18);
        b[m++] = (char)(0x80 | ((u >> 12) & 0x3F));
        b[m++] = (char)(0x80 | ((u >> 6) & 0x3F));
        b[m++] = (char)(0x80 | (u & 0x3F));
    }
    if (*n + m + 1 >= cap)
        return false;
    memcpy(out + *n, b, m);
    *n += m;
    return true;
}

static uint32_t read_path(const ctr_call *k, uint32_t index, uint32_t type, uint32_t size, char *out, size_t cap,
                          uint32_t *len)
{
    uint32_t addr = 0, have = 0;
    *len = 0;
    out[0] = 0;
    if (type == PATH_EMPTY)
        return CTR_OK;
    if (!ctr_in_static(k, index, &addr, &have) || have < size)
        return FS_INVALID_PATH;
    if (size > 0x400)
        return FS_PATH_TOO_LONG;
    uint8_t raw[0x400];
    if (size && !ctr_read(addr, raw, size))
        return FS_INVALID_PATH;
    if (type == PATH_BINARY) {
        if (size > cap)
            return FS_PATH_TOO_LONG;
        memcpy(out, raw, size);
        *len = size;
        return CTR_OK;
    }
    size_t n = 0;
    if (type == PATH_ASCII) {
        for (uint32_t i = 0; i < size && raw[i]; i++) {
            if (n + 1 >= cap)
                return FS_PATH_TOO_LONG;
            out[n++] = (char)raw[i];
        }
    } else if (type == PATH_UTF16) {
        for (uint32_t i = 0; i + 1 < size; i += 2) {
            uint32_t u = raw[i] | (uint32_t)raw[i + 1] << 8;
            if (!u)
                break;
            if (u >= 0xD800 && u < 0xDC00 && i + 3 < size) {
                uint32_t lo = raw[i + 2] | (uint32_t)raw[i + 3] << 8;
                if (lo >= 0xDC00 && lo < 0xE000) {
                    u = 0x10000u + ((u - 0xD800u) << 10) + (lo - 0xDC00u);
                    i += 2;
                }
            }
            if (!utf8_put(u, out, &n, cap))
                return FS_PATH_TOO_LONG;
        }
    } else {
        return FS_INVALID_PATH;
    }
    out[n] = 0;
    *len = (uint32_t)n;
    return CTR_OK;
}

/** @brief The host path of the archive path p under root, after the checks of the file header. */
static uint32_t host_path(const char *root, const char *p, char *out, size_t cap)
{
    if (p[0] != '/')
        return FS_INVALID_PATH;
    size_t n = (size_t)snprintf(out, cap, "%s", root);
    if (n >= cap)
        return FS_PATH_TOO_LONG;
    const char *s = p;
    while (*s) {
        while (*s == '/')
            s++;
        if (!*s)
            break;
        const char *e = strchr(s, '/');
        size_t m = e ? (size_t)(e - s) : strlen(s);
        if ((m == 1 && s[0] == '.') || (m == 2 && s[0] == '.' && s[1] == '.') || memchr(s, '\\', m) || memchr(s, ':', m))
            return FS_INVALID_PATH;
        if (n + 1 + m + 1 > cap)
            return FS_PATH_TOO_LONG;
        out[n++] = '/';
        memcpy(out + n, s, m);
        n += m;
        out[n] = 0;
        s += m;
    }
    return CTR_OK;
}

static fs_handle descend(fs_handle parent, const char *name)
{
    fs_handle next = fs_host_directory(parent, name);
    int e = errno;
    fs_host_close(parent);
    errno = e;
    return next;
}

static fs_handle walk_host_root(const char *path, bool create)
{
    size_t prefix = strlen(g_prefix);
    if (!prefix || strncmp(path, g_prefix, prefix)) {
        errno = EACCES;
        return FS_HANDLE_INVALID;
    }
    if (g_base == FS_HANDLE_INVALID) {
        g_base = fs_host_user_base(g_prefix);
        if (g_base == FS_HANDLE_INVALID && create && errno == ENOENT && rl_file_save_make_parents(g_prefix))
            g_base = fs_host_user_base(g_prefix);
        if (g_base == FS_HANDLE_INVALID)
            return FS_HANDLE_INVALID;
    }
    char full[PATH_MAX];
    if (snprintf(full, sizeof full, "%s", path + prefix) >= (int)sizeof full) {
        errno = ENAMETOOLONG;
        return FS_HANDLE_INVALID;
    }
    fs_handle dir = fs_host_directory(g_base, ".");
    char *p = full;
    while (dir != FS_HANDLE_INVALID && *p) {
        p += strspn(p, "/");
        char *end = p + strcspn(p, "/");
        char sep = *end;
        *end = 0;
        if (!strcmp(p, "..") || strpbrk(p, "\\:")) {
            fs_host_close(dir);
            errno = EACCES;
            return FS_HANDLE_INVALID;
        }
        if (*p && strcmp(p, ".")) {
            fs_handle next = fs_host_directory(dir, p);
            if (next == FS_HANDLE_INVALID && create && errno == ENOENT &&
                (!fs_host_mkdir(dir, p) || errno == EEXIST))
                next = fs_host_directory(dir, p);
            int e = errno;
            fs_host_close(dir);
            dir = next;
            errno = e;
        }
        p = end + (sep != 0);
    }
    return dir;
}

static fs_handle file_root(const char *path) { return walk_host_root(path, false); }

static bool owned_file(int fd)
{
#if defined(_WIN32)
    BY_HANDLE_FILE_INFORMATION info;
    fs_handle h = (fs_handle)_get_osfhandle(fd);
    return GetFileInformationByHandle(h, &info) && info.nNumberOfLinks == 1;
#else
    struct stat st;
    return fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1;
#endif
}

static fs_handle walk_to_parent(fs_handle dir, char *path, char **leaf)
{
    char *name = path + 1;
    while (dir != FS_HANDLE_INVALID) {
        char *slash = strchr(name, '/');
        if (!slash)
            break;
        *slash = 0;
        dir = descend(dir, name);
        name = slash + 1;
    }
    *leaf = name;
    return dir;
}

static fs_handle entry_parent(const char *root, char *path, char **leaf)
{
    return walk_to_parent(file_root(root), path, leaf);
}

static int confined_open(const char *root, char *path, int flags)
{
    char *name;
    fs_handle dir = entry_parent(root, path, &name);
    if (dir == FS_HANDLE_INVALID)
        return -1;
    fs_entry entry;
    int fd = -1;
    if (!(flags & O_EXCL) && !fs_host_stat(dir, name, &entry) && !entry.regular)
        errno = EACCES;
    else
        fd = fs_host_file(dir, name, flags);
    int e = errno;
    fs_host_close(dir);
    if (fd >= 0 && !owned_file(fd)) {
        close(fd);
        fd = -1;
        e = EACCES;
    }
    errno = e;
    return fd;
}

static fs_archive *archive_of(uint32_t lo, uint32_t hi)
{
    uint64_t h = (uint64_t)hi << 32 | lo;
    for (unsigned i = 0; i < ARCHIVES; i++)
        if (F.ar[i].used && F.ar[i].handle == h)
            return &F.ar[i];
    return NULL;
}

/** @name File sessions. */
/** @{ */
typedef struct fs_file {
    int fd;
    uint64_t base, length;
    bool romfs, write, bounded;
    uint32_t priority;
} fs_file;

static void file_drop(ctr_obj *o)
{
    ctr_session *s = (ctr_session *)o;
    fs_file *f = s->state;
    if (f) {
        if (f->fd >= 0)
            close(f->fd);
        free(f);
        s->state = NULL;
    }
}

static uint64_t u64_of(const uint32_t *w) { return w[0] | (uint64_t)w[1] << 32; }

static uint64_t file_size(fs_file *f)
{
    if (f->bounded)
        return f->length;
    struct stat st;
    if (f->fd < 0 || fstat(f->fd, &st) != 0)
        return 0;
    return (uint64_t)st.st_size > f->base ? (uint64_t)st.st_size - f->base : 0;
}

static int file_read(ctr_call *k)
{
    fs_file *f = k->s->state;
    uint64_t at = u64_of(&k->cmd[1]);
    uint32_t size = k->cmd[3], addr = 0, len = 0;
    if (!f || f->fd < 0)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (!ctr_in_mapped(k, 0, &addr, &len) || len < size)
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    if (f->bounded && (at > f->length || size > f->length - at))
        return ctr_unsupported(k, "read beyond the subfile view");
    uint32_t done = 0;
    uint8_t buf[0x4000];
    while (done < size) {
        uint32_t want = size - done < sizeof buf ? size - done : (uint32_t)sizeof buf;
        ssize_t got = pread(f->fd, buf, want, (off_t)(f->base + at + done));
        if (got < 0)
            return ctr_reply(k, host_error(errno), 1);
        if (got == 0)
            break;
        ctr_write(addr + done, buf, (uint32_t)got);
        done += (uint32_t)got;
    }
    k->cmd[2] = done;
    ctr_reply(k, CTR_OK, 2);
    ctr_reply_mapped(k, 0);
    return 0;
}

static int file_write(ctr_call *k)
{
    fs_file *f = k->s->state;
    uint64_t at = u64_of(&k->cmd[1]);
    uint32_t size = k->cmd[3], addr = 0, len = 0;
    if (!f || f->fd < 0)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (f->bounded) {
        k->cmd[2] = 0;
        ctr_reply(k, FS_UNSUPPORTED_OPEN_FLAGS, 2);
        ctr_reply_mapped(k, 0);
        return 0;
    }
    if (!f->write)
        return ctr_reply(k, FS_DENIED, 1);
    if (!ctr_in_mapped(k, 0, &addr, &len) || len < size)
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    uint32_t done = 0;
    uint8_t buf[0x4000];
    while (done < size) {
        uint32_t n = size - done < sizeof buf ? size - done : (uint32_t)sizeof buf;
        ctr_read(addr + done, buf, n);
        ssize_t put = pwrite(f->fd, buf, n, (off_t)(at + done));
        if (put <= 0)
            return ctr_reply(k, host_error(put < 0 ? errno : ENOSPC), 1);
        done += (uint32_t)put;
    }
    k->cmd[2] = done;
    ctr_reply(k, CTR_OK, 2);
    ctr_reply_mapped(k, 0);
    return 0;
}

static int file_get_size(ctr_call *k)
{
    fs_file *f = k->s->state;
    if (!f || f->fd < 0)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    uint64_t n = file_size(f);
    k->cmd[2] = (uint32_t)n;
    k->cmd[3] = (uint32_t)(n >> 32);
    return ctr_reply(k, CTR_OK, 3);
}

static int file_set_size(ctr_call *k)
{
    fs_file *f = k->s->state;
    uint64_t n = u64_of(&k->cmd[1]);
    if (!f || f->fd < 0)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (f->bounded)
        return ctr_reply(k, FS_UNSUPPORTED_OPEN_FLAGS, 1);
    if (!f->write)
        return ctr_reply(k, FS_DENIED, 1);
    if (ftruncate(f->fd, (off_t)n) != 0)
        return ctr_reply(k, host_error(errno), 1);
    return ctr_reply(k, CTR_OK, 1);
}

static int file_get_attributes(ctr_call *k)
{
    k->cmd[2] = 0;
    return ctr_reply(k, CTR_OK, 2);
}

static int file_close(ctr_call *k)
{
    fs_file *f = k->s->state;
    if (f && f->fd >= 0) {
        close(f->fd);
        f->fd = -1;
    }
    return ctr_reply(k, CTR_OK, 1);
}

static int file_flush(ctr_call *k)
{
    fs_file *f = k->s->state;
    if (f && f->fd >= 0 && f->bounded)
        return ctr_reply(k, FS_UNSUPPORTED_OPEN_FLAGS, 1);
    if (f && f->fd >= 0 && f->write && fsync(f->fd) != 0)
        return ctr_reply(k, host_error(errno), 1);
    return ctr_reply(k, CTR_OK, 1);
}

static int file_set_priority(ctr_call *k)
{
    fs_file *f = k->s->state;
    if (f)
        f->priority = k->cmd[1];
    return ctr_reply(k, CTR_OK, 1);
}

static int file_get_priority(ctr_call *k)
{
    fs_file *f = k->s->state;
    k->cmd[2] = f ? f->priority : 0;
    return ctr_reply(k, CTR_OK, 2);
}

static int file_open_view(ctr_call *k);

static int file_get_available(ctr_call *k)
{
    if (k->cmd[0] != 0x0C010100u)
        return ctr_unsupported(k, "GetAvailable request layout");
    fs_file *f = k->s->state;
    if (!f || f->fd < 0 || f->bounded || !f->romfs || f->base)
        return ctr_unsupported(k, "GetAvailable requires an open RomFS file without a subfile view");
    uint64_t at = u64_of(k->cmd + 1), requested = u64_of(k->cmd + 3);
    if (!requested || requested > UINT32_MAX)
        return ctr_unsupported(k, "GetAvailable request size outside the supported range");
    struct stat st;
    if (fstat(f->fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
        return ctr_unsupported(k, "GetAvailable backing file size unavailable");
    uint64_t size = (uint64_t)st.st_size;
    if (at >= size)
        return ctr_unsupported(k, "GetAvailable offset at or beyond end of file");
    uint64_t available = size - at;
    if (available > requested)
        available = requested;
    uint8_t buf[0x4000];
    uint64_t done = 0;
    while (done < available) {
        size_t want = available - done < sizeof buf ? (size_t)(available - done) : sizeof buf;
        ssize_t got = pread(f->fd, buf, want, (off_t)(at + done));
        if (got <= 0)
            return ctr_unsupported(k, "GetAvailable backing file read failed or ended early");
        done += (uint64_t)got;
    }
    k->cmd[2] = (uint32_t)done;
    k->cmd[3] = (uint32_t)(done >> 32);
    return ctr_reply(k, CTR_OK, 3);
}

/// coverage: 3ds/ipc fs:USER:File:0x0C01
/// coverage: 3ds/ipc fs:USER:File:0x0801 fs:USER:File:0x080C fs:USER:File:0x0802 fs:USER:File:0x0803 fs:USER:File:0x0804 fs:USER:File:0x0805 fs:USER:File:0x0806 fs:USER:File:0x0808 fs:USER:File:0x0809 fs:USER:File:0x080A fs:USER:File:0x080B
static const ctr_cmd file_cmds[] = {
    { 0x0801, "OpenSubFile", file_open_view },        { 0x0802, "Read", file_read },
    { 0x0803, "Write", file_write },        { 0x0804, "GetSize", file_get_size },
    { 0x0805, "SetSize", file_set_size },   { 0x0806, "GetAttributes", file_get_attributes },
    { 0x0807, "SetAttributes", NULL },      { 0x0808, "Close", file_close },
    { 0x0809, "Flush", file_flush },        { 0x080A, "SetPriority", file_set_priority },
    { 0x080B, "GetPriority", file_get_priority }, { 0x080C, "OpenLinkFile", file_open_view },
    { 0x0C01, "GetAvailable", file_get_available },
};

CTR_SERVICE_TABLE(file, file_cmds)

static const ctr_service g_file_service = { "fs:USER file", file_handle, file_name };

static int reply_session(ctr_call *k, ctr_session *s)
{
    ctr_obj *o = &s->o;
    ctr_reply_handles(k, CTR_OK, 1, &o, 1);
    ctr_obj_unref(o);
    return 0;
}

static int file_open_view(ctr_call *k)
{
    bool sub = k->r.id == 0x0801;
    if (k->cmd[0] != (sub ? 0x08010100u : 0x080C0000u))
        return ctr_unsupported(k, "unexpected file view packet");
    fs_file *parent = k->s->state;
    if (!parent || parent->fd < 0)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (parent->bounded) {
        if (!sub)
            return ctr_unsupported(k, "OpenLinkFile on a subfile");
        return ctr_reply(k, FS_UNSUPPORTED_OPEN_FLAGS, 1);
    }
    uint64_t at = sub ? u64_of(k->cmd + 1) : 0;
    uint64_t length = sub ? u64_of(k->cmd + 3) : 0;
    uint64_t size = file_size(parent);
    if (at > size || length > size - at)
        return ctr_reply(k, FS_WRITE_BEYOND_END, 1);
    int fd = dup(parent->fd);
    if (fd < 0)
        return ctr_reply(k, host_error(errno), 1);
    fs_file *child = malloc(sizeof *child);
    ctr_session *session = child ? ctr_session_new(&g_file_service) : NULL;
    if (!session) {
        free(child);
        close(fd);
        return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
    }
    *child = *parent;
    child->fd = fd;
    child->base += at;
    child->length = length;
    child->bounded = sub;
    session->state = child;
    session->o.drop = file_drop;
    uint32_t handle, result = ctr_handle_add(&session->o, &handle);
    ctr_obj_unref(&session->o);
    ctr_reply(k, result, 1);
    if (result == CTR_OK) {
        k->cmd[0] = ctr_ipc_header(k->r.id, 1, 2);
        k->cmd[2] = 0x10u;
        k->cmd[3] = handle;
    }
    return 0;
}

static int new_file(ctr_call *k, int fd, uint64_t base, bool romfs, bool write)
{
    fs_file *f = calloc(1, sizeof *f);
    ctr_session *s = f ? ctr_session_new(&g_file_service) : NULL;
    if (!s) {
        free(f);
        close(fd);
        return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
    }
    f->fd = fd;
    f->base = base;
    f->romfs = romfs;
    f->write = write;
    s->state = f;
    s->o.drop = file_drop;
    return reply_session(k, s);
}
/** @} */

/** @name Directory sessions. */
/** @{ */
typedef struct fs_dirent {
    char name[256];
    bool dir;
    uint64_t size;
} fs_dirent;

typedef struct fs_dir {
    fs_dirent *e;
    uint32_t n, at;
    uint32_t priority;
} fs_dir;

static void dir_drop(ctr_obj *o)
{
    ctr_session *s = (ctr_session *)o;
    fs_dir *d = s->state;
    if (d) {
        free(d->e);
        free(d);
        s->state = NULL;
    }
}

static void put_entry(uint8_t *out, const fs_dirent *e)
{
    memset(out, 0, ENTRY_SIZE);
    size_t u = 0;
    const unsigned char *p = (const unsigned char *)e->name;
    while (*p && u < 0x105) {
        uint32_t c = *p++;
        if (c >= 0xF0 && p[0] && p[1] && p[2]) {
            c = (c & 7u) << 18 | (p[0] & 0x3Fu) << 12 | (p[1] & 0x3Fu) << 6 | (p[2] & 0x3Fu);
            p += 3;
        } else if (c >= 0xE0 && p[0] && p[1]) {
            c = (c & 0xFu) << 12 | (p[0] & 0x3Fu) << 6 | (p[1] & 0x3Fu);
            p += 2;
        } else if (c >= 0xC0 && p[0]) {
            c = (c & 0x1Fu) << 6 | (p[0] & 0x3Fu);
            p += 1;
        }
        if (c >= 0x10000 && u + 2 < 0x106) {
            c -= 0x10000;
            out[2 * u] = (uint8_t)(0xD800 + (c >> 10));
            out[2 * u + 1] = (uint8_t)((0xD800 + (c >> 10)) >> 8);
            u++;
            c = 0xDC00 + (c & 0x3FF);
        }
        out[2 * u] = (uint8_t)c;
        out[2 * u + 1] = (uint8_t)(c >> 8);
        u++;
    }
    const char *dot = e->dir ? NULL : strrchr(e->name, '.');
    size_t stem = dot ? (size_t)(dot - e->name) : strlen(e->name);
    for (size_t i = 0; i < 8 && i < stem; i++) {
        char ch = e->name[i];
        out[0x20C + i] = (uint8_t)(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
    }
    for (size_t i = 0; dot && i < 3 && dot[1 + i]; i++) {
        char ch = dot[1 + i];
        out[0x216 + i] = (uint8_t)(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
    }
    out[0x21A] = 1;
    uint32_t attr = e->dir ? ATTR_DIRECTORY : 0;
    for (unsigned i = 0; i < 4; i++)
        out[0x21C + i] = (uint8_t)(attr >> (8 * i));
    for (unsigned i = 0; i < 8; i++)
        out[0x220 + i] = (uint8_t)(e->size >> (8 * i));
}

static int dir_read(ctr_call *k)
{
    fs_dir *d = k->s->state;
    uint32_t want = k->cmd[1], addr = 0, len = 0;
    if (!d)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (!ctr_in_mapped(k, 0, &addr, &len))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    if (want > len / ENTRY_SIZE)
        want = len / ENTRY_SIZE;
    uint32_t n = 0;
    uint8_t e[ENTRY_SIZE];
    while (n < want && d->at < d->n) {
        put_entry(e, &d->e[d->at++]);
        ctr_write(addr + n * ENTRY_SIZE, e, ENTRY_SIZE);
        n++;
    }
    k->cmd[2] = n;
    ctr_reply(k, CTR_OK, 2);
    ctr_reply_mapped(k, 0);
    return 0;
}

static int dir_close(ctr_call *k) { return ctr_reply(k, CTR_OK, 1); }

static int dir_set_priority(ctr_call *k)
{
    fs_dir *d = k->s->state;
    if (d)
        d->priority = k->cmd[1];
    return ctr_reply(k, CTR_OK, 1);
}

static int dir_get_priority(ctr_call *k)
{
    fs_dir *d = k->s->state;
    k->cmd[2] = d ? d->priority : 0;
    return ctr_reply(k, CTR_OK, 2);
}

/// coverage:region 3ds/ipc kind=entries prefix=fs:USER:Directory:
static const ctr_cmd dir_cmds[] = {
    { 0x0801, "Read", dir_read },
    { 0x0802, "Close", dir_close },
    { 0x0803, "SetPriority", dir_set_priority },
    { 0x0804, "GetPriority", dir_get_priority },
};
/// coverage:end

CTR_SERVICE_TABLE(dir, dir_cmds)

static const ctr_service g_dir_service = { "fs:USER directory", dir_handle, dir_name };

static int entry_cmp(const void *a, const void *b) { return strcmp(((const fs_dirent *)a)->name, ((const fs_dirent *)b)->name); }

/** @brief A metadata table of the RomFS image: directories (records of 0x18 bytes and the name) or files (0x20). */
typedef struct romfs_table {
    uint8_t *b;
    uint32_t len, fixed;
} romfs_table;

static uint32_t get32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/** @brief The record at offset at of t, NULL when it or its name passes the table's end. */
static const uint8_t *romfs_rec(const romfs_table *t, uint32_t at)
{
    if (at >= t->len || t->len - at < t->fixed)
        return NULL;
    const uint8_t *r = t->b + at;
    uint32_t name = get32(r + t->fixed - 4);
    return name <= t->len - at - t->fixed && !(name & 1u) ? r : NULL;
}

/** @brief The UTF-8 name of record r of t into out; false when it does not fit. */
static bool romfs_name(const romfs_table *t, const uint8_t *r, char *out, size_t cap)
{
    uint32_t bytes = get32(r + t->fixed - 4);
    const uint8_t *s = r + t->fixed;
    size_t n = 0;
    out[0] = 0;
    for (uint32_t i = 0; i + 1 < bytes; i += 2) {
        uint32_t u = s[i] | (uint32_t)s[i + 1] << 8;
        if (u >= 0xD800 && u < 0xDC00 && i + 3 < bytes) {
            uint32_t lo = s[i + 2] | (uint32_t)s[i + 3] << 8;
            if (lo >= 0xDC00 && lo < 0xE000) {
                u = 0x10000u + ((u - 0xD800u) << 10) + (lo - 0xDC00u);
                i += 2;
            }
        }
        if (!utf8_put(u, out, &n, cap))
            return false;
    }
    out[n] = 0;
    return true;
}

/** @brief Reads the table at the header's words off and len of the image fd into t. */
static uint32_t romfs_table_read(int fd, const uint8_t *hdr, unsigned word, uint32_t fixed, romfs_table *t)
{
    uint32_t off = get32(hdr + 4 * word), len = get32(hdr + 4 * word + 4);
    t->fixed = fixed;
    t->len = len;
    t->b = malloc(len ? len : 1u);
    if (!t->b)
        return CTR_OUT_OF_MEMORY;
    if (len && pread(fd, t->b, len, (off_t)off) != (ssize_t)len)
        return FS_IO;
    return CTR_OK;
}

static bool dirent_push(fs_dir *d, uint32_t *cap, const romfs_table *t, const uint8_t *r, bool dir)
{
    if (d->n == *cap) {
        uint32_t grown = *cap ? *cap * 2u : 16u;
        fs_dirent *e = realloc(d->e, grown * sizeof *e);
        if (!e)
            return false;
        d->e = e;
        *cap = grown;
    }
    fs_dirent *e = &d->e[d->n];
    if (!romfs_name(t, r, e->name, sizeof e->name))
        return false;
    e->dir = dir;
    e->size = dir ? 0 : get32(r + 0x10) | (uint64_t)get32(r + 0x14) << 32;
    d->n++;
    return true;
}

/**
 * @brief The entries of directory path of the program's RomFS image (its level 3 header and the directory and file
 * metadata, read from the image file): the subdirectories, then the files, each in the order of the image's lists.
 */
static uint32_t romfs_list(const char *path, fs_dir *d)
{
    if (path[0] && path[0] != '/')
        return FS_INVALID_PATH;
    int fd = open(g_romfs, O_RDONLY | O_BINARY);
    if (fd < 0)
        return host_error(errno);
    uint8_t hdr[0x28];
    romfs_table dirs = { 0 }, files = { 0 };
    uint32_t r = pread(fd, hdr, sizeof hdr, 0) == (ssize_t)sizeof hdr && get32(hdr) >= 0x28 ? CTR_OK : FS_IO;
    if (r == CTR_OK)
        r = romfs_table_read(fd, hdr, 3, 0x18, &dirs);
    if (r == CTR_OK)
        r = romfs_table_read(fd, hdr, 7, 0x20, &files);
    close(fd);
    uint32_t cap = 0;
    char name[256];
    const uint8_t *cur = r == CTR_OK ? romfs_rec(&dirs, 0) : NULL;
    if (r == CTR_OK && !cur)
        r = FS_IO;
    for (const char *s = path; r == CTR_OK && *s;) {
        while (*s == '/')
            s++;
        if (!*s)
            break;
        const char *e = strchr(s, '/');
        size_t m = e ? (size_t)(e - s) : strlen(s);
        if ((m == 1 && s[0] == '.') || (m == 2 && s[0] == '.' && s[1] == '.') || memchr(s, '\\', m) || memchr(s, ':', m)) {
            r = FS_INVALID_PATH;
            break;
        }
        uint32_t child = get32(cur + 8), steps = 0;
        cur = NULL;
        while (child != 0xFFFFFFFFu && steps++ <= dirs.len / 0x18u) {
            const uint8_t *c = romfs_rec(&dirs, child);
            if (!c || !romfs_name(&dirs, c, name, sizeof name))
                break;
            if (strlen(name) == m && !memcmp(name, s, m)) {
                cur = c;
                break;
            }
            child = get32(c + 4);
        }
        if (!cur)
            r = FS_NOT_FOUND;
        s += m;
    }
    for (unsigned kind = 0; r == CTR_OK && kind < 2; kind++) {
        const romfs_table *t = kind ? &files : &dirs;
        uint32_t next = get32(cur + (kind ? 12 : 8)), steps = 0;
        while (r == CTR_OK && next != 0xFFFFFFFFu) {
            const uint8_t *c = romfs_rec(t, next);
            if (!c || steps++ > t->len / t->fixed)
                r = FS_IO;
            else if (!dirent_push(d, &cap, t, c, !kind))
                r = CTR_OUT_OF_MEMORY;
            else
                next = get32(c + 4);
        }
    }
    free(dirs.b);
    free(files.b);
    return r;
}
/** @} */

/** @name The fs:USER commands. */
/** @{ */
static int ok(ctr_call *k) { return ctr_reply(k, CTR_OK, 1); }

static int word(ctr_call *k, uint32_t v)
{
    k->cmd[2] = v;
    return ctr_reply(k, CTR_OK, 2);
}

/** @brief Opens archive id with the path in static buffer index: its slot in *out. */
static uint32_t open_archive(ctr_call *k, uint32_t id, uint32_t type, uint32_t size, uint32_t index, fs_archive **out,
                             int *stop)
{
    char path[0x400];
    uint32_t len = 0;
    uint32_t r = read_path(k, index, type, size, path, sizeof path, &len);
    *stop = 0;
    if (r != CTR_OK)
        return r;
    fs_archive *a = NULL;
    for (unsigned i = 0; i < ARCHIVES && !a; i++)
        if (!F.ar[i].used)
            a = &F.ar[i];
    if (!a)
        return CTR_OUT_OF_HANDLES;
    memset(a, 0, sizeof *a);
    a->id = id;
    switch (id) {
    case AR_ROMFS:
        if (!g_romfs[0])
            return FS_NOT_FOUND;
        a->read_only = true;
        break;
    case AR_SDMC:
    case AR_SDMC_WRITE_ONLY: {
        if (!ctr_fs_host_dir(id, a->root, sizeof a->root))
            return FS_IO;
        fs_handle dir = walk_host_root(a->root, true);
        if (dir == FS_HANDLE_INVALID) {
            int e = errno;
            if (e == ENOSYS) {
                *stop = ctr_unsupported(k, "host handle-relative 3DS SD archive root");
                return CTR_OK;
            }
            return host_error(e);
        }
        fs_host_close(dir);
        break;
    }
    case AR_SAVEDATA: {
        char dir[PATH_MAX];
        if (!ctr_fs_host_dir(id, dir, sizeof dir))
            return FS_IO;
        char *slash = strrchr(dir, '/');
        if (!slash)
            return FS_IO;
        char first = slash[1];
        slash[1] = 0;
        fs_handle parent = walk_host_root(dir, true);
        slash[1] = first;
        int e = errno;
        if (parent != FS_HANDLE_INVALID) {
            e = rl_save_open_at(dir, (intptr_t)parent, &a->mount);
            fs_host_close(parent);
        }
        if (e == ENOSYS) {
            *stop = ctr_unsupported(k, "host handle-relative 3DS save journal");
            return CTR_OK;
        }
        if (e)
            return host_error(e);
        snprintf(a->root, sizeof a->root, "%s", rl_save_root(a->mount));
        break;
    }
    case AR_EXTDATA: {
        uint8_t b[12] = { 0 };
        if (type != PATH_BINARY || len < 12)
            return FS_INVALID_PATH;
        memcpy(b, path, 12);
        uint32_t lo = b[4] | (uint32_t)b[5] << 8 | (uint32_t)b[6] << 16 | (uint32_t)b[7] << 24;
        uint32_t hi = b[8] | (uint32_t)b[9] << 8 | (uint32_t)b[10] << 16 | (uint32_t)b[11] << 24;
        if (!extra_dir(b[0], hi, lo, a->root, sizeof a->root))
            return FS_IO;
        fs_handle dir = file_root(a->root);
        if (dir == FS_HANDLE_INVALID) {
            if (errno == ENOSYS) {
                *stop = ctr_unsupported(k, "host handle-relative 3DS extdata root");
                return CTR_OK;
            }
            return host_error(errno);
        }
        fs_host_close(dir);
        break;
    }
    default:
        *stop = ctr_unsupported(k, "archive 0x%08x", id);
        return CTR_OK;
    }
    a->used = true;
    a->handle = F.next++;
    *out = a;
    return CTR_OK;
}

static int fs_open_archive(ctr_call *k)
{
    uint32_t id = k->cmd[1], type = k->cmd[2], size = k->cmd[3];
    fs_archive *a = NULL;
    int stop = 0;
    uint32_t r = open_archive(k, id, type, size, 0, &a, &stop);
    if (stop)
        return stop;
    if (r != CTR_OK)
        return ctr_reply(k, r, 1);
    k->cmd[2] = (uint32_t)a->handle;
    k->cmd[3] = (uint32_t)(a->handle >> 32);
    return ctr_reply(k, CTR_OK, 3);
}

static void archive_close(fs_archive *a)
{
    if (a->mount)
        rl_save_close(a->mount);
    memset(a, 0, sizeof *a);
}

static int fs_close_archive(ctr_call *k)
{
    fs_archive *a = archive_of(k->cmd[1], k->cmd[2]);
    if (!a)
        return ctr_reply(k, FS_BAD_ARCHIVE, 1);
    archive_close(a);
    return ctr_reply(k, CTR_OK, 1);
}

/** @brief Opens the file path (of type and size, static buffer index) of archive a with flags into a file session reply. */
static int open_in(ctr_call *k, fs_archive *a, uint32_t type, uint32_t size, uint32_t index, uint32_t flags)
{
    char path[0x400];
    uint32_t len = 0;
    uint32_t r = read_path(k, index, type, size, path, sizeof path, &len);
    if (r != CTR_OK)
        return ctr_reply(k, r, 1);
    if (a->id == AR_ROMFS) {
        if (type != PATH_BINARY || len != 12)
            return ctr_unsupported(k, "a RomFS file path of type %u and %u bytes", type, len);
        if (flags & (OPEN_WRITE | OPEN_CREATE))
            return ctr_reply(k, FS_DENIED, 1);
        int fd = open(g_romfs, O_RDONLY | O_BINARY);
        if (fd < 0)
            return ctr_reply(k, host_error(errno), 1);
        return new_file(k, fd, 0, true, false);
    }
    char relative[sizeof path];
    if ((r = host_path("", path, relative, sizeof relative)) != CTR_OK)
        return ctr_reply(k, r, 1);
    if (!relative[0])
        return ctr_reply(k, FS_NOT_FOUND, 1);
    bool write = (flags & OPEN_WRITE) != 0;
    int mode = write ? O_RDWR : O_RDONLY;
    if (flags & OPEN_CREATE)
        mode |= O_CREAT;
    int fd = confined_open(a->root, relative, mode | O_BINARY);
    if (fd < 0 && errno == ENOSYS)
        return ctr_unsupported(k, "host handle-relative 3DS file open");
    if (fd < 0)
        return ctr_reply(k, host_error(errno), 1);
    return new_file(k, fd, 0, false, write);
}

static int fs_open_file(ctr_call *k)
{
    fs_archive *a = archive_of(k->cmd[2], k->cmd[3]);
    uint32_t type = k->cmd[4], size = k->cmd[5], flags = k->cmd[6];
    if (!a)
        return ctr_reply(k, FS_BAD_ARCHIVE, 1);
    return open_in(k, a, type, size, 0, flags);
}

static int fs_open_file_directly(ctr_call *k)
{
    uint32_t id = k->cmd[2], atype = k->cmd[3], asize = k->cmd[4];
    uint32_t ftype = k->cmd[5], fsize = k->cmd[6], flags = k->cmd[7];
    fs_archive *a = NULL;
    int stop = 0;
    uint32_t r = open_archive(k, id, atype, asize, 2, &a, &stop);
    if (stop)
        return stop;
    if (r != CTR_OK)
        return ctr_reply(k, r, 1);
    int out = open_in(k, a, ftype, fsize, 0, flags);
    archive_close(a);
    return out;
}

/** @brief The host path of the path an archive command sent (archive in words lo, hi; path type, size at t, s). */
static uint32_t command_entry(ctr_call *k, uint32_t lo, uint32_t hi, uint32_t type, uint32_t size, uint32_t index,
                              char *host, size_t cap, fs_archive **out)
{
    fs_archive *a = archive_of(lo, hi);
    if (!a)
        return FS_BAD_ARCHIVE;
    if (a->id == AR_ROMFS)
        return FS_DENIED;
    char path[0x400];
    uint32_t len = 0;
    uint32_t r = read_path(k, index, type, size, path, sizeof path, &len);
    if (r != CTR_OK)
        return r;
    if (out)
        *out = a;
    return host_path("", path, host, cap);
}

static int unlink_entry(ctr_call *k, bool directory)
{
    char path[0x400];
    fs_archive *a = NULL;
    uint32_t r = command_entry(k, k->cmd[2], k->cmd[3], k->cmd[4], k->cmd[5], 0, path, sizeof path, &a);
    if (r != CTR_OK || !path[0])
        return ctr_reply(k, r != CTR_OK ? r : directory ? FS_DENIED : FS_NOT_FOUND, 1);
    char *name;
    fs_handle dir = entry_parent(a->root, path, &name);
    int e = errno;
    if (dir != FS_HANDLE_INVALID) {
        fs_entry entry;
        if (fs_host_stat(dir, name, &entry))
            e = errno;
        else if (directory ? !entry.directory : !entry.regular)
            e = ENOENT;
        else
            e = fs_host_unlink(dir, name, directory) ? errno : 0;
        fs_host_close(dir);
    }
    if (e == ENOSYS)
        return ctr_unsupported(k, "host handle-relative 3DS entry deletion");
    return ctr_reply(k, e ? host_error(e) : CTR_OK, 1);
}

static int fs_delete_file(ctr_call *k) { return unlink_entry(k, false); }
static int fs_delete_directory(ctr_call *k) { return unlink_entry(k, true); }

static int rename_exclusive(fs_handle src, const char *from, fs_handle dst, const char *to)
{
#if defined(_WIN32)
    return fs_host_rename(src, from, dst, to);
#elif defined(__linux__) && defined(SYS_renameat2)
    enum { NO_REPLACE = 1 };
    return (int)syscall(SYS_renameat2, src, from, dst, to, NO_REPLACE);
#elif defined(__APPLE__)
    return renameatx_np(src, from, dst, to, RENAME_EXCL);
#else
    (void)src;
    (void)from;
    (void)dst;
    (void)to;
    errno = ENOSYS;
    return -1;
#endif
}

static int rename_below(fs_handle root, char *from, char *to, bool want_dir)
{
    char *old, *name;
    fs_handle src = walk_to_parent(fs_host_directory(root, "."), from, &old);
    if (src == FS_HANDLE_INVALID)
        return errno;
    fs_handle dst = walk_to_parent(fs_host_directory(root, "."), to, &name);
    int e = errno;
    if (dst != FS_HANDLE_INVALID) {
        fs_entry entry;
        if (fs_host_stat(src, old, &entry))
            e = errno;
        else if (want_dir ? !entry.directory : !entry.regular)
            e = ENOENT;
        else
            e = rename_exclusive(src, old, dst, name) ? errno : 0;
        fs_host_close(dst);
    }
    fs_host_close(src);
    return e;
}

static int rename_entry(ctr_call *k, bool want_dir)
{
    char from[FS_GUEST_PATH + 1], to[FS_GUEST_PATH + 1];
    fs_archive *a = NULL, *b = NULL;
    uint32_t r = command_entry(k, k->cmd[2], k->cmd[3], k->cmd[4], k->cmd[5], 1, from, sizeof from, &a);
    if (r == CTR_OK)
        r = command_entry(k, k->cmd[6], k->cmd[7], k->cmd[8], k->cmd[9], 2, to, sizeof to, &b);
    if (r != CTR_OK)
        return ctr_reply(k, r, 1);
    if (a != b)
        return ctr_reply(k, FS_DIFFERENT_ARCHIVES, 1);
    if (!from[0] || !to[0])
        return ctr_reply(k, FS_DENIED, 1);
    fs_handle root = file_root(a->root);
    int e = errno;
    if (root != FS_HANDLE_INVALID) {
        e = rename_below(root, from, to, want_dir);
        fs_host_close(root);
    }
    if (e == ENOSYS || e == EOPNOTSUPP)
        return ctr_unsupported(k, "host no-replace 3DS archive rename");
    return ctr_reply(k, e ? host_error(e) : CTR_OK, 1);
}

static int fs_rename_file(ctr_call *k) { return rename_entry(k, false); }
static int fs_rename_directory(ctr_call *k) { return rename_entry(k, true); }

static int remove_entry_tree(fs_handle parent, const char *name, size_t remaining)
{
    fs_handle dir = fs_host_directory(parent, name);
    if (dir == FS_HANDLE_INVALID)
        return errno;
    fs_iter it;
    int e = 0;
    if (fs_iter_start(dir, &it)) {
        e = errno;
    } else {
        char child[FS_GUEST_PATH + 1];
        int next = 0;
        while (!e && (next = fs_iter_next(dir, &it, child)) > 0) {
            if (!strcmp(child, ".") || !strcmp(child, ".."))
                continue;
            fs_entry entry;
            if (fs_host_stat(dir, child, &entry)) {
                e = errno;
            } else if (entry.directory) {
                size_t step = strlen(child) + 1;
                e = step > remaining ? ENAMETOOLONG : remove_entry_tree(dir, child, remaining - step);
            } else if (fs_host_unlink(dir, child, false)) {
                e = errno;
            }
        }
        if (next < 0)
            e = errno;
        fs_iter_end(&it);
    }
    fs_host_close(dir);
    if (!e && fs_host_unlink(parent, name, true))
        e = errno;
    return e;
}

static int fs_delete_directory_recursively(ctr_call *k)
{
    char path[FS_GUEST_PATH + 1];
    fs_archive *a = NULL;
    uint32_t r = command_entry(k, k->cmd[2], k->cmd[3], k->cmd[4], k->cmd[5], 0, path, sizeof path, &a);
    if (r != CTR_OK || !path[0])
        return ctr_reply(k, r != CTR_OK ? r : FS_DENIED, 1);
    size_t remaining = FS_GUEST_PATH - strlen(path);
    char *name;
    fs_handle dir = entry_parent(a->root, path, &name);
    int e = errno;
    if (dir != FS_HANDLE_INVALID) {
        e = remove_entry_tree(dir, name, remaining);
        fs_host_close(dir);
    }
    if (e == ENOSYS)
        return ctr_unsupported(k, "host handle-relative 3DS recursive deletion");
    return ctr_reply(k, e ? host_error(e) : CTR_OK, 1);
}

static int create_error(ctr_call *k, int e)
{
    if (e == ENOSYS)
        return ctr_unsupported(k, "host handle-relative 3DS entry creation");
    return ctr_reply(k, host_error(e), 1);
}

static int fs_create_file(ctr_call *k)
{
    char path[0x400];
    fs_archive *a = NULL;
    uint32_t r = command_entry(k, k->cmd[2], k->cmd[3], k->cmd[4], k->cmd[5], 0, path, sizeof path, &a);
    if (r != CTR_OK || !path[0])
        return ctr_reply(k, r != CTR_OK ? r : FS_EXISTS, 1);
    uint64_t size = u64_of(&k->cmd[7]);
    off_t length = (off_t)size;
    if (length < 0 || (uint64_t)length != size)
        return ctr_reply(k, FS_NO_SPACE, 1);
    int fd = confined_open(a->root, path, O_RDWR | O_CREAT | O_EXCL | O_BINARY);
    if (fd < 0)
        return create_error(k, errno);
    if (size && ftruncate(fd, length) != 0)
        r = host_error(errno);
    close(fd);
    return ctr_reply(k, r, 1);
}

static int fs_create_directory(ctr_call *k)
{
    char path[0x400];
    fs_archive *a = NULL;
    uint32_t r = command_entry(k, k->cmd[2], k->cmd[3], k->cmd[4], k->cmd[5], 0, path, sizeof path, &a);
    if (r != CTR_OK || !path[0])
        return ctr_reply(k, r != CTR_OK ? r : FS_EXISTS, 1);
    char *name;
    fs_handle dir = entry_parent(a->root, path, &name);
    if (dir == FS_HANDLE_INVALID)
        return create_error(k, errno);
    int rc = fs_host_mkdir(dir, name);
    int e = errno;
    fs_host_close(dir);
    return rc ? create_error(k, e) : ctr_reply(k, CTR_OK, 1);
}

static int list_owned_directory(fs_handle dir, fs_dir *d)
{
    fs_iter it;
    if (fs_iter_start(dir, &it))
        return errno;
    size_t cap = 0;
    int next = 0, error = 0;
    char name[FS_GUEST_PATH + 1];
    while ((next = fs_iter_next(dir, &it, name)) > 0) {
        size_t length = strlen(name);
        if (!strcmp(name, ".") || !strcmp(name, "..") || strpbrk(name, ":\\") || length >= sizeof d->e[0].name)
            continue;
        fs_entry entry;
        if (fs_host_stat(dir, name, &entry)) {
            if (errno == ENOENT)
                continue;
            error = errno;
            break;
        }
        if (!entry.directory && !entry.regular)
            continue;
        if (d->n == cap) {
            size_t grown = cap ? cap * 2 : 16;
            if (grown <= cap || grown > UINT32_MAX || grown > SIZE_MAX / sizeof *d->e) {
                error = ENOMEM;
                break;
            }
            fs_dirent *entries = realloc(d->e, grown * sizeof *entries);
            if (!entries) {
                error = ENOMEM;
                break;
            }
            d->e = entries;
            cap = grown;
        }
        fs_dirent *entry_out = &d->e[d->n++];
        memcpy(entry_out->name, name, length + 1);
        entry_out->dir = entry.directory;
        entry_out->size = entry.directory ? 0 : entry.size;
    }
    if (next < 0)
        error = errno;
    fs_iter_end(&it);
    if (!error && d->n > 1)
        qsort(d->e, d->n, sizeof *d->e, entry_cmp);
    return error;
}

static int list_archive_directory(const char *root, char *path, fs_dir *d)
{
    fs_handle dir;
    if (!*path) {
        dir = file_root(root);
    } else {
        char *name;
        dir = entry_parent(root, path, &name);
        if (dir != FS_HANDLE_INVALID)
            dir = descend(dir, name);
    }
    if (dir == FS_HANDLE_INVALID)
        return errno;
    int error = list_owned_directory(dir, d);
    fs_host_close(dir);
    return error;
}

static int fs_open_directory(ctr_call *k)
{
    fs_archive *a = archive_of(k->cmd[1], k->cmd[2]);
    uint32_t type = k->cmd[3], size = k->cmd[4];
    if (!a)
        return ctr_reply(k, FS_BAD_ARCHIVE, 1);
    char path[FS_GUEST_PATH + 1], relative[FS_GUEST_PATH + 1];
    uint32_t len = 0;
    uint32_t r = read_path(k, 0, type, size, path, sizeof path, &len);
    if (r == CTR_OK && a->id == AR_ROMFS && type != PATH_ASCII && type != PATH_UTF16 && type != PATH_EMPTY)
        r = FS_INVALID_PATH;
    if (r == CTR_OK && a->id != AR_ROMFS)
        r = host_path("", path, relative, sizeof relative);
    fs_dir *d = r == CTR_OK ? calloc(1, sizeof *d) : NULL;
    if (r == CTR_OK && !d)
        r = CTR_OUT_OF_MEMORY;
    if (r == CTR_OK) {
        if (a->id == AR_ROMFS) {
            r = romfs_list(path, d);
        } else {
            int error = list_archive_directory(a->root, relative, d);
            if (error == ENOSYS) {
                free(d->e);
                free(d);
                return ctr_unsupported(k, "host handle-relative 3DS directory listing");
            }
            if (error)
                r = error == ENOMEM ? CTR_OUT_OF_MEMORY : host_error(error);
        }
    }
    ctr_session *s = r == CTR_OK ? ctr_session_new(&g_dir_service) : NULL;
    if (r == CTR_OK && !s)
        r = CTR_OUT_OF_MEMORY;
    if (r != CTR_OK) {
        if (d)
            free(d->e);
        free(d);
        return ctr_reply(k, r, 1);
    }
    s->state = d;
    s->o.drop = dir_drop;
    return reply_session(k, s);
}

/** @brief https://3dbrew.org/wiki/FS:ControlArchive defines action 0 as commit. Relift discards
 * uncommitted work on close and recovers a whole generation on remount using a publication marker. */
static int fs_control_archive(ctr_call *k)
{
    fs_archive *a = archive_of(k->cmd[1], k->cmd[2]);
    uint32_t action = k->cmd[3];
    if (!a)
        return ctr_reply(k, FS_BAD_ARCHIVE, 1);
    if (action == 0) {
        if (a->mount) {
            int e = rl_save_commit(a->mount);
            if (e == ENOSYS)
                return ctr_unsupported(k, "host handle-relative 3DS save commit");
            if (e)
                return ctr_reply(k, host_error(e), 1);
        }
        ctr_reply(k, CTR_OK, 1);
        ctr_reply_mapped(k, 0);
        ctr_reply_mapped(k, 1);
        return 0;
    }
    if (action == 1) {
        uint32_t in = 0, in_len = 0, out = 0, out_len = 0;
        if (!ctr_in_mapped(k, 0, &in, &in_len) || !ctr_in_mapped(k, 1, &out, &out_len) || out_len < 8 || in_len > 0x400)
            return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
        uint8_t raw[0x400];
        ctr_read(in, raw, in_len);
        if (!a->root[0])
            return ctr_unsupported(k, "timestamp of an image archive");
        char path[FS_GUEST_PATH + 1], relative[FS_GUEST_PATH + 1];
        size_t n = 0;
        for (uint32_t i = 0; i + 1 < in_len; i += 2) {
            uint32_t u = raw[i] | (uint32_t)raw[i + 1] << 8;
            if (!u)
                break;
            if (u >= 0xD800 && u < 0xE000)
                return ctr_unsupported(k, "surrogate in archive timestamp path");
            if (!utf8_put(u, path, &n, sizeof path))
                return ctr_reply(k, FS_PATH_TOO_LONG, 1);
        }
        path[n] = 0;
        uint32_t r = host_path("", path, relative, sizeof relative);
        if (r != CTR_OK)
            return ctr_reply(k, r, 1);
        char *name = NULL;
        fs_handle dir = *relative ? entry_parent(a->root, relative, &name) : file_root(a->root);
        fs_entry entry;
        int e = errno;
        if (dir != FS_HANDLE_INVALID) {
            e = fs_host_stat(dir, name ? name : ".", &entry) ? errno : 0;
            fs_host_close(dir);
        }
        if (e == ENOSYS)
            return ctr_unsupported(k, "host handle-relative 3DS archive timestamp");
        if (e || (!entry.directory && !entry.regular))
            return ctr_reply(k, e ? host_error(e) : FS_DENIED, 1);
        int64_t secs = (int64_t)entry.modified - 946684800;
        uint64_t ms = secs > 0 ? (uint64_t)secs * 1000u : 0;
        uint8_t b[8];
        for (unsigned i = 0; i < 8; i++)
            b[i] = (uint8_t)(ms >> (8 * i));
        ctr_write(out, b, 8);
        ctr_reply(k, CTR_OK, 1);
        ctr_reply_mapped(k, 0);
        ctr_reply_mapped(k, 1);
        return 0;
    }
    return ctr_unsupported(k, "archive action 0x%x", action);
}

/** @brief https://3dbrew.org/wiki/FS:GetFreeBytes returns a 64-bit byte count. */
static int fs_get_free_bytes(ctr_call *k)
{
    fs_archive *a = archive_of(k->cmd[1], k->cmd[2]);
    if (!a)
        return ctr_reply(k, FS_BAD_ARCHIVE, 1);
    uint64_t n = 0;
    if (a->root[0]) {
        fs_handle root = file_root(a->root);
        int e = errno;
        if (root != FS_HANDLE_INVALID) {
            e = fs_host_space(root, false, &n) ? errno : 0;
            fs_host_close(root);
        }
        if (e == ENOSYS)
            return ctr_unsupported(k, "host handle-relative 3DS free space");
        if (e)
            return ctr_reply(k, host_error(e), 1);
    }
    k->cmd[2] = (uint32_t)n;
    k->cmd[3] = (uint32_t)(n >> 32);
    return ctr_reply(k, CTR_OK, 3);
}

static int fs_sdmc_resource(ctr_call *k)
{
    char dir[PATH_MAX];
    uint64_t total, avail;
    if (!ctr_fs_host_dir(AR_SDMC, dir, sizeof dir))
        return ctr_reply(k, FS_IO, 1);
    fs_handle root = walk_host_root(dir, true);
    int e = errno;
    if (root != FS_HANDLE_INVALID) {
        e = fs_host_space(root, true, &total) || fs_host_space(root, false, &avail) ? errno : 0;
        fs_host_close(root);
    }
    if (e == ENOSYS)
        return ctr_unsupported(k, "host handle-relative 3DS SD capacity");
    if (e)
        return ctr_reply(k, host_error(e), 1);
    uint64_t cluster = 0x8000;
    uint64_t t = total / cluster, f = avail / cluster;
    k->cmd[2] = 0x200;
    k->cmd[3] = (uint32_t)cluster;
    k->cmd[4] = t > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)t;
    k->cmd[5] = f > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)f;
    return ctr_reply(k, CTR_OK, 5);
}

/** @brief https://3dbrew.org/wiki/FS:GetArchiveResource uses FS_SystemMediaType, not FS_MediaType.
 * libctru include/3ds/services/fs.h assigns SYSTEM_MEDIATYPE_SD value 2. */
static int fs_archive_resource(ctr_call *k)
{
    if (k->cmd[0] != 0x08490040u || k->cmd[1] != 2)
        return ctr_unsupported(k, "GetArchiveResource for system medium 0x%x", k->cmd[1]);
    return fs_sdmc_resource(k);
}

static int fs_is_sdmc_detected(ctr_call *k) { return word(k, 1); }
static int fs_is_sdmc_writable(ctr_call *k) { return word(k, 1); }
static int fs_card_slot_is_inserted(ctr_call *k) { return word(k, 0); }

static int fs_product_info(ctr_call *k)
{
    if (k->cmd[0] != 0x082E0040u)
        return ctr_unsupported(k, "expected a process ID");
    if (k->cmd[1] != ctr_p.pid)
        return ctr_unsupported(k, "product metadata for another process");
    const rl_3ds_identity *id = ctr_p.identity;
    static const uint8_t empty[16];
    if (!id || !id->maker_code || memcmp(id->product_code, empty, sizeof empty) == 0)
        return ctr_unsupported(k, "NCCH product metadata is unavailable");
    for (unsigned i = 0; i < 4; i++) {
        const uint8_t *p = id->product_code + 4u * i;
        k->cmd[2 + i] = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    }
    k->cmd[6] = id->maker_code | (uint32_t)id->remaster_version << 16;
    return ctr_reply(k, CTR_OK, 6);
}

enum { EXT_ICON_SIZE = 0x36C0 };

static fs_handle ext_icon_root(bool create)
{
    char path[PATH_MAX];
    if (!project_dir("extdata-icons", path, sizeof path)) {
        errno = EINVAL;
        return FS_HANDLE_INVALID;
    }
    return walk_host_root(path, create);
}

static int ext_icon_remove(uint32_t id)
{
    fs_handle root = ext_icon_root(false);
    if (root == FS_HANDLE_INVALID)
        return errno == ENOENT || errno == ENOTDIR ? 0 : errno;
    char name[9];
    snprintf(name, sizeof name, "%08x", id);
    int e = fs_host_unlink(root, name, false) ? errno : 0;
    fs_host_close(root);
    return e == ENOENT ? 0 : e;
}

static int ext_icon_write(uint32_t id, const uint8_t *icon)
{
    fs_handle root = ext_icon_root(true);
    if (root == FS_HANDLE_INVALID)
        return errno;
    char name[9];
    snprintf(name, sizeof name, "%08x", id);
    int fd = fs_host_file(root, name, O_WRONLY | O_CREAT | O_EXCL | O_BINARY);
    if (fd < 0) {
        int e = errno;
        fs_host_close(root);
        return e;
    }
    size_t at = 0;
    int e = 0;
    while (at < EXT_ICON_SIZE) {
        ssize_t n = write(fd, icon + at, EXT_ICON_SIZE - at);
        if (n <= 0) {
            e = n < 0 ? errno : EIO;
            break;
        }
        at += (size_t)n;
    }
    if (close(fd) && !e)
        e = errno;
    if (e)
        fs_host_unlink(root, name, false);
    fs_host_close(root);
    return e;
}

static bool ext_icon_input(ctr_call *k, uint8_t *icon)
{
    uint32_t addr, size;
    return k->cmd[0] == 0x08510242u && k->cmd[1] == 1 && !k->cmd[4] &&
           k->cmd[7] == UINT32_MAX && k->cmd[8] == UINT32_MAX && k->cmd[9] == EXT_ICON_SIZE &&
           k->cmd[10] == (EXT_ICON_SIZE << 4 | 0xAu) && ctr_in_mapped(k, 0, &addr, &size) &&
           size == EXT_ICON_SIZE && ctr_mem_ok(addr, size, false) && ctr_read(addr, icon, size) &&
           !memcmp(icon, "SMDH", 4);
}

static int fs_create_ext_save_data(ctr_call *k)
{
    uint32_t lo = k->cmd[2], hi = k->cmd[3];
    uint8_t media = (uint8_t)k->cmd[1];
    char dir[PATH_MAX];
    if (!extra_dir(media, hi, lo, dir, sizeof dir))
        return ctr_reply(k, FS_IO, 1);
    bool staged = false;
    if (media == 1 && lo && !hi) {
        fs_handle previous = file_root(dir);
        if (previous != FS_HANDLE_INVALID) {
            fs_host_close(previous);
        } else if (errno == ENOENT) {
            uint8_t icon[EXT_ICON_SIZE];
            bool supplied = ext_icon_input(k, icon);
            int e = ext_icon_remove(lo);
            if (supplied) {
                if (!e)
                    e = ext_icon_write(lo, icon);
                if (e)
                    return ctr_reply(k, host_error(e), 1);
                staged = true;
            }
        }
    }
    fs_handle root = walk_host_root(dir, true);
    if (root == FS_HANDLE_INVALID) {
        int e = errno;
        if (staged)
            ext_icon_remove(lo);
        if (e == ENOSYS)
            return ctr_unsupported(k, "host handle-relative 3DS create extdata");
        return ctr_reply(k, host_error(e), 1);
    }
    fs_host_close(root);
    ctr_reply(k, CTR_OK, 1);
    ctr_reply_mapped(k, 0);
    return 0;
}

static int ext_icon_open(uint32_t id)
{
    fs_handle root = ext_icon_root(false);
    if (root == FS_HANDLE_INVALID)
        return -1;
    char name[9];
    snprintf(name, sizeof name, "%08x", id);
    fs_entry entry;
    int fd = -1;
    if (!fs_host_stat(root, name, &entry)) {
        if (entry.regular)
            fd = fs_host_file(root, name, O_RDONLY | O_BINARY);
        else
            errno = EACCES;
    }
    int e = errno;
    fs_host_close(root);
    errno = e;
    return fd;
}

static int fs_read_ext_save_data_icon(ctr_call *k)
{
    uint32_t addr, size;
    if (k->cmd[0] != 0x08530142u || k->cmd[1] != 1 || !k->cmd[2] || k->cmd[3] || k->cmd[4] ||
        k->cmd[5] != EXT_ICON_SIZE || k->cmd[6] != (EXT_ICON_SIZE << 4 | 0xCu) ||
        !ctr_in_mapped(k, 0, &addr, &size) || size != EXT_ICON_SIZE || !ctr_mem_ok(addr, size, true))
        return ctr_unsupported(k, "ReadExtSaveDataIcon medium or buffer outside the supported form");
    char dir[PATH_MAX];
    if (!extra_dir(1, 0, k->cmd[2], dir, sizeof dir))
        return ctr_unsupported(k, "ReadExtSaveDataIcon archive path unavailable");
    fs_handle archive = file_root(dir);
    if (archive == FS_HANDLE_INVALID)
        return ctr_unsupported(k, "ReadExtSaveDataIcon archive absent or unavailable");
    fs_host_close(archive);
    int fd = ext_icon_open(k->cmd[2]);
    if (fd < 0)
        return ctr_unsupported(k, "ReadExtSaveDataIcon icon absent or unavailable");
    uint8_t icon[EXT_ICON_SIZE];
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == EXT_ICON_SIZE;
    size_t at = 0;
    while (ok && at < sizeof icon) {
        ssize_t n = read(fd, icon + at, sizeof icon - at);
        if (n <= 0)
            ok = false;
        else
            at += (size_t)n;
    }
    close(fd);
    if (!ok || memcmp(icon, "SMDH", 4) || !ctr_write(addr, icon, size))
        return ctr_unsupported(k, "ReadExtSaveDataIcon backing read or copyout");
    k->cmd[2] = size;
    ctr_reply(k, CTR_OK, 2);
    ctr_reply_mapped(k, 0);
    return 0;
}

static int fs_delete_ext_save_data(ctr_call *k)
{
    uint32_t lo = k->cmd[2], hi = k->cmd[3];
    char dir[PATH_MAX];
    if (!extra_dir((uint8_t)k->cmd[1], hi, lo, dir, sizeof dir))
        return ctr_reply(k, FS_NOT_FOUND, 1);
    char *slash = strrchr(dir, '/');
    const char *name = slash ? slash + 1 : dir;
    if (slash)
        *slash = 0;
    fs_handle parent = file_root(!slash ? "." : slash == dir ? "/" : dir);
    int e = errno;
    if (parent != FS_HANDLE_INVALID) {
        fs_entry entry;
        if ((uint8_t)k->cmd[1] == 1 && lo && !hi && !fs_host_stat(parent, name, &entry)) {
            e = ext_icon_remove(lo);
            if (e) {
                fs_host_close(parent);
                return ctr_reply(k, host_error(e), 1);
            }
        }
        e = remove_entry_tree(parent, name, FS_GUEST_PATH);
        fs_host_close(parent);
    }
    if (e == ENOSYS)
        return ctr_unsupported(k, "host handle-relative 3DS extra save deletion");
    return ctr_reply(k, e ? host_error(e) : CTR_OK, 1);
}

static int fs_set_priority(ctr_call *k)
{
    F.priority = k->cmd[1];
    return ctr_reply(k, CTR_OK, 1);
}

static int fs_get_priority(ctr_call *k) { return word(k, F.priority); }

/// coverage: 3ds/ipc fs:USER:0x0801 fs:USER:0x0802 fs:USER:0x0803 fs:USER:0x0804 fs:USER:0x0805 fs:USER:0x0806 fs:USER:0x0807 fs:USER:0x0808 fs:USER:0x0809 fs:USER:0x080A fs:USER:0x080B fs:USER:0x080C fs:USER:0x080D fs:USER:0x080E fs:USER:0x0812 fs:USER:0x0814 fs:USER:0x0817 fs:USER:0x0818 fs:USER:0x0821 fs:USER:0x082E fs:USER:0x0849 fs:USER:0x0851 fs:USER:0x0852 fs:USER:0x0861 fs:USER:0x0862 fs:USER:0x0863
/// coverage: 3ds/ipc fs:USER:0x0870 fs:USER:0x085A fs:USER:0x085B
static int fs_archive_query(ctr_call *k)
{
    if (k->r.id == 0x0870) {
        uint32_t addr = 0, size = 0;
        uint8_t empty = 1;
        if (k->cmd[0] != 0x087000C2u || k->cmd[1] != AR_ROMFS || k->cmd[2] != PATH_EMPTY ||
            k->cmd[3] != 1 || !ctr_in_static(k, 0, &addr, &size) || size != 1 ||
            !ctr_read(addr, &empty, 1) || empty)
            return ctr_unsupported(k, "CheckArchive only supports the canonical empty RomFS path");
        if (!g_romfs[0])
            return ctr_reply(k, FS_NOT_FOUND, 1);
        int fd = open(g_romfs, O_RDONLY | O_BINARY);
        if (fd < 0)
            return ctr_unsupported(k, "CheckArchive cannot verify the staged RomFS");
        close(fd);
        return ctr_reply(k, CTR_OK, 1);
    }
    bool set = k->r.id == 0x085A;
    if (k->cmd[0] != ctr_ipc_header(k->r.id, set ? 3 : 2, 0))
        return ctr_unsupported(k, "expected an archive handle and canonical priority IPC");
    fs_archive *a = archive_of(k->cmd[1], k->cmd[2]);
    if (!a || a->id != AR_ROMFS)
        return ctr_unsupported(k, "priority outside a verified RomFS archive handle");
    if (set) {
        a->priority = k->cmd[3];
        a->priority_set = true;
        return ctr_reply(k, CTR_OK, 1);
    }
    if (!a->priority_set)
        return ctr_unsupported(k, "unset RomFS archive priority");
    k->cmd[2] = a->priority;
    return ctr_reply(k, CTR_OK, 2);
}

/// coverage: 3ds/ipc fs:USER:0x0853
static const ctr_cmd fs_cmds[] = {
    { 0x0801, "Initialize", ok },
    { 0x0802, "OpenFile", fs_open_file },
    { 0x0803, "OpenFileDirectly", fs_open_file_directly },
    { 0x0804, "DeleteFile", fs_delete_file },
    { 0x0805, "RenameFile", fs_rename_file },
    { 0x0806, "DeleteDirectory", fs_delete_directory },
    { 0x0807, "DeleteDirectoryRecursively", fs_delete_directory_recursively },
    { 0x0808, "CreateFile", fs_create_file },
    { 0x0809, "CreateDirectory", fs_create_directory },
    { 0x080A, "RenameDirectory", fs_rename_directory },
    { 0x080B, "OpenDirectory", fs_open_directory },
    { 0x080C, "OpenArchive", fs_open_archive },
    { 0x080D, "ControlArchive", fs_control_archive },
    { 0x080E, "CloseArchive", fs_close_archive },
    { 0x0812, "GetFreeBytes", fs_get_free_bytes },
    { 0x0813, "GetCardType", NULL },
    { 0x0814, "GetSdmcArchiveResource", fs_sdmc_resource },
    { 0x0817, "IsSdmcDetected", fs_is_sdmc_detected },
    { 0x0818, "IsSdmcWritable", fs_is_sdmc_writable },
    { 0x0821, "CardSlotIsInserted", fs_card_slot_is_inserted },
    { 0x082E, "GetProductInfo", fs_product_info },
    { 0x082F, "GetProgramLaunchInfo", NULL },
    { 0x0849, "GetArchiveResource", fs_archive_resource },
    { 0x0851, "CreateExtSaveData", fs_create_ext_save_data },
    { 0x0852, "DeleteExtSaveData", fs_delete_ext_save_data },
    { 0x0853, "ReadExtSaveDataIcon", fs_read_ext_save_data_icon },
    { 0x085A, "SetArchivePriority", fs_archive_query },
    { 0x085B, "GetArchivePriority", fs_archive_query },
    { 0x0861, "InitializeWithSdkVersion", ok },
    { 0x0862, "SetPriority", fs_set_priority },
    { 0x0863, "GetPriority", fs_get_priority },
    { 0x0870, "CheckArchive", fs_archive_query },
};

static int fs_dispatch(rl_ctx *c, ctr_session *s, uint32_t *cmd)
{
    fresh();
    return ctr_dispatch(c, s, cmd, fs_cmds, sizeof fs_cmds / sizeof fs_cmds[0]);
}

static const char *fs_name(uint32_t id) { return ctr_cmd_name(fs_cmds, sizeof fs_cmds / sizeof fs_cmds[0], id); }

const ctr_service ctr_srv_fs_user = { "fs:USER", fs_dispatch, fs_name };
/** @} */