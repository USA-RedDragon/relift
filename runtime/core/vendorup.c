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
                                           "xessSetVelocityScale", "xessSetExposureMultiplier", NULL };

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

void *rl_vendor_sym(rl_vendor_kind k, const char *name) { return rl_hostlib_sym(g_lib[k], name); }

void rl_vendor_retire(rl_vendor *v) { v->pending = false; }

void rl_vendor_drop(rl_vendor *v)
{
    if (v->context)
        v->release(v);
    v->context = NULL;
    v->pending = false;
}

rlvk_image_subresource_range rl_vendor_range(const rl_upscale_image *im)
{
    /* VkFormat D16_UNORM through D32_SFLOAT_S8_UINT, except S8_UINT. */
    bool depth = im->format >= 124 && im->format <= 130 && im->format != 127;
    return (rlvk_image_subresource_range){ depth ? RLVK_IMAGE_ASPECT_DEPTH_BIT : RLVK_IMAGE_ASPECT_COLOR_BIT,
                                          im->level, 1, im->layer, 1 };
}

/** @brief Both APIs sample read-only inputs, whereas relift keeps all images in GENERAL. */
void rl_vendor_layout(rl_vendor *v, uint64_t cmd, const rl_upscale_inputs *in, bool before)
{
    enum { read_only = 5, all_commands = 0x10000, memory_write = 0x10000, stencil = 4 };
    const rl_upscale_image *src[] = { &in->color, &in->depth, &in->motion, &in->exposure, &in->reactive };
    rlvk_image_memory_barrier images[5];
    uint32_t n = 0;
    for (size_t i = 0; i < 5; i++) {
        const rl_upscale_image *im = src[i];
        if (!im->handle)
            continue;
        rlvk_image_subresource_range range = rl_vendor_range(im);
        if (im->format >= 128 && im->format <= 130)
            range.aspectMask |= stencil;
        bool duplicate = false;
        for (uint32_t j = 0; j < n; j++)
            duplicate |= images[j].image == im->image && images[j].subresourceRange.baseMipLevel == im->level &&
                         images[j].subresourceRange.baseArrayLayer == im->layer;
        if (duplicate)
            continue;
        images[n++] = (rlvk_image_memory_barrier){ .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = before ? memory_write : RLVK_ACCESS_SHADER_READ_BIT,
            .dstAccessMask = before ? RLVK_ACCESS_SHADER_READ_BIT : RLVK_ACCESS_MEMORY_READ_BIT | memory_write,
            .oldLayout = before ? RLVK_IMAGE_LAYOUT_GENERAL : read_only,
            .newLayout = before ? read_only : RLVK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = UINT32_MAX, .dstQueueFamilyIndex = UINT32_MAX,
            .image = im->image, .subresourceRange = range };
    }
    rlvk_memory_barrier writes = { .sType = RLVK_ST_MEMORY_BARRIER, .srcAccessMask = memory_write,
                                    .dstAccessMask = RLVK_ACCESS_MEMORY_READ_BIT | memory_write };
    v->barrier(cmd, all_commands, all_commands, 0, 1, &writes, 0, NULL, n, images);
}
