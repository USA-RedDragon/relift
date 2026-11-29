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

bool rl_file_save_end(FILE *f, const char *tmp, const char *path, bool ok)
{
    if (!f)
        return false;
    ok = ok && !ferror(f) && fflush(f) == 0;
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
