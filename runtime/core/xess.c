/** @file xess.c
 * @brief XeSS-SR Vulkan dispatch. The user supplies the library, never an SDK at build time.
 */
#include "xess.h"
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(xe_image) == 48 && sizeof(xe_frame) == 360 && sizeof(xe_init) == 64, "XeSS Vulkan ABI");

#define LOAD(field, name) do { void *p = rl_vendor_sym(RL_VENDOR_XESS, name); memcpy(&a.field, &p, sizeof p); } while (0)

xe_requirements rl_xess_requirements(void)
{
    xe_requirements a;
    LOAD(instance, "xessVKGetRequiredInstanceExtensions");
    LOAD(device, "xessVKGetRequiredDeviceExtensions");
    LOAD(features, "xessVKGetRequiredDeviceFeatures");
    return a;
}

static bool merge(const char **exts, uint32_t *count, uint32_t max, const char *const *names, uint32_t n,
                  char *why, size_t size)
{
    uint32_t used = *count;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t j = 0;
        while (j < used && strcmp(names[i], exts[j]))
            j++;
        if (j != used)
            continue;
        if (used == max) {
            snprintf(why, size, "too many Vulkan extensions for XeSS");
            return false;
        }
        exts[used++] = names[i];
    }
    *count = used;
    return true;
}

bool rl_xess_instance(const xe_requirements *req, uint32_t api, const char **exts, uint32_t *count, uint32_t max,
                      char *why, size_t size)
{
    const char *const *names = NULL;
    uint32_t n = 0, min = 0;
    int rc = req->instance(&n, &names, &min);
    if (rc < 0 || min > api) {
        snprintf(why, size, "XeSS Vulkan instance requirements not met (result %d, API %u, need %u)", rc, api, min);
        return false;
    }
    return merge(exts, count, max, names, n, why, size);
}

/** @brief Some native libraries return a fresh feature chain only. A renderer may already enable
 * supported Vulkan 1.1-1.3 features, so do not ask twice for promoted structures. */
typedef struct xe_feature {
    uint32_t type;
    struct xe_feature *next;
} xe_feature;

static bool combine_features(void **head, const void *existing, char *why, size_t size)
{
    /* sType, equivalent Vulkan core structure, first VkBool32 in it, number of VkBool32s. */
    static const struct { uint32_t type, core, first, count; } fields[] = {
        { 1000059000, 0, 0, 55 }, { 49, 0, 0, 12 }, { 51, 0, 0, 47 }, { 53, 0, 0, 15 },
        { 1000083000, 49, 0, 4 }, /* 16-bit storage */
        { 1000177000, 51, 2, 3 }, /* 8-bit storage */
        { 1000082000, 51, 7, 2 }, /* float16/int8 */
        { 1000225002, 53, 7, 2 }, /* subgroup size control */
        { 1000314007, 53, 9, 1 }, /* synchronization2 */
        { 1000280000, 53, 13, 1 }, /* integer dot product */
        { 1000351000, 0, 0, 1 }, /* mutable descriptor type */
        { 1000506000, 0, 0, 2 }, /* cooperative matrix */
    };
    xe_feature *first = NULL, **tail = &first;
    for (xe_feature *node = *head; node; node = node->next) {
        size_t i = 0;
        while (i < sizeof fields / sizeof fields[0] && fields[i].type != node->type)
            i++;
        if (i == sizeof fields / sizeof fields[0]) {
            snprintf(why, size, "unknown XeSS device feature structure %u", node->type);
            return false;
        }
        const xe_feature *old = existing;
        while (old && old->type != node->type && old->type != fields[i].core)
            old = old->next;
        if (!old) {
            *tail = node;
            tail = &node->next;
            continue;
        }
        uint32_t offset = old->type == node->type ? 0 : fields[i].first;
        for (uint32_t j = 0; j < fields[i].count; j++) {
            uint32_t wanted, enabled;
            memcpy(&wanted, (const char *)(node + 1) + j * 4, 4);
            memcpy(&enabled, (const char *)(old + 1) + (offset + j) * 4, 4);
            if (wanted && !enabled) {
                snprintf(why, size, "XeSS needs disabled feature %u[%u]", node->type, j);
                return false;
            }
        }
    }
    *tail = (xe_feature *)(uintptr_t)existing;
    *head = first;
    return true;
}

bool rl_xess_device(const xe_requirements *req, rl_vkdev_build *b, char *why, size_t size)
{
    const char *const *names = NULL;
    uint32_t n = 0;
    int rc = req->device(b->instance, b->phys, &n, &names);
    if (rc < 0) {
        snprintf(why, size, "xessVKGetRequiredDeviceExtensions failed (%d)", rc);
        return false;
    }
    uint32_t count = b->nexts;
    if (!merge(b->exts, &count, b->max_exts, names, n, why, size))
        return false;
    /* Let XeSS patch the actual writable chain, not a second set of duplicate Vulkan feature structs. */
    void *features = (void *)(uintptr_t)b->pnext;
    rc = req->features(b->instance, b->phys, &features);
    if (rc == -4 && b->pnext) { /* INVALID_ARGUMENT: try the SDK's independent-chain form. */
        features = NULL;
        rc = req->features(b->instance, b->phys, &features);
        if (rc >= 0 && !combine_features(&features, b->pnext, why, size))
            return false;
    }
    if (rc < 0) {
        snprintf(why, size, "xessVKGetRequiredDeviceFeatures failed (%d)", rc);
        return false;
    }
    b->nexts = count;
    b->pnext = features;
    return true;
}

xe_api rl_xess_api(void)
{
    xe_api a;
    LOAD(create, "xessVKCreateContext");
    LOAD(destroy, "xessDestroyContext");
    LOAD(init, "xessVKInit");
    LOAD(execute, "xessVKExecute");
    LOAD(velocity, "xessSetVelocityScale");
    LOAD(exposure, "xessSetExposureMultiplier");
#undef LOAD
    return a;
}

static xe_image image(const rl_upscale_image *im)
{
    if (!im->handle)
        return (xe_image){ 0 };
    return (xe_image){ im->handle, im->image, rl_vendor_range(im), im->format, im->width, im->height };
}

static void release(rl_vendor *v) { v->xe_destroy(v->context); }

static rl_vendor_result failure(char *why, size_t size, const char *call, int code)
{
    snprintf(why, size, "%s failed (%d)", call, code);
    return RL_VENDOR_FAILED;
}

rl_vendor_result rl_xess_record(rl_vendor *v, const xe_api *a, uint64_t cmd, const rl_upscale_inputs *in,
                                char *why, size_t size)
{
    enum { high_mv = 1, inverted = 2, exposure = 4, responsive = 8, ldr = 64, jittered = 128, automatic = 256 };
    uint32_t flags = (in->motion_display_size ? high_mv : 0) | (in->depth_inverted ? inverted : 0) |
                     (in->motion_jittered ? jittered : 0) | (in->reactive.handle ? responsive : 0) |
                     (in->hdr ? 0 : ldr) | (in->exposure.handle ? exposure : in->auto_exposure && in->hdr ? automatic : 0);
    uint32_t w = in->out_rect.width, h = in->out_rect.height;
    /* Strongest preset whose dynamic range contains both axes. Ratios in tenths,
     * in SDK enum order from Ultra Performance through Native AA. */
    static const uint32_t ratios[] = { 30, 23, 20, 17, 15, 13, 10 };
    uint32_t quality = 100;
    for (uint32_t i = 1; i < sizeof ratios / sizeof ratios[0]; i++) {
        if ((uint64_t)in->in.width * ratios[i] < (uint64_t)w * 10 ||
            (uint64_t)in->in.height * ratios[i] < (uint64_t)h * 10)
            break;
        quality = 100 + i;
    }
    if (v->context && (w != v->width || h != v->height || flags != v->flags || quality != v->quality)) {
        if (v->pending)
            return RL_VENDOR_RETRY;
        rl_vendor_drop(v);
    }
    int rc;
    bool fresh = !v->context;
    if (fresh) {
        void *ctx = NULL;
        rc = a->create(v->dev.instance, v->dev.physical_device, v->dev.device, &ctx);
        if (rc < 0 || !ctx)
            return failure(why, size, "xessVKCreateContext", rc);
        xe_init params = { .width = w, .height = h, .quality = quality, .flags = flags };
        rc = a->init(ctx, &params);
        if (rc < 0) {
            a->destroy(ctx);
            return failure(why, size, "xessVKInit", rc);
        }
        v->context = ctx;
        v->release = release;
        v->xe_destroy = a->destroy;
        v->width = w;
        v->height = h;
        v->flags = flags;
        v->quality = quality;
    }
    const float *s = in->motion_scale;
    rc = a->velocity(v->context, s[0] ? s[0] : 1, s[1] ? s[1] : 1);
    if (rc < 0)
        return failure(why, size, "xessSetVelocityScale", rc);
    rc = a->exposure(v->context, in->pre_exposure > 0 ? 1 / in->pre_exposure : 1);
    if (rc < 0)
        return failure(why, size, "xessSetExposureMultiplier", rc);
    xe_xy src = { in->in.x, in->in.y }, dst = { in->out_rect.x, in->out_rect.y };
    xe_frame frame = { .color = image(&in->color), .velocity = image(&in->motion), .depth = image(&in->depth),
                       .exposure = image(&in->exposure), .mask = image(&in->reactive), .output = image(&in->out),
                       .jx = in->jitter[0], .jy = in->jitter[1], .exposure_scale = 1, .reset = fresh || in->reset,
                       .width = in->in.width, .height = in->in.height, .color_base = src, .depth_base = src,
                       .mask_base = src, .velocity_base = in->motion_display_size ? dst : src, .output_base = dst };
    rl_vendor_layout(v, cmd, in, true);
    rc = a->execute(v->context, cmd, &frame);
    rl_vendor_layout(v, cmd, in, false);
    v->pending = true;
    return rc < 0 ? failure(why, size, "xessVKExecute", rc) : RL_VENDOR_OK;
}
