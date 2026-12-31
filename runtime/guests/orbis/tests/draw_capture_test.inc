#include "ps_inputs.h"

static unsigned capture_reads;

static bool capture_read(uint64_t addr, void *dst, size_t n)
{
    ++capture_reads;
    return rl_orbis_read(addr, dst, n);
}

TEST(pm4_gfx10_frozen_draw)
{
#include "ngg_indexed_matrix.inc"
#include "flat_spv.inc"
    (void)FlatVertex;
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(BASE, 2 * RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    enum { PS = BASE + 0x400, DESC = BASE + 0xc00, ATTR = BASE + 0xc80, INDEX = BASE + 0xe00,
           ROOT = BASE + 0xf20, CONSTANT = BASE + 0xf40, TARGET = BASE + 0x4000 };
    const uint32_t ps[] = { 0x7e000200, 0x7e020201, 0x7e040202, 0x7e060203, 0xf800180f, 0x03020100, 0xbf810000 };
    const rl_orbis_graphics rows[] = { graphics[0],
        { ps, FlatPixel, sizeof ps, sizeof FlatPixel, 1, 4, 0x8f0000, 2, 9, 32, .source = PS,
          .requirements = RL_ORBIS_PS_FLAT_PARAM0 | RL_ORBIS_PS_PARAM0_ZW } };
    const rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = 2 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = capture_read;
    p->write = rl_orbis_write;
    CHECK(rows[0].code_bytes <= PS - BASE);
    CHECK(rl_orbis_write(BASE, rows[0].code, rows[0].code_bytes));
    CHECK(rl_orbis_write(PS, ps, sizeof ps));
    const uint32_t users[] = { (3u << 29) | 0xc0000, (3u << 16) | 16, 0, 0, ROOT, 0, DESC, 0, ATTR, 0 };
    const uint32_t pixel[] = { PS >> 8, 0, 0x8f0000, 8, 0x3f800000, 0, 0x3f800000, 0x3f800000 };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2c08, pixel, 8));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2c8a, users, 10));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2cc8, (uint32_t[]){ BASE >> 8, 0 }, 2));
    const uint32_t regs[][2] = {
        { 0xa000, 0 }, { 0xa010, 0 }, { 0xa019, 0 }, { 0xa08f, 15 }, { 0xa191, 1024 }, { 0xa1b1, 2 },
        { 0xa1b3, 2 }, { 0xa1b4, 2 }, { 0xa1b6, 0x8001 }, { 0xa1b8, 0 }, { 0xa1c2, 1 }, { 0xa1c3, 4 },
        { 0xa1c4, 0 }, { 0xa1c5, 9 }, { 0xa1ff, 32 }, { 0xa200, 0 }, { 0xa201, 0 }, { 0xa203, 0 },
        { 0xa207, 0 }, { 0xa212, 0 }, { 0xa291, 32 | (32 << 11) | (32 << 22) }, { 0xa292, 0 },
        { 0xa293, 0 }, { 0xa2d3, 1 }, { 0xa2d5, 0x02402010 }, { 0xa2dc, 0 }, { 0xa2f8, 0 },
        { 0xa31d, 0 }, { 0xc25b, (32 << 9) | 32 }, { 0xc263, 0 },
    };
    for (unsigned i = 0; i < sizeof regs / sizeof *regs; ++i)
        CHECK(rl_orbis_pm4_set(p, regs[i][0] >= 0xc000 ? RL_PM4_UCONFIG : RL_PM4_CONTEXT, regs[i][0], &regs[i][1], 1));
    const uint32_t descriptors[] = {
        BASE + 0xcfc, 12 << 16, 3, 0x11000000, BASE + 0xd1c, 8 << 16, 3, 0x11040fac,
        BASE + 0xd30, 16 << 16, 3, 0x11000000,
    };
    const uint32_t attrs[] = { (74 << 7) | (4 << 14), 2 | (77 << 7) | (12 << 14) | (1 << 26), 1 | (8 << 14) };
    const float stream[] = { -2, -2, 0.5f, 6, -2, 0.5f, -2, 6, 0.5f, 0, 0, 0, 0, 0, 0,
                             1, 0, 1, 1, 0, 1, 0, 1, 0, 1, 0, 1 };
    const uint16_t indices[] = { 0, 1, 2 };
    CHECK(rl_orbis_write(DESC, descriptors, sizeof descriptors));
    CHECK(rl_orbis_write(ATTR, attrs, sizeof attrs));
    CHECK(rl_orbis_write(BASE + 0xd00, stream, sizeof stream));
    CHECK(rl_orbis_write(INDEX, indices, sizeof indices));
    CHECK(rl_orbis_write(ROOT, &(uint64_t){ CONSTANT }, 8));
    CHECK(rl_orbis_write(CONSTANT, (float[8]){ 0.5f, 0.5f }, 32));
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_2 };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_2, .count = 3, .index_addr = INDEX, .index_max = 6,
        .index_stride = 2, .instances = 1, .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = 16, .height = 16,
                    .max_depth = 1, .right = 12, .bottom = 16 },
        .color[0] = { .image = { TARGET, 16, 16, 64, 4, 0, 0, 16 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    uint8_t *mem = rl_orbis_mem();
    uint32_t *target = (uint32_t *)(mem + TARGET);
    uint32_t expected[256];
    for (unsigned i = 0; i < 256; ++i)
        expected[i] = i % 16 < 12 ? 0xffff00ffu : 0x55555555u;
    memset(target, 0x55, sizeof expected);
    if (!rl_orbis_draw_catalog(&program, p, &packet, &draw)) {
        fprintf(stderr, "ordinary indexed matrix: %s\n", p->error);
        CHECK(false);
    }
    CHECK(!memcmp(target, expected, sizeof expected));
    rl_ps_inputs *set = rl_ps_inputs_new();
    CHECK(set != NULL);
    uint32_t first[256], again[256];
    memset(target, 0x55, sizeof first);
    capture_reads = 0;
    if (!rl_orbis_draw_isolated(&program, p, &packet, &draw, set, first, sizeof first)) {
        fprintf(stderr, "capture indexed matrix: %s\n", p->error);
        CHECK(false);
    }
    CHECK(capture_reads && !memcmp(first, expected, sizeof first));
    for (unsigned i = 0; i < 256; ++i)
        CHECK_EQ(target[i], 0x55555555u);
    memset(mem + CONSTANT, 0, 32);
    CHECK(rl_orbis_draw_catalog(&program, p, &packet, &draw));
    for (unsigned i = 0; i < 256; ++i)
        CHECK_EQ(target[i], 0x55555555u);
    memset(mem + INDEX, 0, sizeof indices);
    memset(mem + DESC, 0, 4);
    memset(mem + BASE + 0xd00, 0, 36);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2c8e, (uint32_t[]){ 0 }, 1));
    mem[BASE] ^= 1;
    memset(target, 0x33, sizeof first);
    capture_reads = 0;
    CHECK(rl_orbis_draw_isolated(&program, p, &packet, &draw, set, again, sizeof again));
    CHECK(!memcmp(first, again, sizeof first));
    CHECK_EQ(capture_reads, 0);
    for (unsigned i = 0; i < 256; ++i)
        CHECK_EQ(target[i], 0x33333333u);
    rl_orbis_attachment small = draw.color[0].image;
    draw.color[0].image = (rl_orbis_attachment){ TARGET, 1024, 512, 4096, 4, 0, 0, 512 };
    CHECK(!rl_orbis_draw_isolated(&program, p, &packet, &draw, set, again, sizeof again));
    CHECK(strstr(p->error, "PS inputs target exceeds byte limit"));
    p->error[0] = 0;
    draw.color[0].image = small;
    draw.count = 6;
    CHECK(!rl_orbis_draw_isolated(&program, p, &packet, &draw, set, again, sizeof again));
    CHECK(strstr(p->error, "PS inputs length"));
    p->error[0] = 0;
    draw.count = 3;
    draw.index_addr += 64;
    CHECK(!rl_orbis_draw_isolated(&program, p, &packet, &draw, set, again, sizeof again));
    CHECK(strstr(p->error, "PS inputs missing"));
    CHECK_EQ(capture_reads, 0);
    rl_ps_inputs_free(set);
    p->error[0] = 0;
    set = rl_ps_inputs_new();
    CHECK(set != NULL);
    for (unsigned i = 0; i < RL_PS_INPUT_RANGES; ++i)
        CHECK(rl_orbis_pm4_set(p, RL_PM4_UCONFIG, 0xd000 + 2 * i, (uint32_t[]){ 1 }, 1));
    CHECK(!rl_orbis_draw_isolated(&program, p, &packet, &draw, set, again, sizeof again));
    CHECK(strstr(p->error, "PS inputs range limit"));
    CHECK_EQ(capture_reads, 0);
    CHECK(rl_ps_inputs_seal(set) != NULL);
    rl_ps_inputs_free(set);
    rl_orbis_pm4_free(p);
}

#include "draw_checked.h"

TEST(pm4_checked_draw_features)
{
    unsigned all = RL_DRAW_VK12 | RL_DRAW_RTE | RL_DRAW_PRESERVE | RL_DRAW_VERTEX_STORES | RL_DRAW_FRAGMENT_STORES;
    CHECK(!rl_orbis_checked_draw_features(all, true));
    const char *stop = rl_orbis_checked_draw_features(all & ~RL_DRAW_FRAGMENT_STORES, true);
    CHECK(stop && strstr(stop, "fragmentStoresAndAtomics"));
    stop = rl_orbis_checked_draw_features(all & ~RL_DRAW_VERTEX_STORES, true);
    CHECK(stop && strstr(stop, "vertexPipelineStoresAndAtomics"));
    stop = rl_orbis_checked_draw_features(all, false);
    CHECK(stop && strstr(stop, "shaderInt64"));
    CHECK(rl_orbis_checked_draw_features(all & ~RL_DRAW_VK12, true));
    CHECK(rl_orbis_checked_draw_features(all & ~RL_DRAW_RTE, true));
    CHECK(rl_orbis_checked_draw_features(all & ~RL_DRAW_PRESERVE, true));
}

#ifdef RL_TEST_CHECKED_DRAW
#include "checked-limits.inc"

static unsigned checked_host_barriers, checked_submits;

static void RLVK_CALL checked_barrier(VkCommandBuffer cmd, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                                      VkDependencyFlags flags, uint32_t memories, const VkMemoryBarrier *memory,
                                      uint32_t buffers, const VkBufferMemoryBarrier *buffer,
                                      uint32_t images, const VkImageMemoryBarrier *image)
{
    PFN_vkCmdPipelineBarrier barrier = (PFN_vkCmdPipelineBarrier)DRAW_PROC(pipeline_device, CmdPipelineBarrier);
    if (src == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT && dst == VK_PIPELINE_STAGE_HOST_BIT && memories == 1 &&
        memory->srcAccessMask == (VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT) &&
        memory->dstAccessMask == VK_ACCESS_HOST_READ_BIT)
        ++checked_host_barriers;
    barrier(cmd, src, dst, flags, memories, memory, buffers, buffer, images, image);
}

static rlvk_result RLVK_CALL checked_submit(rlvk_handle queue, uint32_t count, const rlvk_submit_info *info, rlvk_handle fence)
{
    checked_submits += count;
    return pipeline_device->checked_QueueSubmit(queue, count, info, fence);
}

/** @brief Generate checked_width1.inc from readcheck::checked_visits width1.spv before building this test. */
TEST(pm4_checked_draw_fence)
{
#include "draw_triangle.inc"
    static const uint32_t pixel[] = {
#include "checked_width1.inc"
    };
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    CHECK(rl_vkdev_probe() == 1);
    pipeline_device = rl_vkdev();
    CHECK(pipeline_device && strstr(rl_vkdev_active_name(), "llvmpipe"));
    static rlvk_dev device;
    device = *pipeline_device;
    rl_orbis_draw_load(&device);
    device.extra.entries[DRAW_SLOT_CmdPipelineBarrier] = (rlvk_proc)checked_barrier;
    device.checked_QueueSubmit = checked_submit;
    device.vkDestroyPipeline = count_destroy_pipeline;
    const rl_checked_plan plan = { .device = &device, .vertex = quad, .vertex_bytes = sizeof quad,
        .pixel = pixel, .pixel_bytes = sizeof pixel, .width = 8, .height = 4, .abi = { { 0 }, { 0x10000, 3 } } };
    const uint32_t empty[12] = { 0 };
    const uint32_t expected[12] = { 1, 1, 7, 8, 1, 0, 0, 9, 0x3ffc, 0x13ffc, 3, 1 };
    uint32_t data[33] = { 7, 8, 1, 9, 0x4000 };
    uint32_t seed[32], pixels[32];
    for (unsigned i = 0; i < 32; ++i)
        seed[i] = 0x40112200u + i;
    rl_checked_result result;
    checked_submits = checked_host_barriers = pipeline_destroys = 0;
    const char *stop = rl_orbis_draw_checked(&plan, empty, 12, data, 32, seed, pixels, sizeof pixels, &result);
    CHECK(stop && strstr(stop, "136"));
    stop = rl_orbis_draw_checked(&plan, NULL, 12, data, 33, seed, pixels, sizeof pixels, &result);
    CHECK(stop && strstr(stop, "135"));
    rl_checked_plan wrong = plan;
    wrong.pixel = quad;
    wrong.pixel_bytes = sizeof quad;
    stop = rl_orbis_draw_checked(&wrong, empty, 12, data, 33, seed, pixels, sizeof pixels, &result);
    CHECK(stop && strstr(stop, "135 and 136"));
    CHECK_EQ(checked_submits, 0);
    for (unsigned pass = 0; pass < 3; ++pass) {
        if (pass == 1) {
            memcpy(data + 5, expected, sizeof expected);
            data[2] = data[9] = 2;
            data[17] = 0x3f800000;
        } else if (pass == 2) {
            data[4] = 0x3fff;
        }
        memset(&result, 0xcd, sizeof result);
        memset(pixels, 0xcd, sizeof pixels);
        stop = rl_orbis_draw_checked(&plan, empty, 12, data, 33, seed, pixels, sizeof pixels, &result);
        if (stop)
            fprintf(stderr, "checked attempt: %s\n", stop);
        CHECK(!stop);
        CHECK_EQ(checked_host_barriers, pass + 1);
        CHECK_EQ(checked_submits, pass + 1);
        CHECK_EQ(pipeline_destroys, pass + 1);
        CHECK_EQ(result.vertex_status, 0);
        CHECK_EQ(result.pixel_status, pass == 2 ? 2 : 0);
        CHECK(!memcmp(result.request, pass ? empty : expected, sizeof empty));
        for (unsigned i = 32; i-- > 0;) {
            bool covered = i % 8 + 2 * (i / 8) < 7;
            if (!covered)
                CHECK_EQ(pixels[i], seed[i]);
            else
                CHECK_EQ(pixels[i], pass == 1 ? UINT32_MAX : seed[i]);
        }
    }
    device.checked_WaitForFences = lose_pipeline_fence;
    memset(&result, 0xba, sizeof result);
    memset(pixels, 0xba, sizeof pixels);
    stop = rl_orbis_draw_checked(&plan, empty, 12, data, 33, seed, pixels, sizeof pixels, &result);
    CHECK(stop && strstr(stop, "vkWaitForFences"));
    CHECK(rl_vkdev_lost());
    CHECK_EQ(checked_submits, 4);
    CHECK_EQ(pipeline_destroys, 3);
    for (unsigned i = 0; i < sizeof result; ++i)
        CHECK_EQ(((uint8_t *)&result)[i], 0xba);
    for (unsigned i = 0; i < 32; ++i)
        CHECK_EQ(pixels[i], 0xbabababau);
    rl_vkdev_reap();
    CHECK_EQ(pipeline_destroys, 4);
}
#endif
