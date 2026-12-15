/** @file test_vendorup.c
 * @brief Exercise vendor calls without installing a vendor runtime or using a physical GPU.
 */
#include "runner.h"
#include "vendorup.h"
#include "xess.h"

static rl_upscale_inputs frame(void)
{
    return (rl_upscale_inputs){ .color = { 11, 1280, 720, 21, 97, 0, 0 }, .depth = { 12, 1280, 720, 22, 126, 0, 0 },
        .motion = { 13, 1280, 720, 23, 83, 0, 0 }, .out = { 14, 1920, 1080, 24, 97, 0, 0 },
        .exposure = { 15, 1, 1, 25, 100, 0, 0 }, .hdr = true, .pre_exposure = 4, .depth_inverted = true,
        .motion_scale = { 1280, -720 }, .jitter = { 0.25f, -0.125f }, .in = { 0, 0, 1280, 720 },
        .out_rect = { 0, 0, 1920, 1080 } };
}

static int starts, ends, barriers, create_error;
static xe_init init;
static xe_frame exec;
static float scale[3];
static int xe_create(uint64_t instance, uint64_t gpu, uint64_t device, void **ctx)
{
    starts++;
    if (instance != 1 || gpu != 2 || device != 3)
        return -99;
    if (!create_error)
        *ctx = &init;
    return create_error;
}
static int xe_destroy(void *ctx) { ends += ctx == &init; return 0; }
static int xe_begin(void *ctx, const xe_init *p) { init = *p; return ctx == &init ? 0 : -1; }
static int xe_motion(void *ctx, float x, float y) { scale[0] = x; scale[1] = y; return ctx == &init ? 0 : -1; }
static int xe_exp(void *ctx, float f) { scale[2] = f; return ctx == &init ? 0 : -1; }
static int xe_run(void *ctx, uint64_t cmd, const xe_frame *p)
{
    exec = *p;
    return ctx == &init && cmd == 4 ? 0 : -1;
}
static void RLVK_CALL transition(uint64_t cmd, uint32_t src, uint32_t dst, uint32_t flags, uint32_t nm,
                                const rlvk_memory_barrier *m, uint32_t nb, const void *b, uint32_t ni, const void *i)
{
    (void)src; (void)dst; (void)flags; (void)nm; (void)m; (void)nb; (void)b;
    const rlvk_image_memory_barrier *images = i;
    CHECK_EQ(cmd, 4);
    CHECK_EQ(ni, 4);
    CHECK_EQ(images[0].image, 21);
    CHECK_EQ(images[0].oldLayout, barriers % 2 ? 5 : 1);
    CHECK_EQ(images[0].newLayout, barriers % 2 ? 1 : 5);
    barriers++;
}
static const rl_post_device dev = { .instance = 1, .physical_device = 2, .device = 3 };
static const xe_api xe = { xe_create, xe_destroy, xe_begin, xe_run, xe_motion, xe_exp };

TEST(vendor_xess_records_and_retires_the_matching_history)
{
    rl_upscale_inputs in = frame();
    rl_vendor v = { .dev = dev, .barrier = transition };
    char why[160];
    CHECK_EQ(rl_xess_record(&v, &xe, 4, &in, why, sizeof why), RL_VENDOR_OK);
    CHECK_EQ(init.width, 1920);
    CHECK_EQ(init.height, 1080);
    CHECK_EQ(init.flags, 6);
    CHECK_EQ(init.quality, 103);
    CHECK_EQ(exec.color.view, 11);
    CHECK_EQ(exec.depth.range.aspectMask, 2);
    CHECK_EQ(exec.velocity.image, 23);
    CHECK_EQ(exec.output.image, 24);
    CHECK_EQ(exec.exposure.view, 15);
    CHECK_EQ(exec.width, 1280);
    CHECK(exec.jx == 0.25f && exec.jy == -0.125f && exec.reset);
    CHECK(scale[0] == 1280 && scale[1] == -720 && scale[2] == 0.25f);
    CHECK_EQ(rl_xess_record(&v, &xe, 4, &in, why, sizeof why), RL_VENDOR_OK);
    CHECK(!exec.reset);
    CHECK_EQ(starts, 1);
    in.reset = true;
    CHECK_EQ(rl_xess_record(&v, &xe, 4, &in, why, sizeof why), RL_VENDOR_OK);
    CHECK(exec.reset);
    in.depth_inverted = false;
    CHECK_EQ(rl_xess_record(&v, &xe, 4, &in, why, sizeof why), RL_VENDOR_RETRY);
    CHECK_EQ(ends, 0);
    rl_vendor_retire(&v);
    CHECK_EQ(rl_xess_record(&v, &xe, 4, &in, why, sizeof why), RL_VENDOR_OK);
    CHECK_EQ(ends, 1);
    CHECK_EQ(barriers, 8);
    rl_vendor_drop(&v);
    CHECK_EQ(ends, 2);
}

TEST(vendor_xess_creation_failure_names_the_call_and_never_records)
{
    rl_upscale_inputs in = frame();
    rl_vendor v = { .dev = dev, .barrier = transition };
    char why[160];
    create_error = -3;
    CHECK_EQ(rl_xess_record(&v, &xe, 4, &in, why, sizeof why), RL_VENDOR_FAILED);
    CHECK(strstr(why, "xessVKCreateContext") && strstr(why, "-3"));
    CHECK(!barriers && !ends);
}
