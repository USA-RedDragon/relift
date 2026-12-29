/**
 * @file filesave.c
 * @brief Whole-file replacement that two processes (two copies of a game, or
 * one launched twice) can do on one path at once: each writes its own
 * temporary file, named by process id and a per-process count, syncs it and
 * publishes it, so a reader sees one writer's whole file and a writer never
 * loses its temporary to the other. Exclusive publication never replaces an
 * existing destination.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#elif defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "core.h"
#include <relift/save_paths.h>

#include <relift/settings.h>

#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#if defined(__wasi__)
#include <wasi/api.h>
#endif

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#include <wchar.h>
#else
#include <unistd.h>
#if !defined(__wasi__)
#include <sys/file.h>
#endif
#if defined(__linux__)
#include <linux/fs.h>
#include <sys/syscall.h>
#endif
#endif

static _Atomic unsigned g_count;

typedef enum publish_mode { REPLACE, REPLACE_IF_CHANGED, EXCLUSIVE } publish_mode;

/* Only for operations that can be reissued without changing their meaning.
 * In particular, do not use this for close or for buffered stream writes. */
#define RETRY_EINTR(result, call, failed) do { \
    (result) = (call); \
} while ((failed) && errno == EINTR)

#if defined(_WIN32)
static wchar_t *to_wide(const char *path, unsigned cp, DWORD flags)
{
    int n = MultiByteToWideChar(cp, flags, path, -1, NULL, 0);
    if (!n) {
        errno = EINVAL;
        return NULL;
    }
    wchar_t *wide = malloc((size_t)n * sizeof *wide);
    if (wide && !MultiByteToWideChar(cp, flags, path, -1, wide, n)) {
        free(wide);
        errno = EINVAL;
        return NULL;
    }
    return wide;
}

static wchar_t *wide_path(const char *path)
{
    wchar_t *in = to_wide(path, CP_UTF8, MB_ERR_INVALID_CHARS);
    if (!in)
        return NULL;
    /* The path helpers can append a component with '/' even to a verbatim prefix. */
    for (wchar_t *p = in; *p; p++)
        if (*p == L'/')
            *p = L'\\';
    if (!wcsncmp(in, L"\\\\?\\", 4) || !wcsncmp(in, L"\\\\.\\", 4))
        return in;

    /* Resolve relative paths and dot segments before switching off Win32 normalization. */
    DWORD n = GetFullPathNameW(in, 0, NULL, NULL);
    if (!n || n > 32767) {
        free(in);
        errno = n ? ENAMETOOLONG : EINVAL;
        return NULL;
    }
    /* Reserve room to prepend either the drive or UNC prefix without another allocation. */
    wchar_t *out = malloc(((size_t)n + 8) * sizeof *out);
    if (!out) {
        free(in);
        return NULL;
    }
    wchar_t *full = out + 8;
    DWORD got = GetFullPathNameW(in, n, full, NULL);
    free(in);
    if (!got || got >= n) {
        free(out);
        errno = EINVAL;
        return NULL;
    }
    /* CreateDirectoryW has a lower legacy limit than opening a file. */
    if (got < MAX_PATH - 12) {
        wmemmove(out, full, (size_t)got + 1);
    } else if (!wcsncmp(full, L"\\\\", 2)) {
        wmemmove(out + 8, full + 2, (size_t)got - 1);
        wmemcpy(out, L"\\\\?\\UNC\\", 8);
    } else {
        wmemmove(out + 4, full, (size_t)got + 1);
        wmemcpy(out, L"\\\\?\\", 4);
    }
    if (wcslen(out) >= 32767) {
        free(out);
        errno = ENAMETOOLONG;
        return NULL;
    }
    return out;
}

static bool make_parents(wchar_t *path)
{
    /* Never attempt to create the drive root, UNC server/share or device namespace. */
    wchar_t *p = path;
    bool namespaced = !wcsncmp(p, L"\\\\?\\", 4) || !wcsncmp(p, L"\\\\.\\", 4);
    if (namespaced)
        p += 4;
    if ((!namespaced && !wcsncmp(p, L"\\\\", 2)) ||
        (namespaced && (p[0] == L'U' || p[0] == L'u') && (p[1] == L'N' || p[1] == L'n') &&
         (p[2] == L'C' || p[2] == L'c') && p[3] == L'\\')) {
        p = wcschr(p + (namespaced ? 4 : 2), L'\\');
        if (p)
            p = wcschr(p + 1, L'\\');
    } else {
        p = wcschr(p, L'\\');
    }
    while (p && (p = wcschr(p + 1, L'\\'))) {
        *p = L'\0';
        int r;
        RETRY_EINTR(r, _wmkdir(path), r < 0);
        bool ok = r == 0;
        if (r < 0 && errno == EEXIST) {
            DWORD attrs = GetFileAttributesW(path);
            if (attrs != INVALID_FILE_ATTRIBUTES) {
                ok = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
                if (!ok)
                    errno = ENOTDIR;
            }
        }
        *p = L'\\';
        if (!ok)
            return false;
    }
    return true;
}

static FILE *open_read(const wchar_t *path)
{
    FILE *f;
    RETRY_EINTR(f, _wfopen(path, L"rb"), !f);
    return f;
}

static FILE *open_target(const rl_file_save *save) { return open_read(save->target); }
static int remove_temporary(const rl_file_save *save)
{
    int r;
    RETRY_EINTR(r, _wremove(save->tmp), r < 0);
    return r;
}

/* Synchronous Win32 APIs do not report POSIX signal interruptions. Don't
 * equate a Win32 cancellation/error with EINTR or retry an ambiguous move. */
static bool move(const rl_file_save *save, bool exclusive)
{
    DWORD flags = MOVEFILE_WRITE_THROUGH | (exclusive ? 0 : MOVEFILE_REPLACE_EXISTING);
    if (MoveFileExW(save->tmp, save->target, flags))
        return true;
    errno = EIO;
    return false;
}

static bool sync_file(FILE *f)
{
    intptr_t handle = _get_osfhandle(_fileno(f));
    if (handle == -1)
        return false;
    if (!FlushFileBuffers((HANDLE)handle)) {
        errno = EIO;
        return false;
    }
    return true;
}
#else
static FILE *open_read(const char *path)
{
    FILE *f;
    RETRY_EINTR(f, fopen(path, "rb"), !f);
    return f;
}

static FILE *open_target(const rl_file_save *save) { return open_read(save->path); }
static int remove_temporary(const rl_file_save *save)
{
    int r;
    RETRY_EINTR(r, unlink(save->tmp), r < 0);
    return r;
}

static bool sync_fd(int fd)
{
    int r;
    RETRY_EINTR(r, fsync(fd), r < 0);
    return r == 0;
}

static bool sync_file(FILE *f)
{
    int fd = fileno(f);
#ifdef F_FULLFSYNC
    int r;
    RETRY_EINTR(r, fcntl(fd, F_FULLFSYNC), r < 0);
    if (r == 0)
        return true;
    /* Not every macOS filesystem/device supports the stronger flush. */
    if (errno != EINVAL && errno != ENOTSUP && errno != ENOTTY && errno != ENOSYS)
        return false;
#endif
    return sync_fd(fd);
}

#if !defined(__wasi__)
static int open_parent(const char *path)
{
    const char *slash = strrchr(path, '/');
    char *parent = NULL;
    if (slash && slash != path) {
        size_t len = (size_t)(slash - path);
        parent = malloc(len + 1);
        if (!parent)
            return -1;
        memcpy(parent, path, len);
        parent[len] = '\0';
    }
    int fd;
    RETRY_EINTR(fd, open(parent ? parent : slash ? "/" : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC), fd < 0);
    int error = errno;
    free(parent);
    errno = error;
    return fd;
}

static bool sync_and_close(int fd)
{
    bool ok = sync_fd(fd);
    int error = errno;
    /* Do not retry close: on supported hosts the descriptor may already be gone. */
    if (close(fd) != 0 && ok)
        return false;
    errno = error;
    return ok;
}
#endif

static bool make_parents(char *path)
{
    for (char *p = path + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        int r = mkdir(path, 0777);
        bool interrupted = r < 0 && errno == EINTR;
        if (interrupted)
            RETRY_EINTR(r, mkdir(path, 0777), r < 0);
        if (r < 0 && errno == EEXIST) {
            struct stat st;
            RETRY_EINTR(r, stat(path, &st), r < 0);
            if (r == 0 && !S_ISDIR(st.st_mode)) {
                errno = ENOTDIR;
                r = -1;
            }
            if (!interrupted && r == 0) {
                *p = '/';
                continue; /* Already present; no new name to sync. */
            }
        }
#if !defined(__wasi__)
        if (r == 0) {
            /* The later sync covers this directory's contents, not its own name. */
            int fd = open_parent(path);
            if (fd < 0 || !sync_and_close(fd)) {
                *p = '/';
                return false;
            }
        }
#endif
        *p = '/';
        if (r != 0)
            return false;
    }
    return true;
}
#endif

static void report(const char *path, const char *message, int error)
{
    fprintf(stderr, "relift: %s: %s: %s\n", path, message, strerror(error));
    errno = error;
}

static rl_file_save_result discard(const rl_file_save *save, rl_file_save_result result)
{
    int error = errno;
    if (result == RL_FILE_SAVE_FAILED && save->retain_on_failure)
        return result;
    if (remove_temporary(save) != 0 && errno != ENOENT) {
        if (!save->quiet)
            report(save->path, "could not delete temporary save", errno);
        else if (error)
            errno = error;
        return RL_FILE_SAVE_CLEANUP_FAILED;
    }
    errno = error;
    return result;
}

/* FAILED means the destination did not change; CLEANUP_FAILED here means it
 * is visible (the fallback linked it), but the staging name could not be removed. */
static rl_file_save_result publish(const rl_file_save *save, publish_mode mode, const rl_file_save_guard *guard)
{
    if (guard && !guard->can_publish(guard->user)) {
        errno = EBUSY;
        return RL_FILE_SAVE_FAILED;
    }
#if defined(_WIN32)
    return move(save, mode == EXCLUSIVE) ? RL_FILE_SAVE_COMMITTED : RL_FILE_SAVE_FAILED;
#else
    int r;
    if (mode != EXCLUSIVE) {
        RETRY_EINTR(r, rename(save->tmp, save->path), r < 0);
        return r == 0 ? RL_FILE_SAVE_COMMITTED : RL_FILE_SAVE_FAILED;
    }
#if defined(__linux__) && defined(SYS_renameat2) && defined(RENAME_NOREPLACE)
    RETRY_EINTR(r, syscall(SYS_renameat2, AT_FDCWD, save->tmp, AT_FDCWD, save->path, RENAME_NOREPLACE), r < 0);
    if (r == 0)
        return RL_FILE_SAVE_COMMITTED;
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP)
        return RL_FILE_SAVE_FAILED;
#elif defined(__APPLE__) && defined(RENAME_EXCL)
    RETRY_EINTR(r, renamex_np(save->tmp, save->path, RENAME_EXCL), r < 0);
    if (r == 0)
        return RL_FILE_SAVE_COMMITTED;
    if (errno != ENOSYS && errno != EINVAL && errno != ENOTSUP)
        return RL_FILE_SAVE_FAILED;
#endif
    RETRY_EINTR(r, link(save->tmp, save->path), r < 0);
    if (r != 0)
        return RL_FILE_SAVE_FAILED;
    /* The destination's name is now exclusive and points at the full image.
     * A crash between link and unlink may leave both names for that image. */
    return discard(save, RL_FILE_SAVE_COMMITTED);
#endif
}

static void free_paths(rl_file_save *save)
{
    int error = errno;
    free(save->tmp);
    save->tmp = NULL;
#if defined(_WIN32)
    free(save->target);
    save->target = NULL;
#endif
    errno = error;
}

static FILE *create_stage(rl_file_save *save, bool *collision, bool update)
{
#if defined(_WIN32)
    int flags = (update ? O_RDWR : _O_WRONLY) | _O_CREAT | _O_EXCL | _O_BINARY | _O_NOINHERIT;
    int perm = _S_IREAD | _S_IWRITE;
    int fd = _wopen(save->tmp, flags, perm);
    bool interrupted = fd < 0 && errno == EINTR;
    if (interrupted)
        RETRY_EINTR(fd, _wopen(save->tmp, flags, perm), fd < 0);
    if (fd < 0) {
        *collision = interrupted && errno == EEXIST;
        return NULL;
    }
    FILE *f = _fdopen(fd, update ? "w+b" : "wb");
    if (!f) {
        int error = errno;
        _close(fd);
        errno = error;
        save->begin_error = discard(save, RL_FILE_SAVE_FAILED);
    }
#else
    const char *mode = update ? "w+bx" : "wbx";
    FILE *f = fopen(save->tmp, mode);
    bool interrupted = !f && errno == EINTR;
    if (interrupted)
        RETRY_EINTR(f, fopen(save->tmp, mode), !f);
    *collision = !f && interrupted && errno == EEXIST;
#endif
    return f;
}

static FILE *save_begin(rl_file_save *save, const char *path, const char *stage, bool create_parents)
{
    *save = (rl_file_save){ .path = path, .begin_error = RL_FILE_SAVE_FAILED };
    if (!path || !*path) {
        errno = EINVAL;
        return NULL;
    }
#if defined(_WIN32)
    long pid = (long)_getpid();
#elif defined(__wasi__)
    long pid = 0;
    if (__wasi_random_get((uint8_t *)&pid, sizeof pid) != 0) {
        errno = EIO;
        return NULL;
    }
#else
    long pid = (long)getpid();
#endif
    if (!stage)
        stage = path;
    size_t cap = strlen(stage) + 64; /* pid, process-local counter, suffix */
    char *tmp = malloc(cap);
    if (!tmp)
        return NULL;
#if defined(_WIN32)
    save->target = wide_path(path);
#else
    save->tmp = tmp;
#endif
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        unsigned k = atomic_fetch_add(&g_count, 1);
        snprintf(tmp, cap, "%s.%ld-%u.tmp", stage, pid, k);
#if defined(_WIN32)
        if (!save->target || !(save->tmp = wide_path(tmp)))
            break;
        if (create_parents && !make_parents(save->target))
            break;
#else
        if (create_parents && !make_parents(save->tmp))
            break;
#endif
        create_parents = false;
        bool collision = false;
        save->file = create_stage(save, &collision, false);
        if (!collision)
            break;
        /* An interrupted exclusive open did not give us ownership of this
         * name. Never reopen or unlink an unproven file; try a fresh name. */
#if defined(_WIN32)
        int error = errno;
        free(save->tmp);
        save->tmp = NULL;
        errno = error;
#endif
    }
#if defined(_WIN32)
    int error = errno;
    free(tmp);
    errno = error;
#endif
    if (!save->file)
        free_paths(save);
    return save->file;
}

FILE *rl_file_save_begin(rl_file_save *save, const char *path, const char *stage)
{
    return save_begin(save, path, stage, false);
}

bool rl_file_save_resume_recoverable(rl_file_save *save, const char *path, const char *stage, FILE *file)
{
    *save = (rl_file_save){ .file = file, .path = path, .begin_error = RL_FILE_SAVE_FAILED };
#if defined(_WIN32)
    save->target = wide_path(path);
    save->tmp = wide_path(stage);
    if (!save->target || !save->tmp)
        goto failed;
#else
    size_t cap = strlen(stage) + 1;
    save->tmp = malloc(cap);
    if (!save->tmp)
        goto failed;
    memcpy(save->tmp, stage, cap);
#endif
    return true;
failed:
    save->file = NULL;
    free_paths(save);
    return false;
}

bool rl_file_save_sync(FILE *file)
{
    return fflush(file) == 0 && !ferror(file) && sync_file(file);
}

FILE *rl_file_save_begin_recoverable(rl_file_save *save, const char *path, const char *stage)
{
    if (!rl_file_save_resume_recoverable(save, path, stage, NULL))
        return NULL;
    if (remove_temporary(save) != 0 && errno != ENOENT)
        goto failed;
    bool collision = false;
    save->file = create_stage(save, &collision, true);
    if (save->file)
        return save->file;
failed:
    free_paths(save);
    return NULL;
}

bool rl_file_save_clear_recoverable(const char *stage)
{
    int r;
#if defined(_WIN32)
    wchar_t *wide = wide_path(stage);
    if (!wide)
        return false;
    RETRY_EINTR(r, _wremove(wide), r < 0);
    int error = errno;
    free(wide);
    errno = error;
#else
    RETRY_EINTR(r, unlink(stage), r < 0);
#endif
    return r == 0 || errno == ENOENT;
}

bool rl_file_save_cli_path(char *out, size_t size, const char *arg)
{
#if defined(_WIN32)
    if (size > INT_MAX)
        return false;
    wchar_t *wide = to_wide(arg, CP_ACP, 0);
    if (!wide)
        return false;
    bool ok = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, out, (int)size, NULL, NULL) != 0;
    free(wide);
    return ok;
#else
    int n = snprintf(out, size, "%s", arg);
    return n >= 0 && (size_t)n < size;
#endif
}

#if defined(_WIN32)
wchar_t *rl_file_save_wide_path(const char *path) { return wide_path(path); }
typedef wchar_t save_path_char;
static save_path_char *duplicate_save_path(const char *path) { return wide_path(path); }
#else
typedef char save_path_char;
static save_path_char *duplicate_save_path(const char *path) { return strdup(path); }
#endif

bool rl_file_save_make_parents(const char *path)
{
    save_path_char *copy = duplicate_save_path(path);
    if (!copy)
        return false;
    bool result = make_parents(copy);
    int error = errno;
    free(copy);
    errno = error;
    return result;
}

intptr_t rl_file_save_try_lock(const char *path)
{
#if defined(__wasi__)
    (void)path;
    return 0;
#elif defined(_WIN32)
    if (!rl_file_save_make_parents(path))
        return 0;
    wchar_t *wide = wide_path(path);
    if (!wide)
        return 0;
    HANDLE h = CreateFileW(wide, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                           FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    free(wide);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    BY_HANDLE_FILE_INFORMATION info;
    OVERLAPPED at = {0};
    if (!GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        !LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at)) {
        CloseHandle(h);
        return 0;
    }
    return (intptr_t)h;
#else
    if (!rl_file_save_make_parents(path))
        return 0;
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd < 0)
        return 0;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || flock(fd, LOCK_EX | LOCK_NB)) {
        close(fd);
        return 0;
    }
    return (intptr_t)fd + 1;
#endif
}

void rl_file_save_unlock(intptr_t lease)
{
    if (!lease)
        return;
#if defined(_WIN32)
    CloseHandle((HANDLE)lease);
#elif !defined(__wasi__)
    close((int)(lease - 1));
#endif
}

FILE *rl_file_save_open(const char *path)
{
#if defined(_WIN32)
    wchar_t *wide = wide_path(path);
    if (!wide)
        return NULL;
    FILE *f = open_read(wide);
    int error = errno;
    free(wide);
    errno = error;
    return f;
#else
    return open_read(path);
#endif
}

static bool compare(FILE *a, FILE *b, bool *interrupted)
{
    unsigned char ab[4096], bb[4096];
    for (;;) {
        errno = 0;
        size_t an = fread(ab, 1, sizeof ab, a);
        if (an < sizeof ab && errno == EINTR) {
            *interrupted = true;
            return false;
        }
        errno = 0;
        size_t bn = fread(bb, 1, sizeof bb, b);
        if (bn < sizeof bb && errno == EINTR) {
            *interrupted = true;
            return false;
        }
        if (an != bn || memcmp(ab, bb, an) || ferror(a) || ferror(b))
            return false;
        if (an < sizeof ab)
            return feof(a) && feof(b);
    }
}

static bool same_contents(const rl_file_save *save)
{
    for (;;) {
        FILE *a = open_target(save);
        if (!a)
            return false;
        FILE *b = open_read(save->tmp);
        bool same = false, interrupted = false;
        if (b) {
            same = compare(a, b, &interrupted);
            if (fclose(b) != 0)
                same = interrupted = false;
        }
        if (fclose(a) != 0)
            return false;
        if (!interrupted)
            return same;
        /* After a stream read error, neither position is useful for retry. */
    }
}

static rl_file_save_result finish(rl_file_save *save, bool ok, publish_mode mode, bool *interrupted,
                                  const rl_file_save_guard *guard)
{
    FILE *f = save->file;
    ok = ok && !ferror(f);
    if (ok) {
        errno = 0;
        ok = fflush(f) == 0;
        if (interrupted && !ok)
            *interrupted = errno == EINTR;
    }
    bool unchanged = ok && mode == REPLACE_IF_CHANGED && same_contents(save);
    if (ok && !unchanged)
        ok = sync_file(f);
    int error = errno;
    if (fclose(f) != 0 && ok) {
        error = errno;
        ok = false;
    }
    errno = error;
    if (guard && !guard->owns_stage(save, guard->user)) {
        errno = EBUSY;
        return RL_FILE_SAVE_CLEANUP_FAILED;
    }
    if (!ok || unchanged)
        return discard(save, ok ? RL_FILE_SAVE_UNCHANGED : RL_FILE_SAVE_FAILED);

#if defined(_WIN32) || defined(__wasi__)
    /* Win32 uses a write-through move. WASI need not support syncing directories. */
    rl_file_save_result result = publish(save, mode, guard);
    return result == RL_FILE_SAVE_FAILED ? discard(save, result) : result;
#else
    /* All potentially fallible preparation must happen before the commit point. */
    int parent = open_parent(save->path);
    if (parent < 0)
        return discard(save, RL_FILE_SAVE_FAILED);
    /* A separately staged image can move between directories (e.g. Wii NAND). */
    const char *dest_slash = strrchr(save->path, '/'), *temp_slash = strrchr(save->tmp, '/');
    bool same_dir = (!dest_slash && !temp_slash) ||
                    (dest_slash && temp_slash && dest_slash - save->path == temp_slash - save->tmp &&
                     !memcmp(save->path, save->tmp, (size_t)(dest_slash - save->path)));
    int source = same_dir ? -1 : open_parent(save->tmp);
    rl_file_save_result result = !same_dir && source < 0 ? RL_FILE_SAVE_FAILED : publish(save, mode, guard);
    if (result == RL_FILE_SAVE_FAILED) {
        error = errno;
        close(parent);
        if (source >= 0)
            close(source);
        errno = error;
        return discard(save, RL_FILE_SAVE_FAILED);
    }
    int cleanup_error = errno;
    ok = sync_and_close(parent);
    error = errno;
    if (source >= 0 && !sync_and_close(source) && ok) {
        error = errno;
        ok = false;
    }
    if (!ok) {
        if (!save->quiet)
            report(save->path, "save published, but durability could not be confirmed", error);
        errno = error;
    }
    if (result == RL_FILE_SAVE_CLEANUP_FAILED) {
        errno = cleanup_error;
        return result;
    }
    return ok ? result : RL_FILE_SAVE_DURABILITY_UNKNOWN;
#endif
}

static rl_file_save_result save_end(rl_file_save *save, bool ok, publish_mode mode, bool *interrupted,
                                  const rl_file_save_guard *guard)
{
    if (!save->file)
        return save->begin_error;
    rl_file_save_result result = finish(save, ok, mode, interrupted, guard);
    save->file = NULL;
    free_paths(save);
    return result;
}

FILE *rl_file_save_begin_mkdirs(rl_file_save *save, const char *path)
{
    return save_begin(save, path, NULL, true);
}

rl_file_save_result rl_file_save_end_checked(rl_file_save *save, bool ok, const rl_file_save_guard *guard)
{
    if (!guard || !guard->owns_stage || !guard->can_publish)
        return rl_file_save_end(save, false);
    return save_end(save, ok, guard->exclusive ? EXCLUSIVE : REPLACE, NULL, guard);
}

rl_file_save_result rl_file_save_end(rl_file_save *save, bool ok) { return save_end(save, ok, REPLACE, NULL, NULL); }

rl_file_save_result rl_file_save_end_visible(rl_file_save *save, bool ok)
{
    if (!save->file)
        return save->begin_error;
    ok = ok && !ferror(save->file);
    if (fclose(save->file) != 0)
        ok = false;
    rl_file_save_result result = ok ? publish(save, REPLACE, NULL) : RL_FILE_SAVE_FAILED;
    if (result == RL_FILE_SAVE_FAILED)
        result = discard(save, result);
    save->file = NULL;
    free_paths(save);
    return result;
}

rl_file_save_result rl_file_save_end_if_changed(rl_file_save *save, bool ok)
{
    return save_end(save, ok, REPLACE_IF_CHANGED, NULL, NULL);
}

static rl_file_save_result save_write(const char *path, const void *data, size_t len, publish_mode mode)
{
    for (unsigned retries = 3;; --retries) {
        rl_file_save save;
        FILE *f = save_begin(&save, path, NULL, true);
        if (!f)
            return save.begin_error;
        errno = 0;
        bool ok = (len == 0 || fwrite(data, 1, len, f) == len) && !ferror(f);
        bool interrupted = !ok && errno == EINTR;
        rl_file_save_result result = save_end(&save, ok, mode, &interrupted, NULL);
        /* A partial buffered write/flush leaves unknown stream state. Replay
         * the caller's entire buffer, only after the failed stage is gone. */
        if (result != RL_FILE_SAVE_FAILED || !interrupted || !retries)
            return result;
    }
}

rl_file_save_result rl_file_save_write(const char *path, const void *data, size_t len)
{
    return save_write(path, data, len, REPLACE);
}

rl_file_save_result rl_file_save_write_exclusive(const char *path, const void *data, size_t len)
{
    return save_write(path, data, len, EXCLUSIVE);
}

static bool native_path_sep(char c)
{
#if defined(_WIN32)
    return rl_save_path_sep(c);
#else
    return c == '/';
#endif
}

bool rl_file_save_path_adjacent(char *out, size_t size, const char *rom_path, const char *suffix)
{
    if (!rom_path || !*rom_path)
        return false;
    const char *start = rom_path;
#if defined(_WIN32)
    if (start[1] == ':')
        start += 2; /* A drive-relative filename need not have a separator. */
#endif
    const char *end = rom_path + strlen(rom_path);
    /* Match Path::with_extension: trailing separators and '/.' aren't part of the filename. */
    while (end > start) {
        if (native_path_sep(end[-1]) || (end > start + 1 && end[-1] == '.' && native_path_sep(end[-2])))
            end--;
        else
            break;
    }
    const char *base = end;
    while (base > start && !native_path_sep(base[-1]))
        base--;
    size_t name_len = (size_t)(end - base);
    if (!name_len || (name_len == 1 && base[0] == '.') || (name_len == 2 && base[0] == '.' && base[1] == '.'))
        return rl_save_path_format(out, size, "", 0, "", rom_path, strlen(rom_path), "");
    return rl_save_path_format(out, size, rom_path, (size_t)(base - rom_path), "", base, rl_save_path_stem_length(base, end), suffix);
}

bool rl_file_save_path_in(char *out, size_t size, const char *dir, const char *filename)
{
    if (!dir)
        dir = ".";
    return rl_save_path_format(out, size, dir, strlen(dir), "/", filename, strlen(filename), "");
}

static bool save_user_dir(char *out, size_t size, const char *app)
{
#if defined(_WIN32)
    char home[4096], appdata[4096];
    const wchar_t *p = _wgetenv(L"USERPROFILE");
    bool h = p && WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, p, -1, home, sizeof home, NULL, NULL);
    p = _wgetenv(L"APPDATA");
    bool a = p && WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, p, -1, appdata, sizeof appdata, NULL, NULL);
    return rl_settings_dir_for(out, size, RL_DIR_WINDOWS, app, h ? home : NULL, NULL, a ? appdata : NULL);
#else
    return rl_settings_user_dir(out, size, app);
#endif
}

bool rl_file_save_path(char *out, size_t size, const char *rom_path, const char *suffix)
{
    if (!rom_path || !*rom_path)
        return false;
    char app_dir[4096];
    const char *dir = rl_setting_str("save.dir");
    const char *app_path = NULL;
    if (!*dir) {
        const char *app = rl_settings_app();
        if (app && save_user_dir(app_dir, sizeof app_dir - sizeof "/save", app)) {
            strcat(app_dir, "/save");
            app_path = app_dir;
        }
    }
    return rl_save_path_select(out, size, rom_path, suffix, dir, app_path, RL_SAVE_PATH_LEGACY);
}
