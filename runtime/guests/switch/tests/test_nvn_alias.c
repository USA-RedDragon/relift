/**
 * @file test_nvn_alias.c
 * @brief Images over the same guest bytes (nvn_vk.c sync_alias): a texture read takes what the GPU drew into another
 * image over its storage, unless the guest CPU wrote the bytes after that draw, as a game does when it fills a glyph
 * cache in the memory of a render target it no longer uses.
 */
#include "nvn/nvn_msaa_spv.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "nvn/nvn_watch.h"
#include "tc.h"

#include <relift/settings.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <string.h>
#include <time.h>

/** @brief nvn_vk_retire_superseded with no superseded image kept for reuse (the retire rule alone). */
static uint32_t retire_keeping_none(replay *r, uint64_t idle)
{
    nvn_vk_supersede_keep_set(0);
    uint32_t n = nvn_vk_retire_superseded(r, idle);
    nvn_vk_supersede_keep_set(UINT64_MAX);
    return n;
}

/** @brief Bytes the render target and the glyph texture share: one 64x64 RGBA8 or 128x128 R8 pitch-linear image. */
#define SPAN 0x4000u

static bool have_device(void)
{
    bool up = T_NEED_NVN_READY();
    return up;
}

/** @brief The byte pattern seed fills a range with. */
static uint8_t pattern(uint8_t seed, uint64_t i) { return (uint8_t)(seed + i * 7 + (i >> 8)); }

/** @brief Writes the pattern into [at, at + n) as guest CPU stores, through any write watch on it. */
static bool cpu_fill(uint64_t at, uint64_t n, uint8_t seed)
{
    for (uint64_t i = 0; i < n; i++)
        if (t_write(at + i, pattern(seed, i)).faulted)
            return false;
    return true;
}

/** @brief Whether [at, at + n) holds the pattern of seed. */
static bool holds(uint64_t at, uint64_t n, uint8_t seed)
{
    const uint8_t *m = t_mem();
    for (uint64_t i = 0; i < n; i++)
        if (m[at + i] != pattern(seed, i))
            return false;
    return true;
}

/** @brief A render target and a glyph texture over the same SPAN bytes of a pool at the page-aligned guest address at. */
typedef struct pair {
    replay r;
    nvn_gfx st;
    uint64_t at, rt, glyphs, low, high;
    nvn_tex_desc dglyphs, dlow, dhigh;
} pair;

static bool pair_make(pair *p, rl_ctx *c, uint64_t heap)
{
    uint64_t hp = hos.vm.host_page;
    memset(p, 0, sizeof *p);
    p->at = (heap + 0x20000 + hp - 1) / hp * hp;
    p->rt = heap + 0x800;
    p->glyphs = heap + 0x900;
    uint64_t pool = heap + 0x100;
    if (!nvn_pool_make(pool, p->at, 0x10000, 0))
        return false;
    nvn_tex_desc rt = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1,
                        .flags = 1u << 4, .stride = 256, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    nvn_tex_desc glyphs = { .target = 1, .format = 1, .width = 128, .height = 128, .depth = 1, .levels = 1,
                            .flags = 1u << 4, .stride = 128, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    if (!nvn_tex_layout(&rt) || !nvn_tex_layout(&glyphs) || rt.size != SPAN || glyphs.size != SPAN)
        return false;
    /* two halves of the glyph texture's bytes as textures of their own */
    nvn_tex_desc low = glyphs;
    low.height = 64;
    if (!nvn_tex_layout(&low))
        return false;
    nvn_tex_desc high = low;
    high.offset = SPAN / 2;
    p->low = heap + 0xa00;
    p->high = heap + 0xb00;
    p->dglyphs = glyphs;
    p->dlow = low;
    p->dhigh = high;
    if (!nvn_texture_record(p->rt, &rt, NULL))
        return false;
    p->r.c = c;
    p->r.mem = t_mem();
    p->r.st = &p->st;
    return true;
}

/** @brief The game makes the glyph textures over the target's memory, as it does once it is done with the target. */
static bool made_over(pair *p)
{
    return nvn_texture_record(p->glyphs, &p->dglyphs, NULL) && nvn_texture_record(p->low, &p->dlow, NULL) &&
           nvn_texture_record(p->high, &p->dhigh, NULL);
}

/** @brief Reads the glyph texture as a draw would and writes its host bytes back to its storage, so the test reads what a draw samples. */
static bool glyphs_seen(pair *p)
{
    vimg *v = nvn_vk_image(&p->r, p->glyphs);
    /* a later frame's read of a texture made earlier takes the guest's bytes again first, as a draw's does */
    g.presents++;
    return v && nvn_vk_refresh(&p->r, v) && nvn_vk_store_plain(&p->r, v) && nvn_vk_flush(&p->r);
}

TEST(nvn_spec_scan_leaves_kernel_writes_for_the_owner)
{
    setenv("RELIFT_NVN_UFFD_WATCH", "1", 1);
    rl_ctx *c = t_boot(NULL);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (t_heap(c, 0x400000) + 0x40000 + hp - 1) / hp * hp;
    nvn_watch w;
    CHECK(nvn_watch_start_exact(&w, at, hp));
    CHECK(cpu_fill(at, 1, 42));
    if (nvn_watch_uffd_active()) {
        uint64_t before[3], after[3];
        nvn_rctx *worker = nvn_vk_rctx_new();
        CHECK(worker != NULL);
        nvn_watch_uffd_stats(before);
        nvn_vk_rctx_use(worker);
        nvn_watch_scan();
        nvn_vk_rctx_use(NULL);
        nvn_watch_uffd_stats(after);
        CHECK_EQ(before[0], after[0]);
        const char *why = NULL;
        CHECK(nvn_vk_rctx_failed(worker, &why));
        nvn_vk_rctx_free(worker);
    }
    CHECK(nvn_watch_cpu_changed(&w));
    nvn_watch_release(at, hp);
}

TEST(nvn_spec_idle_check_leaves_changed_watch_for_the_owner)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (t_heap(c, 0x400000) + 0x40000 + hp - 1) / hp * hp;
    vimg v = { .storage = at, .alias_epoch = g.alias_epoch + 1, .d = { .target = 1, .size = hp } };
    nvn_rctx *worker = nvn_vk_rctx_new();
    CHECK(worker != NULL);
    CHECK(nvn_watch_start_exact(&v.watch, at, hp));
    CHECK(cpu_fill(at, 1, 42));
    uint64_t why[3];
    nvn_watch_why(why);
    nvn_vk_rctx_use(worker);
    bool idle = nvn_vk_image_idle(&v);
    nvn_vk_rctx_use(NULL);
    nvn_vk_rctx_free(worker);
    CHECK(!idle);
    nvn_watch_why(why);
    CHECK_EQ(why[2], 0);
    CHECK(!nvn_vk_image_idle(&v));
    nvn_watch_why(why);
    CHECK_EQ(why[2], 1);
    nvn_watch_release(at, hp);
}

TEST(nvn_alias_samples_cpu_glyph_added_after_an_earlier_draw_before_present)
{
    rl_ctx *c = t_boot(NULL);
    bool up = have_device();
    CHECK(up || !getenv("RELIFT_VK_REQUIRE"));
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    CHECK(cpu_fill(p.at, SPAN, 17));
    CHECK(made_over(&p));
    vimg *v = nvn_vk_image(&p.r, p.glyphs);
    CHECK(v && nvn_vk_refresh(&p.r, v) && nvn_vk_flush(&p.r));
    CHECK(cpu_fill(p.at + 4096, 32, 91));
    CHECK(!nvn_vk_refresh_quiet(v));
    CHECK(!nvn_vk_image_idle(v));
    CHECK(nvn_vk_refresh(&p.r, v) && nvn_vk_store_plain(&p.r, v) && nvn_vk_flush(&p.r));
    CHECK(holds(p.at + 4096, 32, 91));
}

typedef struct arm_lock_trial {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    uint64_t at, ns;
    bool warm, go, done;
} arm_lock_trial;

static void *arm_trial_thread(void *arg)
{
    arm_lock_trial *t = arg;
    nvn_vk_arm_aliases(t->at, SPAN);
    pthread_mutex_lock(&t->mu);
    t->warm = true;
    pthread_cond_broadcast(&t->cv);
    while (!t->go)
        pthread_cond_wait(&t->cv, &t->mu);
    pthread_mutex_unlock(&t->mu);
    uint64_t start = rl_clock_ns();
    nvn_vk_arm_aliases(t->at, SPAN);
    t->ns = rl_clock_ns() - start;
    pthread_mutex_lock(&t->mu);
    t->done = true;
    pthread_cond_broadcast(&t->cv);
    pthread_mutex_unlock(&t->mu);
    return NULL;
}

TEST(nvn_armed_alias_memo_skips_the_lock_but_rearms_new_writers)
{
    rl_ctx *c = t_boot(NULL);
    bool up = have_device();
    CHECK(up || !getenv("RELIFT_VK_REQUIRE"));
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    CHECK(cpu_fill(p.at, SPAN, 17));
    vimg *target = nvn_vk_image(&p.r, p.rt);
    CHECK(target);
    nvn_vk_written(target);
    CHECK(nvn_vk_flush(&p.r));
    nvn_vk_arm_aliases(p.at, SPAN);
    CHECK(target->alias_armed);

    uint64_t fresh_at = p.at + SPAN;
    nvn_vk_arm_aliases(fresh_at, SPAN);
    uint64_t other = p.rt + 0x400;
    nvn_tex_desc d = target->d;
    d.offset = SPAN;
    d.storage = 0;
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(other, &d, NULL));
    CHECK(cpu_fill(fresh_at, SPAN, 49));
    vimg *new_target = nvn_vk_image(&p.r, other);
    CHECK(new_target);
    CHECK(!new_target->alias_armed);
    nvn_vk_written(new_target);
    CHECK(nvn_vk_flush(&p.r));
    nvn_vk_arm_aliases(fresh_at, SPAN);
    CHECK(new_target->alias_armed && !new_target->armed_idle);
    uint8_t *pixels = nvn_vk_read_rgba8(&p.r, new_target);
    CHECK(pixels);
    uint8_t expected[SPAN];
    for (unsigned i = 0; i < SPAN; i++)
        expected[i] = pattern(49, i);
    CHECK(!memcmp(pixels, expected, sizeof expected));
    free(pixels);

    arm_lock_trial t = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .at = p.at };
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, arm_trial_thread, &t), 0);
    pthread_mutex_lock(&t.mu);
    while (!t.warm)
        pthread_cond_wait(&t.cv, &t.mu);
    nvn_lock();
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += 50000000;
    if (until.tv_nsec >= 1000000000) {
        until.tv_sec++;
        until.tv_nsec -= 1000000000;
    }
    t.go = true;
    pthread_cond_broadcast(&t.cv);
    while (!t.done && pthread_cond_timedwait(&t.cv, &t.mu, &until) == 0) {
    }
    bool while_locked = t.done;
    nvn_unlock();
    pthread_mutex_unlock(&t.mu);
    CHECK_EQ(pthread_join(worker, NULL), 0);
    pthread_cond_destroy(&t.cv);
    pthread_mutex_destroy(&t.mu);
    t_note("alias arm: %llu ns while the replay lock was held; fresh target %u exact bytes\n",
           (unsigned long long)t.ns, SPAN);
    CHECK(while_locked);
}

static PFN_vkAllocateDescriptorSets alias_alloc_sets;
static unsigned alias_set_attempts;

static VkResult VKAPI_PTR alias_fail_direct_fill(VkDevice dev, const VkDescriptorSetAllocateInfo *info,
                                                VkDescriptorSet *sets)
{
    if (++alias_set_attempts == 2)
        return VK_ERROR_OUT_OF_POOL_MEMORY;
    return alias_alloc_sets(dev, info, sets);
}

static void same_mirror_alias(bool fail_fill)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = have_device();
    CHECK(up || !getenv("RELIFT_VK_REQUIRE"));
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    CHECK(cpu_fill(p.at, SPAN, 0x39));
    void *buffer = NULL;
    uint64_t off = 0;
    CHECK(nvn_guest_buffer(p.at, SPAN, &buffer, &off) && nvn_mirror_buffer(buffer));
    vimg *src = nvn_vk_image(&p.r, p.rt);
    CHECK(src && made_over(&p));
    vimg *dst = nvn_vk_image(&p.r, p.glyphs);
    CHECK(dst && nvn_vk_flush(&p.r));
    CHECK(nvn_vk_begin(&p.r));
    const uint8_t rgba[] = { 0x13, 0x57, 0x9b, 0xdf };
    const VkClearColorValue color = { .float32 = { 0x13 / 255.f, 0x57 / 255.f, 0x9b / 255.f, 0xdf / 255.f } };
    const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    nvn_vk_barrier(g.cb);
    VK(vkCmdClearColorImage)(g.cb, src->image, VK_IMAGE_LAYOUT_GENERAL, &color, 1, &range);
    nvn_vk_barrier(g.cb);
    nvn_vk_written(src);
    uint64_t serial = nvn_vk_submitted(), epoch = nvn_vk_flush_epoch();
    alias_alloc_sets = VK(vkAllocateDescriptorSets);
    alias_set_attempts = 0;
    if (fail_fill)
        g.fns.f[VKG_vkAllocateDescriptorSets] = (void (*)(void))alias_fail_direct_fill;
    ++g.presents;
    vimg *bound = nvn_vk_image(&p.r, p.glyphs);
    g.fns.f[VKG_vkAllocateDescriptorSets] = (void (*)(void))alias_alloc_sets;
    CHECK(bound == dst);
    if (fail_fill) {
        CHECK(alias_set_attempts >= 2);
        CHECK(nvn_vk_submitted() > serial);
    } else {
        CHECK_EQ(nvn_vk_submitted(), serial);
        CHECK_EQ(nvn_vk_flush_epoch(), epoch);
    }
    CHECK(nvn_vk_reading_guest(p.at, SPAN));
    for (uint64_t i = 0; i < SPAN; ++i)
        CHECK_EQ(t_mem()[p.at + i], rgba[i % 4]);
    CHECK(cpu_fill(p.at, SPAN, 0x8f));
    CHECK(nvn_vk_store_plain(&p.r, dst) && nvn_vk_flush(&p.r));
    CHECK(nvn_vk_reading_guest(p.at, SPAN));
    for (uint64_t i = 0; i < SPAN; ++i)
        CHECK_EQ(t_mem()[p.at + i], rgba[i % 4]);
}

TEST(nvn_same_mirror_alias_preserves_rgba_bytes_without_an_intermediate_submit) { same_mirror_alias(false); }
TEST(nvn_same_mirror_alias_settles_when_direct_fill_fails) { same_mirror_alias(true); }

TEST(nvn_alias_refill_preserves_the_guest_write_and_reuses_the_device_bytes)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    CHECK(cpu_fill(p.at, SPAN, 17));
    vimg *src = nvn_vk_image(&p.r, p.rt);
    CHECK(src && nvn_vk_flush(&p.r));
    CHECK(cpu_fill(p.at, SPAN, 44));
    CHECK(made_over(&p));
    vimg *dst = nvn_vk_image(&p.r, p.glyphs);
    CHECK(dst && nvn_vk_flush(&p.r));
    nvn_vk_written(src);
    uint64_t made, before, after;
    uint64_t writes = nvn_ab_ctr[6], refills = nvn_ab_ctr[7];
    nvn_vk_alias_refill_force(1);
    nvn_untile_arena_stats(&made, &before);
    CHECK(nvn_vk_image_sync(&p.r, dst) && nvn_vk_flush(&p.r));
    nvn_untile_arena_stats(&made, &after);
    nvn_vk_alias_refill_force(-1);
    CHECK(holds(p.at, SPAN, 17));
    CHECK(cpu_fill(p.at, SPAN, 55));
    CHECK(nvn_vk_store_plain(&p.r, dst) && nvn_vk_flush(&p.r));
    CHECK(holds(p.at, SPAN, 17));
    CHECK_EQ(nvn_ab_ctr[6], writes + 1);
    if (nvn_untile_can(src) && nvn_untile_can(dst)) {
        CHECK_EQ(after, before + 1);
        CHECK_EQ(nvn_ab_ctr[7], refills + 1);
    }
    /* A pitch gap or a final partial block row must come from guest memory, not a prior slab user. */
    src->d.stride += 4;
    CHECK(!nvn_untile_refill(&p.r, src, dst));
    src->d.stride = 0;
    src->d.block_h = 4;
    src->d.height--;
    CHECK(!nvn_untile_refill(&p.r, src, dst));
}

static uint64_t rt_view_format(rl_ctx *c, uint8_t *mem)
{
    rl_st32(mem, c->x[1], rl_ld32(mem, c->x[0]));
    c->x[0] = 1;
    return c->x[30];
}

static uint64_t rt_view_unset(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = 0;
    return c->x[30];
}

static uint64_t rt_view_loader(rl_ctx *c, uint8_t *mem)
{
    c->x[0] = t_code(!strcmp((const char *)(mem + c->x[0]), "nvnTextureViewGetFormat") ? 1 : 2);
    return c->x[30];
}

static void bind_rt_view(bool matching_size)
{
    rl_ctx *c = t_boot(NULL);
    bool up = have_device();
    CHECK(up || !getenv("RELIFT_VK_REQUIRE"));
    if (!up)
        return;
    uint64_t heap = t_heap(c, 0x200000), at = heap + 0x20000, pool = heap + 0x100, tex = heap + 0x800;
    c->sp = heap + 0x100000;
    uint64_t addrs[] = { t_code(0), t_code(1), t_code(2) }, code_free = 0x9000000ull;
    rl_fn fns[] = { rt_view_loader, rt_view_format, rt_view_unset };
    t_guest_fns(addrs, fns, 3);
    const rl_switch_hook *hook = rl_nvn_switch_hook();
    CHECK_EQ(hook->start(hook->user, &code_free), 0);
    rl_dispatch_view(c);
    hook->defined(hook->user, "nvnBootstrapLoaderInternal", t_code(0));
    nvn_tex_desc d = { .target = 1, .format = 3, .width = 4, .height = 4, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 32, .pool = pool, .swizzle = { 2, 3, 4, 5 } };
    CHECK(nvn_pool_make(pool, at, 0x10000, 0));
    memset(t_mem() + at, 0x13, 0x10000);
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    struct {
        uint64_t tex, view;
        uint8_t bytes[NVN_VIEW_BYTES];
    } payload = { .tex = tex, .view = NVN_SNAP | 16, .bytes = { matching_size ? 1 : 8 } };
    nvn_cmdset set = { .bytes = (uint8_t *)&payload, .nbytes = sizeof payload };
    static nvn_gfx st;
    static replay r;
    r = (replay){ .c = c, .mem = t_mem(), .st = &st, .s = &set };
    nvn_cmd bind = { .op = NVN_CMD_SET_RENDER_TARGETS, .x = { 0, 1, NVN_SNAP, NVN_SNAP | 8 } };
    int rc = nvn_vk_cmd(&r, &bind);
    if (!matching_size) {
        CHECK_EQ(rc, RL_PENDING);
        CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
        CHECK_EQ(t_mem()[at], 0x13);
        return;
    }
    CHECK_EQ(rc, RL_OK);
    CHECK_EQ(st.color[0].format, VK_FORMAT_R8_UNORM);
    float color[4] = { 171 / 255.f, 0, 0, 1 };
    r.s = &(nvn_cmdset){ .bytes = (uint8_t *)color, .nbytes = sizeof color };
    nvn_cmd clear = { .op = NVN_CMD_CLEAR_COLOR, .x = { 0, 0, NVN_SNAP, 0xf } };
    CHECK_EQ(nvn_vk_cmd(&r, &clear), RL_OK);
    CHECK(nvn_vk_store_plain(&r, st.color[0].v) && nvn_vk_flush(&r));
    for (unsigned y = 0; y < d.height; y++) {
        for (unsigned x = 0; x < d.width; x++)
            CHECK_EQ(t_mem()[at + y * d.stride + x], 171);
        CHECK_EQ(t_mem()[at + y * d.stride + d.width], 0x13);
    }
}

TEST(nvn_rt_view_same_texel_size_renders_through_the_view) { bind_rt_view(true); }
TEST(nvn_rt_view_unchanged_control_different_texel_size_is_rejected) { bind_rt_view(false); }

static void draw_targetless_scissor(replay *r, VkRect2D *area)
{
    /* The fullscreen triangle has no attachments or fragment outputs. Observe its rasterization with an occlusion query. */
    VkShaderModuleCreateInfo shader = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                       .codeSize = sizeof nvn_msaa_vert_spv, .pCode = nvn_msaa_vert_spv };
    VkShaderModule vert;
    CHECK_EQ(VK(vkCreateShaderModule)(g.dev, &shader, NULL, &vert), VK_SUCCESS);
    VkPipelineLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout layout;
    CHECK_EQ(VK(vkCreatePipelineLayout)(g.dev, &li, NULL, &layout), VK_SUCCESS);
    VkFormat formats[8] = { 0 };
    VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                                .colorAttachmentCount = 8, .pColorAttachmentFormats = formats };
    VkPipelineShaderStageCreateInfo stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                             .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vert, .pName = "main" };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                   .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkPipelineViewportStateCreateInfo vp = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                             .viewportCount = 1, .scissorCount = 1 };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1.f };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState blends[8] = { 0 };
    VkPipelineColorBlendStateCreateInfo bs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                               .attachmentCount = 8, .pAttachments = blends };
    const VkDynamicState states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                            .dynamicStateCount = 2, .pDynamicStates = states };
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering,
                                         .stageCount = 1, .pStages = &stage, .pVertexInputState = &vi,
                                         .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
                                         .pMultisampleState = &ms, .pColorBlendState = &bs, .pDynamicState = &ds,
                                         .layout = layout };
    VkPipeline pipe;
    CHECK_EQ(VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &ci, NULL, &pipe), VK_SUCCESS);
    VkQueryPoolCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                  .queryType = VK_QUERY_TYPE_OCCLUSION, .queryCount = 1 };
    VkQueryPool query;
    CHECK_EQ(VK(vkCreateQueryPool)(g.dev, &qi, NULL, &query), VK_SUCCESS);
    CHECK(nvn_vk_begin(r));
    VK(vkCmdResetQueryPool)(g.cb, query, 0, 1);
    CHECK(nvn_vk_begin_rendering(r, area));
    CHECK_EQ(area->extent.width, 116);
    CHECK_EQ(area->extent.height, 58);
    VkViewport viewport;
    VkRect2D clip;
    CHECK_EQ(nvn_draw_viewports(r->st, *area, 0, &viewport, &clip), 1);
    VK(vkCmdSetViewport)(g.cb, 0, 1, &viewport);
    VK(vkCmdSetScissor)(g.cb, 0, 1, &clip);
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VK(vkCmdBeginQuery)(g.cb, query, 0, g.occlusion_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
    VK(vkCmdEndQuery)(g.cb, query, 0);
    CHECK(nvn_vk_flush(r));
    uint64_t samples = 0;
    CHECK_EQ(VK(vkGetQueryPoolResults)(g.dev, query, 0, 1, sizeof samples, &samples, sizeof samples,
                                      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), VK_SUCCESS);
    CHECK(samples != 0);
    if (g.occlusion_precise)
        CHECK_EQ(samples, 5000);
    printf("  attachment-less draw counted %llu samples\n", (unsigned long long)samples);
    VK(vkDestroyQueryPool)(g.dev, query, NULL);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, layout, NULL);
    VK(vkDestroyShaderModule)(g.dev, vert, NULL);
}

TEST(nvn_rt_view_no_targets_uses_scissor_far_corner)
{
    rl_ctx *c = t_boot(NULL);
    bool up = have_device();
    CHECK(up || !getenv("RELIFT_VK_REQUIRE"));
    if (!up)
        return;
    static nvn_gfx st;
    static replay r;
    r = (replay){ .c = c, .mem = t_mem(), .st = &st };
    nvn_cmd bind = { .op = NVN_CMD_SET_RENDER_TARGETS, .x = { 0, 8 } };
    nvn_cmd scissor = { .op = NVN_CMD_SET_SCISSOR, .x = { 0, 16, 8, 100, 50 } };
    CHECK_EQ(nvn_vk_cmd(&r, &bind), RL_OK);
    VkRect2D area;
    CHECK(!nvn_vk_begin_rendering(&r, &area));
    CHECK_EQ(nvn_vk_cmd(&r, &scissor), RL_OK);
    draw_targetless_scissor(&r, &area);
    st.viewports[0][2] = 160;
    st.viewports[0][3] = 90;
    CHECK(nvn_vk_begin_rendering(&r, &area));
    CHECK_EQ(area.extent.width, 160);
    CHECK_EQ(area.extent.height, 90);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_color_reduction_preserves_neighboring_colors_on_the_target_and_its_alias)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    memset(t_mem() + p.at, 0, SPAN);
    nvn_cmdset targets = { .bytes = (uint8_t *)&p.rt, .nbytes = sizeof p.rt };
    p.r.s = &targets;
    nvn_cmd bind = { .op = NVN_CMD_SET_RENDER_TARGETS, .x = { 0, 1, NVN_SNAP } };
    CHECK_EQ(nvn_vk_cmd(&p.r, &bind), RL_OK);
    /* UNORM8: cover both thresholds with differences one below, at and one above them.
     * Alternate each with the base color so adjacent pixels differ by that amount. */
    const uint8_t delta[] = { 0, 6, 0, 7, 0, 8, 0, 10, 0, 11, 0, 12, 0, 7, 0, 11 };
    nvn_cmd thresholds = { .op = NVN_CMD_SET_COLOR_REDUCTION_THRESHOLDS, .x = { 0, 0, 7, 11 } };
    /* Four identical bands in one pass: no hint, disabled, enabled, disabled again. */
    float color[] = { 0, 0, 1, 1 };
    nvn_cmdset set = { .bytes = (uint8_t *)color, .nbytes = sizeof color };
    p.r.s = &set;
    for (unsigned x = 0; x < 64; x++) {
        if (x == sizeof delta)
            CHECK_EQ(nvn_vk_cmd(&p.r, &thresholds), RL_OK);
        if (x && x % sizeof delta == 0) {
            nvn_cmd enable = { .op = NVN_CMD_SET_COLOR_REDUCTION_ENABLE, .x = { 0, x == 2 * sizeof delta } };
            CHECK_EQ(nvn_vk_cmd(&p.r, &enable), RL_OK);
            CHECK(nvn_vk_pass_open());
        }
        color[0] = (64 + delta[x % sizeof delta]) / 255.0f;
        nvn_cmd stripe = { .op = NVN_CMD_SET_SCISSOR, .x = { 0, x, 0, 1, 64 } };
        nvn_cmd clear = { .op = NVN_CMD_CLEAR_COLOR, .x = { 0, 0, NVN_SNAP, 0xf } };
        CHECK_EQ(nvn_vk_cmd(&p.r, &stripe), RL_OK);
        CHECK_EQ(nvn_vk_cmd(&p.r, &clear), RL_OK);
    }
    nvn_vk_end_rendering();
    uint8_t *px = nvn_vk_read_rgba8(&p.r, p.st.color[0].v);
    CHECK(px != NULL);
    for (unsigned i = 0; i < SPAN; i += 4) {
        CHECK_EQ(px[i], 64 + delta[(i / 4) % sizeof delta]);
        CHECK_EQ(px[i + 1], 0);
        CHECK_EQ(px[i + 2], 255);
        CHECK_EQ(px[i + 3], 255);
    }
    CHECK(made_over(&p));
    CHECK(glyphs_seen(&p));
    CHECK(!memcmp(px, t_mem() + p.at, SPAN));
    free(px);
}

TEST(nvn_tiled_cache_flushes_end_rendering_before_an_alias_read)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static pair p;
    uint64_t heap = t_heap(c, 0x400000);
    uint8_t reference[SPAN];
    float red[] = { 1, 0, 0, 1 };
    nvn_cmdset set = { .bytes = (uint8_t *)red, .nbytes = sizeof red };
    /* Compare explicit pass end, both flushes and an alias read with no intervening flush.
     * Action 7 is unknown, not a placement hint. */
    const struct {
        unsigned size, hint, flush;
    } cases[] = {
        { 0, 0, 0 },
        { 32, 1, 3 }, { 32, 2, 4 }, { 64, 5, 3 }, { 64, 6, 4 },
        { 32, 1, 0 }, { 32, 2, 0 }, { 64, 5, 0 }, { 64, 6, 0 }, { 32, 7, 0 },
    };
    nvn_stats_reset(NULL, true);
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        CHECK(pair_make(&p, c, heap + i * 0x40000));
        memset(t_mem() + p.at, 0, SPAN);
        nvn_cmdset targets = { .bytes = (uint8_t *)&p.rt, .nbytes = sizeof p.rt };
        p.r.s = &targets;
        nvn_cmd bind = { .op = NVN_CMD_SET_RENDER_TARGETS, .x = { 0, 1, NVN_SNAP } };
        CHECK_EQ(nvn_vk_cmd(&p.r, &bind), RL_OK);
        p.r.s = &set;
        nvn_cmd clear = { .op = NVN_CMD_CLEAR_COLOR, .x = { 0, 0, NVN_SNAP, 0xf } };
        CHECK_EQ(nvn_vk_cmd(&p.r, &clear), RL_OK);
        CHECK(nvn_vk_pass_open());
        if (!i) {
            nvn_vk_end_rendering();
        } else {
            unsigned size = cases[i].size;
            nvn_cmd tile = { .op = NVN_CMD_SET_TILED_CACHE_TILE_SIZE, .x = { 0, size, size } };
            CHECK_EQ(nvn_vk_cmd(&p.r, &tile), RL_OK);
            CHECK(nvn_vk_pass_open());
            tile.x[2] = size * 2;
            CHECK_EQ(nvn_vk_cmd(&p.r, &tile), RL_OK);
            CHECK(nvn_vk_pass_open());
            /* Enable/disable tiling and render-target binning are placement hints. */
            nvn_cmd action = { .op = NVN_CMD_SET_TILED_CACHE_ACTION, .x = { 0, cases[i].hint } };
            CHECK_EQ(nvn_vk_cmd(&p.r, &action), RL_OK);
            CHECK(nvn_vk_pass_open());
            if (cases[i].flush) {
                action.x[1] = cases[i].flush;
                CHECK_EQ(nvn_vk_cmd(&p.r, &action), RL_OK);
            }
        }
        CHECK_EQ(nvn_vk_pass_open(), i != 0 && !cases[i].flush);
        CHECK(nvn_vk_recording());
        CHECK(made_over(&p));
        CHECK(glyphs_seen(&p));
        if (!i) {
            memcpy(reference, t_mem() + p.at, SPAN);
            CHECK_EQ(reference[0], 255);
            CHECK_EQ(reference[SPAN - 1], 255);
        } else {
            CHECK(!memcmp(reference, t_mem() + p.at, SPAN));
        }
    }
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_TILED_CACHE_ACTION, NVN_STATS_IGNORED), 1);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_TILED_CACHE_ACTION, NVN_STATS_OK), 12);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_TILED_CACHE_TILE_SIZE, NVN_STATS_IGNORED), 0);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_TILED_CACHE_TILE_SIZE, NVN_STATS_OK), 18);
    nvn_stats_reset(NULL, false);
}

TEST(nvn_virtual_unmap_reloads_gpu_written_texture)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_FIXTURE(have_device()))
        return;
    static pair p;
    uint64_t heap = t_heap(c, 0x200000);
    CHECK(pair_make(&p, c, heap));
    static const int32_t ints[] = { 4096 };
    static const uint8_t device[] = { 0 };
    static const struct rl_nvn_layout l = { .nints = 1, .ints = ints, .int_device = device, .pool_page_info = 0 };
    rl_nvn_set_layout(&l);
    uint64_t virt = heap + 0x200, req = heap + 0x400;
    CHECK(nvn_pool_make(virt, 0, 0x10000, 0x2a1));
    memset(t_mem() + req, 0, 0x28);
    rl_st64(t_mem(), req, heap + 0x100);
    rl_st64(t_mem(), req + 24, 0x10000);
    c->x[0] = virt; c->x[1] = 1; c->x[2] = req;
    CHECK_EQ(nvnh_nvnMemoryPoolMapVirtual(c, t_mem()), 0);
    CHECK_EQ(c->x[0], 1);
    p.dglyphs.pool = virt;
    CHECK(made_over(&p));
    CHECK(cpu_fill(p.at, SPAN, 17));
    vimg *v = nvn_vk_image(&p.r, p.glyphs);
    CHECK(v && nvn_vk_flush(&p.r));
    CHECK(cpu_fill(p.at, SPAN, 41));
    nvn_vk_written(v);
    rl_st64(t_mem(), req, 0);
    c->x[0] = virt; c->x[1] = 1; c->x[2] = req;
    CHECK_EQ(nvnh_nvnMemoryPoolMapVirtual(c, t_mem()), 0);
    CHECK_EQ(c->x[0], 1);
    CHECK(holds(p.at, SPAN, 17));
    CHECK_EQ(nvn_pool_gpu(virt), 0);
    CHECK(cpu_fill(p.at, SPAN, 91));
    rl_st64(t_mem(), req, heap + 0x100);
    c->x[0] = virt; c->x[1] = 1; c->x[2] = req;
    CHECK_EQ(nvnh_nvnMemoryPoolMapVirtual(c, t_mem()), 0);
    CHECK_EQ(c->x[0], 1);
    CHECK(glyphs_seen(&p));
    CHECK(holds(p.at, SPAN, 91));
    rl_nvn_set_layout(NULL);
}

TEST(nvn_a_cpu_write_after_the_last_draw_of_an_alias_keeps_the_cpu_bytes)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    memset(t_mem() + p.at, 0, SPAN);
    CHECK(cpu_fill(p.at, SPAN, 0x11));
    /* the render target takes the bytes, the GPU draws it (its image keeps them: the guest's stay as they were) */
    vimg *rt = nvn_vk_image(&p.r, p.rt);
    CHECK(rt != NULL);
    if (!rt)
        return;
    nvn_vk_written(rt);
    CHECK(nvn_vk_flush(&p.r));
    CHECK(made_over(&p));
    /* the game is done with the target and fills a glyph cache in its memory */
    CHECK(cpu_fill(p.at, SPAN, 0x5a));
    CHECK(glyphs_seen(&p));
    CHECK(holds(p.at, SPAN, 0x5a));
}

TEST(nvn_a_draw_into_an_alias_after_a_cpu_write_still_reaches_the_other_image)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    memset(t_mem() + p.at, 0, SPAN);
    CHECK(cpu_fill(p.at, SPAN, 0x11));
    vimg *rt = nvn_vk_image(&p.r, p.rt);
    CHECK(rt != NULL);
    if (!rt)
        return;
    CHECK(nvn_vk_flush(&p.r));
    /* the CPU writes first, then the GPU draws the target (its image holds the first pattern, as a draw would) */
    CHECK(cpu_fill(p.at, SPAN, 0x5a));
    nvn_vk_written(rt);
    CHECK(made_over(&p));
    CHECK(glyphs_seen(&p));
    CHECK(holds(p.at, SPAN, 0x11));
}

TEST(nvn_a_read_of_another_part_of_a_reused_render_target_keeps_the_cpu_bytes)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    memset(t_mem() + p.at, 0, SPAN);
    CHECK(cpu_fill(p.at, SPAN, 0x11));
    vimg *rt = nvn_vk_image(&p.r, p.rt);
    CHECK(rt != NULL);
    if (!rt)
        return;
    nvn_vk_written(rt);
    CHECK(nvn_vk_flush(&p.r));
    CHECK(made_over(&p));
    /* the CPU fills the first half only; a texture over the second half is read next */
    CHECK(cpu_fill(p.at, SPAN / 2, 0x5a));
    vimg *high = nvn_vk_image(&p.r, p.high);
    CHECK(high != NULL);
    CHECK(nvn_vk_flush(&p.r));
    CHECK(holds(p.at, SPAN / 2, 0x5a));
}

TEST(nvn_a_render_target_nothing_is_made_over_is_not_watched)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    vimg *rt = nvn_vk_image(&p.r, p.rt);
    CHECK(rt != NULL);
    if (!rt)
        return;
    nvn_vk_written(rt);
    nvn_vk_written(rt);
    CHECK(nvn_vk_flush(&p.r));
    CHECK(!rt->alias_armed);
    CHECK(!rt->watch.exact);
    CHECK(made_over(&p));
    CHECK(rt->alias_armed);
    CHECK(rt->watch.on && rt->watch.exact);
}

TEST(nvn_a_buffer_the_cpu_fills_over_a_drawn_target_keeps_the_cpu_bytes_when_read)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    memset(t_mem() + p.at, 0, SPAN);
    CHECK(cpu_fill(p.at, SPAN, 0x11));
    vimg *rt = nvn_vk_image(&p.r, p.rt);
    CHECK(rt != NULL);
    if (!rt)
        return;
    nvn_vk_written(rt);
    CHECK(nvn_vk_flush(&p.r));
    /* nvnBufferInitialize over the target's memory, then the CPU fills the buffer and a draw reads it */
    nvn_vk_arm_aliases(p.at, SPAN);
    CHECK(cpu_fill(p.at, SPAN, 0x5a));
    CHECK_EQ(nvn_vk_reading_buffer(&p.r, p.at, SPAN), RL_OK);
    CHECK(nvn_vk_flush(&p.r));
    CHECK(holds(p.at, SPAN, 0x5a));
}

TEST(nvn_a_target_drawn_over_a_cpu_texture_made_before_it_keeps_the_cpu_bytes)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    memset(t_mem() + p.at, 0, SPAN);
    CHECK(cpu_fill(p.at, SPAN, 0x11));
    /* the glyph texture exists and was sampled before the game drew a target in its memory */
    CHECK(made_over(&p));
    CHECK(nvn_vk_image(&p.r, p.glyphs) != NULL);
    vimg *rt = nvn_vk_image(&p.r, p.rt);
    CHECK(rt != NULL);
    if (!rt)
        return;
    nvn_vk_written(rt);
    CHECK(nvn_vk_flush(&p.r));
    CHECK(rt->alias_armed);
    CHECK(cpu_fill(p.at, SPAN, 0x5a));
    CHECK(glyphs_seen(&p));
    CHECK(holds(p.at, SPAN, 0x5a));
}

TEST(nvn_a_cpu_write_after_a_second_draw_over_pages_the_cpu_wrote_before_keeps_the_cpu_bytes)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    memset(t_mem() + p.at, 0, SPAN);
    CHECK(cpu_fill(p.at, SPAN, 0x11));
    vimg *rt = nvn_vk_image(&p.r, p.rt);
    CHECK(rt != NULL);
    if (!rt)
        return;
    nvn_vk_written(rt);
    CHECK(nvn_vk_flush(&p.r));
    CHECK(made_over(&p));
    /* the CPU writes (its pages open), the GPU draws the target again, the CPU writes the same pages again */
    CHECK(cpu_fill(p.at, SPAN, 0x33));
    nvn_vk_written(rt);
    CHECK(nvn_vk_flush(&p.r));
    CHECK(cpu_fill(p.at, SPAN, 0x5a));
    CHECK(glyphs_seen(&p));
    CHECK(holds(p.at, SPAN, 0x5a));
}

TEST(nvn_a_target_left_idle_for_some_presents_is_watched_until_its_next_draw)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    memset(t_mem() + p.at, 0, SPAN);
    CHECK(cpu_fill(p.at, SPAN, 0x11));
    vimg *rt = nvn_vk_image(&p.r, p.rt);
    CHECK(rt != NULL);
    if (!rt)
        return;
    nvn_vk_written(rt);
    CHECK(nvn_vk_flush(&p.r));
    /* drawn now and then (a history buffer): not watched while presents with draws of it come often */
    for (int k = 0; k < 4; k++) {
        g.presents++;
        nvn_vk_arm_idle();
    }
    CHECK(!rt->alias_armed);
    /* idle for a while: watched; the game fills a buffer in its memory, a draw reads the buffer */
    for (int k = 0; k < 8; k++) {
        g.presents++;
        nvn_vk_arm_idle();
    }
    CHECK(rt->alias_armed);
    CHECK(cpu_fill(p.at, SPAN, 0x5a));
    CHECK_EQ(nvn_vk_reading_buffer(&p.r, p.at, SPAN), RL_OK);
    CHECK(nvn_vk_flush(&p.r));
    CHECK(holds(p.at, SPAN, 0x5a));
    /* drawn again: live, no watch */
    nvn_vk_written(rt);
    CHECK(!rt->alias_armed);
    CHECK(nvn_vk_flush(&p.r));
}

/**
 * @brief A present's worth of work: binds of both targets when drawn is set, a present, a buffer read over them, a
 * bind of the first, syncs of two textures over them (the sync a draw sampling them makes). Returns the protection
 * calls the CPU-supersede rule asked for in it (the mirror's page tracking and texture upload watches are not its).
 */
static uint64_t a_present(pair *p, vimg *rt, vimg *other, bool drawn, uint64_t *cpu_wbs)
{
    uint64_t before = nvn_vk_supersede_prot(), wbs = nvn_vk_supersede_cpu_wbs();
    /* the layer runs this under the NVN lock, marked as its own writes (a mirror readback, a CPU copy) */
    bool was = nvn_watch_internal(true);
    for (int k = 0; drawn && k < 3; k++) {
        nvn_vk_written(rt);
        nvn_vk_written(other);
    }
    g.presents++;
    nvn_vk_arm_idle();
    (void)nvn_vk_reading_buffer(&p->r, p->at, SPAN);
    if (drawn)
        nvn_vk_written(rt);
    (void)nvn_vk_image(&p->r, p->low);
    (void)nvn_vk_image(&p->r, p->high);
    (void)nvn_vk_flush(&p->r);
    nvn_watch_internal(was);
    *cpu_wbs = nvn_vk_supersede_cpu_wbs() - wbs;
    return nvn_vk_supersede_prot() - before;
}

/**
 * @brief The rule's protection calls in a present of each kind, with write-backs forced on the GPU (gpu 1: where the
 * device can move them) or on the CPU (gpu 0): none armed and drawn, armed and drawn, armed and idle; and the armed
 * write-backs that copied on the CPU in each.
 */
static void present_costs(rl_ctx *c, int gpu, uint64_t out[3], uint64_t wbs[3])
{
    static pair p;
    uint64_t w;
    out[0] = out[1] = out[2] = ~0ull;
    nvn_vk_gpu_moves_force(gpu);
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    memset(t_mem() + p.at, 0, SPAN);
    /* RGBA8 everywhere, so every write-back can move on the GPU, as a game's targets do */
    p.dglyphs.format = 37;
    p.dglyphs.width = 32;
    p.dlow = p.dglyphs;
    p.dlow.height = 64;
    p.dhigh = p.dlow;
    p.dhigh.offset = SPAN / 2;
    CHECK(nvn_tex_layout(&p.dglyphs) && nvn_tex_layout(&p.dlow) && nvn_tex_layout(&p.dhigh));
    CHECK_EQ(p.dglyphs.size, SPAN);
    /* two targets over the same bytes (the second made after the first is drawn, so neither is armed by the other)
     * and two textures over halves of them, recorded before the GPU draws */
    CHECK(nvn_texture_record(p.glyphs, &p.dglyphs, NULL) && nvn_texture_record(p.low, &p.dlow, NULL) &&
          nvn_texture_record(p.high, &p.dhigh, NULL));
    vimg *rt = nvn_vk_image(&p.r, p.rt);
    CHECK(rt != NULL);
    if (!rt)
        return;
    nvn_vk_written(rt);
    vimg *other = nvn_vk_image(&p.r, p.glyphs);
    CHECK(other != NULL);
    if (!other)
        return;
    nvn_vk_written(other);
    CHECK(nvn_vk_flush(&p.r));
    /* made after both targets' first draws (so they arm neither); their own first fill is outside the measured
     * presents */
    (void)nvn_vk_image(&p.r, p.low);
    (void)nvn_vk_image(&p.r, p.high);
    CHECK(nvn_vk_flush(&p.r));
    (void)a_present(&p, rt, other, true, &w);
    CHECK(!rt->alias_armed && !other->alias_armed);
    out[0] = a_present(&p, rt, other, true, &wbs[0]);
    /* armed, drawn every present, never written by the CPU */
    nvn_vk_arm_aliases(p.at, SPAN);
    CHECK(rt->alias_armed && other->alias_armed);
    CHECK(nvn_vk_flush(&p.r));
    (void)a_present(&p, rt, other, true, &w);
    out[1] = a_present(&p, rt, other, true, &wbs[1]);
    /* whichever way the write-backs went (a GPU move, a mirror readback, a CPU copy), the watch is whole: a CPU
     * write into either target is seen */
    uint64_t since = nvn_watch_now();
    CHECK(!t_write(p.at + 8, 0x77).faulted);
    CHECK(!t_write(p.at + SPAN - 8, 0x77).faulted);
    /* the query counts only whole host pages: each half when a host page is at most half the span, else the span */
    if (hos.vm.host_page <= SPAN / 2) {
        CHECK(nvn_watch_cpu_after(p.at, SPAN / 2, since));
        CHECK(nvn_watch_cpu_after(p.at + SPAN / 2, SPAN / 2, since));
    } else {
        CHECK(nvn_watch_cpu_after(p.at, SPAN, since));
    }
    nvn_vk_written(rt);
    nvn_vk_written(other);
    CHECK(nvn_vk_flush(&p.r));
    /* armed and idle: nothing was drawn since the last write-back, so nothing is written back */
    (void)a_present(&p, rt, other, false, &w);
    out[2] = a_present(&p, rt, other, false, &wbs[2]);
    nvn_vk_gpu_moves_force(-1);
}

TEST(nvn_superseded_write_backs_make_no_protection_calls_with_nothing_to_do)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    uint64_t gpu[3], cpu[3], gw[3], cw[3];
    present_costs(c, 1, gpu, gw);
    present_costs(c, 0, cpu, cw);
    t_note("  rule protection calls a present: gpu moves %llu %llu %llu, cpu copies %llu %llu %llu\n",
           (unsigned long long)gpu[0], (unsigned long long)gpu[1], (unsigned long long)gpu[2],
           (unsigned long long)cpu[0], (unsigned long long)cpu[1], (unsigned long long)cpu[2]);
    /* nothing armed, or armed and idle: no call on either path */
    CHECK_EQ(gpu[0], 0u);
    CHECK_EQ(cpu[0], 0u);
    CHECK_EQ(gpu[2], 0u);
    CHECK_EQ(cpu[2], 0u);
    /* armed and drawn: exactly an open and a re-arm per write-back that copied on the CPU (the CPU path's open item),
     * none per one moved on the GPU; forcing the CPU path copies at least one */
    CHECK(cw[1] >= 1);
    CHECK_EQ(cpu[1], 2 * cw[1]);
    CHECK_EQ(gpu[1], 2 * gw[1]);
    /* a device that can move these targets on the GPU moves them: no call at all */
    if (!gw[1])
        CHECK_EQ(gpu[1], 0u);
}

/** @brief A host thread of relift writing guest memory for the game (as a service reply or a file read does). */
static void *host_writer(void *arg)
{
    uint64_t at = *(const uint64_t *)arg;
    for (uint64_t i = 0; i < 16; i++)
        if (t_write(at + i, 0x5a).faulted)
            return arg;
    return NULL;
}

TEST(nvn_a_relift_host_thread_write_supersedes_an_armed_image_on_a_cpu_device)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    memset(t_mem() + p.at, 0, SPAN);
    vimg *rt = nvn_vk_image(&p.r, p.rt);
    CHECK(rt != NULL);
    if (!rt)
        return;
    nvn_vk_written(rt);
    CHECK(nvn_vk_flush(&p.r));
    nvn_vk_arm_aliases(p.at, SPAN);
    CHECK(rt->alias_armed);
    /* on a device that runs on the host CPU, a host thread that is not a guest thread writes the image's memory */
    nvn_watch_device_runs_on_cpu(true);
    uint64_t since = nvn_watch_now(), at = p.at + SPAN / 2;
    pthread_t th;
    void *res = (void *)1;
    CHECK(pthread_create(&th, NULL, host_writer, &at) == 0);
    CHECK(pthread_join(th, &res) == 0);
    CHECK(res == NULL);
    nvn_watch_device_runs_on_cpu(nvn_vk_device_on_cpu());
    /* relift's own code wrote it, so it is the CPU's write: the image's bytes are not written back over it */
    CHECK(nvn_watch_cpu_after(p.at, SPAN, since));
    CHECK(made_over(&p));
    CHECK(glyphs_seen(&p));
    CHECK_EQ(t_mem()[at], 0x5a);
}

/**
 * @brief One run of the superseded case: a texture over the span drawn by the GPU, then a render target over the same
 * span drawn after it; with retire, the texture's host image is retired (and freed after its batch) before the
 * texture is read again. Writes what the read gives into out (SPAN bytes) and how many images were retired.
 */
static bool superseded_read(rl_ctx *c, bool retire, uint8_t *out, uint32_t *retired)
{
    static pair p;
    *retired = 0;
    if (!pair_make(&p, c, t_heap(c, 0x200000)))
        return false;
    memset(t_mem() + p.at, 0, SPAN);
    if (!cpu_fill(p.at, SPAN, 0x11) || !nvn_texture_record(p.glyphs, &p.dglyphs, NULL))
        return false;
    vimg *old = nvn_vk_image(&p.r, p.glyphs);
    if (!old)
        return false;
    nvn_vk_written(old);
    if (!nvn_vk_flush(&p.r))
        return false;
    g.presents++;
    if (!cpu_fill(p.at, SPAN, 0x5a))
        return false;
    vimg *rt = nvn_vk_image(&p.r, p.rt);
    if (!rt)
        return false;
    nvn_vk_written(rt);
    if (!nvn_vk_flush(&p.r))
        return false;
    g.presents += 200;
    if (retire) {
        *retired = retire_keeping_none(&p.r, 100);
        if (!nvn_vk_flush(&p.r))
            return false;
        nvn_vk_retire_images();
    }
    if (!glyphs_seen(&p))
        return false;
    memcpy(out, t_mem() + p.at, SPAN);
    return true;
}

TEST(nvn_a_texture_read_after_its_superseded_image_went_gets_what_the_alias_model_gave_before)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static uint8_t kept[SPAN], freed[SPAN];
    uint32_t none = 0, gone = 0;
    CHECK(superseded_read(c, false, kept, &none));
    CHECK(superseded_read(c, true, freed, &gone));
    t_note("    superseded texture: %u image(s) retired, bytes read %s\n", gone,
           memcmp(kept, freed, SPAN) ? "DIFFER" : "the same as with the image kept");
    CHECK(gone >= 1u);
    CHECK(!memcmp(kept, freed, SPAN));
}

TEST(nvn_a_superseded_read_with_alias_lists_kept_gets_the_same_bytes)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    static uint8_t kept[SPAN], freed[SPAN];
    uint32_t none = 0, gone = 0;
    nvn_vk_alias_keep_force(1);
    CHECK(superseded_read(c, false, kept, &none));
    CHECK(superseded_read(c, true, freed, &gone));
    CHECK(nvn_vk_alias_lists_check() == 0u);
    nvn_vk_alias_keep_force(-1);
    CHECK(gone >= 1u);
    CHECK(!memcmp(kept, freed, SPAN));
}

/**
 * @brief RELIFT_NVN_ALIAS_KEEP: a supersede takes the retired image out of the alias lists that held it and lists
 * nothing again; a write into an alias between two binds still reaches the second bind, and an image made over the
 * storage after the supersede joins the current lists at once.
 */
TEST(nvn_alias_lists_stay_current_through_a_supersede)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    nvn_vk_alias_keep_force(1);
    static pair p;
    CHECK(pair_make(&p, c, t_heap(c, 0x200000)));
    memset(t_mem() + p.at, 0, SPAN);
    CHECK(cpu_fill(p.at, SPAN, 0x11));
    CHECK(nvn_texture_record(p.glyphs, &p.dglyphs, NULL) && nvn_texture_record(p.low, &p.dlow, NULL));
    vimg *old = nvn_vk_image(&p.r, p.glyphs);
    CHECK(old != NULL);
    if (!old)
        goto out;
    nvn_vk_written(old);
    CHECK(nvn_vk_flush(&p.r));
    g.presents++;
    vimg *rt = nvn_vk_image(&p.r, p.rt);
    CHECK(rt != NULL);
    if (!rt)
        goto out;
    nvn_vk_written(rt);
    CHECK(nvn_vk_flush(&p.r));
    vimg *lo = nvn_vk_image(&p.r, p.low);
    CHECK(lo != NULL);
    if (!lo)
        goto out;
    g.presents += 200;
    /* the target and the texture are in use; the first image over the bytes is idle and covered by the target */
    CHECK(nvn_vk_image(&p.r, p.rt) == rt && nvn_vk_image(&p.r, p.low) == lo);
    uint64_t lists0, steps0;
    nvn_vk_alias_counts(&lists0, &steps0);
    CHECK(retire_keeping_none(&p.r, 100) == 1u);
    CHECK(nvn_vk_flush(&p.r));
    CHECK(nvn_vk_alias_lists_check() == 0u);
    CHECK(lo->naliases == 1u && lo->aliases[0] == rt);
    /* the GPU writes the target between two binds of the texture: the second bind takes it, with no list made again */
    nvn_vk_written(rt);
    CHECK(nvn_vk_image(&p.r, p.low) == lo);
    uint64_t lists1, steps1;
    nvn_vk_alias_counts(&lists1, &steps1);
    t_note("    after the supersede: %llu alias lists made, %llu sync steps\n", (unsigned long long)(lists1 - lists0),
           (unsigned long long)(steps1 - steps0));
    CHECK(lists1 == lists0);
    CHECK(steps1 > steps0);
    /* a new image over the bytes, made mid-frame: the texture's current list has it, and its write reaches the texture */
    vimg *again = nvn_vk_image(&p.r, p.glyphs);
    CHECK(again != NULL);
    if (!again)
        goto out;
    CHECK(nvn_vk_alias_lists_check() == 0u);
    CHECK(lo->naliases == 2u && lo->aliases[1] == again);
    nvn_vk_written(again);
    CHECK(nvn_vk_image(&p.r, p.low) == lo);
    uint64_t lists2, steps2;
    nvn_vk_alias_counts(&lists2, &steps2);
    CHECK(lists2 == lists1 + 1u); /* the new image's own list only */
    CHECK(steps2 > steps1);
    CHECK(nvn_vk_flush(&p.r));
out:
    nvn_vk_alias_keep_force(-1);
}
