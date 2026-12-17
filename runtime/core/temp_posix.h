/** @file temp_posix.h
 * @brief Temporary files in the host's POSIX scratch directory.
 */
#ifndef RL_TEMP_POSIX_H
#define RL_TEMP_POSIX_H

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

/** @brief Creates a temporary file under TMPDIR (or /tmp if unset or empty).
 * tmpl is a basename ending in XXXXXX; path receives the created file's name.
 */
static inline int rl_posix_mkstemp(char *path, size_t size, const char *tmpl)
{
    const char *dir = getenv("TMPDIR");
    int n = snprintf(path, size, "%s/%s", dir && *dir ? dir : "/tmp", tmpl);
    if (n < 0 || (size_t)n >= size) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return mkstemp(path);
}

#endif
