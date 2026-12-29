/**
 * @file test_nvn_pipe.c
 * @brief Pipelines of the NVN2 layer: specialization constants are laid out
 * in id order, libraries are made once per stage and reused by every pipeline
 * that links them, and the persistent cache is read back only when its header
 * matches the device, the driver and the shader table.
 */
#include "nvn_depth.h"
#include "nvn_pipe.h"
#include "nvn_crumb.h"
#include "nvn_module.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"
#include "gdbstub.h"

#include "core.h"
#include <relift/camfind.h>

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <time.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#if !defined(__APPLE__)
#include <sys/wait.h>
#endif
#include <unistd.h>
#include <limits.h>

/** @brief The cache folder name the tests pick (nvn_pipe_cache_uuid_for_test with zero bytes). */
#define ZU "00000000000000000000000000000000"
static const uint8_t zero_uuid[16];

static _Atomic bool gate_busy, gate_release;

static void *gate_busy_background(void *arg)
{
    (void)arg;
    nvn_pipe_screen_quiet();
    nvn_gate_enter();
    atomic_store(&gate_busy, true);
    for (unsigned i = 0; i < 1000 && !atomic_load(&gate_release); i++) {
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    nvn_gate_leave();
    return NULL;
}

TEST(nvn_demand_compile_does_not_wait_for_a_background_slot)
{
    nvn_gate_src src = { 0 };
    nvn_gate_init(&src, 1, 0);
    atomic_store(&gate_busy, false);
    atomic_store(&gate_release, false);
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, gate_busy_background, NULL), 0);
    while (!atomic_load(&gate_busy))
        sched_yield();
    nvn_gate_enter();
    atomic_store(&gate_release, true);
    nvn_gate_leave();
    pthread_join(worker, NULL);
    CHECK_EQ(nvn_gate_high_water(), 2u);
    nvn_gate_init(NULL, 8, 0);
}

/** @brief A 64-wide default with a selectable wave32 must run the subgroup translation at 32, not the default. */
TEST(nvn_pipe_pins_the_translated_warp_size_on_each_supported_stage)
{
    VkPhysicalDeviceVulkan13Features f = { .subgroupSizeControl = true, .computeFullSubgroups = true };
    VkPhysicalDeviceVulkan13Properties p = { .minSubgroupSize = 32, .maxSubgroupSize = 64,
                                             .requiredSubgroupSizeStages = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT |
                                                                           VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT };
    nvn_subgroup_policy policy = nvn_subgroup_select(&f, &p, VK_SHADER_STAGE_ALL);
    for (uint32_t bit = 1; bit <= VK_SHADER_STAGE_MESH_BIT_EXT; bit <<= 1) {
        VkPipelineShaderStageCreateInfo s = nvn_pipe_stage(policy, (VkShaderStageFlagBits)bit, NULL, NULL);
        const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *size = s.pNext;
        if (!(p.requiredSubgroupSizeStages & bit)) {
            CHECK(!size);
            continue;
        }
        CHECK(size);
        if (size) {
            CHECK_EQ(size->sType, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO);
            CHECK_EQ(size->requiredSubgroupSize, 32u);
        }
    }
    f.computeFullSubgroups = false;
    policy = nvn_subgroup_select(&f, &p, VK_SHADER_STAGE_ALL);
    CHECK_EQ(nvn_subgroup_required(policy, VK_SHADER_STAGE_COMPUTE_BIT), 0u);
    f.subgroupSizeControl = false;
    CHECK_EQ(nvn_subgroup_select(&f, &p, VK_SHADER_STAGE_ALL).required, 0u);
    f.subgroupSizeControl = true;
    p.maxSubgroupSize = 32;
    policy = nvn_subgroup_select(&f, &p, VK_SHADER_STAGE_ALL);
    CHECK(!nvn_pipe_stage(policy, VK_SHADER_STAGE_FRAGMENT_BIT, NULL, NULL).pNext);
}

TEST(nvn_pipe_requests_the_smallest_legal_wide_subgroup_on_supported_stages)
{
    VkPhysicalDeviceVulkan13Features f = { .subgroupSizeControl = true, .computeFullSubgroups = true };
    VkPhysicalDeviceVulkan13Properties p = {
        .minSubgroupSize = 64, .maxSubgroupSize = 128,
        .requiredSubgroupSizeStages = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT,
        .maxComputeWorkgroupSubgroups = 16,
    };
    nvn_subgroup_policy required = nvn_subgroup_select(&f, &p, VK_SHADER_STAGE_ALL);
    const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *compute =
        nvn_pipe_stage(required, VK_SHADER_STAGE_COMPUTE_BIT, NULL, NULL).pNext;
    const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *frag =
        nvn_pipe_stage(required, VK_SHADER_STAGE_FRAGMENT_BIT, NULL, NULL).pNext;
    CHECK_EQ(compute ? compute->requiredSubgroupSize : 0, 64u);
    CHECK_EQ(frag ? frag->requiredSubgroupSize : 0, 64u);
    CHECK(!nvn_pipe_stage(required, VK_SHADER_STAGE_VERTEX_BIT, NULL, NULL).pNext);
    CHECK_EQ(nvn_subgroup_reject_wide(required, VK_SHADER_STAGE_COMPUTE_BIT, 1024, &p), 0u);
    CHECK_EQ(nvn_subgroup_reject_wide(required, VK_SHADER_STAGE_COMPUTE_BIT, 1025, &p),
             VK_SHADER_STAGE_COMPUTE_BIT);
    CHECK_EQ(nvn_subgroup_reject_wide(required, VK_SHADER_STAGE_COMPUTE_BIT, 0, &p), VK_SHADER_STAGE_COMPUTE_BIT);
    required = nvn_subgroup_select(&f, &p, VK_SHADER_STAGE_FRAGMENT_BIT);
    CHECK(!nvn_pipe_stage(required, VK_SHADER_STAGE_COMPUTE_BIT, NULL, NULL).pNext);
    p.minSubgroupSize = p.maxSubgroupSize = 128;
    required = nvn_subgroup_select(&f, &p, VK_SHADER_STAGE_ALL);
    CHECK(!nvn_pipe_stage(required, VK_SHADER_STAGE_COMPUTE_BIT, NULL, NULL).pNext);
}

TEST(nvn_pixld_count_independent_of_alpha_to_coverage)
{
    static nvn_module frag;
    frag.pixld_count = true;
    nvn_pipe_key k = { .samples = 2, .raster_samples = 4 };
    CHECK_EQ(nvn_draw_a2c_spec_for_test(NULL, &frag, &k), RL_OK);
    CHECK_EQ(k.nspec[1], 1u);
    CHECK_EQ(k.spec_map[1][0].constantID, 0x403u);
    CHECK_EQ(k.spec[1][0], 4u);
}

TEST(nvn_alpha_to_coverage_uses_raster_samples_over_one_color_sample)
{
    nvn_pipe_key k = { .raster_samples = 4 };
    CHECK(nvn_pipe_a2c(&k, true, false));
    CHECK_EQ(k.alpha_to_coverage, 4u);
    static nvn_module frag;
    frag.a2c = true;
    replay r = { 0 };
    CHECK_EQ(nvn_draw_a2c_spec_for_test(&r, &frag, &k), RL_OK);
    CHECK_EQ(k.nspec[1], 1u);
    CHECK_EQ(k.spec[1][0], 4u);
    CHECK(nvn_pipe_a2c(&k, true, true));
    CHECK_EQ(k.alpha_to_coverage, 4u | NVN_A2C_DITHER);
    k.raster_samples = 0;
    CHECK(!nvn_pipe_a2c(&k, true, false));
    CHECK(nvn_pipe_a2c(&k, true, true));
    CHECK_EQ(k.alpha_to_coverage, 1u | NVN_A2C_DITHER);
    CHECK(nvn_pipe_a2c(&k, false, false));
    CHECK_EQ(k.alpha_to_coverage, 0u);
}

TEST(nvn_sample_location_grid_preserves_alternating_pixel_phases)
{
    nvn_pipe_key k = { .samples = 4, .has_locations = 2 };
    for (unsigned i = 0; i < 16; i++)
        k.locations[i] = (uint8_t)((i / 4) * 0x40 + (i % 4) * 2 + 1);
    VkSampleLocationEXT loc[16];
    VkSampleLocationsInfoEXT info = nvn_pipe_locations(&k, loc);
    CHECK_EQ(info.sampleLocationsPerPixel, 4u);
    CHECK_EQ(info.sampleLocationGridSize.width, 2u);
    CHECK_EQ(info.sampleLocationGridSize.height, 2u);
    CHECK_EQ(info.sampleLocationsCount, 16u);
    for (unsigned i = 0; i < 16; i++) {
        CHECK(info.pSampleLocations[i].x == (float)(2 * (i % 4) + 1) / 16.0f);
        CHECK(info.pSampleLocations[i].y == (float)(i / 4) / 4.0f);
    }
    k.has_locations = 1;
    info = nvn_pipe_locations(&k, loc);
    CHECK_EQ(info.sampleLocationsCount, 4u);
    CHECK_EQ(info.sampleLocationGridSize.width, 1u);
    CHECK_EQ(info.sampleLocationGridSize.height, 1u);
    k.samples = 0;
    k.raster_samples = 4;
    info = nvn_pipe_locations(&k, loc);
    CHECK_EQ(info.sampleLocationsPerPixel, 4u);
    CHECK_EQ(info.sampleLocationsCount, 4u);
}

/** @brief Removes a test's cache folder: its driver folders, their files, then the folder. */
static void rm_cache_dir(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        char sub[PATH_MAX + 256];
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

/** @brief Minimal patch stages for pipeline creation only: layout(vertices=3) out; void main() {} */
static const uint32_t tesc_spv[] = {
    0x07230203, 0x00010000, 0x0008000b, 0x00000006, 0x00000000, 0x00020011, 0x00000003, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0005000f, 0x00000001, 0x00000004, 0x6e69616d, 0x00000000, 0x00040010, 0x00000004, 0x0000001a,
    0x00000003, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00050036, 0x00000002,
    0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x000100fd, 0x00010038,
};

/** @brief Triangles, equal spacing, CCW; writes vec4(1) to position and the fragment color input. */
static const uint32_t tese_spv[] = {
    0x07230203, 0x00010000, 0x0008000b, 0x00000015, 0x00000000, 0x00020011, 0x00000003, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0007000f, 0x00000002, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000d, 0x00000011, 0x00030010,
    0x00000004, 0x00000016, 0x00030010, 0x00000004, 0x00000001, 0x00030010, 0x00000004, 0x00000005,
    0x00030047, 0x0000000b, 0x00000002, 0x00050048, 0x0000000b, 0x00000000, 0x0000000b, 0x00000000,
    0x00050048, 0x0000000b, 0x00000001, 0x0000000b, 0x00000001, 0x00050048, 0x0000000b, 0x00000002,
    0x0000000b, 0x00000003, 0x00050048, 0x0000000b, 0x00000003, 0x0000000b, 0x00000004, 0x00040047,
    0x00000011, 0x0000001e, 0x00000000, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002,
    0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040015,
    0x00000008, 0x00000020, 0x00000000, 0x0004002b, 0x00000008, 0x00000009, 0x00000001, 0x0004001c,
    0x0000000a, 0x00000006, 0x00000009, 0x0006001e, 0x0000000b, 0x00000007, 0x00000006, 0x0000000a,
    0x0000000a, 0x00040020, 0x0000000c, 0x00000003, 0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d,
    0x00000003, 0x00040015, 0x0000000e, 0x00000020, 0x00000001, 0x0004002b, 0x0000000e, 0x0000000f,
    0x00000000, 0x00040020, 0x00000010, 0x00000003, 0x00000007, 0x0004003b, 0x00000010, 0x00000011,
    0x00000003, 0x0004002b, 0x00000006, 0x00000012, 0x3f800000, 0x0007002c, 0x00000007, 0x00000013,
    0x00000012, 0x00000012, 0x00000012, 0x00000012, 0x00050036, 0x00000002, 0x00000004, 0x00000000,
    0x00000003, 0x000200f8, 0x00000005, 0x0003003e, 0x00000011, 0x00000013, 0x00050041, 0x00000010,
    0x00000014, 0x0000000d, 0x0000000f, 0x0003003e, 0x00000014, 0x00000013, 0x000100fd, 0x00010038,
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
    k->viewport_swizzle = NVN_VIEWPORT_SWIZZLE_IDENTITY;
    k->topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    k->nattr = 1;
    k->nbind = 1;
    k->attr[0] = (VkVertexInputAttributeDescription){ 0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0 };
    k->bind[0] = (nvn_vertex_binding){ 0, stride, 0 };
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

/* A draw with alpha to coverage whose fragment program writes no alpha to render target 0 has no coverage to compute:
 * every sample is drawn, the draw goes on. */
TEST(nvn_a2c_with_a_program_that_writes_no_alpha_draws_every_sample)
{
    static nvn_module frag;
    memset(&frag, 0, sizeof frag);
    snprintf(frag.key, sizeof frag.key, "a2cnoalpha");
    nvn_pipe_key k;
    memset(&k, 0, sizeof k);
    k.alpha_to_coverage = 16;
    replay r;
    memset(&r, 0, sizeof r);
    CHECK_EQ(nvn_draw_a2c_spec_for_test(&r, &frag, &k), RL_OK);
    CHECK_EQ(k.alpha_to_coverage, 0u);
    CHECK_EQ(k.nspec[1], 0u);
}

/* RDNA GPUs have no D24S8: the console's 24-bit depth with stencil takes D32 float with stencil there. */
TEST(nvn_depth24_stencil8_takes_d32_where_the_device_has_no_d24s8)
{
    const VkFormatFeatureFlags both = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    CHECK_EQ(nvn_vk_depth24_pick(both), VK_FORMAT_D24_UNORM_S8_UINT);
    CHECK_EQ(nvn_vk_depth24_pick(0), VK_FORMAT_D32_SFLOAT_S8_UINT);
    CHECK_EQ(nvn_vk_depth24_pick(VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT), VK_FORMAT_D32_SFLOAT_S8_UINT);
}

/**
 * A fragment program that computes alpha to coverage declares gl_SampleMask, which Vulkan leaves undefined where it is
 * not stored. An undefined mask can discard every sample on RADV. A draw without alpha to coverage stores all ones.
 */
TEST(nvn_a2c_spec_stores_the_full_mask_without_alpha_to_coverage)
{
    CHECK_EQ(nvn_a2c_spec_value(0, false), NVN_A2C_FULL);
    CHECK_EQ(nvn_a2c_spec_value(4 | NVN_A2C_DITHER, false), 4u | NVN_A2C_DITHER);
    CHECK_EQ(nvn_a2c_spec_value(4 | NVN_A2C_DITHER, true), 0u);
    CHECK_EQ(nvn_a2c_spec_value(16, false), 16u);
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

/**
 * A task program, and a mesh program without one, have the vertex type in their SPH, and only their GLSLC control
 * section's stage byte says otherwise: the warm-up took them for vertex programs and made pre-raster libraries the
 * driver refused (VkResult -13; the validation layer names VUID-...-pName-00707).
 */
TEST(nvn_program_stage_takes_task_and_mesh_from_the_control_section)
{
    uint8_t mem[0x200];
    memset(mem, 0, sizeof mem);
    uint32_t sph = 1u | 4u << 5 | 1u << 10;
    memcpy(mem, &sph, 4);
    CHECK_EQ(nvn_shader_stage(mem, 0), 0);
    CHECK_EQ(nvn_program_stage(mem, 0, 0), 0);
    CHECK_EQ(nvn_program_stage(mem, 0, 0x100), 0);
    mem[0x100 + NVN_GLSLC_STAGE_BYTE] = NVN_STAGE_TASK;
    CHECK_EQ(nvn_program_stage(mem, 0, 0x100), (int)NVN_STAGE_TASK);
    mem[0x100 + NVN_GLSLC_STAGE_BYTE] = NVN_STAGE_MESH;
    CHECK_EQ(nvn_program_stage(mem, 0, 0x100), (int)NVN_STAGE_MESH);
    sph = 1u | 4u << 5 | 3u << 10;
    memcpy(mem, &sph, 4);
    CHECK_EQ(nvn_program_stage(mem, 0, 0x100), (int)NVN_STAGE_MESH);
    mem[0x100 + NVN_GLSLC_STAGE_BYTE] = 4;
    CHECK_EQ(nvn_program_stage(mem, 0, 0x100), 4);
}

TEST(nvn_pipe_libraries_are_made_once_and_linked_by_every_pipeline)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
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

TEST(nvn_pipe_reuses_a_warmed_runtime_kind_library_without_another_driver_call)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        return;
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    k.nspec[1] = 1;
    k.spec_map[1][0] = (VkSpecializationMapEntry){ NVN_FETCH_KIND_SPEC, 0, 4 };
    k.spec[1][0] = NVN_KIND_AT_RUN_TIME;
    CHECK(nvn_pipe_warm_fragment(&k));
    uint64_t before, after, ns, late, lns;
    nvn_pipe_stats(&before, &ns, &late, &lns);
    CHECK(nvn_pipe_graphics(&k) != NULL);
    nvn_pipe_stats(&after, &ns, &late, &lns);
    /* Vertex input, pre-raster, fragment output and link only. */
    CHECK_EQ(after - before, 4u);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipe_recorded_fallback_handles_are_bounded)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        return;
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    k.nspec[1] = 2;
    k.spec_map[1][0] = (VkSpecializationMapEntry){ 0x400, 0, 4 };
    k.spec_map[1][1] = (VkSpecializationMapEntry){ NVN_FETCH_KIND_SPEC, 4, 4 };
    k.spec[1][1] = NVN_KIND_AT_RUN_TIME;
    uint32_t before, after, graphics, compute;
    nvn_pipe_held(&before, &graphics, &compute);
    for (unsigned i = 0; i < 130; i++) {
        k.spec[1][0] = i;
        CHECK(nvn_pipe_cache_fragment(&k));
    }
    nvn_pipe_held(&after, &graphics, &compute);
    CHECK_EQ(after, before);
    for (unsigned i = 0; i < 130; i++) {
        k.spec[1][0] = i;
        CHECK(nvn_pipe_warm_fragment(&k));
        CHECK(nvn_pipe_warm_fragment(&k));
    }
    nvn_pipe_held(&after, &graphics, &compute);
    CHECK_EQ(after - before, 128u);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipe_depth_clamp_toggles_share_one_pre_raster_library)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        return;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT dyn = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT
    };
    VkPhysicalDeviceFeatures2 query = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &dyn };
    VK(vkGetPhysicalDeviceFeatures2)(g.phys, &query);
    if (!T_NEED_FEATURE("depth clamp and dynamic depth clamp enable",
                        query.features.depthClamp && dyn.extendedDynamicState3DepthClampEnable))
        return;
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key off;
    make_key(&off, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    off.depth_clamp = 0;
    nvn_pipe_key on = off;
    on.depth_clamp = 1;
    uint32_t before, after, graphics, compute;
    nvn_pipe_held(&before, &graphics, &compute);
    VkPipeline first = nvn_pipe_graphics(&off);
    CHECK(first);
    VkPipeline second = nvn_pipe_graphics(&on);
    CHECK(second);
    nvn_pipe_held(&after, &graphics, &compute);
    /* One each: input, pre-raster, fragment and output. */
    CHECK_EQ(after - before, 4u);
    CHECK(first == second);
    replay r = { 0 };
    CHECK(nvn_vk_begin(&r));
    nvn_dyn_reset();
    nvn_pipe_set_dynamic(g.cb, &off);
    nvn_pipe_set_dynamic(g.cb, &on);
    nvn_pipe_set_dynamic(g.cb, &off);
    CHECK(nvn_vk_flush(&r));
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipe_native_coverage_reuses_the_warm_fragment_library_with_dynamic_state)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        return;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT dyn = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT
    };
    VkPhysicalDeviceFeatures2 query = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &dyn };
    VK(vkGetPhysicalDeviceFeatures2)(g.phys, &query);
    if (!T_NEED_FEATURE("dynamic alpha-to-coverage enable", dyn.extendedDynamicState3AlphaToCoverageEnable))
        return;
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key off;
    make_key(&off, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    nvn_module frag = { .a2c = true };
    nvn_pipe_key on = off;
    on.alpha_to_coverage = NVN_A2C_DITHER | 1u;
    /* Exercise native dither selection even on a software test device. */
    bool nvidia = g.nvidia;
    g.nvidia = true;
    CHECK_EQ(nvn_draw_a2c_spec_for_test(NULL, &frag, &off), RL_OK);
    CHECK_EQ(nvn_draw_a2c_spec_for_test(NULL, &frag, &on), RL_OK);
    VkPipeline ready = nvn_pipe_graphics(&off);
    CHECK(ready);
    VkPipeline covered = nvn_pipe_graphics(&on);
    replay r = { 0 };
    CHECK(nvn_vk_begin(&r));
    nvn_dyn_reset();
    nvn_pipe_set_dynamic(g.cb, &off);
    nvn_pipe_set_dynamic(g.cb, &on);
    nvn_pipe_set_dynamic(g.cb, &off);
    CHECK(nvn_vk_flush(&r));
    g.nvidia = nvidia;
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
    CHECK(covered == ready);
    CHECK_EQ(on.nspec[1], off.nspec[1]);
    CHECK_EQ(on.spec[1][0], NVN_A2C_FULL);
}

static PFN_vkCreateGraphicsPipelines real_create;
static pthread_t replay_thread;
static unsigned fragment_makes, replay_makes, replay_calls;
static pthread_mutex_t arrivals_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t arrivals_cv = PTHREAD_COND_INITIALIZER;
static unsigned arrivals;
static bool check_overlap, overlap;

/** Count successful fragment library builds, not cache probes or pipeline links. */
static VkResult track_create(VkDevice dev, VkPipelineCache cache, uint32_t count,
                             const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *alloc, VkPipeline *out)
{
    if (pthread_equal(pthread_self(), replay_thread))
        replay_calls++;
    VkResult result = real_create(dev, cache, count, ci, alloc, out);
    for (uint32_t i = 0; result == VK_SUCCESS && i < count; i++) {
        const VkGraphicsPipelineLibraryCreateInfoEXT *lib = ci[i].pNext;
        if (lib && lib->sType == VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT &&
            lib->flags == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT) {
            __atomic_fetch_add(&fragment_makes, 1, __ATOMIC_RELAXED);
            if (check_overlap) {
                pthread_mutex_lock(&arrivals_lock);
                struct timespec limit;
                clock_gettime(CLOCK_REALTIME, &limit);
                limit.tv_sec += 2;
                if (++arrivals == 1) {
                    while (arrivals < 2 && !pthread_cond_timedwait(&arrivals_cv, &arrivals_lock, &limit)) {
                    }
                    overlap = arrivals >= 2;
                }
                pthread_cond_broadcast(&arrivals_cv);
                pthread_mutex_unlock(&arrivals_lock);
            }
            if (pthread_equal(pthread_self(), replay_thread))
                __atomic_fetch_add(&replay_makes, 1, __ATOMIC_RELAXED);
        }
    }
    return result;
}

TEST(nvn_pipe_independent_texture_specializations_overlap_on_workers)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        return;
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    k.nspec[1] = 1;
    k.spec_map[1][0] = (VkSpecializationMapEntry){ NVN_FETCH_KIND_SPEC, 0, 4 };
    k.spec[1][0] = NVN_KIND_AT_RUN_TIME;
    CHECK(nvn_pipe_warm_fragment(&k));
    replay_thread = pthread_self();
    check_overlap = true;
    real_create = (PFN_vkCreateGraphicsPipelines)g.fns.f[VKG_vkCreateGraphicsPipelines];
    g.fns.f[VKG_vkCreateGraphicsPipelines] = (void (*)(void))track_create;
    for (unsigned i = 0; i < 2; i++) {
        k.spec[1][0] = i;
        CHECK(nvn_pipe_graphics(&k) != NULL);
    }
    struct timespec limit;
    clock_gettime(CLOCK_REALTIME, &limit);
    limit.tv_sec += 5;
    pthread_mutex_lock(&arrivals_lock);
    while (arrivals < 2 && !pthread_cond_timedwait(&arrivals_cv, &arrivals_lock, &limit)) {
    }
    pthread_mutex_unlock(&arrivals_lock);
    CHECK_EQ(arrivals, 2u);
    for (unsigned i = 0; i < 2; i++) {
        k.spec[1][0] = i;
        CHECK(nvn_pipe_warm_fragment(&k));
    }
    g.fns.f[VKG_vkCreateGraphicsPipelines] = (void (*)(void))real_create;
    CHECK_EQ(replay_makes, 0u);
    CHECK(overlap);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

/** No generic library exists. The first draw should get the exact library from
 * a worker, not build a second variant on replay while that worker runs. */
static void cold_texture_kinds(bool warmed, uint32_t kind)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    CHECK(nvn_draw_layouts());
    if (!T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        return;
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    k.nspec[1] = 1;
    k.spec_map[1][0] = (VkSpecializationMapEntry){ NVN_FETCH_KIND_SPEC, 0, 4 };
    k.spec[1][0] = kind;
    replay_thread = pthread_self();
    fragment_makes = replay_makes = 0;
    real_create = (PFN_vkCreateGraphicsPipelines)g.fns.f[VKG_vkCreateGraphicsPipelines];
    g.fns.f[VKG_vkCreateGraphicsPipelines] = (void (*)(void))track_create;
    nvn_pipe_set_warmed(warmed);
    VkPipeline first = nvn_pipe_graphics(&k);
    /* Demand the exact key directly to join any pending build before restoring the dispatch table. */
    nvn_pipe_set_warmed(false);
    VkPipeline exact = nvn_pipe_graphics(&k);
    g.fns.f[VKG_vkCreateGraphicsPipelines] = (void (*)(void))real_create;
    CHECK(first != NULL);
    CHECK_EQ(replay_makes, 0u);
    CHECK_EQ(fragment_makes, 1u);
    CHECK(first == exact);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipe_cold_texture_kinds_make_one_fragment_library) { cold_texture_kinds(true, 0); }

/** An empty compute program (SPIR-V 1.0, one invocation a group). */
static const uint32_t empty_compute[] = {
    0x07230203u, 0x00010000u, 0u, 5u, 0u, 0x00020011u, 1u, 0x0003000eu, 0u, 1u,
    0x0005000fu, 5u, 1u, 0x6e69616du, 0u, 0x00060010u, 1u, 17u, 1u, 1u, 1u,
    0x00020013u, 2u, 0x00030021u, 3u, 2u, 0x00050036u, 2u, 1u, 0u, 3u, 0x000200f8u, 4u, 0x000100fdu, 0x00010038u,
};
static void *warm_recorded_dispatch(void *arg)
{
    nvn_pipe_screen_quiet();
    VkSpecializationMapEntry map = { NVN_FETCH_KIND_SPEC, 0, 4 };
    return nvn_pipe_compute(*(nvn_shader_id *)arg, 1, &map, &(uint32_t){ 0 }) ? arg : NULL;
}

TEST(nvn_pipe_a_recorded_dispatch_also_warms_its_generic_pipeline)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    CHECK(nvn_draw_layouts());
    VkShaderModule cs = make_module(empty_compute, sizeof empty_compute);
    CHECK(cs);
    nvn_shader_id id = nvn_module_wrap(cs);
    uint32_t libraries, graphics, before, after;
    nvn_pipe_held(&libraries, &graphics, &before);
    pthread_t worker;
    void *made = NULL;
    CHECK_EQ(pthread_create(&worker, NULL, warm_recorded_dispatch, &id), 0);
    pthread_join(worker, &made);
    nvn_pipe_held(&libraries, &graphics, &after);
    VK(vkDestroyShaderModule)(g.dev, cs, NULL);
    CHECK(made == &id);
    CHECK_EQ(after, before + 2);
}

TEST(nvn_pipe_registered_stages_survive_until_the_first_draw)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        return;
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    /* The table scan may have already built and released both shader libraries. */
    CHECK(nvn_pipe_warm_vertex(&k));
    CHECK(nvn_pipe_warm_fragment(&k));
    uint32_t before, after, graphics, compute;
    nvn_pipe_held(&before, &graphics, &compute);
    CHECK(nvn_pipe_register_stage(&k, 0));
    CHECK(nvn_pipe_register_stage(&k, 1));
    nvn_pipe_held(&after, &graphics, &compute);
    CHECK_EQ(after - before, 2u);
    CHECK(nvn_pipe_graphics(&k) != NULL);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

static void *warm_recorded_draw(void *arg)
{
    nvn_pipe_screen_quiet();
    return nvn_pipe_graphics(arg) ? arg : NULL;
}

TEST(nvn_pipe_an_unseen_kind_uses_the_recorded_draws_resident_generic_partner)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        return;
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    k.nspec[1] = 1;
    k.spec_map[1][0] = (VkSpecializationMapEntry){ NVN_FETCH_KIND_SPEC, 0, 4 };
    k.spec[1][0] = 0;
    pthread_t worker;
    void *made = NULL;
    CHECK_EQ(pthread_create(&worker, NULL, warm_recorded_draw, &k), 0);
    pthread_join(worker, &made);
    CHECK(made == &k);
    replay_thread = pthread_self();
    replay_calls = 0;
    real_create = (PFN_vkCreateGraphicsPipelines)g.fns.f[VKG_vkCreateGraphicsPipelines];
    g.fns.f[VKG_vkCreateGraphicsPipelines] = (void (*)(void))track_create;
    k.spec[1][0] = 2;
    VkPipeline first = nvn_pipe_graphics(&k);
    unsigned on_draw = replay_calls;
    /* Join the specialization on a warm worker before restoring the Vulkan entry point. */
    CHECK_EQ(pthread_create(&worker, NULL, warm_recorded_draw, &k), 0);
    pthread_join(worker, &made);
    g.fns.f[VKG_vkCreateGraphicsPipelines] = (void (*)(void))real_create;
    k.spec[1][0] = NVN_KIND_AT_RUN_TIME;
    VkPipeline generic = nvn_pipe_graphics(&k);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
    CHECK(first && made == &k);
    CHECK_EQ(on_draw, 0u);
    CHECK(first == generic);
}

#if defined(RL_DEBUG_STUB) /* rl_log_tail reads the diagnostic snapshot ring. */
TEST(nvn_pipe_key_log_includes_baked_stage_state)
{
    CHECK_EQ(setenv("RELIFT_PIPE_KEYS", "1", 1), 0);
    cold_texture_kinds(false, 0);
    CHECK_EQ(unsetenv("RELIFT_PIPE_KEYS"), 0);
    if (t_stopped())
        return;
    char log[8192];
    rl_log_tail(log, sizeof log, 20);
    CHECK(strstr(log, "state polygon=") != NULL);
    CHECK(strstr(log, "sample_mask=0") != NULL);
}
#endif

TEST(nvn_pipe_cold_texture_kinds_during_warmup_use_the_worker) { cold_texture_kinds(false, 0); }

TEST(nvn_pipe_cold_texture_kinds_already_generic_use_the_worker)
{
    cold_texture_kinds(true, NVN_KIND_AT_RUN_TIME);
}

TEST(nvn_depth_snapshot_packed_tail)
{
    if (!T_NEED_NVN_READY())
        return;
    const VkFormat formats[] = { VK_FORMAT_D16_UNORM, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT };
    bool supported[sizeof formats / sizeof formats[0]];
    unsigned supported_count = 0;
    for (unsigned i = 0; i < sizeof formats / sizeof formats[0]; i++) {
        VkFormat fmt = formats[i], dst = i == 1 ? fmt : VK_FORMAT_D32_SFLOAT_S8_UINT;
        VkFormatProperties src_props, dst_props;
        VK(vkGetPhysicalDeviceFormatProperties)(g.phys, fmt, &src_props);
        VK(vkGetPhysicalDeviceFormatProperties)(g.phys, dst, &dst_props);
        supported[i] = (src_props.optimalTilingFeatures & dst_props.optimalTilingFeatures &
                        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
        supported_count += supported[i];
    }
    if (!T_NEED_FEATURE("depth snapshot attachment format pair", supported_count != 0))
        return;
    static nvn_gfx st;
    nvn_gfx_init(&st);
    replay r = { .st = &st };
    st.depth_bounds_range[0] = 0.25f;
    st.depth_bounds_range[1] = 0.75f;
    unsigned completed = 0;
    for (unsigned i = 0; i < sizeof formats / sizeof formats[0]; i++) {
        if (!supported[i])
            continue;
        VkFormat fmt = formats[i], dst = i == 1 ? fmt : VK_FORMAT_D32_SFLOAT_S8_UINT;
        VkExtent3D size = { 5, 1, 1 };
        nvn_depth_mask src = { 0 }, mask = { 0 };
        CHECK(nvn_depth_attachment(&src.image, fmt, size));
        CHECK(nvn_vk_readback_new(&src.data, 64));
        const uint16_t d16[] = { 0, 16384, 32768, 49151, 65535 };
        const uint32_t d24[] = { 0, 0x400000, 0x800000, 0xbfffff, 0xffffff };
        const float d32[] = { 0, 0.25f, 0.5f, 0.75f, 1 };
        memcpy(src.data.map, !i ? (const void *)d16 : i == 1 ? (const void *)d24 : (const void *)d32, i ? 20 : 10);
        CHECK(nvn_vk_begin(&r));
        VkImageMemoryBarrier init = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                      .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                      .image = src.image.image, .subresourceRange = { src.image.aspect, 0, 1, 0, 1 } };
        VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                 0, NULL, 0, NULL, 1, &init);
        VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 }, .imageExtent = size };
        VK(vkCmdCopyBufferToImage)(g.cb, src.data.buf, src.image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        st.depth = (rt){ .v = &src.image, .view = src.image.view, .layers = 1, .format = fmt };
        uint64_t before = nvn_vk_submitted();
        CHECK(nvn_depth_snapshot(&r, &mask, dst));
        CHECK_EQ(nvn_vk_submitted(), before);
        VkBufferImageCopy parts[] = { copy, copy };
        parts[1].bufferOffset = 20;
        parts[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
        VK(vkCmdCopyImageToBuffer)(g.cb, mask.image.image, VK_IMAGE_LAYOUT_GENERAL, src.data.buf, 2, parts);
        CHECK(nvn_vk_flush(&r));
        CHECK(!memcmp(src.data.map + 20, (uint8_t[]){ 0, 1, 1, 1, 0 }, 5));
        for (unsigned j = 0; j < 5; j++) {
            if (i == 1)
                CHECK_EQ(rl_ld32(src.data.map, 4 * j) & 0xffffff, d24[j]);
            else {
                float z;
                memcpy(&z, src.data.map + 4 * j, 4);
                CHECK(z == (i ? d32[j] : d16[j] / 65535.0f));
            }
        }
        CHECK(nvn_depth_release(&r, &mask));
        CHECK(nvn_depth_release(&r, &src));
        completed++;
    }
    CHECK_EQ(completed, supported_count);
}

TEST(nvn_depth_native_and_forced_off_draws)
{
    if (!T_NEED_NVN_READY())
        return;
    const VkFormat fmt = VK_FORMAT_D32_SFLOAT_S8_UINT;
    VkFormatProperties props;
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, fmt, &props);
    if (!T_NEED_FEATURE("D32_SFLOAT_S8_UINT depth/stencil attachment",
                        props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
        return;
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    t_note("  depth paths: native bounds %d, private stencil 1, native clamp %d, separate clip + clamp %d\n",
           g.depth_bounds, g.depth_clamp, g.depth_clip_enable && g.depth_zero_one);
    static nvn_gfx st;
    nvn_gfx_init(&st);
    replay r = { .st = &st };
    VkExtent3D size = { 4, 1, 1 };
    VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 }, .imageExtent = size };
    const float stored[] = { 0.125f, 0.25f, 0.75f, 0.875f };
    const float expected[][4] = { { 0.125f, 0.5f, 0.5f, 0.875f }, { 0, 0.125f, 0.875f, 1 }, { 1, 0.875f, 0.125f, 0 } };
    for (int mode = 0; mode < 3; mode++) {
        for (int native = 0; native <= 1; native++) {
            if (native && !(mode ? g.depth_clamp : g.depth_bounds))
                continue;
            if (!native && mode && !(g.depth_clip_enable && g.depth_zero_one))
                continue;
            nvn_depth_mask src = { 0 }, mask = { 0 };
            CHECK(nvn_depth_attachment(&src.image, fmt, size));
            CHECK(nvn_vk_readback_new(&src.data, 64));
            memcpy(src.data.map, stored, sizeof stored);
            float near = mode ? -1 : 0.5f, far = mode ? 5 : 0.5f;
            float vertices[] = { -1, -1, near, 1, 3, -1, far, 1, -1, 3, near, 1 };
            memcpy(src.data.map + 16, vertices, sizeof vertices);
            CHECK(nvn_vk_begin(&r));
            VkImageMemoryBarrier init = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                          .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                          .image = src.image.image, .subresourceRange = { src.image.aspect, 0, 1, 0, 1 } };
            VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                     0, NULL, 0, NULL, 1, &init);
            VK(vkCmdCopyBufferToImage)(g.cb, src.data.buf, src.image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
            nvn_vk_barrier(g.cb);
            st.depth = (rt){ .v = &src.image, .view = src.image.view, .layers = 1, .format = fmt };
            st.depth_bounds = mode == 0;
            st.depth_clamp = mode != 0;
            st.depth_bounds_range[0] = 0.25f;
            st.depth_bounds_range[1] = 0.75f;
            nvn_pipe_key k;
            make_key(&k, vs, fs, VK_FORMAT_UNDEFINED, 16);
            k.ncolor = 0;
            k.depth = k.stencil = fmt;
            k.depth_test = k.sample_mask = 1;
            st.depth_ranges[0][0] = mode == 2 ? 1 : 0;
            st.depth_ranges[0][1] = mode == 2 ? 0 : 1;
            CHECK(nvn_depth_plan(&k, &st, native, native, g.depth_clip_enable, g.depth_zero_one));
            uint64_t before = nvn_vk_submitted();
            VkImage first = NULL;
            if (!mode && !native) {
                st.depth_bounds_range[0] = 0.8f;
                nvn_depth_mask previous = { 0 };
                CHECK(nvn_depth_snapshot(&r, &previous, fmt));
                first = previous.image.image;
                CHECK(nvn_depth_release(&r, &previous));
                st.depth_bounds_range[0] = 0.25f;
                CHECK(nvn_depth_snapshot(&r, &mask, fmt));
                st.depth = (rt){ .v = &mask.image, .view = mask.image.view, .layers = 1, .format = fmt };
            }
            k.depth_write = 1;
            VkPipeline pipeline = nvn_pipe_graphics(&k);
            CHECK(pipeline);
            VkRect2D area;
            CHECK(nvn_vk_begin_rendering(&r, &area));
            VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            nvn_pipe_set_dynamic(g.cb, &k);
            VkViewport vp = { 0, 0, 4, 1, mode == 2 ? 1 : 0, mode == 2 ? 0 : 1 };
            if (nvn_pipe_dynamic_count(&k)) {
                VK(vkCmdSetViewportWithCount)(g.cb, 1, &vp);
                VK(vkCmdSetScissorWithCount)(g.cb, 1, &area);
            } else {
                VK(vkCmdSetViewport)(g.cb, 0, 1, &vp);
                VK(vkCmdSetScissor)(g.cb, 0, 1, &area);
            }
            VK(vkCmdSetStencilCompareMask)(g.cb, VK_STENCIL_FACE_FRONT_AND_BACK, 1);
            VK(vkCmdSetStencilReference)(g.cb, VK_STENCIL_FACE_FRONT_AND_BACK, 1);
            VK(vkCmdSetStencilWriteMask)(g.cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
            VK(vkCmdSetDepthBias)(g.cb, 0, 0, 0);
            VK(vkCmdSetBlendConstants)(g.cb, (float[4]){ 0 });
            VK(vkCmdSetLineWidth)(g.cb, 1);
            if (k.depth_bounds)
                VK(vkCmdSetDepthBounds)(g.cb, 0.25f, 0.75f);
            VkDeviceSize off = 16;
            VK(vkCmdBindVertexBuffers)(g.cb, 0, 1, &src.data.buf, &off);
            VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
            nvn_vk_end_rendering();
            nvn_vk_barrier(g.cb);
            VK(vkCmdCopyImageToBuffer)(g.cb, st.depth.v->image, VK_IMAGE_LAYOUT_GENERAL, src.data.buf, 1, &copy);
            uint64_t extra = nvn_vk_submitted() - before;
            CHECK(nvn_vk_flush(&r));
            float actual[4];
            memcpy(actual, src.data.map, sizeof actual);
            printf("  depth witness mode=%d native=%d z=%g,%g,%g,%g extra submits=%llu\n", mode, native,
                   actual[0], actual[1], actual[2], actual[3], (unsigned long long)extra);
            if (mask.image.image) {
                CHECK_EQ(extra, 0u);
                CHECK(first == mask.image.image);
                CHECK(nvn_depth_release(&r, &mask));
            }
            CHECK(nvn_depth_release(&r, &src));
            for (int i = 0; i < 4; i++)
                CHECK(actual[i] == expected[mode][i]);
        }
    }
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}


TEST(nvn_pipe_the_depth_bounds_test_makes_its_own_fragment_library_only)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    CHECK(nvn_draw_layouts());
    if (!T_NEED_FEATURE("depth bounds", g.depth_bounds))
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

TEST(nvn_khr_rate_compute_maps_packed_indices_without_touching_guard)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("buffer device address", g.bda))
        return;
    static const uint8_t lut[16] = { 0, 0, 0, 0, 1, 1, 1, 1, 5, 5, 5, 6, 6, 10, 5, 10 };
    static const uint8_t grid[] = { 0, 4, 8, 11, 15, 14, 6, 2, 16, 12, 13, 9, 0xaa };
    static const uint8_t expected[] = { 0, 1, 5, 6, 10, 5, 1, 0, 0, 6, 10, 5, 0xaa };
    staging s;
    uint64_t gpu;
    CHECK(nvn_vk_xfb_scratch_new(&s, 16, &gpu));
    memcpy(s.map, grid, sizeof grid);
    replay r = { 0 };
    CHECK(nvn_vk_begin(&r));
    CHECK(nvn_vk_rate_convert(gpu, 12, lut));
    CHECK(nvn_vk_flush(&r));
    CHECK(!memcmp(s.map, expected, sizeof expected));
    nvn_vk_staging_free(&s);
}

/** @brief glslc -O -mfmt=num -fshader-stage=vert on this GLSL 450 program:
 * void main(){gl_Position=vec4(gl_VertexIndex==1?3:-1,gl_VertexIndex==2?3:-1,0,1);} */
static const uint32_t rate_vert[] = {
    0x07230203, 0x00010000, 0x000d000b, 0x00000024, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000000, 0x00000004, 0x6e69616d,
    0x00000000, 0x0000000d, 0x00000011, 0x00030047, 0x0000000b, 0x00000002, 0x00050048, 0x0000000b, 0x00000000, 0x0000000b,
    0x00000000, 0x00050048, 0x0000000b, 0x00000001, 0x0000000b, 0x00000001, 0x00050048, 0x0000000b, 0x00000002, 0x0000000b,
    0x00000003, 0x00050048, 0x0000000b, 0x00000003, 0x0000000b, 0x00000004, 0x00040047, 0x00000011, 0x0000000b, 0x0000002a,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007,
    0x00000006, 0x00000004, 0x00040015, 0x00000008, 0x00000020, 0x00000000, 0x0004002b, 0x00000008, 0x00000009, 0x00000001,
    0x0004001c, 0x0000000a, 0x00000006, 0x00000009, 0x0006001e, 0x0000000b, 0x00000007, 0x00000006, 0x0000000a, 0x0000000a,
    0x00040020, 0x0000000c, 0x00000003, 0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d, 0x00000003, 0x00040015, 0x0000000e,
    0x00000020, 0x00000001, 0x0004002b, 0x0000000e, 0x0000000f, 0x00000000, 0x00040020, 0x00000010, 0x00000001, 0x0000000e,
    0x0004003b, 0x00000010, 0x00000011, 0x00000001, 0x0004002b, 0x0000000e, 0x00000013, 0x00000001, 0x00020014, 0x00000014,
    0x0004002b, 0x0000000e, 0x00000016, 0x00000003, 0x0004002b, 0x0000000e, 0x00000017, 0xffffffff, 0x0004002b, 0x0000000e,
    0x0000001b, 0x00000002, 0x0004002b, 0x00000006, 0x0000001f, 0x00000000, 0x0004002b, 0x00000006, 0x00000020, 0x3f800000,
    0x00040020, 0x00000022, 0x00000003, 0x00000007, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x0004003d, 0x0000000e, 0x00000012, 0x00000011, 0x000500aa, 0x00000014, 0x00000015, 0x00000012, 0x00000013,
    0x000600a9, 0x0000000e, 0x00000018, 0x00000015, 0x00000016, 0x00000017, 0x0004006f, 0x00000006, 0x00000019, 0x00000018,
    0x000500aa, 0x00000014, 0x0000001c, 0x00000012, 0x0000001b, 0x000600a9, 0x0000000e, 0x0000001d, 0x0000001c, 0x00000016,
    0x00000017, 0x0004006f, 0x00000006, 0x0000001e, 0x0000001d, 0x00070050, 0x00000007, 0x00000021, 0x00000019, 0x0000001e,
    0x0000001f, 0x00000020, 0x00050041, 0x00000022, 0x00000023, 0x0000000d, 0x0000000f, 0x0003003e, 0x00000023, 0x00000021,
    0x000100fd, 0x00010038,
};

/** @brief glslc -O -mfmt=num -fshader-stage=frag on this GLSL 450 program:
 * layout(location=0) out vec4 c;void main(){c=vec4(gl_FragCoord.xy/64.,0.5,1.);} */
static const uint32_t rate_frag[] = {
    0x07230203, 0x00010000, 0x000d000b, 0x0000001a, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000004, 0x00000004, 0x6e69616d,
    0x00000000, 0x00000009, 0x0000000b, 0x00030010, 0x00000004, 0x00000007, 0x00040047, 0x00000009, 0x0000001e, 0x00000000,
    0x00040047, 0x0000000b, 0x0000000b, 0x0000000f, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016,
    0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040020, 0x00000008, 0x00000003, 0x00000007,
    0x0004003b, 0x00000008, 0x00000009, 0x00000003, 0x00040020, 0x0000000a, 0x00000001, 0x00000007, 0x0004003b, 0x0000000a,
    0x0000000b, 0x00000001, 0x00040017, 0x0000000c, 0x00000006, 0x00000002, 0x0004002b, 0x00000006, 0x00000012, 0x3f000000,
    0x0004002b, 0x00000006, 0x00000013, 0x3f800000, 0x0004002b, 0x00000006, 0x00000018, 0x3c800000, 0x0005002c, 0x0000000c,
    0x00000019, 0x00000018, 0x00000018, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x0004003d, 0x00000007, 0x0000000d, 0x0000000b, 0x0007004f, 0x0000000c, 0x0000000e, 0x0000000d, 0x0000000d, 0x00000000,
    0x00000001, 0x00050085, 0x0000000c, 0x00000011, 0x0000000e, 0x00000019, 0x00050051, 0x00000006, 0x00000014, 0x00000011,
    0x00000000, 0x00050051, 0x00000006, 0x00000015, 0x00000011, 0x00000001, 0x00070050, 0x00000007, 0x00000016, 0x00000014,
    0x00000015, 0x00000012, 0x00000013, 0x0003003e, 0x00000009, 0x00000016, 0x000100fd, 0x00010038,
};

/** @brief Allocates a single-layer test target and transitions it to GENERAL. */
static void test_target(vimg *a, unsigned w, VkFormat format, VkImageUsageFlags usage)
{
    a->d.width = a->d.height = w;
    a->d.target = 1;
    a->d.samples = 1;
    a->format = format;
    a->usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = a->format,
                            .extent = {w, w, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .usage = a->usage};
    CHECK(!VK(vkCreateImage)(g.dev, &ci, NULL, &a->image));
    VkMemoryRequirements req;
    VK(vkGetImageMemoryRequirements)(g.dev, a->image, &req);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                               .allocationSize = req.size,
                               .memoryTypeIndex = (uint32_t)nvn_vk_mem_type(req.memoryTypeBits, 0)};
    CHECK(!VK(vkAllocateMemory)(g.dev, &ai, NULL, &a->memory));
    CHECK(!VK(vkBindImageMemory)(g.dev, a->image, a->memory, 0));
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                .image = a->image,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = a->format,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    CHECK(!VK(vkCreateImageView)(g.dev, &vi, NULL, &a->view));
    VkImageMemoryBarrier ib = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                               .image = a->image,
                               .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                               .subresourceRange = vi.subresourceRange,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT};
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                             NULL, 1, &ib);
}

TEST(nvn_pipe_padding_has_space_for_every_added_variable_and_location)
{
    size_t n = 0;
    uint32_t *w = nvn_spirv_add_outputs(rate_vert, sizeof rate_vert / 4, 0xff, &n);
    CHECK(w);
    /* Reuse the existing float and vec4. Each extra location needs a
     * decoration, a variable and one more entry-point interface id. */
    CHECK_EQ(n, sizeof rate_vert / 4 + 27u + 8u * 10u);
    CHECK_EQ(w[n - 1], 0x00010038u);
    free(w);
}

TEST(nvn_pipe_padded_and_exact_links_write_identical_pixels)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        return;
    CHECK(nvn_draw_layouts());
    /* The fragment reads only location zero. Compare the exact one-location
     * repair with a full block, poisoning the two readbacks differently. */
    VkShaderModule fs = make_module(frag_spv, sizeof frag_spv), vs[2];
    CHECK(fs);
    uint8_t pixels[2][4 * 8 * 8];
    static nvn_gfx st;
    for (unsigned i = 0; i < 2; ++i) {
        size_t n;
        uint32_t *w = nvn_spirv_add_outputs(rate_vert, sizeof rate_vert / 4, i ? 15 : 1, &n);
        CHECK(w);
        vs[i] = make_module(w, n * 4);
        free(w);
        CHECK(vs[i]);
        nvn_gfx_init(&st);
        replay r = { .st = &st };
        CHECK(nvn_vk_begin(&r));
        vimg *im = calloc(1, sizeof *im);
        CHECK(im);
        test_target(im, 8, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        st.ncolor = 1;
        st.color[0] = (rt){ .v = im, .view = im->view };
        staging dst;
        CHECK(nvn_vk_staging_new(&dst, sizeof pixels[i]));
        memset(dst.map, i ? 0x55 : 0xaa, sizeof pixels[i]);
        nvn_pipe_key k;
        make_key(&k, vs[i], fs, im->format, 16);
        k.nattr = k.nbind = 0;
        k.sample_mask = 1;
        VkPipeline warmed = nvn_pipe_graphics(&k);
        CHECK(warmed);
        uint32_t libs, links, count, after, linked;
        nvn_pipe_held(&libs, &links, &count);
        VkPipeline draw = nvn_pipe_graphics(&k);
        CHECK(draw == warmed);
        nvn_pipe_held(&after, &linked, &count);
        CHECK_EQ(libs, after);
        CHECK_EQ(links, linked);
        VkRect2D area;
        CHECK(nvn_vk_begin_rendering(&r, &area));
        nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, draw);
        nvn_pipe_set_dynamic(g.cb, &k);
        VkViewport vp = { 0, 0, 8, 8, 0, 1 };
        if (nvn_pipe_dynamic_count(&k)) {
            VK(vkCmdSetViewportWithCount)(g.cb, 1, &vp);
            VK(vkCmdSetScissorWithCount)(g.cb, 1, &area);
        } else {
            VK(vkCmdSetViewport)(g.cb, 0, 1, &vp);
            VK(vkCmdSetScissor)(g.cb, 0, 1, &area);
        }
        VK(vkCmdSetLineWidth)(g.cb, 1);
        VK(vkCmdSetDepthBias)(g.cb, 0, 0, 0);
        VK(vkCmdSetBlendConstants)(g.cb, st.blend_color);
        VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
        nvn_vk_end_rendering();
        nvn_vk_barrier(g.cb);
        VkBufferImageCopy reg = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { 8, 8, 1 } };
        VK(vkCmdCopyImageToBuffer)(g.cb, im->image, VK_IMAGE_LAYOUT_GENERAL, dst.buf, 1, &reg);
        CHECK(nvn_vk_flush(&r));
        memcpy(pixels[i], dst.map, sizeof pixels[i]);
        nvn_vk_staging_free(&dst);
        nvn_vk_image_drop(im);
    }
    CHECK(!memcmp(pixels[0], pixels[1], sizeof pixels[0]));
    for (unsigned i = 0; i < sizeof pixels[0]; ++i)
        CHECK_EQ(pixels[0][i], i % 4 == 3 ? 255u : 0u);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
    for (unsigned i = 0; i < 2; ++i)
        VK(vkDestroyShaderModule)(g.dev, vs[i], NULL);
}

static void pipe_image(vimg *a, unsigned w)
{
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = a->format,
                            .extent = {w, w, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .usage = a->usage};
    CHECK(!VK(vkCreateImage)(g.dev, &ci, NULL, &a->image));
    VkMemoryRequirements req;
    VK(vkGetImageMemoryRequirements)(g.dev, a->image, &req);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                               .allocationSize = req.size,
                               .memoryTypeIndex = (uint32_t)nvn_vk_mem_type(req.memoryTypeBits, 0)};
    CHECK(!VK(vkAllocateMemory)(g.dev, &ai, NULL, &a->memory));
    CHECK(!VK(vkBindImageMemory)(g.dev, a->image, a->memory, 0));
    a->ci = ci;
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                .image = a->image,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = a->format,
                                .subresourceRange = {a->aspect ? a->aspect : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    CHECK(!VK(vkCreateImageView)(g.dev, &vi, NULL, &a->view));
    VkImageMemoryBarrier ib = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                               .image = a->image,
                               .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                               .subresourceRange = vi.subresourceRange,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT};
    VK(vkCmdPipelineBarrier)(g.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                             NULL, 1, &ib);
}

static const uint32_t pair_frag[] = {
0x07230203,0x00010000,0x000d000b,0x0000004c,
0x00000000,0x00020011,0x00000001,0x0006000b,
0x00000001,0x4c534c47,0x6474732e,0x3035342e,
0x00000000,0x0003000e,0x00000000,0x00000001,
0x000b000f,0x00000004,0x00000004,0x6e69616d,
0x00000000,0x0000001e,0x0000002a,0x0000002f,
0x00000031,0x0000003c,0x00000045,0x00030010,
0x00000004,0x00000007,0x00030010,0x00000004,
0x0000000c,0x00040047,0x0000000d,0x00000021,
0x00000000,0x00040047,0x0000000d,0x00000022,
0x00000000,0x00040047,0x00000016,0x00000021,
0x00000001,0x00040047,0x00000016,0x00000022,
0x00000000,0x00040047,0x0000001e,0x0000001e,
0x00000000,0x00040047,0x0000002a,0x0000001e,
0x00000001,0x00040047,0x0000002f,0x0000001e,
0x00000002,0x00040047,0x00000031,0x0000000b,
0x0000000f,0x00040047,0x0000003c,0x0000001e,
0x00000003,0x00040047,0x00000045,0x0000000b,
0x00000016,0x00020013,0x00000002,0x00030021,
0x00000003,0x00000002,0x00030016,0x00000006,
0x00000020,0x00040017,0x00000007,0x00000006,
0x00000004,0x00090019,0x0000000a,0x00000006,
0x00000001,0x00000000,0x00000000,0x00000000,
0x00000001,0x00000000,0x0003001b,0x0000000b,
0x0000000a,0x00040020,0x0000000c,0x00000000,
0x0000000b,0x0004003b,0x0000000c,0x0000000d,
0x00000000,0x00040015,0x0000000f,0x00000020,
0x00000001,0x00040017,0x00000010,0x0000000f,
0x00000002,0x0004002b,0x0000000f,0x00000011,
0x00000001,0x0005002c,0x00000010,0x00000012,
0x00000011,0x00000011,0x0004002b,0x0000000f,
0x00000013,0x00000000,0x0004003b,0x0000000c,
0x00000016,0x00000000,0x0004002b,0x00000006,
0x0000001a,0x3e000000,0x00040020,0x0000001d,
0x00000003,0x00000007,0x0004003b,0x0000001d,
0x0000001e,0x00000003,0x0004002b,0x00000006,
0x00000024,0x3e800000,0x0004002b,0x00000006,
0x00000026,0x3e99999a,0x0004002b,0x00000006,
0x00000027,0x3e4ccccd,0x0004002b,0x00000006,
0x00000028,0x3f800000,0x0004003b,0x0000001d,
0x0000002a,0x00000003,0x0004002b,0x00000006,
0x0000002c,0x3dcccccd,0x0004003b,0x0000001d,
0x0000002f,0x00000003,0x00040020,0x00000030,
0x00000001,0x00000007,0x0004003b,0x00000030,
0x00000031,0x00000001,0x00040017,0x00000032,
0x00000006,0x00000002,0x0004002b,0x00000006,
0x00000038,0x3f000000,0x0004003b,0x0000001d,
0x0000003c,0x00000003,0x0004002b,0x00000006,
0x00000040,0x3ecccccd,0x0004002b,0x00000006,
0x00000042,0x00000000,0x00040020,0x00000044,
0x00000003,0x00000006,0x0004003b,0x00000044,
0x00000045,0x00000003,0x0004002b,0x00000006,
0x00000046,0x3f400000,0x0007002c,0x00000007,
0x00000049,0x0000002c,0x0000002c,0x0000002c,
0x0000002c,0x0005002c,0x00000032,0x0000004b,
0x0000001a,0x0000001a,0x00050036,0x00000002,
0x00000004,0x00000000,0x00000003,0x000200f8,
0x00000005,0x0004003d,0x0000000b,0x0000000e,
0x0000000d,0x00040064,0x0000000a,0x00000014,
0x0000000e,0x0007005f,0x00000007,0x00000015,
0x00000014,0x00000012,0x00000002,0x00000013,
0x0004003d,0x0000000b,0x00000017,0x00000016,
0x00040064,0x0000000a,0x00000018,0x00000017,
0x0007005f,0x00000007,0x00000019,0x00000018,
0x00000012,0x00000002,0x00000013,0x0005008e,
0x00000007,0x0000001b,0x00000019,0x0000001a,
0x00050081,0x00000007,0x0000001c,0x00000015,
0x0000001b,0x00050051,0x00000006,0x00000023,
0x0000001c,0x00000000,0x00050081,0x00000006,
0x00000025,0x00000023,0x00000024,0x00070050,
0x00000007,0x00000029,0x00000025,0x00000026,
0x00000027,0x00000028,0x0003003e,0x0000001e,
0x00000029,0x00050081,0x00000007,0x0000002e,
0x0000001c,0x00000049,0x0003003e,0x0000002a,
0x0000002e,0x0004003d,0x00000007,0x00000033,
0x00000031,0x0007004f,0x00000032,0x00000034,
0x00000033,0x00000033,0x00000000,0x00000001,
0x00050085,0x00000032,0x00000037,0x00000034,
0x0000004b,0x00050051,0x00000006,0x00000039,
0x00000037,0x00000000,0x00050051,0x00000006,
0x0000003a,0x00000037,0x00000001,0x00070050,
0x00000007,0x0000003b,0x00000039,0x0000003a,
0x00000038,0x00000028,0x0003003e,0x0000002f,
0x0000003b,0x00050051,0x00000006,0x0000003f,
0x0000001c,0x00000001,0x00050081,0x00000006,
0x00000041,0x0000003f,0x00000040,0x00070050,
0x00000007,0x00000043,0x00000041,0x00000038,
0x00000042,0x00000042,0x0003003e,0x0000003c,
0x00000043,0x0003003e,0x00000045,0x00000046,
0x000100fd,0x00010038

};
#define GOOD(x) CHECK((x) == VK_SUCCESS)
TEST(nvn_pass_different_view_readback_matches_unmerged)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p))
        return;
    CHECK(nvn_draw_layouts());
    static nvn_gfx st;
    replay r = {.st = &st};
    CHECK(nvn_vk_begin(&r));
    VkFormat fmt[] = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM,
                      VK_FORMAT_R16G16_SFLOAT,       VK_FORMAT_D32_SFLOAT,          VK_FORMAT_R16G16B16A16_SFLOAT,
                      VK_FORMAT_R16G16B16A16_SFLOAT};
    vimg *im[7];
    for (unsigned i = 0; i < 7; i++) {
        vimg *u = im[i] = calloc(1, sizeof *u);
        CHECK(u);
        u->format = fmt[i];
        u->d.width = u->d.height = 8;
        u->d.samples = u->d.target = 1;
        u->aspect = i == 4 ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        u->usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                   (i == 4 ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        pipe_image(u, 8);
    }
    im[6]->storage = im[0]->storage = 0x1000;
    VkImageViewCreateInfo sampled_ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .image = im[0]->image,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = im[0]->format,
                                        .components.g = VK_COMPONENT_SWIZZLE_B,
                                        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView sampled_view;
    GOOD(VK(vkCreateImageView)(g.dev, &sampled_ci, NULL, &sampled_view));
    CHECK(sampled_view != im[0]->view);
    VkDescriptorSetLayoutBinding bind[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo li = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = bind};
    VkDescriptorSetLayout dl;
    GOOD(VK(vkCreateDescriptorSetLayout)(g.dev, &li, NULL, &dl));
    VkPipelineLayoutCreateInfo pi = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dl};
    VkPipelineLayout pl;
    GOOD(VK(vkCreatePipelineLayout)(g.dev, &pi, NULL, &pl));
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkSampler sm;
    GOOD(VK(vkCreateSampler)(g.dev, &si, NULL, &sm));
    VkDescriptorPoolSize sz = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4};
    VkDescriptorPoolCreateInfo dp = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .poolSizeCount = 1, .pPoolSizes = &sz, .maxSets = 2};
    VkDescriptorPool pool;
    GOOD(VK(vkCreateDescriptorPool)(g.dev, &dp, NULL, &pool));
    VkDescriptorSet sets[2];
    for (int i = 0; i < 2; i++) {
        VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                          .descriptorPool = pool,
                                          .descriptorSetCount = 1,
                                          .pSetLayouts = &dl};
        GOOD(VK(vkAllocateDescriptorSets)(g.dev, &ai, &sets[i]));
        VkDescriptorImageInfo di[2] = {{sm, i ? sampled_view : im[6]->view, VK_IMAGE_LAYOUT_GENERAL},
                                       {sm, im[6]->view, VK_IMAGE_LAYOUT_GENERAL}};
        VkWriteDescriptorSet wr[2] = {{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                       .dstSet = sets[i],
                                       .dstBinding = 0,
                                       .descriptorCount = 1,
                                       .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                       .pImageInfo = &di[0]},
                                      {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                       .dstSet = sets[i],
                                       .dstBinding = 1,
                                       .descriptorCount = 1,
                                       .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                       .pImageInfo = &di[1]}};
        VK(vkUpdateDescriptorSets)(g.dev, 2, wr, 0, NULL);
    }
    VkPipelineShaderStageCreateInfo sh[2] = {{.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                              .stage = VK_SHADER_STAGE_VERTEX_BIT,
                                              .module = make_module(rate_vert, sizeof rate_vert),
                                              .pName = "main"},
                                             {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                              .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
                                              .module = make_module(pair_frag, sizeof pair_frag),
                                              .pName = "main"}};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 4,
                                        .pColorAttachmentFormats = fmt,
                                        .depthAttachmentFormat = fmt[4]};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkViewport vp = {0, 0, 8, 8, 0, 1};
    VkPipelineViewportStateCreateInfo vs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                            .viewportCount = 1,
                                            .pViewports = &vp,
                                            .scissorCount = 1};
    VkDynamicState dyn = VK_DYNAMIC_STATE_SCISSOR;
    VkPipelineDynamicStateCreateInfo ds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 1, .pDynamicStates = &dyn};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo z = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                               .depthTestEnable = 1,
                                               .depthWriteEnable = 1,
                                               .depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL};
    VkPipelineColorBlendAttachmentState masks[4] = {0};
    for (int i = 0; i < 4; i++)
        masks[i].colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo bs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 4, .pAttachments = masks};
    VkGraphicsPipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                       .pNext = &ri,
                                       .stageCount = 2,
                                       .pStages = sh,
                                       .pVertexInputState = &vi,
                                       .pInputAssemblyState = &ia,
                                       .pViewportState = &vs,
                                       .pRasterizationState = &rs,
                                       .pMultisampleState = &ms,
                                       .pDepthStencilState = &z,
                                       .pColorBlendState = &bs,
                                       .pDynamicState = &ds,
                                       .layout = pl};
    VkPipeline pipe, read_pipe;
    GOOD(VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &ci, NULL, &pipe));
    masks[0].colorWriteMask = 0;
    GOOD(VK(vkCreateGraphicsPipelines)(g.dev, NULL, 1, &ci, NULL, &read_pipe));
    masks[0].colorWriteMask = 15;
    staging s;
    CHECK(nvn_vk_staging_new(&s, 3072));
    uint8_t expected[3072];
    for (int mode = 1; mode < 3; mode++)
        for (int old = 1; old >= 0; old--) {
            CHECK(nvn_vk_begin(&r));
            nvn_vk_barrier(g.cb);
            for (unsigned i = 0; i < 7; i++) {
                VkImageSubresourceRange sub = {im[i]->aspect, 0, 1, 0, 1};
                if (i == 4) {
                    VkClearDepthStencilValue clear = {0, 0};
                    VK(vkCmdClearDepthStencilImage)(g.cb, im[i]->image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &sub);
                } else {
                    VkClearColorValue clear = {{0, i == 6 ? 1.0f : 0.0f, 0, 0}};
                    VK(vkCmdClearColorImage)(g.cb, im[i]->image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &sub);
                }
            }
            nvn_vk_barrier(g.cb);
            st.ncolor = 4;
            for (int i = 0; i < 4; i++)
                st.color[i] = (rt){.v = im[i], .view = im[i]->view};
            st.depth = (rt){.v = im[4], .view = im[4]->view};
            uint64_t start = nvn_vk_passes_begun();
            for (int j = 0; j < 2; j++) {
                if (old && j)
                    nvn_vk_end_rendering();
                nvn_vk_reading(im[6]);
                int sample = mode == 1 ? j : !j;
                nvn_vk_reading(im[sample ? 0 : 6]);
                if (mode == 1 && sample)
                    CHECK(!nvn_vk_pass_open());
                if (mode == 1 && sample)
                    st.color[0] = (rt){.v = im[5], .view = im[5]->view};
                if (mode == 2 && !j)
                    nvn_vk_pass_next_writes(~1u);
                VkRect2D area;
                CHECK(nvn_vk_begin_rendering(&r, &area));
                area.offset.x = 4 * j;
                area.extent.width = 4;
                VK(vkCmdSetScissor)(g.cb, 0, 1, &area);
                VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, mode == 2 && !j ? read_pipe : pipe);
                VK(vkCmdBindDescriptorSets)(g.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &sets[sample], 0, NULL);
                VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
            }
            nvn_vk_end_rendering();
            uint64_t passes = nvn_vk_passes_begun() - start;
            memset(s.map, 0, 3072);
            for (unsigned i = 0; i < 6; i++) {
                VkBufferImageCopy reg = {
                    .bufferOffset = i * 512, .imageSubresource = {im[i]->aspect, 0, 0, 1}, .imageExtent = {8, 8, 1}};
                VK(vkCmdCopyImageToBuffer)(g.cb, im[i]->image, VK_IMAGE_LAYOUT_GENERAL, s.buf, 1, &reg);
            }
            CHECK(nvn_vk_flush(&r));
            if (old) {
                memcpy(expected, s.map, 3072);
                CHECK_EQ(passes, 2u);
            } else {
                CHECK(!memcmp(expected, s.map, 3072));
                if (mode == 1) {
                    const uint8_t *red = (const uint8_t *)s.map + 5 * 512 + 4 * 8;
                    CHECK_EQ(red[0], 0u);
                    CHECK_EQ(red[1], 0x38u);
                }
                CHECK_EQ(rl_ld32(s.map, 2048), 0x3f400000u);
                CHECK_EQ(rl_ld32(s.map, 2048 + 28), 0x3f400000u);
                CHECK_EQ(passes, 2u);
                const uint8_t *pixels = s.map;
                unsigned column = mode == 1 ? 0 : 4;
                CHECK_EQ(rl_ld16(pixels, column * 8), 0x3400u);
                CHECK_EQ(rl_ld16(pixels, 512 + column * 8), 0x2e66u);
                CHECK(abs((int)pixels[1024 + 4 * column + 2] - 128) <= 1);
                CHECK_EQ(pixels[1024 + 4 * column + 3], 255);
                CHECK(abs((int)rl_ld16(pixels, 1536 + column * 4) - 0x3e1a) <= 1);
                if (mode == 1) {
                    CHECK(abs((int)rl_ld16(pixels, 512 + 4 * 8 + 2) - 0x36cd) <= 1);
                    CHECK(abs((int)rl_ld16(pixels, 1536 + 4 * 4) - 0x39cd) <= 1);
                }
                CHECK_EQ(rl_ld16(pixels, 1536 + column * 4 + 2), 0x3800u);
            }
        }
    VK(vkDestroyImageView)(g.dev, sampled_view, NULL);
    VK(vkDestroyPipeline)(g.dev, read_pipe, NULL);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyDescriptorPool)(g.dev, pool, NULL);
    VK(vkDestroyDescriptorSetLayout)(g.dev, dl, NULL);
    VK(vkDestroySampler)(g.dev, sm, NULL);
    for (int i = 0; i < 2; i++)
        VK(vkDestroyShaderModule)(g.dev, sh[i].module, NULL);
    nvn_vk_staging_free(&s);
    for (int i = 0; i < 7; i++)
        nvn_vk_image_drop(im[i]);
}
#undef GOOD

static struct {
    PFN_vkCmdBlitImage blit;
    PFN_vkCmdCopyImageToBuffer copy;
    PFN_vkGetPhysicalDeviceFormatProperties properties;
    uint32_t blits, copies, regions;
    bool block_blits;
    VkFilter filter;
    VkImage grid;
} depth_calls;

static void VKAPI_PTR depth_blit(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl,
                                 uint32_t n, const VkImageBlit *regions, VkFilter filter)
{
    depth_calls.blits += n;
    depth_calls.filter = filter;
    depth_calls.grid = dst;
    depth_calls.blit(cb, src, sl, dst, dl, n, regions, filter);
}

static void VKAPI_PTR depth_copy(VkCommandBuffer cb, VkImage src, VkImageLayout layout, VkBuffer dst, uint32_t n,
                                 const VkBufferImageCopy *regions)
{
    depth_calls.copies++;
    depth_calls.regions += n;
    depth_calls.copy(cb, src, layout, dst, n, regions);
}

static void VKAPI_PTR depth_properties(VkPhysicalDevice phys, VkFormat format, VkFormatProperties *props)
{
    depth_calls.properties(phys, format, props);
    if (depth_calls.block_blits)
        props->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_BLIT_DST_BIT;
}

TEST(nvn_pipe_camera_depth_samples_use_nearest_blit_with_exact_fallback)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) ||
        !T_PREREQUISITE("llvmpipe CPU Vulkan for camera depth blit expectations",
                        g.device_on_cpu && strstr(g.name, "llvmpipe")))
        return;
    static nvn_gfx st;
    replay r = { .st = &st };
    enum { W = 207, N = RL_CAMFIND_W * RL_CAMFIND_H };
    static const struct {
        VkFormat format;
        VkImageAspectFlags aspect;
        uint32_t rect[4];
        bool no_blit, expect_blit;
    } cases[] = {
        { VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT, { 7, 5, 192, 108 }, false, true },
        { VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
          { 11, 19, 192, 108 }, false, false },
        { VK_FORMAT_X8_D24_UNORM_PACK32, VK_IMAGE_ASPECT_DEPTH_BIT, { 11, 19, 192, 108 }, false, false },
        { VK_FORMAT_D16_UNORM, VK_IMAGE_ASPECT_DEPTH_BIT, { 2, 4, 192, 108 }, true, false },
        { VK_FORMAT_D16_UNORM, VK_IMAGE_ASPECT_DEPTH_BIT, { 2, 4, 192, 108 }, false, true },
        { VK_FORMAT_D16_UNORM, VK_IMAGE_ASPECT_DEPTH_BIT, { 2, 4, 128, 72 }, false, false },
        { VK_FORMAT_D32_SFLOAT_S8_UINT, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
          { 8, 20, 192, 108 }, false, true },
        { VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT, { W - 128, W - 72, 128, 72 }, false, false },
        { VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT, { 13, 22, 192, 108 }, false, true },
    };
    depth_calls.blit = (PFN_vkCmdBlitImage)g.fns.f[VKG_vkCmdBlitImage];
    depth_calls.copy = (PFN_vkCmdCopyImageToBuffer)g.fns.f[VKG_vkCmdCopyImageToBuffer];
    depth_calls.properties = (PFN_vkGetPhysicalDeviceFormatProperties)g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties];
    VkImage d32_grid = 0;
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        bool d24 = cases[i].format == VK_FORMAT_D24_UNORM_S8_UINT || cases[i].format == VK_FORMAT_X8_D24_UNORM_PACK32;
        bool d16 = cases[i].format == VK_FORMAT_D16_UNORM;
        vimg *v = calloc(1, sizeof *v);
        CHECK(v);
        v->d.width = v->d.height = W;
        v->d.target = v->d.samples = 1;
        v->format = cases[i].format;
        v->aspect = cases[i].aspect;
        v->usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                   VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        CHECK(nvn_vk_begin(&r));
        pipe_image(v, W);
        staging upload;
        CHECK(nvn_vk_staging_new(&upload, W * W * 4));
        for (uint32_t y = 0; y < W; y++)
            for (uint32_t x = 0; x < W; x++) {
                uint32_t code = y * W + x;
                float value = (float)code / 65536.0f;
                uint8_t *at = upload.map + (d16 ? 2 : 4) * code;
                if (d24) {
                    uint32_t packed = (code * 727) & 0xffffffu;
                    memcpy(at, &packed, sizeof packed);
                } else if (d16) {
                    uint16_t packed = (uint16_t)code;
                    memcpy(at, &packed, sizeof packed);
                } else
                    memcpy(at, &value, sizeof value);
            }
        VkBufferImageCopy in = { .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 },
                                 .imageExtent = { W, W, 1 } };
        VK(vkCmdCopyBufferToImage)(g.cb, upload.buf, v->image, VK_IMAGE_LAYOUT_GENERAL, 1, &in);
        const uint32_t *rect = cases[i].rect;
        const float cleared_depth = 0.8125f;
        if (i == 0) {
            nvn_vk_barrier(g.cb);
            st.depth = (rt){ .v = v, .view = v->view, .layers = 1 };
            VkRect2D area;
            CHECK(nvn_vk_begin_rendering(&r, &area));
            VkClearAttachment clear = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                        .clearValue.depthStencil.depth = cleared_depth };
            VkClearRect pixel = { .rect = { { (int32_t)rect[0] + 1, (int32_t)rect[1] + 1 }, { 1, 1 } },
                                  .layerCount = 1 };
            VK(vkCmdClearAttachments)(g.cb, 1, &clear, 1, &pixel);
        }
        depth_calls.blits = depth_calls.copies = depth_calls.regions = 0;
        depth_calls.block_blits = cases[i].no_blit;
        float got[N] = { 0 };
        g.fns.f[VKG_vkCmdBlitImage] = (void (*)(void))depth_blit;
        g.fns.f[VKG_vkCmdCopyImageToBuffer] = (void (*)(void))depth_copy;
        g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties] = (void (*)(void))depth_properties;
        bool sampled = nvn_motion_depth_for_test(&r, v, rect, got);
        g.fns.f[VKG_vkCmdBlitImage] = (void (*)(void))depth_calls.blit;
        g.fns.f[VKG_vkCmdCopyImageToBuffer] = (void (*)(void))depth_calls.copy;
        g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties] = (void (*)(void))depth_calls.properties;
        st.depth = (rt){ 0 };
        CHECK(sampled);
        for (uint32_t y = 0; y < RL_CAMFIND_H; ++y)
            for (uint32_t x = 0; x < RL_CAMFIND_W; ++x) {
                uint32_t sx = rect[0] + (2 * x + 1) * rect[2] / (2 * RL_CAMFIND_W);
                uint32_t sy = rect[1] + (2 * y + 1) * rect[3] / (2 * RL_CAMFIND_H);
                uint32_t code = sy * W + sx;
                float want = d24 ? (float)((code * 727) & 0xffffffu) / 16777215.0f :
                                  d16 ? (float)code / 65535.0f : (float)code / 65536.0f;
                if (i == 0 && x == 0 && y == 0)
                    want = cleared_depth;
                if (got[y * RL_CAMFIND_W + x] != want)
                    t_note("camera depth format=%u sample (%u,%u) expected=%a got=%a\n",
                           (unsigned)v->format, x, y, (double)want, (double)got[y * RL_CAMFIND_W + x]);
                CHECK(got[y * RL_CAMFIND_W + x] == want);
            }
        t_note("camera depth format=%u blits=%u copies=%u regions=%u\n", (unsigned)v->format,
               depth_calls.blits, depth_calls.copies, depth_calls.regions);
        CHECK_EQ(depth_calls.blits, cases[i].expect_blit ? 1u : 0u);
        CHECK_EQ(depth_calls.copies, 1u);
        CHECK_EQ(depth_calls.regions, cases[i].expect_blit ? 1u : N);
        if (cases[i].expect_blit)
            CHECK_EQ(depth_calls.filter, VK_FILTER_NEAREST);
        if (cases[i].expect_blit && v->format == VK_FORMAT_D32_SFLOAT) {
            CHECK(depth_calls.grid && (!d32_grid || depth_calls.grid == d32_grid));
            d32_grid = depth_calls.grid;
        }
        nvn_vk_staging_free(&upload);
        nvn_vk_image_drop(v);
    }
}

TEST(nvn_pipe_motion_accepts_only_the_same_depth_after_camera_selection)
{
    vimg depth = { .pool_serial = 7, .image = (VkImage)(uintptr_t)1, .format = VK_FORMAT_D24_UNORM_S8_UINT };
    depth.d.width = 1920;
    depth.d.height = 1080;
    depth.d.samples = 1;
    uint32_t rect[4] = { 0, 0, 1280, 720 };
    rt target = { .v = &depth, .layers = 1 };
    CHECK(!nvn_motion_scene_depth(&depth));
    nvn_motion_candidate c = { 0 };
    CHECK(nvn_motion_capture_depth(&c, &target, 13, rect, rect));
    CHECK(!nvn_motion_confirm_depth(&c, NULL, 13, rect, rect));
    CHECK(nvn_motion_confirm_depth(&c, &depth, 13, rect, rect));
    vimg other = depth;
    CHECK(!nvn_motion_confirm_depth(&c, &other, 13, rect, rect));
    CHECK(!nvn_motion_confirm_depth(&c, &depth, 14, rect, rect));
    depth.pool_serial++;
    CHECK(!nvn_motion_confirm_depth(&c, &depth, 13, rect, rect));
    depth.pool_serial--;
    rect[2]--;
    CHECK(!nvn_motion_confirm_depth(&c, &depth, 13, rect, c.crop));
    CHECK(!nvn_motion_confirm_depth(&c, &depth, 13, c.viewport, rect));
    rect[0] = 1000;
    CHECK(!nvn_motion_capture_depth(&c, &target, 13, rect, rect));
    rect[0] = UINT32_MAX;
    CHECK(!nvn_motion_capture_depth(&c, &target, 13, rect, rect));
    rect[0] = 0;
    target.layer = 1;
    CHECK(!nvn_motion_capture_depth(&c, &target, 13, rect, rect));
}

TEST(nvn_pipe_motion_clears_in_a_fresh_command_buffer)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    static nvn_gfx st;
    replay r = { .st = &st };
    CHECK(nvn_vk_begin(&r));
    vimg *v = calloc(1, sizeof *v);
    CHECK(v);
    v->d.width = v->d.height = 8;
    v->d.target = v->d.samples = 1;
    v->format = VK_FORMAT_R8G8B8A8_UNORM;
    v->usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    pipe_image(v, 8);
    staging s;
    CHECK(nvn_vk_staging_new(&s, 256));
    VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkClearColorValue one = { .float32 = { 1, 1, 1, 1 } };
    VK(vkCmdClearColorImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, &one, 1, &range);
    CHECK(nvn_vk_flush(&r));
    CHECK(!nvn_vk_recording());
    CHECK(nvn_motion_clear_geometry(&r, v->image));
    CHECK(nvn_vk_recording());
    VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { 8, 8, 1 } };
    VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, s.buf, 1, &region);
    CHECK(nvn_vk_flush(&r));
    for (unsigned i = 0; i < 256; ++i)
        CHECK_EQ(((const uint8_t *)s.map)[i], 0);
    nvn_vk_staging_free(&s);
    nvn_vk_image_drop(v);
}

TEST(nvn_pipe_jitter_follows_scene_depth_across_sparse_viewport_sets)
{
    static nvn_gfx st;
    static vimg depth, shadow, colour;
    st.depth.v = &depth;
    st.ncolor = 8;
    const float px[2] = { -0.25f, 0.375f };
    /* Depth prepass, then a G-buffer with slots 1 to 4. Each sets its own viewport. */
    for (unsigned pass = 0; pass < 2; ++pass) {
        if (pass)
            for (unsigned i = 1; i <= 4; ++i)
                st.color[i].v = &colour;
        VkViewport vp = { (float)pass, 720, 1280, -720, 0, 1 };
        bool scene = nvn_motion_jitter_depth(&st, &depth, NULL);
        nvn_motion_shift_viewports(&vp, 1, px, scene);
        CHECK(vp.x == (float)pass + px[0]);
        CHECK(vp.y == 720 + px[1]);
    }
    CHECK(nvn_motion_jitter_depth(&st, &shadow, &depth));
    st.depth.v = &shadow;
    CHECK(!nvn_motion_jitter_depth(&st, &depth, NULL));
    st.depth.v = NULL;
    CHECK(!nvn_motion_jitter_depth(&st, &depth, NULL));
}

/* A vertex program with no camera bank. A one-pixel strip starts at x=3.25, so the second phase crosses
 * the sample at 3.5 and lights column 4 instead of 3. No phase should move a UI draw. */
TEST(nvn_pipe_jitter_moves_a_one_pixel_line_without_a_camera_bank)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    CHECK(nvn_draw_layouts());
    static nvn_gfx st;
    replay r = { .st = &st };
    CHECK(nvn_vk_begin(&r));
    vimg *a = calloc(1, sizeof *a);
    CHECK(a);
    a->d.width = a->d.height = 8;
    a->d.target = a->d.samples = 1;
    a->format = VK_FORMAT_R8G8B8A8_UNORM;
    a->usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    pipe_image(a, 8);
    staging s;
    CHECK(nvn_vk_staging_new(&s, 256));
    st.ncolor = 1;
    st.color[0] = (rt){ .v = a, .view = a->view };
    VkShaderModule vs = make_module(rate_vert, sizeof rate_vert), fs = make_module(rate_frag, sizeof rate_frag);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, a->format, 16);
    k.nattr = k.nbind = 0;
    k.sample_mask = 1;
    VkPipeline pp = nvn_pipe_graphics(&k);
    CHECK(pp);
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&r, &area));
    VkClearAttachment clear = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT };
    VkClearRect rect = { .rect = area, .layerCount = 1 };
    VK(vkCmdClearAttachments)(g.cb, 1, &clear, 1, &rect);
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pp);
    nvn_pipe_set_dynamic(g.cb, &k);
    bool dynamic_count = nvn_pipe_dynamic_count(&k);
    if (dynamic_count)
        VK(vkCmdSetScissorWithCount)(g.cb, 1, &area);
    else
        VK(vkCmdSetScissor)(g.cb, 0, 1, &area);
    VK(vkCmdSetLineWidth)(g.cb, 1);
    VK(vkCmdSetDepthBias)(g.cb, 0, 0, 0);
    VK(vkCmdSetBlendConstants)(g.cb, st.blend_color);
    for (unsigned row = 0; row < 3; row++) {
        VkViewport vp = { 3.25f, (float)row, 1, 1, 0, 1 };
        const float px[2] = { row ? 0.375f : 0, 0 };
        nvn_motion_shift_viewports(&vp, 1, px, row != 2);
        if (dynamic_count)
            VK(vkCmdSetViewportWithCount)(g.cb, 1, &vp);
        else
            VK(vkCmdSetViewport)(g.cb, 0, 1, &vp);
        VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
    }
    nvn_vk_end_rendering();
    nvn_vk_barrier(g.cb);
    VkBufferImageCopy reg = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { 8, 8, 1 } };
    VK(vkCmdCopyImageToBuffer)(g.cb, a->image, VK_IMAGE_LAYOUT_GENERAL, s.buf, 1, &reg);
    CHECK(nvn_vk_flush(&r));
    /* A hardware rasterizer snaps a viewport's fractional edge to its own sub-pixel grid and may cover column 4 of the
     * unshifted strip as well (an RTX 3090 does, 3.25 + 1 reaching 4.25); the shifted one must still leave column 3
     * and light only column 4, and no row may touch any other column. */
    for (unsigned row = 0; row < 3; row++)
        for (unsigned x = 0; x < 8; x++) {
            uint8_t got = s.map[4 * (row * 8 + x) + 3];
            if (g.device_on_cpu || x != 4 || row == 1)
                CHECK_EQ(got, x == (row == 1 ? 4u : 3u) ? 255u : 0u);
            else
                CHECK(got == 0 || got == 255);
        }
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
    nvn_vk_staging_free(&s);
    nvn_vk_image_drop(a);
}

/** @brief Hardware A/B: run this test in two fresh processes with RL_VRS_TEST=nv and RL_VRS_TEST=khr.
 * Compare nv.bin and khr.bin (64x64 RGBA8 followed by the uint64_t fragment invocation count) in a private
 * working directory. Opt-in because both extensions, all seven tile rates and pipeline statistics are not portable.
 * The triangle covers the image; gl_FragCoord makes each invocation's footprint visible in the output. */
TEST(nvn_shading_rate_hardware_grid)
{
    const char *mode = getenv("RL_VRS_TEST");
    if (!T_PREREQUISITE("RL_VRS_TEST is set", mode != NULL))
        return;
    bool khr = !strcmp(mode, "khr");
    CHECK(khr || !strcmp(mode, "nv"));
    if (khr)
        nvn_vk_test_prefer_khr();
    nvn_probes probes;
    CHECK(nvn_vk_probes(&probes));
    CHECK(nvn_draw_layouts());
    CHECK(g.query_ok);
    CHECK(g.shading_rate_image != khr);
    uint8_t pal[16] = {5, 5, 5, 5, 7, 7, 7, 7, 8, 8, 8, 10, 10, 11, 8, 11}, lut[16];
    if (khr)
        CHECK(nvn_khr_palette(pal, g.khr_rates[0], lut));
    static nvn_gfx st;
    replay r = {.st = &st};
    CHECK(nvn_vk_begin(&r));
    vimg *ims[2] = {calloc(1, sizeof(vimg)), calloc(1, sizeof(vimg))};
    CHECK(ims[0] && ims[1]);
    staging s;
    CHECK(nvn_vk_staging_new(&s, 16384));
    for (unsigned i = 0; i < 16; i++)
        s.map[i] = i;
    for (unsigned i = 0; i < 2; i++) {
        vimg *a = ims[i];
        unsigned w = i ? 64 : 4;
        test_target(a, w, i ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R8_UINT,
                    i ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : (khr ? VK_IMAGE_USAGE_SAMPLED_BIT : 0x100u));
    }
    VkBufferImageCopy reg = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {4, 4, 1}};
    VK(vkCmdCopyBufferToImage)(g.cb, s.buf, ims[0]->image, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
    nvn_vk_barrier(g.cb);
    st.ncolor = 1;
    st.color[0] = (rt){.v = ims[1], .view = ims[1]->view};
    memcpy(st.shading.palette[0], pal, 16);
    if (khr) {
        st.shading.grid = (VkExtent2D){4, 4};
        st.shading.attachment = nvn_vk_rate_attachment(&r, ims[0], lut);
        CHECK(st.shading.attachment);
    } else
        st.shading.view = ims[0]->view;
    VkQueryPool qp;
    VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS,
                                .queryCount = 1,
                                .pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT};
    CHECK(!VK(vkCreateQueryPool)(g.dev, &qi, NULL, &qp));
    VK(vkCmdResetQueryPool)(g.cb, qp, 0, 1);
    nvn_pipe_key k;
    VkShaderModule vs = make_module(rate_vert, sizeof rate_vert), fs = make_module(rate_frag, sizeof rate_frag);
    CHECK(vs && fs);
    make_key(&k, vs, fs, ims[1]->format, 16);
    k.nattr = k.nbind = 0;
    k.sample_mask = 1;
    k.viewport_swizzle = NVN_VIEWPORT_SWIZZLE_IDENTITY;
    k.shading_rate = khr ? 2 : 1;
    VkPipeline pp = nvn_pipe_graphics(&k);
    CHECK(pp);
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&r, &area));
    nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pp);
    nvn_pipe_set_dynamic(g.cb, &k);
    nvn_shading_rate_bind(&st);
    VkViewport vp = {0, 0, 64, 64, 0, 1};
    VK(vkCmdSetViewport)(g.cb, 0, 1, &vp);
    VK(vkCmdSetScissor)(g.cb, 0, 1, &area);
    VK(vkCmdSetLineWidth)(g.cb, 1);
    VK(vkCmdSetDepthBias)(g.cb, 0, 0, 0);
    VK(vkCmdSetBlendConstants)(g.cb, st.blend_color);
    VK(vkCmdBeginQuery)(g.cb, qp, 0, 0);
    VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
    VK(vkCmdEndQuery)(g.cb, qp, 0);
    nvn_vk_end_rendering();
    nvn_vk_barrier(g.cb);
    reg.imageExtent = (VkExtent3D){64, 64, 1};
    VK(vkCmdCopyImageToBuffer)(g.cb, ims[1]->image, VK_IMAGE_LAYOUT_GENERAL, s.buf, 1, &reg);
    CHECK(nvn_vk_flush(&r));
    uint64_t n = 0;
    CHECK(!VK(vkGetQueryPoolResults)(g.dev, qp, 0, 1, 8, &n, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
    CHECK(n > 0 && n < 4096);
    /* The observed palette 55557777888aab8b selects one invocation per 1, 2, 4, 8 or 16 pixels. */
    static const unsigned pixels[16] = {1, 1, 1, 1, 2, 2, 2, 2, 4, 4, 4, 8, 8, 16, 4, 16};
    for (unsigned tile = 0; tile < 16; tile++) {
        unsigned unique = 0;
        uint32_t colors[256];
        for (unsigned j = 0; j < 256; j++) {
            unsigned x = (tile % 4) * 16 + j % 16, y = (tile / 4) * 16 + j / 16;
            uint32_t color;
            memcpy(&color, s.map + 4 * (64 * y + x), 4);
            unsigned i = 0;
            while (i < unique && colors[i] != color)
                i++;
            if (i == unique)
                colors[unique++] = color;
        }
        CHECK_EQ(unique, 256u / pixels[tile]);
    }
    char path[PATH_MAX];
    int fd = t_mkstemp(path, sizeof path, khr ? "vrs-khr-XXXXXX" : "vrs-nv-XXXXXX");
    CHECK(fd >= 0);
    FILE *o = fdopen(fd, "wb");
    CHECK(o);
    CHECK_EQ(fwrite(s.map, 1, 16384, o), 16384);
    CHECK_EQ(fwrite(&n, sizeof n, 1, o), 1);
    CHECK_EQ(fclose(o), 0);
    CHECK_EQ(remove(path), 0);
    t_note("VRS %s invocations=%llu\n", khr ? "KHR" : "NV", (unsigned long long)n);
    VK(vkDestroyQueryPool)(g.dev, qp, NULL);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
    nvn_vk_staging_free(&s);
    nvn_vk_image_drop(ims[0]);
    nvn_vk_image_drop(ims[1]);
}

TEST(nvn_pipe_a_shading_rate_image_makes_its_own_pre_raster_library_only)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    CHECK(nvn_draw_layouts());
    if (!T_NEED_FEATURE("shading rate image", g.shading_rate_image))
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
    if (!T_NEED_NVN(&probes))
        return;
    CHECK(nvn_draw_layouts());
    if (!T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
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

TEST(nvn_pipe_patch_size_selects_and_reuses_only_patch_pipelines)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    if (!T_NEED_FEATURE("tessellation shaders", g.tessellation_shader)) {
        return;
    }
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv),
                   tc = make_module(tesc_spv, sizeof tesc_spv), te = make_module(tese_spv, sizeof tese_spv);
    CHECK(vs && fs && tc && te);
    nvn_pipe_key tri;
    make_key(&tri, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    VkPipeline triangles = nvn_pipe_graphics(&tri);
    CHECK(triangles != NULL);
    nvn_pipe_key k = tri;
    k.mods[3] = nvn_module_wrap(tc);
    k.mods[4] = nvn_module_wrap(te);
    nvn_gfx st = { 0 };
    nvn_gfx_init(&st);
    replay r = { .st = &st };
    const uint32_t sizes[] = { 3, 4, 3 };
    VkPipeline patches[3];
    for (unsigned i = 0; i < 3; i++) {
        nvn_cmd cmd = { .op = NVN_CMD_SET_PATCH_SIZE, .x = { 0, sizes[i] } };
        CHECK_EQ(nvn_draw_cmd(&r, &cmd), RL_OK);
        CHECK(nvn_draw_topology(&st, NVN_DRAW_PATCHES, &k));
        CHECK_EQ(k.topology, VK_PRIMITIVE_TOPOLOGY_PATCH_LIST);
        CHECK_EQ(k.patch_points, sizes[i]);
        patches[i] = nvn_pipe_graphics(&k);
        CHECK(patches[i] != NULL);
        CHECK(nvn_draw_topology(&st, NVN_DRAW_TRIANGLES, &tri));
        CHECK_EQ(tri.patch_points, 0);
        CHECK(nvn_pipe_graphics(&tri) == triangles);
    }
    CHECK(patches[0] != patches[1]);
    CHECK(patches[0] == patches[2]);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
    VK(vkDestroyShaderModule)(g.dev, tc, NULL);
    VK(vkDestroyShaderModule)(g.dev, te, NULL);
}

/** @brief spirv-as: pass location 0 to Position and color; InstanceIndex selects the viewport. */
static const uint32_t indexed_vert[] = {
    0x7230203, 0x10500, 0x70000, 19, 0, 0x20011, 1, 0x20011, 57, 0x20011,
    70, 0x3000e, 0, 1, 0xa000f, 0, 1, 0x6e69616d, 0, 2,
    3, 4, 5, 6, 0x40047, 2, 11, 0, 0x40047, 3,
    11, 10, 0x40047, 6, 11, 43, 0x40047, 4, 30, 0,
    0x40047, 5, 30, 0, 0x20013, 7, 0x30021, 8, 7, 0x30016,
    9, 32, 0x40017, 10, 9, 4, 0x40015, 11, 32, 1,
    0x40020, 12, 3, 10, 0x40020, 13, 3, 11, 0x40020, 14,
    1, 10, 0x40020, 15, 1, 11, 0x4003b, 12, 2, 3,
    0x4003b, 13, 3, 3, 0x4003b, 14, 4, 1, 0x4003b, 15,
    6, 1, 0x4003b, 12, 5, 3, 0x50036, 7, 1, 0,
    8, 0x200f8, 16, 0x4003d, 10, 17, 4, 0x3003e, 2, 17,
    0x3003e, 5, 17, 0x4003d, 11, 18, 6, 0x3003e, 3, 18,
    0x100fd, 0x10038,
};

TEST(nvn_pipe_indexed_swizzle_selects_the_final_position_and_shares_identity_counts)
{
    uint32_t axes[] = { 0x6421, 0x6402 };
    size_t n = 0;
    uint32_t *words = nvn_spirv_swizzle(indexed_vert, sizeof indexed_vert / 4, axes, 2, &n);
    CHECK(words != NULL);
    unsigned selects = 0, index_loads = 0;
    for (size_t i = 5; i < n; i += words[i] >> 16) {
        CHECK(words[i] >> 16);
        selects += (words[i] & 65535) == 169;
        index_loads += (words[i] & 65535) == 61 && words[i + 3] == 3;
    }
    CHECK_EQ(selects, 4u);
    CHECK_EQ(index_loads, 1u);
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("multiple viewports", g.multi_viewport)) {
        free(words);
        return;
    }
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(words, n * 4), fs = make_module(frag_spv, sizeof frag_spv);
    free(words);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    k.last_viewport = 1;
    k.extra_swizzles[0] = NVN_VIEWPORT_SWIZZLE_IDENTITY;
    VkPipeline two = nvn_pipe_graphics(&k);
    CHECK(two != NULL);
    k.last_viewport = 0;
    k.extra_swizzles[0] = 0;
    VkPipeline one = nvn_pipe_graphics(&k);
    CHECK(one);
    /* The shader already selects axes itself. Identity viewport state needs
     * only a dynamic count, not a second pre-raster library. */
    if (nvn_pipe_uses_libraries())
        CHECK(one == two);
    k.last_viewport = 1;
    k.extra_swizzles[0] = 0x6402;
    CHECK(!nvn_pipe_dynamic_count(&k));
    /* Wrapped test modules have no source for the emulated swizzle path. */
    if (g.viewport_swizzle) {
        VkPipeline changed = nvn_pipe_graphics(&k);
        CHECK(changed && changed != one);
    }
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipe_a_pipeline_with_a_geometry_program_is_made_whole_once)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    if (!T_NEED_FEATURE("geometry shaders", g.geometry_shader)) {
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
    if (!T_NEED_NVN(&probes))
        return;
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "nvn_pipe_cache_test_XXXXXX"));
    char path[PATH_MAX + 128];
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
        CHECK(!memcmp(magic, "RLPLC002", 8));
        fclose(f);
    }
    uint64_t written = nvn_pipe_cache_bytes();
    CHECK(written > 0);
    char why[400];
    uint64_t len = 0;
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), written);
    CHECK(nvn_pipe_cache_read(path, &len, why, sizeof why));
    CHECK_EQ(len, written);
    flip_byte(path, 8 + 64 + 3);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), 0u);
    CHECK(!nvn_pipe_cache_read(path, &len, why, sizeof why) && strstr(why, "another device or driver"));
    flip_byte(path, 8 + 64 + 3);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), written);
    flip_byte(path, 200);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), 0u);
    CHECK(!nvn_pipe_cache_read(path, &len, why, sizeof why) && strstr(why, "checksum"));
    flip_byte(path, 200);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), written);
    /* An older runtime's single cache (RLPLC001, the same header) is named as such, with why it is not converted. */
    FILE *mf = fopen(path, "r+b");
    CHECK(mf && fwrite("RLPLC001", 1, 8, mf) == 8);
    if (mf)
        fclose(mf);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), 0u);
    CHECK(!nvn_pipe_cache_read(path, &len, why, sizeof why) && strstr(why, "RLPLC001") && strstr(why, "host memory"));
    mf = fopen(path, "r+b");
    CHECK(mf && fwrite("RLPLC002", 1, 8, mf) == 8);
    if (mf)
        fclose(mf);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), written);
    /* A torn file (cut short by a writer that died) is discarded, not read. */
    /* the 192-byte header (magic, checksum, identity, body size) stays and the body loses its last byte */
    CHECK_EQ(truncate(path, (off_t)(8 + 64 + 112 + 8 + written - 1)), 0);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_cache_bytes(), 0u);
    CHECK(!nvn_pipe_cache_read(path, &len, why, sizeof why) && strstr(why, "cut short"));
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
    if (!T_NEED_NVN(&probes))
        return;
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "nvn_pipe_drivers_XXXXXX"));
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
        char pa[PATH_MAX + 128], pb[PATH_MAX + 128];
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

TEST(nvn_pipe_without_libraries_makes_whole_pipelines_and_warms_no_stage)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "nvn_pipe_mono_XXXXXX"));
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
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/" ZU "/pipeline-cache.bin", dir);
    remove(path);
    rm_cache_dir(dir);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

/**
 * The keys file at path rewritten in the format before nvn_pipe_key had coverage truncation and the modulation table
 * (RLPLK001, those 24 bytes missing from each record) is converted, and the launch warms the same records; a format
 * this runtime does not know is discarded with a reason naming it, and the launch warms none.
 */
static void keys_older_formats(const char *path)
{
    const size_t at = offsetof(nvn_pipe_rec, k) + offsetof(nvn_pipe_key, coverage_truncate);
    const size_t grow = offsetof(nvn_pipe_key, alpha_to_coverage) - offsetof(nvn_pipe_key, coverage_truncate);
    const size_t size = sizeof(nvn_pipe_rec), old_size = size - 32 - grow, head_n = 8 + 112 + 8;
    CHECK_EQ(grow, 24u);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (!f)
        return;
    static uint8_t cur[8 + 112 + 8 + 3 * sizeof(nvn_pipe_rec)];
    size_t got = fread(cur, 1, sizeof cur, f);
    fclose(f);
    CHECK_EQ(got, head_n + 3 * size);
    CHECK(!memcmp(cur, "RLPLK003", 8));
    static uint8_t old[sizeof cur];
    memcpy(old, cur, head_n);
    memcpy(old, "RLPLK001", 8);
    uint32_t os = (uint32_t)old_size;
    memcpy(old + 8 + 112, &os, 4);
    for (size_t i = 0; i < 3; i++) {
        const uint8_t *from = cur + head_n + i * size;
        uint8_t *to = old + head_n + i * old_size;
        for (size_t j = 0; j < grow; j++)
            CHECK_EQ(from[at + j], 0u);
        memcpy(to, from, at);
        memcpy(to + at, from + at + grow, old_size - at);
    }
    f = fopen(path, "wb");
    CHECK(f && fwrite(old, 1, head_n + 3 * old_size, f) == head_n + 3 * old_size);
    if (f)
        fclose(f);
    char why[300];
    uint32_t n = 0;
    nvn_pipe_rec *r = nvn_pipe_keys_read(path, &n, NULL, why, sizeof why);
    CHECK(r != NULL);
    CHECK_EQ(n, 3u);
    CHECK(strstr(why, "converted") != NULL);
    if (r)
        CHECK(!memcmp(r, cur + head_n, 3 * size));
    free(r);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_recorded(), 3u);
    for (uint32_t i = 0; i < 3; i++)
        CHECK(nvn_pipe_recorded_at(i) && !memcmp(nvn_pipe_recorded_at(i), cur + head_n + i * size, size));
    memcpy(old, "RLPLK009", 8);
    f = fopen(path, "wb");
    CHECK(f && fwrite(old, 1, head_n + 3 * old_size, f) == head_n + 3 * old_size);
    if (f)
        fclose(f);
    r = nvn_pipe_keys_read(path, &n, NULL, why, sizeof why);
    CHECK(r == NULL);
    CHECK(strstr(why, "RLPLK009") != NULL && strstr(why, "cannot read or convert") != NULL);
    free(r);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_recorded(), 0u);
    f = fopen(path, "wb");
    CHECK(f && fwrite(cur, 1, head_n + 3 * size, f) == head_n + 3 * size);
    if (f)
        fclose(f);
}

/** @brief Write a word to the little-endian legacy keys file. */
static void keys_v1_word(uint8_t *p, uint32_t w)
{
    for (unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(w >> (8 * i));
}

TEST(nvn_pipe_legacy_keys_preserve_fields_across_inserted_and_appended_state)
{
    /* Fixed RLPLK001 disk offsets, independent of the current struct and the converter's offsets. */
    enum { ID_BYTES = 112, V1_BYTES = 7080, KEY0 = 4, KEY5 = 4 + 5 * 65, COVERAGE_TO_COLOR = 1916,
           ALPHA_TO_COVERAGE = 1920, SPEC_COUNT = 1928, SPEC_MAP = 1960, SPEC_VALUE = 6056 };
    CHECK_EQ(sizeof(nvn_pipe_rec), 7104u + 32u);
    uint8_t file[8 + ID_BYTES + 8 + 2 * V1_BYTES] = { 0 };
    memcpy(file, "RLPLK001", 8);
    keys_v1_word(file + 8 + ID_BYTES, V1_BYTES);
    keys_v1_word(file + 8 + ID_BYTES + 4, 2);
    uint8_t *graphics = file + 8 + ID_BYTES + 8;
    uint8_t *compute = graphics + V1_BYTES;
    keys_v1_word(graphics, NVN_REC_GRAPHICS);
    memcpy(graphics + KEY0, "fixture-vertex", sizeof "fixture-vertex");
    keys_v1_word(graphics + COVERAGE_TO_COLOR, 3);
    keys_v1_word(graphics + ALPHA_TO_COVERAGE, 4);
    keys_v1_word(compute, NVN_REC_COMPUTE);
    memcpy(compute + KEY5, "fixture-compute", sizeof "fixture-compute");
    keys_v1_word(compute + SPEC_COUNT, 3);
    nvn_pipe_rec want[2];
    memset(want, 0, sizeof want);
    want[0].kind = NVN_REC_GRAPHICS;
    memcpy(want[0].keys[0], "fixture-vertex", sizeof "fixture-vertex");
    want[0].k.coverage_to_color = 3;
    want[0].k.alpha_to_coverage = 4;
    want[1].kind = NVN_REC_COMPUTE;
    memcpy(want[1].keys[5], "fixture-compute", sizeof "fixture-compute");
    want[1].k.nspec[0] = 3;
    for (uint32_t i = 0; i < 3; i++) {
        uint32_t id = 97 + 313 * i, offset = 4 * i, value = 0x12345678u + 17 * i;
        uint8_t *entry = compute + SPEC_MAP + 16 * i;
        keys_v1_word(entry, id);
        keys_v1_word(entry + 4, offset);
        keys_v1_word(entry + 8, 4);
        keys_v1_word(compute + SPEC_VALUE + offset, value);
        want[1].k.spec_map[0][i] = (VkSpecializationMapEntry){ id, offset, 4 };
        want[1].k.spec[0][i] = value;
    }
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "nvn_pipe_v1_keys_XXXXXX"));
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/pipeline-keys.bin", dir);
    FILE *f = fopen(path, "wb");
    bool written = f && fwrite(file, 1, sizeof file, f) == sizeof file;
    if (f)
        written = fclose(f) == 0 && written;
    char why[300];
    uint32_t n = 0;
    nvn_pipe_rec *r = nvn_pipe_keys_read(path, &n, NULL, why, sizeof why);
    bool matches = r && n == 2 && !memcmp(r, want, sizeof want);
    free(r);
    remove(path);
    rmdir(dir);
    CHECK(written);
    CHECK_EQ(n, 2u);
    CHECK(strstr(why, "converted") != NULL);
    CHECK(matches);
}

/** @brief Populate the libraries on a different thread, as a warm-up job does. */
static void *warm_draw_variant(void *arg)
{
    nvn_pipe_screen_quiet();
    return nvn_pipe_graphics(arg);
}

TEST(nvn_pipe_records_the_exact_texture_kinds_queued_behind_a_ready_library)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        return;
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "nvn_pipe_spec_XXXXXX"));
    setenv("RELIFT_PIPELINE_CACHE", dir, 1);
    nvn_pipe_cache_uuid_for_test(zero_uuid);
    nvn_pipe_init();
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    char vert[65] = "vertex", frag[65] = "fragment";
    const char *keys[5] = { vert, frag };
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    k.nspec[1] = 1;
    k.spec_map[1][0] = (VkSpecializationMapEntry){ NVN_FETCH_KIND_SPEC, 0, 4 };
    k.spec[1][0] = NVN_KIND_AT_RUN_TIME;
    char trace[300];
    snprintf(trace, sizeof trace, "%s/demand.log", dir);
    nvn_vk_tline_open(trace);
    VkPipeline generic = nvn_pipe_graphics(&k);
    CHECK(generic);
    nvn_pipe_record_graphics(keys, &k);
    uint32_t before, after, graphics, compute;
    nvn_pipe_held(&before, &graphics, &compute);
    k.spec[1][0] = 2;
    CHECK(nvn_pipe_graphics(&k) == generic);
    nvn_pipe_record_graphics(keys, &k);
    nvn_vk_tline_open(NULL);
    FILE *events = fopen(trace, "r");
    CHECK(events);
    char row[256];
    unsigned blocking = 0, fallback = 0;
    while (fgets(row, sizeof row, events)) {
        if (row[0] != 'V')
            continue;
        unsigned long long start, end;
        CHECK_EQ(sscanf(row, "V %llu %llu", &start, &end), 2);
        CHECK(end >= start);
        blocking += strstr(row, " direct ") != NULL || strstr(row, " demand ") != NULL;
        fallback += strstr(row, " generic ") != NULL;
    }
    fclose(events);
    remove(trace);
    CHECK_EQ(blocking, 2u);
    CHECK_EQ(fallback, 1u);
    /* Join the queued make before releasing its shader module or resetting the cache. */
    for (unsigned i = 0; i < 5000; i++) {
        nvn_pipe_held(&after, &graphics, &compute);
        if (after > before)
            break;
        rl_sleep_ns(1000000);
    }
    CHECK(after > before);
    /* A hit on another thread's work is still a variant the game requested. */
    k.alpha_to_coverage = 1u | NVN_A2C_DITHER;
    k.spec[1][0] = 0;
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, warm_draw_variant, &k), 0);
    void *ready = NULL;
    pthread_join(worker, &ready);
    CHECK(ready && nvn_pipe_graphics(&k) == ready);
    nvn_pipe_record_graphics(keys, &k);
    nvn_pipe_save();
    nvn_pipe_init();
    uint32_t count = nvn_pipe_recorded();
    bool exact = count >= 2 && nvn_pipe_recorded_at(1)->k.spec[1][0] == 2;
    const nvn_pipe_rec *hit = nvn_pipe_recorded_at(2);
    CHECK(hit && hit->k.alpha_to_coverage == k.alpha_to_coverage && hit->k.spec[1][0] == 0);
    unsetenv("RELIFT_PIPELINE_CACHE");
    nvn_pipe_cache_uuid_for_test(NULL);
    nvn_pipe_init();
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/" ZU "/pipeline-keys.bin", dir);
    remove(path);
    snprintf(path, sizeof path, "%s/" ZU "/pipeline-cache.bin", dir);
    remove(path);
    rm_cache_dir(dir);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
    CHECK_EQ(count, 3u);
    CHECK(exact);
}

TEST(nvn_pipe_records_what_the_game_made_and_reads_it_back_on_the_same_device)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "nvn_pipe_keys_XXXXXX"));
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
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/" ZU "/pipeline-keys.bin", dir);
    keys_older_formats(path);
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

TEST(nvn_pipe_shipped_keys_are_a_compatible_cold_install_fallback)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    char root[PATH_MAX], tables[PATH_MAX], local[PATH_MAX + 128], shipped[PATH_MAX + 128];
    CHECK(t_mkdtemp(root, sizeof root, "pipeline-local-XXXXXX"));
    CHECK(t_mkdtemp(tables, sizeof tables, "pipeline-shipped-XXXXXX"));
    CHECK_EQ(setenv("RELIFT_PIPELINE_CACHE", root, 1), 0);
    CHECK_EQ(setenv("RELIFT_NVN_TABLES", tables, 1), 0);
    nvn_pipe_cache_uuid_for_test(zero_uuid);
    nvn_pipe_init();
    nvn_pipe_record_compute("shipped-program", 0, NULL, NULL);
    nvn_pipe_save();
    snprintf(local, sizeof local, "%s/" ZU "/pipeline-keys.bin", root);
    snprintf(shipped, sizeof shipped, "%s/pipelines-" ZU ".bin", tables);
    CHECK_EQ(rename(local, shipped), 0);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_recorded(), 1u);
    CHECK(!strcmp(nvn_pipe_recorded_at(0)->keys[5], "shipped-program"));

    flip_byte(shipped, 8 + 16);
    nvn_pipe_init();
    CHECK_EQ(nvn_pipe_recorded(), 0u);
    CHECK(nvn_draw_layouts());
    VkShaderModule cs = make_module(empty_compute, sizeof empty_compute);
    CHECK(cs != NULL);
    CHECK(nvn_pipe_compute(nvn_module_wrap(cs), 0, NULL, NULL) != NULL);
    nvn_pipe_record_compute("player-program", 0, NULL, NULL);
    nvn_pipe_save();
    flip_byte(shipped, 8 + 16);
    nvn_pipe_init();
    bool player = false;
    for (uint32_t i = 0; i < nvn_pipe_recorded(); i++)
        player |= !strcmp(nvn_pipe_recorded_at(i)->keys[5], "player-program");
    CHECK(player);
    VK(vkDestroyShaderModule)(g.dev, cs, NULL);
    CHECK_EQ(remove(local), 0);
    CHECK_EQ(remove(shipped), 0);
    CHECK_EQ(rmdir(tables), 0);
    rm_cache_dir(root);
    unsetenv("RELIFT_PIPELINE_CACHE");
    unsetenv("RELIFT_NVN_TABLES");
    nvn_pipe_cache_uuid_for_test(NULL);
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

TEST(nvn_pipe_new_registration_handles_are_bounded)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        return;
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    k.nspec[1] = 2;
    k.spec_map[1][0] = (VkSpecializationMapEntry){ 0x400, 0, 4 };
    k.spec_map[1][1] = (VkSpecializationMapEntry){ NVN_FETCH_KIND_SPEC, 4, 4 };
    k.spec[1][1] = NVN_KIND_AT_RUN_TIME;
    uint32_t before, after, graphics, compute;
    nvn_pipe_held(&before, &graphics, &compute);
    for (unsigned i = 0; i < 130; i++) {
        k.spec[1][0] = i;
        CHECK(nvn_pipe_cache_fragment(&k));
    }
    nvn_pipe_held(&after, &graphics, &compute);
    CHECK_EQ(after, before);
    for (unsigned i = 0; i < 130; i++) {
        k.spec[1][0] = i;
        CHECK(nvn_pipe_warm_registered(&k, 1));
        CHECK(nvn_pipe_warm_registered(&k, 1));
    }
    nvn_pipe_held(&after, &graphics, &compute);
    CHECK_EQ(after - before, 128u);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
}

TEST(nvn_pipe_warm_vertex_covers_mismatched_float_inputs)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        return;
    /* A pre-existing variant models the module cache, not the pipeline cache. */
    nvn_module vs = { .id = 0x12340, .stage = NVN_STAGE_VERTEX, .outputs = 0x7f, .nvariants = 1 };
    vs.variants[0].mask = 0x80;
    nvn_module fs = { .id = 0x12350, .stage = 1, .inputs = 0xff, .float_inputs = 2 };
    nvn_module *mods[5] = { &vs, &fs };
    nvn_pipe_key warm;
    nvn_warm_key(&warm, &vs, 0);
    nvn_shader_id link[5] = { 0 };
    CHECK(nvn_module_link(mods, link));
    CHECK_EQ(link[0], vs.id | 1u);
    CHECK_EQ(warm.mods[0], link[0]);
    CHECK_EQ(link[1], fs.id);
    vs.outputs = 0x29;
    vs.variants[0].mask = 0xd6;
    fs.inputs = 0x2d;
    nvn_warm_key(&warm, &vs, 0);
    CHECK(nvn_module_link(mods, link));
    CHECK_EQ(warm.mods[0], vs.id | 1u);
    CHECK_EQ(link[0], warm.mods[0]);
    if (g.max_vertex_output_components >= 68) {
        vs.outputs = 0xff;
        vs.variants[0].mask = 0x100;
        fs.inputs = 0x1ff;
        nvn_warm_key(&warm, &vs, 0);
        CHECK(nvn_module_link(mods, link));
        CHECK_EQ(link[0], vs.id | 1u);
        CHECK_EQ(warm.mods[0], link[0]);
    }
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
    /* The first draw explicitly stores every sample even with coverage disabled. */
    m.a2c = true;
    nvn_pipe_key draw = k;
    CHECK_EQ(nvn_draw_a2c_spec_for_test(NULL, &m, &draw), RL_OK);
    nvn_warm_key(&k, &m, 1u);
    CHECK_EQ(k.nspec[1], draw.nspec[1]);
    CHECK_EQ(k.spec_map[1][1].constantID, draw.spec_map[1][1].constantID);
    CHECK_EQ(k.spec[1][1], draw.spec[1][1]);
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
    if (!T_NEED_NVN(&probes))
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

static void *gate_warm_item(void *arg)
{
    (void)arg;
    nvn_pipe_screen_quiet();
    nvn_gate_enter();
    struct timespec ts = { 0, 10000000 };
    nanosleep(&ts, NULL);
    nvn_gate_leave();
    return NULL;
}

static void gate_wave(void)
{
    nvn_gate_src src = { 0 };
    nvn_gate_init(&src, 4, 0);
    pthread_t workers[4];
    for (unsigned i = 0; i < 4; ++i)
        CHECK(pthread_create(&workers[i], NULL, gate_warm_item, NULL) == 0);
    for (unsigned i = 0; i < 4; ++i)
        pthread_join(workers[i], NULL);
}

TEST(nvn_pipe_gate_yields_worker_capacity_to_frames)
{
    struct timespec gap = { 0, 300000000 };
    nanosleep(&gap, NULL);
    gate_wave();
    CHECK(nvn_gate_high_water() > 1);
    nvn_frame_presented(1);
    gate_wave();
    CHECK(nvn_gate_high_water() == 1);
    nvn_gate_init(NULL, 8, 0);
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
    CHECK_EQ(setenv("__GL_SHADER_DISK_CACHE", "0", 1), 0);
    CHECK_EQ(setenv("MESA_SHADER_CACHE_DISABLE", "true", 1), 0);
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        return;
    CHECK(nvn_draw_layouts());
    VkShaderModule vs = make_module(vert_spv, sizeof vert_spv), fs = make_module(frag_spv, sizeof frag_spv);
    CHECK(vs && fs);
    nvn_pipe_set_warmed(true);
    /* Constants no other test or earlier run uses, so no pipeline cache can answer them. */
    nvn_pipe_key a;
    uint32_t fresh = (uint32_t)rl_clock_ns() | 1u;
    make_key(&g_other_key, vs, fs, VK_FORMAT_R8G8B8A8_UNORM, 16);
    g_other_key.nspec[1] = 1;
    g_other_key.spec_map[1][0] = (VkSpecializationMapEntry){ 0x7001, 0, 4 };
    g_other_key.spec[1][0] = fresh;
    pthread_t t;
    CHECK_EQ(pthread_create(&t, NULL, make_quietly, NULL), 0);
    pthread_join(t, NULL);
    CHECK(g_other_ok);
    CHECK_EQ(g_quiet_late, 0u);
    a = g_other_key;
    a.spec[1][0] = fresh + 2;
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
 * with save, made cold and the cache written; else, after the warm-up, the count of late compiles they took (or -1),
 * or 254 when the cache file the device wrote is a bare header: a device that keeps no pipelines in its cache
 * (lavapipe answers every create that may not compile with VK_PIPELINE_COMPILE_REQUIRED) has none to find.
 */
static int libraries_in_a_process(const char *dir, bool save, uint32_t salt)
{
    if (fflush(NULL) != 0)
        return 1 << 8;
    pid_t pid = fork();
    if (pid < 0)
        return 1 << 8;
    if (pid) {
        int st = 0;
        return waitpid(pid, &st, 0) == pid ? st : 1 << 8;
    }
    /* Only the cache this test hands over may answer: the driver's own disk cache is off in the new process. */
    if (setenv("__GL_SHADER_DISK_CACHE", "0", 1) || setenv("MESA_SHADER_CACHE_DISABLE", "true", 1) ||
        setenv("RELIFT_PIPELINE_CACHE", dir, 1))
        _exit(1);
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("pipeline libraries", nvn_pipe_uses_libraries()))
        _exit(save ? t_result() : 1);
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
    if (!save && !T_NEED_FEATURE("persistent pipeline cache payload",
                                 !nvn_pipe_cache_bytes() || nvn_pipe_cache_bytes() > sizeof(VkPipelineCacheHeaderVersionOne)))
        _exit(t_result());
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
    if (late1 != late0) {
        fprintf(stderr, "pipeline cache: %llu late compiles\n", (unsigned long long)(late1 - late0));
        _exit(1);
    }
    _exit(0);
}

TEST(nvn_pipe_a_second_process_finds_its_libraries_in_the_cache_file_alone)
{
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "nvn_pipe_procs_XXXXXX"));
    uint32_t salt = (uint32_t)getpid() * 2654435761u | 1u;
    T_CHECK_CHILD(libraries_in_a_process(dir, true, salt), "cold pipeline-library fixture");
    if (t_stopped()) {
        rm_cache_dir(dir);
        return;
    }
    /* The first process made the vertex input, pre-raster, fragment and output libraries and their link cold; the
     * second, warmed, must take every one from the file without a compile. */
    int second = libraries_in_a_process(dir, false, salt);
    T_CHECK_CHILD(second, "warm pipeline-library fixture or persistent cache payload");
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

#if !defined(_WIN32) && !defined(__APPLE__)
/**
 * The child of nvn_draw_slots_made_before_the_layouts_get_their_pools, run in a fresh process (the layouts are made
 * once per process): batches are submitted before anything makes the draw layouts, so batch slots grow first (the
 * game's first nvnQueueFinish does this with the pipeline warm-up off). Then the layouts are made and every slot
 * a later batch records into must have its descriptor pool, slot 0 too. Each slot made before the layouts once kept a
 * null pool, and the first draw recorded into one crashed in vkAllocateDescriptorSets.
 * Without RL_SLOT_POOLS_CHILD it is a test that passes.
 */
TEST(nvn_draw_slots_made_before_the_layouts_child)
{
    if (!T_PREREQUISITE("RL_SLOT_POOLS_CHILD is set", getenv("RL_SLOT_POOLS_CHILD") != NULL))
        return;
    /* three batches: the slots grow to two and slot 1 records when the layouts are made, so slot 0, made at bring-up,
     * and slot 1 both predate them */
    for (int i = 0; i < 3; i++)
        CHECK(nvn_vk_test_submit_batch() != 0);
    CHECK(nvn_vk_ready());
    CHECK(nvn_draw_test_slot_has_pool());
    for (uint32_t i = 0; i < 2 * NVN_SLOTS; i++) {
        CHECK(nvn_vk_test_submit_batch() != 0);
        CHECK(nvn_draw_test_slot_has_pool());
    }
}

TEST(nvn_draw_slots_made_before_the_layouts_get_their_pools)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    CHECK(nvn_vk_test_submit_batch());
    char me[PATH_MAX];
    CHECK(rl_exe_path(me, sizeof me));
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        setenv("RELIFT_TEST_ONE", "nvn_draw_slots_made_before_the_layouts_child", 1);
        setenv("RL_SLOT_POOLS_CHILD", "1", 1);
        char *argv[] = { me, NULL };
        execv(me, argv);
        _exit(126);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}
#endif
static double now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
}

/* Cost of GPU breadcrumbs: RELIFT_CRUMB_BENCH=<pairs> runs matched off/on batches of 4000 small draws on the real
 * device and logs the recording time per draw and the batch's flush time for each arm. Without the variable it only
 * checks that the markers the device wrote name the last draw it ran. */
TEST(nvn_crumbs_cost_one_marker_pair_per_draw_and_the_device_reaches_the_last_draw)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("GPU breadcrumb extension", nvn_crumb_supported()))
        return;
    CHECK(nvn_crumb_on());
    CHECK(nvn_draw_layouts());
    const char *env = getenv("RELIFT_CRUMB_BENCH");
    unsigned pairs = env ? (unsigned)atoi(env) : 1, draws = env ? 4000 : 50;
    static nvn_gfx st;
    replay r = { .st = &st };
    CHECK(nvn_vk_begin(&r));
    vimg *a = calloc(1, sizeof *a);
    CHECK(a);
    a->d.width = a->d.height = 8;
    a->d.target = a->d.samples = 1;
    a->format = VK_FORMAT_R8G8B8A8_UNORM;
    a->usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    pipe_image(a, 8);
    st.ncolor = 1;
    st.color[0] = (rt){ .v = a, .view = a->view };
    VkShaderModule vs = make_module(rate_vert, sizeof rate_vert), fs = make_module(rate_frag, sizeof rate_frag);
    CHECK(vs && fs);
    nvn_pipe_key k;
    make_key(&k, vs, fs, a->format, 16);
    k.nattr = k.nbind = 0;
    k.sample_mask = 1;
    VkPipeline pp = nvn_pipe_graphics(&k);
    CHECK(pp);
    double rec[2] = { 0, 0 }, flush[2] = { 0, 0 };
    for (unsigned i = 0; i < 2 * pairs; i++) {
        int on = (int)((i + (i / 2)) & 1);
        nvn_crumb_test_force(on);
        CHECK(nvn_vk_begin(&r));
        VkRect2D area;
        CHECK(nvn_vk_begin_rendering(&r, &area));
        nvn_cmd_bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pp);
        nvn_pipe_set_dynamic(g.cb, &k);
        VK(vkCmdSetScissor)(g.cb, 0, 1, &area);
        VK(vkCmdSetLineWidth)(g.cb, 1);
        VK(vkCmdSetDepthBias)(g.cb, 0, 0, 0);
        VK(vkCmdSetBlendConstants)(g.cb, st.blend_color);
        VkViewport vp = { 0, 0, 8, 8, 0, 1 };
        VK(vkCmdSetViewport)(g.cb, 0, 1, &vp);
        uint64_t last = 0;
        double t0 = now_us();
        for (unsigned d = 0; d < draws; d++) {
            nvn_draw_crumb c = { .count = 3, .instances = 1, .pipe = (uintptr_t)pp };
            uint64_t m = nvn_crumb_before(&r, 'd', &c);
            VK(vkCmdDraw)(g.cb, 3, 1, 0, 0);
            nvn_crumb_after(m);
            last = m;
        }
        double t1 = now_us();
        nvn_vk_end_rendering();
        CHECK(nvn_vk_flush(&r));
        double t2 = now_us();
        rec[on] += t1 - t0;
        flush[on] += t2 - t1;
        if (on) {
            char text[2048];
            nvn_crumb_lost_text(text, sizeof text);
            /* the device finished every draw: nothing unfinished to name */
            CHECK_EQ(text[0], 0);
            CHECK(last > 0);
        }
    }
    nvn_crumb_test_force(-1);
    if (env)
        t_note("  crumb bench %u pairs x %u draws: record off %.1f ns/draw on %.1f ns/draw; flush off %.1f us on %.1f us per batch\n",
               pairs, draws, rec[0] * 1e3 / (pairs * draws), rec[1] * 1e3 / (pairs * draws), flush[0] / pairs, flush[1] / pairs);
    VK(vkDestroyShaderModule)(g.dev, vs, NULL);
    VK(vkDestroyShaderModule)(g.dev, fs, NULL);
    nvn_vk_image_drop(a);
}
