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
