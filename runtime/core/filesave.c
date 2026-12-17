/**
 * @file filesave.c
 * @brief Whole-file replacement that two processes (two copies of a game, or
 * one launched twice) can do on one path at once: each writes its own
 * temporary file, named by process id and a per-process count, syncs it and
 * renames it over the path, so a reader sees one writer's whole file and a
 * writer never loses its temporary to the other.
 */
#include "core.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include <io.h>
#include <process.h>
#include <windows.h>
#else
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
