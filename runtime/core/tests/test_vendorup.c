/** @file test_vendorup.c
 * @brief Exercise vendor calls without installing a vendor runtime or using a physical GPU.
 */
#include "runner.h"
#include "vendorup.h"
#include "xess.h"
#include "fsr4.h"
#include "vkdev.h"
#include <stdlib.h>
#include <relift/settings.h>

static int required_instance(uint32_t *count, const char *const **names, uint32_t *version)
{
    static const char *const required[] = { "common", "instance" };
    *count = 2;
    *names = required;
    *version = RLVK_API_VERSION_1_1;
    return 0;
}
static int required_device(uint64_t instance, uint64_t gpu, uint32_t *count, const char *const **names)
{
    static const char *const required[] = { "common", "device" };
    *count = 2;
    *names = required;
    return instance == 1 && gpu == 2 ? 0 : -4;
}
typedef struct feature_node {
    uint32_t type;
    struct feature_node *next;
    uint32_t flag;
} feature_node;

static int required_features(uint64_t instance, uint64_t gpu, void **features)
{
    static feature_node extra = { 1000351000, NULL, 1 };
    if (instance != 1 || gpu != 2 || !*features)
        return -3;
    *features = &extra;
    return 0;
}
TEST(vendor_xess_negotiates_before_device_creation_without_duplicate_extensions)
{
    char why[160];
    xe_candidate candidate = { 0 };
    xe_requirements req = { required_instance, required_device, required_features };
    const char *exts[3] = { "common" };
    uint32_t n = 1;
    CHECK(rl_xess_instance(&req, RLVK_API_VERSION_1_1, exts, &n, 3, why, sizeof why));
    CHECK(n == 2 && !strcmp(exts[1], "instance"));
    feature_node head = { 1000280000, NULL, 1 };
    rl_vkdev_build b = { .instance = 1, .phys = 2, .pnext = &head, .exts = exts, .nexts = 1, .max_exts = 3 };
    CHECK(rl_xess_device(&req, &b, &candidate, why, sizeof why));
    CHECK(b.pnext != &head && b.nexts == 2 && !strcmp(b.exts[1], "device"));
    rl_xess_discard(&candidate);
    b.exts = exts;
    b.pnext = NULL;
    b.nexts = 1;
    CHECK(!rl_xess_device(&req, &b, &candidate, why, sizeof why));
    CHECK(strstr(why, "-3") && b.nexts == 1 && !b.pnext);
    b.phys = 3;
    CHECK(!rl_xess_device(&req, &b, &candidate, why, sizeof why));
    CHECK(strstr(why, "-4"));
}

static int mutate_result;
static int mutate_features(uint64_t instance, uint64_t gpu, void **features)
{
    (void)instance;
    (void)gpu;
    feature_node *node = *features;
    if (!node)
        return -3;
    node->flag = 1;
    return mutate_result;
}

TEST(vendor_xess_failed_negotiation_preserves_the_build)
{
    feature_node original = { 1000351000, NULL, 0 };
    const char *exts[3] = { "common" };
    char why[160];
    xe_candidate candidate = { 0 };
    xe_requirements req = { required_instance, required_device, mutate_features };
    rl_vkdev_build b = { .instance = 1, .phys = 2, .pnext = &original, .exts = exts, .nexts = 1, .max_exts = 3 };
    mutate_result = -3;
    CHECK(!rl_xess_device(&req, &b, &candidate, why, sizeof why));
    CHECK(!original.flag && b.pnext == &original);
    CHECK(b.nexts == 1 && !exts[1]);
}

TEST(vendor_xess_rejected_device_can_retry_with_the_original_chain)
{
    feature_node original = { 1000351000, NULL, 0 };
    const char *exts[3] = { "common" };
    char why[160];
    xe_candidate candidate = { 0 };
    xe_requirements req = { required_instance, required_device, mutate_features };
    rl_vkdev_build b = { .instance = 1, .phys = 2, .pnext = &original, .exts = exts, .nexts = 1, .max_exts = 3 };
    const rl_vkdev_build retry = b;
    mutate_result = 0;
    CHECK(rl_xess_device(&req, &b, &candidate, why, sizeof why));
    CHECK(((const feature_node *)b.pnext)->flag);
    rl_xess_discard(&candidate);
    b = retry;
    CHECK(!((const feature_node *)b.pnext)->flag && !b.exts[1]);
}

static feature_node mutable_desc = { 1000351000, NULL, 1 };

static int separate_features(uint64_t instance, uint64_t gpu, void **features)
{
    static feature_node dot = { 1000280000, &mutable_desc, 1 };
    if (instance != 1 || gpu != 2 || *features)
        return -4;
    *features = &dot;
    return 0;
}

TEST(vendor_xess_accepts_separate_features_without_duplicating_promoted_flags)
{
    struct { uint32_t type; void *next; uint32_t flags[15]; } core13 = { .type = 53 };
    core13.flags[13] = 1; /* shaderIntegerDotProduct */
    char why[160];
    xe_candidate candidate = { 0 };
    xe_requirements req = { required_instance, required_device, separate_features };
    const char *exts[4];
    rl_vkdev_build b = { .instance = 1, .phys = 2, .pnext = &core13, .exts = exts, .max_exts = 4 };
    CHECK(rl_xess_device(&req, &b, &candidate, why, sizeof why));
    const feature_node *head = b.pnext;
    CHECK(!mutable_desc.next);
    CHECK_EQ(head->type, 1000351000);
    CHECK(head->flag && (void *)head->next == &core13 && !core13.next);
    rl_xess_discard(&candidate);
}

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

TEST(vendor_xess_selects_all_seven_modes_from_the_render_extent)
{
    const uint32_t sizes[] = { 640, 835, 960, 1130, 1280, 1477, 1920 };
    rl_upscale_inputs in = frame();
    rl_vendor v = { .dev = dev, .barrier = transition };
    char why[160];
    for (uint32_t i = 0; i < 7; i++) {
        in.in.width = sizes[i];
        in.in.height = (sizes[i] * 9 + 15) / 16;
        CHECK_EQ(rl_xess_record(&v, &xe, 4, &in, why, sizeof why), RL_VENDOR_OK);
        CHECK_EQ(init.quality, 100 + i);
        rl_vendor_retire(&v);
    }
    rl_vendor_drop(&v);
}

TEST(vendor_xess_records_and_retires_the_matching_history)
{
    rl_upscale_inputs in = frame();
    rl_vendor v = { .dev = dev, .barrier = transition };
    char why[160];
    CHECK_EQ(rl_xess_record(&v, &xe, 4, &in, why, sizeof why), RL_VENDOR_OK);
    CHECK_EQ(init.width, 1920);
    CHECK_EQ(init.height, 1080);
    CHECK_EQ(init.flags, 6);
    CHECK_EQ(init.quality, 104);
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

/** @brief Run with the test-only libraries in tests/vendor/check.sh, never with a user's library. */
TEST(vendor_shared_library_contract)
{
    if (!getenv("RELIFT_TEST_VENDOR_LOG"))
        return;
    rl_settings_declare_runtime();
    rl_settings_set("picture.upscaler", getenv("RELIFT_UPSCALER"));
    const rlvk_dev *d = rl_vkdev();
    CHECK(d);
    bool fsr = !strcmp(getenv("RELIFT_UPSCALER"), "fsr4");
    char why[256];
    bool ready = rl_vendor_ready(fsr ? RL_VENDOR_FSR4 : RL_VENDOR_XESS, d->device, why, sizeof why);
    if (getenv("RELIFT_TEST_XESS_REJECT")) {
        CHECK(!ready && why[0]);
        CHECK(rl_vendor_ready(RL_VENDOR_FSR4, d->device, why, sizeof why));
        return;
    }
    if (getenv("RELIFT_TEST_VENDOR_REJECT")) {
        CHECK(!ready && why[0]);
        return;
    }
    CHECK(ready);
    if (!fsr) {
        xe_api a = rl_xess_api();
        rl_upscale_inputs in = frame();
        rl_vendor v = { .dev = dev, .barrier = transition };
        CHECK_EQ(rl_xess_record(&v, &a, 4, &in, why, sizeof why), RL_VENDOR_OK);
        rl_vendor_drop(&v);
    }
}

TEST(vendor_menu_only_offers_a_probed_backend_and_explains_failure)
{
    char why[120];
    CHECK(rl_upscale_available(RL_UPSCALE_FSR2, why, sizeof why));
    rl_vendor_status(RL_VENDOR_XESS, 3, NULL);
    CHECK(rl_upscale_available(RL_UPSCALE_XESS, why, sizeof why));
    CHECK(!rl_vendor_ready(RL_VENDOR_XESS, 5, why, sizeof why));
    rl_vendor_status(RL_VENDOR_XESS, 0, "xessVKCreateContext failed (-3)");
    CHECK(!rl_upscale_available(RL_UPSCALE_XESS, why, sizeof why));
    CHECK(strstr(why, "xessVKCreateContext"));
    CHECK(!rl_upscale_available(RL_UPSCALE_FSR4, why, sizeof why));
    CHECK(why[0]);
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

static bool only_legacy, ignored_override, bare_version;
static f4_frame dispatched;
static uint32_t query(void **ctx, f4_header *h)
{
    if (ctx && h->type == 6) {
        f4_provider *p = (f4_provider *)h;
        p->id = ignored_override ? 33 : 42;
        p->name = ignored_override ? "FSR 3.1.6" : bare_version ? "4.1.2" : "FSR 4.1.2 *";
        return 0;
    }
    f4_versions *q = (f4_versions *)h;
    if (ctx || h->type != 4 || q->effect != 0x10000 || q->device->gpu != 2 || q->device->device != 3)
        return 6;
    *q->count = 2;
    if (q->ids) {
        q->ids[0] = 33;
        q->names[0] = "FSR 3.1.4";
        q->ids[1] = 42;
        q->names[1] = only_legacy ? "FSR 2.3.4" : bare_version ? "4.1.2" : "FSR 4.1.2 *";
    }
    return 0;
}
static uint32_t create(void **ctx, f4_header *h, const void *alloc)
{
    f4_init *p = (f4_init *)h;
    starts++;
    if (alloc || h->type != 0x10000 || h->next->type != 0x1000003 || h->next->next->type != 0x1000b ||
        h->next->next->next->type != 5 || ((f4_override *)h->next->next->next)->id != 42 ||
        p->flags != 73 || p->max_output[0] != 1920)
        return 6;
    *ctx = &dispatched;
    return 0;
}
static uint32_t destroy(void **ctx, const void *alloc)
{
    if (*ctx == &dispatched && !alloc)
        ends++;
    *ctx = NULL;
    return 0;
}
static uint32_t dispatch(void **ctx, const f4_header *h)
{
    if (*ctx != &dispatched || h->type != 0x10001)
        return 6;
    dispatched = *(const f4_frame *)h;
    return 0;
}
static const f4_api amd = { create, destroy, query, dispatch };

TEST(vendor_fsr4_pins_a_real_ml_provider_and_maps_vk_resources)
{
    rl_upscale_inputs in = frame();
    rl_vendor v = { .dev = dev, .barrier = transition };
    char why[160];
    CHECK_EQ(rl_fsr4_record(&v, &amd, 4, &in, why, sizeof why), RL_VENDOR_OK);
    CHECK_EQ(dispatched.cmd, 4);
    CHECK_EQ(dispatched.color.image, 21);
    CHECK_EQ(dispatched.color.format, 4);
    CHECK_EQ(dispatched.depth.format, 28);
    CHECK_EQ(dispatched.depth.usage, 4);
    CHECK_EQ(dispatched.motion.format, 18);
    CHECK_EQ(dispatched.motion.state, 4);
    CHECK_EQ(dispatched.output.state, 2);
    CHECK_EQ(dispatched.exposure.image, 25);
    CHECK(dispatched.jitter[1] == -0.125f && dispatched.scale[1] == -720 && dispatched.pre_exposure == 4);
    CHECK(dispatched.reset && dispatched.render[1] == 720 && dispatched.upscale[0] == 1920);
    CHECK(dispatched.near_plane == 10000 && dispatched.far_plane == 0.1f);
    in.camera_near = 0.32f;
    in.camera_far = 6000;
    in.camera_fov = 0.80285143f;
    in.frame_ms = 1000.0f / 30;
    CHECK_EQ(rl_fsr4_record(&v, &amd, 4, &in, why, sizeof why), RL_VENDOR_OK);
    CHECK(!dispatched.reset && starts == 1 && barriers == 4);
    CHECK(dispatched.near_plane == in.camera_far && dispatched.far_plane == in.camera_near);
    CHECK(dispatched.fov == in.camera_fov && dispatched.delta_ms == in.frame_ms);
    rl_vendor_drop(&v);
    CHECK_EQ(ends, 1);
}

TEST(vendor_fsr4_accepts_the_direct_provider_version_without_a_loader_prefix)
{
    rl_upscale_inputs in = frame();
    rl_vendor v = { .dev = dev, .barrier = transition };
    char why[160];
    bare_version = true;
    CHECK_EQ(rl_fsr4_record(&v, &amd, 4, &in, why, sizeof why), RL_VENDOR_OK);
    CHECK_EQ(dispatched.cmd, 4);
    rl_vendor_drop(&v);
}

TEST(vendor_fsr4_never_advertises_a_legacy_provider_as_ml)
{
    rl_upscale_inputs in = frame();
    rl_vendor v = { .dev = dev, .barrier = transition };
    char why[160];
    only_legacy = true;
    CHECK_EQ(rl_fsr4_record(&v, &amd, 4, &in, why, sizeof why), RL_VENDOR_FAILED);
    CHECK(!starts && strstr(why, "FSR 4"));
    only_legacy = false;
    ignored_override = true;
    CHECK_EQ(rl_fsr4_record(&v, &amd, 4, &in, why, sizeof why), RL_VENDOR_FAILED);
    CHECK(starts == 1 && ends == 1 && !barriers && strstr(why, "provider"));
}
