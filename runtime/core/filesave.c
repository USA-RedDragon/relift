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
#include <sys/stat.h>
#include <unistd.h>
#endif

static _Atomic unsigned g_count;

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
    return fopen(tmp, "wb");
}

static bool same_contents(const char *tmp, const char *path)
{
    FILE *a = fopen(path, "rb");
    if (!a)
        return false;
    FILE *b = fopen(tmp, "rb");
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
        return remove(tmp) == 0 && ok;
    }
#if defined(_WIN32)
    ok = ok && _commit(_fileno(f)) == 0;
#else
    ok = ok && fsync(fileno(f)) == 0;
#endif
    if (fclose(f) != 0)
        ok = false;
#if defined(_WIN32)
    ok = ok && MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    ok = ok && rename(tmp, path) == 0;
#endif
    if (!ok) {
        int e = errno;
        remove(tmp);
        errno = e;
    }
    return ok;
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
        _mkdir(tmp);
#else
        mkdir(tmp, 0777);
#endif
        *p = sep;
    }
    FILE *f = rl_file_save_begin(path, tmp, cap);
    bool ok = f && rl_file_save_end(f, tmp, path, len == 0 || fwrite(data, 1, len, f) == len);
    free(tmp);
    return ok;
}

bool rl_file_save_path(char *out, size_t size, const char *rom_path, const char *suffix)
{
    if (!rom_path || !*rom_path)
        return false;
    const char *base = rom_path;
    for (const char *c = rom_path; *c; c++)
        if (path_sep(*c))
            base = c + 1;
    const char *dot = strrchr(base, '.');
    size_t stem = dot && dot != base ? (size_t)(dot - base) : strlen(base);
    if (!stem || stem > INT_MAX)
        return false;

    char app_dir[4096];
    const char *dir = rl_setting_str("save.dir");
    size_t dl = strlen(dir);
    if (!dl) {
        const char *app = rl_settings_app();
        if (app && rl_settings_user_dir(app_dir, sizeof app_dir - sizeof "/save", app)) {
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
    if (dl > INT_MAX)
        return false;
    int n = snprintf(out, size, "%.*s%s%.*s%s", (int)dl, dir, path_sep(dir[dl - 1]) ? "" : "/", (int)stem, base, suffix);
    return n > 0 && (size_t)n < size;
}
