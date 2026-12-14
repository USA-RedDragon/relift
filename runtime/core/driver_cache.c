/**
 * @file driver_cache.c
 * @brief The host GPU driver's shader disk cache folder (driver_cache.h).
 */
#include "driver_cache.h"
#include "core.h"

#include <relift/settings.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__) && !defined(__ANDROID__)
#include <errno.h>
#include <link.h>
#include <sys/stat.h>

static char g_stamp[64];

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

void rl_driver_cache_set_stamp(const char *stamp)
{
    size_t n = 0;
    for (; stamp && *stamp && n + 1 < sizeof g_stamp; stamp++) {
        char c = *stamp;
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_')
            g_stamp[n++] = c;
    }
    g_stamp[n] = 0;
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

int rl_driver_cache_apply(const char *base, const char *stamp)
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
    int set = 0;
    char dir[1024];
    const char *have_path = getenv("__GL_SHADER_DISK_CACHE_PATH");
    if (have_path && *have_path) {
        rl_log(RL_LOG_INFO, "driver-cache", "driver shader cache: set by the user (%s)", have_path);
    } else {
        snprintf(dir, sizeof dir, "%s/nvidia-%s", base, stamp && *stamp ? stamp : "shared");
        if (!make_dirs(dir)) {
            rl_log(RL_LOG_WARN, "driver-cache", "driver shader cache: cannot make %s; the driver keeps its own", dir);
            return 0;
        }
        setenv("__GL_SHADER_DISK_CACHE_PATH", dir, 1);
        set++;
        rl_log(RL_LOG_INFO, "driver-cache",
               "driver shader cache: %s (NVIDIA, size limit %llu GiB, cleanup off)", dir,
               (unsigned long long)(RL_DRIVER_CACHE_SIZE >> 30));
    }
    const char *have_size = getenv("__GL_SHADER_DISK_CACHE_SIZE");
    if (!have_size) {
        char size[32];
        snprintf(size, sizeof size, "%llu", (unsigned long long)RL_DRIVER_CACHE_SIZE);
        setenv("__GL_SHADER_DISK_CACHE_SIZE", size, 1);
        set++;
    }
    if (!getenv("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP")) {
        setenv("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP", "1", 1);
        set++;
    }
    return set;
}

/** @brief Set once rl_driver_cache_setup has run (rl_driver_cache_rearm clears it for a test). */
static int g_done;

void rl_driver_cache_rearm(void) { __atomic_store_n(&g_done, 0, __ATOMIC_RELEASE); }

void rl_driver_cache_setup(void)
{
    if (__atomic_exchange_n(&g_done, 1, __ATOMIC_ACQ_REL))
        return;
    char base[1024];
    /* A game may not name itself to the settings: the user folder is then relift's own, as the reports and captures
     * use. */
    const char *app = rl_settings_app();
    if (!rl_settings_user_dir(base, sizeof base, app && *app ? app : "relift")) {
        rl_log(RL_LOG_WARN, "core", "driver shader cache: no user folder (HOME unset?); the driver's default cache is used");
        return;
    }
    size_t l = strlen(base);
    snprintf(base + l, sizeof base - l, "/driver-cache");
    rl_driver_cache_apply(base, g_stamp);
}
#else
void rl_driver_cache_set_stamp(const char *stamp) { (void)stamp; }

void rl_driver_cache_set_driver_libs(const char *const *names) { (void)names; }

int rl_driver_cache_apply(const char *base, const char *stamp)
{
    (void)base;
    (void)stamp;
    return 0;
}

void rl_driver_cache_setup(void) {}

void rl_driver_cache_rearm(void) {}
#endif
