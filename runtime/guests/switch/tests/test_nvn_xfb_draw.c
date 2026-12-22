/**
 * @file test_nvn_xfb_draw.c
 * @brief Execute capturing draws through replay, including shader lookup, staging and submission.
 */
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "nvn_index_test.h"
#include "tc.h"
#include "xfb_shaders.h"

#include <relift/settings.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static bool table_file(const char *path, const void *data, size_t size)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return false;
    bool ok = fwrite(data, 1, size, f) == size;
    return fclose(f) == 0 && ok;
}

static bool install_shaders(void)
{
    char dir[PATH_MAX], v[PATH_MAX + 16], i[PATH_MAX + 16];
    if (!t_mkdtemp(dir, sizeof dir, "xfb-XXXXXX"))
        return false;
    int nv = snprintf(v, sizeof v, "%s/table.rlspv", dir);
    int ni = snprintf(i, sizeof i, "%s/table.rlspi", dir);
    if (nv < 0 || (size_t)nv >= sizeof v || ni < 0 || (size_t)ni >= sizeof i) {
        rmdir(dir);
        return false;
    }
    bool ok = table_file(v, xfb_spv, sizeof xfb_spv) && table_file(i, xfb_spi, sizeof xfb_spi) &&
              nvn_shader_added_read(dir) > 0;
    ok = remove(v) == 0 && ok;
    ok = remove(i) == 0 && ok;
    return rmdir(dir) == 0 && ok;
}

typedef struct {
    nvn_gfx st;
    replay r;
    uint64_t gpu, at, pool;
} capture;

static void setup_memory(capture *f, const char *mode)
{
    rl_ctx *c = t_boot(NULL);
    if (mode)
        CHECK_EQ(rl_settings_set("nvn.memory", mode), RL_SETTING_OK);
    if (!T_NEED_NVN_READY() || !T_NEED_FEATURE("geometry shaders", g.geometry_shader))
        return;
    if (mode && !strcmp(mode, "import") && !T_NEED_FEATURE("host memory import", g.host_import))
        return;
    CHECK(install_shaders());
    uint64_t heap = t_heap(c, 0x200000), hp = hos.vm.host_page, tex = heap + 0x800;
    f->pool = heap + 0x100;
    uint64_t start = (heap + 0x20000 + hp - 1) / hp * hp;
    CHECK(nvn_pool_make(f->pool, start, 0x20000, 0));
    f->at = start + 0x10000;
    f->gpu = nvn_pool_gpu(f->pool) + 0x10000;
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 64, .swizzle = { 2, 3, 4, 5 }, .pool = f->pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    nvn_gfx_init(&f->st);
    f->r = (replay){ .c = c, .mem = t_mem(), .st = &f->st };
    vimg *v = nvn_vk_image(&f->r, tex);
    CHECK(v != NULL);
    f->st.ncolor = 1;
    f->st.color[0] = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
    f->st.rasterizer_discard = true;
    static const uint8_t branch[12] = { 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 3 };
    for (uint32_t tag = 1; tag <= 2; tag++) {
        uint64_t code = heap + 0x1000 * tag;
        memcpy(t_mem() + code, branch, sizeof branch);
        rl_st32(t_mem(), code + 12, tag);
        f->st.code[tag == 1 ? 0 : 2] = code;
    }
    memset(t_mem() + f->at, 0xee, 0x1000);
    nvn_lock();
    CHECK(nvn_vk_begin(&f->r));
    nvn_cmd bind = { .op = NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFER, .x = { 0, 0, f->gpu, 256 } };
    CHECK_EQ(nvn_draw_cmd(&f->r, &bind), RL_OK);
}

static void setup(capture *f) { setup_memory(f, NULL); }

static void finish(capture *f)
{
    CHECK(nvn_vk_flush(&f->r));
    nvn_unlock();
    if (f->st.xfb.scratch.buf)
        nvn_vk_staging_free(&f->st.xfb.scratch);
    nvn_vk_staging_free(&f->st.xfb.counters);
    f->r.c->x[0] = f->pool;
    nvnh_nvnMemoryPoolFinalize(f->r.c, t_mem());
}

static struct {
    PFN_vkCmdBeginRendering begin_rendering;
    PFN_vkCmdDraw draw;
    void (*draw_bytes)(VkCommandBuffer, uint32_t, uint32_t, VkBuffer, VkDeviceSize, uint32_t, uint32_t);
    uint64_t guest, gpu, offset, at_redirect, at_draw;
    VkBuffer buffer;
    unsigned normal, indirect, changed;
    uint32_t count, stride;
    bool redirect;
} count_probe;

static void count_probe_begin(VkCommandBuffer cb, const VkRenderingInfo *info)
{
    if (count_probe.redirect) {
        count_probe.redirect = false;
        count_probe.changed++;
        count_probe.at_redirect = nvn_vk_submitted();
        uint32_t stride = 12;
        PFN_vkCmdUpdateBuffer update = (PFN_vkCmdUpdateBuffer)g.fns.f[VKG_vkCmdUpdateBuffer];
        nvn_vk_barrier(cb);
        update(cb, count_probe.buffer, count_probe.offset, sizeof stride, &stride);
        nvn_vk_barrier(cb);
        nvn_vk_mark_write_range(count_probe.guest, sizeof stride);
        nvn_mirror_written_by(count_probe.gpu, sizeof stride, NVN_MW_XFB);
    }
    count_probe.begin_rendering(cb, info);
}

static void count_probe_draw(VkCommandBuffer cb, uint32_t n, uint32_t instances, uint32_t first, uint32_t instance)
{
    count_probe.normal++;
    count_probe.at_draw = nvn_vk_submitted();
    count_probe.count = n;
    count_probe.draw(cb, n, instances, first, instance);
}

static void count_probe_draw_bytes(VkCommandBuffer cb, uint32_t n, uint32_t first, VkBuffer buf, VkDeviceSize off,
                                   uint32_t bias, uint32_t stride)
{
    count_probe.indirect++;
    count_probe.stride = stride;
    count_probe.draw_bytes(cb, n, first, buf, off, bias, stride);
}

static void check_recorded_byte_count(const char *memory, bool redirect, bool full_ring)
{
    CHECK_EQ(setenv("RELIFT_NVN_RECORDER", "0", 1), 0);
    capture f = { 0 };
    setup_memory(&f, memory);
    if (!f.r.st)
        return;
    if (!T_NEED_FEATURE("transform feedback byte-count draw", g.draw_indirect_byte_count && g.xfb_draw_stride_limit >= 24) ||
        (full_ring && !T_NEED_FEATURE("pipeline statistics queries", g.query_ok))) {
        nvn_unlock();
        return;
    }
    f.st.code[2] = 0;
    f.st.xfb.stride0 = 24;
    f.st.viewports[0][2] = f.st.viewports[0][3] = 8;
    CHECK(nvn_vk_flush(&f.r));
    uint64_t ctrl = f.gpu + 0x404;
    const nvn_cmd cmds[] = {
        { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK, .x = { 0, ctrl } },
        { .op = NVN_CMD_END_TRANSFORM_FEEDBACK, .x = { 0, ctrl } },
        { .op = NVN_CMD_CLEAR_BUFFER, .x = { 0, ctrl + 4, 4, 96 } },
    };
    for (unsigned i = 0; i < sizeof cmds / sizeof *cmds; i++)
        CHECK_EQ(nvn_vk_cmd(&f.r, &cmds[i]), RL_OK);
    if (full_ring) {
        CHECK_EQ(nvn_counters_reset(&f.r, 2), RL_OK);
        VkRect2D area;
        CHECK(nvn_vk_begin_rendering(&f.r, &area));
        uint64_t submitted = nvn_vk_submitted();
        for (uint32_t i = 0; i < 1024; i++) {
            CHECK_EQ(nvn_counters_begin(&f.st, false, false), i);
            nvn_counters_close_query();
        }
        CHECK_EQ(nvn_vk_submitted(), submitted);
        VkBuffer pending;
        VkDeviceSize offset;
        uint32_t stride;
        CHECK(nvn_vk_xfb_count(&f.st, ctrl, &pending, &offset, &stride));
        CHECK_EQ(stride, 24u);
    }
    count_probe.guest = nvn_gpu_guest(ctrl);
    count_probe.gpu = ctrl;
    CHECK_EQ(count_probe.guest, f.at + 0x404);
    void *buffer;
    CHECK(nvn_guest_buffer(count_probe.guest, 4, &buffer, &count_probe.offset));
    count_probe.buffer = (VkBuffer)buffer;
    count_probe.redirect = redirect;
    count_probe.begin_rendering = (PFN_vkCmdBeginRendering)g.fns.f[VKG_vkCmdBeginRendering];
    count_probe.draw = (PFN_vkCmdDraw)g.fns.f[VKG_vkCmdDraw];
    count_probe.draw_bytes = g.draw_indirect_byte_count;
    g.fns.f[VKG_vkCmdBeginRendering] = (PFN_vkVoidFunction)count_probe_begin;
    g.fns.f[VKG_vkCmdDraw] = (PFN_vkVoidFunction)count_probe_draw;
    g.draw_indirect_byte_count = count_probe_draw_bytes;
    uint64_t submit = nvn_vk_submitted();
    const nvn_cmd draw = { .op = NVN_CMD_DRAW_TRANSFORM_FEEDBACK, .x = { 0, 4, ctrl } };
    CHECK_EQ(nvn_vk_cmd(&f.r, &draw), RL_OK);
    g.fns.f[VKG_vkCmdBeginRendering] = (PFN_vkVoidFunction)count_probe.begin_rendering;
    g.fns.f[VKG_vkCmdDraw] = (PFN_vkVoidFunction)count_probe.draw;
    g.draw_indirect_byte_count = count_probe.draw_bytes;
    CHECK_EQ(count_probe.changed, (unsigned)redirect);
    CHECK_EQ(count_probe.indirect, !redirect);
    CHECK_EQ(count_probe.normal, (unsigned)redirect);
    if (redirect) {
        CHECK_EQ(count_probe.count, 8u);
        CHECK(nvn_vk_submitted() > submit);
        if (full_ring) {
            CHECK_EQ(count_probe.at_redirect, submit + 1);
            CHECK(count_probe.at_draw > count_probe.at_redirect);
        }
    } else {
        CHECK_EQ(count_probe.stride, 24u);
        CHECK_EQ(nvn_vk_submitted(), submit);
    }
    finish(&f);
    CHECK_EQ(rl_ld32(t_mem(), f.at + 0x404), redirect ? 12 : 24);
    CHECK_EQ(rl_ld32(t_mem(), f.at + 0x408), 96u);
}

TEST(nvn_xfb_byte_count_rechecks_stride_after_staging)
{
    check_recorded_byte_count("mirror", true, false);
}

TEST(nvn_xfb_full_query_ring_retires_before_restaging_the_current_count)
{
    check_recorded_byte_count("mirror", true, true);
}

TEST(nvn_xfb_byte_count_keeps_valid_direct_count_on_device)
{
    check_recorded_byte_count("auto", false, false);
}

TEST(nvn_xfb_byte_count_keeps_valid_mirror_count_on_device)
{
    check_recorded_byte_count("mirror", false, false);
}

static struct {
    PFN_vkCmdDrawIndirectCount draw;
    VkBuffer args, count;
    VkDeviceSize args_off, count_off;
    uint32_t max, stride, calls;
} gpu_draw_probe;

static void gpu_draw_count(VkCommandBuffer cb, VkBuffer args, VkDeviceSize args_off, VkBuffer count,
                           VkDeviceSize count_off, uint32_t max, uint32_t stride)
{
    gpu_draw_probe.args = args;
    gpu_draw_probe.count = count;
    gpu_draw_probe.args_off = args_off;
    gpu_draw_probe.count_off = count_off;
    gpu_draw_probe.max = max;
    gpu_draw_probe.stride = stride;
    gpu_draw_probe.calls++;
    gpu_draw_probe.draw(cb, args, args_off, count, count_off, max, stride);
}

static void gpu_draw_records(bool indexed, uint32_t bias)
{
    capture f = { 0 };
    setup(&f);
    if (!f.r.st)
        return;
    f.st.code[2] = 0;
    f.st.viewports[0][2] = f.st.viewports[0][3] = 8;
    uint64_t args = f.gpu + 0x600 + bias, count = f.gpu + 0x700, indices = f.gpu + 0x800;
    const uint32_t words[] = { 3, 1, 1, indexed ? 0 : 2, 2 };
    for (uint32_t i = 0; i < (indexed ? 5u : 4u); i++) {
        nvn_cmd clear = { .op = NVN_CMD_CLEAR_BUFFER, .x = { 0, args + i * 4, 4, words[i] } };
        if (bias)
            rl_st32(t_mem(), nvn_gpu_guest(args + i * 4), words[i]);
        else
            CHECK_EQ(nvn_vk_cmd(&f.r, &clear), RL_OK);
    }
    const nvn_cmd parameter = { .op = NVN_CMD_CLEAR_BUFFER, .x = { 0, count, 4, 1 } };
    CHECK_EQ(nvn_vk_cmd(&f.r, &parameter), RL_OK);
    if (indexed) {
        rl_st32(t_mem(), nvn_gpu_guest(indices), 0x00010000);
        rl_st32(t_mem(), nvn_gpu_guest(indices) + 4, 0x00030002);
    }
    nvn_cmd draw = indexed
        ? (nvn_cmd){ .op = NVN_CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT,
                     .x = { 0, NVN_DRAW_TRIANGLES, 1, indices, args, count, 2, 32 } }
        : (nvn_cmd){ .op = NVN_CMD_MULTI_DRAW_ARRAYS_INDIRECT_COUNT,
                     .x = { 0, NVN_DRAW_TRIANGLES, args, count, 2, 32 } };
    void *args_buffer = NULL, *count_buffer = NULL;
    uint64_t args_offset = 0, count_offset = 0;
    CHECK(nvn_guest_buffer(nvn_gpu_guest(args), indexed ? 20 : 16, &args_buffer, &args_offset));
    CHECK(nvn_guest_buffer(nvn_gpu_guest(count), 4, &count_buffer, &count_offset));
    uint32_t fn = indexed ? VKG_vkCmdDrawIndexedIndirectCount : VKG_vkCmdDrawIndirectCount;
    gpu_draw_probe.draw = (PFN_vkCmdDrawIndirectCount)g.fns.f[fn];
    bool gpu = !bias && g.draw_indirect_count && g.multi_draw_indirect && g.indirect_first_instance && gpu_draw_probe.draw;
    if (gpu)
        g.fns.f[fn] = (PFN_vkVoidFunction)gpu_draw_count;
    uint64_t before = nvn_vk_submitted(), settled[3], after[3];
    nvn_draw_indirect_counts(settled);
    CHECK_EQ(nvn_vk_cmd(&f.r, &draw), RL_OK);
    nvn_draw_indirect_counts(after);
    if (!gpu) {
        CHECK(nvn_vk_submitted() > before);
        CHECK(after[0] > settled[0]);
    } else {
        CHECK_EQ(nvn_vk_submitted(), before);
        for (uint32_t i = 0; i < 3; i++)
            CHECK_EQ(after[i], settled[i]);
    }
    finish(&f);
    if (gpu) {
        g.fns.f[fn] = (PFN_vkVoidFunction)gpu_draw_probe.draw;
        CHECK_EQ(gpu_draw_probe.calls, 1u);
        CHECK(gpu_draw_probe.args == args_buffer && gpu_draw_probe.count == count_buffer);
        CHECK_EQ(gpu_draw_probe.args_off, args_offset);
        CHECK_EQ(gpu_draw_probe.count_off, count_offset);
        CHECK_EQ(gpu_draw_probe.max, 2u);
        CHECK_EQ(gpu_draw_probe.stride, 32u);
    }
}

TEST(nvn_arrays_indirect_count_consumes_gpu_produced_records) { gpu_draw_records(false, 0); }
TEST(nvn_elements_indirect_count_consumes_gpu_produced_records) { gpu_draw_records(true, 0); }
TEST(nvn_unaligned_indirect_records_still_use_cpu_replay) { gpu_draw_records(false, 1); }

typedef struct {
    VkDescriptorPool pool;
    VkDescriptorSet set;
    uint64_t last_use;
    bool live;
} draw_set;

static draw_set sets[128];
static uint32_t nsets, bound, retired;
static bool overflow, early_reset;
static PFN_vkAllocateDescriptorSets allocate_sets;
static PFN_vkCmdBindDescriptorSets bind_sets;
static PFN_vkResetDescriptorPool reset_pool;

static VkResult watch_allocate(VkDevice dev, const VkDescriptorSetAllocateInfo *info,
                               VkDescriptorSet *out)
{
    VkResult rc = allocate_sets(dev, info, out);
    if (rc == VK_SUCCESS)
        for (uint32_t i = 0; i < info->descriptorSetCount; i++) {
            if (nsets == sizeof sets / sizeof sets[0]) {
                overflow = true;
                break;
            }
            sets[nsets++] = (draw_set){ .pool = info->descriptorPool, .set = out[i], .live = true };
        }
    return rc;
}

static void watch_bind(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout,
                       uint32_t first, uint32_t n, const VkDescriptorSet *handles,
                       uint32_t noff, const uint32_t *offsets)
{
    for (uint32_t i = 0; i < n; i++)
        for (uint32_t j = nsets; j > 0; j--)
            if (handles[i] == sets[j - 1].set) {
                CHECK(sets[j - 1].live); /* no bind of a set invalidated by the scratch flush */
                sets[j - 1].last_use = nvn_vk_submitted() + 1;
                bound++;
                break;
            }
    bind_sets(cb, bp, layout, first, n, handles, noff, offsets);
}

static VkResult watch_reset(VkDevice dev, VkDescriptorPool pool, VkDescriptorPoolResetFlags flags)
{
    for (uint32_t i = 0; i < nsets; i++)
        if (sets[i].live && sets[i].pool == pool) {
            if (sets[i].last_use) {
                early_reset |= sets[i].last_use > nvn_vk_finished();
                retired++;
            }
            sets[i].live = false;
        }
    return reset_pool(dev, pool, flags);
}

TEST(nvn_xfb_draw_expanded_modes_keep_stream_order_under_last_vertex_provoking)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    f.st.provoking_last = true;
    static const struct { uint32_t mode, want[8]; } cases[] = {
        { 2, { 0, 1, 1, 2, 2, 3, 3, 0 } }, { 7, { 0, 1, 1, 2, 0, 2, 2, 3 } },
        { 8, { 0, 1, 1, 3, 0, 3, 3, 2 } }, { 9, { 0, 1, 1, 2, 0, 2, 2, 3 } },
    };
    for (uint32_t i = 0; i < 4; i++) {
        nvn_cmd begin = { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK };
        nvn_cmd draw = { .op = NVN_CMD_DRAW_ARRAYS, .x = { 0, cases[i].mode, 0, i == 1 || i == 2 ? 5 : 4 } };
        nvn_cmd end = { .op = NVN_CMD_END_TRANSFORM_FEEDBACK };
        CHECK_EQ(nvn_draw_cmd(&f.r, &begin), RL_OK);
        CHECK_EQ(nvn_draw_cmd(&f.r, &draw), RL_OK);
        CHECK_EQ(nvn_draw_cmd(&f.r, &end), RL_OK);
        CHECK_EQ(rl_ld32(f.st.xfb.counters.map, 0), sizeof cases[i].want);
        for (uint32_t j = 0; j < 8; j++)
            CHECK_EQ(rl_ld32(t_mem(), f.at + 4 * j), cases[i].want[j]);
    }
    finish(&f);
}

/* Pause after two lines. Begin another capture to zero the live pointers, so ignoring the saved offset on
 * resume cannot pass. Then append two strips with room for one line and a single leftover vertex. */
static void resume_strips(capture *f, uint32_t tag, uint32_t offset)
{
    uint64_t out = f->gpu + offset, ctl = out + 64;
    rl_st32(t_mem(), f->st.code[2] + 12, tag);
    const nvn_cmd cmds[] = {
        { .op = NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFER, .x = { 0, 0, out, 28 } },
        { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK, .x = { 0, ctl } },
        { .op = NVN_CMD_DRAW_ARRAYS, .x = { 0, 4, 3, 3 } },
        { .op = NVN_CMD_PAUSE_TRANSFORM_FEEDBACK, .x = { 0, ctl } },
        { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK },
        { .op = NVN_CMD_END_TRANSFORM_FEEDBACK },
        { .op = NVN_CMD_RESUME_TRANSFORM_FEEDBACK, .x = { 0, ctl } },
        { .op = NVN_CMD_DRAW_ARRAYS_INSTANCED, .x = { 0, 4, 7, 3, 2, 2 } },
        { .op = NVN_CMD_END_TRANSFORM_FEEDBACK, .x = { 0, ctl + 32 } },
    };
    for (uint32_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
        CHECK_EQ(nvn_draw_cmd(&f->r, &cmds[i]), RL_OK);
    CHECK(nvn_vk_flush(&f->r));
}

TEST(nvn_xfb_resume_keeps_only_complete_lines_like_native_feedback)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    bool native = g.transform_feedback;
    if (native)
        resume_strips(&f, 4, 128);
    resume_strips(&f, 2, 0);
    finish(&f);
    const uint32_t want[] = { 3, 4, 4, 5, 207, 208, 0xeeeeeeee, 0xeeeeeeee };
    for (uint32_t i = 0; i <= (uint32_t)native; i++) {
        uint64_t at = f.at + 128 * ((uint32_t)native - i);
        CHECK_EQ(rl_ld32(t_mem(), at + 64), 4u);
        CHECK_EQ(rl_ld32(t_mem(), at + 68), 16u);
        CHECK_EQ(rl_ld32(t_mem(), at + 100), 24u);
        CHECK_EQ(memcmp(t_mem() + at, want, sizeof want), 0);
    }
    if (native)
        CHECK_EQ(memcmp(t_mem() + f.at, t_mem() + f.at + 128, 128), 0);
}

TEST(nvn_xfb_counter14_counts_written_lines_across_instances)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    if (!T_NEED_FEATURE("counter queries", g.query_ok)) {
        finish(&f);
        return;
    }
    for (uint32_t tag = 2; tag <= 3; tag++) {
        memset(t_mem() + f.at, 0xee, 64);
        rl_st32(t_mem(), f.st.code[2] + 12, tag);
        const nvn_cmd cmds[] = {
            { .op = NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFER, .x = { 0, 0, f.gpu, 52 } },
            { .op = NVN_CMD_RESET_COUNTER, .x = { 0, 14 } },
            { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK },
            { .op = NVN_CMD_DRAW_ARRAYS_INSTANCED, .x = { 0, 4, 7, 6, 2, 2 } },
            { .op = NVN_CMD_END_TRANSFORM_FEEDBACK },
            { .op = NVN_CMD_REPORT_COUNTER, .x = { 0, 14, f.gpu + 512 } },
        };
        for (uint32_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
            CHECK_EQ(nvn_draw_cmd(&f.r, &cmds[i]), RL_OK);
        CHECK(nvn_vk_flush(&f.r));
        /* Four lines from the first instance, two of the second instance's four fit. */
        CHECK_EQ(rl_ld64(t_mem(), f.at + 512), 6u);
        CHECK_EQ(rl_ld32(f.st.xfb.counters.map, 0), 48u);
        const uint32_t words[] = { 207, 208, 208, 209, 210, 211, 211, 212, 307, 308, 308, 309,
                                   0xeeeeeeee, 0xeeeeeeee };
        CHECK_EQ(memcmp(t_mem() + f.at, words, sizeof words), 0);
        rl_st64(t_mem(), f.at + 512, UINT64_MAX);
    }
    finish(&f);
}

TEST(nvn_xfb_restarted_quads_complete_each_instance_before_the_next)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    rl_st32(t_mem(), f.st.code[2] + 12, 3); /* Compute geometry consumes the original indices. */
    const uint8_t indices[] = { 0, 1, 2, 3, 6, 0x33, 10, 11, 12, 13 };
    memcpy(t_mem() + f.at + 512, indices, sizeof indices);
    const nvn_cmd cmds[] = {
        { .op = NVN_CMD_SET_PRIMITIVE_RESTART, .x = { 0, 1, 0x133 } },
        { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK },
        { .op = NVN_CMD_DRAW_ELEMENTS_INSTANCED, .x = { 0, 7, 0, sizeof indices, f.gpu + 512, 0, 2, 2 } },
        { .op = NVN_CMD_END_TRANSFORM_FEEDBACK, .x = { 0, f.gpu + 544 } },
    };
    for (uint32_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
        CHECK_EQ(nvn_draw_cmd(&f.r, &cmds[i]), RL_OK);
    finish(&f);
    CHECK_EQ(rl_ld32(t_mem(), f.at + 548), 128u);
    const uint32_t quad[] = { 0, 1, 1, 2, 0, 2, 2, 3 };
    for (uint32_t i = 0; i < 32; i++)
        CHECK_EQ(rl_ld32(t_mem(), f.at + 4 * i), 200 + 100 * (i / 16) + 10 * (i / 8 % 2) + quad[i % 8]);
}

static void expanded_integer_restart(uint32_t type)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    rl_st32(t_mem(), f.st.code[0] + 12, 5); /* Capture the bits of attribute zero. */
    /* Seed the decoded guest state: R32_UINT at offset zero, stream zero, per vertex. */
    f.st.attrib_state = f.st.stream_state = 1;
    f.st.gen_attribs[0] = f.st.gen_streams[0] = 1;
    f.st.dec.afmt[0] = (nvn_sdec){ .m.at = 1, .out = { 11, 0 } };
    f.st.dec.astream[0] = (nvn_sdec){ .m.at = 1 };
    f.st.dec.stride[0] = (nvn_sdec){ .m.at = 1, .ret = 4 };
    f.st.dec.div[0] = (nvn_sdec){ .m.at = 1 };
    f.st.vb[0].addr = f.gpu + 640;
    f.st.vb[0].size = 32;
    for (uint32_t i = 0; i < 8; i++)
        rl_st32(t_mem(), f.at + 640 + 4 * i, 0x41200000 + i);
    const uint32_t indices[] = { 0, 1, 2, 3, 0xfffffffe, 4, 5, 6, 7 };
    for (uint32_t i = 0; i < 9; i++)
        memcpy(t_mem() + f.at + 512 + (i << type), &indices[i], 1u << type);
    const nvn_cmd cmds[] = {
        { .op = NVN_CMD_SET_PRIMITIVE_RESTART, .x = { 0, 1, 0xfffffffe } },
        { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK },
        { .op = NVN_CMD_DRAW_ELEMENTS, .x = { 0, 7, type, 9, f.gpu + 512 } },
        { .op = NVN_CMD_END_TRANSFORM_FEEDBACK, .x = { 0, f.gpu + 576 } },
    };
    for (uint32_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
        CHECK_EQ(nvn_draw_cmd(&f.r, &cmds[i]), RL_OK);
    finish(&f);
    CHECK_EQ(rl_ld32(t_mem(), f.at + 580), 64u);
    const uint32_t quad[] = { 0, 1, 1, 2, 0, 2, 2, 3 };
    for (uint32_t i = 0; i < 16; i++)
        CHECK_EQ(rl_ld32(t_mem(), f.at + 4 * i), 0x41200000 + 4 * (i / 8) + quad[i % 8]);
}

TEST(nvn_xfb_expanded_quads_skip_large_restart_in_integer_stream) { expanded_integer_restart(2); }
TEST(nvn_xfb_expanded_quads_scan_halfword_indices_in_integer_stream) { expanded_integer_restart(1); }

static void instance_range(bool compute)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    if (compute)
        rl_st32(t_mem(), f.st.code[2] + 12, 3);
    nvn_cmd begin = { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK };
    CHECK_EQ(nvn_draw_cmd(&f.r, &begin), RL_OK);
    nvn_cmd draw = { .op = NVN_CMD_DRAW_ARRAYS_INSTANCED, .x = { 0, 4, 0, 3, UINT32_MAX - 1, 2 } };
    CHECK_EQ(nvn_draw_cmd(&f.r, &draw), RL_OK); /* Last instance is exactly UINT32_MAX. */
    draw.x[4] = UINT32_MAX;
    CHECK_EQ(nvn_draw_cmd(&f.r, &draw), RL_PENDING);
    CHECK_EQ(f.r.c->pend.kind, RL_PEND_EXIT_PROCESS);
    finish(&f);
}

TEST(nvn_xfb_instance_range_rejects_wrap_in_memory_capture) { instance_range(false); }
TEST(nvn_xfb_instance_range_rejects_wrap_in_compute_geometry) { instance_range(true); }

TEST(nvn_xfb_compute_restart_skips_empty_runs_and_emits_the_final_run_once)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    rl_st32(t_mem(), f.st.code[2] + 12, 3);
    const uint32_t indices[] = { 42, 42, 3, 4, 5 };
    memcpy(t_mem() + f.at + 512, indices, sizeof indices);
    const nvn_cmd cmds[] = {
        { .op = NVN_CMD_SET_PRIMITIVE_RESTART, .x = { 0, 1, 42 } },
        { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK },
        { .op = NVN_CMD_DRAW_ELEMENTS, .x = { 0, 4, 2, 5, f.gpu + 512 } },
        { .op = NVN_CMD_END_TRANSFORM_FEEDBACK, .x = { 0, f.gpu + 544 } },
    };
    for (uint32_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
        CHECK_EQ(nvn_draw_cmd(&f.r, &cmds[i]), RL_OK);
    finish(&f);
    CHECK_EQ(rl_ld32(t_mem(), f.at + 548), 16u);
    const uint32_t words[] = { 3, 4, 4, 5, 0xeeeeeeee };
    CHECK_EQ(memcmp(t_mem() + f.at, words, sizeof words), 0);
}

static void indirect_instance_range(bool compute, bool indexed)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    if (compute)
        rl_st32(t_mem(), f.st.code[2] + 12, 3);
    const uint16_t indices[] = { 0, 1, 2 };
    memcpy(t_mem() + f.at + 512, indices, sizeof indices);
    nvn_cmd begin = { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK };
    CHECK_EQ(nvn_draw_cmd(&f.r, &begin), RL_OK);
    nvn_cmd draw = indexed ? (nvn_cmd){ .op = NVN_CMD_DRAW_ELEMENTS_INDIRECT, .x = { 0, 4, 1, f.gpu + 512, f.gpu + 544 } }
                           : (nvn_cmd){ .op = NVN_CMD_DRAW_ARRAYS_INDIRECT, .x = { 0, 4, f.gpu + 544 } };
    /* baseInstance follows first in arrays and baseVertex in elements. Use separate records: the first
     * may still be in flight when replay reads the second. */
    uint32_t record[] = { 3, 2, 0, 0, 0 };
    record[indexed ? 4 : 3] = UINT32_MAX - 1;
    memcpy(t_mem() + f.at + 544, record, indexed ? 20 : 16);
    record[indexed ? 4 : 3] = UINT32_MAX;
    memcpy(t_mem() + f.at + 576, record, indexed ? 20 : 16);
    CHECK_EQ(nvn_draw_cmd(&f.r, &draw), RL_OK);
    CHECK_EQ(f.st.inst_base, UINT32_MAX - 1);
    CHECK_EQ(f.st.inst_count, 2u);
    draw.x[indexed ? 4 : 2] += 32;
    CHECK_EQ(nvn_draw_cmd(&f.r, &draw), RL_PENDING);
    CHECK_EQ(f.r.c->pend.kind, RL_PEND_EXIT_PROCESS);
    finish(&f);
}

TEST(nvn_xfb_indirect_arrays_instance_wrap_in_memory_capture) { indirect_instance_range(false, false); }
TEST(nvn_xfb_indirect_elements_instance_wrap_in_memory_capture) { indirect_instance_range(false, true); }
TEST(nvn_xfb_indirect_arrays_instance_wrap_in_compute_geometry) { indirect_instance_range(true, false); }
TEST(nvn_xfb_indirect_elements_instance_wrap_in_compute_geometry) { indirect_instance_range(true, true); }

/* The heap continues past this pool. Reading just one element too far would still see valid host
 * memory, but it is not part of the index buffer. */
static void index_bounds(bool compute, bool expand)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    if (compute)
        rl_st32(t_mem(), f.st.code[2] + 12, 3);
    const uint16_t indices[] = { 0, 1, 2, 3, 4 };
    uint32_t count = expand ? 4 : 3;
    uint64_t offset = 0x10000 - 2 * count;
    memcpy(t_mem() + f.at + offset, indices, sizeof indices);
    nvn_cmd restart = { .op = NVN_CMD_SET_PRIMITIVE_RESTART, .x = { 0, 1, 42 } };
    nvn_cmd begin = { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK };
    nvn_cmd draw = { .op = NVN_CMD_DRAW_ELEMENTS, .x = { 0, expand ? 7 : 5, 1, count, f.gpu + offset } };
    CHECK_EQ(nvn_draw_cmd(&f.r, &restart), RL_OK);
    CHECK_EQ(nvn_draw_cmd(&f.r, &begin), RL_OK);
    CHECK_EQ(nvn_draw_cmd(&f.r, &draw), RL_OK);
    draw.x[4] += 2;
    CHECK_EQ(nvn_draw_cmd(&f.r, &draw), RL_PENDING);
    CHECK_EQ(f.r.c->pend.kind, RL_PEND_EXIT_PROCESS);
    finish(&f);
}

TEST(nvn_index_bounds_primitive_expansion) { index_bounds(false, true); }
TEST(nvn_index_bounds_restart_rewrite) { index_bounds(false, false); }
TEST(nvn_index_bounds_compute_restart) { index_bounds(true, false); }

TEST(nvn_index_bounds_indirect_first_must_stay_in_the_same_pool)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    const uint32_t indices[] = { 0, 1, 2 };
    const uint32_t record[] = { 3, 1, 0x40000000, 0, 0 };
    memcpy(t_mem() + f.at + 512, indices, sizeof indices);
    memcpy(t_mem() + f.at + 544, record, sizeof record);
    /* firstIndex advances 4 GiB into a different mapping (or wraps the address). */
    nvn_cmd draw = { .op = NVN_CMD_DRAW_ELEMENTS_INDIRECT,
                     .x = { 0, 4, 2, f.gpu + 512 - (1ull << 32), f.gpu + 544 } };
    CHECK_EQ(nvn_draw_cmd(&f.r, &draw), RL_PENDING);
    CHECK_EQ(f.r.c->pend.kind, RL_PEND_EXIT_PROCESS);
    finish(&f);
}

static void restart_stop(bool conflict)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    f.st.code[2] = 0;
    const uint32_t indices[] = { 0, 1, 2, 42, 3, 4, conflict ? UINT32_MAX : 5 };
    memcpy(t_mem() + f.at + 512, indices, sizeof indices);
    nvn_cmd restart = { .op = NVN_CMD_SET_PRIMITIVE_RESTART, .x = { 0, 1, 42 } };
    nvn_cmd draw = { .op = NVN_CMD_DRAW_ELEMENTS, .x = { 0, 5, 2, 7, f.gpu + 512 } };
    CHECK_EQ(nvn_draw_cmd(&f.r, &restart), RL_OK);
    CHECK(nvn_vk_flush(&f.r));
    char path[PATH_MAX], text[8192];
    int fd = t_mkstemp(path, sizeof path, "nvn-stop-XXXXXX"), saved = dup(2);
    CHECK(fd >= 0 && saved >= 0);
    unlink(path);
    fflush(stderr);
    CHECK_EQ(dup2(fd, 2), 2);
    uint64_t size = g.arena.size;
    if (!conflict)
        g.arena.size = sizeof indices - 1;
    int rc = nvn_draw_cmd(&f.r, &draw);
    g.arena.size = size;
    fflush(stderr);
    CHECK_EQ(dup2(saved, 2), 2);
    close(saved);
    CHECK_EQ(lseek(fd, 0, SEEK_SET), 0);
    ssize_t len = read(fd, text, sizeof text - 1);
    close(fd);
    finish(&f);
    CHECK_EQ(rc, RL_PENDING);
    CHECK(len > 0);
    text[len] = 0;
    CHECK_EQ(strstr(text, "also has the index 0xffffffff") != NULL, conflict);
    CHECK_EQ(strstr(text, "upload arena is full") != NULL, !conflict);
}

TEST(nvn_restart_stop_reports_arena_exhaustion) { restart_stop(false); }
TEST(nvn_restart_stop_reports_conflicting_vertex) { restart_stop(true); }

/* Move the actual induction variable to the last few steps of a UINT32_MAX scan. The fixture only
 * stores the suffix, so return the local index for reads and subdraws. Catch wrap before a second read. */
static uint32_t tail_size, tail_steps, skip_prefix;

void nvn_test_restart_step(uint32_t *i, uint32_t *count, uint32_t *at)
{
    if (skip_prefix && !*i)
        *at = *i = skip_prefix;
    if (!tail_size)
        return;
    uint32_t bias = UINT32_MAX - tail_size;
    if (!tail_steps) {
        CHECK_EQ(*count, tail_size);
        *count = UINT32_MAX;
        *i = bias;
    }
    if (tail_steps > tail_size || *i != bias + tail_steps) {
        t_fail(__FILE__, __LINE__, "restart scan wrapped after the final cut", *i, UINT32_MAX, 1);
        exit(1);
    }
    tail_steps++;
    *at = *i - bias;
}

/* Skip the empty prefix, but keep the actual index and span for the production reader.
 * A 32-bit byte offset would read the zero quad at the start of the mapping instead. */
TEST(nvn_prim_expand_halfword_quad_past_4g)
{
    const uint32_t start = 1u << 31;
    const uint64_t bytes = 2ull * (start + 4);
    uint8_t *indices = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(indices != MAP_FAILED);
    for (uint32_t i = 0; i < 4; i++)
        indices[2ull * (start + i)] = 7 + i;
    uint32_t out[6] = { 0 };
    skip_prefix = start;
    uint32_t n = nvn_prim_expand(NVN_DRAW_QUADS, indices, 1, start + 4, false, false, false, out);
    skip_prefix = 0;
    CHECK_EQ(munmap(indices, bytes), 0);
    CHECK_EQ(n, 6u);
    const uint32_t expected[] = { 7, 8, 9, 7, 9, 10 };
    CHECK_EQ(memcmp(out, expected, sizeof expected), 0);
}

TEST(nvn_restart_max_primitive_loop_flushes_once)
{
    const uint8_t indices[] = { 2, 7 };
    uint32_t out[6] = { 0 };
    tail_size = sizeof indices;
    tail_steps = 0;
    uint32_t n = nvn_prim_expand(NVN_DRAW_LINE_LOOP, indices, 0, tail_size, true, false, false, out);
    tail_size = 0;
    CHECK_EQ(tail_steps, 3u);
    CHECK_EQ(n, 4u);
    const uint32_t expected[] = { 2, 7, 7, 2 };
    CHECK_EQ(memcmp(out, expected, sizeof expected), 0);
}

TEST(nvn_restart_max_compute_flushes_one_run)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    rl_st32(t_mem(), f.st.code[2] + 12, 3);
    const uint8_t indices[] = { 2, 3, 4 };
    memcpy(t_mem() + f.at + 512, indices, sizeof indices);
    nvn_cmd restart = { .op = NVN_CMD_SET_PRIMITIVE_RESTART, .x = { 0, 1, 42 } };
    nvn_cmd begin = { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK };
    nvn_cmd draw = { .op = NVN_CMD_DRAW_ELEMENTS, .x = { 0, 4, 0, sizeof indices, f.gpu + 512 } };
    nvn_cmd end = { .op = NVN_CMD_END_TRANSFORM_FEEDBACK, .x = { 0, f.gpu + 544 } };
    CHECK_EQ(nvn_draw_cmd(&f.r, &restart), RL_OK);
    CHECK_EQ(nvn_draw_cmd(&f.r, &begin), RL_OK);
    tail_size = sizeof indices;
    tail_steps = 0;
    CHECK_EQ(nvn_draw_cmd(&f.r, &draw), RL_OK);
    tail_size = 0;
    CHECK_EQ(tail_steps, 4u);
    CHECK_EQ(nvn_draw_cmd(&f.r, &end), RL_OK);
    finish(&f);
    CHECK_EQ(rl_ld32(t_mem(), f.at + 548), 16u);
    const uint32_t expected[] = { 2, 3, 3, 4, 0xeeeeeeee };
    CHECK_EQ(memcmp(t_mem() + f.at, expected, sizeof expected), 0);
}

static uint32_t watched_type, destinations;

void nvn_test_restart_destination(uint32_t type, uint32_t count, uint32_t *out)
{
    if (!watched_type)
        return;
    CHECK_EQ(type, watched_type);
    CHECK_EQ(count, 7u);
    uintptr_t at = (uintptr_t)out - (uintptr_t)g.arena.map;
    CHECK_EQ(at % 16, 0u);
    CHECK(at <= g.arena_used && 4ull * count <= g.arena_used - at);
    destinations++;
}

static void restart_strip(uint32_t type)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    const uint32_t indices[] = { 0, 1, 2, 0x1234002a, 3, 4, 5 };
    for (uint32_t i = 0; i < 7; i++)
        memcpy(t_mem() + f.at + 512 + (i << type), &indices[i], 1u << type);
    const nvn_cmd cmds[] = {
        { .op = NVN_CMD_SET_PRIMITIVE_RESTART, .x = { 0, 1, indices[3] } },
        { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK },
        { .op = NVN_CMD_DRAW_ELEMENTS, .x = { 0, 5, type, 7, f.gpu + 512 } },
        { .op = NVN_CMD_END_TRANSFORM_FEEDBACK, .x = { 0, f.gpu + 544 } },
    };
    watched_type = type;
    destinations = 0;
    for (uint32_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
        CHECK_EQ(nvn_draw_cmd(&f.r, &cmds[i]), RL_OK);
    watched_type = 0;
    CHECK_EQ(destinations, 1u);
    finish(&f);
    CHECK_EQ(rl_ld32(t_mem(), f.at + 548), 32u);
    const uint32_t words[] = { 0, 1, 1, 2, 3, 4, 4, 5, 0xeeeeeeee };
    CHECK_EQ(memcmp(t_mem() + f.at, words, sizeof words), 0);
}

TEST(nvn_restart_strip_rewrites_halfwords_in_the_upload_arena) { restart_strip(1); }
TEST(nvn_restart_strip_rewrites_words_in_the_upload_arena) { restart_strip(2); }

static void recapture(bool mirror)
{
    capture f = { 0 };
    setup_memory(&f, mirror ? "mirror" : "import");
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;
    CHECK_EQ(nvn_mirror_guest(f.at, 1024), mirror);
    /* Of sixteen output vertices only twelve fit. Consume the saved count in the next capture,
     * with no explicit flush, after Begin zeroes the live counters. */
    const nvn_cmd cmds[] = {
        { .op = NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFER, .x = { 0, 0, f.gpu, 52 } },
        { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK, .x = { 0, f.gpu + 512 } },
        { .op = NVN_CMD_DRAW_ARRAYS_INSTANCED, .x = { 0, 4, 7, 6, 2, 2 } },
        { .op = NVN_CMD_END_TRANSFORM_FEEDBACK, .x = { 0, f.gpu + 512 } },
        { .op = NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFER, .x = { 0, 0, f.gpu + 128, 320 } },
        { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK, .x = { 0, f.gpu + 544 } },
        { .op = NVN_CMD_DRAW_TRANSFORM_FEEDBACK, .x = { 0, 4, f.gpu + 512 } },
        { .op = NVN_CMD_END_TRANSFORM_FEEDBACK, .x = { 0, f.gpu + 544 } },
    };
    for (uint32_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
        CHECK_EQ(nvn_draw_cmd(&f.r, &cmds[i]), RL_OK);
    finish(&f);
    CHECK_EQ(rl_ld32(t_mem(), f.at + 512), 4u);
    CHECK_EQ(rl_ld32(t_mem(), f.at + 516), 48u);
    CHECK_EQ(rl_ld32(t_mem(), f.at + 544), 4u);
    CHECK_EQ(rl_ld32(t_mem(), f.at + 548), 64u);
    const uint32_t first[] = { 207, 208, 208, 209, 210, 211, 211, 212, 307, 308, 308, 309, 0xeeeeeeee };
    CHECK_EQ(memcmp(t_mem() + f.at, first, sizeof first), 0);
    const uint32_t want[] = { 0, 1, 1, 2, 3, 4, 4, 5, 6, 7, 7, 8, 9, 10, 10, 11, 0xeeeeeeee };
    CHECK_EQ(memcmp(t_mem() + f.at + 128, want, sizeof want), 0);
}

TEST(nvn_xfb_recapture_import) { recapture(false); }
TEST(nvn_xfb_recapture_mirror) { recapture(true); }

static PFN_vkCmdDispatch dispatch;
static uint32_t dispatches;

static void watch_dispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
{
    dispatches++;
    dispatch(cb, x, y, z);
}

static void check_instances(bool compute)
{
    capture f = { 0 };
    setup(&f);
    if (!T_FIXTURE(f.r.st != NULL && !t_stopped()))
        return;

    if (compute)
        rl_st32(t_mem(), f.st.code[2] + 12, 3);
    dispatches = 0;
    dispatch = (PFN_vkCmdDispatch)g.fns.f[VKG_vkCmdDispatch];
    nsets = bound = retired = 0;
    overflow = early_reset = false;
    allocate_sets = (PFN_vkAllocateDescriptorSets)g.fns.f[VKG_vkAllocateDescriptorSets];
    bind_sets = (PFN_vkCmdBindDescriptorSets)g.fns.f[VKG_vkCmdBindDescriptorSets];
    reset_pool = (PFN_vkResetDescriptorPool)g.fns.f[VKG_vkResetDescriptorPool];
    g.fns.f[VKG_vkAllocateDescriptorSets] = (void (*)(void))watch_allocate;
    g.fns.f[VKG_vkCmdBindDescriptorSets] = (void (*)(void))watch_bind;
    g.fns.f[VKG_vkResetDescriptorPool] = (void (*)(void))watch_reset;
    nvn_cmd begin = { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK, .x = { 0, f.gpu + 512 } };
    nvn_cmd draw = { .op = NVN_CMD_DRAW_ARRAYS_INSTANCED, .x = { 0, 4, 7, 6, 2, 2 } };
    nvn_cmd end = { .op = NVN_CMD_END_TRANSFORM_FEEDBACK, .x = { 0, f.gpu + 512 } };
    CHECK_EQ(nvn_draw_cmd(&f.r, &begin), RL_OK);
    CHECK_EQ(nvn_draw_cmd(&f.r, &draw), RL_OK);
    CHECK_EQ(nvn_draw_cmd(&f.r, &end), RL_OK);
    /* Use fresh descriptor/command-buffer generations and ensure both captures survive the rollover. */
    CHECK(nvn_vk_flush(&f.r));
    nvn_cmd bind = { .op = NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFER, .x = { 0, 0, f.gpu + 256, 256 } };
    CHECK_EQ(nvn_draw_cmd(&f.r, &bind), RL_OK);
    begin.x[1] += 32;
    end.x[1] += 32;
    draw.x[4] += 2;
    CHECK_EQ(nvn_draw_cmd(&f.r, &begin), RL_OK);
    /* Count only the second draw: the first may also dispatch a render-target upload. */
    g.fns.f[VKG_vkCmdDispatch] = (void (*)(void))watch_dispatch;
    int rc = nvn_draw_cmd(&f.r, &draw);
    g.fns.f[VKG_vkCmdDispatch] = (void (*)(void))dispatch;
    CHECK_EQ(rc, RL_OK);
    CHECK_EQ(nvn_draw_cmd(&f.r, &end), RL_OK);
    finish(&f);
    g.fns.f[VKG_vkAllocateDescriptorSets] = (void (*)(void))allocate_sets;
    g.fns.f[VKG_vkCmdBindDescriptorSets] = (void (*)(void))bind_sets;
    g.fns.f[VKG_vkResetDescriptorPool] = (void (*)(void))reset_pool;

    CHECK_EQ(dispatches, compute ? 2u : 0u);
    CHECK(!overflow);
    CHECK(!early_reset);
    CHECK(bound >= 2);
    CHECK(retired >= 2);
    const uint32_t want[] = { 207, 208, 208, 209, 210, 211, 211, 212, 307, 308, 308, 309, 310, 311, 311, 312 };
    CHECK_EQ(rl_ld32(t_mem(), f.at + 516), sizeof want);
    CHECK_EQ(rl_ld32(t_mem(), f.at + 548), sizeof want);
    for (uint32_t i = 0; i < sizeof want / 4; i++) {
        CHECK_EQ(rl_ld32(t_mem(), f.at + 4 * i), want[i]);
        CHECK_EQ(rl_ld32(t_mem(), f.at + 256 + 4 * i), want[i] + 200);
    }
}

TEST(nvn_xfb_draw_streams_each_instances_strip_in_order) { check_instances(false); }
TEST(nvn_xfb_compute_geometry_streams_each_instances_strip_in_order) { check_instances(true); }
