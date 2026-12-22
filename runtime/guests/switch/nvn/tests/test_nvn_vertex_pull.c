#include "nvn_module.h"
#include "nvn_pipe.h"
#include "nvn_vk.h"
#include "runner.h"

#include <stdlib.h>
#include <string.h>

#include "vertex_pull_fixture.inc"

typedef struct pull_buffer {
    VkBuffer buf;
    VkDeviceMemory memory;
    uint8_t *map;
} pull_buffer;

static bool make_buffer(pull_buffer *b, uint64_t bytes, VkBufferUsageFlags usage)
{
    VkBufferCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes, .usage = usage };
    if (VK(vkCreateBuffer)(g.dev, &ci, NULL, &b->buf) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req;
    VK(vkGetBufferMemoryRequirements)(g.dev, b->buf, &req);
    int32_t type = nvn_vk_mem_type(req.memoryTypeBits,
                                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateFlagsInfo flags = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                        .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                .pNext = usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT ? &flags : NULL,
                                .memoryTypeIndex = (uint32_t)type };
    void *map = NULL;
    if (type < 0 || VK(vkAllocateMemory)(g.dev, &ai, NULL, &b->memory) != VK_SUCCESS ||
        VK(vkBindBufferMemory)(g.dev, b->buf, b->memory, 0) != VK_SUCCESS ||
        VK(vkMapMemory)(g.dev, b->memory, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS)
        return false;
    b->map = map;
    return true;
}

static void free_buffer(pull_buffer *b)
{
    VK(vkUnmapMemory)(g.dev, b->memory);
    VK(vkDestroyBuffer)(g.dev, b->buf, NULL);
    VK(vkFreeMemory)(g.dev, b->memory, NULL);
}

static VkPipeline pipeline(VkPipelineLayout layout, VkShaderModule vs, uint32_t spec, const nvn_pipe_key *key)
{
    VkSpecializationMapEntry entry = { VERTEX_PULL_SPEC + 1, 0, sizeof spec };
    VkSpecializationInfo si = { 1, &entry, sizeof spec, &spec };
    VkPipelineShaderStageCreateInfo shader = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                               .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main",
                                               .pSpecializationInfo = &si };
    VkVertexInputBindingDescription bind = { 0, 0, VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription attr = { 1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0 };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                                .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &bind,
                                                .vertexAttributeDescriptionCount = 1, .pVertexAttributeDescriptions = &attr };
    nvn_divisor_state rates;
    if (key && !nvn_vertex_input(key, &rates, &vi))
        return NULL;
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  .topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .rasterizerDiscardEnable = VK_TRUE, .lineWidth = 1 };
    VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    VkGraphicsPipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering,
                                        .stageCount = 1, .pStages = &shader, .pVertexInputState = &vi,
                                        .pInputAssemblyState = &ia, .pRasterizationState = &rs, .layout = layout };
    VkPipeline p = NULL;
    return VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &ci, NULL, &p) == VK_SUCCESS ? p : NULL;
}

static bool sample_vertices(replay *r, VkPipelineLayout layout, VkPipeline p, VkBuffer v, VkBuffer indices,
                            VkBuffer xfb, const uint32_t push[32], uint32_t count, int32_t base, uint32_t instances)
{
    if (!nvn_vk_begin(r))
        return false;
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                           .renderArea = { .extent = { 1, 1 } }, .layerCount = 1 };
    VkDeviceSize offset = 0, size = count * instances * 16;
    VK(vkCmdPushConstants)(g.cb, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 128, push);
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    VK(vkCmdBindVertexBuffers)(g.cb, 0, 1, &v, &offset);
    VK(vkCmdBeginRendering)(g.cb, &ri);
    g.bind_xfb(g.cb, 0, 1, &xfb, &offset, &size);
    g.begin_xfb(g.cb, 0, 0, NULL, NULL);
    if (indices) {
        VK(vkCmdBindIndexBuffer)(g.cb, indices, 0, VK_INDEX_TYPE_UINT32);
        VK(vkCmdDrawIndexed)(g.cb, count, instances, 0, base, push[19]);
    }
    else
        VK(vkCmdDraw)(g.cb, count, instances, (uint32_t)base, push[19]);
    g.end_xfb(g.cb, 0, 0, NULL, NULL);
    VK(vkCmdEndRendering)(g.cb);
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                           .srcAccessMask = (VkAccessFlags)0x02000000u, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VK(vkCmdPipelineBarrier)(g.cb, (VkPipelineStageFlags)0x01000000u, VK_PIPELINE_STAGE_HOST_BIT, 0,
                             1, &mb, 0, NULL, 0, NULL);
    return nvn_vk_flush(r);
}

TEST(nvn_bounded_vertex_pulls_match_cpu_expansion)
{
    if (!T_NEED_NVN_READY())
        return;
    if (!T_NEED_FEATURE("buffer device address", g.bda) ||
        !T_NEED_FEATURE("native transform feedback", g.transform_feedback))
        return;
    VkPhysicalDeviceFeatures features;
    VK(vkGetPhysicalDeviceFeatures)(g.phys, &features);
    const uint32_t *words = features.shaderInt64 ? vertex_pull_wide : vertex_pull_pair;
    size_t bytes = features.shaderInt64 ? sizeof vertex_pull_wide : sizeof vertex_pull_pair;
    VkShaderModuleCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = bytes, .pCode = words };
    VkShaderModule vs = NULL;
    CHECK_EQ(VK(vkCreateShaderModule)(g.dev, &si, NULL, &vs), VK_SUCCESS);
    VkPushConstantRange range = { VK_SHADER_STAGE_VERTEX_BIT, 0, 128 };
    VkPipelineLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .pushConstantRangeCount = 1, .pPushConstantRanges = &range };
    VkPipelineLayout layout = NULL;
    CHECK_EQ(VK(vkCreatePipelineLayout)(g.dev, &li, NULL, &layout), VK_SUCCESS);
    pull_buffer source = { 0 }, out = { 0 }, indices = { 0 };
    CHECK(make_buffer(&source, 256, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT));
    CHECK(make_buffer(&out, 256, NVN_BUFFER_USAGE_XFB));
    uint32_t order[] = { 2, 0, 1, 3, UINT32_MAX };
    CHECK(make_buffer(&indices, sizeof order, VK_BUFFER_USAGE_INDEX_BUFFER_BIT));
    memcpy(indices.map, order, sizeof order);
    VkBufferDeviceAddressInfo address = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = source.buf };
    uint64_t addr = VK(vkGetBufferDeviceAddress)(g.dev, &address);
    CHECK(addr && !(addr % 4));
    static const VkFormat formats[] = {
        VK_FORMAT_R8_UINT, VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8_SINT,
        VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_SINT,
        VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SINT,
        VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SINT,
        VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32_SINT,
        VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32_SINT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT,
        VK_FORMAT_A2B10G10R10_UINT_PACK32,
    };
    enum { STRIDE = 21, FIRST = 3, LENGTH = 64 };
    uint32_t push[32] = { 0 };
    static rl_ctx c;
    replay r = { .c = &c };
    for (unsigned i = 0; i < sizeof formats / sizeof formats[0]; ++i) {
        unsigned slot = i % VERTEX_PULL_SLOTS;
        memset(push, 0, sizeof push);
        uint32_t *range_words = &push[PUSH_VERTEX_RANGES / 4 + 4 * slot];
        range_words[0] = (uint32_t)addr;
        range_words[1] = (uint32_t)(addr >> 32);
        range_words[2] = STRIDE;
        range_words[3] = LENGTH;
        uint32_t spec = nvn_vertex_pull_spec(formats[i], slot, FIRST);
        CHECK(spec);
        memset(source.map, 0xdd, 256);
        bool packed = (spec & (1u << 9)) != 0;
        unsigned n = spec & 7u, elem = 1u << (spec >> 3 & 3u);
        bool sign = (spec & (1u << 5)) != 0;
        for (unsigned vertex = 0; vertex < 3; ++vertex) {
            uint8_t *at = source.map + FIRST + STRIDE * vertex;
            uint32_t packed_word = 0;
            for (unsigned component = 0; component < n; ++component) {
                unsigned bits = packed ? (component == 3 ? 2u : 10u) : 8 * elem;
                uint32_t top = 1u << (bits - 1), mask = top | (top - 1);
                uint32_t value = vertex == 0 ? (sign ? top : 0) : vertex == 1 ? (sign ? top - 1 : mask) :
                    (0x7f800001u ^ (0x253f289bu * component)) & mask;
                if (packed)
                    packed_word |= value << (10 * component);
                else
                    for (unsigned byte = 0; byte < elem; ++byte)
                        at[elem * component + byte] = (uint8_t)(value >> (8 * byte));
            }
            if (packed)
                rl_st32(at, 0, packed_word);
        }
        VkPipeline p = pipeline(layout, vs, spec, NULL);
        CHECK(p);
        uint32_t want[20] = { [15] = 1, [19] = 1 };
        uint32_t linear[12];
        nvn_expand_integer(source.map + FIRST, STRIDE, formats[i], 3, linear);
        for (unsigned j = 0; j < 3; ++j)
            memcpy(want + 4 * j, linear + 4 * order[j], 16);
        memset(out.map, 0xcc, sizeof want);
        CHECK(sample_vertices(&r, layout, p, source.buf, indices.buf, out.buf, push, 5, 0, 1));
        for (uint32_t j = 0; j < 20; ++j)
            CHECK_EQ(rl_ld32(out.map, 4u * j), want[j]);
        CHECK(sample_vertices(&r, layout, p, source.buf, indices.buf, out.buf, push, 3, -1, 1));
        CHECK(!memcmp(out.map, linear + 4, 16));
        CHECK(!memcmp(out.map + 32, linear, 16));
        CHECK(sample_vertices(&r, layout, p, source.buf, NULL, out.buf, push, 2, 1, 1));
        CHECK(!memcmp(out.map, linear + 4, 32));
        for (uint32_t divisor = 1; divisor <= 3; ++divisor) {
            push[16 + slot] = divisor;
            push[19] = 1;
            for (unsigned indexed = 0; indexed < 2; ++indexed) {
                memset(out.map, 0xcc, 256);
                CHECK(sample_vertices(&r, layout, p, source.buf, indexed ? indices.buf : NULL, out.buf, push,
                                      2, 1, 2 * divisor));
                for (unsigned j = 0; j < 4 * divisor; ++j)
                    CHECK(!memcmp(out.map + 16 * j, linear + 4 * (1 + j / 2 / divisor), 16));
            }
        }
        VK(vkDestroyPipeline)(g.dev, p, NULL);
    }
    printf("  bounded vertex fetch: %zu formats, three CPU-identical indices and two out of range each\n",
           sizeof formats / sizeof formats[0]);
    printf("  vertex divisor limit %u, nonzero first instance %u\n", g.max_vertex_divisor, g.divisor_first_instance);
    for (uint32_t format = 0; format < 2; ++format) {
        for (uint32_t div = 2; div <= 3 && div <= g.max_vertex_divisor; ++div) {
            nvn_pipe_key key = { .nbind = 1, .nattr = 1 };
            key.attr[0] = (VkVertexInputAttributeDescription){ 1, 0,
                format ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R32_SFLOAT, 0 };
            key.bind[0] = (nvn_vertex_binding){ 0, 4, div };
            uint32_t base = g.divisor_first_instance ? 2 : 0;
            nvn_vertex_divisors(&key, base, false);
            CHECK_EQ(key.nint, 0);
            CHECK_EQ(key.bind[0].divisor, div);
            VkPipeline p = pipeline(layout, vs, 0, &key);
            CHECK(p);
            memset(push, 0, sizeof push);
            push[19] = base;
            for (uint32_t i = 0; i < 5; ++i)
                rl_st32(source.map, 4 * i, format ? 0xffu << (8 * (i % 4)) : 0x3f000001u + 0x101u * i);
            CHECK(sample_vertices(&r, layout, p, source.buf, indices.buf, out.buf, push, 2, 1, 6));
            for (uint32_t i = 0; i < 12; ++i) {
                uint32_t index = base + i / 2 / div;
                for (uint32_t j = 0; j < 4; ++j) {
                    uint32_t expected = format ? (j == index % 4 ? 0x3f800000u : 0) :
                        j == 0 ? 0x3f000001u + 0x101u * index : j == 3 ? 0x3f800000u : 0;
                    CHECK_EQ(rl_ld32(out.map, 16 * i + 4 * j), expected);
                }
            }
            VK(vkDestroyPipeline)(g.dev, p, NULL);
        }
    }
    free_buffer(&indices);
    free_buffer(&out);
    free_buffer(&source);
    VK(vkDestroyPipelineLayout)(g.dev, layout, NULL);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
}