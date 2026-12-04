/**
 * @file vendorup.c
 * @brief Vendor upscaler libraries: see vendorup.h.
 */
#include "core.h"
#include "hostlib.h"
#include "vendorup.h"

#include <relift/settings.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define SEP "\\"
static const char *const g_fsr4_names[] = { "amd_fidelityfx_loader_vk.dll", NULL };
static const char *const g_xess_names[] = { "libxess.dll", NULL };
#elif defined(__APPLE__)
#define SEP "/"
static const char *const g_fsr4_names[] = { NULL };
static const char *const g_xess_names[] = { NULL };
#else
#define SEP "/"
static const char *const g_fsr4_names[] = { "libamd_fidelityfx_loader_vk.so", NULL };
static const char *const g_xess_names[] = { "libxess.so", "libxess.so.1", NULL };
#endif

static const char *const g_fsr4_syms[] = { "ffxCreateContext", "ffxDestroyContext", "ffxConfigure", "ffxQuery",
                                           "ffxDispatch",      NULL };
static const char *const g_xess_syms[] = { "xessVKCreateContext", "xessDestroyContext", "xessVKInit", "xessVKExecute",
                                           NULL };

const char *const *rl_vendor_names(rl_vendor_kind k) { return k == RL_VENDOR_FSR4 ? g_fsr4_names : g_xess_names; }

const char *const *rl_vendor_symbols(rl_vendor_kind k) { return k == RL_VENDOR_FSR4 ? g_fsr4_syms : g_xess_syms; }

const char *rl_vendor_label(rl_vendor_kind k) { return k == RL_VENDOR_FSR4 ? "AMD FSR 4" : "Intel XeSS"; }

static bool exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f)
        fclose(f);
    return f != NULL;
}

bool rl_vendor_find(rl_vendor_kind k, const char *dir, char *found, size_t found_size, char *why, size_t why_size)
{
    const char *const *names = rl_vendor_names(k);
    const char *env = getenv(k == RL_VENDOR_FSR4 ? "RELIFT_FSR4_DIR" : "RELIFT_XESS_DIR");
    const char *dirs[2] = { dir, env };
    if (!names[0]) {
        snprintf(why, why_size, "%s has no library for this host", rl_vendor_label(k));
        return false;
    }
    for (int d = 0; d < 2; d++)
        for (size_t i = 0; dirs[d] && *dirs[d] && names[i]; i++) {
            snprintf(found, found_size, "%s" SEP "%s", dirs[d], names[i]);
            if (exists(found))
                return true;
        }
    snprintf(why, why_size, "no %s in %s (the program's folder%s): copy the vendor's library there", names[0],
             dir && *dir ? dir : "(unknown)", env ? " and RELIFT_*_DIR" : "");
    return false;
}

bool rl_vendor_has_all(const char *const *wanted, const char *const *exported, size_t n)
{
    for (size_t i = 0; wanted[i]; i++) {
        bool hit = false;
        for (size_t j = 0; j < n && !hit; j++)
            hit = !strcmp(wanted[i], exported[j]);
        if (!hit)
            return false;
    }
    return true;
}

static void *g_lib[RL_VENDOR_KINDS];

bool rl_vendor_load(rl_vendor_kind k, char *why, size_t why_size)
{
    if (g_lib[k])
        return true;
    char dir[1024], path[1200];
    if (!rl_exe_dir(dir, sizeof dir))
        dir[0] = 0;
    if (!rl_vendor_find(k, dir, path, sizeof path, why, why_size))
        return false;
    const char *one[2] = { path, NULL };
    void *lib = rl_hostlib_open(one);
    if (!lib) {
        snprintf(why, why_size, "%s did not load", path);
        return false;
    }
    const char *const *syms = rl_vendor_symbols(k);
    for (size_t i = 0; syms[i]; i++)
        if (!rl_hostlib_sym(lib, syms[i])) {
            snprintf(why, why_size, "%s has no %s", path, syms[i]);
            return false;
        }
    g_lib[k] = lib;
    return true;
}

bool rl_vendor_runs(rl_vendor_kind k)
{
    (void)k;
    return false;
}
