/**
 * @file filesave.c
 * @brief Whole-file replacement that two processes (two copies of a game, or
 * one launched twice) can do on one path at once: each writes its own
 * temporary file, named by process id and a per-process count, syncs it and
 * renames it over the path, so a reader sees one writer's whole file and a
 * writer never loses its temporary to the other.
 */
#include "core.h"

#include <relift/settings.h>

#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static _Atomic unsigned g_count;

#if defined(_WIN32)
static wchar_t *wide_path(const char *path)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (!n) {
        errno = EINVAL;
        return NULL;
    }
    wchar_t *wide = malloc((size_t)n * sizeof *wide);
    if (wide && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, n)) {
        free(wide);
        errno = EINVAL;
        return NULL;
    }
    return wide;
}

static FILE *save_open(const char *path, bool write)
{
    wchar_t *wide = wide_path(path);
    if (!wide)
        return NULL;
    FILE *f = _wfopen(wide, write ? L"wb" : L"rb");
    free(wide);
    return f;
}

static int save_remove(const char *path)
{
    wchar_t *wide = wide_path(path);
    if (!wide)
        return -1;
    int r = _wremove(wide);
    free(wide);
    return r;
}

static bool replace(const char *tmp, const char *path)
{
    wchar_t *src = wide_path(tmp);
    if (!src)
        return false;
    wchar_t *dst = wide_path(path);
    bool ok = dst && MoveFileExW(src, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (dst && !ok)
        errno = EIO;
    free(dst);
    free(src);
    return ok;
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
static FILE *save_open(const char *path, bool write) { return fopen(path, write ? "wb" : "rb"); }
static int save_remove(const char *path) { return remove(path); }
static bool replace(const char *tmp, const char *path) { return rename(tmp, path) == 0; }

static bool sync_fd(int fd)
{
    int r;
    do {
        r = fsync(fd);
    } while (r < 0 && errno == EINTR);
    return r == 0;
}

static bool sync_file(FILE *f)
{
    int fd = fileno(f);
#ifdef F_FULLFSYNC
    int r;
    do {
        r = fcntl(fd, F_FULLFSYNC);
    } while (r < 0 && errno == EINTR);
    if (r == 0)
        return true;
    /* Not every macOS filesystem/device supports the stronger flush. */
    if (errno != EINVAL && errno != ENOTSUP && errno != ENOTTY && errno != ENOSYS)
        return false;
#endif
    return sync_fd(fd);
}

#if !defined(__wasi__)
static bool sync_parent(const char *path)
{
    const char *slash = strrchr(path, '/');
    char *parent = NULL;
    if (slash && slash != path) {
        size_t len = (size_t)(slash - path);
        parent = malloc(len + 1);
        if (!parent)
            return false;
        memcpy(parent, path, len);
        parent[len] = '\0';
    }
    int fd = open(parent ? parent : slash ? "/" : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    free(parent);
    if (fd < 0)
        return false;
    bool ok = sync_fd(fd);
    int e = errno;
    if (close(fd) != 0 && ok)
        return false;
    errno = e;
    return ok;
}
#endif
#endif

FILE *rl_file_save_begin(const char *path, char *tmp, size_t n)
{
#if defined(_WIN32)
    long pid = (long)_getpid();
#else
    long pid = (long)getpid();
#endif
    unsigned k = atomic_fetch_add(&g_count, 1);
    if (snprintf(tmp, n, "%s.%ld-%u.tmp", path, pid, k) >= (int)n)
        return NULL;
    return save_open(tmp, true);
}

bool rl_file_save_cli_path(char *out, size_t size, const char *arg)
{
#if defined(_WIN32)
    wchar_t wide[4096];
    return size <= INT_MAX && MultiByteToWideChar(CP_ACP, 0, arg, -1, wide, 4096) &&
           WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, out, (int)size, NULL, NULL);
#else
    int n = snprintf(out, size, "%s", arg);
    return n >= 0 && (size_t)n < size;
#endif
}

FILE *rl_file_save_open(const char *path) { return save_open(path, false); }

static bool same_contents(const char *tmp, const char *path)
{
    FILE *a = rl_file_save_open(path);
    if (!a)
        return false;
    FILE *b = save_open(tmp, false);
    bool same = false;
    if (b) {
        unsigned char ab[4096], bb[4096];
        for (;;) {
            size_t an = fread(ab, 1, sizeof ab, a), bn = fread(bb, 1, sizeof bb, b);
            if (an != bn || memcmp(ab, bb, an) || ferror(a) || ferror(b))
                break;
            if (an < sizeof ab) {
                same = feof(a) && feof(b);
                break;
            }
        }
        same = fclose(b) == 0 && same;
    }
    return fclose(a) == 0 && same;
}

static bool save_end(FILE *f, const char *tmp, const char *path, bool ok, bool skip_equal)
{
    if (!f)
        return false;
    ok = ok && !ferror(f) && fflush(f) == 0;
    if (ok && skip_equal && same_contents(tmp, path)) {
        ok = fclose(f) == 0;
        return save_remove(tmp) == 0 && ok;
    }
    ok = ok && sync_file(f);
    if (fclose(f) != 0)
        ok = false;
    if (!ok || !replace(tmp, path)) {
        int e = errno;
        save_remove(tmp);
        errno = e;
        return false;
    }
#if defined(_WIN32) || defined(__wasi__)
    /* Win32 replacement requested write-through. WASI hosts need not support syncing directories. */
    return true;
#else
    /* The new file is already visible; report if its name could not be synced. */
    return sync_parent(path);
#endif
}

bool rl_file_save_end(FILE *f, const char *tmp, const char *path, bool ok)
{
    return save_end(f, tmp, path, ok, false);
}

bool rl_file_save_end_if_changed(FILE *f, const char *tmp, const char *path, bool ok)
{
    return save_end(f, tmp, path, ok, true);
}

static bool path_sep(char c) { return c == '/' || c == '\\'; }

bool rl_file_save_write(const char *path, const void *data, size_t len)
{
    if (!path || !*path)
        return false;
    size_t cap = strlen(path) + 64; /* pid, process-local counter, suffix */
    char *tmp = malloc(cap);
    if (!tmp)
        return false;
    strcpy(tmp, path);
    for (char *p = tmp + 1; *p; p++) {
#if defined(_WIN32)
        if (!path_sep(*p) || p[-1] == ':')
#else
        if (*p != '/')
#endif
            continue;
        char sep = *p;
        *p = 0;
#if defined(_WIN32)
        wchar_t *wide = wide_path(tmp);
        if (wide) {
            _wmkdir(wide);
            free(wide);
        }
#else
        if (mkdir(tmp, 0777) == 0) {
#if !defined(__wasi__)
            /* The next sync covers the contents of this directory, not its own name. */
            if (!sync_parent(tmp)) {
                free(tmp);
                return false;
            }
#endif
        }
#endif
        *p = sep;
    }
    FILE *f = rl_file_save_begin(path, tmp, cap);
    bool ok = f && rl_file_save_end(f, tmp, path, len == 0 || fwrite(data, 1, len, f) == len);
    free(tmp);
    return ok;
}

static bool format_path(char *out, size_t size, const char *dir, size_t dir_len, const char *sep,
                        const char *name, size_t name_len, const char *suffix)
{
    if (dir_len > INT_MAX || name_len > INT_MAX)
        return false;
    int n = snprintf(out, size, "%.*s%s%.*s%s", (int)dir_len, dir, sep, (int)name_len, name, suffix);
    return n > 0 && (size_t)n < size;
}

static size_t stem_length(const char *base, const char *end)
{
    for (const char *p = end; p > base + 1;)
        if (*--p == '.')
            return (size_t)(p - base);
    return (size_t)(end - base);
}

static bool native_path_sep(char c)
{
#if defined(_WIN32)
    return path_sep(c);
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
        return format_path(out, size, "", 0, "", rom_path, strlen(rom_path), "");
    return format_path(out, size, rom_path, (size_t)(base - rom_path), "", base, stem_length(base, end), suffix);
}

bool rl_file_save_path_in(char *out, size_t size, const char *dir, const char *filename)
{
    if (!dir)
        dir = ".";
    return format_path(out, size, dir, strlen(dir), "/", filename, strlen(filename), "");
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
    const char *base = rom_path;
    for (const char *c = rom_path; *c; c++)
        if (path_sep(*c))
            base = c + 1;
    size_t stem = stem_length(base, base + strlen(base));
    if (!stem)
        return false;

    char app_dir[4096];
    const char *dir = rl_setting_str("save.dir");
    size_t dl = strlen(dir);
    if (!dl) {
        const char *app = rl_settings_app();
        if (app && save_user_dir(app_dir, sizeof app_dir - sizeof "/save", app)) {
            strcat(app_dir, "/save");
            dir = app_dir;
            dl = strlen(dir);
        } else if (base != rom_path) {
            dir = rom_path;
            dl = (size_t)(base - rom_path);
        } else {
            dir = ".";
            dl = 1;
        }
    }
    while (dl > 1 && path_sep(dir[dl - 1]))
        dl--;
    return format_path(out, size, dir, dl, path_sep(dir[dl - 1]) ? "" : "/", base, stem, suffix);
}
