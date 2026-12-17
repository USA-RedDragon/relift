/**
 * @file test_nvn_mesh_count.c
 * @brief Check the count buffer actually passed to vkCmdDrawMeshTasksIndirectCountEXT (VUID 02717).
 */
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "runner.h"

#include <stdio.h>
#include <string.h>

/* Intercept the draw so even the unfixed path never submits an invalid Vulkan command. */
static VkBuffer count_buffer;
static VkDeviceSize count_offset;

static void capture_count(VkCommandBuffer cb, VkBuffer commands, VkDeviceSize offset, VkBuffer counts,
                          VkDeviceSize count_at, uint32_t max, uint32_t stride)
{
    (void)cb;
    (void)commands;
    (void)offset;
    (void)max;
    (void)stride;
    count_buffer = counts;
    count_offset = count_at;
}

TEST(nvn_mesh_grid_indirect_stored_count)
{
    if (!nvn_vk_ready() || !g.mesh_shader) {
        printf("  skipped: no mesh shader support\n");
        return;
    }
    const struct { uint32_t raw, max, limit, expected; } cases[] = {
        { 7, 6, 6, 6 }, { 7, 4, 6, 4 }, { 7, 6, 5, 5 }, { 2, 6, 6, 2 }, { 0, 6, 6, 0 },
    };
    replay r = { 0 };
    staging src, dst;
    const uint32_t bytes = 6 * 16;
    CHECK(nvn_vk_staging_new(&src, bytes + 4));
    CHECK(nvn_vk_readback_new(&dst, 8));
    uint32_t saved_limit = g.max_draw_indirect;
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        CHECK(nvn_vk_begin(&r));
        VK(vkCmdFillBuffer)(g.cb, src.buf, 0, bytes, 1);
        VK(vkCmdFillBuffer)(g.cb, src.buf, bytes, 4, cases[i].raw);
        nvn_mesh_ind ind = { .grid = true, .src = src.buf, .max = cases[i].max, .stride = 16,
                             .cnt = src.buf, .cnt_off = bytes };
        g.max_draw_indirect = cases[i].limit;
        CHECK(nvn_mesh_ind_convert(g.cb, &ind));
        void (*saved_draw)(VkCommandBuffer, VkBuffer, VkDeviceSize, VkBuffer, VkDeviceSize, uint32_t, uint32_t) =
            g.draw_mesh_indirect_count;
        count_buffer = NULL;
        g.draw_mesh_indirect_count = capture_count;
        nvn_mesh_ind_draw(g.cb, &ind);
        g.draw_mesh_indirect_count = saved_draw;
        g.max_draw_indirect = saved_limit;
        CHECK(count_buffer && count_buffer != src.buf);
        VK(vkCmdCopyBuffer)(g.cb, count_buffer, dst.buf, 1, &(VkBufferCopy){ count_offset, 0, 4 });
        VK(vkCmdCopyBuffer)(g.cb, src.buf, dst.buf, 1, &(VkBufferCopy){ bytes, 4, 4 });
        CHECK(nvn_vk_flush(&r));
        uint32_t result[2];
        memcpy(result, dst.map, sizeof result);
        printf("  count raw=%u max=%u limit=%u stored=%u\n", cases[i].raw, cases[i].max, cases[i].limit, result[0]);
        CHECK_EQ(result[0], cases[i].expected);
        CHECK_EQ(result[1], cases[i].raw);
    }
    nvn_vk_staging_free(&src);
    nvn_vk_staging_free(&dst);
}
