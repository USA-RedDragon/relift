/**
 * @file driver_cache.c
 * @brief The host GPU driver's shader disk cache folder (driver_cache.h).
 */
#include "driver_cache.h"
#include "core.h"

#include <relift/settings.h>
#include <relift/appinfo.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <link.h>
#include <sys/stat.h>

/** @brief The GPU driver libraries that read the cache variables once, when they load. */
static const char *const g_default_libs[] = { "libnvidia-glcore", "libnvidia-eglcore", "libGLX_nvidia",
                                              "libEGL_nvidia", "libnvidia-gpucomp", NULL };
static const char *const *g_libs = g_default_libs;

void rl_driver_cache_set_driver_libs(const char *const *names) { g_libs = names ? names : g_default_libs; }

static int find_lib(struct dl_phdr_info *info, size_t size, void *out)
{
    (void)size;
    for (const char *const *n = g_libs; info->dlpi_name && *n; n++)
        if (strstr(info->dlpi_name, *n)) {
            *(const char **)out = info->dlpi_name;
            return 1;
        }
    return 0;
}

/** @brief The path of a driver library already mapped in this process, or NULL. */
static const char *driver_mapped(void)
{
    const char *found = NULL;
    dl_iterate_phdr(find_lib, &found);
    return found;
}

/** @brief mkdir -p. */
static bool make_dirs(const char *path)
{
    char buf[1024];
    if (snprintf(buf, sizeof buf, "%s", path) >= (int)sizeof buf)
        return false;
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(buf, 0755) != 0 && errno != EEXIST)
                return false;
            *p = '/';
        }
    }
    return (mkdir(buf, 0755) == 0 || errno == EEXIST);
}

/** @brief A shared lock for the lifetime of the driver. Never evict another running game's cache. */
static int g_lease = -1;

static int open_dir(int parent, const char *name)
{
    return openat(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
}

/* Work relative to open directories. A symlink may be unlinked but is never traversed. Reopen for each pass so
 * counting and removing do not share a directory offset. Driver layouts are shallow; bound recursion on bad input. */
static uint64_t walk_cache(int fd, bool remove_files, unsigned depth)
{
    if (depth > 16)
        return 0;
    int copy = open_dir(fd, ".");
    DIR *d = copy < 0 ? NULL : fdopendir(copy);
    if (!d) {
        if (copy >= 0)
            close(copy);
        return 0;
    }
    uint64_t bytes = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        const char *name = e->d_name;
        struct stat st;
        if (!strcmp(name, ".") || !strcmp(name, "..") || fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW))
            continue;
        if (S_ISDIR(st.st_mode)) {
            int sub = open_dir(fd, name);
            if (sub < 0)
                continue;
            bytes += walk_cache(sub, remove_files, depth + 1);
            close(sub);
            if (remove_files)
                unlinkat(fd, name, AT_REMOVEDIR);
        } else {
            if (S_ISREG(st.st_mode))
                bytes += (uint64_t)st.st_size;
            if (remove_files)
                unlinkat(fd, name, 0);
        }
    }
    closedir(d);
    return bytes;
}

typedef struct cache_game {
    char name[256];
    struct timespec used;
    uint64_t bytes;
} cache_game;

static int oldest_first(const void *a, const void *b)
{
    const cache_game *x = a, *y = b;
    if (x->used.tv_sec != y->used.tv_sec)
        return x->used.tv_sec < y->used.tv_sec ? -1 : 1;
    return (x->used.tv_nsec > y->used.tv_nsec) - (x->used.tv_nsec < y->used.tv_nsec);
}

/* Reserve a full game's worth for this launch. A driver may ignore its limit (e.g. Mesa's Fossilize backend),
 * so discard oversized caches at the next launch too. Never edit individual entries in a driver's database. */
static void trim_games(DIR *root, const char *current)
{
    int parent = dirfd(root);
    cache_game *games = NULL;
    size_t count = 0;
    uint64_t total = RL_DRIVER_CACHE_SIZE;
    struct dirent *e;
    while ((e = readdir(root))) {
        const char *name = e->d_name;
        if (strncmp(name, "game-", 5))
            continue;
        int fd = open_dir(parent, name);
        if (fd < 0)
            continue;
        uint64_t bytes = walk_cache(fd, false, 0);
        if (bytes > RL_DRIVER_CACHE_SIZE && flock(fd, LOCK_EX | LOCK_NB) == 0) {
            walk_cache(fd, true, 0);
            if (strcmp(name, current))
                unlinkat(parent, name, AT_REMOVEDIR);
        } else if (bytes && strcmp(name, current)) {
            total += bytes;
            struct stat st;
            if (fstat(fd, &st) == 0) {
                cache_game *more = realloc(games, (count + 1) * sizeof *games);
                if (more) {
                    games = more;
                    games[count] = (cache_game){ .bytes = bytes, .used = st.st_mtim };
                    snprintf(games[count].name, sizeof games[count].name, "%s", name);
                    count++;
                }
            }
        }
        close(fd);
    }
    if (count > 1)
        qsort(games, count, sizeof *games, oldest_first);
    for (size_t i = 0; i < count && total > RL_DRIVER_CACHE_TOTAL; i++) {
        int fd = open_dir(parent, games[i].name);
        if (fd < 0)
            continue;
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
            walk_cache(fd, true, 0);
            if (!unlinkat(parent, games[i].name, AT_REMOVEDIR))
                total -= games[i].bytes;
        }
        close(fd);
    }
    free(games);
}

static bool prepare_game(const char *base, const char *subdir, const char *key)
{
    if (!make_dirs(base))
        return false;
    int parent = open(base, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (parent < 0)
        return false;
    if (subdir) {
        int child = -1;
        if (mkdirat(parent, subdir, 0755) == 0 || errno == EEXIST)
            child = open_dir(parent, subdir);
        close(parent);
        if (child < 0)
            return false;
        parent = child;
    }
    DIR *root = fdopendir(parent);
    if (!root) {
        close(parent);
        return false;
    }
    /* Serialize the scan and lease acquisition across simultaneous launches. */
    bool ok = false;
    if (flock(parent, LOCK_EX) == 0 && (mkdirat(parent, key, 0700) == 0 || errno == EEXIST)) {
        int fd = open_dir(parent, key);
        if (fd >= 0) {
            trim_games(root, key);
            if (flock(fd, LOCK_SH) == 0) {
                futimens(fd, NULL);
                if (g_lease >= 0)
                    close(g_lease);
                g_lease = fd;
                ok = true;
            } else {
                close(fd);
            }
        }
    }
    closedir(root);
    return ok;
}

static int apply(const char *base, const char *subdir, const char *game)
{
    if (!base || !*base)
        return 0;
    const char *mapped = driver_mapped();
    if (mapped) {
        rl_log(RL_LOG_WARN, "driver-cache",
               "driver shader cache: %s was loaded before relift could set its folder; the driver keeps its own cache",
               mapped);
        return -1;
    }
    if (!game || !*game)
        game = "shared";
    char key[256];
    /* Keep ordinary ids readable. A display title can contain separators or exceed NAME_MAX. */
    if (game[strspn(game, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")] ||
        snprintf(key, sizeof key, "game-%s", game) >= (int)sizeof key) {
        uint64_t hash = UINT64_C(0xcbf29ce484222325);
        for (const unsigned char *p = (const unsigned char *)game; *p; p++)
            hash = (hash ^ *p) * UINT64_C(0x100000001b3);
        snprintf(key, sizeof key, "game-.%016llx", (unsigned long long)hash);
    }
    int set = 0;
    bool mesa = !getenv("MESA_SHADER_CACHE_DIR");
#ifdef __ANDROID__
    bool nvidia = false;
#else
    bool nvidia = !getenv("__GL_SHADER_DISK_CACHE_PATH");
#endif
    if (mesa || nvidia) {
        char dir[1024];
        int n = snprintf(dir, sizeof dir, "%s%s%s/%s", base, subdir ? "/" : "", subdir ? subdir : "", key);
        if (n < 0 || n >= (int)sizeof dir || !prepare_game(base, subdir, key)) {
            rl_log(RL_LOG_WARN, "driver-cache", "driver shader cache: cannot make a folder under %s", base);
            return 0;
        }
        if (mesa && !setenv("MESA_SHADER_CACHE_DIR", dir, 0))
            set++;
        if (nvidia && !setenv("__GL_SHADER_DISK_CACHE_PATH", dir, 0))
            set++;
        rl_log(RL_LOG_INFO, "driver-cache", "driver shader cache: %s (%s%s)", dir, nvidia ? "NVIDIA " : "",
               mesa ? "Mesa" : "");
    }
    if (!getenv("MESA_SHADER_CACHE_MAX_SIZE") && !setenv("MESA_SHADER_CACHE_MAX_SIZE", "8G", 0))
        set++;
#ifndef __ANDROID__
    char size[32];
    snprintf(size, sizeof size, "%llu", RL_DRIVER_CACHE_SIZE);
    if (!getenv("__GL_SHADER_DISK_CACHE_SIZE") && !setenv("__GL_SHADER_DISK_CACHE_SIZE", size, 0))
        set++;
    if (!getenv("__GL_SHADER_DISK_CACHE_APP_NAME") && !setenv("__GL_SHADER_DISK_CACHE_APP_NAME", key, 0))
        set++;
#endif
    return set;
}

int rl_driver_cache_apply(const char *base, const char *game) { return apply(base, NULL, game); }

/** @brief Set once rl_driver_cache_setup has run (rl_driver_cache_rearm clears it for a test). */
static int g_done;

void rl_driver_cache_rearm(void)
{
    if (g_lease >= 0)
        close(g_lease);
    g_lease = -1;
    __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE);
}

void rl_driver_cache_setup(void)
{
    if (__atomic_exchange_n(&g_done, 1, __ATOMIC_ACQ_REL))
        return;
    char base[1024];
    if (!rl_settings_user_dir(base, sizeof base - sizeof "/driver-cache", "relift"))
        return;
    const char *game = rl_driver_cache_game();
    if (!game)
        game = rl_app_title(NULL, 0);
    apply(base, "driver-cache", game ? game : rl_settings_app());
}
#else

void rl_driver_cache_set_driver_libs(const char *const *names) { (void)names; }

int rl_driver_cache_apply(const char *base, const char *game)
{
    (void)base;
    (void)game;
    return 0;
}

void rl_driver_cache_setup(void) {}

void rl_driver_cache_rearm(void) {}
#endif
