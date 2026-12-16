/** @file fake.c
 * @brief Test-only shared library for the two external Vulkan upscaler ABIs. No GPU commands.
 */
#include "fsr4.h"
#include "xess.h"
#include <stdio.h>
#include <stdlib.h>

static void mark(char tag)
{
    FILE *f = fopen(getenv("RELIFT_TEST_VENDOR_LOG"), "a");
    if (f) {
        fputc(tag, f);
        fclose(f);
    }
}

/* The test provider checks the public host contract, not vendor-specific implementation details. */
int reliftFgPrepareDevice(uint64_t instance, uint64_t gpu, rlvk_gipa_fn get, const void **chain,
                          const char **extensions, uint32_t capacity, uint32_t *count, uint32_t *want)
{
    mark('G');
    return !instance || !gpu || !get || !chain || !extensions || !capacity || !count || !want;
}

struct fg_device { uint64_t instance, gpu, device; uint32_t w, h, inverted; };
struct fg_frame {
    uint64_t cmd, color, depth, motion, output, id;
    uint32_t reset;
    float jitter_x, jitter_y, scale_x, scale_y, ms, near_plane, far_plane, fov;
    uint64_t real_depth, motion_uv, hudless;
    uint32_t flags;
    float view_to_clip[16], clip_to_view[16], clip_to_prev[16], prev_to_clip[16];
    int32_t color_format;
    uint32_t width, height;
    float mvec_scale_x, mvec_scale_y;
};

/* What a generator that takes the real inputs (RELIFT_TEST_FG_REAL) must get: depth, pixel-grid motion, the frame
 * before its UI, depth reversed (1 near), the camera of the test's view-projection and an identity move. */
static int real_inputs_wrong(const struct fg_frame *f)
{
    const float *v = f->view_to_clip, *p = f->clip_to_prev;
    return f->flags != (1u | 2u | 4u | 8u | 16u) || !f->real_depth || !f->motion_uv || !f->hudless ||
           f->real_depth == f->motion_uv || v[0] != 1.5f || v[5] != 2.0f || v[10] != 0.0f || v[11] != 0.1f ||
           v[14] != 1.0f || p[0] != 1.0f || p[5] != 1.0f || p[10] != 1.0f || p[15] != 1.0f || p[3] != 0.0f ||
           f->near_plane < 0.099f || f->near_plane > 0.101f || f->clip_to_view[0] < 0.66f || f->clip_to_view[0] > 0.67f;
}

int fsrfgCreate(const struct fg_device *d)
{
    mark('C');
    return !d->instance || !d->gpu || !d->device || d->w != 128 || d->h != 64 || !d->inverted;
}

int reliftFgRecord(const struct fg_frame *f)
{
    mark(f->reset ? 'S' : 'M');
    /* RELIFT_TEST_FG_FRAMES: keep every frame as given, for the test to check (it reads the images itself). */
    const char *dump = getenv("RELIFT_TEST_FG_FRAMES");
    if (dump) {
        FILE *o = fopen(dump, "ab");
        size_t n = o ? fwrite(f, sizeof *f, 1, o) : 0;
        if (o)
            fclose(o);
        return n != 1;
    }
    if (getenv("RELIFT_TEST_FG_REAL") && real_inputs_wrong(f))
        return 2;
    return !f->cmd || !f->color || !f->depth || f->depth != f->motion || !f->output || f->output == f->color ||
           f->id != (f->reset ? 1u : 2u) || f->scale_x != 128 || f->scale_y != 64 || f->ms <= 0;
}

int fsrfgDestroy(void) { mark('D'); return 0; }

int reliftVkPrepareDevice(uint64_t instance, uint64_t gpu, rlvk_gipa_fn gipa, const void **chain, const char **ext)
{
    if (!instance || !gpu || !gipa || !chain)
        return -1;
    mark('P');
    *ext = getenv("RELIFT_TEST_VENDOR_REJECT") ? "VK_FAKE_not_supported" : NULL;
    return 0;
}

uint32_t ffxQuery(void **ctx, f4_header *h)
{
    if (ctx || h->type != 4)
        return 1;
    f4_versions *q = (f4_versions *)h;
    *q->count = 1;
    if (q->names) {
        q->names[0] = "4.1.2";
        q->ids[0] = 42;
    }
    mark('Q');
    return 0;
}
uint32_t ffxCreateContext(void **ctx, f4_header *h, const void *alloc) { return 1; }
uint32_t ffxDestroyContext(void **ctx, const void *alloc) { return 1; }
uint32_t ffxConfigure(void **ctx, const f4_header *h) { return 1; }
uint32_t ffxDispatch(void **ctx, const f4_header *h) { return 1; }

int xessVKGetRequiredInstanceExtensions(uint32_t *count, const char *const **names, uint32_t *version)
{
    mark('I');
    *count = 0;
    *version = RLVK_API_VERSION_1_1;
    return 0;
}
int xessVKGetRequiredDeviceExtensions(uint64_t instance, uint64_t gpu, uint32_t *count, const char *const **names)
{
    static const char *bad[] = { "VK_FAKE_not_supported" };
    mark('D');
    *count = getenv("RELIFT_TEST_VENDOR_REJECT") != NULL || getenv("RELIFT_TEST_XESS_REJECT") != NULL;
    *names = bad;
    return 0;
}
int xessVKGetRequiredDeviceFeatures(uint64_t instance, uint64_t gpu, void **features) { mark('F'); return 0; }
int xessVKCreateContext(uint64_t instance, uint64_t gpu, uint64_t device, void **ctx)
{
    static int token;
    mark('C');
    *ctx = &token;
    return 0;
}
int xessVKInit(void *ctx, const xe_init *p) { mark('A'); return p->quality == 104 ? 0 : -1; }
int xessSetVelocityScale(void *ctx, float x, float y) { mark('V'); return 0; }
int xessSetExposureMultiplier(void *ctx, float exposure) { mark('E'); return 0; }
int xessVKExecute(void *ctx, uint64_t cmd, const xe_frame *p)
{
    mark('X');
    return p->reset && p->color.image && p->depth.image && p->velocity.image && p->output.image ? 0 : -1;
}
int xessDestroyContext(void *ctx) { mark('R'); return 0; }
