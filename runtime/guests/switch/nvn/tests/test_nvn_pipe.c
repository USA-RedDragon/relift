/**
 * @file test_nvn_pipe.c
 * @brief Pipelines of the NVN2 layer: specialization constants are laid out
 * in id order, libraries are made once per stage and reused by every pipeline
 * that links them, and the persistent cache is read back only when its header
 * matches the device, the driver and the shader table.
 */
#include "nvn_pipe.h"
#include "nvn_module.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#if !defined(__APPLE__)
#include <sys/wait.h>
#endif
#include <unistd.h>

/** @brief The cache folder name the tests pick (nvn_pipe_cache_uuid_for_test with zero bytes). */
#define ZU "00000000000000000000000000000000"
static const uint8_t zero_uuid[16];

/** @brief Removes a test's cache folder: its driver folders, their files, then the folder. */
static void rm_cache_dir(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        char sub[400];
        snprintf(sub, sizeof sub, "%s/%s", dir, e->d_name);
        DIR *d2 = opendir(sub);
        struct dirent *e2;
        while (d2 && (e2 = readdir(d2))) {
            if (e2->d_name[0] == '.')
                continue;
            char f[700];
            snprintf(f, sizeof f, "%s/%s", sub, e2->d_name);
            remove(f);
        }
        if (d2)
            closedir(d2);
        rmdir(sub);
        remove(sub);
    }
    if (d)
        closedir(d);
    rmdir(dir);
}

/** @brief A vertex program: a vec4 position at location 0, passed to location 0 as a color. */
static const uint32_t vert_spv[] = {
    0x07230203, 0x00010000, 0x0008000b, 0x0000001b, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0008000f, 0x00000000, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000d, 0x00000011, 0x00000015,
    0x00030003, 0x00000002, 0x000001c2, 0x00040005, 0x00000004, 0x6e69616d, 0x00000000, 0x00060005,
    0x0000000b, 0x505f6c67, 0x65567265, 0x78657472, 0x00000000, 0x00060006, 0x0000000b, 0x00000000,
    0x505f6c67, 0x7469736f, 0x006e6f69, 0x00070006, 0x0000000b, 0x00000001, 0x505f6c67, 0x746e696f,
    0x657a6953, 0x00000000, 0x00070006, 0x0000000b, 0x00000002, 0x435f6c67, 0x4470696c, 0x61747369,
    0x0065636e, 0x00070006, 0x0000000b, 0x00000003, 0x435f6c67, 0x446c6c75, 0x61747369, 0x0065636e,
    0x00030005, 0x0000000d, 0x00000000, 0x00030005, 0x00000011, 0x00736f70, 0x00030005, 0x00000015,
    0x006c6f63, 0x00030047, 0x0000000b, 0x00000002, 0x00050048, 0x0000000b, 0x00000000, 0x0000000b,
    0x00000000, 0x00050048, 0x0000000b, 0x00000001, 0x0000000b, 0x00000001, 0x00050048, 0x0000000b,
    0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x0000000b, 0x00000003, 0x0000000b, 0x00000004,
    0x00040047, 0x00000011, 0x0000001e, 0x00000000, 0x00040047, 0x00000015, 0x0000001e, 0x00000000,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020,
    0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040015, 0x00000008, 0x00000020, 0x00000000,
    0x0004002b, 0x00000008, 0x00000009, 0x00000001, 0x0004001c, 0x0000000a, 0x00000006, 0x00000009,
    0x0006001e, 0x0000000b, 0x00000007, 0x00000006, 0x0000000a, 0x0000000a, 0x00040020, 0x0000000c,
    0x00000003, 0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d, 0x00000003, 0x00040015, 0x0000000e,
    0x00000020, 0x00000001, 0x0004002b, 0x0000000e, 0x0000000f, 0x00000000, 0x00040020, 0x00000010,
    0x00000001, 0x00000007, 0x0004003b, 0x00000010, 0x00000011, 0x00000001, 0x00040020, 0x00000013,
    0x00000003, 0x00000007, 0x0004003b, 0x00000013, 0x00000015, 0x00000003, 0x0004002b, 0x00000006,
    0x00000017, 0x3f000000, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x0004003d, 0x00000007, 0x00000012, 0x00000011, 0x00050041, 0x00000013, 0x00000014,
    0x0000000d, 0x0000000f, 0x0003003e, 0x00000014, 0x00000012, 0x0004003d, 0x00000007, 0x00000016,
    0x00000011, 0x0005008e, 0x00000007, 0x00000018, 0x00000016, 0x00000017, 0x00070050, 0x00000007,
    0x00000019, 0x00000017, 0x00000017, 0x00000017, 0x00000017, 0x00050081, 0x00000007, 0x0000001a,
    0x00000018, 0x00000019, 0x0003003e, 0x00000015, 0x0000001a, 0x000100fd, 0x00010038,
};

/** @brief A fragment program writing the color it reads at location 0. */
static const uint32_t frag_spv[] = {
    0x07230203, 0x00010000, 0x0008000b, 0x0000000d, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0007000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000b, 0x00030010,
    0x00000004, 0x00000007, 0x00030003, 0x00000002, 0x000001c2, 0x00040005, 0x00000004, 0x6e69616d,
    0x00000000, 0x00040005, 0x00000009, 0x6374756f, 0x00000000, 0x00030005, 0x0000000b, 0x006c6f63,
    0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00040047, 0x0000000b, 0x0000001e, 0x00000000,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020,
    0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040020, 0x00000008, 0x00000003, 0x00000007,
    0x0004003b, 0x00000008, 0x00000009, 0x00000003, 0x00040020, 0x0000000a, 0x00000001, 0x00000007,
    0x0004003b, 0x0000000a, 0x0000000b, 0x00000001, 0x00050036, 0x00000002, 0x00000004, 0x00000000,
    0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x00000007, 0x0000000c, 0x0000000b, 0x0003003e,
    0x00000009, 0x0000000c, 0x000100fd, 0x00010038,
};

/** @brief A geometry program passing each triangle through with its location 0 color, into layer 1. */
static const uint32_t geom_spv[] = {
    0x07230203, 0x00010000, 0x000d000b, 0x00000033, 0x00000000, 0x00020011, 0x00000002, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x000a000f, 0x00000003, 0x00000004, 0x6e69616d, 0x00000000, 0x0000001a, 0x0000001f, 0x00000026,
    0x00000029, 0x0000002e, 0x00030010, 0x00000004, 0x00000016, 0x00040010, 0x00000004, 0x00000000,
    0x00000001, 0x00030010, 0x00000004, 0x0000001d, 0x00040010, 0x00000004, 0x0000001a, 0x00000003,
    0x00030047, 0x00000018, 0x00000002, 0x00050048, 0x00000018, 0x00000000, 0x0000000b, 0x00000000,
    0x00050048, 0x00000018, 0x00000001, 0x0000000b, 0x00000001, 0x00050048, 0x00000018, 0x00000002,
    0x0000000b, 0x00000003, 0x00050048, 0x00000018, 0x00000003, 0x0000000b, 0x00000004, 0x00030047,
    0x0000001b, 0x00000002, 0x00050048, 0x0000001b, 0x00000000, 0x0000000b, 0x00000000, 0x00050048,
    0x0000001b, 0x00000001, 0x0000000b, 0x00000001, 0x00050048, 0x0000001b, 0x00000002, 0x0000000b,
    0x00000003, 0x00050048, 0x0000001b, 0x00000003, 0x0000000b, 0x00000004, 0x00040047, 0x00000026,
    0x0000001e, 0x00000000, 0x00040047, 0x00000029, 0x0000001e, 0x00000000, 0x00040047, 0x0000002e,
    0x0000000b, 0x00000009, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015,
    0x00000006, 0x00000020, 0x00000001, 0x0004002b, 0x00000006, 0x00000009, 0x00000000, 0x0004002b,
    0x00000006, 0x00000010, 0x00000003, 0x00020014, 0x00000011, 0x00030016, 0x00000013, 0x00000020,
    0x00040017, 0x00000014, 0x00000013, 0x00000004, 0x00040015, 0x00000015, 0x00000020, 0x00000000,
    0x0004002b, 0x00000015, 0x00000016, 0x00000001, 0x0004001c, 0x00000017, 0x00000013, 0x00000016,
    0x0006001e, 0x00000018, 0x00000014, 0x00000013, 0x00000017, 0x00000017, 0x00040020, 0x00000019,
    0x00000003, 0x00000018, 0x0004003b, 0x00000019, 0x0000001a, 0x00000003, 0x0006001e, 0x0000001b,
    0x00000014, 0x00000013, 0x00000017, 0x00000017, 0x0004002b, 0x00000015, 0x0000001c, 0x00000003,
    0x0004001c, 0x0000001d, 0x0000001b, 0x0000001c, 0x00040020, 0x0000001e, 0x00000001, 0x0000001d,
    0x0004003b, 0x0000001e, 0x0000001f, 0x00000001, 0x00040020, 0x00000021, 0x00000001, 0x00000014,
    0x00040020, 0x00000024, 0x00000003, 0x00000014, 0x0004003b, 0x00000024, 0x00000026, 0x00000003,
    0x0004001c, 0x00000027, 0x00000014, 0x0000001c, 0x00040020, 0x00000028, 0x00000001, 0x00000027,
    0x0004003b, 0x00000028, 0x00000029, 0x00000001, 0x00040020, 0x0000002d, 0x00000003, 0x00000006,
    0x0004003b, 0x0000002d, 0x0000002e, 0x00000003, 0x0004002b, 0x00000006, 0x0000002f, 0x00000001,
    0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x000200f9,
    0x0000000a, 0x000200f8, 0x0000000a, 0x000700f5, 0x00000006, 0x00000032, 0x00000009, 0x00000005,
    0x00000031, 0x0000000b, 0x000500b1, 0x00000011, 0x00000012, 0x00000032, 0x00000010, 0x000400f6,
    0x0000000c, 0x0000000b, 0x00000000, 0x000400fa, 0x00000012, 0x0000000b, 0x0000000c, 0x000200f8,
    0x0000000b, 0x00060041, 0x00000021, 0x00000022, 0x0000001f, 0x00000032, 0x00000009, 0x0004003d,
    0x00000014, 0x00000023, 0x00000022, 0x00050041, 0x00000024, 0x00000025, 0x0000001a, 0x00000009,
    0x0003003e, 0x00000025, 0x00000023, 0x00050041, 0x00000021, 0x0000002b, 0x00000029, 0x00000032,
    0x0004003d, 0x00000014, 0x0000002c, 0x0000002b, 0x0003003e, 0x00000026, 0x0000002c, 0x0003003e,
    0x0000002e, 0x0000002f, 0x000100da, 0x00050080, 0x00000006, 0x00000031, 0x00000032, 0x0000002f,
    0x000200f9, 0x0000000a, 0x000200f8, 0x0000000c, 0x000100db, 0x000100fd, 0x00010038,
};

static VkShaderModule make_module(const uint32_t *code, size_t bytes)
{
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = bytes,
                                    .pCode = code };
    VkShaderModule m = NULL;
    if (VK(vkCreateShaderModule)(g.dev, &ci, NULL, &m) != VK_SUCCESS)
        return NULL;
    return m;
}

/** @brief A key that draws triangles of one vec4 attribute to one render target of format fmt. */
static void make_key(nvn_pipe_key *k, VkShaderModule vs, VkShaderModule fs, VkFormat fmt, uint32_t stride)
{
    memset(k, 0, sizeof *k);
    k->mods[0] = nvn_module_wrap(vs);
    k->mods[1] = nvn_module_wrap(fs);
    k->topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    k->nattr = 1;
    k->nbind = 1;
    k->attr[0] = (VkVertexInputAttributeDescription){ 0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0 };
    k->bind[0] = (VkVertexInputBindingDescription){ 0, stride, VK_VERTEX_INPUT_RATE_VERTEX };
    k->ncolor = 1;
    k->color[0] = fmt;
    k->depth = VK_FORMAT_UNDEFINED;
    k->stencil = VK_FORMAT_UNDEFINED;
    k->blend[0].colorWriteMask = 0xf;
    k->polygon = VK_POLYGON_MODE_FILL;
    k->cull = VK_CULL_MODE_NONE;
    k->front = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    k->depth_func = VK_COMPARE_OP_ALWAYS;
}

TEST(nvn_pipe_stats_take_a_key_list_that_starts_with_zero)
{
    const char *was = getenv("RELIFT_PIPE_STATS");
    char keep[256];
    snprintf(keep, sizeof keep, "%s", was ? was : "");
    setenv("RELIFT_PIPE_STATS", "0a397aa0,b144ae36", 1);
    CHECK(nvn_pipe_stats_on());
    CHECK(nvn_pipe_stats_wants("0a397aa07de8d966"));
    CHECK(nvn_pipe_stats_wants("b144ae36efc31d31"));
    CHECK(!nvn_pipe_stats_wants("bbd1af764dc28160"));
    setenv("RELIFT_PIPE_STATS", "0", 1);
    CHECK(!nvn_pipe_stats_on());
    CHECK(!nvn_pipe_stats_wants("0a397aa07de8d966"));
    if (was)
        setenv("RELIFT_PIPE_STATS", keep, 1);
    else
        unsetenv("RELIFT_PIPE_STATS");
}

TEST(nvn_spec_sort_orders_by_id_and_repacks_the_data)
{
    VkSpecializationMapEntry map[4] = { { 9, 0, 4 }, { 2, 4, 4 }, { 9, 8, 4 }, { 5, 12, 4 } };
    uint32_t vals[4] = { 90, 20, 91, 50 };
    uint32_t n = 4;
    nvn_spec_sort(&n, map, vals);
    CHECK_EQ(n, 3u);
    CHECK_EQ(map[0].constantID, 2u);
    CHECK_EQ(map[1].constantID, 5u);
    CHECK_EQ(map[2].constantID, 9u);
    CHECK_EQ(vals[0], 20u);
    CHECK_EQ(vals[1], 50u);
    CHECK_EQ(vals[2], 90u);
    for (uint32_t i = 0; i < n; i++)
        CHECK_EQ(map[i].offset, 4 * i);
}

TEST(nvn_pipe_libraries_are_made_once_and_linked_by_every_pipeline)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key a, b;
    make_key(&a, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    make_key(&b, vs, fs, VK_FORMAT_B8G8R8A8_UNORM, 32);
    b.blend[0].blendEnable = VK_TRUE;
    b.blend[0].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    b.blend[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    b.blend[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    b.blend[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    b.blend[0].colorBlendOp = b.blend[0].alphaBlendOp = VK_BLEND_OP_ADD;

    uint64_t made0, ns0, late0, lns0, made1, ns1, late1, lns1;
    nvn_pipe_stats(&made0, &ns0, &late0, &lns0);
    bool libs = nvn_pipe_uses_libraries();
    uint32_t libs0, libs1, g0, c0;
    nvn_pipe_held(&libs0, &g0, &c0);
    if (libs) {
        CHECK(nvn_pipe_warm_vertex(&a));
        CHECK(nvn_pipe_warm_fragment(&a));
        nvn_pipe_stats(&made1, &ns1, &late1, &lns1);
        CHECK_EQ(made1 - made0, 2u);
        made0 = made1;
        /* the warm-up's stage libraries are in the driver's cache, not held: no memory is kept for 40,000 of them */
        nvn_pipe_held(&libs1, &g0, &c0);
        CHECK_EQ(libs1, libs0);
    }
    VkPipeline pa = nvn_pipe_graphics(&a);
    CHECK(pa != NULL);
    nvn_pipe_stats(&made1, &ns1, &late1, &lns1);
    /* the two stage libraries are made again from the cache when the first draw needs them */
    CHECK_EQ(made1 - made0, libs ? 5u : 1u);
    made0 = made1;
    CHECK(nvn_pipe_graphics(&a) == pa);
    nvn_pipe_stats(&made1, &ns1, &late1, &lns1);
    CHECK_EQ(made1 - made0, 0u);
    VkPipeline pb = nvn_pipe_graphics(&b);
    CHECK(pb != NULL && pb != pa);
    nvn_pipe_stats(&made1, &ns1, &late1, &lns1);
    CHECK_EQ(made1 - made0, libs ? 3u : 1u);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipe_the_depth_bounds_test_makes_its_own_fragment_library_only)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_draw_layouts());
    if (!g.depth_bounds)
        return;
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key a, b;
    make_key(&a, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 48);
    a.depth = VK_FORMAT_D32_SFLOAT;
    a.depth_test = 1;
    b = a;
    b.depth_bounds = 1;
    uint64_t made0, ns, late, lns, made1;
    VkPipeline pa = nvn_pipe_graphics(&a);
    CHECK(pa != NULL);
    nvn_pipe_stats(&made0, &ns, &late, &lns);
    VkPipeline pb = nvn_pipe_graphics(&b);
    CHECK(pb != NULL && pb != pa);
    nvn_pipe_stats(&made1, &ns, &late, &lns);
    CHECK_EQ(made1 - made0, nvn_pipe_uses_libraries() ? 2u : 1u);
    CHECK(nvn_pipe_graphics(&b) == pb);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipe_a_shading_rate_image_makes_its_own_pre_raster_library_only)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_draw_layouts());
    if (!g.shading_rate_image)
        return;
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key a, b;
    make_key(&a, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 48);
    b = a;
    b.shading_rate = 1;
    uint64_t made0, ns, late, lns, made1;
    VkPipeline pa = nvn_pipe_graphics(&a);
    CHECK(pa != NULL);
    nvn_pipe_stats(&made0, &ns, &late, &lns);
    VkPipeline pb = nvn_pipe_graphics(&b);
    CHECK(pb != NULL && pb != pa);
    nvn_pipe_stats(&made1, &ns, &late, &lns);
    CHECK_EQ(made1 - made0, nvn_pipe_uses_libraries() ? 2u : 1u);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipe_a_fragment_library_is_found_whatever_order_its_constants_come_in)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_draw_layouts());
    if (!nvn_pipe_uses_libraries())
        return;
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key a, b;
    make_key(&a, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    a.nspec[1] = 2;
    a.spec_map[1][0] = (VkSpecializationMapEntry){ 0x400, 0, 4 };
    a.spec[1][0] = 8;
    a.spec_map[1][1] = (VkSpecializationMapEntry){ 0x500, 4, 4 };
    a.spec[1][1] = 3;
    b = a;
    b.spec_map[1][0] = (VkSpecializationMapEntry){ 0x500, 0, 4 };
    b.spec[1][0] = 3;
    b.spec_map[1][1] = (VkSpecializationMapEntry){ 0x400, 4, 4 };
    b.spec[1][1] = 8;
    uint64_t made0, ns, late, lns, made1;
    CHECK(nvn_pipe_warm_fragment(&a));
    nvn_pipe_stats(&made0, &ns, &late, &lns);
    CHECK(nvn_pipe_warm_fragment(&b));
    nvn_pipe_stats(&made1, &ns, &late, &lns);
    CHECK_EQ(made1 - made0, 0u);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipe_a_pipeline_with_a_geometry_program_is_made_whole_once)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    if (!g.geometry_shader) {
        printf("  skipped: the host device has no geometry shaders\n");
        return;
    }
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv),
                   gs = make_module(geom_spv, sizeof geom_spv);
    CHECK(vs && fs && gs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    k.mods[2] = nvn_module_wrap(gs);
    uint64_t made0, ns0, late0, lns0, made1, ns1, late1, lns1;
    nvn_pipe_stats(&made0, &ns0, &late0, &lns0);
    VkPipeline p = nvn_pipe_graphics(&k);
    CHECK(p != NULL);
    nvn_pipe_stats(&made1, &ns1, &late1, &lns1);
    CHECK_EQ(made1 - made0, 1u);
    CHECK(nvn_pipe_graphics(&k) == p);
    nvn_pipe_stats(&made0, &ns0, &late0, &lns0);
    CHECK_EQ(made0, made1);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
    VK(vkDestroyShaderModule)(g.dev, gs, NULL);
}

/** @brief Overwrites the byte at offset in the file at path with its complement. */
static void flip_byte(const char *path, long offset)
{
    FILE *f = fopen(path, "r+b");
    CHECK(f != NULL);
    if (!f)
        return;
    int c = 0;
    CHECK_EQ(fseek(f, offset, SEEK_SET), 0);
    c = fgetc(f);
    CHECK_EQ(fseek(f, offset, SEEK_SET), 0);
    fputc(c ^ 0xff, f);
    fclose(f);
}

TEST(nvn_pipe_cache_is_read_back_and_discarded_on_a_changed_header_or_body)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    char dir[] = "nvn_pipe_cache_test_XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char path[300];
    snprintf(path, sizeof path, "%s/" ZU "/pipeline-cache.bin", dir);
    setenv("RELIFT_PIPELINE_CACHE", dir, 1);
    nvn_pipe_cache_uuid_for_test(zero_uuid);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), 0u);
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    CHECK(nvn_pipe_graphics(&k) != NULL);
    nvn_pipe_save();
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f) {
        char magic[8];
        CHECK_EQ(fread(magic, 1, 8, f), 8u);
        CHECK(!memcmp(magic, "RLPLC001", 8));
        fclose(f);
    }
    uint64_t written = nvn_pipe_cache_bytes();
    CHECK(written > 0);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), written);
    flip_byte(path, 8 + 64 + 3);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), 0u);
    flip_byte(path, 8 + 64 + 3);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), written);
    flip_byte(path, 200);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), 0u);
    flip_byte(path, 200);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), written);
    /* A torn file (cut short by a writer that died) is discarded, not read. */
    CHECK_EQ(truncate(path, (off_t)(written / 2)), 0);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), 0u);
    unsetenv("RELIFT_PIPELINE_CACHE");
    nvn_pipe_cache_uuid_for_test(NULL);
    remove(path);
    rm_cache_dir(dir);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipe_cache_is_kept_per_driver_and_a_switch_back_reuses_it)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    char dir[] = "nvn_pipe_drivers_XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    setenv("RELIFT_PIPELINE_CACHE", dir, 1);
    uint8_t a[16] = { 0xa1 }, b[16] = { 0xb2 };
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    /* Driver a fills its cache. */
    nvn_pipe_cache_uuid_for_test(a);
    nvn_pipe_init();
    CHECK(nvn_pipe_graphics(&k) != NULL);
    nvn_pipe_save();
    uint64_t written = nvn_pipe_cache_bytes();
    CHECK(written > 0);
    /* Driver b starts empty and writes its own. */
    nvn_pipe_cache_uuid_for_test(b);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), 0u);
    CHECK(nvn_pipe_graphics(&k) != NULL);
    nvn_pipe_save();
    /* Back to a: its cache is read whole. */
    nvn_pipe_cache_uuid_for_test(a);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), written);
    /* Three more drivers: the newest three folders are kept, and b, used before a, goes first. */
    for (uint8_t i = 1; i <= 3; i++) {
        uint8_t u[16] = { 0xc0, i };
        nvn_pipe_cache_uuid_for_test(u);
        nvn_pipe_init();
        CHECK(nvn_pipe_graphics(&k) != NULL);
        nvn_pipe_save();
        char pa[300], pb[300];
        snprintf(pa, sizeof pa, "%s/a1000000000000000000000000000000/pipeline-cache.bin", dir);
        snprintf(pb, sizeof pb, "%s/b2000000000000000000000000000000/pipeline-cache.bin", dir);
        CHECK_EQ(access(pb, F_OK) == 0, i < 2); /* four folders: b, used least lately, goes */
        CHECK_EQ(access(pa, F_OK) == 0, i < 3); /* then a */
    }
    unsetenv("RELIFT_PIPELINE_CACHE");
    nvn_pipe_cache_uuid_for_test(NULL);
    rm_cache_dir(dir);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

/** @brief The size of the file at path, or -1. */
static long file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

TEST(nvn_pipe_a_launch_after_a_cache_was_read_saves_only_its_own_pipelines)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    char dir[] = "nvn_pipe_play_XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char whole[300], play1[300], play2[300];
    snprintf(whole, sizeof whole, "%s/" ZU "/pipeline-cache.bin", dir);
    snprintf(play1, sizeof play1, "%s/" ZU "/pipeline-play-1.bin", dir);
    snprintf(play2, sizeof play2, "%s/" ZU "/pipeline-play-2.bin", dir);
    setenv("RELIFT_PIPELINE_CACHE", dir, 1);
    nvn_pipe_cache_uuid_for_test(zero_uuid);
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    VkPhysicalDeviceVulkan13Features f13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f13 };
    VK(vkGetPhysicalDeviceFeatures2)(g.phys, &f2);
    bool split = f13.pipelineCreationCacheControl;
    nvn_pipe_key k;
    /* A first launch writes the whole cache. */
    nvn_pipe_init();
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    CHECK(nvn_pipe_graphics(&k) != NULL);
    nvn_pipe_save();
    long w = file_size(whole);
    CHECK(w > 0);
    /* The next launch reads it, and its new pipeline goes to a play file of its own: the whole file is not rewritten. */
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), (uint64_t)w - (8u + 64u + 112u + 8u));
    uint64_t made0, ns, late, lns, made1;
    nvn_pipe_stats(&made0, &ns, &late, &lns);
    /* a stride no earlier run used, so the driver's own disk cache cannot hand the pipeline over */
    make_key(&k, vs, fs, VK_FORMAT_B8G8R8A8_UNORM, 20u + 4u * (uint32_t)((uint64_t)rl_clock_ns() % 400u));
    CHECK(nvn_pipe_graphics(&k) != NULL);
    nvn_pipe_stats(&made1, &ns, &late, &lns);
    nvn_pipe_save();
    if (!split) {
        /* a device without pipelineCreationCacheControl keeps one cache: the whole file was written again */
        CHECK(file_size(whole) >= w);
    } else {
        /* the whole file is never rewritten in play: a pipeline the driver had to compile went to play file 1 */
        CHECK_EQ(file_size(whole), w);
        CHECK(made1 > made0);
        /* At CACHE_PLAY_KEEP play files the next launch merges them, and its first save writes the whole cache (which
         * then holds them) and removes them. */
        for (int i = 1; i <= 16; i++) {
            char to[300], cmd[700];
            snprintf(to, sizeof to, "%s/" ZU "/pipeline-play-%d.bin", dir, i);
            snprintf(cmd, sizeof cmd, "cp '%s' '%s'", whole, to);
            CHECK_EQ(system(cmd), 0);
        }
        nvn_pipe_init();
        nvn_pipe_save();
        CHECK(file_size(whole) > 0);
        CHECK_EQ(file_size(play1), -1L);
        CHECK_EQ(file_size(play2), -1L);
        /* a launch after the fold has a play cache again, numbered past the removed files */
        nvn_pipe_init();
        CHECK_EQ(nvn_pipe_cache_bytes() > 0, true);
    }
    unsetenv("RELIFT_PIPELINE_CACHE");
    nvn_pipe_cache_uuid_for_test(NULL);
    rm_cache_dir(dir);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipe_without_libraries_makes_whole_pipelines_and_warms_no_stage)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    char dir[] = "nvn_pipe_mono_XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    setenv("RELIFT_PIPELINE_MODE", "monolithic", 1);
    setenv("RELIFT_PIPELINE_CACHE", dir, 1);
    nvn_pipe_cache_uuid_for_test(zero_uuid);
    nvn_pipe_init();
    CHECK(!nvn_pipe_uses_libraries());
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    CHECK(!nvn_pipe_warm_vertex(&k));
    CHECK(!nvn_pipe_warm_fragment(&k));
    uint64_t made0, ns, late, lns, made1;
    nvn_pipe_stats(&made0, &ns, &late, &lns);
    CHECK(nvn_pipe_graphics(&k) != NULL);
    nvn_pipe_stats(&made1, &ns, &late, &lns);
    CHECK_EQ(made1 - made0, 1u);
    unsetenv("RELIFT_PIPELINE_MODE");
    unsetenv("RELIFT_PIPELINE_CACHE");
    nvn_pipe_cache_uuid_for_test(NULL);
    nvn_pipe_init();
    char path[300];
    snprintf(path, sizeof path, "%s/" ZU "/pipeline-cache.bin", dir);
    remove(path);
    rm_cache_dir(dir);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipe_records_what_the_game_made_and_reads_it_back_on_the_same_device)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    char dir[] = "nvn_pipe_keys_XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    setenv("RELIFT_PIPELINE_MODE", "monolithic", 1);
    setenv("RELIFT_PIPELINE_CACHE", dir, 1);
    nvn_pipe_cache_uuid_for_test(zero_uuid);
    nvn_pipe_init();
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    k.mods[0] = k.mods[1] = 0;
    const char *keys[5] = { "vertex-program", "fragment-program", NULL, NULL, NULL };
    nvn_pipe_record_graphics(keys, &k);
    nvn_pipe_record_graphics(keys, &k);
    VkSpecializationMapEntry map[1] = { { 3, 0, 4 } };
    uint32_t vals[1] = { 7 };
    nvn_pipe_record_compute("compute-program", 1, map, vals);
    uint32_t wg[3] = { 8, 4, 1 };
    CHECK(nvn_pipe_record_program("compute-program", NVN_STAGE_COMPUTE, wg));
    CHECK(!nvn_pipe_record_program("compute-program", NVN_STAGE_COMPUTE, wg));
    CHECK(!nvn_pipe_record_program("vertex-program", 0, wg));
    nvn_pipe_save();
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_recorded(), 3u);
    const nvn_pipe_rec *a = nvn_pipe_recorded_at(0), *b = nvn_pipe_recorded_at(1), *c = nvn_pipe_recorded_at(2);
    CHECK(c && c->kind == NVN_REC_PROGRAM && c->k.spec[0][0] == 8 && c->k.topology == NVN_STAGE_COMPUTE);
    CHECK(a && b);
    if (a && b) {
        CHECK_EQ(a->kind, NVN_REC_GRAPHICS);
        CHECK(!strcmp(a->keys[0], "vertex-program") && !strcmp(a->keys[1], "fragment-program"));
        CHECK_EQ(a->k.nattr, 1u);
        CHECK(a->k.mods[0] == 0 && a->k.mods[1] == 0);
        CHECK_EQ(b->kind, NVN_REC_COMPUTE);
        CHECK(!strcmp(b->keys[5], "compute-program"));
        CHECK_EQ(b->k.spec[0][0], 7u);
    }
    char path[300];
    snprintf(path, sizeof path, "%s/" ZU "/pipeline-keys.bin", dir);
    flip_byte(path, 8 + 3);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_recorded(), 0u);
    unsetenv("RELIFT_PIPELINE_MODE");
    unsetenv("RELIFT_PIPELINE_CACHE");
    nvn_pipe_cache_uuid_for_test(NULL);
    nvn_pipe_init();
    remove(path);
    snprintf(path, sizeof path, "%s/" ZU "/pipeline-cache.bin", dir);
    remove(path);
    rm_cache_dir(dir);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipelines_compiled_in_play_are_saved_two_seconds_later)
{
    const uint64_t s = 1000000000ull;
    CHECK(!nvn_pipe_save_due(100 * s, 99 * s, 0, false));
    CHECK(!nvn_pipe_save_due(100 * s, 99 * s, 0, true));
    CHECK(nvn_pipe_save_due(200 * s, 100 * s, 0, true));
    CHECK(!nvn_pipe_save_due(101 * s, 100 * s, 100 * s, true));
    CHECK(nvn_pipe_save_due(103 * s, 100 * s, 100 * s, true));
    CHECK(!nvn_pipe_save_due(103 * s, 100 * s, 100 * s, false));
}

TEST(nvn_the_warm_up_makes_the_libraries_a_first_draw_links)
{
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    static nvn_module m;
    memset(&m, 0, sizeof m);
    m.id = 0x1234u << 4;
    m.alpha_test = true;
    nvn_pipe_key k;
    nvn_warm_key(&k, &m, 1u);
    CHECK_EQ(k.sample_mask, st.sample_mask & 1u);
    CHECK_EQ(k.viewport_swizzle, st.viewport_swizzle[0]);
    CHECK_EQ(k.viewport_swizzle, NVN_VIEWPORT_SWIZZLE_IDENTITY);
    CHECK_EQ(k.depth_clamp, st.depth_clamp);
    CHECK_EQ(k.nspec[1u], 1u);
    CHECK_EQ(k.spec_map[1u][0].constantID, ALPHA_FUNC_SPEC);
    CHECK_EQ(k.spec[1u][0], NVN_ALPHA_ALWAYS);
    m.alpha_test = false;
    nvn_warm_key(&k, &m, 0u);
    CHECK_EQ(k.nspec[0u], 0u);
    CHECK(k.mods[0u] == m.id);
}

static nvn_pipe_key g_other_key;
static bool g_other_ok;

static void *make_other(void *arg)
{
    (void)arg;
    g_other_ok = nvn_pipe_warm_fragment(&g_other_key);
    return NULL;
}

TEST(nvn_pipe_a_draw_makes_its_pipeline_while_a_warm_up_thread_makes_another)
{
    nvn_probes probes;
    if (!nvn_vk_probes(&probes))
        return;
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key a;
    make_key(&a, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 24);
    make_key(&g_other_key, vs, fs, VK_FORMAT_R16G16B16A16_SFLOAT, 40);
    g_other_key.sample_mask = 0;
    pthread_t t;
    CHECK_EQ(pthread_create(&t, NULL, make_other, NULL), 0);
    CHECK(nvn_pipe_graphics(&a) != NULL);
    pthread_join(t, NULL);
    CHECK(g_other_ok || !nvn_pipe_uses_libraries());
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

static uint64_t g_quiet_late;

/** @brief A warm-up worker after the warm-up: its compile is made but not late. */
static void *make_quietly(void *arg)
{
    (void)arg;
    nvn_pipe_screen_quiet();
    uint64_t made, ns, late0, late1, lns;
    nvn_pipe_stats(&made, &ns, &late0, &lns);
    g_other_ok = nvn_pipe_warm_fragment(&g_other_key);
    nvn_pipe_stats(&made, &ns, &late1, &lns);
    g_quiet_late = late1 - late0;
    return NULL;
}

TEST(nvn_pipe_only_a_compile_a_draw_waits_for_after_the_warm_up_is_late)
{
    /* The driver's own shader disk cache keeps the late compile from an earlier run and answers the probe for it, so
     * it is turned off before this test's process brings the device up (each test runs in its own child). */
    setenv("__GL_SHADER_DISK_CACHE", "0", 1);
    setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
    nvn_probes probes;
    if (!nvn_vk_probes(&probes) || !nvn_pipe_uses_libraries())
        return;
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_set_warmed(true);
    /* Constants no other test uses, so the driver's cache cannot answer them. */
    nvn_pipe_key a;
    make_key(&g_other_key, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    g_other_key.nspec[1] = 1;
    g_other_key.spec_map[1][0] = (VkSpecializationMapEntry){ 0x7001, 0, 4 };
    g_other_key.spec[1][0] = 0x5eed;
    pthread_t t;
    CHECK_EQ(pthread_create(&t, NULL, make_quietly, NULL), 0);
    pthread_join(t, NULL);
    CHECK(g_other_ok);
    CHECK_EQ(g_quiet_late, 0u);
    a = g_other_key;
    a.spec[1][0] = 0x5eee;
    uint64_t made, ns, late0, late1, lns;
    nvn_pipe_stats(&made, &ns, &late0, &lns);
    CHECK(nvn_pipe_warm_fragment(&a));
    nvn_pipe_stats(&made, &ns, &late1, &lns);
    CHECK_EQ(late1 - late0, 1u);
    nvn_pipe_set_warmed(false);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

#if !defined(__APPLE__)
/**
 * @brief The stage libraries and the linked pipeline of one draw, made in a process of their own with the cache in dir:
 * with save, made cold and the cache written; else, after the warm-up, the count of late compiles they took (or -1).
 */
static int libraries_in_a_process(const char *dir, bool save, uint32_t salt)
{
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid) {
        int st = 0;
        if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st))
            return -1;
        return WEXITSTATUS(st) == 255 ? -1 : WEXITSTATUS(st);
    }
    /* Only the cache this test hands over may answer: the driver's own disk cache is off in the new process. */
    setenv("__GL_SHADER_DISK_CACHE", "0", 1);
    setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
    setenv("RELIFT_PIPELINE_CACHE", dir, 1);
    nvn_probes probes;
    if (!nvn_vk_probes(&probes) || !nvn_pipe_uses_libraries())
        _exit(254);
    nvn_pipe_cache_uuid_for_test(zero_uuid);
    nvn_pipe_init();
    if (!nvn_draw_layouts())
        _exit(255);
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    if (!vs || !fs)
        _exit(255);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    /* Constants no other test uses, so nothing but this test's cache file can know the libraries. */
    k.nspec[1] = 1;
    k.spec_map[1][0] = (VkSpecializationMapEntry){ 0x7002, 0, 4 };
    k.spec[1][0] = salt;
    if (!save && (!nvn_pipe_cache_bytes() || nvn_pipe_recorded()))
        _exit(255);
    nvn_pipe_set_warmed(!save);
    uint64_t made, ns, late0, late1, lns;
    nvn_pipe_stats(&made, &ns, &late0, &lns);
    if (!nvn_pipe_graphics(&k))
        _exit(255);
    nvn_pipe_stats(&made, &ns, &late1, &lns);
    if (save)
        nvn_pipe_save();
    _exit((int)(late1 - late0 < 250 ? late1 - late0 : 250));
}

TEST(nvn_pipe_a_second_process_finds_its_libraries_in_the_cache_file_alone)
{
    char dir[] = "nvn_pipe_procs_XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    uint32_t salt = (uint32_t)getpid() * 2654435761u | 1u;
    int first = libraries_in_a_process(dir, true, salt);
    if (first == 254) {
        rm_cache_dir(dir);
        return;
    }
    CHECK_EQ(first, 0);
    /* The first process made the vertex input, pre-raster, fragment and output libraries and their link cold; the
     * second, warmed, must take every one from the file without a compile. */
    CHECK_EQ(libraries_in_a_process(dir, false, salt), 0);
    rm_cache_dir(dir);
}
#endif

TEST(nvn_a_draw_without_its_exact_library_reads_texture_kinds_at_run_time)
{
    VkSpecializationMapEntry map[3] = { { 0x100, 0, 4 }, { NVN_FETCH_KIND_SPEC, 4, 4 }, { NVN_FETCH_KIND_SPEC + 1, 8, 4 } };
    uint32_t vals[3] = { 2, 1, NVN_KIND_AT_RUN_TIME };
    CHECK(nvn_spec_at_run_time(3, map, vals));
    CHECK_EQ(vals[0], 2u);
    CHECK_EQ(vals[1], NVN_KIND_AT_RUN_TIME);
    CHECK_EQ(vals[2], NVN_KIND_AT_RUN_TIME);
    CHECK(!nvn_spec_at_run_time(3, map, vals));
}
