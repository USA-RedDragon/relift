/** @file fsr4.c
 * @brief AMD FSR SDK 2.4 Vulkan ML upscaler, through the user's signed loader and provider.
 */
#include "fsr4.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(f4_image) == 48 && sizeof(f4_frame) == 432 && sizeof(f4_init) == 48, "FSR Vulkan ABI");

enum {
    get_versions = 4, override_version = 5, get_provider = 6,
    create_upscale = 0x10000, dispatch_upscale = 0x10001, header_version = 0x1000b, backend_vk = 0x1000003
};

f4_api rl_fsr4_api(void)
{
    f4_api a;
#define LOAD(field, name) do { void *p = rl_vendor_sym(RL_VENDOR_FSR4, name); memcpy(&a.field, &p, sizeof p); } while (0)
    LOAD(create, "ffxCreateContext");
    LOAD(destroy, "ffxDestroyContext");
    LOAD(query, "ffxQuery");
    LOAD(dispatch, "ffxDispatch");
#undef LOAD
    return a;
}

static f4_device device_info(const rl_post_device *d)
{
    return (f4_device){ d->device, d->physical_device, d->get_device_proc_addr };
}

/** @brief Names may carry a trailing star (driver update). IDs are opaque; never infer ML from their bits. */
static bool ml(const char *name)
{
    if (!name)
        return false;
    /* The direct provider omits the loader's prefix. */
    if (!strncmp(name, "FSR ", 4))
        name += 4;
    return !strncmp(name, "4.", 2) && name[2] >= '0' && name[2] <= '9';
}

bool rl_fsr4_provider(const rl_post_device *d, const f4_api *a, uint64_t *id, char *why, size_t size)
{
    f4_device device = device_info(d);
    uint64_t count = 0, ids[64];
    const char *names[64] = { 0 };
    f4_versions q = { .header.type = get_versions, .effect = create_upscale, .device = &device, .count = &count };
    uint32_t rc = a->query(NULL, &q.header);
    if (!rc && count && count <= 64) {
        q.ids = ids;
        q.names = names;
        rc = a->query(NULL, &q.header);
        for (uint64_t i = 0; !rc && i < count && i < 64; i++)
            if (ml(names[i])) {
                *id = ids[i];
                return true;
            }
    }
    if (rc)
        snprintf(why, size, "ffxQuery(GetVersions) failed (%u)", rc);
    else
        snprintf(why, size, "no FSR 4 Vulkan provider for this GPU and driver");
    return false;
}

static void release(rl_vendor *v) { v->ffx_destroy(&v->context, NULL); }

static bool start(rl_vendor *v, const f4_api *a, uint32_t w, uint32_t h, uint32_t flags, char *why, size_t size)
{
    f4_override select = { .header.type = override_version };
    if (!rl_fsr4_provider(&v->dev, a, &select.id, why, size))
        return false;
    struct { f4_header header; uint32_t version; } version = {
        { header_version, &select.header }, (4u << 22) | (1u << 12) | 2u
    };
    struct { f4_header header; f4_device device; } backend = { { backend_vk, &version.header }, device_info(&v->dev) };
    f4_init init = { .header = { create_upscale, &backend.header }, .flags = flags,
                     .max_render = { w, h }, .max_output = { w, h } };
    void *ctx = NULL;
    uint32_t rc = a->create(&ctx, &init.header, NULL);
    if (rc || !ctx) {
        snprintf(why, size, "ffxCreateContext failed (%u)", rc);
        return false;
    }
    f4_provider actual = { .header.type = get_provider };
    rc = a->query(&ctx, &actual.header);
    if (rc || actual.id != select.id || !ml(actual.name)) {
        snprintf(why, size, "ffxQuery could not confirm the selected FSR 4 provider (%u)", rc);
        a->destroy(&ctx, NULL);
        return false;
    }
    v->context = ctx;
    v->release = release;
    v->ffx_destroy = a->destroy;
    v->width = w;
    v->height = h;
    v->flags = flags;
    return true;
}

/** @brief VkFormat to FfxApiSurfaceFormat for the formats of the stage's images. */
static uint32_t format(int32_t vk)
{
    switch (vk) {
    case 109: return 3; /* RGBA32F */
    case 97: return 4; /* RGBA16F */
    case 103: return 6; /* RG32F */
    case 125: case 129: return 8; /* D24 */
    case 37: return 10; /* RGBA8 */
    case 43: return 12; /* RGBA8 sRGB */
    case 44: return 14; /* BGRA8 */
    case 50: return 15; /* BGRA8 sRGB */
    case 122: return 16; /* B10G11R11 */
    case 64: return 17; /* A2B10G10R10 */
    case 83: return 18; /* RG16F */
    case 76: return 21; /* R16F */
    case 70: case 124: case 128: return 23; /* R16, D16 */
    case 9: return 25; /* R8 */
    case 100: case 126: case 130: return 28; /* R32F, D32 */
    default: return 0;
    }
}

static bool image(f4_image *dst, const rl_upscale_image *src, bool write, char *why, size_t size)
{
    if (!src->handle)
        return true;
    uint32_t fmt = format(src->format);
    if (!fmt || src->level || src->layer) {
        snprintf(why, size, "unsupported Vulkan format %d, level %u or layer %u", src->format, src->level, src->layer);
        return false;
    }
    bool depth = src->format >= 124 && src->format <= 130;
    uint32_t usage = write ? 2 : depth ? 4 : 0;
    if (src->format >= 128 && src->format <= 130)
        usage |= 32;
    *dst = (f4_image){ .image = src->image, .type = 2, .format = fmt, .width = src->width, .height = src->height,
                       .depth = 1, .mips = 1, .usage = usage, .state = write ? 2 : 4 };
    return true;
}

rl_vendor_result rl_fsr4_record(rl_vendor *v, const f4_api *a, uint64_t cmd, const rl_upscale_inputs *in,
                                char *why, size_t size)
{
    uint32_t w = in->out_rect.width, h = in->out_rect.height;
    if (in->in.x || in->in.y || in->out_rect.x || in->out_rect.y || in->in.width > w || in->in.height > h) {
        snprintf(why, size, "FSR 4 needs origin-aligned images and no downscaling");
        return RL_VENDOR_FAILED;
    }
    enum { hdr = 1, display_mv = 2, jittered = 4, inverted = 8, auto_exp = 32, dynamic = 64, nonlinear = 256 };
    uint32_t flags = dynamic | (in->hdr ? hdr : 0) | (in->motion_display_size ? display_mv : 0) |
                     (in->motion_jittered ? jittered : 0) | (in->depth_inverted ? inverted : 0) |
                     (!in->exposure.handle ? auto_exp : 0) | (in->color_transfer ? nonlinear : 0);
    if (v->context && (w != v->width || h != v->height || flags != v->flags)) {
        if (v->pending)
            return RL_VENDOR_RETRY;
        rl_vendor_drop(v);
    }
    /* A guest DLSS request may omit the projection or timing; keep defaults for those fields only. */
    bool planes = in->camera_near > 0 && in->camera_far > in->camera_near && isfinite(in->camera_far);
    float n = planes ? in->camera_near : 0.1f, far_clip = planes ? in->camera_far : 10000;
    float fov = in->camera_fov > 0 && in->camera_fov < 3.14159265f ? in->camera_fov : 1.04719755f;
    float ms = in->frame_ms > 0 && isfinite(in->frame_ms) ? in->frame_ms : 1000.0f / 60;
    f4_frame f = { .header.type = dispatch_upscale, .cmd = cmd, .jitter = { in->jitter[0], in->jitter[1] },
                   .scale = { in->motion_scale[0] ? in->motion_scale[0] : 1, in->motion_scale[1] ? in->motion_scale[1] : 1 },
                   .render = { in->in.width, in->in.height }, .upscale = { w, h }, .sharpen = in->sharpness > 0,
                   .sharpness = in->sharpness, .delta_ms = ms, .reset = !v->context || in->reset,
                   .pre_exposure = in->pre_exposure > 0 ? in->pre_exposure : 1,
                   .near_plane = in->depth_inverted ? far_clip : n, .far_plane = in->depth_inverted ? n : far_clip,
                   .fov = fov, .meters = 1, .flags = in->color_transfer ? 2 : 0 };
    if (!image(&f.color, &in->color, false, why, size) || !image(&f.depth, &in->depth, false, why, size) ||
        !image(&f.motion, &in->motion, false, why, size) || !image(&f.exposure, &in->exposure, false, why, size) ||
        !image(&f.reactive, &in->reactive, false, why, size) || !image(&f.output, &in->out, true, why, size))
        return RL_VENDOR_FAILED;
    if (!v->context && !start(v, a, w, h, flags, why, size))
        return RL_VENDOR_FAILED;
    rl_vendor_layout(v, cmd, in, true);
    uint32_t rc = a->dispatch(&v->context, &f.header);
    rl_vendor_layout(v, cmd, in, false);
    v->pending = true;
    if (rc)
        snprintf(why, size, "ffxDispatch failed (%u)", rc);
    return rc ? RL_VENDOR_FAILED : RL_VENDOR_OK;
}
