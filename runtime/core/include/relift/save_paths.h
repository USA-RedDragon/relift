/** Pure save path selection; no filesystem or settings access. */
#ifndef RELIFT_SAVE_PATHS_H
#define RELIFT_SAVE_PATHS_H

#include <stdbool.h>
#include <stddef.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

/* Both slash forms are separators, even on POSIX; a leading dot is not an extension. */
typedef enum rl_save_path_policy {
    RL_SAVE_PATH_LEGACY
} rl_save_path_policy;

static inline bool rl_save_path_sep(char c) { return c == '/' || c == '\\'; }

static inline size_t rl_save_path_stem_length(const char *base, const char *end)
{
    for (const char *p = end; p > base + 1;)
        if (*--p == '.')
            return (size_t)(p - base);
    return (size_t)(end - base);
}

static inline bool rl_save_path_format(char *out, size_t size, const char *dir, size_t dir_len, const char *sep,
                                       const char *name, size_t name_len, const char *suffix)
{
    if (dir_len > INT_MAX || name_len > INT_MAX)
        return false;
    int n = snprintf(out, size, "%.*s%s%.*s%s", (int)dir_len, dir, sep, (int)name_len, name, suffix);
    return n > 0 && (size_t)n < size;
}

/* override wins over app_dir, then the ROM directory, then ".". app_dir is
 * already resolved by the caller; NULL means no app directory is available. */
static inline bool rl_save_path_select(char *out, size_t size, const char *rom_path, const char *suffix,
                                       const char *override, const char *app_dir, rl_save_path_policy policy)
{
    if (policy != RL_SAVE_PATH_LEGACY || !rom_path || !*rom_path)
        return false;
    const char *base = rom_path;
    for (const char *c = rom_path; *c; c++)
        if (rl_save_path_sep(*c))
            base = c + 1;
    size_t stem = rl_save_path_stem_length(base, base + strlen(base));
    if (!stem)
        return false;
    const char *dir = override ? override : "";
    size_t dl = strlen(dir);
    if (!dl) {
        if (app_dir && *app_dir) {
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
    while (dl > 1 && rl_save_path_sep(dir[dl - 1]))
        dl--;
    return rl_save_path_format(out, size, dir, dl, rl_save_path_sep(dir[dl - 1]) ? "" : "/", base, stem, suffix);
}
#endif
