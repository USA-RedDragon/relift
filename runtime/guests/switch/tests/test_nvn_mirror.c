/**
 * @file test_nvn_mirror.c
 * @brief Memory pool mirrors (nvn_mirror.c) and placements (nvn_vk_place), forced on a host that could import: a CPU
 * write reaches a compute program that reads it, and the bytes the program writes reach guest memory when the batch
 * completes; a placement keeps its bytes through a finalize, a remake and its end.
 */
#include <sys/mman.h>
#include "nvn/nvn_module.h"
#include "nvn/nvn_pipe.h"
#include "nvn_index_test.h"
#include "nvn/nvn_async.h"
#include "nvn/nvn_mirror_index.h"
#include "nvn/nvn_sched.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "nvn/nvn_watch.h"
#include "vkdev.h"
#include "gdbstub.h"
#include "snapshot.h"
#include "tc.h"

#include <relift/settings.h>

#include <limits.h>
#include <pthread.h>
#include <time.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/**
 * @brief The tests here store into pools with plain stores that set no write marks and make no takes, so their mirrors
 * track by faults (the RELIFT_NVN_MIRROR_FAULTS path); the marks tests choose marks for theirs.
 */
__attribute__((constructor)) static void mirrors_by_faults(void) { nvn_mirror_marks_force(0); }

TEST(nvn_mirror_index_visits_every_alias_in_creation_order)
{
    /* Reverse-ordered starts, equal starts, a nested span and an adjacent, disjoint pair. */
    nvn_mirror_range ranges[] = { { 60, 72, 0, 0 }, { 20, 55, 0, 1 }, { 10, 20, 0, 2 },
                                  { 20, 30, 0, 3 }, { 14, 18, 0, 4 }, { 50, 80, 0, 5 } };
    nvn_mirror_range original[6];
    memcpy(original, ranges, sizeof ranges);
    nvn_mirror_index_build(ranges, 6);
    for (uint32_t lo = 0; lo < 84; lo++) {
        uint32_t hi = lo + 1;
        do {
            uint32_t hits[6], want = 0;
            uint32_t n = nvn_mirror_index_find(ranges, 6, lo, hi, hits, 6);
            for (uint32_t i = 0; i < 6; i++) {
                if (original[i].lo < hi && original[i].hi > lo) {
                    CHECK(want < n);
                    CHECK_EQ(hits[want], i);
                    want++;
                }
            }
            CHECK_EQ(n, want);
            CHECK_EQ(nvn_mirror_index_find(ranges, 6, lo, hi, hits, 2), want > 2 ? UINT32_MAX : want);
        } while (++hi <= 84);
    }
}

/** @brief Bytes of a page of the written-page bitmap. */
#define PAGE_BYTES 4096u

/** @brief Compute program: dst[i] = src[i] + 1 for i < n, through buffer references in push constants (glslang, SPIR-V 1.5). */
static const uint32_t copy_spv[] = {
    0x07230203, 0x00010500, 0x000d000b, 0x00000034, 0x00000000, 0x00020011,
    0x00000001, 0x00020011, 0x0000000b, 0x00020011, 0x000014e3, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x000014e4, 0x00000001, 0x0007000f, 0x00000005, 0x00000004, 0x6e69616d,
    0x00000000, 0x0000000b, 0x00000014, 0x00060010, 0x00000004, 0x00000011,
    0x00000040, 0x00000001, 0x00000001, 0x00040047, 0x0000000b, 0x0000000b,
    0x0000001c, 0x00030047, 0x00000012, 0x00000002, 0x00050048, 0x00000012,
    0x00000000, 0x00000023, 0x00000000, 0x00050048, 0x00000012, 0x00000001,
    0x00000023, 0x00000008, 0x00050048, 0x00000012, 0x00000002, 0x00000023,
    0x00000010, 0x00040047, 0x00000023, 0x00000006, 0x00000004, 0x00030047,
    0x00000024, 0x00000002, 0x00050048, 0x00000024, 0x00000000, 0x00000023,
    0x00000000, 0x00040047, 0x00000033, 0x0000000b, 0x00000019, 0x00020013,
    0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006,
    0x00000020, 0x00000000, 0x00040017, 0x00000009, 0x00000006, 0x00000003,
    0x00040020, 0x0000000a, 0x00000001, 0x00000009, 0x0004003b, 0x0000000a,
    0x0000000b, 0x00000001, 0x0004002b, 0x00000006, 0x0000000c, 0x00000000,
    0x00040020, 0x0000000d, 0x00000001, 0x00000006, 0x00040015, 0x00000011,
    0x00000040, 0x00000000, 0x0005001e, 0x00000012, 0x00000011, 0x00000011,
    0x00000006, 0x00040020, 0x00000013, 0x00000009, 0x00000012, 0x0004003b,
    0x00000013, 0x00000014, 0x00000009, 0x00040015, 0x00000015, 0x00000020,
    0x00000001, 0x0004002b, 0x00000015, 0x00000016, 0x00000002, 0x00040020,
    0x00000017, 0x00000009, 0x00000006, 0x00020014, 0x0000001a, 0x0004002b,
    0x00000015, 0x0000001e, 0x00000001, 0x00040020, 0x0000001f, 0x00000009,
    0x00000011, 0x00030027, 0x00000022, 0x000014e5, 0x0003001d, 0x00000023,
    0x00000006, 0x0003001e, 0x00000024, 0x00000023, 0x00040020, 0x00000022,
    0x000014e5, 0x00000024, 0x0004002b, 0x00000015, 0x00000026, 0x00000000,
    0x00040020, 0x0000002c, 0x000014e5, 0x00000006, 0x0004002b, 0x00000006,
    0x0000002f, 0x00000001, 0x0004002b, 0x00000006, 0x00000032, 0x00000040,
    0x0006002c, 0x00000009, 0x00000033, 0x00000032, 0x0000002f, 0x0000002f,
    0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x00050041, 0x0000000d, 0x0000000e, 0x0000000b, 0x0000000c,
    0x0004003d, 0x00000006, 0x0000000f, 0x0000000e, 0x00050041, 0x00000017,
    0x00000018, 0x00000014, 0x00000016, 0x0004003d, 0x00000006, 0x00000019,
    0x00000018, 0x000500b0, 0x0000001a, 0x0000001b, 0x0000000f, 0x00000019,
    0x000300f7, 0x0000001d, 0x00000000, 0x000400fa, 0x0000001b, 0x0000001c,
    0x0000001d, 0x000200f8, 0x0000001c, 0x00050041, 0x0000001f, 0x00000020,
    0x00000014, 0x0000001e, 0x0004003d, 0x00000011, 0x00000021, 0x00000020,
    0x00040078, 0x00000022, 0x00000025, 0x00000021, 0x00050041, 0x0000001f,
    0x00000028, 0x00000014, 0x00000026, 0x0004003d, 0x00000011, 0x00000029,
    0x00000028, 0x00040078, 0x00000022, 0x0000002a, 0x00000029, 0x00060041,
    0x0000002c, 0x0000002d, 0x0000002a, 0x00000026, 0x0000000f, 0x0006003d,
    0x00000006, 0x0000002e, 0x0000002d, 0x00000002, 0x00000004, 0x00050080,
    0x00000006, 0x00000030, 0x0000002e, 0x0000002f, 0x00060041, 0x0000002c,
    0x00000031, 0x00000025, 0x00000026, 0x0000000f, 0x0005003e, 0x00000031,
    0x00000030, 0x00000002, 0x00000004, 0x000200f9, 0x0000001d, 0x000200f8,
    0x0000001d, 0x000100fd, 0x00010038
};

/** @brief Compute program: writes push.value to word 3 of the memory at the address stored at push.table (a pointer it reads, so the layer cannot know the target). */
static const uint32_t ptr_spv[] = {
    0x07230203, 0x00010500, 0x000d000b, 0x00000024, 0x00000000, 0x00020011,
    0x00000001, 0x00020011, 0x0000000b, 0x00020011, 0x000014e3, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x000014e4, 0x00000001, 0x0006000f, 0x00000005, 0x00000004, 0x6e69616d,
    0x00000000, 0x0000000a, 0x00060010, 0x00000004, 0x00000011, 0x00000001,
    0x00000001, 0x00000001, 0x00030047, 0x00000008, 0x00000002, 0x00050048,
    0x00000008, 0x00000000, 0x00000023, 0x00000000, 0x00050048, 0x00000008,
    0x00000001, 0x00000023, 0x00000008, 0x00030047, 0x00000011, 0x00000002,
    0x00050048, 0x00000011, 0x00000000, 0x00000023, 0x00000000, 0x00040047,
    0x00000017, 0x00000006, 0x00000004, 0x00030047, 0x00000018, 0x00000002,
    0x00050048, 0x00000018, 0x00000000, 0x00000023, 0x00000000, 0x00040047,
    0x00000023, 0x0000000b, 0x00000019, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000040, 0x00000000,
    0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x0004001e, 0x00000008,
    0x00000006, 0x00000007, 0x00040020, 0x00000009, 0x00000009, 0x00000008,
    0x0004003b, 0x00000009, 0x0000000a, 0x00000009, 0x00040015, 0x0000000b,
    0x00000020, 0x00000001, 0x0004002b, 0x0000000b, 0x0000000c, 0x00000000,
    0x00040020, 0x0000000d, 0x00000009, 0x00000006, 0x00030027, 0x00000010,
    0x000014e5, 0x0003001e, 0x00000011, 0x00000006, 0x00040020, 0x00000010,
    0x000014e5, 0x00000011, 0x00040020, 0x00000013, 0x000014e5, 0x00000006,
    0x00030027, 0x00000016, 0x000014e5, 0x0003001d, 0x00000017, 0x00000007,
    0x0003001e, 0x00000018, 0x00000017, 0x00040020, 0x00000016, 0x000014e5,
    0x00000018, 0x0004002b, 0x0000000b, 0x0000001a, 0x00000003, 0x0004002b,
    0x0000000b, 0x0000001b, 0x00000001, 0x00040020, 0x0000001c, 0x00000009,
    0x00000007, 0x00040020, 0x0000001f, 0x000014e5, 0x00000007, 0x00040017,
    0x00000021, 0x00000007, 0x00000003, 0x0004002b, 0x00000007, 0x00000022,
    0x00000001, 0x0006002c, 0x00000021, 0x00000023, 0x00000022, 0x00000022,
    0x00000022, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003,
    0x000200f8, 0x00000005, 0x00050041, 0x0000000d, 0x0000000e, 0x0000000a,
    0x0000000c, 0x0004003d, 0x00000006, 0x0000000f, 0x0000000e, 0x00040078,
    0x00000010, 0x00000012, 0x0000000f, 0x00050041, 0x00000013, 0x00000014,
    0x00000012, 0x0000000c, 0x0006003d, 0x00000006, 0x00000015, 0x00000014,
    0x00000002, 0x00000010, 0x00040078, 0x00000016, 0x00000019, 0x00000015,
    0x00050041, 0x0000001c, 0x0000001d, 0x0000000a, 0x0000001b, 0x0004003d,
    0x00000007, 0x0000001e, 0x0000001d, 0x00060041, 0x0000001f, 0x00000020,
    0x00000019, 0x0000000c, 0x0000001a, 0x0005003e, 0x00000020, 0x0000001e,
    0x00000002, 0x00000004, 0x000100fd, 0x00010038
};

typedef struct ptr_push {
    uint64_t table;
    uint32_t value;
} ptr_push;

/**
 * @brief Compute program: sets the bit of target's page in the written-page bitmap at pages, as translated stores do,
 * then writes value to the word at target (glslang, SPIR-V 1.5):
 *
 *     layout(push_constant) uniform P { uint64_t pages; uint64_t target; uint value; } pc;
 *     uint page = uint(pc.target >> 12) & 0xfffffu;
 *     atomicOr(Words(pc.pages).v[page >> 5], 1u << (page & 31u));
 *     Words(pc.target).v[0] = pc.value;
 */
static const uint32_t mark_spv[] = {
    0x07230203, 0x00010500, 0x000d000b, 0x00000034, 0x00000000, 0x00020011,
    0x00000001, 0x00020011, 0x0000000b, 0x00020011, 0x000014e3, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x000014e4, 0x00000001, 0x0006000f, 0x00000005, 0x00000004, 0x6e69616d,
    0x00000000, 0x0000000c, 0x00060010, 0x00000004, 0x00000011, 0x00000001,
    0x00000001, 0x00000001, 0x00030047, 0x0000000a, 0x00000002, 0x00050048,
    0x0000000a, 0x00000000, 0x00000023, 0x00000000, 0x00050048, 0x0000000a,
    0x00000001, 0x00000023, 0x00000008, 0x00050048, 0x0000000a, 0x00000002,
    0x00000023, 0x00000010, 0x00040047, 0x0000001b, 0x00000006, 0x00000004,
    0x00030047, 0x0000001c, 0x00000002, 0x00050048, 0x0000001c, 0x00000000,
    0x00000023, 0x00000000, 0x00040047, 0x00000033, 0x0000000b, 0x00000019,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015,
    0x00000006, 0x00000020, 0x00000000, 0x00040015, 0x00000009, 0x00000040,
    0x00000000, 0x0005001e, 0x0000000a, 0x00000009, 0x00000009, 0x00000006,
    0x00040020, 0x0000000b, 0x00000009, 0x0000000a, 0x0004003b, 0x0000000b,
    0x0000000c, 0x00000009, 0x00040015, 0x0000000d, 0x00000020, 0x00000001,
    0x0004002b, 0x0000000d, 0x0000000e, 0x00000001, 0x00040020, 0x0000000f,
    0x00000009, 0x00000009, 0x0004002b, 0x0000000d, 0x00000012, 0x0000000c,
    0x0004002b, 0x00000006, 0x00000015, 0x000fffff, 0x0004002b, 0x0000000d,
    0x00000017, 0x00000000, 0x00030027, 0x0000001a, 0x000014e5, 0x0003001d,
    0x0000001b, 0x00000006, 0x0003001e, 0x0000001c, 0x0000001b, 0x00040020,
    0x0000001a, 0x000014e5, 0x0000001c, 0x0004002b, 0x0000000d, 0x0000001f,
    0x00000005, 0x00040020, 0x00000021, 0x000014e5, 0x00000006, 0x0004002b,
    0x00000006, 0x00000023, 0x00000001, 0x0004002b, 0x00000006, 0x00000025,
    0x0000001f, 0x0004002b, 0x00000006, 0x00000028, 0x00000000, 0x0004002b,
    0x0000000d, 0x0000002d, 0x00000002, 0x00040020, 0x0000002e, 0x00000009,
    0x00000006, 0x00040017, 0x00000032, 0x00000006, 0x00000003, 0x0006002c,
    0x00000032, 0x00000033, 0x00000023, 0x00000023, 0x00000023, 0x00050036,
    0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x00050041, 0x0000000f, 0x00000010, 0x0000000c, 0x0000000e, 0x0004003d,
    0x00000009, 0x00000011, 0x00000010, 0x000500c2, 0x00000009, 0x00000013,
    0x00000011, 0x00000012, 0x00040071, 0x00000006, 0x00000014, 0x00000013,
    0x000500c7, 0x00000006, 0x00000016, 0x00000014, 0x00000015, 0x00050041,
    0x0000000f, 0x00000018, 0x0000000c, 0x00000017, 0x0004003d, 0x00000009,
    0x00000019, 0x00000018, 0x00040078, 0x0000001a, 0x0000001d, 0x00000019,
    0x000500c2, 0x00000006, 0x00000020, 0x00000016, 0x0000001f, 0x00060041,
    0x00000021, 0x00000022, 0x0000001d, 0x00000017, 0x00000020, 0x000500c7,
    0x00000006, 0x00000026, 0x00000014, 0x00000025, 0x000500c4, 0x00000006,
    0x00000027, 0x00000023, 0x00000026, 0x000700f1, 0x00000006, 0x00000029,
    0x00000022, 0x00000023, 0x00000028, 0x00000027, 0x00040078, 0x0000001a,
    0x0000002c, 0x00000011, 0x00050041, 0x0000002e, 0x0000002f, 0x0000000c,
    0x0000002d, 0x0004003d, 0x00000006, 0x00000030, 0x0000002f, 0x00060041,
    0x00000021, 0x00000031, 0x0000002c, 0x00000017, 0x00000017, 0x0005003e,
    0x00000031, 0x00000030, 0x00000002, 0x00000004, 0x000100fd, 0x00010038
};

typedef struct mark_push {
    uint64_t pages, target;
    uint32_t value;
} mark_push;

typedef struct copy_push {
    uint64_t src, dst;
    uint32_t n;
} copy_push;

static bool have_device(void)
{
    bool up = T_NEED_NVN_READY();
    if (up)
        t_note("  mirror test on host device %s\n", g.name);
    return up;
}

/**
 * @brief Runs the program over n words from GPU address src to dst as the layer's replay does around a dispatch;
 * between the dispatch's recording and the flush that submits it, calls before_flush (unless NULL).
 */
/** @brief run_copy_then ends its batch with nvn_vk_submit, not nvn_vk_flush (a set's end on the replay thread). */
static bool g_copy_submit;

/**
 * @brief The copy program's pipeline and layout, made once for the device: a batch that runs it may still be in
 * flight when run_copy_then returns (a submit that does not wait, a landing handed off), and a pipeline must outlive
 * every batch that uses it (lavapipe reads it as it runs the batch).
 */
static struct {
    VkDevice dev;
    VkPipelineLayout pl;
    VkPipeline pipe;
} copy_prog;

/** @brief Makes copy_prog for the current device the first time; false when the device refuses. */
static bool copy_prog_ready(void)
{
    if (copy_prog.pipe && copy_prog.dev == g.dev)
        return true;
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof copy_spv,
                                     .pCode = copy_spv };
    VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(copy_push) };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &pcr };
    VkShaderModule sm = 0;
    VkPipelineLayout pl = 0;
    VkPipeline pipe = 0;
    bool ok = VK(vkCreateShaderModule)(g.dev, &smi, NULL, &sm) == VK_SUCCESS &&
              VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &pl) == VK_SUCCESS;
    if (ok) {
        VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                       .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                       .module = sm,
                                                       .pName = "main" },
                                            .layout = pl };
        ok = VK(vkCreateComputePipelines)(g.dev, NULL, 1, &cpi, NULL, &pipe) == VK_SUCCESS;
    }
    if (sm)
        VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    if (!ok) {
        if (pl)
            VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
        return false;
    }
    copy_prog.dev = g.dev;
    copy_prog.pl = pl;
    copy_prog.pipe = pipe;
    return true;
}

static bool run_copy_then(replay *r, uint64_t src, uint64_t dst, uint32_t n, void (*before_flush)(void))
{
    bool ok = copy_prog_ready() && nvn_mirror_sync(r, false) && nvn_vk_begin(r);
    if (ok) {
        copy_push p = { src, dst, n };
        VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, copy_prog.pipe);
        VK(vkCmdPushConstants)(g.cb, copy_prog.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
        VK(vkCmdDispatch)(g.cb, (n + 63) / 64, 1, 1);
        nvn_vk_barrier(g.cb);
        nvn_mirror_written(dst, 4ull * n);
        if (before_flush)
            before_flush();
        ok = g_copy_submit ? nvn_vk_submit(r) : nvn_vk_flush(r);
    }
    return ok;
}

/** @brief Runs the program over n words from GPU address src to dst as the layer's replay does around a dispatch. */
static bool run_copy(replay *r, uint64_t src, uint64_t dst, uint32_t n) { return run_copy_then(r, src, dst, n, NULL); }

TEST(nvn_an_exact_kept_import_retake_does_not_cut_its_span)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "import"), RL_SETTING_OK);
    if (!have_device()) {
        CHECK(!getenv("RELIFT_VK_REQUIRE"));
        return;
    }
    if (!T_NEED_FEATURE("external host memory import", nvn_vk_can_import()))
        return;
    nvn_import_revalidates_force(0);
    uint64_t heap = t_heap(c, 0x400000), storage = heap + 0x100000;
    uint64_t pool = heap, again = heap + 0x100;
    const uint64_t size = 0x40000, across = 0x10000 - 4, dst = 0x20000 - 4;
    uint64_t imports, bytes, live, live_bytes;
    nvn_vk_imports_live(&imports, &bytes);
    CHECK(nvn_pool_make(pool, storage, size, 0x24));
    nvn_vk_imports_live(&live, &live_bytes);
    CHECK_EQ(live, imports + 1);
    uint64_t gpu = nvn_pool_gpu(pool), off;
    void *buf = NULL;
    CHECK(gpu && gpu != storage);
    CHECK(nvn_guest_buffer(storage + across, 8, &buf, &off));
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
    CHECK(!nvn_obj_get(pool, NVN_POOL));
    CHECK(nvn_gpu_mapped(gpu, size));
    uint32_t kept = nvn_pools_kept();
    CHECK(kept);
    uint64_t cuts = nvn_pool_cuts(), gen = nvn_pool_generation();
    CHECK(nvn_pool_make(again, storage, size, 0x24));
    CHECK_EQ(nvn_pools_kept(), kept - 1);
    CHECK_EQ(nvn_pool_gpu(again), gpu);
    uint64_t after_off;
    void *after_buf = NULL;
    CHECK(nvn_guest_buffer(storage + across, 8, &after_buf, &after_off));
    CHECK_EQ((uintptr_t)after_buf, (uintptr_t)buf);
    CHECK_EQ(after_off, off);
    uint8_t *mem = t_mem();
    rl_st32(mem, storage + across, 0x13572468u);
    rl_st32(mem, storage + across + 4, 0x89abcdefu);
    replay r = { .c = c, .mem = mem };
    CHECK(run_copy(&r, gpu + across, gpu + dst, 2));
    CHECK_EQ(rl_ld32(mem, storage + dst), 0x13572469u);
    CHECK_EQ(rl_ld32(mem, storage + dst + 4), 0x89abcdf0u);
    nvn_vk_imports_live(&imports, &bytes);
    CHECK_EQ(imports, live);
    CHECK_EQ(bytes, live_bytes);
    CHECK_EQ(nvn_pool_cuts(), cuts);
    CHECK_EQ(nvn_pool_generation(), gen);

    c->x[0] = again;
    nvnh_nvnMemoryPoolFinalize(c, mem);
    uint64_t changed = storage + 0x10000;
    CHECK(nvn_pool_make(pool, changed, size - 0x10000, 0x24));
    uint64_t changed_gpu = nvn_pool_gpu(pool);
    CHECK(nvn_pool_cuts() > cuts);
    CHECK(nvn_gpu_mapped(changed_gpu, size - 0x10000));
    CHECK(!nvn_gpu_mapped(changed_gpu, size - 0x10000 + 4));
    CHECK_EQ(nvn_gpu_guest(changed_gpu), changed);
}

enum { MIRROR_TEST_CHUNK = 65536, MIRROR_TEST_SIZE = 32 * MIRROR_TEST_CHUNK };
static PFN_vkCreateBuffer mirror_test_create;
static PFN_vkQueueBindSparse mirror_test_bind;
static VkBuffer mirror_test_buffer;
static uint64_t mirror_test_chunks;
static unsigned mirror_test_attempts;
static bool mirror_test_reject;

static VkResult VKAPI_PTR mirror_observe_create(VkDevice dev, const VkBufferCreateInfo *info,
                                               const VkAllocationCallbacks *alloc, VkBuffer *out)
{
    bool target = info->size == MIRROR_TEST_SIZE && (info->flags & VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT);
    if (target && ++mirror_test_attempts && mirror_test_reject)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    VkResult rc = mirror_test_create(dev, info, alloc, out);
    if (target && rc == VK_SUCCESS)
        mirror_test_buffer = *out;
    return rc;
}

static VkResult VKAPI_PTR mirror_observe_bind(VkQueue q, uint32_t count, const VkBindSparseInfo *infos, VkFence fence)
{
    VkResult rc = mirror_test_bind(q, count, infos, fence);
    if (rc != VK_SUCCESS)
        return rc;
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t j = 0; j < infos[i].bufferBindCount; ++j) {
            const VkSparseBufferMemoryBindInfo *info = &infos[i].pBufferBinds[j];
            if (info->buffer != mirror_test_buffer)
                continue;
            for (uint32_t k = 0; k < info->bindCount; ++k) {
                const VkSparseMemoryBind *b = &info->pBinds[k];
                if (b->size != MIRROR_TEST_CHUNK || b->resourceOffset % MIRROR_TEST_CHUNK ||
                    b->resourceOffset >= MIRROR_TEST_SIZE || !b->memory) {
                    mirror_test_chunks |= 1ull << 63;
                    continue;
                }
                uint64_t bit = 1ull << (b->resourceOffset / MIRROR_TEST_CHUNK);
                if (mirror_test_chunks & bit)
                    mirror_test_chunks |= 1ull << 63;
                mirror_test_chunks |= bit;
            }
        }
    }
    return rc;
}

static bool need_sparse_mirror(void)
{
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    VkPhysicalDeviceVulkan12Features v12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    features.pNext = &v12;
    VK(vkGetPhysicalDeviceFeatures2)(g.phys, &features);
    uint32_t queue_count = g.family + 1;
    VkQueueFamilyProperties *queues = calloc(queue_count, sizeof *queues);
    if (!T_CHECK_SETUP(queues != NULL))
        return false;
    VK(vkGetPhysicalDeviceQueueFamilyProperties)(g.phys, &queue_count, queues);
    if (!T_CHECK_SETUP(g.family < queue_count)) {
        free(queues);
        return false;
    }
    VkQueueFamilyProperties active = queues[g.family];
    free(queues);
    if (!T_NEED_FEATURE("sparse buffer residency on the active guest queue",
                        features.features.sparseBinding && features.features.sparseResidencyBuffer &&
                        v12.bufferDeviceAddress && (active.queueFlags & VK_QUEUE_SPARSE_BINDING_BIT)))
        return false;
    return T_CHECK_SETUP(g.sparse_mirrors && g.fns.f[VKG_vkQueueBindSparse]);
}

static void mirror_sparse_copy(bool reject)
{
    CHECK_EQ(setenv("RELIFT_NVN_MIRROR_SPARSE", "1", 1), 0);
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    if (!have_device() || !need_sparse_mirror())
        return;
    uint64_t heap = t_heap(c, 4 * 1024 * 1024);
    CHECK(heap);
    uint64_t at = (heap + 2 * MIRROR_TEST_CHUNK - 1) & ~(MIRROR_TEST_CHUNK - 1ull);
    uint64_t dst = at + 17 * MIRROR_TEST_CHUNK, hole = at + 9 * MIRROR_TEST_CHUNK;
    uint8_t *mem = t_mem();
    rl_st32(mem, at, 0x12345678);
    rl_st32(mem, dst, 0xabcdef01);
    rl_st32(mem, hole, 0x77889900);
    mirror_test_reject = reject;
    mirror_test_attempts = 0;
    mirror_test_chunks = 0;
    mirror_test_buffer = NULL;
    mirror_test_create = VK(vkCreateBuffer);
    mirror_test_bind = VK(vkQueueBindSparse);
    g.fns.f[VKG_vkCreateBuffer] = (void (*)(void))mirror_observe_create;
    g.fns.f[VKG_vkQueueBindSparse] = (void (*)(void))mirror_observe_bind;
    CHECK(nvn_pool_make(heap, at, MIRROR_TEST_SIZE, 0));
    CHECK_EQ(mirror_test_attempts, 1);
    CHECK_EQ(mirror_test_chunks, 0);
    void *buf = NULL;
    uint64_t off = 0, gpu = nvn_pool_gpu(heap);
    CHECK(gpu && gpu != at);
    CHECK(nvn_guest_buffer(at, 4, &buf, &off));
    CHECK(nvn_guest_buffer(dst, 4, &buf, &off));
    replay r = { .c = c, .mem = mem };
    CHECK(run_copy(&r, gpu, gpu + (dst - at), 1));
    CHECK_EQ(rl_ld32(mem, dst), 0x12345679);
    CHECK_EQ(rl_ld32(mem, hole), 0x77889900);
    CHECK_EQ(mirror_test_chunks, reject ? 0 : 1ull | (1ull << 17));
    static nvn_gfx st;
    nvn_gfx_init(&st);
    st.stream_state = st.attrib_state = st.inst_count = 1;
    st.gen_streams[0] = st.gen_attribs[0] = 1;
    st.dec.afmt[0].m.at = st.dec.astream[0].m.at = st.dec.stride[0].m.at = st.dec.div[0].m.at = 1;
    st.dec.afmt[0].out[0] = 35;
    st.dec.div[0].ret = 1;
    st.vb[0].size = 16;
    r.st = &st;
    nvn_draw_shadow_force(1);
    CHECK(nvn_vk_begin(&r));
    for (uint32_t i = 0; i < 2; ++i) {
        st.vb[0].addr = gpu + (i ? hole - at : 0);
        nvn_pipe_key key = { 0 };
        uint32_t push[32];
        CHECK_EQ(nvn_test_vertex_stage(&r, &key, push, gpu + 32, 1), RL_OK);
        CHECK_EQ(key.nspec[0], reject || !i);
        CHECK_EQ(mirror_test_chunks, reject ? 0 : 1ull | (1ull << 17));
    }
    CHECK(nvn_vk_flush(&r));
    nvn_draw_shadow_force(-1);
    r.st = NULL;
    if (!reject) {
        CHECK(!__atomic_load_n(&g.sparse_mirrors_wide, __ATOMIC_ACQUIRE));
        CHECK(nvn_mirror_sparse_anywhere());
        CHECK(__atomic_load_n(&g.sparse_mirrors_wide, __ATOMIC_ACQUIRE));
        CHECK_EQ(mirror_test_chunks, UINT32_MAX);
        CHECK(run_copy(&r, gpu + (hole - at), gpu + (dst - at), 1));
        CHECK_EQ(rl_ld32(mem, dst), 0x77889901);
        CHECK_EQ(rl_ld32(mem, hole), 0x77889900);
    }
    g.fns.f[VKG_vkCreateBuffer] = (void (*)(void))mirror_test_create;
    g.fns.f[VKG_vkQueueBindSparse] = (void (*)(void))mirror_test_bind;
}

TEST(nvn_ordinary_sparse_mirror_preserves_touched_bytes_and_holes) { mirror_sparse_copy(false); }
TEST(nvn_ordinary_sparse_mirror_rejected_create_uses_dense) { mirror_sparse_copy(true); }

static PFN_vkWaitForFences mirror_test_wait;
static PFN_vkDestroyBuffer mirror_test_destroy;
static VkFence mirror_test_fence;
static unsigned mirror_test_timeouts, mirror_test_destroys, mirror_test_waits;

static VkResult VKAPI_PTR mirror_fail_seed_wait(VkDevice dev, uint32_t count, const VkFence *fences,
                                               VkBool32 all, uint64_t timeout)
{
    if (mirror_test_chunks == 1 && count == 1 && timeout == 10000000000ull && ++mirror_test_waits == 2) {
        ++mirror_test_timeouts;
        mirror_test_fence = *fences;
        return VK_TIMEOUT;
    }
    return mirror_test_wait(dev, count, fences, all, timeout);
}

static void VKAPI_PTR mirror_observe_destroy(VkDevice dev, VkBuffer buffer, const VkAllocationCallbacks *alloc)
{
    if (buffer == mirror_test_buffer)
        ++mirror_test_destroys;
    mirror_test_destroy(dev, buffer, alloc);
}

TEST(nvn_ordinary_sparse_mirror_defers_buffer_after_failed_wait)
{
    CHECK_EQ(setenv("RELIFT_NVN_MIRROR_SPARSE", "1", 1), 0);
    rl_ctx *c = t_boot(NULL);
    if (!have_device() || !need_sparse_mirror())
        return;
    uint64_t heap = t_heap(c, 4 * 1024 * 1024);
    CHECK(heap);
    uint64_t at = (heap + MIRROR_TEST_CHUNK - 1) & ~(MIRROR_TEST_CHUNK - 1ull);
    mirror_test_attempts = mirror_test_destroys = mirror_test_timeouts = mirror_test_waits = 0;
    mirror_test_reject = false;
    mirror_test_chunks = 0;
    mirror_test_create = VK(vkCreateBuffer);
    mirror_test_bind = VK(vkQueueBindSparse);
    mirror_test_wait = VK(vkWaitForFences);
    mirror_test_destroy = VK(vkDestroyBuffer);
    g.fns.f[VKG_vkCreateBuffer] = (void (*)(void))mirror_observe_create;
    g.fns.f[VKG_vkQueueBindSparse] = (void (*)(void))mirror_observe_bind;
    g.fns.f[VKG_vkWaitForFences] = (void (*)(void))mirror_fail_seed_wait;
    g.fns.f[VKG_vkDestroyBuffer] = (void (*)(void))mirror_observe_destroy;
    nvn_import mirror = { 0 };
    CHECK(nvn_mirror_make(at, MIRROR_TEST_SIZE, &mirror));
    CHECK_EQ(mirror_test_attempts, 1);
    CHECK(!nvn_mirror_back(mirror.buf, at, 4));
    CHECK_EQ(mirror_test_timeouts, 1);
    nvn_mirror_free(&mirror);
    CHECK_EQ(mirror_test_destroys, 0);
    CHECK_EQ(mirror_test_wait(g.dev, 1, &mirror_test_fence, VK_TRUE, UINT64_MAX), VK_SUCCESS);
    rl_vkdev_reap();
    CHECK_EQ(mirror_test_destroys, 1);
    g.fns.f[VKG_vkCreateBuffer] = (void (*)(void))mirror_test_create;
    g.fns.f[VKG_vkQueueBindSparse] = (void (*)(void))mirror_test_bind;
    g.fns.f[VKG_vkWaitForFences] = (void (*)(void))mirror_test_wait;
    g.fns.f[VKG_vkDestroyBuffer] = (void (*)(void))mirror_test_destroy;
}

/** @brief The guest byte a racing CPU write stores to (race_write), and whether the write faulted (it must not). */
static uint64_t g_race_at;
static bool g_race_faulted;
static uint32_t g_race_calls;

/** @brief A guest CPU write of 0x77 to g_race_at through the tracker (it faults into the hook like guest code), once. */
static void race_write(void)
{
    if (g_race_calls++)
        return;
    g_race_faulted = t_write(g_race_at, 0x77).faulted;
}

/** @brief Notes every mirror as written, as a dispatch that stores through built addresses without marks does. */
static void note_all(void) { nvn_mirror_written_all(NULL, 0, 0); }

/** @brief note_all, then the racing write: after the dispatch is recorded, before its submit. */
static void note_all_race(void)
{
    note_all();
    race_write();
}

/** @brief The readback merge counts gained since *base (merged, both, kept), and *base moved on. */
static void merge_gain(uint64_t base[3], uint64_t out[3])
{
    uint64_t now[3], shadow;
    nvn_mirror_merge_stats(&now[0], &now[1], &now[2], &shadow);
    for (int i = 0; i < 3; i++) {
        out[i] = now[i] - base[i];
        base[i] = now[i];
    }
}

/**
 * A guest CPU write that lands on a page after the batch that writes the page on the device was recorded is kept by
 * the readback, and the device's bytes elsewhere on the page arrive: written after the readback was recorded (a
 * replay behind the guest), after the dispatch but before the submit on a page uploaded again after a CPU write (its
 * shadow is the base), and on the very bytes the device writes (the guest's kept, counted). A page with no shadow
 * before the write gets one from the tracker's fault hook and is merged too. Without a CPU write the readback lands as
 * before.
 */
TEST(nvn_mirror_submit_lands_its_readback_unless_measured_lazy_and_a_settle_lands_it_then)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    uint64_t size = 64 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    uint32_t n = 64;
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 100 + i);
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    uint64_t p8 = at + 8 * hp;
    g_copy_submit = true;
    /* positive control: the submit's return has the device's words in guest memory and nothing in flight */
    nvn_vk_submit_lazy_force(0);
    nvn_vk_land_force(0);
    CHECK(run_copy(&r, gpu, gpu + 8 * hp, n));
    CHECK_EQ(rl_ld32(m, p8 + 4 * 5), 106u);
    CHECK_EQ(nvn_vk_finished(), nvn_vk_submitted());
    /* measured lazy: the submit returns with the batch in flight; the settle lands its readback */
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 300 + i);
    nvn_vk_submit_lazy_force(1);
    uint64_t engaged = nvn_ab_engaged;
    CHECK(run_copy(&r, gpu, gpu + 8 * hp, n));
    CHECK(nvn_ab_engaged > engaged);
    CHECK(nvn_vk_finished() < nvn_vk_submitted());
    CHECK(nvn_vk_settle());
    CHECK_EQ(nvn_vk_finished(), nvn_vk_submitted());
    CHECK_EQ(rl_ld32(m, p8 + 4 * 5), 306u);
    CHECK_EQ(rl_ld32(m, p8 + 4 * (n - 1)), 300u + n);
    nvn_vk_submit_lazy_force(-1);
    nvn_vk_land_force(-1);
    g_copy_submit = false;
    rl_settings_set("nvn.memory", "auto");
}

/** @brief A run with a mirrored pool of 64 host pages at at (GPU address gpu) whose page 0 holds the words 100 + i. */
typedef struct land_env {
    rl_ctx *c;
    uint8_t *m;
    uint64_t heap, at, gpu, hp;
    replay r;
} land_env;

static bool land_up(land_env *e)
{
    e->c = t_boot(NULL);
    if (!T_CHECK_SETUP(rl_settings_set("nvn.memory", "mirror") == RL_SETTING_OK))
        return false;
    if (!T_FIXTURE(have_device())) {
        rl_settings_set("nvn.memory", "auto");
        return false;
    }
    e->heap = t_heap(e->c, 0x400000);
    e->hp = hos.vm.host_page;
    e->at = (e->heap + 0x20000 + 16 * e->hp - 1) / (16 * e->hp) * (16 * e->hp);
    e->m = t_mem();
    for (uint32_t i = 0; i < 64; i++)
        rl_st32(e->m, e->at + 4ull * i, 100 + i);
    if (!T_CHECK_SETUP(nvn_pool_make(e->heap + 0x100, e->at, 64 * e->hp, 0)))
        return false;
    e->gpu = nvn_pool_gpu(e->heap + 0x100);
    memset(&e->r, 0, sizeof e->r);
    e->r.c = e->c;
    e->r.mem = e->m;
    nvn_vk_submit_lazy_force(0);
    nvn_vk_land_force(1);
    g_copy_submit = true;
    return true;
}

static void land_down(void)
{
    nvn_vk_land_hold(0);
    CHECK(nvn_vk_settle());
    nvn_vk_land_force(-1);
    nvn_vk_submit_lazy_force(-1);
    g_copy_submit = false;
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_land_sparse_transform_feedback_words_are_handed_off_in_one_readback)
{
    land_env e;
    bool up = T_FIXTURE(land_up(&e));
    if (!up)
        return;
    CHECK(copy_prog_ready() && nvn_mirror_sync(&e.r, false) && nvn_vk_begin(&e.r));
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, copy_prog.pipe);
    uint64_t first = 8 * e.hp;
    for (uint32_t i = 0; i < 1281; i++) {
        copy_push p = { e.gpu + 4 * (i % 64), e.gpu + first + 64 * i, 1 };
        VK(vkCmdPushConstants)(g.cb, copy_prog.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
        VK(vkCmdDispatch)(g.cb, 1, 1, 1);
        nvn_mirror_written_by(e.gpu + first + 64 * i, 4, NVN_MW_XFB);
    }
    nvn_vk_barrier(g.cb);
    nvn_vk_land_hold(1);
    uint64_t handed = nvn_vk_land_count(NVN_LANDRULE_RULES);
    CHECK(nvn_vk_submit(&e.r));
    bool async = nvn_vk_land_count(NVN_LANDRULE_RULES) == handed + 1 && nvn_vk_land_outstanding();
    land_down();
    for (uint32_t i = 0; i < 1281; i++) {
        CHECK_EQ(rl_ld32(e.m, e.at + first + 64 * i), 101u + i % 64);
        CHECK_EQ(rl_ld32(e.m, e.at + first + 64 * i + 4), 0u);
    }
    CHECK(async);
}

TEST(nvn_land_a_read_of_a_page_whose_landing_was_handed_off_waits_and_sees_the_device_bytes_and_the_queued_signal)
{
    land_env e;
    bool up = T_FIXTURE(land_up(&e));
    if (!up)
        return;
    uint64_t p8 = e.at + 8 * e.hp;
    uint32_t *w = (uint32_t *)(void *)(e.m + e.heap + 0x10000);
    *w = 0;
    nvn_vk_land_hold(1);
    uint64_t handed = nvn_vk_land_count(NVN_LANDRULE_RULES), reads = nvn_vk_land_count(NVN_LANDRULE_READ);
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    /* the submit returned with the landing handed off: not landed yet, and a signal now waits behind it */
    CHECK_EQ(nvn_vk_land_count(NVN_LANDRULE_RULES), handed + 1);
    CHECK(nvn_vk_land_outstanding());
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 5), 0u);
    CHECK(nvn_vk_land_defer(w, 7, false));
    CHECK_EQ(*w, 0u);
    /* a CPU read of the page waits for the batch and lands it, and the signal is written with it */
    CHECK(nvn_vk_reading_guest(p8 + 4 * 5, 4));
    CHECK(nvn_vk_land_count(NVN_LANDRULE_READ) > reads);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 5), 106u);
    CHECK_EQ(__atomic_load_n(w, __ATOMIC_ACQUIRE), 7u);
    CHECK(!nvn_vk_land_outstanding());
    /* positive control: with nothing outstanding the caller writes the signal at once */
    CHECK(!nvn_vk_land_defer(w, 8, false));
    land_down();
}

TEST(nvn_land_two_disjoint_batches_hand_off_and_land_in_order)
{
    land_env e;
    bool up = T_FIXTURE(land_up(&e));
    if (!up)
        return;
    uint32_t *w = (uint32_t *)(void *)(e.m + e.heap + 0x10000);
    *w = 0;
    nvn_vk_land_hold(1);
    uint64_t waits = nvn_vk_land_count(NVN_LANDRULE_BATCH_END);
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    uint64_t first = nvn_mirror_recorded_gen();
    CHECK(nvn_vk_land_defer(w, 7, false));
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 16 * e.hp, 64));
    uint64_t second = nvn_mirror_recorded_gen();
    /* If the GPU already finished the first slot, next_slot retires it without blocking. Otherwise
     * both readbacks are still queued. Neither case should drain at batch end on an append-only bank. */
    bool queued = first < second && nvn_mirror_landed_gen() < second &&
                  (!nvn_mirror_on_demand() || nvn_vk_land_count(NVN_LANDRULE_BATCH_END) == waits);
    CHECK(nvn_vk_land_defer(w, 9, false));
    CHECK(nvn_vk_reading_guest(e.at + 8 * e.hp, 4));
    bool ordered = *w == 7 && nvn_mirror_landed_gen() == first;
    CHECK(nvn_vk_reading_guest(e.at + 16 * e.hp, 4));
    land_down();
    CHECK_EQ(rl_ld32(e.m, e.at + 8 * e.hp), 101u);
    CHECK_EQ(rl_ld32(e.m, e.at + 16 * e.hp), 101u);
    CHECK_EQ(*w, 9u);
    CHECK(queued);
    CHECK(ordered);
}

TEST(nvn_empty_dispatch_leaves_a_report_deferred)
{
    land_env e;
    bool up = T_FIXTURE(land_up(&e));
    if (!up)
        return;
    static nvn_gfx st;
    nvn_gfx_init(&st);
    e.r.st = &st;
    nvn_cmd report = { .op = NVN_CMD_REPORT_VALUE, .x = { 0, 44, e.gpu } };
    CHECK_EQ(nvn_vk_cmd(&e.r, &report), RL_OK);
    uint64_t submitted = nvn_vk_submitted();
    for (unsigned i = 1; i <= 3; i++) {
        /* No compute program: even staging it would be observable. */
        nvn_cmd empty = { .op = NVN_CMD_DISPATCH_COMPUTE, .x = { 0, 1, 1, 1 } };
        empty.x[i] = 0;
        CHECK_EQ(nvn_vk_cmd(&e.r, &empty), RL_OK);
        CHECK_EQ(nvn_vk_submitted(), submitted);
        CHECK(nvn_counters_report_due(e.at, 16));
    }
    CHECK(nvn_vk_flush(&e.r));
    land_down();
    CHECK_EQ(rl_ld32(e.m, e.at), 44u);
    CHECK(rl_ld64(e.m, e.at + 8));
}

static const uint32_t *report_event_word(void *user, uint64_t addr)
{
    land_env *e = user;
    return (uint32_t *)(void *)(e->m + addr);
}

static bool report_event_ready(void *user)
{
    (void)user;
    return true; /* Keep the report deferred until the event consumes it. */
}

TEST(nvn_event_add_merges_a_report_with_a_later_byte_write)
{
    land_env e;
    bool up = T_FIXTURE(land_up(&e));
    if (!up)
        return;
    static nvn_gfx st;
    nvn_gfx_init(&st);
    e.r.st = &st;
    nvn_cmd report = { .op = NVN_CMD_REPORT_VALUE, .x = { 0, 44, e.gpu } };
    CHECK_EQ(nvn_vk_cmd(&e.r, &report), RL_OK);
    nvn_st8(nvn_guest(e.m), e.at + 1, 0);
    CHECK(nvn_counters_report_due(e.at, 1));
    CHECK(!nvn_counters_report_due(e.at + 1, 1));
    nvn_cmd add = { .op = NVN_CMD_SIGNAL_EVENT, .x = { 0, e.at, NVN_EVENT_SIGNAL_ADD, 0, 0, 8 } };
    nvn_sched_item item = { .e = &add };
    nvn_sched_run run = { .items = &item, .n = 1, .user = &e };
    nvn_sched sched = { .head = &run, .tail = &run, .pending = 1 };
    nvn_sched_ops ops = { .word = report_event_word, .flush = report_event_ready };
    nvn_sched_run *done = NULL;
    CHECK_EQ(nvn_sched_pump(&sched, &ops, &done), RL_OK);
    CHECK(done == &run);
    CHECK_EQ(rl_ld32(e.m, e.at), 52u);
    CHECK(nvn_vk_flush(&e.r));
    land_down();
    CHECK_EQ(rl_ld32(e.m, e.at), 52u);
}

TEST(nvn_land_an_event_wait_on_a_queued_word_lands_first)
{
    land_env e;
    bool up = T_FIXTURE(land_up(&e));
    if (!up)
        return;
    uint64_t p8 = e.at + 8 * e.hp;
    uint32_t *w = (uint32_t *)(void *)(e.m + e.heap + 0x10000), *other = w + 1;
    *w = 0;
    *other = 0;
    nvn_vk_land_hold(1);
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(nvn_vk_land_defer(w, 3, true));
    CHECK(nvn_vk_land_defer(w, 4, true));
    /* a word with nothing queued is read as it stands */
    CHECK(nvn_vk_land_word(other));
    CHECK(nvn_vk_land_outstanding());
    CHECK_EQ(*w, 0u);
    uint64_t waits = nvn_vk_land_count(NVN_LANDRULE_EVENT_WAIT);
    CHECK(nvn_vk_land_word(w));
    CHECK_EQ(nvn_vk_land_count(NVN_LANDRULE_EVENT_WAIT), waits + 1);
    CHECK_EQ(__atomic_load_n(w, __ATOMIC_ACQUIRE), 7u);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 5), 106u);
    land_down();
}

/*
 * An event wait on a word whose signal is queued behind a handed-off landing waits for that landing's batch only: work
 * the replay recorded after it (a batch still open) is neither submitted nor waited for, and the word reads the signal
 * with the landed bytes. Positive control: the later work's bytes land at its own flush.
 */
TEST(nvn_land_an_event_wait_waits_for_the_landing_batch_not_later_work)
{
    land_env e;
    bool up = T_FIXTURE(land_up(&e));
    if (!up)
        return;
    uint64_t p8 = e.at + 8 * e.hp, p16 = e.at + 16 * e.hp;
    uint32_t *w = (uint32_t *)(void *)(e.m + e.heap + 0x10000);
    *w = 0;
    nvn_vk_land_hold(1);
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(nvn_vk_land_outstanding());
    CHECK(nvn_vk_land_defer(w, 7, false));
    /* later work, recorded and not yet submitted: a copy of the first page elsewhere */
    CHECK(nvn_vk_begin(&e.r));
    copy_push p = { e.gpu, e.gpu + 16 * e.hp, 64 };
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, copy_prog.pipe);
    VK(vkCmdPushConstants)(g.cb, copy_prog.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    nvn_vk_barrier(g.cb);
    nvn_mirror_written(e.gpu + 16 * e.hp, 4ull * 64);
    uint64_t submitted = nvn_vk_submitted();
    CHECK_EQ(*w, 0u);
    CHECK(nvn_vk_land_word(w));
    CHECK_EQ(nvn_vk_submitted(), submitted);
    CHECK_EQ(__atomic_load_n(w, __ATOMIC_ACQUIRE), 7u);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 5), 106u);
    /* positive control: the later work's flush lands its bytes */
    CHECK(nvn_vk_flush(&e.r));
    land_down();
    CHECK_EQ(rl_ld32(e.m, p16 + 4 * 5), 106u);
}

TEST(nvn_land_an_upload_of_a_page_with_a_pending_landing_keeps_the_device_bytes)
{
    land_env e;
    bool up = T_FIXTURE(land_up(&e));
    if (!up)
        return;
    uint64_t p8 = e.at + 8 * e.hp;
    nvn_vk_land_hold(1);
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(nvn_vk_land_outstanding());
    /* the guest writes the same page beside the device's words while their landing is pending: the next upload of
     * the page must not put the guest's stale words over the device's */
    rl_st32(e.m, p8 + 0x800, 500);
    uint64_t uploads = nvn_vk_land_count(NVN_LANDRULE_UPLOAD);
    g_copy_submit = false;
    CHECK(run_copy(&e.r, e.gpu + 8 * e.hp + 0x800, e.gpu + 12 * e.hp, 1));
    CHECK(run_copy(&e.r, e.gpu + 8 * e.hp, e.gpu + 13 * e.hp, 64));
    CHECK(nvn_vk_land_count(NVN_LANDRULE_UPLOAD) > uploads);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 5), 106u);
    CHECK_EQ(rl_ld32(e.m, p8 + 0x800), 500u);
    CHECK_EQ(rl_ld32(e.m, e.at + 12 * e.hp), 501u);
    CHECK_EQ(rl_ld32(e.m, e.at + 13 * e.hp + 4 * 5), 107u);
    land_down();
}

TEST(nvn_land_many_batches_each_signal_is_seen_only_with_its_landed_bytes)
{
    land_env e;
    bool up = T_FIXTURE(land_up(&e));
    if (!up)
        return;
    uint64_t p8 = e.at + 8 * e.hp;
    uint32_t *w = (uint32_t *)(void *)(e.m + e.heap + 0x10000);
    *w = 0;
    uint64_t handed = nvn_vk_land_count(NVN_LANDRULE_RULES), queued = nvn_vk_land_count(NVN_LANDRULE_RULES + 1);
    uint32_t bad = 0;
    for (uint32_t it = 1; it <= 200 && !bad; it++) {
        for (uint32_t i = 0; i < 64; i++)
            rl_st32(e.m, e.at + 4ull * i, 1000 * it + i);
        if (!T_CHECK_SETUP(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64))) {
            bad = it;
            break;
        }
        if (!nvn_vk_land_defer(w, it, false))
            __atomic_store_n(w, it, __ATOMIC_RELEASE);
        int64_t t0 = rl_clock_ns();
        while (__atomic_load_n(w, __ATOMIC_ACQUIRE) != it && rl_clock_ns() - t0 < 2000000000ll)
            ;
        /* the word says the work is done: the device's words are in guest memory */
        if (__atomic_load_n(w, __ATOMIC_ACQUIRE) != it || rl_ld32(e.m, p8 + 4 * 5) != 1000 * it + 6 ||
            rl_ld32(e.m, p8 + 4 * 63) != 1000 * it + 64)
            bad = it;
    }
    CHECK_EQ(bad, 0u);
    /* the landings went to the thread, and some signals waited behind them */
    CHECK(nvn_vk_land_count(NVN_LANDRULE_RULES) >= handed + 150);
    CHECK(nvn_vk_land_count(NVN_LANDRULE_RULES + 1) > queued);
    land_down();
}

TEST(nvn_mirror_readback_keeps_a_guest_cpu_write_made_after_the_batch_was_recorded)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    uint64_t size = 64 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    uint32_t n = 64;
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 100 + i);
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    uint64_t base[3] = { 0 }, gain[3];
    merge_gain(base, gain);
    /* Plain: the device's words arrive on page 8, nothing is merged or kept. */
    uint64_t p8 = at + 8 * hp;
    CHECK(run_copy(&r, gpu, gpu + 8 * hp, n));
    CHECK_EQ(rl_ld32(m, p8 + 4 * 5), 106u);
    merge_gain(base, gain);
    CHECK_EQ(gain[0] + gain[1] + gain[2], 0u);
    /* After the readback was recorded (the readback lands with the write already made), every mirror read back: byte
     * 0x800 of page 8 is the guest's, the device's new words arrive beside it. */
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 200 + i);
    g_race_at = p8 + 0x800;
    g_race_calls = 0;
    nvn_mirror_apply_hook(race_write);
    CHECK(run_copy_then(&r, gpu, gpu + 8 * hp, n, note_all));
    nvn_mirror_apply_hook(NULL);
    CHECK(g_race_calls >= 1 && !g_race_faulted);
    CHECK_EQ(m[p8 + 0x800], 0x77u);
    CHECK_EQ(rl_ld32(m, p8 + 4 * 5), 206u);
    CHECK_EQ(rl_ld32(m, p8 + 4 * (n - 1)), 200u + n);
    merge_gain(base, gain);
    CHECK_EQ(gain[0], 1u);
    CHECK_EQ(gain[1], 0u);
    CHECK_EQ(gain[2], 0u);
    /* The next batch takes the guest's byte to the device: copied from page 8 to page 9, it arrives there. */
    CHECK(run_copy(&r, gpu + 8 * hp + 0x800, gpu + 9 * hp, 1));
    CHECK_EQ(m[at + 9 * hp], 0x78u);
    merge_gain(base, gain);
    /* On the very bytes the device writes: the guest's byte is kept and counted as written by both. */
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 300 + i);
    g_race_at = p8 + 4 * 7;
    g_race_calls = 0;
    nvn_mirror_apply_hook(race_write);
    CHECK(run_copy(&r, gpu, gpu + 8 * hp, n));
    nvn_mirror_apply_hook(NULL);
    CHECK_EQ(m[p8 + 4 * 7], 0x77u);
    CHECK_EQ(rl_ld32(m, p8 + 4 * 6), 307u);
    CHECK_EQ(rl_ld32(m, p8 + 4 * 8), 309u);
    merge_gain(base, gain);
    CHECK_EQ(gain[0], 1u);
    CHECK(gain[1] >= 1u);
    CHECK_EQ(gain[2], 0u);
    /* After the dispatch but before its submit, on page 8 (uploaded again after CPU writes: it has a shadow): merged
     * by byte against the shadow. */
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 400 + i);
    g_race_at = p8 + 0x900;
    g_race_calls = 0;
    CHECK(run_copy_then(&r, gpu, gpu + 8 * hp, n, note_all_race));
    CHECK(!g_race_faulted);
    CHECK_EQ(m[p8 + 0x900], 0x77u);
    CHECK_EQ(m[p8 + 0x800], 0x77u);
    CHECK_EQ(rl_ld32(m, p8 + 4 * 5), 406u);
    merge_gain(base, gain);
    CHECK_EQ(gain[0], 1u);
    CHECK_EQ(gain[2], 0u);
    /* The same on page 40, which only its first upload ever copied: the write's fault gave it its shadow, so the
     * device's words (which do not reach the guest's byte) land against it and nothing is kept whole. */
    uint64_t p40 = at + 40 * hp;
    g_race_at = p40 + 0x800;
    g_race_calls = 0;
    CHECK(run_copy_then(&r, gpu, gpu + 40 * hp, n, race_write));
    CHECK_EQ(m[p40 + 0x800], 0x77u);
    CHECK_EQ(rl_ld32(m, p40 + 4 * 5), 406u);
    merge_gain(base, gain);
    CHECK_EQ(gain[2], 0u);
    /* The page went to the device with the guest's byte; a dispatch with no CPU write lands whole again. */
    CHECK(run_copy(&r, gpu, gpu + 40 * hp, n));
    CHECK_EQ(rl_ld32(m, p40 + 4 * 5), 406u);
    CHECK_EQ(m[p40 + 0x800], 0x77u);
    merge_gain(base, gain);
    CHECK_EQ(gain[0] + gain[2], 0u);
    rl_settings_set("nvn.memory", "auto");
}

static uint64_t g_chg_at;
static pthread_t g_chg_thread;
static int g_chg_started;
static bool g_chg_got_lock;

static void *map_change_under_kernel_lock(void *arg)
{
    (void)arg;
    hos_lock();
    hos_lock();
    __atomic_store_n(&g_chg_started, 1, __ATOMIC_RELEASE);
    rl_vm_block b = rl_vm_query(&hos.vm, g_chg_at);
    rl_vm_set(&hos.vm, g_chg_at, hos.vm.host_page, b.perm, b.tag, RL_VM_KEEP);
    hos_unlock();
    hos_unlock();
    return NULL;
}

static void map_change_before_submit(void)
{
    note_all();
    CHECK(nvn_mirror_record_readback(g.cb));
    CHECK(nvn_mirror_unsent_readback());
    CHECK_EQ(pthread_create(&g_chg_thread, NULL, map_change_under_kernel_lock, NULL), 0);
    for (int i = 0; i < 2000; i++) {
        if (__atomic_load_n(&g_chg_started, __ATOMIC_ACQUIRE) && pthread_mutex_trylock(&hos.lock) == 0) {
            g_chg_got_lock = true;
            pthread_mutex_unlock(&hos.lock);
            break;
        }
        rl_sleep_ns(1000000);
    }
}

TEST(nvn_mirror_a_map_change_over_an_unsubmitted_readback_lets_the_kernel_lock_go_until_the_submit)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    uint64_t size = 64 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    uint32_t n = 64;
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 100 + i);
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(run_copy(&r, gpu, gpu + 8 * hp, n));
    g_chg_at = at + 8 * hp;
    g_chg_started = 0;
    g_chg_got_lock = false;
    CHECK(run_copy_then(&r, gpu, gpu + 8 * hp, n, map_change_before_submit));
    CHECK_EQ(pthread_join(g_chg_thread, NULL), 0);
    CHECK(g_chg_got_lock);
    CHECK_EQ(rl_ld32(m, at + 8 * hp + 4 * 5), 106u);
    rl_settings_set("nvn.memory", "auto");
}

static uint64_t g_free_pool, g_free_at, g_free_size;
static bool g_free_made;

static void *pool_over_a_kept_mirror(void *arg)
{
    (void)arg;
    g_free_made = nvn_pool_make(g_free_pool, g_free_at, g_free_size, 0);
    return NULL;
}

static void free_a_mirror_before_submit(void)
{
    pthread_t th;
    CHECK(nvn_mirror_record_readback(g.cb));
    CHECK(nvn_mirror_unsent_readback());
    CHECK_EQ(pthread_create(&th, NULL, pool_over_a_kept_mirror, NULL), 0);
    CHECK_EQ(pthread_join(th, NULL), 0);
    CHECK(g_free_made);
}

TEST(nvn_mirror_freed_over_an_unsubmitted_readback_lands_the_device_bytes)
{
    land_env e;
    if (!land_up(&e))
        return;
    uint64_t dst = e.at + 8 * e.hp, kept = e.at + 128 * e.hp;
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(nvn_vk_settle());
    CHECK_EQ(rl_ld32(e.m, dst + 4 * 5), 106u);
    CHECK(nvn_pool_make(e.heap + 0x200, kept, 16 * e.hp, 0));
    e.c->x[0] = e.heap + 0x200;
    nvnh_nvnMemoryPoolFinalize(e.c, e.m);
    for (uint32_t i = 0; i < 64; i++)
        rl_st32(e.m, e.at + 4ull * i, 200 + i);
    g_free_pool = e.heap + 0x300;
    g_free_at = kept + 4 * e.hp;
    g_free_size = 4 * e.hp;
    CHECK(run_copy_then(&e.r, e.gpu, e.gpu + 8 * e.hp, 64, free_a_mirror_before_submit));
    CHECK(nvn_vk_settle());
    for (uint32_t i = 0; i < 64; i++)
        CHECK_EQ(rl_ld32(e.m, dst + 4ull * i), 201u + i);
    land_down();
}

static uint64_t g_drop_gpu, g_drop_lo, g_drop_hi;
static uint32_t g_drop_in, g_drop_out;

static void note_dropped(uint64_t guest, uint64_t size)
{
    if (guest < g_drop_hi && guest + size > g_drop_lo)
        g_drop_in++;
    else
        g_drop_out++;
}

static void free_a_recorded_mirror_before_submit(void)
{
    nvn_mirror_written(g_drop_gpu, 256);
    g_drop_in = g_drop_out = 0;
    pthread_t th;
    CHECK(nvn_mirror_record_readback(g.cb));
    nvn_mirror_batch_writes(note_dropped);
    CHECK(g_drop_in && g_drop_out);
    CHECK_EQ(pthread_create(&th, NULL, pool_over_a_kept_mirror, NULL), 0);
    CHECK_EQ(pthread_join(th, NULL), 0);
    CHECK(g_free_made);
    g_drop_in = g_drop_out = 0;
    nvn_mirror_batch_writes(note_dropped);
    CHECK_EQ(g_drop_in, 0u);
    CHECK(g_drop_out);
}

TEST(nvn_mirror_freed_with_its_own_unsubmitted_readback_leaves_the_other_mirrors_bytes_to_land)
{
    land_env e;
    if (!land_up(&e))
        return;
    uint64_t dst = e.at + 8 * e.hp, kept = e.heap + 0x4000;
    for (uint32_t i = 0; i < 64; i++)
        rl_st32(e.m, kept + 4ull * i, 0x5500 + i);
    CHECK(nvn_pool_make(e.heap + 0x200, kept, 4 * e.hp, 0));
    g_drop_gpu = nvn_pool_gpu(e.heap + 0x200);
    g_drop_lo = kept;
    g_drop_hi = kept + 4 * e.hp;
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(nvn_vk_settle());
    e.c->x[0] = e.heap + 0x200;
    nvnh_nvnMemoryPoolFinalize(e.c, e.m);
    for (uint32_t i = 0; i < 64; i++)
        rl_st32(e.m, e.at + 4ull * i, 300 + i);
    g_free_pool = e.heap + 0x300;
    g_free_at = kept + e.hp;
    g_free_size = 2 * e.hp;
    CHECK(run_copy_then(&e.r, e.gpu, e.gpu + 8 * e.hp, 64, free_a_recorded_mirror_before_submit));
    CHECK(nvn_vk_settle());
    for (uint32_t i = 0; i < 64; i++) {
        CHECK_EQ(rl_ld32(e.m, dst + 4ull * i), 301u + i);
        CHECK_EQ(rl_ld32(e.m, kept + 4ull * i), 0x5500u + i);
    }
    land_down();
}

static bool keep_a_mirror(land_env *e)
{
    uint64_t kept = e->at + 128 * e->hp;
    if (!nvn_pool_make(e->heap + 0x200, kept, 16 * e->hp, 0))
        return false;
    e->c->x[0] = e->heap + 0x200;
    nvnh_nvnMemoryPoolFinalize(e->c, e->m);
    g_free_pool = e->heap + 0x300;
    g_free_at = kept + 4 * e->hp;
    g_free_size = 4 * e->hp;
    return true;
}

static uint64_t g_append_first;
static bool g_appended;

static void free_a_mirror_over_an_appended_readback(void)
{
    pthread_t th;
    g_appended = nvn_mirror_append_readback(g.cb);
    CHECK(g_appended);
    CHECK_EQ(nvn_mirror_landed_gen() < g_append_first, g_appended);
    CHECK_EQ(pthread_create(&th, NULL, pool_over_a_kept_mirror, NULL), 0);
    CHECK_EQ(pthread_join(th, NULL), 0);
    CHECK(g_free_made);
    CHECK(nvn_mirror_unsent_readback());
}

TEST(nvn_mirror_freed_over_an_appended_readback_lands_the_submitted_one_first)
{
    land_env e;
    if (!land_up(&e))
        return;
    nvn_mirror_on_demand_force(1);
    CHECK(keep_a_mirror(&e));
    nvn_vk_land_hold(1);
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    g_append_first = nvn_mirror_recorded_gen();
    CHECK(run_copy_then(&e.r, e.gpu, e.gpu + 16 * e.hp, 64, free_a_mirror_over_an_appended_readback));
    nvn_vk_land_hold(0);
    CHECK(nvn_vk_settle());
    CHECK(nvn_vk_reading_guest(e.at + 8 * e.hp, 256));
    CHECK(nvn_vk_reading_guest(e.at + 16 * e.hp, 256));
    for (uint32_t i = 0; i < 64; i++) {
        CHECK_EQ(rl_ld32(e.m, e.at + 8 * e.hp + 4ull * i), 101u + i);
        CHECK_EQ(rl_ld32(e.m, e.at + 16 * e.hp + 4ull * i), 101u + i);
    }
    land_down();
    nvn_mirror_on_demand_force(-1);
}

static void free_a_mirror_then_fail_the_submit(void)
{
    free_a_mirror_before_submit();
    nvn_vk_test_fail_submit(1);
}

TEST(nvn_mirror_freed_before_a_refused_submit_leaves_guest_memory_alone)
{
    land_env e;
    if (!land_up(&e))
        return;
    uint64_t dst = e.at + 8 * e.hp;
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(nvn_vk_settle());
    CHECK(keep_a_mirror(&e));
    for (uint32_t i = 0; i < 64; i++)
        rl_st32(e.m, e.at + 4ull * i, 400 + i);
    CHECK(!run_copy_then(&e.r, e.gpu, e.gpu + 8 * e.hp, 64, free_a_mirror_then_fail_the_submit));
    nvn_vk_test_clear_lost();
    CHECK(!nvn_mirror_unsent_readback());
    for (uint32_t i = 0; i < 64; i++)
        CHECK_EQ(rl_ld32(e.m, dst + 4ull * i), 101u + i);
    land_down();
}

/* A readback piece with no base drops the device's bytes: the memory check counts it as a violation, not a note. */
TEST(nvn_mirror_mem_check_counts_a_readback_piece_kept_whole_as_a_dropped_write)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    /* the eager landing (on demand is its own test's subject) */
    nvn_mirror_on_demand_force(0);
    nvn_mirror_check_force(1, NVN_CHECK_FORCE_NO_BASE);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    uint64_t size = 16 * hp, pool = heap + 0x1c0;
    uint8_t *m = t_mem();
    for (uint32_t i = 0; i < 16; i++)
        rl_st32(m, at + 4ull * i, 0x6000 + i);
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    nvn_mirror_check k0, k1;
    nvn_mirror_check_take(&k0);
    CHECK(run_copy(&r, gpu, gpu + 4 * hp, 16));
    /* kept whole: the guest's bytes stay, the device's are dropped */
    CHECK_EQ(rl_ld32(m, at + 4 * hp), 0u);
    nvn_mirror_check_take(&k1);
    CHECK(k1.dropped_gpu > k0.dropped_gpu);
    CHECK(strstr(nvn_mirror_check_first(), "dropped") != NULL);
    nvn_mirror_check_force(0, 0);
    nvn_mirror_check_take(&k0);
    CHECK(run_copy(&r, gpu, gpu + 8 * hp, 16));
    nvn_mirror_check_take(&k1);
    CHECK_EQ(k1.dropped_gpu - k0.dropped_gpu, 0u);
    nvn_mirror_check_force(-1, 0);
    nvn_mirror_on_demand_force(-1);
    rl_settings_set("nvn.memory", "auto");
}

/**
 * A page no CPU write touched since its upload (so it has no shadow): the device writes a word on it, and the guest's
 * CPU writes another byte of it after the batch was recorded, a store that faults into the tracker. The fault's copy
 * of the page is the readback's base, so the page (noted whole as written) is merged by byte: both the device's word
 * and the guest's byte survive, and no piece is kept whole.
 */
/** @brief Notes the whole of page 20 of the pool at g_page20 as written by the batch, then the racing write. */
static uint64_t g_page20;

static void note_page_race(void)
{
    nvn_mirror_written(g_page20, hos.vm.host_page);
    race_write();
}

TEST(nvn_mirror_readback_keeps_a_gpu_and_a_cpu_write_on_a_page_first_written_after_its_upload)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    uint64_t size = 32 * hp, pool = heap + 0x180;
    uint8_t *m = t_mem();
    for (uint32_t i = 0; i < 16; i++)
        rl_st32(m, at + 4ull * i, 0x5000 + i);
    for (uint64_t i = 0; i < hp; i += 8)
        rl_st64(m, at + 20 * hp + i, 0x0101010101010101ull);
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    /* The first batch uploads the pool and arms its pages. */
    CHECK(run_copy(&r, gpu, gpu + 4 * hp, 16));
    CHECK_EQ(rl_ld32(m, at + 4 * hp), 0x5001u);
    uint64_t base[3] = { 0 }, gain[3];
    merge_gain(base, gain);
    /* Page 20: uploaded, never written since (no shadow). The device writes word 0 (A), the guest byte 0x800 (B). */
    uint64_t p = at + 20 * hp;
    CHECK(!nvn_track_page_dirty(p));
    uint64_t copies = nvn_track_shadow_copies();
    g_race_at = p + 0x800;
    g_race_calls = 0;
    g_race_faulted = false;
    g_page20 = gpu + 20 * hp;
    CHECK(run_copy_then(&r, gpu, gpu + 20 * hp, 1, note_page_race));
    CHECK_EQ(g_race_calls, 1u);
    CHECK(!g_race_faulted);
    CHECK(nvn_track_shadow_copies() > copies);
    CHECK_EQ(rl_ld32(m, p), 0x5001u);
    CHECK_EQ(m[p + 0x800], 0x77u);
    CHECK_EQ(m[p + 0x801], 0x01u);
    CHECK_EQ(rl_ld32(m, p + 4), 0x01010101u);
    merge_gain(base, gain);
    CHECK_EQ(gain[0], 1u);
    CHECK_EQ(gain[1], 0u);
    CHECK_EQ(gain[2], 0u);
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_mirror_carries_cpu_writes_to_the_gpu_and_gpu_writes_to_the_cpu)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp;
    uint64_t size = 16 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    uint32_t n = 3000;
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 100 + i);
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at);
    CHECK_EQ(nvn_gpu_guest(gpu + 0x44), at + 0x44);
    uint64_t dst = gpu + 8 * hp;
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(run_copy(&r, gpu, dst, n));
    for (uint32_t i = 0; i < n; i += 97)
        CHECK_EQ(rl_ld32(m, at + 8 * hp + 4ull * i), 101 + i);
    CHECK_EQ(rl_ld32(m, at + 8 * hp + 4ull * (n - 1)), 100 + n);
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 7 * i);
    CHECK(run_copy(&r, gpu, dst, n));
    for (uint32_t i = 0; i < n; i += 13)
        CHECK_EQ(rl_ld32(m, at + 8 * hp + 4ull * i), 7 * i + 1);
    rl_st32(m, at + 4 * 5, 555);
    CHECK(run_copy(&r, gpu, dst, n));
    CHECK_EQ(rl_ld32(m, at + 8 * hp + 4 * 5), 556u);
    CHECK_EQ(rl_ld32(m, at + 8 * hp + 4 * 6), 43u);
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_mirror_carries_writes_through_a_pointer_a_program_reads_back_to_the_cpu)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp;
    uint64_t size = 16 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    uint64_t target = gpu + 9 * hp;
    rl_st64(m, at, target);
    rl_st32(m, at + 9 * hp + 12, 1);
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof ptr_spv,
                                     .pCode = ptr_spv };
    VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(ptr_push) };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &pcr };
    VkShaderModule sm = 0;
    VkPipelineLayout pl = 0;
    VkPipeline pipe = 0;
    CHECK_EQ(VK(vkCreateShaderModule)(g.dev, &smi, NULL, &sm), VK_SUCCESS);
    CHECK_EQ(VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &pl), VK_SUCCESS);
    VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                   .module = sm,
                                                   .pName = "main" },
                                        .layout = pl };
    CHECK_EQ(VK(vkCreateComputePipelines)(g.dev, NULL, 1, &cpi, NULL, &pipe), VK_SUCCESS);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    ptr_push p = { gpu, 0xabcd };
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    VK(vkCmdPushConstants)(g.cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    nvn_vk_barrier(g.cb);
    nvn_mirror_written_all(NULL, 0, 0);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(rl_ld32(m, at + 9 * hp + 12), 0xabcdu);
    CHECK_EQ(rl_ld32(m, at + 9 * hp + 8), 0u);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    rl_settings_set("nvn.memory", "auto");
}

/** @brief What nvn_mirror_batch_writes notes. */
typedef struct noted {
    uint32_t n;
    uint64_t at[8], size[8];
} noted;

static noted g_noted;

static void note_range(uint64_t guest, uint64_t size)
{
    if (g_noted.n < 8) {
        g_noted.at[g_noted.n] = guest;
        g_noted.size[g_noted.n] = size;
        g_noted.n++;
    }
}

static uint32_t sparse_ranges;
static uint64_t sparse_base;

static void note_sparse_range(uint64_t guest, uint64_t size)
{
    CHECK_EQ(guest, sparse_base + 64u * sparse_ranges);
    CHECK_EQ(size, 16u);
    sparse_ranges++;
}

TEST(nvn_mirror_records_sparse_ranges_without_splitting_a_small_readback)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    sparse_base = (heap + 0x20000 + hp - 1) / hp * hp;
    CHECK(nvn_pool_make(heap, sparse_base, 16 * hp, 0));
    uint64_t gpu = nvn_pool_gpu(heap);
    replay r = { .c = c, .mem = t_mem() };
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    /* More than eight old batches, but fewer than 10 KiB of actual bytes. */
    for (uint32_t i = 0; i < 580; i++)
        nvn_mirror_written(gpu + 64u * i, 16);
    CHECK(nvn_mirror_record_readback(g.cb));
    sparse_ranges = 0;
    nvn_mirror_batch_writes(note_sparse_range);
    CHECK_EQ(sparse_ranges, 580u);
    CHECK(!nvn_mirror_spans_pending());
    CHECK(nvn_vk_flush(&r));
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_mirror_lands_sparse_ranges_across_the_segment_limit)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp;
    enum { N = 1025, STEP = 64 };
    memset(t_mem() + at, 0, N * STEP);
    CHECK(nvn_pool_make(heap, at, 32 * hp, 0));
    uint64_t gpu = nvn_pool_gpu(heap), off = 0;
    replay r = { .c = c, .mem = t_mem() };
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    void *buf = NULL;
    CHECK(nvn_guest_buffer(at, N * STEP, &buf, &off));
    for (uint32_t i = 0; i < N; i++) {
        VK(vkCmdFillBuffer)(g.cb, (VkBuffer)buf, off + i * STEP, 16, 1 + i);
        nvn_mirror_written(gpu + i * STEP, 16);
    }
    nvn_vk_barrier(g.cb);
    CHECK(nvn_vk_flush(&r));
    for (uint32_t i = 0; i < N; i++) {
        CHECK_EQ(rl_ld32(r.mem, at + i * STEP), 1u + i);
        CHECK_EQ(rl_ld32(r.mem, at + i * STEP + 16), 0u);
    }
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_mirror_names_the_guest_ranges_its_readback_writes)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp;
    uint64_t size = 16 * hp, pool = heap + 0x100;
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    nvn_mirror_written(gpu + 8 * hp, 0x100);
    CHECK(nvn_mirror_record_readback(g.cb));
    /* The batch writes the bytes of the noted range and nothing else of the pool. */
    memset(&g_noted, 0, sizeof g_noted);
    nvn_mirror_batch_writes(note_range);
    CHECK_EQ(g_noted.n, 1u);
    CHECK_EQ(g_noted.at[0], at + 8 * hp);
    CHECK_EQ(g_noted.size[0], 0x100u);
    CHECK(nvn_vk_flush(&r));
    /* A batch with nothing to bring back writes nothing to the guest. */
    CHECK(nvn_vk_begin(&r));
    CHECK(nvn_mirror_record_readback(g.cb));
    memset(&g_noted, 0, sizeof g_noted);
    nvn_mirror_batch_writes(note_range);
    CHECK_EQ(g_noted.n, 0u);
    CHECK(nvn_vk_flush(&r));
    rl_settings_set("nvn.memory", "auto");
}

/** @brief A thread standing in for the replay worker: holds the NVN lock for ms, retiring what a lock-free SyncWait waits for at each step when polling. */
typedef struct lock_holder {
    /** @brief The longest hold; with stop it is only a guard against a hang. */
    uint32_t ms;
    bool poll;
    volatile bool holding, released;
    /** @brief Set by the test to end the hold early. */
    volatile bool stop;
} lock_holder;

static void *hold_lock_main(void *arg)
{
    lock_holder *h = arg;
    nvn_lock();
    h->holding = true;
    for (uint32_t i = 0; i < h->ms && !h->stop; i++) {
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
        if (h->poll)
            nvn_vk_retire_poll();
    }
    h->released = true;
    nvn_unlock();
    return NULL;
}

/**
 * @brief Submits a batch (its submit records the readback, and waits for it as a batch that copies mirrors back does) whose readback brings bytes the device wrote to guest memory, starts a lock holder, and
 * lets nvn_vk_sync_retire wait for the batch. Returns 0 when it returned with the readback applied (the guest bytes
 * are the device's) and with the holder still holding (poll) or already done (no poll); a step number when not.
 */
static int sync_retire_check(uint32_t hold_ms, bool poll)
{
    rl_ctx *c = t_boot(NULL);
    if (rl_settings_set("nvn.memory", "mirror") != RL_SETTING_OK)
        return 9;
    if (!have_device() || !T_NEED_FEATURE("timeline semaphores", g.timeline_ok)) {
        rl_settings_set("nvn.memory", "auto");
        return 0;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp;
    uint64_t size = 16 * hp, pool = heap + 0x100;
    int rc = 0;
    if (!nvn_pool_make(pool, at, size, 0))
        return 1;
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    nvn_lock();
    uint8_t *bytes = t_mem() + at + 8 * hp;
    if (!nvn_mirror_sync(&r, false) || !nvn_vk_begin(&r))
        rc = 2;
    if (!rc) {
        /* The device writes the bytes; only the readback brings them to the guest. */
        void *buf = NULL;
        uint64_t off = 0;
        if (!nvn_guest_buffer(at + 8 * hp, 0x100, &buf, &off))
            rc = 3;
        else
            VK(vkCmdFillBuffer)(g.cb, (VkBuffer)buf, off, 0x100, 0xaaaaaaaau);
        nvn_vk_barrier(g.cb);
        nvn_mirror_written(gpu + 8 * hp, 0x100);
    }
    uint64_t seq = nvn_vk_submitted() + 1;
    if (!rc && !nvn_vk_submit(&r))
        rc = 4;
    nvn_unlock();
    if (rc)
        return rc;
    lock_holder h = { hold_ms, poll, false, false, false };
    pthread_t th;
    pthread_create(&th, NULL, hold_lock_main, &h);
    while (!h.holding)
        sched_yield();
    if (!nvn_vk_sync_retire(seq))
        rc = 5;
    else if (nvn_vk_finished() < seq)
        rc = 6;
    else if (bytes[0] != 0xaa || bytes[0xff] != 0xaa)
        rc = 7;
    else if (poll && h.released)
        rc = 8;
    pthread_join(th, NULL);
    nvn_lock();
    nvn_vk_settle();
    nvn_unlock();
    rl_settings_set("nvn.memory", "auto");
    return rc;
}

/** @brief A long device batch (64 fills of 64 MiB) submitted, the lock held by a polling stand-in replay: nvn_vk_sync_retire returns when the device finishes and the batch is retired, while the holder still holds. */
TEST(nvn_a_lock_free_sync_wait_returns_when_the_device_finishes_while_the_replay_still_holds_the_lock)
{
    CHECK(t_boot(NULL) != NULL);
    if (!T_FIXTURE(have_device()) || !T_NEED_FEATURE("timeline semaphores", g.timeline_ok))
        return;
    staging big, out;
    nvn_lock();
    nvn_vk_settle();
    CHECK(nvn_vk_staging_new(&big, 64ull << 20) && nvn_vk_readback_new(&out, 4096));
    replay r;
    memset(&r, 0, sizeof r);
    CHECK(nvn_vk_begin(&r));
    for (uint32_t i = 0; i < 64; i++) {
        VK(vkCmdFillBuffer)(g.cb, big.buf, 0, big.size, i);
        nvn_vk_barrier(g.cb);
    }
    VK(vkCmdFillBuffer)(g.cb, out.buf, 0, 4096, 0x5a5a5a5au);
    nvn_vk_barrier(g.cb);
    uint64_t seq = nvn_vk_submitted() + 1;
    CHECK(nvn_vk_submit(&r));
    nvn_unlock();
    /* The holder keeps the lock until the test has checked the wait returned (60 s only guards a hang), so a slow or
     * shared GPU cannot make the hold end first. */
    lock_holder h = { 60000, true, false, false, false };
    pthread_t th;
    pthread_create(&th, NULL, hold_lock_main, &h);
    while (!h.holding)
        sched_yield();
    bool retired = nvn_vk_sync_retire(seq);
    uint64_t finished = nvn_vk_finished();
    bool released = h.released;
    h.stop = true;
    CHECK(retired);
    CHECK(finished >= seq);
    CHECK(!released);
    CHECK_EQ(((uint32_t *)out.map)[1023], 0x5a5a5a5au);
    pthread_join(th, NULL);
    nvn_lock();
    nvn_vk_staging_free(&big);
    nvn_vk_staging_free(&out);
    nvn_unlock();
}

/** @brief A stand-in for the worker's present: takes the lock, records and submits one batch (a fill of out), holds the lock for ms more, releases. */
typedef struct present_holder {
    staging *out;
    uint32_t ms;
    volatile uint64_t seq;
    volatile bool submitted, released;
} present_holder;

static void *present_main(void *arg)
{
    present_holder *h = arg;
    nvn_lock();
    replay r;
    memset(&r, 0, sizeof r);
    nvn_vk_begin(&r);
    VK(vkCmdFillBuffer)(g.cb, h->out->buf, 0, 4096, 0xc0ffee11u);
    nvn_vk_barrier(g.cb);
    uint64_t seq = nvn_vk_submitted() + 1;
    nvn_vk_submit(&r);
    h->seq = seq;
    h->submitted = true;
    for (uint32_t i = 0; i < h->ms; i++) {
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    h->released = true;
    nvn_unlock();
    return NULL;
}

/** @brief A present on the worker holds the lock after submitting its batch: a game thread's SyncWait on that batch, and on an unsubmitted one, behave: the first waits for the release and sees the batch's output, the second is refused (the caller settles under the lock). */
TEST(nvn_a_sync_wait_during_a_present_that_holds_the_lock_waits_for_it_and_sees_its_batch)
{
    CHECK(t_boot(NULL) != NULL);
    if (!T_FIXTURE(have_device()) || !T_NEED_FEATURE("timeline semaphores", g.timeline_ok))
        return;
    staging out;
    nvn_lock();
    nvn_vk_settle();
    CHECK(nvn_vk_readback_new(&out, 4096));
    memset(out.map, 0, 4096);
    nvn_unlock();
    present_holder h = { &out, 100, 0, false, false };
    pthread_t th;
    pthread_create(&th, NULL, present_main, &h);
    while (!h.submitted)
        sched_yield();
    CHECK(!nvn_vk_sync_retire(nvn_vk_submitted() + 3));
    CHECK(nvn_vk_sync_retire(h.seq));
    CHECK(h.released);
    CHECK(nvn_vk_finished() >= h.seq);
    CHECK_EQ(((uint32_t *)out.map)[1023], 0xc0ffee11u);
    pthread_join(th, NULL);
    nvn_lock();
    nvn_vk_staging_free(&out);
    nvn_unlock();
}

TEST(nvn_a_lock_free_sync_wait_returns_during_a_long_replay_with_its_readback_applied)
{
    CHECK_EQ(sync_retire_check(300, true), 0);
}

TEST(nvn_a_lock_free_sync_wait_behind_a_holder_that_does_not_retire_waits_for_it_and_sees_the_readback)
{
    CHECK_EQ(sync_retire_check(120, false), 0);
}

TEST(nvn_a_lock_free_sync_wait_with_an_idle_replay_retires_its_own_batch)
{
    CHECK_EQ(sync_retire_check(0, false), 0);
}

TEST(nvn_vk_calls_are_counted_by_command_while_the_counting_is_on)
{
    CHECK(t_boot(NULL) != NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    VK(vkDeviceWaitIdle)(g.dev);
    uint64_t before = nvn_vk_calls[VKG_vkDeviceWaitIdle];
    CHECK_EQ(before, 0u);
    nvn_vk_count_on = 1;
    VK(vkDeviceWaitIdle)(g.dev);
    VK(vkDeviceWaitIdle)(g.dev);
    nvn_vk_count_on = 0;
    VK(vkDeviceWaitIdle)(g.dev);
    CHECK_EQ(nvn_vk_calls[VKG_vkDeviceWaitIdle], 2u);
}

TEST(nvn_dyn_states_are_set_only_when_their_value_changes)
{
    uint32_t a = 3, b = 4;
    nvn_dyn_reset();
    CHECK(nvn_dyn_changed(NVN_DYN_CULL_MODE, &a, sizeof a));
    CHECK(!nvn_dyn_changed(NVN_DYN_CULL_MODE, &a, sizeof a));
    CHECK(nvn_dyn_changed(NVN_DYN_FRONT_FACE, &a, sizeof a));
    CHECK(nvn_dyn_changed(NVN_DYN_CULL_MODE, &b, sizeof b));
    CHECK(!nvn_dyn_changed(NVN_DYN_CULL_MODE, &b, sizeof b));
    CHECK(!nvn_dyn_changed(NVN_DYN_FRONT_FACE, &a, sizeof a));
    nvn_dyn_reset();
    CHECK(nvn_dyn_changed(NVN_DYN_CULL_MODE, &b, sizeof b));
}

TEST(nvn_buffer_binds_are_made_only_when_what_is_bound_changes)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    CHECK(nvn_vk_begin(&r));
    memset(nvn_vk_calls, 0, sizeof nvn_vk_calls);
    nvn_vk_count_on = 1;
    nvn_cmd_bind_vertex(0, g.arena.buf, 0);
    nvn_cmd_bind_vertex(0, g.arena.buf, 0);
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdBindVertexBuffers], 1u);
    nvn_cmd_bind_vertex(1, g.arena.buf, 0);
    nvn_cmd_bind_vertex(0, g.arena.buf, 256);
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdBindVertexBuffers], 3u);
    nvn_cmd_bind_index(g.arena.buf, 0, VK_INDEX_TYPE_UINT16);
    nvn_cmd_bind_index(g.arena.buf, 0, VK_INDEX_TYPE_UINT16);
    nvn_cmd_bind_index(g.arena.buf, 0, VK_INDEX_TYPE_UINT32);
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdBindIndexBuffer], 2u);
    /* A new command buffer holds nothing: the next bind is made. */
    nvn_dyn_reset();
    nvn_cmd_bind_vertex(0, g.arena.buf, 256);
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdBindVertexBuffers], 4u);
    nvn_vk_count_on = 0;
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_counter_queries_stay_open_across_draws_of_one_queue_and_close_at_a_report)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up || !T_NEED_FEATURE("counter queries", g.query_ok))
        return;
    static nvn_gfx st;
    static nvn_gfx other;
    memset(&st, 0, sizeof st);
    memset(&other, 0, sizeof other);
    st.counting = other.counting = true;
    /* a statistics counter reset on each queue (input vertices): every pair has both queries */
    st.counter_valid = other.counter_valid = 1u << 2;
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    CHECK(nvn_vk_begin(&r));
    memset(nvn_vk_calls, 0, sizeof nvn_vk_calls);
    nvn_vk_count_on = 1;
    uint32_t a = nvn_counters_begin(&st, false, false);
    uint32_t b = nvn_counters_begin(&st, false, false);
    CHECK_EQ(a, b);
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdBeginQuery], 2u);
    nvn_counters_end(b);
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdEndQuery], 0u);
    uint32_t d = nvn_counters_begin(&st, true, false);
    CHECK(d != a);
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdEndQuery], 2u);
    uint32_t e = nvn_counters_begin(&other, true, false);
    CHECK(e != d);
    nvn_counters_close_query();
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdBeginQuery], 6u);
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdEndQuery], 6u);
    nvn_counters_close_query();
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdEndQuery], 6u);
    nvn_vk_count_on = 0;
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_counter_statistics_queries_run_only_while_a_statistics_counter_is_reset)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up || !T_NEED_FEATURE("counter queries", g.query_ok))
        return;
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    st.counting = true;
    st.counter_valid = 1u << NVN_COUNTER_SAMPLES_PASSED;
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    r.st = &st;
    CHECK(nvn_vk_begin(&r));
    memset(nvn_vk_calls, 0, sizeof nvn_vk_calls);
    nvn_vk_count_on = 1;
    /* Samples passed only: the occlusion query alone. */
    nvn_counters_begin(&st, false, false);
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdBeginQuery], 1u);
    /* A statistics counter reset (input vertices): the pair closes and the next draw has both queries. */
    CHECK_EQ(nvn_counters_reset(&r, 2), RL_OK);
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdEndQuery], 1u);
    nvn_counters_begin(&st, false, false);
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdBeginQuery], 3u);
    nvn_counters_close_query();
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdEndQuery], 3u);
    nvn_vk_count_on = 0;
    /* The completion reads a batch with slots of both kinds (a WAIT on the slot with no statistics query would not
     * return). */
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_headless_present_saves_the_requested_flash_and_its_neighbours)
{
    CHECK_EQ(setenv("RELIFT_VIDEO", "headless", 1), 0);
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "nvn-flash-XXXXXX"));
    CHECK(!setenv("RELIFT_NVN_FLASH", dir, 1));
    CHECK(!setenv("RELIFT_NVN_FLASH_AT", "1", 1));
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rmdir(dir);
        return;
    }
    bool layout = nvn_texset_layout() != NULL;
    if (!layout)
        rmdir(dir);
    CHECK(layout);
    CHECK(nvn_flash_on());
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x80000 + hp - 1) / hp * hp, pool = heap + 0x300, tex = heap + 0x400;
    CHECK(nvn_pool_make(pool, at, 64 * hp, 0));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 256, .pool = pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    const int32_t crop[4] = { 0, 0, 64, 64 };
    for (int i = 0; i < 3; ++i)
        CHECK_EQ(nvn_present(c, t_mem(), 0, tex, crop, 0), RL_OK);
    char path[PATH_MAX + 64];
    for (int i = 0; i < 3; ++i) {
        snprintf(path, sizeof path, "%s/flash-000001/present-%06d.png", dir, i);
        CHECK_EQ(remove(path), 0);
        snprintf(path, sizeof path, "%s/flash-000001/trace-%06d.jsonl", dir, i);
        remove(path);
        snprintf(path, sizeof path, "%s/flash-000001/thumbs-%06d.jsonl", dir, i);
        remove(path);
        snprintf(path, sizeof path, "%s/flash-000001/thumbs-%06d.png", dir, i);
        remove(path);
    }
    snprintf(path, sizeof path, "%s/flash-000001/flash.json", dir);
    CHECK_EQ(remove(path), 0);
    snprintf(path, sizeof path, "%s/flash-000001", dir);
    CHECK_EQ(rmdir(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(nvn_headless_present_polls_the_diff_trigger)
{
    CHECK_EQ(setenv("RELIFT_VIDEO", "headless", 1), 0);
    char dir[PATH_MAX], diff[PATH_MAX + 32], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "nvn-diff-XXXXXX"));
    int written = snprintf(diff, sizeof diff, "%s:none", dir);
    CHECK(written >= 0 && (size_t)written < sizeof diff);
    CHECK_EQ(setenv("RELIFT_NVN_DIFF", diff, 1), 0);
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rmdir(dir);
        return;
    }
    bool layout = nvn_texset_layout() != NULL;
    if (!layout)
        rmdir(dir);
    CHECK(layout);
    CHECK(nvn_diff_on());
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x80000 + hp - 1) / hp * hp, pool = heap + 0x300, tex = heap + 0x400;
    CHECK(nvn_pool_make(pool, at, 64 * hp, 0));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 256, .pool = pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    /* Polling consumes the touch file even when the frame had no compute dispatches to save. */
    snprintf(path, sizeof path, "%s/trigger", dir);
    CHECK(!setenv("RELIFT_TRIGGER_FILE", path, 1));
    const int32_t crop[4] = { 0, 0, 64, 64 };
    for (int i = 0; i < 2; ++i) {
        FILE *f = fopen(path, "wb");
        CHECK(f != NULL);
        fclose(f);
        CHECK_EQ(nvn_present(c, t_mem(), 0, tex, crop, 0), RL_OK);
        CHECK(remove(path) != 0);
    }
    CHECK_EQ(rmdir(dir), 0);
}

TEST(nvn_the_dirty_sweep_revisits_only_a_texture_the_cpu_wrote)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    CHECK(nvn_texset_layout());
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x80000 + hp - 1) / hp * hp, size = 64 * hp, pool = heap + 0x300;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    nvn_tex_desc da = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1, .flags = 1u << 4,
                        .stride = 256, .pool = pool, .offset = 0 };
    nvn_tex_desc db = da;
    db.offset = 16 * hp;
    CHECK(nvn_tex_layout(&da));
    CHECK(nvn_tex_layout(&db));
    const uint64_t ta = heap + 0x400, tb = heap + 0x500;
    CHECK(nvn_texture_record(ta, &da, NULL));
    CHECK(nvn_texture_record(tb, &db, NULL));
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    r.st = &st;
    nvn_texset_narrow_force(0);
    nvn_texset_sweep_dirty_force(1);
    c->x[3] = 0;
    c->x[1] = 61;
    c->x[2] = ta;
    nvnh_nvnTexturePoolRegisterTexture(c, m);
    c->x[1] = 62;
    c->x[2] = tb;
    nvnh_nvnTexturePoolRegisterTexture(c, m);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(nvn_vk_flush(&r));
    uint64_t v0, s0, d0, v1, s1, d1;
    /* A present later, nothing written: no id is visited, or even weighed (the sweep is not a full one). */
    g.presents++;
    nvn_texset_sweep_counts(&v0, &s0, &d0);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    nvn_texset_sweep_counts(&v1, &s1, &d1);
    CHECK_EQ(v1 - v0, 0u);
    CHECK_EQ(s1 - s0, 0u);
    /* The CPU writes the first texture's storage: it alone is visited, the other still skipped. */
    /* a guest store, with the write mark lifted code sets */
    m[at + 100] ^= 0x5a;
    rl_dirty_lifted(m, at + 100, 1);
    g.presents++;
    nvn_texset_sweep_counts(&v0, &s0, &d0);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    nvn_texset_sweep_counts(&v1, &s1, &d1);
    CHECK_EQ(v1 - v0, 1u);
    CHECK(s1 - s0 >= 1);
    /* Check mode visits the skipped one too and finds it unchanged. */
    nvn_texset_sweep_dirty_force(2);
    g.presents++;
    nvn_texset_sweep_counts(&v0, &s0, &d0);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    nvn_texset_sweep_counts(&v1, &s1, &d1);
    CHECK(v1 - v0 >= 2);
    CHECK_EQ(d1, d0);
    nvn_texset_sweep_dirty_force(0);
    nvn_texset_narrow_force(-1);
    CHECK(nvn_vk_flush(&r));
}

/**
 * The exact registered sync (nvn_texset_sync_named) refreshes the ids a draw's handle loads name and no other; an id
 * the CPU writes again after its refresh in the same present is refreshed again by the next draw naming it, and one
 * with no write since is not.
 */
TEST(nvn_the_named_sync_refreshes_the_named_texture_not_another)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    CHECK(nvn_texset_layout());
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x80000 + hp - 1) / hp * hp, size = 64 * hp, pool = heap + 0x300;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    nvn_tex_desc da = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1, .flags = 1u << 4,
                        .stride = 256, .pool = pool, .offset = 0 };
    nvn_tex_desc db = da;
    db.offset = 16 * hp;
    CHECK(nvn_tex_layout(&da));
    CHECK(nvn_tex_layout(&db));
    const uint64_t ta = heap + 0x400, tb = heap + 0x500;
    CHECK(nvn_texture_record(ta, &da, NULL));
    CHECK(nvn_texture_record(tb, &db, NULL));
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    r.st = &st;
    c->x[3] = 0;
    c->x[1] = 61;
    c->x[2] = ta;
    nvnh_nvnTexturePoolRegisterTexture(c, m);
    c->x[1] = 62;
    c->x[2] = tb;
    nvnh_nvnTexturePoolRegisterTexture(c, m);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(nvn_vk_flush(&r));
    /* both written; a draw naming 61 uploads 61 only: 62 still has its change, which a draw naming it takes */
    /* guest stores, with the write marks lifted code sets */
    m[at + 100] ^= 0x5a;
    rl_dirty_lifted(m, at + 100, 1);
    m[at + 16 * hp + 100] ^= 0x33;
    rl_dirty_lifted(m, at + 16 * hp + 100, 1);
    g.presents++;
    const uint32_t a61 = 61, a62 = 62;
    uint64_t u0 = nvn_vk_uploads(), n0 = nvn_texset_named_refreshes();
    CHECK_EQ(nvn_texset_sync_named(&r, &a61, 1), RL_OK);
    uint64_t u1 = nvn_vk_uploads();
    CHECK(u1 > u0);
    CHECK_EQ(nvn_texset_named_refreshes() - n0, 1u);
    CHECK_EQ(nvn_texset_sync_named(&r, &a62, 1), RL_OK);
    uint64_t u2 = nvn_vk_uploads();
    CHECK(u2 > u1);
    /* nothing written since: a second draw naming 61 in this present does nothing */
    n0 = nvn_texset_named_refreshes();
    CHECK_EQ(nvn_texset_sync_named(&r, &a61, 1), RL_OK);
    CHECK_EQ(nvn_texset_named_refreshes(), n0);
    CHECK_EQ(nvn_vk_uploads(), u2);
    m[at + 200] ^= 0x11;
    rl_dirty_lifted(m, at + 200, 1);
    CHECK_EQ(nvn_texset_sync_named(&r, &a61, 1), RL_OK);
    CHECK_EQ(nvn_texset_named_refreshes() - n0, 1u);
    uint64_t u3 = nvn_vk_uploads();
    CHECK(u3 > u2);
    g.presents++;
    CHECK_EQ(nvn_texset_sync_named(&r, &a61, 1), RL_OK);
    CHECK_EQ(nvn_vk_uploads(), u3);
    /* exactness: the full sweep finds nothing left to upload for either */
    g.presents++;
    u3 = nvn_vk_uploads();
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK_EQ(nvn_vk_uploads(), u3);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_the_narrowed_sweep_finds_nothing_a_full_sweep_would_change)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    CHECK(nvn_texset_layout());
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x80000 + hp - 1) / hp * hp, size = 64 * hp, pool = heap + 0x300;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    nvn_tex_desc da = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1, .flags = 1u << 4,
                        .stride = 256, .pool = pool, .offset = 0 };
    nvn_tex_desc db = da;
    db.offset = 16 * hp;
    CHECK(nvn_tex_layout(&da));
    CHECK(nvn_tex_layout(&db));
    const uint64_t ta = heap + 0x400, tb = heap + 0x500;
    CHECK(nvn_texture_record(ta, &da, NULL));
    CHECK(nvn_texture_record(tb, &db, NULL));
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    r.st = &st;
    nvn_texset_narrow_force(1);
    nvn_texset_sweep_dirty_force(1);
    c->x[3] = 0;
    c->x[1] = 61;
    c->x[2] = ta;
    nvnh_nvnTexturePoolRegisterTexture(c, m);
    c->x[1] = 62;
    c->x[2] = tb;
    nvnh_nvnTexturePoolRegisterTexture(c, m);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(nvn_vk_flush(&r));
    /* two quiet presents so the sweep index and the log cursor are made */
    g.presents++;
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    g.presents++;
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    uint64_t l0, lv0, l1, lv1, v0, s0, d0, d1, u0;
    /* Nothing written: the sweep goes by the log and visits no id. */
    g.presents++;
    nvn_texset_log_counts(&l0, &lv0);
    u0 = nvn_vk_uploads();
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    nvn_texset_log_counts(&l1, &lv1);
    CHECK_EQ(lv1 - lv0, 0u);
    CHECK_EQ(nvn_vk_uploads(), u0);
    /* The CPU writes the first texture: the log names it alone and its bytes are uploaded. */
    /* a guest store, with the write mark lifted code sets */
    m[at + 100] ^= 0x5a;
    rl_dirty_lifted(m, at + 100, 1);
    g.presents++;
    nvn_texset_log_counts(&l0, &lv0);
    u0 = nvn_vk_uploads();
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    nvn_texset_log_counts(&l1, &lv1);
    CHECK_EQ(l1 - l0, 1u);
    CHECK_EQ(lv1 - lv0, 1u);
    CHECK(nvn_vk_uploads() > u0);
    g.presents++;
    const uint32_t id = 61;
    CHECK_EQ(nvn_texset_sync_named(&r, &id, 1), RL_OK);
    m[at + 200] ^= 0x35;
    rl_dirty_lifted(m, at + 200, 1);
    u0 = nvn_vk_uploads();
    nvn_texset_log_counts(&l0, &lv0);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    nvn_texset_log_counts(&l1, &lv1);
    CHECK_EQ(lv1 - lv0, 1u);
    CHECK(nvn_vk_uploads() > u0);
    /* Exactness: the full sweep (check mode weighs every id) finds nothing left to change. */
    nvn_texset_sweep_counts(&v0, &s0, &d0);
    nvn_texset_sweep_dirty_force(2);
    nvn_texset_narrow_force(0);
    g.presents++;
    u0 = nvn_vk_uploads();
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    nvn_texset_sweep_counts(&v0, &s0, &d1);
    CHECK_EQ(d1, d0);
    CHECK_EQ(nvn_vk_uploads(), u0);
    /* Positive control: a write the narrowed sweep did not see is found by the full one, so the check can fail. */
    m[at + 16 * hp + 100] ^= 0x33;
    rl_dirty_lifted(m, at + 16 * hp + 100, 1);
    g.presents++;
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(nvn_vk_uploads() > u0);
    nvn_texset_narrow_force(-1);
    nvn_texset_sweep_dirty_force(0);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_mirror_reads_back_only_the_pages_a_program_marks)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp;
    uint64_t size = 64 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    uint64_t pages = nvn_mirror_written_pages_address();
    CHECK(pages != 0);
    rl_st32(m, at + 37 * hp + 20, 1);
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof mark_spv,
                                     .pCode = mark_spv };
    VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(mark_push) };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &pcr };
    VkShaderModule sm = 0;
    VkPipelineLayout pl = 0;
    VkPipeline pipe = 0;
    CHECK_EQ(VK(vkCreateShaderModule)(g.dev, &smi, NULL, &sm), VK_SUCCESS);
    CHECK_EQ(VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &pl), VK_SUCCESS);
    VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                   .module = sm,
                                                   .pName = "main" },
                                        .layout = pl };
    CHECK_EQ(VK(vkCreateComputePipelines)(g.dev, NULL, 1, &cpi, NULL, &pipe), VK_SUCCESS);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    uint64_t up0, down0, syncs0, read0, marked0;
    nvn_mirror_stats(&up0, &down0, &syncs0, &read0, &marked0);
    nvn_mirror_why w0, w1;
    nvn_mirror_why_take(&w0);
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    mark_push p = { pages, gpu + 37 * hp + 20, 0x5eed };
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    VK(vkCmdPushConstants)(g.cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    nvn_vk_barrier(g.cb);
    nvn_mirror_written_marked();
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(rl_ld32(m, at + 37 * hp + 20), 0x5eedu);
    CHECK_EQ(rl_ld32(m, at + 37 * hp + 16), 0u);
    uint64_t up1, down1, syncs1, read1, marked1;
    nvn_mirror_stats(&up1, &down1, &syncs1, &read1, &marked1);
    CHECK_EQ(marked1 - marked0, 1u);
    CHECK_EQ(read1 - read0, (uint64_t)PAGE_BYTES);
    CHECK(!nvn_mirror_readback_pending());
    /* the split of the stats line names the cause: the page came back for its mark, and the pool's first upload was
     * of a new mirror */
    nvn_mirror_why_take(&w1);
    CHECK_EQ(w1.read[NVN_MW_MARKED] - w0.read[NVN_MW_MARKED], (uint64_t)PAGE_BYTES);
    CHECK_EQ(w1.noted[NVN_MW_MARKED] - w0.noted[NVN_MW_MARKED], (uint64_t)PAGE_BYTES);
    CHECK_EQ(w1.read[NVN_MW_OTHER] - w0.read[NVN_MW_OTHER], 0u);
    /* a new mirror's upload leaves out its zero 4 KiB pages: the one the guest wrote goes up */
    CHECK(w1.up_fresh - w0.up_fresh >= PAGE_BYTES);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    rl_settings_set("nvn.memory", "auto");
}

/**
 * The storage a read-only program binds is never read back: only a program that can store to guest memory notes its
 * bindings as written (each for its cause), so the readback after its batch copies them and nothing else.
 */
TEST(nvn_mirror_reads_back_the_storage_only_of_programs_that_store)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, 64 * hp, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    CHECK(!nvn_mirror_readback_pending());
    nvn_mirror_why w0, w1;
    nvn_mirror_why_take(&w0);
    /* read-only: a draw's slot and a dispatch's storage buffer over 32 pages note nothing */
    nvn_module ro = { .stores_guest = false }, st = { .stores_guest = true };
    nvn_draw_mirror_storage(&ro, gpu, 32 * hp, NVN_MW_SLOT);
    nvn_draw_mirror_storage(&ro, gpu + 32 * hp, 32 * hp, NVN_MW_STORAGE);
    CHECK(!nvn_mirror_readback_pending());
    CHECK(nvn_vk_begin(&r) && nvn_vk_flush(&r));
    nvn_mirror_why_take(&w1);
    CHECK_EQ(w1.noted[NVN_MW_SLOT] - w0.noted[NVN_MW_SLOT], 0u);
    CHECK_EQ(w1.noted[NVN_MW_STORAGE] - w0.noted[NVN_MW_STORAGE], 0u);
    CHECK_EQ(w1.read[NVN_MW_SLOT] + w1.read[NVN_MW_STORAGE], w0.read[NVN_MW_SLOT] + w0.read[NVN_MW_STORAGE]);
    /* storing: the same bindings are noted and read back after the batch, each for its cause */
    nvn_draw_mirror_storage(&st, gpu, 2 * hp, NVN_MW_SLOT);
    nvn_draw_mirror_storage(&st, gpu + 32 * hp, 3 * hp, NVN_MW_STORAGE);
    CHECK(nvn_mirror_readback_pending());
    CHECK(nvn_vk_begin(&r) && nvn_vk_flush(&r));
    CHECK(!nvn_mirror_readback_pending());
    nvn_mirror_why_take(&w0);
    CHECK_EQ(w0.noted[NVN_MW_SLOT] - w1.noted[NVN_MW_SLOT], 2 * hp);
    CHECK_EQ(w0.read[NVN_MW_SLOT] - w1.read[NVN_MW_SLOT], 2 * hp);
    CHECK_EQ(w0.read[NVN_MW_STORAGE] - w1.read[NVN_MW_STORAGE], 3 * hp);
    rl_settings_set("nvn.memory", "auto");
}

static bool mark_pipeline(VkShaderModule *sm, VkPipelineLayout *pl, VkPipeline *pipe);

/**
 * A program whose stores through its compute bases and slots mark their pages (a table translated for a mirroring
 * device) has the bitmap's pages of its bindings read back, not the bindings: a dispatch storing one word into a 64 KiB
 * base reads back that word's page, and the word reaches guest memory. A program with a store path that marks nothing
 * (here its binding stores) has its whole binding read back, counted as a fallback.
 */
TEST(nvn_mirror_reads_back_only_the_marked_pages_of_a_marking_programs_bindings)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    uint64_t span = 64 * 1024, size = (2 * span + hp - 1) / hp * hp;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    VkShaderModule sm = 0;
    VkPipelineLayout pl = 0;
    VkPipeline pipe = 0;
    CHECK(mark_pipeline(&sm, &pl, &pipe));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    nvn_module marking = { .stores_guest = true, .bound_store = true, .bound_marked = true };
    nvn_module unmarked = { .stores_guest = true, .bound_store = true, .bound_marked = false };
    nvn_module mixed = { .stores_guest = true, .bound_store = true, .bound_marked = true, .global_store = true };
    CHECK(nvn_draw_writes_marked(&marking));
    CHECK(!nvn_draw_writes_marked(&unmarked));
    CHECK(!nvn_draw_writes_marked(&mixed));
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    CHECK(!nvn_mirror_readback_pending());
    nvn_module ranged = { .stores_guest = true, .global_store = true, .store_ranged = true, .marks_pages = true };
    for (int k = 0; k < 3; k++) {
        bool marks = k != 2;
        uint64_t base = gpu + (uint64_t)(k % 2) * span, word = 5 * PAGE_BYTES + 20;
        uint64_t up0, down0, syncs0, read0, marked0, up1, down1, syncs1, read1, marked1;
        nvn_mirror_why w0, w1;
        nvn_mirror_stats(&up0, &down0, &syncs0, &read0, &marked0);
        nvn_mirror_why_take(&w0);
        CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
        mark_push p = { nvn_mirror_written_pages_address(), base + word, 0x600d + (uint32_t)k };
        VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        VK(vkCmdPushConstants)(g.cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
        VK(vkCmdDispatch)(g.cb, 1, 1, 1);
        nvn_vk_barrier(g.cb);
        /* A ranged global store has no bound store to request the bitmap separately. A frame without a
         * dispatch must still see its output, not the guest's pre-dispatch bytes. */
        const nvn_module *program = k == 0 ? &marking : k == 1 ? &ranged : &unmarked;
        nvn_draw_mirror_storage(program, base, span, NVN_MW_BASE);
        if (program->bound_marked)
            nvn_mirror_written_marked();
        CHECK(nvn_vk_flush(&r));
        CHECK(!nvn_mirror_readback_pending());
        CHECK_EQ(rl_ld32(m, at + (base - gpu) + word), 0x600du + (uint32_t)k);
        nvn_mirror_stats(&up1, &down1, &syncs1, &read1, &marked1);
        nvn_mirror_why_take(&w1);
        CHECK_EQ(read1 - read0, marks ? (uint64_t)PAGE_BYTES : span);
        CHECK_EQ(w1.noted[NVN_MW_BASE] - w0.noted[NVN_MW_BASE], marks ? 0u : span);
        CHECK_EQ(w1.bind_marked - w0.bind_marked, marks ? 1u : 0u);
        CHECK_EQ(w1.bind_fallback - w0.bind_fallback, marks ? 0u : 1u);
        CHECK_EQ(w1.fallback_bytes - w0.fallback_bytes, marks ? 0u : span);
    }
    /* the mark the fallback batch's shader made is still in the bitmap: a marking batch takes it, so no later test
     * reads that page back */
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    nvn_mirror_written_marked();
    CHECK(nvn_vk_flush(&r));
    CHECK(!nvn_mirror_readback_pending());
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    rl_settings_set("nvn.memory", "auto");
}

/**
 * A readback that lands the device's bytes on a page the CPU has not written since its upload leaves the page clean:
 * the guest has the device's bytes, the next sync uploads nothing, and a later CPU write to the page still faults into
 * the tracker and reaches the device.
 */
TEST(nvn_mirror_readback_landing_leaves_a_clean_page_clean)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + 16 * hp - 1) / (16 * hp) * (16 * hp), pool = heap + 0x100;
    uint8_t *m = t_mem();
    uint32_t n = 64;
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 100 + i);
    for (uint32_t pg = 1; pg < 32; pg++)
        rl_st32(m, at + pg * hp + 8, pg);
    CHECK(nvn_pool_make(pool, at, 32 * hp, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    /* the first batch uploads the pool and arms it; the second lands on page 20, then nothing is dirty */
    CHECK(run_copy(&r, gpu, gpu + 8 * hp, n));
    CHECK(run_copy(&r, gpu, gpu + 20 * hp, n));
    uint64_t p20 = at + 20 * hp;
    CHECK_EQ(rl_ld32(m, p20 + 4 * 5), 106u);
#if defined(__linux__)
    /* the landing moved the page aside; elsewhere it writes the page in place, which leaves it dirty until a sync */
    CHECK(!nvn_track_page_dirty(p20));
#endif
    CHECK(!nvn_track_page_dirty(p20 + hp));
    uint64_t up0, down0, syncs0, read0, marked0, up1, down1, syncs1, read1, marked1;
    nvn_mirror_stats(&up0, &down0, &syncs0, &read0, &marked0);
    rl_st32(m, at, 7); /* any CPU write, so the sync runs (page 0) */
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    nvn_mirror_stats(&up1, &down1, &syncs1, &read1, &marked1);
    CHECK(up1 - up0 <= 16 * hp);
    CHECK(!nvn_track_page_dirty(p20));
    /* a CPU write to the landed page faults into the tracker and the device gets it */
    CHECK(!t_write(p20 + 0x40, 0x5a).faulted);
    CHECK(nvn_track_page_dirty(p20));
    CHECK(run_copy(&r, gpu + 20 * hp + 0x40, gpu + 9 * hp, 1));
    CHECK_EQ(m[at + 9 * hp], 0x5bu);
    rl_settings_set("nvn.memory", "auto");
}

/**
 * A readback whose changed pieces lie far apart lands both, and only them: the pages between (more than a window's
 * gap of unchanged ones) keep the guest's bytes, a CPU write there is not lost, and the pages stay clean. The positive
 * control: with the destination equal to the device's bytes but for the two ends, a copy of the whole span changes
 * exactly those.
 */
TEST(nvn_mirror_readback_lands_changed_pieces_far_apart_and_leaves_the_pages_between)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + 16 * hp - 1) / (16 * hp) * (16 * hp), pool = heap + 0x100;
    uint8_t *m = t_mem();
    uint32_t span = 20, wpp = (uint32_t)(hp / 4), n = span * wpp;
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 1000 + i);
    CHECK(nvn_pool_make(pool, at, 64 * hp, 0));
    uint64_t gpu = nvn_pool_gpu(pool), dst = at + 24 * hp;
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    /* the span reaches the destination whole: the device and the guest agree there after the readback */
    CHECK(run_copy(&r, gpu, gpu + 24 * hp, n));
    for (uint32_t i = 0; i < n; i += 97)
        CHECK_EQ(rl_ld32(m, dst + 4ull * i), 1001u + i);
    /* the CPU changes the first and last page of the source; the device's copy then differs from the guest's there */
    rl_st32(m, at + 8, 0xAAAA0001u);
    rl_st32(m, at + (span - 1) * hp + 8, 0xAAAA0002u);
    CHECK(run_copy(&r, gpu, gpu + 24 * hp, n));
    CHECK_EQ(rl_ld32(m, dst + 8), 0xAAAA0002u);
    CHECK_EQ(rl_ld32(m, dst + (span - 1) * hp + 8), 0xAAAA0003u);
    for (uint32_t pg = 1; pg + 1 < span; pg++) {
        CHECK_EQ(rl_ld32(m, dst + pg * hp + 16), 1001u + pg * wpp + 4);
        CHECK(!nvn_track_page_dirty(dst + pg * hp));
    }
    rl_settings_set("nvn.memory", "auto");
}

/**
 * The memory check counts a binding at GPU address 0 of a nonzero size as a null bind, and one at an address no live
 * pool holds as an unmapped bind, while pools are mirrored; a binding inside a mirror, or of size 0, is not counted.
 * Set to stop, it asks the caller to stop and names the binding, and the next sync fails with that text.
 */
TEST(nvn_mirror_mem_check_counts_null_and_unmapped_binds)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    CHECK(nvn_pool_make(pool, at, 16 * hp, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    r.submit = 7;
    r.pos = 3;
    nvn_mirror_check_force(1, 0);
    nvn_mirror_check k0, k1;
    nvn_mirror_check_take(&k0);
    CHECK(!nvn_mirror_check_null("a draw's storage slot", "abc", 4, 2, gpu + hp, 0x100, &r));
    CHECK(!nvn_mirror_check_null("a draw's storage slot", "abc", 4, 3, 0, 0, &r));
    nvn_mirror_check_take(&k1);
    CHECK_EQ(k1.null_bind - k0.null_bind, 0u);
    CHECK_EQ(k1.unmapped_bind - k0.unmapped_bind, 0u);
    CHECK(!nvn_mirror_check_null("a draw's storage slot", "abc", 4, 2, 0, 0x100, &r));
    CHECK(!nvn_mirror_check_null("a dispatch's storage buffer", "def", 5, 0, gpu + 0x40000000000ull, 0x10, &r));
    nvn_mirror_check_take(&k1);
    CHECK_EQ(k1.null_bind - k0.null_bind, 1u);
    CHECK_EQ(k1.unmapped_bind - k0.unmapped_bind, 1u);
    CHECK(strstr(nvn_mirror_check_first(), "a null bind: a draw's storage slot of program abc stage 4 slot") != NULL);
    CHECK(strstr(nvn_mirror_check_first(), "submit 7 command 3") != NULL);
    /* stop: the first one found is named and the next sync fails with it */
    nvn_mirror_check_force(0, 0);
    nvn_mirror_check_force(2, 0);
    CHECK(nvn_mirror_check_null("a dispatch's storage buffer", "def", 5, 1, 0, 0x10, &r));
    CHECK(strstr(nvn_mirror_check_first(), "a null bind: a dispatch's storage buffer of program def") != NULL);
    CHECK(!nvn_mirror_sync(&r, false));
    CHECK(strstr(nvn_mirror_failure(), "null bind") != NULL);
    nvn_mirror_check_force(0, 0);
    nvn_mirror_check_force(-1, 0);
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_mirror_upload_forgets_feedback_stride_after_a_partial_cpu_write)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    if (!T_FIXTURE(have_device())) {
        CHECK_EQ(rl_settings_set("nvn.memory", "auto"), RL_SETTING_OK);
        return;
    }
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    uint8_t *mem = t_mem();
    rl_st32(mem, at + 4, 16);
    CHECK(nvn_pool_make(pool, at, 4 * hp, 0));
    uint64_t ctrl = nvn_pool_gpu(pool) + 4;
    replay r = { .c = c, .mem = mem };
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    nvn_xfb_stride_note(ctrl, 16);
    uint32_t stride;
    CHECK(nvn_xfb_stride_known(ctrl, &stride));
    CHECK_EQ(stride, 16u);
    mem[at + 4] = 32;
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    CHECK(!nvn_xfb_stride_known(ctrl, &stride));
    CHECK_EQ(rl_settings_set("nvn.memory", "auto"), RL_SETTING_OK);
}

TEST(nvn_mirror_copies_only_written_pages_across_an_unrelated_map_change)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    for (uint32_t i = 0; i < 64; i++)
        rl_st32(m, at + i * hp, i + 1);
    CHECK(nvn_pool_make(pool, at, 64 * hp, 0));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    uint64_t up0, down0, syncs0, read0, marked0;
    nvn_mirror_stats(&up0, &down0, &syncs0, &read0, &marked0);
    /* The heap grows past the pool: the map changes, the pool's pages do not. */
    t_heap(c, 0x800000);
    rl_st32(m, at + 40 * hp, 99);
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    uint64_t up1, down1, syncs1, read1, marked1;
    nvn_mirror_stats(&up1, &down1, &syncs1, &read1, &marked1);
    /* One write opens its group of pages (nvn_watch.c), not the pool. */
    CHECK(up1 - up0 >= hp && up1 - up0 <= 16 * hp);
    rl_settings_set("nvn.memory", "auto");
}

/**
 * A transfer memory with permission 0 (the Opus decoder's) over dirty pages of a mirrored pool makes them PROT_NONE on
 * the host: the sync skips them (it read them and crashed, 7900 XTX at the Continue load) and uploads them once the
 * transfer memory is closed.
 */
TEST(nvn_mirror_sync_skips_pages_a_transfer_memory_closed_and_uploads_them_after)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + 16 * hp - 1) / (16 * hp) * (16 * hp), pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, 64 * hp, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    for (uint32_t i = 0; i < 64; i++)
        rl_st32(m, at + 4ull * i, 500 + i);
    CHECK_EQ(t_svc(c, SVC_CREATE_TRANSFER_MEMORY, 0, at, 4 * hp, 0, 0, 0), 0u);
    uint32_t h = (uint32_t)c->x[1];
    CHECK_EQ(rl_vm_host_prot(&hos.vm, at), PROT_NONE);
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, h, 0, 0, 0, 0, 0), 0u);
    CHECK(rl_vm_host_prot(&hos.vm, at) & PROT_READ);
    CHECK(run_copy(&r, gpu, gpu + 8 * hp, 64));
    CHECK(nvn_vk_settle());
    CHECK_EQ(rl_ld32(m, at + 8 * hp + 4 * 5), 506u); /* the copy program adds 1 */
    CHECK_EQ(rl_ld32(m, at + 8 * hp + 4 * 63), 564u);
    rl_settings_set("nvn.memory", "auto");
}

/**
 * A map change over part of a mirrored pool drops the tracking of just those pages: the next sync copies them, not the
 * pool. More map changes between two syncs than the vm's ring keeps, all outside the pool's 2 MiB regions, copy
 * nothing of it (the region stamps the first mirror turned on tell).
 */
TEST(nvn_mirror_copies_only_the_pages_a_map_change_touched)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100, far = (heap + 0x300000) / hp * hp;
    uint8_t *m = t_mem();
    for (uint32_t i = 0; i < 64; i++)
        rl_st32(m, at + i * hp, i + 1);
    CHECK(nvn_pool_make(pool, at, 64 * hp, 0));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    uint64_t up0, down0, syncs0, read0, marked0, up1, down1, syncs1, read1, marked1;
    /* one change over page 40 of the pool */
    rl_vm_block b = rl_vm_query(&hos.vm, at + 40 * hp);
    nvn_mirror_stats(&up0, &down0, &syncs0, &read0, &marked0);
    CHECK_EQ(rl_vm_set(&hos.vm, at + 40 * hp, hp, b.perm, b.tag, RL_VM_KEEP), 0);
    rl_st32(m, at + 40 * hp + 4, 77);
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    nvn_mirror_stats(&up1, &down1, &syncs1, &read1, &marked1);
    CHECK_EQ(up1 - up0, hp);
    /* more changes than the ring keeps, far from the pool */
    rl_vm_block fb = rl_vm_query(&hos.vm, far);
    for (uint32_t i = 0; i <= RL_VM_CHANGES; i++)
        CHECK_EQ(rl_vm_set(&hos.vm, far, hp, fb.perm, fb.tag, RL_VM_KEEP), 0);
    rl_st32(m, at + 3 * hp, 5); /* a write, so the sync runs: its group of pages moves */
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    nvn_mirror_stats(&up0, &down0, &syncs0, &read0, &marked0);
    CHECK(up0 - up1 <= 16 * hp);
    rl_settings_set("nvn.memory", "auto");
}

/**
 * Freeing one mirror leaves the others' tracking as it was: the next sync uploads none of their pages again, and a
 * CPU write to one of them still faults into the tracker and reaches the device.
 */
TEST(nvn_mirror_free_leaves_the_other_mirrors_tracked)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    nvn_mirror_keep_force(0);
    uint64_t hp = hos.vm.host_page;
    uint64_t heap = t_heap(c, 0x800000);
    CHECK(heap);
    uint64_t a = (heap + 0x20000 + 16 * hp - 1) / (16 * hp) * (16 * hp), b = a + 64 * hp;
    uint64_t pa = heap + 0x100, pb = heap + 0x200;
    uint8_t *m = t_mem();
    for (uint32_t i = 0; i < 64; i++) {
        rl_st32(m, a + i * hp, i + 1);
        rl_st32(m, b + i * hp, i + 100);
    }
    CHECK(nvn_pool_make(pa, a, 64 * hp, 0));
    CHECK(nvn_pool_make(pb, b, 64 * hp, 0));
    /* Build the dirty-run index. Removing the first mirror below shifts every other index. */
    for (uint32_t i = 0; i < 32; i++)
        CHECK(nvn_pool_make(heap + 0x1000 + 0x100 * i, b + (96 - i) * hp, hp, 0));
    uint64_t gb = nvn_pool_gpu(pb);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    uint64_t up0, down0, syncs0, read0, marked0, up1, down1, syncs1, read1, marked1;
    nvn_mirror_stats(&up0, &down0, &syncs0, &read0, &marked0);
    c->x[0] = pa;
    nvnh_nvnMemoryPoolFinalize(c, m);
    rl_st32(m, b + 50 * hp + 8, 9); /* a write, so the sync runs: its group of pages moves */
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    nvn_mirror_stats(&up1, &down1, &syncs1, &read1, &marked1);
    CHECK(up1 - up0 <= 16 * hp);
    CHECK(!nvn_track_page_dirty(b + 10 * hp));
    CHECK(!t_write(b + 10 * hp + 0x40, 0x31).faulted);
    CHECK(nvn_track_page_dirty(b + 10 * hp));
    CHECK(run_copy(&r, gb + 10 * hp + 0x40, gb + 20 * hp, 1));
    CHECK_EQ(m[b + 20 * hp], 0x32u);
    c->x[0] = pb;
    nvnh_nvnMemoryPoolFinalize(c, m);
    for (uint32_t i = 0; i < 32; i++) {
        c->x[0] = heap + 0x1000 + 0x100 * i;
        nvnh_nvnMemoryPoolFinalize(c, m);
    }
    nvn_mirror_keep_force(-1);
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_mirror_bounds_a_recording_batch_and_reuses_its_staging)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    const uint64_t size = 96ull << 20;
    uint64_t heap = t_heap(c, size + 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    for (uint64_t o = 0; o < size; o += 4096)
        rl_st32(m, at + o, (uint32_t)(o >> 12) | 1u);
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    /* The pool's first upload, while a batch records: it is sent in slices, so a few chunks carry all 96 MiB. */
    uint64_t made0 = nvn_mirror_staging_made();
    CHECK(nvn_vk_begin(&r));
    CHECK(nvn_mirror_sync(&r, true));
    CHECK(nvn_vk_flush(&r));
    uint64_t made1 = nvn_mirror_staging_made();
    CHECK(made1 - made0 <= 2);
    /* Every page again: the chunks of the first upload carry it, none is made. */
    for (uint64_t o = 0; o < size; o += 4096)
        rl_st32(m, at + o, (uint32_t)(o >> 12) + 7u);
    CHECK(nvn_vk_begin(&r));
    CHECK(nvn_mirror_sync(&r, true));
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(nvn_mirror_staging_made(), made1);
    /* The device holds the second bytes: copy a word from the last slice and read it back. */
    CHECK(run_copy(&r, gpu + size - 4096, gpu, 1));
    CHECK_EQ(rl_ld32(m, at), (uint32_t)((size - 4096) >> 12) + 8u);
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_mirror_reuses_upload_staging_across_queued_submissions)
{
    CHECK_EQ(setenv("RELIFT_NVN_SLOTS", "2", 1), 0);
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    if (!T_FIXTURE(have_device())) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    const uint64_t size = 8ull << 20;
    uint64_t heap = t_heap(c, size + 0x400000), hp = hos.vm.host_page;
    uint64_t pool = heap + 0x100, data = (heap + 0x20000 + hp - 1) / hp * hp;
    CHECK(nvn_pool_make(pool, data, size, 0));
    uint8_t *mem = t_mem();
    replay r = {.c = c, .mem = mem};
    nvn_vk_pool_stats warm = {0}, end;
    nvn_vk_submit_lazy_force(1);
    for (uint32_t frame = 1; frame <= 32; frame++) {
        if (frame == 17)
            nvn_vk_pool_stats_get(&warm);
        for (uint64_t page = 0; page < size; page += hp)
            rl_st32(mem, data + page, frame);
        CHECK(nvn_vk_begin(&r));
        CHECK(nvn_mirror_sync(&r, false));
        CHECK(nvn_vk_submit(&r));
    }
    nvn_vk_pool_stats_get(&end);
    nvn_vk_submit_lazy_force(-1);
    CHECK_EQ(end.made, warm.made);
    CHECK(nvn_vk_settle());
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(run_copy(&r, gpu + size - hp, gpu, 1));
    CHECK_EQ(rl_ld32(r.mem, data), 33u);
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_mirror_steady_batches_make_and_free_no_device_memory)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    setenv("RELIFT_NVN_VK_CALLS", "1", 1);
    nvn_vkcalls_install();
    const uint64_t size = 96ull << 20;
    uint64_t heap = t_heap(c, size + 0x400000);
    CHECK(heap);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    /* Each batch: the CPU writes 40 MiB of the first half (an upload past a slice, whose chunk was freed at every
     * flush before the pool), the device copies a page of it into the second half (a readback). */
    uint64_t calls = 0, made = 0;
    double ns = 0;
    nvn_vk_pool_stats st0, st1;
    for (uint32_t i = 0; i < 55; i++) {
        if (i == 5) {
            nvn_vkcalls_reset();
            nvn_vk_pool_stats_get(&st0);
        }
        for (uint64_t o = 0; o < (40ull << 20); o += 4096)
            rl_st32(m, at + o, i * 1000u + (uint32_t)(o >> 12));
        CHECK(run_copy(&r, gpu, gpu + size / 2, 4096 / 4));
        CHECK_EQ(rl_ld32(m, at + size / 2), i * 1000u + 1u); /* the program adds 1 */
    }
    nvn_vk_pool_stats_get(&st1);
    CHECK_EQ(st1.made - st0.made, 0u);
    CHECK_EQ(st1.freed - st0.freed, 0u);
    CHECK(nvn_vkcalls_total("vkAllocateMemory", false, &calls, &ns));
    made = calls;
    CHECK(nvn_vkcalls_total("vkFreeMemory", false, &calls, &ns));
    if (made || calls)
        nvn_vkcalls_report(50.0);
    CHECK_EQ(made, 0u);
    CHECK_EQ(calls, 0u);
    unsetenv("RELIFT_NVN_VK_CALLS");
    nvn_vkcalls_reset();
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_staging_kept_until_its_batch_ran_goes_back_to_the_pool)
{
    CHECK(t_boot(NULL) != NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    setenv("RELIFT_NVN_VK_CALLS", "1", 1);
    nvn_vkcalls_install();
    replay r;
    memset(&r, 0, sizeof r);
    r.mem = t_mem();
    nvn_vk_pool_stats st0, st1;
    uint64_t allocs = 0, frees = 0;
    double ns = 0;
    /* A texture upload's staging (kept until its batch ran) and a texture readback's, per batch, as the replay does. */
    for (uint32_t i = 0; i < 55; i++) {
        if (i == 5) {
            nvn_vkcalls_reset();
            nvn_vk_pool_stats_get(&st0);
        }
        staging up_s, rb_s;
        CHECK(nvn_vk_staging_new(&up_s, (3ull << 20) + i));
        CHECK(nvn_vk_readback_new(&rb_s, 1ull << 20));
        CHECK(nvn_vk_begin(&r));
        VK(vkCmdFillBuffer)(g.cb, up_s.buf, 0, 4096, i);
        nvn_vk_barrier(g.cb);
        VkBufferCopy bc = { .size = 4096 };
        VK(vkCmdCopyBuffer)(g.cb, up_s.buf, rb_s.buf, 1, &bc);
        CHECK(nvn_untile_keep_buffer(up_s.buf, up_s.memory));
        CHECK(nvn_vk_flush(&r));
        CHECK_EQ(rl_ld32(rb_s.map, 0), i);
        nvn_vk_staging_free(&rb_s);
    }
    CHECK(nvn_vk_flush(&r));
    nvn_vk_pool_stats_get(&st1);
    CHECK(nvn_vkcalls_total("vkAllocateMemory", false, &allocs, &ns));
    CHECK(nvn_vkcalls_total("vkFreeMemory", false, &frees, &ns));
    CHECK_EQ(st1.made - st0.made, 0u);
    CHECK(st1.reused - st0.reused >= 100u);
    CHECK_EQ(allocs, 0u);
    CHECK_EQ(frees, 0u);
    unsetenv("RELIFT_NVN_VK_CALLS");
    nvn_vkcalls_reset();
}

/** @brief Makes a pipeline over ptr_spv; false when the device refuses. */
static bool ptr_pipeline(VkShaderModule *sm, VkPipelineLayout *pl, VkPipeline *pipe)
{
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof ptr_spv,
                                     .pCode = ptr_spv };
    VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(ptr_push) };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &pcr };
    if (VK(vkCreateShaderModule)(g.dev, &smi, NULL, sm) != VK_SUCCESS ||
        VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, pl) != VK_SUCCESS)
        return false;
    VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                   .module = *sm,
                                                   .pName = "main" },
                                        .layout = *pl };
    return VK(vkCreateComputePipelines)(g.dev, NULL, 1, &cpi, NULL, pipe) == VK_SUCCESS;
}

/** @brief Boots with nvn.memory auto and a 4 MiB heap at *heap; false (the test skipped) without a host device. */
static bool mixed_up(rl_ctx **c, uint64_t *heap)
{
    *c = t_boot(NULL);
    if (!T_CHECK_SETUP(rl_settings_set("nvn.memory", "auto") == RL_SETTING_OK))
        return false;
    if (!T_FIXTURE(have_device()))
        return false;
    *heap = t_heap(*c, 0x400000);
    return true;
}

/*
 * device.json's guestMemoryMirrored says whether the run may mirror pools, not only whether the host can import:
 * with RELIFT_NVN_MIRROR_POOLS or nvn.memory mirror or placed on an importing host, the tables made for the run must
 * mark the pages their stores write, or every mirror is read back after each storing program's batch.
 */
TEST(nvn_guest_memory_counts_as_mirrored_whenever_the_run_may_mirror_a_pool)
{
    t_boot(NULL);
    nvn_mirror_pools_force(NULL);
    unsetenv("RELIFT_NVN_MIRROR_POOLS");
    rl_settings_set("nvn.memory", "auto");
    /* RELIFT_NVN_MIGRATE=0: pools move to mirrors only with it on (their default), see below */
    nvn_pool_migrate_force(0);
    /* a host that revalidates imports per submit (RADV) mirrors every pool from creation (pool_back) */
    nvn_import_revalidates_force(1);
    CHECK(nvn_pools_may_mirror(true));
    rl_settings_set("nvn.memory", "import");
    nvn_pool_replay_force(1);
    CHECK(!nvn_pools_may_mirror(true));
    nvn_pool_replay_force(-1);
    rl_settings_set("nvn.memory", "auto");
    nvn_import_revalidates_force(0);
    CHECK(!nvn_pools_may_mirror(true));
    CHECK(nvn_pools_may_mirror(false));
    rl_settings_set("nvn.memory", "import");
    CHECK(!nvn_pools_may_mirror(true));
    rl_settings_set("nvn.memory", "mirror");
    CHECK(nvn_pools_may_mirror(true));
    rl_settings_set("nvn.memory", "placed");
    CHECK(nvn_pools_may_mirror(true));
    rl_settings_set("nvn.memory", "auto");
    nvn_mirror_pools_force("0x100000:0x1000");
    CHECK(nvn_pools_may_mirror(true));
    nvn_mirror_pools_force(NULL);
    CHECK(!nvn_pools_may_mirror(true));
    /* a host with address replay moves stored-to imports to mirrors at run time (nvn_pool_stored) */
    nvn_pool_migrate_force(1);
    bool replay = nvn_vk_address_replay();
    CHECK(nvn_pools_may_mirror(true) == replay);
    nvn_pool_migrate_force(-1);
    nvn_import_revalidates_force(-1);
}

TEST(nvn_mirror_pools_mirrors_the_listed_pools_and_imports_the_rest)
{
    rl_ctx *c;
    uint64_t heap;
    bool up = T_FIXTURE(mixed_up(&c, &heap));
    if (!up)
        return;
    uint64_t hp = hos.vm.host_page;
    uint64_t a = (heap + 0x20000 + 0xffff) & ~0xffffull, b = a + 0x40000, size = 16 * hp;
    char list[64];
    snprintf(list, sizeof list, "0x%llx:0x%llx", (unsigned long long)a + 0x100, 0x10ull);
    nvn_mirror_pools_force(list);
    CHECK(nvn_mirror_pools_selects(a, size));
    CHECK(!nvn_mirror_pools_selects(b, size));
    uint8_t *m = t_mem();
    uint32_t n = 1000;
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, a + 4ull * i, 100 + i);
    CHECK(nvn_pool_make(heap + 0x100, a, size, 0));
    CHECK(nvn_pool_make(heap + 0x200, b, size, 0));
    uint64_t ga = nvn_pool_gpu(heap + 0x100), gb = nvn_pool_gpu(heap + 0x200);
    CHECK_EQ(nvn_gpu_guest(ga + 0x44), a + 0x44);
    CHECK_EQ(nvn_gpu_guest(gb + 0x44), b + 0x44);
    void *buf;
    uint64_t off;
    CHECK(nvn_guest_buffer(a + 0x40, 4, &buf, &off));
    CHECK(nvn_mirror_buffer(buf));
    CHECK(nvn_mirror_guest(a, 4));
    CHECK(!nvn_mirror_guest(b, size));
    char name[256];
    nvn_pool_name(ga + 8, name, sizeof name);
    CHECK(strstr(name, " mirror ") != NULL);
    CHECK(nvn_guest_buffer(b + 0x40, 4, &buf, &off));
    bool imports = nvn_vk_can_import();
    CHECK(nvn_mirror_buffer(buf) == !imports);
    nvn_pool_name(gb + 8, name, sizeof name);
    t_note("  %s\n", name);
    CHECK(strstr(name, imports ? " import " : " mirror ") != NULL);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    /* Mirror to import: the CPU's bytes reach the mirror by an upload, the program's land in guest memory in place. */
    CHECK(run_copy(&r, ga, gb, n));
    for (uint32_t i = 0; i < n; i += 37)
        CHECK_EQ(rl_ld32(m, b + 4ull * i), 101 + i);
    CHECK_EQ(rl_ld32(m, b + 4ull * (n - 1)), 100 + n);
    /* And back: the import's bytes are the CPU's, the mirror's come back by a readback. */
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, b + 4ull * i, 5000 + 3 * i);
    CHECK(run_copy(&r, gb, ga + 8 * hp, n));
    for (uint32_t i = 0; i < n; i += 37)
        CHECK_EQ(rl_ld32(m, a + 8 * hp + 4ull * i), 5001 + 3 * i);
    CHECK_EQ(rl_ld32(m, a + 8 * hp + 4ull * (n - 1)), 5001 + 3 * (n - 1));
    /* Both sides keep their bytes: the source ranges were not touched. */
    CHECK_EQ(rl_ld32(m, a + 4 * 7), 107u);
    CHECK_EQ(rl_ld32(m, b + 4 * 7), 5021u);
    nvn_mirror_pools_force(NULL);
}

TEST(nvn_a_store_through_a_built_address_reads_every_mirror_back_instead_of_stopping)
{
    rl_ctx *c;
    uint64_t heap;
    bool up = T_FIXTURE(mixed_up(&c, &heap));
    if (!up)
        return;
    uint64_t hp = hos.vm.host_page;
    uint64_t a = (heap + 0x20000 + 0xffff) & ~0xffffull, b = a + 0x40000, size = 16 * hp;
    char list[64];
    snprintf(list, sizeof list, "0x%llx:0x%llx", (unsigned long long)a, (unsigned long long)size);
    nvn_mirror_pools_force(list);
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(heap + 0x100, a, size, 0));
    CHECK(nvn_pool_make(heap + 0x200, b, size, 0));
    uint64_t ga = nvn_pool_gpu(heap + 0x100), gb = nvn_pool_gpu(heap + 0x200);
    CHECK(nvn_mirror_any());
    /* The pointer the program reads is in the imported pool; the bytes it stores to are in the mirror. */
    rl_st64(m, b, ga + 9 * hp);
    rl_st32(m, a + 9 * hp + 12, 1);
    VkShaderModule sm = 0;
    VkPipelineLayout pl = 0;
    VkPipeline pipe = 0;
    CHECK(ptr_pipeline(&sm, &pl, &pipe));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    uint32_t held;
    uint64_t held_bytes, staging;
    nvn_mirrors_held(&held, &held_bytes, &staging);
    uint64_t calls0, batches0, read0;
    nvn_mirror_all_stats(&calls0, &batches0, &read0);
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    ptr_push p = { gb, 0x7eed };
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    VK(vkCmdPushConstants)(g.cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    nvn_vk_barrier(g.cb);
    /* What the draw and dispatch paths call for a program that stores through built addresses without marks. */
    nvn_mirror_written_all("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", NVN_STAGE_COMPUTE,
                           NVN_UNMARKED_ADDRESS);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(rl_ld32(m, a + 9 * hp + 12), 0x7eedu);
    CHECK_EQ(rl_ld32(m, a + 9 * hp + 8), 0u);
    CHECK(!nvn_mirror_readback_pending());
    uint64_t calls1, batches1, read1;
    nvn_mirror_all_stats(&calls1, &batches1, &read1);
    CHECK_EQ(calls1 - calls0, 1u);
    CHECK_EQ(batches1 - batches0, 1u);
    /* Every mirror is read back, and only the mirrors: the imported pool is not. */
    CHECK_EQ(read1 - read0, held_bytes);
    /* A batch without such a program does not take it. */
    CHECK(run_copy(&r, gb, gb + 4 * hp, 4));
    nvn_mirror_all_stats(&calls1, &batches0, &read0);
    CHECK_EQ(batches0, batches1);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    nvn_mirror_pools_force(NULL);
}

/** @brief The mark program's pipeline (mark_spv) and its layout and module. */
static bool mark_pipeline(VkShaderModule *sm, VkPipelineLayout *pl, VkPipeline *pipe)
{
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof mark_spv,
                                     .pCode = mark_spv };
    VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(mark_push) };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &pcr };
    if (VK(vkCreateShaderModule)(g.dev, &smi, NULL, sm) != VK_SUCCESS ||
        VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, pl) != VK_SUCCESS)
        return false;
    VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                   .module = *sm,
                                                   .pName = "main" },
                                        .layout = *pl };
    return VK(vkCreateComputePipelines)(g.dev, NULL, 1, &cpi, NULL, pipe) == VK_SUCCESS;
}

/*
 * With every pool mirrored, a program whose stores through built addresses all mark their pages writes only mirrors,
 * and its writes reach guest memory by the readback of the marked pages: its batch is not one that may write
 * anywhere. It goes on recording past the program (no cut), a read of guest memory outside the mirrors does not
 * submit or wait for it, and a read of the page it marked waits for it and gets the device's bytes.
 */
TEST(nvn_a_marking_store_in_mirror_mode_keeps_its_batch_to_the_mirrors)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp;
    uint64_t size = 64 * hp, pool = heap + 0x100, other = at + size + 0x40000;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(nvn_mirror_guest(at, size));
    CHECK(!nvn_mirror_guest(other, 0x100));
    CHECK(nvn_vk_marks_cover_stores());
    rl_st32(m, at + 37 * hp + 20, 1);
    rl_st32(m, other, 0xabc);
    VkShaderModule sm = 0;
    VkPipelineLayout pl = 0;
    VkPipeline pipe = 0;
    CHECK(mark_pipeline(&sm, &pl, &pipe));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    uint64_t all0, marked0, all1, marked1;
    nvn_vk_store_batches(&all0, &marked0);
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    mark_push p = { nvn_mirror_written_pages_address(), gpu + 37 * hp + 20, 0x5eed };
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    VK(vkCmdPushConstants)(g.cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    nvn_vk_barrier(g.cb);
    /* what the draw and dispatch paths call for a program whose stores all mark */
    nvn_vk_mark_store(true);
    nvn_mirror_written_marked();
    uint64_t sub = nvn_vk_submitted();
    /* not anything: a range outside the mirrors is not one the batch writes; its read neither submits nor waits */
    CHECK(!nvn_vk_unsettled(other, 0x100));
    CHECK(nvn_vk_reading_guest(other, 0x100));
    CHECK(nvn_vk_recording());
    CHECK_EQ(nvn_vk_submitted(), sub);
    CHECK_EQ(rl_ld32(m, other), 0xabcu);
    /* a second marking program in the same batch adds nothing */
    nvn_vk_mark_store(true);
    CHECK(!nvn_vk_unsettled(other, 0x100));
    /* the marked page is one: its read submits the batch, waits for it and its readback, and gets the device's bytes */
    CHECK(nvn_vk_unsettled(at + 37 * hp + 20, 4));
    CHECK(nvn_vk_reading_guest(at + 37 * hp + 20, 4));
    CHECK(!nvn_vk_recording());
    CHECK(nvn_vk_submitted() > sub);
    CHECK(!nvn_mirror_readback_pending());
    CHECK_EQ(rl_ld32(m, at + 37 * hp + 20), 0x5eedu);
    CHECK_EQ(rl_ld32(m, at + 37 * hp + 16), 0u);
    nvn_vk_store_batches(&all1, &marked1);
    CHECK_EQ(all1 - all0, 0u);
    CHECK_EQ(marked1 - marked0, 1u);
    /* a program with a store path that marks no page still makes its batch one that may write anywhere */
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    nvn_vk_mark_store(false);
    CHECK(nvn_vk_unsettled(other, 0x100));
    CHECK(nvn_vk_flush(&r));
    nvn_vk_store_batches(&all0, &marked0);
    CHECK_EQ(all0 - all1, 1u);
    CHECK_EQ(marked0 - marked1, 0u);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    rl_settings_set("nvn.memory", "auto");
}

/** @brief Records the mark program storing value at device address target, noted as the dispatch paths note it. */
static void mark_dispatch(VkPipelineLayout pl, VkPipeline pipe, uint64_t target, uint32_t value)
{
    mark_push p = { nvn_mirror_written_pages_address(), target, value };
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    VK(vkCmdPushConstants)(g.cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    nvn_vk_barrier(g.cb);
    nvn_vk_mark_store(true);
    nvn_mirror_written_marked();
}

/**
 * @brief In mirror mode, two mirrored pools of 64 host pages: a (its pool object at heap + 0x100) and b; false with
 * no device (the setting put back).
 */
static bool two_mirrors(rl_ctx **c, uint64_t *heap, uint64_t *a, uint64_t *b)
{
    *c = t_boot(NULL);
    if (!T_CHECK_SETUP(rl_settings_set("nvn.memory", "mirror") == RL_SETTING_OK) || !T_FIXTURE(have_device())) {
        rl_settings_set("nvn.memory", "auto");
        return false;
    }
    uint64_t hp = hos.vm.host_page;
    *heap = t_heap(*c, 0x800000);
    *a = (*heap + 0x20000 + hp - 1) / hp * hp;
    *b = *a + 64 * hp + 0x40000;
    return T_CHECK_SETUP(nvn_pool_make(*heap + 0x100, *a, 64 * hp, 0)) &&
           T_CHECK_SETUP(nvn_pool_make(*heap + 0x200, *b, 64 * hp, 0));
}

/** @brief A mirror test's marking pipeline and replay (chain_up). */
typedef struct chain_env {
    rl_ctx *c;
    uint64_t heap, a, b, hp, gpu;
    uint8_t *m;
    VkShaderModule sm;
    VkPipelineLayout pl;
    VkPipeline pipe;
    replay r;
} chain_env;

static bool chain_up(chain_env *e)
{
    memset(e, 0, sizeof *e);
    if (!two_mirrors(&e->c, &e->heap, &e->a, &e->b))
        return false;
    e->hp = hos.vm.host_page;
    e->gpu = nvn_pool_gpu(e->heap + 0x100);
    e->m = t_mem();
    e->r.c = e->c;
    e->r.mem = e->m;
    nvn_vk_land_force(1);
    return T_CHECK_SETUP(mark_pipeline(&e->sm, &e->pl, &e->pipe));
}

static void chain_down(chain_env *e)
{
    nvn_vk_land_hold(0);
    CHECK(nvn_vk_settle());
    nvn_vk_land_force(-1);
    VK(vkDestroyPipeline)(g.dev, e->pipe, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, e->pl, NULL);
    VK(vkDestroyShaderModule)(g.dev, e->sm, NULL);
    rl_settings_set("nvn.memory", "auto");
}

/** @brief A batch with a marking store of value at byte off of a's page pg, ended by a submit (a set's end). */
static bool chain_submit(chain_env *e, uint32_t pg, uint32_t off, uint32_t value)
{
    if (!nvn_mirror_sync(&e->r, false) || !nvn_vk_begin(&e->r))
        return false;
    mark_dispatch(e->pl, e->pipe, e->gpu + pg * e->hp + off, value);
    return nvn_vk_submit(&e->r);
}

/** @brief Waits up to 2 s for cond() to hold. */
static bool within_2s(bool (*cond)(void *), void *arg)
{
    int64_t t0 = rl_clock_ns();
    while (!cond(arg))
        if (rl_clock_ns() - t0 > 2000000000ll)
            return false;
    return true;
}

typedef struct guest_word {
    uint8_t *m;
    uint64_t at;
    uint32_t want;
} guest_word;

static bool guest_is(void *arg)
{
    guest_word *w = arg;
    return __atomic_load_n((uint32_t *)(void *)(w->m + w->at), __ATOMIC_ACQUIRE) == w->want;
}

static bool owes(void *arg)
{
    (void)arg;
    return nvn_mirror_owes_unrecorded();
}

/*
 * A set's end whose batch carries a page bitmap (a marking store) is handed to the landing thread: the submit returns
 * with the bitmap in flight and no sync on the batch met. The thread lands the bitmap; the replay's next set end
 * records the marked page's copy back and hands it on, and the thread lands it: the device's word reaches guest memory
 * with no settle. Positive control: without the thread the submit returns with the word landed.
 */
TEST(nvn_land_a_bitmap_chain_is_handed_off_and_completed_by_the_landing_thread)
{
    chain_env e;
    bool up = T_FIXTURE(chain_up(&e));
    if (!up)
        return;
    uint64_t page = e.a + 37 * e.hp;
    nvn_vk_land_force(0);
    CHECK(chain_submit(&e, 37, 20, 0x5eed));
    CHECK_EQ(rl_ld32(e.m, page + 20), 0x5eedu);
    CHECK_EQ(nvn_vk_finished(), nvn_vk_submitted());
    nvn_vk_land_force(1);
    nvn_vk_land_hold(1);
    uint64_t handed = nvn_vk_land_count(NVN_LANDRULE_RULES);
    CHECK(chain_submit(&e, 37, 20, 0x6eed));
    CHECK_EQ(nvn_vk_land_count(NVN_LANDRULE_RULES), handed + 1);
    CHECK(!nvn_vk_seq_met(nvn_vk_submitted()));
    CHECK_EQ(rl_ld32(e.m, page + 20), 0x5eedu);
    nvn_vk_land_hold(0);
    CHECK(within_2s(owes, NULL));
    CHECK(!nvn_vk_seq_met(nvn_vk_submitted()));
    /* the replay's next set end */
    CHECK(nvn_vk_begin(&e.r) && nvn_vk_submit(&e.r));
    CHECK_EQ(nvn_vk_land_count(NVN_LANDRULE_RULES), handed + 2);
    guest_word gw = { e.m, page + 20, 0x6eed };
    CHECK(within_2s(guest_is, &gw));
    chain_down(&e);
}

/*
 * An event signal behind a bitmap chain is not seen before the chain's marked page lands; a guest sync through the
 * bitmap's batch lands the whole chain, and the signal, before it says done.
 */
TEST(nvn_land_a_signal_behind_a_bitmap_chain_is_seen_only_with_the_marked_page_and_a_sync_lands_it)
{
    chain_env e;
    bool up = T_FIXTURE(chain_up(&e));
    if (!up)
        return;
    uint64_t page = e.a + 37 * e.hp;
    uint32_t *w = (uint32_t *)(void *)(e.m + e.heap + 0x10000);
    *w = 0;
    nvn_vk_land_hold(1);
    CHECK(chain_submit(&e, 37, 20, 0x7eed));
    uint64_t seq = nvn_vk_submitted(), syncs = nvn_vk_land_count(NVN_LANDRULE_SYNC);
    CHECK(nvn_vk_land_defer(w, 9, false));
    CHECK_EQ(*w, 0u);
    CHECK(nvn_vk_finished() < seq);
    /* the settle a guest sync makes: the bitmap batch, its marked page and the signal */
    CHECK(nvn_vk_settle_through(seq));
    CHECK(nvn_vk_land_count(NVN_LANDRULE_SYNC) > syncs);
    CHECK_EQ(rl_ld32(e.m, page + 20), 0x7eedu);
    CHECK_EQ(__atomic_load_n(w, __ATOMIC_ACQUIRE), 9u);
    CHECK(nvn_vk_finished() >= seq);
    chain_down(&e);
}

/* A CPU read of a marked page while the bitmap chain is pending waits for the chain and sees the device's word. */
TEST(nvn_land_a_read_during_a_bitmap_chain_sees_the_marked_page)
{
    chain_env e;
    bool up = T_FIXTURE(chain_up(&e));
    if (!up)
        return;
    uint64_t page = e.a + 37 * e.hp;
    /* the thread lands the bitmap but sends nothing back: the marked page is owed with no readback holding it */
    nvn_vk_land_hold(0);
    CHECK(chain_submit(&e, 37, 20, 0x8eed));
    CHECK(within_2s(owes, NULL));
    CHECK_EQ(rl_ld32(e.m, page + 20), 0u);
    uint64_t reads = nvn_vk_land_count(NVN_LANDRULE_READ);
    /* a read of another page of the mirror is not held by the chain */
    CHECK(nvn_vk_reading_guest(e.a + 50 * e.hp, 4));
    CHECK_EQ(nvn_vk_land_count(NVN_LANDRULE_READ), reads);
    CHECK(nvn_mirror_owes_unrecorded());
    CHECK(nvn_vk_reading_guest(page + 20, 4));
    CHECK_EQ(nvn_vk_land_count(NVN_LANDRULE_READ), reads + 1);
    CHECK_EQ(rl_ld32(e.m, page + 20), 0x8eedu);
    CHECK(!nvn_mirror_owes_unrecorded());
    chain_down(&e);
}

/*
 * An upload of a page the bitmap chain owes (the guest wrote beside the device's word) records the page's copy back
 * ahead of the upload: guest memory and the mirror keep both writes.
 */
TEST(nvn_land_an_upload_of_a_page_the_bitmap_chain_owes_keeps_the_device_bytes)
{
    chain_env e;
    bool up = T_FIXTURE(chain_up(&e));
    if (!up)
        return;
    uint64_t page = e.a + 37 * e.hp;
    /* the guest wrote another page: the owed page's copy back is recorded ahead of the upload, no wait */
    nvn_vk_land_hold(0);
    CHECK(chain_submit(&e, 37, 20, 0x8eed));
    CHECK(within_2s(owes, NULL));
    rl_st32(e.m, e.a + 45 * e.hp, 0x45);
    uint64_t early = nvn_vk_land_count(NVN_LANDRULE_RULES + 2), uploads = nvn_vk_land_count(NVN_LANDRULE_UPLOAD);
    nvn_mirror_take();
    CHECK(nvn_mirror_sync(&e.r, false));
    CHECK_EQ(nvn_vk_land_count(NVN_LANDRULE_RULES + 2), early + 1);
    CHECK_EQ(nvn_vk_land_count(NVN_LANDRULE_UPLOAD), uploads);
    CHECK(!nvn_mirror_owes_unrecorded());
    CHECK(nvn_vk_flush(&e.r));
    CHECK_EQ(rl_ld32(e.m, page + 20), 0x8eedu);
    CHECK_EQ(rl_ld32(e.m, e.a + 45 * e.hp), 0x45u);
    /* the guest wrote the owed page beside the device's word: the chain lands before the page is staged */
    CHECK(chain_submit(&e, 37, 20, 0x9eed));
    CHECK(within_2s(owes, NULL));
    rl_st32(e.m, page + 100, 0xc0);
    nvn_mirror_take();
    CHECK(nvn_mirror_sync(&e.r, false));
    CHECK_EQ(nvn_vk_land_count(NVN_LANDRULE_UPLOAD), uploads + 1);
    CHECK(!nvn_mirror_owes_unrecorded());
    CHECK(nvn_vk_flush(&e.r));
    CHECK_EQ(rl_ld32(e.m, page + 20), 0x9eedu);
    CHECK_EQ(rl_ld32(e.m, page + 100), 0xc0u);
    /* the mirror holds both: a later device write to the page reads both back with its own */
    nvn_vk_land_hold(0);
    CHECK(chain_submit(&e, 37, 24, 0x77));
    CHECK(nvn_vk_settle());
    CHECK_EQ(rl_ld32(e.m, page + 20), 0x9eedu);
    CHECK_EQ(rl_ld32(e.m, page + 24), 0x77u);
    CHECK_EQ(rl_ld32(e.m, page + 100), 0xc0u);
    chain_down(&e);
}

/*
 * The race behind the flaky upload test: the landing thread lands a bitmap's readback while its batch's slot is not
 * waited for yet, a later readback (the marked pages) is recorded and sent, and something then waits for the old slot.
 * That wait must land the old slot's readback only, never the later one, whose batch is still on the GPU (held here
 * on a semaphore): landing it would copy staging the device has not written, and mark it landed for good.
 */
TEST(nvn_land_a_wait_for_a_slot_whose_readback_landed_does_not_land_a_later_readback)
{
    chain_env e;
    bool up = T_FIXTURE(chain_up(&e));
    if (!up)
        return;
    uint64_t page = e.a + 37 * e.hp;
    nvn_vk_land_hold(0);
    CHECK(chain_submit(&e, 37, 20, 0xabcd));
    CHECK(within_2s(owes, NULL));
    /* the marked page's copy back goes ahead of an upload, in a batch held on the GPU */
    rl_st32(e.m, e.a + 45 * e.hp, 0x45);
    nvn_mirror_take();
    CHECK(nvn_mirror_sync(&e.r, false));
    CHECK(!nvn_mirror_owes_unrecorded());
    VkSemaphoreTypeCreateInfo ti = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                     .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &ti };
    VkSemaphore sem = 0;
    CHECK_EQ(VK(vkCreateSemaphore)(g.dev, &si, NULL, &sem), VK_SUCCESS);
    nvn_vk_hold_next_submit(sem, 1);
    CHECK(nvn_vk_submit(&e.r));
    uint64_t later = nvn_mirror_recorded_gen();
    /* a read of another mirror page waits for the bitmap's batch (it may write any mirror) and nothing else */
    CHECK(nvn_vk_reading_guest(e.a + 50 * e.hp, 4));
    CHECK(nvn_mirror_landed_gen() < later);
    CHECK_EQ(rl_ld32(e.m, page + 20), 0u);
    VkSemaphoreSignalInfo sg = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = sem, .value = 1 };
    CHECK_EQ(VK(vkSignalSemaphore)(g.dev, &sg), VK_SUCCESS);
    CHECK(nvn_vk_settle());
    CHECK_EQ(rl_ld32(e.m, page + 20), 0xabcdu);
    CHECK_EQ(rl_ld32(e.m, e.a + 45 * e.hp), 0x45u);
    VK(vkDestroySemaphore)(g.dev, sem, NULL);
    chain_down(&e);
}

/* Many marking batches, each followed by a signal: each signal is seen only with its batch's marked word landed. */
TEST(nvn_land_many_bitmap_chains_each_signal_is_seen_only_with_its_marked_word)
{
    chain_env e;
    bool up = T_FIXTURE(chain_up(&e));
    if (!up)
        return;
    uint64_t page = e.a + 37 * e.hp;
    uint32_t *w = (uint32_t *)(void *)(e.m + e.heap + 0x10000);
    *w = 0;
    uint64_t handed = nvn_vk_land_count(NVN_LANDRULE_RULES), queued = nvn_vk_land_count(NVN_LANDRULE_RULES + 1);
    uint32_t bad = 0;
    for (uint32_t it = 1; it <= 150 && !bad; it++) {
        if (!T_CHECK_SETUP(chain_submit(&e, 37 + it % 3, 4 * (it % 16), 0x10000 + it))) {
            bad = it;
            break;
        }
        if (!nvn_vk_land_defer(w, it, false))
            __atomic_store_n(w, it, __ATOMIC_RELEASE);
        /* the signal is never seen before the marked word; the replay's next set end, once the bitmap landed,
         * sends the word back and the landing thread lands both */
        int64_t t0 = rl_clock_ns();
        bool sent = false;
        while (__atomic_load_n(w, __ATOMIC_ACQUIRE) != it && rl_clock_ns() - t0 < 2000000000ll) {
            if (!sent && nvn_mirror_owes_unrecorded()) {
                sent = nvn_vk_begin(&e.r) && nvn_vk_submit(&e.r);
                if (!sent)
                    bad = it;
            }
        }
        if (__atomic_load_n(w, __ATOMIC_ACQUIRE) != it ||
            rl_ld32(e.m, e.a + (37 + it % 3) * e.hp + 4 * (it % 16)) != 0x10000 + it)
            bad = it;
    }
    CHECK_EQ(bad, 0u);
    CHECK(nvn_vk_land_count(NVN_LANDRULE_RULES) >= handed + 100);
    CHECK(nvn_vk_land_count(NVN_LANDRULE_RULES + 1) > queued);
    (void)page;
    chain_down(&e);
}

/*
 * A marking store's batch may write any mirror until its written-page bitmap is back: every store through a built
 * address has a buffer device address path that reaches every mirror, so a read of another mirror (b) waits for the
 * batch. It waits for that batch only: the readback of the page the batch marked in a runs on as its own batch, whose
 * write set is that page. A read of another page of a, or of b, does not wait for it and lands nothing; a read of the
 * marked page waits for it and gets the device's bytes.
 */
TEST(nvn_a_read_after_a_marking_store_waits_for_its_bitmap_then_only_for_the_pages_it_marked)
{
    rl_ctx *c;
    uint64_t heap, a, b;
    bool up = T_FIXTURE(two_mirrors(&c, &heap, &a, &b));
    if (!up)
        return;
    uint64_t hp = hos.vm.host_page, gpu = nvn_pool_gpu(heap + 0x100), word = a + 37 * hp + 20;
    uint8_t *m = t_mem();
    CHECK(nvn_mirror_guest(a, 64 * hp) && nvn_mirror_guest(b, 64 * hp));
    CHECK(nvn_vk_marks_cover_stores());
    rl_st32(m, word, 1);
    rl_st32(m, a + 5 * hp, 0xa5);
    rl_st32(m, b + 0x40, 0xb0b);
    VkShaderModule sm = 0;
    VkPipelineLayout pl = 0;
    VkPipeline pipe = 0;
    CHECK(mark_pipeline(&sm, &pl, &pipe));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    uint64_t w0, s0, w1, s1;
    nvn_vk_mark_reads(&w0, &s0);
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    mark_dispatch(pl, pipe, gpu + 37 * hp + 20, 0x5eed);
    /* before the bitmap: every mirror, b too, may be written; memory outside the mirrors may not */
    CHECK(nvn_vk_unsettled(b + 0x40, 4));
    CHECK(nvn_vk_unsettled(a + 5 * hp, 4));
    CHECK(!nvn_vk_unsettled(b + 64 * hp + 0x40000, 4));
    uint64_t sub = nvn_vk_submitted();
    CHECK(nvn_vk_reading_guest(b + 0x40, 4));
    /* the read waited for the marking batch, and the readback of its page runs on unwaited */
    CHECK(!nvn_vk_recording());
    CHECK_EQ(nvn_vk_submitted(), sub + 2);
    CHECK_EQ(nvn_vk_finished(), sub + 1);
    CHECK_EQ(rl_ld32(m, b + 0x40), 0xb0bu);
    nvn_vk_mark_reads(&w1, &s1);
    CHECK_EQ(w1 - w0, 1u);
    CHECK_EQ(s1 - s0, 1u);
    /* with the bitmap back, the readback's write set is the marked page alone */
    CHECK(!nvn_vk_unsettled(b + 0x40, 4));
    CHECK(!nvn_vk_unsettled(a + 5 * hp, 4));
    CHECK(!nvn_vk_unsettled(a + 38 * hp, 4));
    CHECK(nvn_vk_unsettled(word, 4));
    /* an unmarked page of a: no wait, nothing lands */
    CHECK(nvn_vk_reading_guest(a + 5 * hp, 4));
    CHECK_EQ(nvn_vk_finished(), sub + 1);
    CHECK_EQ(rl_ld32(m, a + 5 * hp), 0xa5u);
    nvn_vk_mark_reads(&w0, &s0);
    CHECK_EQ(w0 - w1, 0u);
    CHECK_EQ(s0 - s1, 1u);
    /* the marked page: the read waits for its readback and gets the device's bytes */
    CHECK(nvn_vk_reading_guest(word - 4, 8));
    CHECK_EQ(nvn_vk_finished(), nvn_vk_submitted());
    CHECK(!nvn_mirror_readback_pending());
    CHECK_EQ(rl_ld32(m, word), 0x5eedu);
    CHECK_EQ(rl_ld32(m, word - 4), 0u);
    /* a read of the marked page while the batch records lands its readback before it returns */
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    mark_dispatch(pl, pipe, gpu + 40 * hp + 8, 0x40);
    sub = nvn_vk_submitted();
    CHECK(nvn_vk_reading_guest(a + 40 * hp, 0x100));
    CHECK_EQ(nvn_vk_finished(), nvn_vk_submitted());
    CHECK(nvn_vk_submitted() > sub);
    CHECK_EQ(rl_ld32(m, a + 40 * hp + 8), 0x40u);
    nvn_vk_mark_reads(&w1, &s1);
    CHECK_EQ(w1 - w0, 1u);
    CHECK_EQ(s1 - s0, 0u);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    rl_settings_set("nvn.memory", "auto");
}

/*
 * A mirror readback a CPU read let run on lands before anything could lose it: before an upload (an upload of a page
 * the device wrote would put the guest's older bytes over the device's in the mirror), and before a submit returns to
 * the guest. A CPU write made meanwhile to the same page is kept beside the device's bytes, in guest memory and in
 * the mirror.
 */
TEST(nvn_a_mirror_readback_left_running_lands_before_an_upload_and_before_a_submit_returns)
{
    rl_ctx *c;
    uint64_t heap, a, b;
    bool up = T_FIXTURE(two_mirrors(&c, &heap, &a, &b));
    if (!up)
        return;
    /* the path without the landing thread (RELIFT_NVN_LAND_THREAD=0), where the submit itself lands */
    nvn_vk_land_force(0);
    uint64_t hp = hos.vm.host_page, gpu = nvn_pool_gpu(heap + 0x100), page = a + 37 * hp;
    uint8_t *m = t_mem();
    VkShaderModule sm = 0;
    VkPipelineLayout pl = 0;
    VkPipeline pipe = 0;
    CHECK(mark_pipeline(&sm, &pl, &pipe));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    uint64_t w0, s0, w1, s1;
    nvn_vk_mark_reads(&w0, &s0);
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    mark_dispatch(pl, pipe, gpu + 37 * hp + 20, 0x5eed);
    CHECK(nvn_vk_reading_guest(b, 4));
    CHECK(nvn_vk_finished() < nvn_vk_submitted());
    /* a CPU write to the page in flight, then an upload: the readback lands first, keeping both writes */
    rl_st32(m, page + 100, 0xc0);
    CHECK(nvn_mirror_sync(&r, false));
    CHECK_EQ(nvn_vk_finished(), nvn_vk_submitted());
    CHECK_EQ(rl_ld32(m, page + 20), 0x5eedu);
    CHECK_EQ(rl_ld32(m, page + 100), 0xc0u);
    /* the mirror holds both too: a later device write to the page reads both back with its own */
    CHECK(nvn_vk_begin(&r));
    mark_dispatch(pl, pipe, gpu + 37 * hp + 24, 0x77);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(rl_ld32(m, page + 20), 0x5eedu);
    CHECK_EQ(rl_ld32(m, page + 24), 0x77u);
    CHECK_EQ(rl_ld32(m, page + 100), 0xc0u);
    /* a submit returns with the readback in flight landed */
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    mark_dispatch(pl, pipe, gpu + 38 * hp + 4, 0x38);
    CHECK(nvn_vk_reading_guest(b, 4));
    uint64_t rb = nvn_vk_submitted();
    CHECK(nvn_vk_finished() < rb);
    CHECK(nvn_vk_begin(&r));
    CHECK(nvn_vk_submit(&r));
    CHECK(nvn_vk_finished() >= rb);
    CHECK_EQ(rl_ld32(m, a + 38 * hp + 4), 0x38u);
    nvn_vk_mark_reads(&w1, &s1);
    CHECK_EQ(w1 - w0, 2u);
    CHECK_EQ(s1 - s0, 2u);
    /* with the landing thread the submit returns at once, and the settle the guest's sync makes lands it */
    nvn_vk_land_force(1);
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    mark_dispatch(pl, pipe, gpu + 38 * hp + 8, 0x39);
    CHECK(nvn_vk_reading_guest(b, 4));
    rb = nvn_vk_submitted();
    CHECK(nvn_vk_begin(&r));
    CHECK(nvn_vk_submit(&r));
    CHECK(nvn_vk_settle());
    CHECK(nvn_vk_finished() >= rb);
    CHECK_EQ(rl_ld32(m, a + 38 * hp + 8), 0x39u);
    nvn_vk_land_force(-1);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    rl_settings_set("nvn.memory", "auto");
}

/*
 * Where an import lives (nvn.memory import, or RELIFT_NVN_MIRROR_POOLS mirroring some pools and importing the rest),
 * a store through a built address can reach memory the device writes in place, which no page mark brings back: a
 * marking program's batch still may write anywhere.
 */
TEST(nvn_a_marking_store_beside_an_imported_pool_still_writes_anywhere)
{
    rl_ctx *c;
    uint64_t heap;
    bool up = T_FIXTURE(mixed_up(&c, &heap));
    if (!up)
        return;
    if (!T_NEED_FEATURE("guest memory import", nvn_vk_can_import())) {
        return;
    }
    uint64_t hp = hos.vm.host_page;
    uint64_t a = (heap + 0x20000 + 0xffff) & ~0xffffull, b = a + 0x40000, size = 16 * hp, other = b + 0x40000;
    uint8_t *m = t_mem();
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    uint64_t all0, marked0, all1, marked1;
    /* imports only */
    CHECK_EQ(rl_settings_set("nvn.memory", "import"), RL_SETTING_OK);
    CHECK(nvn_pool_make(heap + 0x200, b, size, 0));
    void *buf;
    uint64_t off;
    CHECK(nvn_guest_buffer(b + 0x40, 4, &buf, &off));
    CHECK(!nvn_mirror_buffer(buf));
    CHECK(!nvn_vk_marks_cover_stores());
    nvn_vk_store_batches(&all0, &marked0);
    CHECK(nvn_vk_begin(&r));
    nvn_vk_mark_store(true);
    CHECK(nvn_vk_unsettled(other, 0x100));
    CHECK(nvn_vk_flush(&r));
    nvn_vk_store_batches(&all1, &marked1);
    CHECK_EQ(all1 - all0, 1u);
    CHECK_EQ(marked1 - marked0, 0u);
    /* some pools mirrored, the rest imported */
    rl_settings_set("nvn.memory", "auto");
    char list[64];
    snprintf(list, sizeof list, "0x%llx:0x%llx", (unsigned long long)a, (unsigned long long)size);
    nvn_mirror_pools_force(list);
    CHECK(nvn_pool_make(heap + 0x100, a, size, 0));
    CHECK(nvn_mirror_guest(a, size));
    CHECK(!nvn_mirror_guest(b, size));
    CHECK(!nvn_vk_marks_cover_stores());
    CHECK(nvn_mirror_sync(&r, false) && nvn_vk_begin(&r));
    nvn_vk_mark_store(true);
    CHECK(nvn_vk_unsettled(other, 0x100));
    CHECK(nvn_vk_flush(&r));
    nvn_vk_store_batches(&all0, &marked0);
    CHECK_EQ(all0 - all1, 1u);
    CHECK_EQ(marked0 - marked1, 0u);
    nvn_mirror_pools_force(NULL);
}

/*
 * A mirror readback lands only mirror pages: behind a batch that may write anywhere and deferred its readback, a read
 * of an imported pool's bytes waits through that batch alone, and a read of a mirror page still lands the readback.
 */
TEST(nvn_a_read_beside_the_mirrors_waits_past_a_deferred_readback_for_its_writer_only)
{
    rl_ctx *c;
    uint64_t heap;
    bool up = T_FIXTURE(mixed_up(&c, &heap));
    if (!up)
        return;
    if (!T_NEED_FEATURE("guest memory import", nvn_vk_can_import())) {
        return;
    }
    uint64_t hp = hos.vm.host_page;
    uint64_t a = (heap + 0x20000 + 0xffff) & ~0xffffull, b = a + 0x40000, size = 16 * hp;
    char list[64];
    snprintf(list, sizeof list, "0x%llx:0x%llx", (unsigned long long)a, (unsigned long long)size);
    nvn_mirror_pools_force(list);
    CHECK(nvn_pool_make(heap + 0x100, a, size, 0));
    CHECK(nvn_pool_make(heap + 0x200, b, size, 0));
    CHECK(nvn_mirror_guest(a, size));
    CHECK(!nvn_mirror_guest(b, size));
    CHECK_EQ(nvn_vk_read_past_readback_check(a + 0x40, b + 0x40), 0);
    nvn_mirror_pools_force(NULL);
}

/** @brief A guest CPU store of v at guest a, with its write mark as lifted code sets one. */
static void guest_st32(uint8_t *m, uint64_t a, uint32_t v)
{
    rl_st32(m, a, v);
    rl_dirty_mark(a, 4);
}

TEST(nvn_pool_use_counts_gpu_bindings_and_cpu_pages_by_pool_and_picks_the_auto_list)
{
    rl_ctx *c;
    uint64_t heap;
    bool up = T_FIXTURE(mixed_up(&c, &heap));
    if (!up)
        return;
    uint64_t hp = hos.vm.host_page;
    uint64_t a = (heap + 0x20000 + 0xffff) & ~0xffffull, b = a + 0x200000, size = 64 * hp;
    char list[64];
    snprintf(list, sizeof list, "0x%llx:0x%llx", (unsigned long long)a, (unsigned long long)size);
    nvn_mirror_pools_force(list);
    nvn_pool_use_force(1);
    nvn_track_page_force(1);
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(heap + 0x100, a, size, 0));
    CHECK(nvn_pool_make(heap + 0x200, b, size, 0));
    uint64_t ga = nvn_pool_gpu(heap + 0x100), gb = nvn_pool_gpu(heap + 0x200);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    /* Arm both pools: the mirror at its sync, the import at a present. */
    CHECK(nvn_mirror_sync(&r, true) && nvn_vk_flush(&r));
    nvn_pool_use_present();
    /* The GPU work of one present: three reads of the import, one read and one write binding of the mirror. */
    for (int i = 0; i < 3; i++)
        nvn_pool_use_read(gb + 0x100, 0x200);
    nvn_pool_use_read(ga, 0x40);
    nvn_pool_use_write(ga);
    nvn_pool_use_wide(true, false);
    /* The CPU writes three pages of the import and one of the mirror, then one import page again after the present. */
    guest_st32(m, b + 1 * hp, 1);
    guest_st32(m, b + 20 * hp, 2);
    guest_st32(m, b + 40 * hp + 8, 3);
    guest_st32(m, a + 5 * hp, 4);
    nvn_pool_use_present();
    guest_st32(m, b + 20 * hp + 4, 5);
    nvn_pool_use u[64];
    uint32_t n = nvn_pool_use_get(u, 64);
    const nvn_pool_use *ua = NULL, *ub = NULL;
    for (uint32_t i = 0; i < n && i < 64; i++) {
        ua = u[i].guest == a ? &u[i] : ua;
        ub = u[i].guest == b ? &u[i] : ub;
    }
    CHECK(ua && ub);
    CHECK_EQ(ua->size, size);
    CHECK(!strcmp(ua->backend, "mirror"));
    CHECK_EQ(ub->reads, 3u);
    CHECK_EQ(ub->read_bytes, 0x600u);
    CHECK_EQ(ub->writes, 0u);
    CHECK_EQ(ub->faults, 4u);
    CHECK_EQ(ub->pages, 4u);
    CHECK_EQ(ua->reads, 1u);
    CHECK_EQ(ua->writes, 1u);
    CHECK_EQ(ua->faults, 1u);
    CHECK_EQ(ua->pages, 1u);
    uint64_t table, anywhere;
    nvn_pool_use_wide_get(&table, &anywhere);
    CHECK_EQ(table, 1u);
    CHECK_EQ(anywhere, 0u);
    /* Read by the GPU, two presents, 4 pages written: at most 16 a present, so both are picked. */
    CHECK_EQ(ub->t_presents, 2u);
    CHECK(nvn_pool_use_auto(ub));
    nvn_pool_use quiet = *ub;
    quiet.t_reads = 0;
    CHECK(!nvn_pool_use_auto(&quiet));
    quiet = *ub;
    quiet.t_pages = 33;
    CHECK(!nvn_pool_use_auto(&quiet));
    /* The counts start again after a take. */
    n = nvn_pool_use_get(u, 64);
    for (uint32_t i = 0; i < n && i < 64; i++)
        if (u[i].guest == b)
            CHECK_EQ(u[i].reads + u[i].faults + u[i].pages, 0u);
    /* The report writes the auto list, and RELIFT_NVN_MIRROR_POOLS=auto reads it. */
    const char *tmp = getenv("TMPDIR");
    char path[512];
    snprintf(path, sizeof path, "%s/relift-pool-use-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd >= 0)
        close(fd);
    setenv("RELIFT_NVN_POOL_USE_FILE", path, 1);
    nvn_pool_use_report(1.0);
    nvn_mirror_pools_force("auto");
    CHECK(nvn_mirror_pools_selects(b + hp, 4));
    CHECK(nvn_mirror_pools_selects(a, 4));
    CHECK(!nvn_mirror_pools_selects(b + size, 4));
    unlink(path);
    unsetenv("RELIFT_NVN_POOL_USE_FILE");
    nvn_track_page_force(-1);
    nvn_pool_use_force(0);
    nvn_mirror_pools_force(NULL);
}

static double ms_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

/** @brief The time one present's refresh of every synced registered texture takes, over frames presents after one more. */
static double refresh_ms(replay *r, int frames)
{
    g.presents++;
    if (nvn_texset_sync_registered(r) != RL_OK)
        return 1e9;
    double t0 = ms_now();
    for (int f = 0; f < frames; f++) {
        g.presents++;
        if (nvn_texset_sync_registered(r) != RL_OK)
            return 1e9;
    }
    return (ms_now() - t0) / frames;
}

/**
 * @brief A program that reads texture handles out of memory names pool ids the host cannot rewrite, so every id of a
 * texture pool of 33068 descriptors (a size games use) must have a slot of its own, including ids past 16384.
 */
TEST(nvn_every_id_of_a_large_texture_pool_keeps_its_own_slot)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    enum { POOL = 33068, SPAN = 0x200 };
    uint64_t heap = t_heap(c, 0x1000000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, 4 * SPAN + hp, 0));
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    r.st = &st;
    CHECK(nvn_texset());
    CHECK(nvn_texset_pinned() >= POOL);
    static const uint32_t ids[] = { 16383, 16384, 16465, POOL - 1 };
    for (uint32_t i = 0; i < 4; i++) {
        nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1,
                           .flags = 1u << 4, .stride = 64, .swizzle = { 2, 3, 4, 5 }, .pool = pool,
                           .offset = (uint64_t)i * SPAN };
        CHECK(nvn_tex_layout(&d));
        uint64_t tex = heap + 0x800000 + 0x100 * (uint64_t)i;
        CHECK(nvn_texture_record(tex, &d, NULL));
        c->x[1] = ids[i];
        c->x[2] = tex;
        c->x[3] = 0;
        nvnh_nvnTexturePoolRegisterTexture(c, m);
    }
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(nvn_vk_flush(&r));
}

/**
 * @brief The child of nvn_an_image_past_the_old_array_size_keeps_its_own_slot: the private shader table passed in
 * RL_IMAGE_CHILD says the programs use one storage image array, so the set gives the device's whole storage
 * image budget to it, and an image registered at id 33067 of a pool of 33068 keeps its id as its slot. Without
 * $RL_IMAGE_CHILD it is a test that passes.
 */
TEST(nvn_image_past_the_old_array_size_child)
{
    const char *fixture = getenv("RL_IMAGE_CHILD");
    if (!T_PREREQUISITE("RL_IMAGE_CHILD is set", fixture != NULL))
        return;
    /* Install the parent's input fixture after startup has scrubbed runtime overrides. */
    const char *tmp = t_tmpdir();
    size_t n = strlen(tmp);
    CHECK(!strncmp(fixture, tmp, n) && fixture[n] == '/');
    CHECK_EQ(setenv("RELIFT_NVN_TABLES", fixture, 1), 0);
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    enum { POOL = 33068, ARRAYS = 54 };
    CHECK(nvn_texset());
    VkPhysicalDeviceVulkan12Properties p12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
    VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12 };
    VK(vkGetPhysicalDeviceProperties2)(g.phys, &p2);
    uint32_t budget = p12.maxPerStageDescriptorUpdateAfterBindStorageImages;
    if (p12.maxDescriptorSetUpdateAfterBindStorageImages < budget)
        budget = p12.maxDescriptorSetUpdateAfterBindStorageImages;
    CHECK(nvn_texset_declares_image(32 + 8 * 5 + 3));
    CHECK(!nvn_texset_declares_image(32));
    if (!T_NEED_FEATURE("update-after-bind storage image capacity", budget >= POOL))
        return;
    CHECK(nvn_texset_pinned() >= POOL);
    CHECK(budget / ARRAYS < POOL);
    CHECK(nvn_texset_images() >= POOL);
    uint64_t heap = t_heap(c, 0x1000000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, 0x1000 + hp, 0));
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    r.st = &st;
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 64, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0 };
    CHECK(nvn_tex_layout(&d));
    uint64_t tex = heap + 0x800000;
    CHECK(nvn_texture_record(tex, &d, NULL));
    c->x[1] = POOL - 1;
    c->x[2] = tex;
    c->x[3] = 0;
    nvnh_nvnTexturePoolRegisterImage(c, m);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(nvn_vk_flush(&r));
}

/**
 * @brief A formatted surface access of an RGB9E5 image (NVN format 64) moves its 32-bit texels unchanged through the
 * image's raw view on every host, as the console does (it has no shared-exponent surface encoder, so programs pack
 * the format themselves): its kind constant says so whether or not the host stores E5B9G9R9, and the store is never
 * dropped.
 */
TEST(nvn_an_rgb9e5_image_moves_raw_texels)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    CHECK(nvn_texset());
    uint64_t heap = t_heap(c, 0x1000000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, 0x1000 + hp, 0));
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    r.st = &st;
    nvn_tex_desc d = { .target = 1, .format = 64, .width = 8, .height = 8, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0 };
    CHECK(nvn_tex_layout(&d));
    uint64_t tex = heap + 0x800000;
    CHECK(nvn_texture_record(tex, &d, NULL));
    c->x[1] = 7;
    c->x[2] = tex;
    c->x[3] = 0;
    nvnh_nvnTexturePoolRegisterImage(c, m);
    uint32_t slot = 0, kind = 9, dim = 0;
    CHECK_EQ(nvn_texset_image(&r, 7, &slot, &kind, &dim), RL_OK);
    CHECK_EQ(kind, 0);
    CHECK_EQ(nvn_texset_surface_kind(slot, kind), NVN_SURFACE_KIND_RGB9E5);
    CHECK(nvn_vk_flush(&r));
}

static const uint32_t depth_add_spv[] = {
    0x07230203, 0x00010500, 0x000d000b, 0x0000002e, 0x00000000, 0x00020011, 0x00000001, 0x00020011,
    0x000014b5, 0x00020011, 0x000014b6, 0x00020011, 0x000014bd, 0x0006000b, 0x00000001, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000005,
    0x00000004, 0x6e69616d, 0x00000000, 0x0000000d, 0x00000018, 0x00060010, 0x00000004, 0x00000011,
    0x00000004, 0x00000004, 0x00000001, 0x00030003, 0x00000002, 0x000001c2, 0x00080004, 0x455f4c47,
    0x6e5f5458, 0x6e756e6f, 0x726f6669, 0x75715f6d, 0x66696c61, 0x00726569, 0x000a0004, 0x475f4c47,
    0x4c474f4f, 0x70635f45, 0x74735f70, 0x5f656c79, 0x656e696c, 0x7269645f, 0x69746365, 0x00006576,
    0x00080004, 0x475f4c47, 0x4c474f4f, 0x6e695f45, 0x64756c63, 0x69645f65, 0x74636572, 0x00657669,
    0x00040005, 0x00000004, 0x6e69616d, 0x00000000, 0x00030005, 0x00000009, 0x00000070, 0x00080005,
    0x0000000d, 0x475f6c67, 0x61626f6c, 0x766e496c, 0x7461636f, 0x496e6f69, 0x00000044, 0x00030005,
    0x00000014, 0x00000076, 0x00040005, 0x00000018, 0x73676d69, 0x00000000, 0x00040005, 0x00000019,
    0x544f4c53, 0x00000000, 0x00040047, 0x0000000d, 0x0000000b, 0x0000001c, 0x00040047, 0x00000018,
    0x00000021, 0x00000023, 0x00040047, 0x00000018, 0x00000022, 0x00000000, 0x00040047, 0x00000019,
    0x00000001, 0x00000000, 0x00030047, 0x0000001a, 0x000014b4, 0x00030047, 0x0000001c, 0x000014b4,
    0x00030047, 0x0000001d, 0x000014b4, 0x00030047, 0x00000023, 0x000014b4, 0x00030047, 0x00000024,
    0x000014b4, 0x00030047, 0x00000025, 0x000014b4, 0x00040047, 0x0000002d, 0x0000000b, 0x00000019,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020,
    0x00000001, 0x00040017, 0x00000007, 0x00000006, 0x00000002, 0x00040020, 0x00000008, 0x00000007,
    0x00000007, 0x00040015, 0x0000000a, 0x00000020, 0x00000000, 0x00040017, 0x0000000b, 0x0000000a,
    0x00000003, 0x00040020, 0x0000000c, 0x00000001, 0x0000000b, 0x0004003b, 0x0000000c, 0x0000000d,
    0x00000001, 0x00040017, 0x0000000e, 0x0000000a, 0x00000002, 0x00030016, 0x00000012, 0x00000020,
    0x00040020, 0x00000013, 0x00000007, 0x00000012, 0x00090019, 0x00000015, 0x00000012, 0x00000001,
    0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000003, 0x0003001d, 0x00000016, 0x00000015,
    0x00040020, 0x00000017, 0x00000000, 0x00000016, 0x0004003b, 0x00000017, 0x00000018, 0x00000000,
    0x00040032, 0x00000006, 0x00000019, 0x00000000, 0x00040020, 0x0000001b, 0x00000000, 0x00000015,
    0x00040017, 0x0000001f, 0x00000012, 0x00000004, 0x0004002b, 0x0000000a, 0x00000021, 0x00000000,
    0x0004002b, 0x00000012, 0x00000028, 0x3f000000, 0x0004002b, 0x0000000a, 0x0000002b, 0x00000004,
    0x0004002b, 0x0000000a, 0x0000002c, 0x00000001, 0x0006002c, 0x0000000b, 0x0000002d, 0x0000002b,
    0x0000002b, 0x0000002c, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x0004003b, 0x00000008, 0x00000009, 0x00000007, 0x0004003b, 0x00000013, 0x00000014,
    0x00000007, 0x0004003d, 0x0000000b, 0x0000000f, 0x0000000d, 0x0007004f, 0x0000000e, 0x00000010,
    0x0000000f, 0x0000000f, 0x00000000, 0x00000001, 0x0004007c, 0x00000007, 0x00000011, 0x00000010,
    0x0003003e, 0x00000009, 0x00000011, 0x00040053, 0x00000006, 0x0000001a, 0x00000019, 0x00050041,
    0x0000001b, 0x0000001c, 0x00000018, 0x0000001a, 0x0004003d, 0x00000015, 0x0000001d, 0x0000001c,
    0x0004003d, 0x00000007, 0x0000001e, 0x00000009, 0x00050062, 0x0000001f, 0x00000020, 0x0000001d,
    0x0000001e, 0x00050051, 0x00000012, 0x00000022, 0x00000020, 0x00000000, 0x0003003e, 0x00000014,
    0x00000022, 0x00040053, 0x00000006, 0x00000023, 0x00000019, 0x00050041, 0x0000001b, 0x00000024,
    0x00000018, 0x00000023, 0x0004003d, 0x00000015, 0x00000025, 0x00000024, 0x0004003d, 0x00000007,
    0x00000026, 0x00000009, 0x0004003d, 0x00000012, 0x00000027, 0x00000014, 0x00050081, 0x00000012,
    0x00000029, 0x00000027, 0x00000028, 0x00070050, 0x0000001f, 0x0000002a, 0x00000029, 0x00000029,
    0x00000029, 0x00000029, 0x00040063, 0x00000025, 0x00000026, 0x0000002a, 0x000100fd, 0x00010038
};

static vimg *depth_image(rl_ctx *c, replay *r, nvn_gfx *st, uint8_t *m, uint64_t heap, uint64_t at, uint64_t *size)
{
    uint64_t pool = heap + 0x100;
    if (!nvn_pool_make(pool, at, 0x1000 + hos.vm.host_page, 0))
        return NULL;
    memset(st, 0, sizeof *st);
    memset(r, 0, sizeof *r);
    r->c = c;
    r->mem = m;
    r->st = st;
    nvn_tex_desc d = { .target = 1, .format = 52, .width = 4, .height = 4, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0 };
    if (!nvn_tex_layout(&d))
        return NULL;
    uint64_t tex = heap + 0x800000;
    if (!nvn_texture_record(tex, &d, NULL))
        return NULL;
    for (uint32_t y = 0; y < 4; y++)
        for (uint32_t x = 0; x < 4; x++) {
            float f = (float)(x + 4 * y) / 32.0f;
            memcpy(m + at + y * 32 + x * 4, &f, 4);
        }
    c->x[1] = 7;
    c->x[2] = tex;
    c->x[3] = 0;
    nvnh_nvnTexturePoolRegisterImage(c, m);
    *size = d.size;
    return nvn_vk_image(r, tex);
}

static bool depth_storage_supported(void)
{
    VkFormatProperties fp;
    VK(vkGetPhysicalDeviceFormatProperties)(g.phys, VK_FORMAT_R32_SFLOAT, &fp);
    return (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
}

static PFN_vkGetPhysicalDeviceFormatProperties saved_depth_storage_props;

static void no_depth_storage_props(VkPhysicalDevice phys, VkFormat format, VkFormatProperties *out)
{
    saved_depth_storage_props(phys, format, out);
    if (format == VK_FORMAT_R32_SFLOAT)
        out->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
}

TEST(nvn_depth32f_storage_binding_refuses_a_host_without_r32_float_storage)
{
    rl_ctx *c = t_boot(NULL);
    bool up = have_device();
    CHECK(up || !getenv("RELIFT_VK_REQUIRE"));
    if (!up)
        return;
    CHECK(nvn_texset());
    uint64_t heap = t_heap(c, 0x1000000), hp = hos.vm.host_page, size;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp;
    nvn_gfx st;
    replay r;
    vimg *v = depth_image(c, &r, &st, t_mem(), heap, at, &size);
    CHECK(v);
    CHECK(!v->written);
    uint32_t slot = 0, kind = 9, dim = 0;
    saved_depth_storage_props = (PFN_vkGetPhysicalDeviceFormatProperties)g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties];
    g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties] = (PFN_vkVoidFunction)no_depth_storage_props;
    int rc = nvn_texset_image(&r, 7, &slot, &kind, &dim);
    g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties] = (PFN_vkVoidFunction)saved_depth_storage_props;
    CHECK_EQ(rc, RL_PENDING);
    CHECK(!v->written);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_a_depth32f_texture_registered_as_an_image_binds_as_a_storage_image)
{
    rl_ctx *c = t_boot(NULL);
    if (!have_device() || !T_NEED_FEATURE("R32_SFLOAT storage image", depth_storage_supported()))
        return;
    CHECK(nvn_texset());
    uint64_t heap = t_heap(c, 0x1000000), hp = hos.vm.host_page, size;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp;
    nvn_gfx st;
    replay r;
    CHECK(depth_image(c, &r, &st, t_mem(), heap, at, &size) != NULL);
    uint32_t slot = 0, kind = 9, dim = 0;
    CHECK_EQ(nvn_texset_image(&r, 7, &slot, &kind, &dim), RL_OK);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_a_program_storing_to_a_depth32f_image_changes_the_depth_texels)
{
    rl_ctx *c = t_boot(NULL);
    if (!have_device() || !T_NEED_FEATURE("R32_SFLOAT storage image", depth_storage_supported()))
        return;
    VkDescriptorSetLayout tl = nvn_texset_layout();
    VkDescriptorSet ts = nvn_texset();
    CHECK(tl && ts);
    uint64_t heap = t_heap(c, 0x1000000), hp = hos.vm.host_page, size;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp;
    uint8_t *m = t_mem();
    nvn_gfx st;
    replay r;
    vimg *v = depth_image(c, &r, &st, m, heap, at, &size);
    CHECK(v != NULL);
    staging in;
    CHECK(nvn_vk_staging_new(&in, 64));
    for (uint32_t i = 0; i < 16; i++) {
        float f = (float)((i % 4) + 4 * (i / 4)) / 32.0f;
        memcpy((uint8_t *)in.map + 4 * i, &f, 4);
    }
    CHECK(nvn_vk_begin(&r));
    nvn_vk_barrier(g.cb);
    VkBufferImageCopy fill = { .bufferRowLength = 4,
                               .bufferImageHeight = 4,
                               .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 },
                               .imageExtent = { 4, 4, 1 } };
    VK(vkCmdCopyBufferToImage)(g.cb, in.buf, v->image, VK_IMAGE_LAYOUT_GENERAL, 1, &fill);
    nvn_vk_barrier(g.cb);
    uint32_t slot = 0, kind = 9, dim = 0;
    CHECK_EQ(nvn_texset_image(&r, 7, &slot, &kind, &dim), RL_OK);
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                       .setLayoutCount = 1,
                                       .pSetLayouts = &tl };
    VkPipelineLayout pl;
    CHECK_EQ(VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &pl), VK_SUCCESS);
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof depth_add_spv,
                                     .pCode = depth_add_spv };
    VkShaderModule sm;
    CHECK_EQ(VK(vkCreateShaderModule)(g.dev, &smi, NULL, &sm), VK_SUCCESS);
    VkSpecializationMapEntry me = { 0, 0, 4 };
    VkSpecializationInfo si = { 1, &me, 4, &slot };
    VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                   .module = sm,
                                                   .pName = "main",
                                                   .pSpecializationInfo = &si },
                                        .layout = pl };
    VkPipeline pipe;
    CHECK_EQ(VK(vkCreateComputePipelines)(g.dev, NULL, 1, &cpi, NULL, &pipe), VK_SUCCESS);
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    VK(vkCmdBindDescriptorSets)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ts, 0, NULL);
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    nvn_vk_dispatched();
    nvn_texset_uses_recorded();
    CHECK_EQ(nvn_untile_depth_commit(&r, RL_OK), RL_OK);
    staging out;
    CHECK(nvn_vk_readback_new(&out, 64));
    nvn_vk_barrier(g.cb);
    VkBufferImageCopy bic = { .bufferRowLength = 4,
                              .bufferImageHeight = 4,
                              .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 },
                              .imageExtent = { 4, 4, 1 } };
    VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &bic);
    nvn_vk_barrier(g.cb);
    CHECK(nvn_vk_flush(&r));
    (void)size;
    for (uint32_t i = 0; i < 16; i++) {
        float want = (float)((i % 4) + 4 * (i / 4)) / 32.0f + 0.5f, got;
        memcpy(&got, (uint8_t *)out.map + 4 * i, 4);
        CHECK(got == want);
    }
    nvn_vk_staging_free(&out);
    nvn_vk_staging_free(&in);
    VK(vkDeviceWaitIdle)(g.dev);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
}

static vimg *depth_storage_fixture(replay *r, uint32_t format, uint32_t handle)
{
    uint64_t heap = t_heap(r->c, 0x200000);
    if (!heap)
        return NULL;
    uint64_t guest = (heap + 0x20000 + hos.vm.host_page - 1) & ~(hos.vm.host_page - 1ull);
    uint64_t pool = heap + 0x100, tex = heap + 0x800;
    nvn_tex_desc d = { .target = 1, .format = format, .width = 4, .height = 4, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    if (!nvn_pool_make(pool, guest, 0x1000 + hos.vm.host_page, 0) || !nvn_tex_layout(&d) ||
        !nvn_texture_record(tex, &d, NULL))
        return NULL;
    r->c->x[1] = handle;
    r->c->x[2] = tex;
    r->c->x[3] = 0;
    nvnh_nvnTexturePoolRegisterImage(r->c, r->mem);
    return nvn_vk_image(r, tex);
}

static const uint32_t depth_store_spv[] = {
    0x07230203, 0x00010300, 0x0008000b, 0x00000022, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0005000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x00060010, 0x00000004, 0x00000011,
    0x00000001, 0x00000001, 0x00000001, 0x00030003, 0x00000002, 0x000001c2, 0x00040005, 0x00000004,
    0x6e69616d, 0x00000000, 0x00040005, 0x0000000c, 0x67726174, 0x00007465, 0x00040005, 0x0000000d,
    0x746f6c73, 0x00000000, 0x00040047, 0x0000000c, 0x00000021, 0x00000023, 0x00040047, 0x0000000c,
    0x00000022, 0x00000000, 0x00040047, 0x0000000d, 0x00000001, 0x00000000, 0x00040047, 0x00000021,
    0x0000000b, 0x00000019, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016,
    0x00000006, 0x00000020, 0x00090019, 0x00000007, 0x00000006, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000002, 0x00000003, 0x00040015, 0x00000008, 0x00000020, 0x00000000, 0x0004002b,
    0x00000008, 0x00000009, 0x00000400, 0x0004001c, 0x0000000a, 0x00000007, 0x00000009, 0x00040020,
    0x0000000b, 0x00000000, 0x0000000a, 0x0004003b, 0x0000000b, 0x0000000c, 0x00000000, 0x00040032,
    0x00000008, 0x0000000d, 0x00000000, 0x00040020, 0x0000000e, 0x00000000, 0x00000007, 0x00040015,
    0x00000011, 0x00000020, 0x00000001, 0x00040017, 0x00000012, 0x00000011, 0x00000002, 0x0004002b,
    0x00000011, 0x00000013, 0x00000000, 0x0005002c, 0x00000012, 0x00000014, 0x00000013, 0x00000013,
    0x00040017, 0x00000017, 0x00000006, 0x00000004, 0x0004002b, 0x00000006, 0x0000001b, 0x3e800000,
    0x0004002b, 0x00000006, 0x0000001d, 0x00000000, 0x00040017, 0x0000001f, 0x00000008, 0x00000003,
    0x0004002b, 0x00000008, 0x00000020, 0x00000001, 0x0006002c, 0x0000001f, 0x00000021, 0x00000020,
    0x00000020, 0x00000020, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x00050041, 0x0000000e, 0x0000000f, 0x0000000c, 0x0000000d, 0x0004003d, 0x00000007,
    0x00000010, 0x0000000f, 0x0004003d, 0x00000007, 0x00000016, 0x0000000f, 0x00050062, 0x00000017,
    0x00000018, 0x00000016, 0x00000014, 0x00050051, 0x00000006, 0x0000001a, 0x00000018, 0x00000000,
    0x00050081, 0x00000006, 0x0000001c, 0x0000001a, 0x0000001b, 0x00070050, 0x00000017, 0x0000001e,
    0x0000001c, 0x0000001d, 0x0000001d, 0x0000001d, 0x00040063, 0x00000010, 0x00000014, 0x0000001e,
    0x000100fd, 0x00010038,
};

TEST(nvn_depth32_storage_image_binds_on_a_capable_device)
{
    rl_ctx *c = t_boot(NULL);
    if (!have_device() || !T_NEED_FEATURE("R32_SFLOAT storage image", depth_storage_supported()))
        return;
    VkDescriptorSet set = nvn_texset();
    VkDescriptorSetLayout layout = nvn_texset_layout();
    CHECK(set && layout && nvn_texset_declares_image(35));
    static nvn_gfx state;
    replay r = { .c = c, .mem = t_mem(), .st = &state };
    vimg *depth = depth_storage_fixture(&r, 52, 7);
    CHECK(depth && depth->format == VK_FORMAT_D32_SFLOAT && nvn_vk_begin(&r));
    VkClearDepthStencilValue clear = { .depth = 0.125f };
    VkImageSubresourceRange range = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, .levelCount = 1, .layerCount = 1 };
    nvn_vk_barrier(g.cb);
    VK(vkCmdClearDepthStencilImage)(g.cb, depth->image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
    nvn_vk_barrier(g.cb);
    nvn_vk_written(depth);
    uint32_t slot = 0, kind = 0, dim = 0;
    CHECK_EQ(nvn_texset_image(&r, 7, &slot, &kind, &dim), RL_OK);
    CHECK(slot < 1024);
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                     .setLayoutCount = 1, .pSetLayouts = &layout };
    VkPipelineLayout pl = NULL;
    CHECK_EQ(VK(vkCreatePipelineLayout)(g.dev, &pli, NULL, &pl), VK_SUCCESS);
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .pCode = depth_store_spv, .codeSize = sizeof depth_store_spv };
    VkShaderModule sm = NULL;
    CHECK_EQ(VK(vkCreateShaderModule)(g.dev, &smi, NULL, &sm), VK_SUCCESS);
    VkSpecializationMapEntry se = { .constantID = 0, .size = sizeof slot };
    VkSpecializationInfo si = { .mapEntryCount = 1, .pMapEntries = &se, .dataSize = sizeof slot, .pData = &slot };
    VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl,
                                      .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                 .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main",
                                                 .pSpecializationInfo = &si } };
    VkPipeline pipe = NULL;
    CHECK_EQ(VK(vkCreateComputePipelines)(g.dev, NULL, 1, &ci, NULL, &pipe), VK_SUCCESS);
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t bound = slot;
        if (i)
            CHECK_EQ(nvn_texset_image(&r, 7, &bound, &kind, &dim), RL_OK);
        CHECK_EQ(bound, slot);
        CHECK(nvn_vk_begin(&r));
        VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        VK(vkCmdBindDescriptorSets)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &set, 0, NULL);
        VK(vkCmdDispatch)(g.cb, 1, 1, 1);
        nvn_vk_dispatched();
        nvn_texset_uses_recorded();
        CHECK_EQ(nvn_untile_depth_commit(&r, RL_OK), RL_OK);
    }
    staging out = { 0 };
    CHECK(nvn_vk_readback_new(&out, 64));
    VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 }, .imageExtent = { 4, 4, 1 } };
    VK(vkCmdCopyImageToBuffer)(g.cb, depth->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &copy);
    nvn_vk_barrier(g.cb);
    CHECK(nvn_vk_flush(&r));
    uint32_t result[16];
    CHECK(nvn_vk_read_bytes(result, out.map, sizeof result));
    CHECK_EQ(result[0], 0x3f200000);
    for (unsigned i = 1; i < 16; ++i)
        CHECK_EQ(result[i], 0x3e000000);
    nvn_vk_staging_free(&out);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
}

static PFN_vkGetPhysicalDeviceFormatProperties depth_storage_get_properties;

static void VKAPI_PTR depth_storage_remove_float(VkPhysicalDevice phys, VkFormat format, VkFormatProperties *out)
{
    depth_storage_get_properties(phys, format, out);
    if (format == VK_FORMAT_R32_SFLOAT)
        out->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
}

static void depth_storage_refused(uint32_t format, bool remove_float)
{
    rl_ctx *c = t_boot(NULL);
    bool up = have_device();
    CHECK(up || !getenv("RELIFT_VK_REQUIRE"));
    if (!up)
        return;
    CHECK(nvn_texset());
    static nvn_gfx state;
    replay r = { .c = c, .mem = t_mem(), .st = &state };
    vimg *depth = depth_storage_fixture(&r, format, 7);
    CHECK(depth);
    uint64_t written = depth->written;
    depth_storage_get_properties = VK(vkGetPhysicalDeviceFormatProperties);
    if (remove_float)
        g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties] = (void (*)(void))depth_storage_remove_float;
    uint32_t slot = 0, kind = 0, dim = 0;
    int rc = nvn_texset_image(&r, 7, &slot, &kind, &dim);
    g.fns.f[VKG_vkGetPhysicalDeviceFormatProperties] = (void (*)(void))depth_storage_get_properties;
    CHECK(rc != RL_OK);
    CHECK_EQ(depth->written, written);
    CHECK_EQ(r.ndepth_storage, 0);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_depth32_storage_image_refuses_missing_float_storage) { depth_storage_refused(52, true); }
TEST(nvn_depth32_storage_image_does_not_admit_packed_stencil) { depth_storage_refused(53, false); }

/** @brief Writes a shader table interface file whose one program uses storage image array binding. */
static bool write_image_iface(const char *dir, uint32_t binding)
{
    uint8_t b[12 + 40 + 16] = { 0 };
    memcpy(b, "RLSPI006", 8);
    b[8] = 1;
    b[48] = 1;
    b[52] = 12;
    memcpy(b + 56, &binding, 4);
    char path[PATH_MAX + 16];
    snprintf(path, sizeof path, "%s/table.rlspi", dir);
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite(b, 1, sizeof b, f) == sizeof b;
    return f && fclose(f) == 0 && ok;
}

/**
 * @brief A texture pool of 33068 descriptors whose images reach past the 2^20 / 54 storage images an array held when
 * the layout declared all 54 arrays: with the arrays the programs use declared, an image at id 33067 keeps its slot.
 */
TEST(nvn_an_image_past_the_old_array_size_keeps_its_own_slot)
{
    T_SCOPED_DIR(scratch);
    CHECK(t_scoped_dir_make(&scratch, "relift-img-XXXXXX"));
    const char *dir = scratch.path;
    char exe[PATH_MAX];
    CHECK(write_image_iface(dir, 32 + 8 * 5 + 3));
    CHECK(rl_exe_self(exe, sizeof exe));
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        setenv("RELIFT_TEST_ONE", "nvn_image_past_the_old_array_size_child", 1);
        setenv("RL_IMAGE_CHILD", dir, 1);
        char *argv[] = { exe, NULL };
        execv(exe, argv);
        _exit(126);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    T_CHECK_CHILD(st, "image child device or storage image capacity");
}

TEST(nvn_registered_textures_cost_nothing_per_frame_until_their_bytes_change)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    enum { FEW = 50, MANY = 5000, SPAN = 0x200, FIRST = 9000 };
    uint64_t heap = t_heap(c, 0x1000000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, (uint64_t)MANY * SPAN + hp, 0));
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    r.st = &st;
    CHECK(nvn_texset());
    CHECK(nvn_texset_pinned() > FIRST + MANY);
    double few = 0, many = 0;
    for (uint32_t i = 0; i < MANY; i++) {
        nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1,
                           .flags = 1u << 4, .stride = 64, .swizzle = { 2, 3, 4, 5 }, .pool = pool,
                           .offset = (uint64_t)i * SPAN };
        CHECK(nvn_tex_layout(&d));
        uint64_t tex = heap + 0x800000 + 0x100 * (uint64_t)i;
        CHECK(nvn_texture_record(tex, &d, NULL));
        for (uint32_t k = 0; k < SPAN; k += 4)
            rl_st32(m, at + (uint64_t)i * SPAN + k, 0xa55a0000u | i);
        c->x[1] = FIRST + i;
        c->x[2] = tex;
        c->x[3] = 0;
        nvnh_nvnTexturePoolRegisterTexture(c, m);
        if (i + 1 == FEW) {
            CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
            few = refresh_ms(&r, 20);
        }
    }
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(nvn_vk_flush(&r));
    many = refresh_ms(&r, 20);
    t_note("  an unchanged frame: %.4f ms with %u registered textures, %.4f ms with %u\n", few, FEW, many, MANY);
    CHECK(many < few + 0.05);
    vimg *v = nvn_vk_image(&r, heap + 0x800000 + 0x100 * 4711ull);
    CHECK(v != NULL);
    uint64_t before = v ? v->hash : 0;
    CHECK(!t_write(at + 4711ull * SPAN + 8, 0x77).faulted);
    g.presents++;
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(v && v->hash != before);
    vimg *next = nvn_vk_image(&r, heap + 0x800000 + 0x100 * 4710ull);
    CHECK(next != NULL);
    uint64_t kept = next ? next->hash : 0, kept_edges = next ? next->edge_hash : 0;
    CHECK(!t_write(at + 4711ull * SPAN + 12, 0x66).faulted);
    g.presents++;
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK(kept != 0);
    CHECK(next && next->hash == kept && next->edge_hash == kept_edges);
    CHECK(v && v->hash != before);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_upscale_orders_the_output_before_the_next_draw)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    uint64_t heap = t_heap(c, 0x200000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, tex = heap + 0x800;
    nvn_gfx st = { 0 };
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    vimg *images[2];
    for (uint32_t i = 0; i < 2; ++i) {
        uint64_t pool = heap + 0x100 + 0x100 * i;
        CHECK(nvn_pool_make(pool, at + 0x10000 * i, 0x10000, 0));
        nvn_tex_desc d = { .target = 1, .format = 37, .width = 8 + 8 * i, .height = 8 + 8 * i, .depth = 1, .levels = 1,
                           .flags = 1u << 4, .stride = 64, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
        CHECK(nvn_tex_layout(&d));
        CHECK(nvn_texture_record(tex, &d, NULL));
        images[i] = nvn_vk_image(&r, tex);
        CHECK(images[i] != NULL);
        tex += 0x100;
    }
    /* A real compute upscaler uses its own Vulkan function table. Neither its dispatch nor any of its internal
     * barriers count toward the NVN barriers that must bracket the call. */
    nvn_upscale_job j = { .what = "upscale test", .choice = RL_UPSCALE_NEAREST, .in = images[0], .out = images[1] };
    CHECK(nvn_vk_begin(&r));
    /* Image setup may have ended in a full barrier. Put a real command before
     * the measured pair; creating the upscaler's host views no longer counts. */
    VkRect2D scissor = { .extent = { 8, 8 } };
    VK(vkCmdSetScissor)(g.cb, 0, 1, &scissor);
    memset(nvn_vk_calls, 0, sizeof nvn_vk_calls);
    nvn_vk_count_on = 1;
    CHECK_EQ(nvn_upscale_run(&r, &j), RL_OK);
    nvn_vk_count_on = 0;
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdPipelineBarrier], 2u);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_a_pass_with_an_unbound_color_slot_below_a_bound_one_begins)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100, tex = heap + 0x800;
    CHECK(nvn_pool_make(pool, at, 0x10000, 0));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 64, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    r.st = &st;
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    if (!v)
        return;
    st.ncolor = 2;
    st.color[1] = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&r, &area));
    CHECK_EQ(area.extent.width, 8);
    CHECK(nvn_vk_begin_rendering_layered(&r, &area, true));
    nvn_vk_end_rendering();
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_vk_fill_reaches_past_the_fill_limit_through_copies)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    VkBuffer buf = NULL;
    VkDeviceMemory mem = NULL;
    staging rb;
    const uint64_t at = NVN_VK_FILL_LIMIT - (1u << 20), n = 6ull << 20;
    CHECK(nvn_vk_gpu_buffer(&buf, &mem, NVN_VK_FILL_LIMIT + (8ull << 20)));
    CHECK(nvn_vk_readback_new(&rb, n));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    CHECK(nvn_vk_begin(&r));
    CHECK(nvn_vk_fill(g.cb, buf, at, n, 0x5eed1234u));
    VkBufferCopy cp = { .srcOffset = at, .dstOffset = 0, .size = n };
    VK(vkCmdCopyBuffer)(g.cb, buf, rb.buf, 1, &cp);
    nvn_vk_barrier(g.cb);
    CHECK(nvn_vk_flush(&r));
    const uint32_t *w = (const uint32_t *)rb.map;
    for (uint64_t i = 0; i < n / 4; i += 4099)
        CHECK_EQ(w[i], 0x5eed1234u);
    CHECK_EQ(w[n / 4 - 1], 0x5eed1234u);
    nvn_vk_staging_free(&rb);
    VK(vkDestroyBuffer)(g.dev, buf, NULL);
    VK(vkFreeMemory)(g.dev, mem, NULL);
}

/** @brief Read the cleared aspect immediately, without an intervening submit or draw. */
static void masked_clear_pixels(uint32_t fmt, uint32_t op, bool volume)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 0x100, tex = heap + 0x800;
    CHECK(nvn_pool_make(pool, heap + 0x40000, 0x40000, 0));
    nvn_tex_desc d = { .target = volume ? NVN_TARGET_3D : 1, .format = fmt, .width = 8, .height = 8,
                       .depth = volume ? 3 : 1, .levels = 1, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    nvn_gfx st = { 0 };
    struct { int32_t color[4]; nvn_region region; } data = { { 1, 2, 3, 4 }, { 0, 0, 0, 8, 8, 3 } };
    if (fmt == 37)
        memcpy(data.color, (float[]){ 1.f / 255, 2.f / 255, 3.f / 255, 4.f / 255 }, 16);
    nvn_cmdset set = { .bytes = (uint8_t *)&data, .nbytes = sizeof data };
    replay r = { .c = c, .mem = t_mem(), .st = &st, .s = &set };
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    if (!v)
        return;
    bool ds = op == NVN_CMD_CLEAR_DEPTH_STENCIL;
    rt target = { .v = v, .layers = 1, .view = v->view, .format = v->format };
    nvn_cmd e = { .op = op, .x = { 0, 0, NVN_SNAP, 15 } };
    if (ds) {
        st.depth = target;
        e.x[1] = 1;
        memcpy(&e.d[0], &(float){ 0.25f }, sizeof(float));
        e.x[2] = 0xa5;
        e.x[3] = 0xff;
    } else if (volume) {
        e.x[1] = tex;
        e.x[2] = 0;
        e.x[3] = NVN_SNAP | 16;
        e.x[4] = NVN_SNAP;
        e.x[5] = 15;
    } else {
        st.ncolor = 1;
        st.color[0] = target;
    }
    CHECK_EQ(nvn_vk_cmd(&r, &e), RL_OK);
    st.scissor_set = true;
    st.scissor = (VkRect2D){ { 2, 2 }, { 4, 4 } };
    data.region = (nvn_region){ 2, 2, 1, 4, 4, 1 };
    data.color[0] = fmt == 40 ? -7 : 230;
    data.color[1] = 99;
    data.color[2] = 12;
    data.color[3] = 99;
    if (fmt == 37)
        memcpy(data.color, (float[]){ 230.f / 255, 1, 12.f / 255, 1 }, 16);
    if (ds) {
        e.x[2] = 0x5a;
        memcpy(&e.d[0], &(float){ 0.75f }, sizeof(float));
    }
    e.x[volume ? 5 : 3] = ds ? 0x3c : 5;
    CHECK_EQ(nvn_vk_cmd(&r, &e), RL_OK);
    /* Unequal reports: a second clear with a different value must be skipped. */
    st.render_mode = NVN_RENDER_IF_EQUAL;
    st.render_addr = nvn_pool_gpu(pool) + 0x30000;
    rl_st64(t_mem(), heap + 0x70000, 1);
    rl_st64(t_mem(), heap + 0x70010, 2);
    data.color[0] = 0;
    if (ds)
        e.x[2] = 0;
    CHECK_EQ(nvn_vk_cmd(&r, &e), RL_OK);
    nvn_vk_end_rendering();
    staging out = { 0 };
    CHECK(nvn_vk_staging_new(&out, 1024));
    VkBufferImageCopy cp = { .imageSubresource = { ds ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                                                   0, 0, 1 }, .imageExtent = { 8, 8, d.depth } };
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &cp);
    if (ds) {
        cp.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        cp.bufferOffset = 256;
        VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &cp);
    }
    CHECK(nvn_vk_flush(&r));
    unsigned wrong = 0;
    for (uint32_t i = 0; i < 64 * d.depth; i++) {
        uint32_t x = i % 8, y = i / 8 % 8;
        bool in = x >= 2 && x < 6 && y >= 2 && y < 6 && (!volume || i / 64 == 1);
        const uint8_t *p = out.map;
        const uint8_t rgba[] = { in ? (fmt == 40 ? 249 : 230) : 1, 2, in ? 12 : 3, 4 };
        if (ds)
            wrong += ((const float *)(p + 256))[i] != (in ? 0.75f : 0.25f);
        wrong += ds ? p[i] != (in ? 0x99 : 0xa5) : memcmp(p + 4 * i, rgba, 4) != 0;
    }
    CHECK_EQ(wrong, 0u);
    nvn_vk_staging_free(&out);
    if (fmt == 37) {
        st.scissor_set = false;
        st.render_mode = NVN_RENDER_ALWAYS;
        e.x[3] = 15;
        memcpy(data.color, (float[]){ 0, 0, 1, 1 }, 16);
        CHECK_EQ(nvn_vk_cmd(&r, &e), RL_OK);
        nvn_vk_end_rendering();
        uint8_t *pixels = nvn_vk_read_rgba8(&r, v);
        CHECK(pixels != NULL);
        if (pixels)
            for (uint32_t i = 0; i < 64; i++)
                CHECK_EQ(memcmp(pixels + 4 * i, (const uint8_t[]){0, 0, 255, 255}, 4), 0);
        free(pixels);
    }
}

TEST(nvn_masked_clear_rgba) { masked_clear_pixels(37, NVN_CMD_CLEAR_COLOR, false); }
TEST(nvn_masked_clear_signed) { masked_clear_pixels(40, NVN_CMD_CLEAR_COLORI, false); }
TEST(nvn_masked_clear_unsigned) { masked_clear_pixels(39, NVN_CMD_CLEAR_COLORUI, false); }
TEST(nvn_masked_clear_stencil) { masked_clear_pixels(54, NVN_CMD_CLEAR_DEPTH_STENCIL, false); }
TEST(nvn_masked_clear_slice) { masked_clear_pixels(39, NVN_CMD_CLEAR_TEXTUREUI, true); }

TEST(nvn_display_clear_restores_every_pixel_after_a_scissored_write)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_FIXTURE(have_device()))
        return;
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100, tex = heap + 0x800;
    CHECK(nvn_pool_make(pool, at, 0x10000, 0));
    nvn_tex_desc d = { .target = 1, .format = 56, .width = 8, .height = 8, .depth = 1, .levels = 1,
                       .flags = 1, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    r.st = &st;
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    if (!v)
        return;
    st.ncolor = 1;
    st.color[0] = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
    st.render_mode = NVN_RENDER_ALWAYS;
    float black[4] = { 0, 0, 0, 1 };
    nvn_cmdset set = { .bytes = (uint8_t *)black, .nbytes = sizeof black };
    r.s = &set;
    nvn_cmd clear = { .op = NVN_CMD_CLEAR_COLOR, .x = { 0, 0, NVN_SNAP, 0xf } };
    CHECK_EQ(nvn_vk_cmd(&r, &clear), RL_OK);
    nvn_vk_end_rendering();
    st.scissor_set = true;
    st.scissor = (VkRect2D){ { 2, 3 }, { 3, 2 } };
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&r, &area));
    VkClearAttachment ca = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .clearValue.color.float32 = { 1, 0, 0, 1 } };
    VkClearRect cr = { .rect = st.scissor, .layerCount = 1 };
    VK(vkCmdClearAttachments)(g.cb, 1, &ca, 1, &cr);
    nvn_vk_pass_drew(NULL, NULL, 3);
    nvn_vk_end_rendering();
    uint8_t *px = nvn_vk_read_rgba8(&r, v);
    CHECK(px != NULL);
    if (!px)
        return;
    CHECK_EQ(px[(3 * 8 + 2) * 4], 255);
    free(px);
    st.scissor_set = false;
    CHECK_EQ(nvn_vk_cmd(&r, &clear), RL_OK);
    nvn_vk_end_rendering();
    px = nvn_vk_read_rgba8(&r, v);
    CHECK(px != NULL);
    if (!px)
        return;
    for (unsigned i = 0; i < 64; ++i)
        CHECK(!memcmp(px + i * 4, (uint8_t[]){ 0, 0, 0, 255 }, 4));
    free(px);
    CHECK(nvn_vk_flush(&r));
}

TEST(nvn_a_scissored_clear_renders_only_the_scissor_and_keeps_the_pixels_outside)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100, tex = heap + 0x800;
    CHECK(nvn_pool_make(pool, at, 0x10000, 0));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 64, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    r.st = &st;
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    if (!v)
        return;
    CHECK_EQ(nvn_vk_clear_check(&r, v), 0);
    uint8_t *reference = nvn_vk_read_rgba8(&r, v);
    CHECK(reference != NULL);
    if (!reference)
        return;
    float colors[][4] = { { 1, 0, 0, 1 }, { 0, 1, 0, 1 } };
    nvn_cmdset frozen = { .bytes = (uint8_t *)colors, .nbytes = sizeof colors };
    nvn_cmd clear = { .op = NVN_CMD_CLEAR_COLOR, .x = { 0, 0, NVN_SNAP, 15 } };
    nvn_cmd image = { .op = NVN_CMD_BIND_IMAGE, .x = { 0, 1, 2, 77 } };
    nvn_cmd rect = { .op = NVN_CMD_SET_SCISSOR, .x = { 0, 2, 2, 3, 3 } };
    nvn_sched_item items[] = { { &image, &frozen }, { &rect, &frozen } };
    r.s = &frozen;
    CHECK_EQ(nvn_vk_cmd(&r, &clear), RL_OK);
    nvn_vk_end_rendering();
    image.edit = nvn_record_edit(&image);
    rect.edit = nvn_record_edit(&rect);
    CHECK(image.edit && rect.edit);
    int rc;
    CHECK_EQ(nvn_state_packet(&r, items, 2, &rc), 2);
    CHECK_EQ(rc, RL_OK);
    clear.x[2] |= sizeof colors[0];
    CHECK_EQ(nvn_vk_cmd(&r, &clear), RL_OK);
    nvn_vk_end_rendering();
    uint8_t *actual = nvn_vk_read_rgba8(&r, v);
    CHECK(actual != NULL);
    if (actual)
        CHECK_EQ(memcmp(actual, reference, 8 * 8 * 4), 0);
    free(actual);
    free(reference);
    CHECK(nvn_vk_flush(&r));
}

#define RET 0x7000000ull

static uint64_t call(rl_ctx *c, nvn_proc_fn *fn, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3)
{
    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x2;
    c->x[3] = x3;
    c->x[30] = RET;
    return fn(c, t_mem());
}

TEST(nvn_state_only_replay_does_not_advance_an_outstanding_submit)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_FIXTURE(have_device()) || !T_NEED_FEATURE("timeline signals", g.timeline_ok))
        return;
    uint64_t heap = t_heap(c, 0x400000), cb = heap + 0x400, queue = heap + 0x800, cmd = heap + 0x8000;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, cmd, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, cmd, 0, 0x4000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCopyRowStride, cb, 64, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    const nvn_cmdset *set = nvn_cmdset_of(c->x[0]);
    CHECK(set != NULL);
    nvn_vk_submit_lazy_force(1);
    uint64_t seq = nvn_vk_test_submit_batch();
    CHECK(seq);
    uint64_t epoch = nvn_vk_flush_epoch(), submitted = nvn_vk_submitted(), finished = nvn_vk_finished();
    CHECK(finished < submitted);
    if (set)
        CHECK_EQ(nvn_vk_run(c, t_mem(), queue, set), RL_OK);
    CHECK_EQ(nvn_vk_submitted(), submitted);
    CHECK_EQ(nvn_vk_finished(), finished);
    CHECK_EQ(nvn_vk_flush_epoch(), epoch);
    nvn_vk_submit_lazy_force(-1);
    CHECK(nvn_vk_settle());
    CHECK_EQ(nvn_vk_finished(), submitted);
}

/** @brief Forces placed pools; false (the test skipped, the setting back to auto) without a device that places. */
static bool placing(void)
{
    if (!T_CHECK_SETUP(rl_settings_set("nvn.memory", "placed") == RL_SETTING_OK))
        return false;
    bool up = T_FIXTURE(have_device());
    if (!up || !T_NEED_FEATURE("placed mapping", nvn_vk_can_place())) {
        rl_settings_set("nvn.memory", "auto");
        return false;
    }
    return true;
}

TEST(nvn_placed_pool_shares_its_pages_between_the_cpu_and_the_gpu)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_FIXTURE(placing()))
        return;
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 0xffff) / 0x10000 * 0x10000;
    uint64_t size = 0x40000, pool = heap + 0x100;
    uint8_t *m = t_mem();
    uint32_t n = 3000;
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 100 + i);
    CHECK(nvn_pool_make(pool, at, size, 0));
    CHECK(!nvn_mirror_any());
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at);
    CHECK_EQ(nvn_gpu_guest(gpu + 0x44), at + 0x44);
    /* The bytes written before the pool was made are the device's now. */
    CHECK_EQ(rl_ld32(m, at + 4 * 7), 107u);
    uint64_t dst = gpu + 0x20000;
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(run_copy(&r, gpu, dst, n));
    CHECK_EQ(rl_ld32(m, at + 0x20000), 101u);
    CHECK_EQ(rl_ld32(m, at + 0x20000 + 4ull * (n - 1)), 100 + n);
    rl_st32(m, at + 4 * 5, 555);
    CHECK(run_copy(&r, gpu, dst, n));
    CHECK_EQ(rl_ld32(m, at + 0x20000 + 4 * 5), 556u);
    CHECK_EQ(rl_ld32(m, at + 0x20000 + 4 * 6), 107u);
    /* A write watch on placed pages sees the game's writes. */
    nvn_watch w;
    CHECK(nvn_watch_start(&w, at + 0x30000, 4 * hp));
    CHECK(!nvn_watch_changed(&w));
    CHECK(!t_write(at + 0x30000 + hp + 8, 9).faulted);
    CHECK(nvn_watch_changed(&w));
    CHECK_EQ(m[at + 0x30000 + hp + 8], 9);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_placed_pool_gives_its_pages_back_with_their_bytes_at_finalize)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_FIXTURE(placing()))
        return;
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t at = (heap + 0x40000 + 0xffff) / 0x10000 * 0x10000;
    uint64_t size = 0x40000, pool = heap + 0x100, other = heap + 0x200;
    uint8_t *m = t_mem();
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    rl_st32(m, at, 41);
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(run_copy(&r, gpu, gpu + 0x10000, 1));
    uint32_t kept = nvn_pools_kept();
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    /* Not kept: the pages are the game's own again, with the bytes the GPU wrote. */
    CHECK_EQ(nvn_pools_kept(), kept);
    CHECK_EQ(rl_ld32(m, at + 0x10000), 42u);
    rl_st32(m, at, 70);
    CHECK_EQ(rl_ld32(m, at), 70u);
    /* A pool made again over the pages is placed again and sees the game's writes since. */
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t g2 = nvn_pool_gpu(pool);
    CHECK(run_copy(&r, g2, g2 + 0x10004, 1));
    CHECK_EQ(rl_ld32(m, at + 0x10000), 42u);
    CHECK_EQ(rl_ld32(m, at + 0x10004), 71u);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    /* A pool over an overlapping range keeps every byte. */
    CHECK(nvn_pool_make(other, at + 0x10000, size, 0));
    CHECK_EQ(rl_ld32(m, at), 70u);
    uint64_t og = nvn_pool_gpu(other);
    CHECK(run_copy(&r, og, og + 0x100, 2));
    CHECK_EQ(rl_ld32(m, at + 0x10100), 43u);
    CHECK_EQ(rl_ld32(m, at + 0x10104), 72u);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, other, 0, 0, 0), RET);
    /* The game discarding the pages: they read zero. */
    CHECK_EQ(rl_vm_set(&hos.vm, at, 0x60000, RL_VM_RW, rl_vm_query(&hos.vm, at).tag, RL_VM_DISCARD), 0);
    CHECK_EQ(rl_ld32(m, at + 0x10100), 0u);
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_gpu_profile_labels_pass_begin_and_mesh_separately)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_FIXTURE(have_device()))
        return;
    setenv("RELIFT_GPU_PROFILE_DRAWS", "1", 1);
    CHECK_EQ(rl_settings_set("gpu.profile", "true"), RL_SETTING_OK);
    nvn_gpuprof_reset();
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100, tex = heap + 0x800;
    CHECK(nvn_pool_make(pool, at, 0x10000, 0));
    nvn_tex_desc d = { .target = 1, .format = 56, .width = 8, .height = 8, .depth = 1, .levels = 1,
                       .flags = 1, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    r.st = &st;
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v != NULL);
    if (!v)
        return;
    st.ncolor = 1;
    st.color[0] = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
    st.render_mode = NVN_RENDER_ALWAYS;
    VkRect2D area;
    CHECK(nvn_vk_begin_rendering(&r, &area));
    nvn_vk_mesh_drew("0123456789abcdef", "fedcba9876543210", 99);
    CHECK(nvn_vk_begin_rendering(&r, &area));
    nvn_vk_pass_drew("0123456789abcdef", "fedcba9876543210", 99);
    nvn_vk_end_rendering();
    CHECK(nvn_vk_flush(&r));
    double ns = 0;
    uint64_t count = 0;
    CHECK(nvn_gpuprof_total("begin 8x8", &ns, &count));
    CHECK_EQ(count, 1u);
    CHECK(nvn_gpuprof_total("mesh 8x8 vs 01234567 fs fedcba98", &ns, &count));
    CHECK_EQ(count, 1u);
    CHECK(nvn_gpuprof_total("draw 8x8 vs 01234567 fs fedcba98", &ns, &count));
    CHECK_EQ(count, 1u);
    unsetenv("RELIFT_GPU_PROFILE_DRAWS");
    rl_settings_set("gpu.profile", "false");
    nvn_gpuprof_reset();
}

TEST(nvn_gpu_profile_draws_times_each_draw_label_by_its_programs_and_size)
{
    CHECK(t_boot(NULL) != NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    setenv("RELIFT_GPU_PROFILE_DRAWS", "1", 1);
    CHECK_EQ(rl_settings_set("gpu.profile", "true"), RL_SETTING_OK);
    nvn_gpuprof_reset();
    replay r;
    memset(&r, 0, sizeof r);
    r.mem = t_mem();
    staging big;
    CHECK(nvn_vk_staging_new(&big, 16ull << 20));
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_vk_begin(&r));
    for (int i = 0; i < 3; i++) {
        VK(vkCmdFillBuffer)(g.cb, big.buf, 0, big.size, (uint32_t)i);
        nvn_vk_barrier(g.cb);
        nvn_gpuprof_draw("0123456789abcdef", i == 2 ? "other" : "fedcba9876543210", 960, 540, 99, false);
    }
    CHECK(nvn_vk_flush(&r));
    double span = 0, parts = 0, between = 0, ns = 0;
    uint64_t count = 0;
    nvn_gpuprof_sums(&span, &parts, &between);
    CHECK(fabs(parts - span) <= span * 1e-6);
    CHECK(nvn_gpuprof_total("draw 960x540 vs 01234567 fs fedcba98", &ns, &count));
    CHECK_EQ(count, 2u);
    CHECK(ns > 0);
    CHECK(nvn_gpuprof_total("draw 960x540 vs 01234567 fs other", &ns, &count));
    CHECK_EQ(count, 1u);
    nvn_vk_staging_free(&big);
    unsetenv("RELIFT_GPU_PROFILE_DRAWS");
    rl_settings_set("gpu.profile", "false");
    nvn_gpuprof_reset();
}

TEST(nvn_vk_calls_wraps_the_table_only_when_asked_and_times_a_submit)
{
    CHECK(t_boot(NULL) != NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    unsetenv("RELIFT_NVN_VK_CALLS");
    CHECK(!nvn_vkcalls_wanted());
    CHECK(!nvn_vkcalls_installed());
    void (*real_submit)(void) = g.fns.f[VKG_vkQueueSubmit];
    uint64_t calls = 0;
    double ns = 0;
    CHECK(!nvn_vkcalls_total("vkQueueSubmit", false, &calls, &ns));
    setenv("RELIFT_NVN_VK_CALLS", "1", 1);
    CHECK(nvn_vkcalls_wanted());
    nvn_vkcalls_install();
    CHECK(nvn_vkcalls_installed());
    CHECK(g.fns.f[VKG_vkQueueSubmit] != real_submit);
    nvn_vkcalls_reset();
    nvn_vkcalls_replay_thread();
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 9u << 20 };
    VkDeviceMemory allocation;
    CHECK_EQ(VK(vkAllocateMemory)(g.dev, &info, NULL, &allocation), VK_SUCCESS);
    char resident[1024];
    nvn_vkcalls_resident(resident, sizeof resident);
    CHECK(strstr(resident, "type 0 9 MiB") != NULL);
    VK(vkFreeMemory)(g.dev, allocation, NULL);
    nvn_vkcalls_resident(resident, sizeof resident);
    CHECK(strstr(resident, "type 0 9 MiB") == NULL);
    replay r;
    memset(&r, 0, sizeof r);
    r.mem = t_mem();
    staging big;
    CHECK(nvn_vk_staging_new(&big, 1ull << 20));
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdFillBuffer)(g.cb, big.buf, 0, big.size, 7u);
    nvn_vk_barrier(g.cb);
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_vkcalls_total("vkQueueSubmit", false, &calls, &ns));
    CHECK(calls >= 1);
    CHECK(ns > 0);
    CHECK(nvn_vkcalls_total("vkQueueSubmit", true, &calls, &ns));
    CHECK(calls >= 1);
    nvn_vkcalls_report(1.0);
    nvn_vk_staging_free(&big);
    unsetenv("RELIFT_NVN_VK_CALLS");
    nvn_vkcalls_reset();
}

TEST(nvn_gpu_profile_draws_two_names_the_vertex_count_too)
{
    CHECK(t_boot(NULL) != NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    setenv("RELIFT_GPU_PROFILE_DRAWS", "2", 1);
    CHECK_EQ(rl_settings_set("gpu.profile", "true"), RL_SETTING_OK);
    nvn_gpuprof_reset();
    replay r;
    memset(&r, 0, sizeof r);
    r.mem = t_mem();
    staging big;
    CHECK(nvn_vk_staging_new(&big, 16ull << 20));
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_vk_begin(&r));
    for (uint32_t i = 0; i < 2; i++) {
        VK(vkCmdFillBuffer)(g.cb, big.buf, 0, big.size, i);
        nvn_vk_barrier(g.cb);
        nvn_gpuprof_draw("0123456789abcdef", "fedcba9876543210", 960, 540, 100 + i, false);
    }
    CHECK(nvn_vk_flush(&r));
    double ns = 0;
    uint64_t count = 0;
    CHECK(nvn_gpuprof_total("draw 960x540 vs 01234567 fs fedcba98 n100", &ns, &count));
    CHECK_EQ(count, 1u);
    CHECK(nvn_gpuprof_total("draw 960x540 vs 01234567 fs fedcba98 n101", &ns, &count));
    CHECK_EQ(count, 1u);
    nvn_vk_staging_free(&big);
    unsetenv("RELIFT_GPU_PROFILE_DRAWS");
    rl_settings_set("gpu.profile", "false");
    nvn_gpuprof_reset();
}

#if defined(RL_DEBUG_STUB)
TEST(nvn_trace_marks_an_interrupted_frame_until_a_present_closes_it)
{
    t_boot(NULL);
    const char *dir = getenv("RELIFT_SDMC");
    CHECK(dir != NULL);
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/frame-%llu/INCOMPLETE", dir, (unsigned long long)g.presents);
    nvn_trace_arm(dir, g.presents);
    nvn_trace_present(NULL);
    CHECK(nvn_trace_active);
    nvn_trace_disarm();
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    fclose(f);
    nvn_trace_arm(dir, g.presents);
    nvn_trace_present(NULL);
    CHECK(nvn_trace_active);
    g.presents++;
    nvn_trace_present(NULL);
    CHECK(!nvn_trace_active);
    CHECK(fopen(path, "r") == NULL);
}

TEST(nvn_snapshot_one_present_records_the_first_and_last_commands)
{
    CHECK(t_boot(NULL) != NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    nvn_snapshot_register();
    const char *dir = getenv("RELIFT_SDMC");
    CHECK(dir != NULL);
    rl_snapshot_set_root(dir);
    CHECK_EQ(rl_settings_set("debug.snapshot", "1"), RL_SETTING_OK);
    rl_snapshot_request();
    rl_snapshot_present();
    /* The real present opens/closes traces before stepping the snapshot provider. */
    for (int i = 0; i < 2; i++) {
        g.presents++;
        nvn_trace_present(NULL);
        nvn_snapshot_step(g.presents);
    }
    uint64_t frame = g.presents;
    nvn_cmd cmd = { .op = NVN_CMD_BARRIER };
    cmd.x[0] = 0x1234;
    nvn_trace_command(NULL, &cmd, false);
    cmd.x[0] = 0x5678;
    nvn_trace_command(NULL, &cmd, false);
    g.presents++;
    nvn_trace_present(NULL);
    nvn_snapshot_step(g.presents);
    CHECK(!nvn_trace_active);
    for (int k = 0; k < 8 && rl_snapshot_active(); k++)
        rl_snapshot_present();
    CHECK(!rl_snapshot_active());
    rl_snapshot_set_root(NULL);
    char path[PATH_MAX], line[512];
    snprintf(path, sizeof path, "%s/trace/frame-%llu/trace.jsonl", rl_snapshot_last_dir(), (unsigned long long)frame);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    CHECK(fgets(line, sizeof line, f) && strstr(line, "0x1234"));
    CHECK(fgets(line, sizeof line, f) && strstr(line, "0x5678"));
    CHECK(!fgets(line, sizeof line, f));
    fclose(f);
}

TEST(nvn_snapshot_turns_the_profile_on_one_present_before_it_reports)
{
    CHECK(t_boot(NULL) != NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    nvn_snapshot_register();
    const char *dir = getenv("RELIFT_SDMC");
    CHECK(dir != NULL);
    rl_snapshot_set_root(dir);
    CHECK_EQ(rl_settings_set("gpu.profile", "false"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("debug.snapshot", "3"), RL_SETTING_OK);
    rl_snapshot_request();
    rl_snapshot_present();
    CHECK_EQ(nvn_snapshot_phase(), 1);
    /* The first step after the trigger turns the profile on and reports nothing; the next arms the report. */
    nvn_snapshot_step(1);
    CHECK_EQ(nvn_snapshot_phase(), 2);
    CHECK(rl_setting_bool("gpu.profile"));
    nvn_snapshot_step(2);
    CHECK_EQ(nvn_snapshot_phase(), 3);
    for (uint64_t n = 3; n < 8 && nvn_snapshot_phase() == 3; n++) {
        rl_snapshot_present();
        nvn_snapshot_step(n);
    }
    for (int k = 0; k < 8 && rl_snapshot_active(); k++)
        rl_snapshot_present();
    CHECK(!rl_snapshot_active());
    CHECK(!rl_setting_bool("gpu.profile"));
    rl_snapshot_set_root(NULL);
}
#endif

TEST(nvn_gpu_profile_parts_add_up_to_each_batch_span)
{
    CHECK(t_boot(NULL) != NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    CHECK_EQ(rl_settings_set("gpu.profile", "true"), RL_SETTING_OK);
    nvn_gpuprof_reset();
    replay r;
    memset(&r, 0, sizeof r);
    r.mem = t_mem();
    staging big;
    CHECK(nvn_vk_staging_new(&big, 16ull << 20));
    CHECK(nvn_vk_flush(&r));
    char site[64];
    for (int batch = 0; batch < 2; batch++) {
        CHECK(nvn_vk_begin(&r));
        VK(vkCmdFillBuffer)(g.cb, big.buf, 0, big.size, 1);
        nvn_vk_barrier(g.cb);
        nvn_gpuprof_mark("fill a");
        VK(vkCmdFillBuffer)(g.cb, big.buf, 0, big.size, 2);
        nvn_vk_barrier(g.cb);
        nvn_gpuprof_mark("fill b");
        snprintf(site, sizeof site, "test_nvn_mirror.c:%d", __LINE__ + 1);
        CHECK(nvn_vk_flush(&r));
    }
    /* Both batches were ended by the flush on the loop's last line, named by its file and line. */
    CHECK_EQ(nvn_gpuprof_batches_at(site), 2u);
    double span = 0, parts = 0, between = 0;
    nvn_gpuprof_sums(&span, &parts, &between);
    CHECK(span > 0);
    CHECK(fabs(parts - span) <= span * 1e-6);
    CHECK(between >= 0);
    double ns = 0;
    uint64_t count = 0;
    CHECK(nvn_gpuprof_total("fill a", &ns, &count));
    CHECK_EQ(count, 2u);
    /* A report forgets the totals: the label's next interval starts a new total, not the reported one's. */
    nvn_gpuprof_report(1);
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdFillBuffer)(g.cb, big.buf, 0, big.size, 3);
    nvn_vk_barrier(g.cb);
    nvn_gpuprof_mark("fill a");
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_gpuprof_total("fill a", &ns, &count));
    CHECK_EQ(count, 1u);
    CHECK(ns > 0);
    nvn_vk_staging_free(&big);
    rl_settings_set("gpu.profile", "false");
    nvn_gpuprof_reset();
}

TEST(nvn_a_present_returns_at_once_and_a_texture_waits_until_one_is_free)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap != 0);
    uint64_t sync = heap + 0x200;
    c->x[0] = sync;
    nvnh_nvnSyncInitialize(c, t_mem());
    CHECK_EQ(c->x[0], 1u);
    CHECK_EQ(nvn_pace_check(c, sync), 0);
    c->x[0] = sync;
    nvnh_nvnSyncFinalize(c, t_mem());
}

TEST(nvn_acquire_waits_for_its_own_copy_not_the_present_deadline)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap != 0);
    uint64_t sync = heap + 0x200;
    c->x[0] = sync;
    nvnh_nvnSyncInitialize(c, t_mem());
    CHECK_EQ(c->x[0], 1u);
    char path[PATH_MAX];
    int fd = t_mkstemp(path, sizeof path, "tline-acquire-XXXXXX");
    CHECK(fd >= 0);
    CHECK_EQ(close(fd), 0);
    nvn_vk_tline_open(path);
    CHECK_EQ(nvn_pace_copy_check(c, sync), 0);
    nvn_vk_tline_open(NULL);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    char line[256], kind, name[80];
    unsigned jobs = 0, waits = 0, pacing = 0;
    long long lo, hi;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%c %lld %lld %*d %79s", &kind, &lo, &hi, name) != 4 || hi < lo)
            continue;
        jobs += kind == 'J' && !strcmp(name, "nvnWindowAcquireTexture");
        waits += kind == 'A' && !strcmp(name, "nvnWindowAcquireTexture");
        pacing += kind == 'V' && !strcmp(name, "deferred");
    }
    fclose(f);
    remove(path);
    if (g.ok && g.timeline_ok) {
        CHECK_EQ(jobs, 2u);
        CHECK_EQ(waits, 2u);
        CHECK_EQ(pacing, 1u);
    }
    c->x[0] = sync;
    nvnh_nvnSyncFinalize(c, t_mem());
}

TEST(nvn_a_present_is_stamped_done_when_the_gpu_finished_it_not_when_an_acquire_asks)
{
    if (!T_FIXTURE(have_device()) || !T_NEED_FEATURE("timeline semaphores", g.timeline_ok))
        return;
    int64_t off = nvn_pace_reap_check(0), on = nvn_pace_reap_check(1);
    CHECK(off != INT64_MIN && on != INT64_MIN);
    /* Off: the reaper starts toward the value only at the ask and stamps the ask's time. On: it was waiting since the
     * present and stamped the finish, 30 ms before the ask (the margin only has to cover the reaper's wake-up). */
    CHECK(off >= 0);
    CHECK(on < -20000000ll);
}

TEST(nvn_placed_watches_survive_more_than_1024_live_pools_and_a_removal)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t hp = hos.vm.host_page;
    const uint32_t count = 1122;
    uint64_t at = t_heap(c, 0x2000000);
    CHECK(at != 0);
    nvn_watch first, last, adjacent;
    CHECK(nvn_watch_start(&first, at, hp));
    CHECK(nvn_watch_start(&last, at + (count - 1) * hp, hp));
    CHECK(nvn_watch_start(&adjacent, at + (count - 2) * hp, hp));
    nvn_vk_placement_check(at, hp, count);
    CHECK(nvn_watch_changed(&first));
    CHECK(nvn_watch_changed(&last));
    CHECK(!nvn_watch_changed(&adjacent));
}

TEST(nvn_placed_pool_gpu_writes_reach_the_write_watches_over_them)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_FIXTURE(placing()))
        return;
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 0xffff) / 0x10000 * 0x10000;
    uint64_t size = 0x40000, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    /* A texture's storage watched, as the layer watches texture storage, then written by the GPU only. The written
     * range is the pool's first 8 host pages (at most 0x20000 bytes) and the other watch is clear of it. */
    nvn_watch w, other;
    CHECK(nvn_watch_start(&w, at, 8 * hp));
    CHECK(nvn_watch_start(&other, at + 0x30000, 4 * hp));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    void *buf = NULL;
    uint64_t off = 0;
    CHECK(nvn_guest_buffer(at, 8 * hp, &buf, &off));
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdFillBuffer)(g.cb, (VkBuffer)buf, off, 8 * hp, 0x5a5a5a5au);
    nvn_vk_barrier(g.cb);
    nvn_vk_mark_write_range(at, 8 * hp);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(rl_ld32(m, at + 4 * hp), 0x5a5a5a5au);
    CHECK(nvn_watch_changed(&w));
    CHECK(!nvn_watch_changed(&other));
    (void)gpu;
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    rl_settings_set("nvn.memory", "auto");
}

/**
 * An imported pool (host memory the device reads and writes in place): a GPU write into a watched texture's storage
 * must reach the watch, as it does for a placed pool, or the texture keeps its old bytes.
 */
TEST(nvn_imported_pool_gpu_writes_reach_the_write_watches_over_them)
{
    CHECK_EQ(setenv("RELIFT_NVN_IMPORT_STAMPS", "1", 1), 0);
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "import"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up || !T_NEED_FEATURE("guest memory import", nvn_vk_can_import())) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    uint64_t size = 48 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    void *buf = NULL;
    uint64_t off = 0;
    CHECK(nvn_guest_buffer(at + 16 * hp, 8 * hp, &buf, &off));
    nvn_watch w, other;
    /* the fill covers w's 8 host pages; other starts 8 host pages past its end, at any host page size */
    CHECK(nvn_watch_start(&w, at + 16 * hp, 8 * hp));
    CHECK(nvn_watch_start(&other, at + 32 * hp, 4 * hp));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdFillBuffer)(g.cb, (VkBuffer)buf, off, 8 * hp, 0x5a5a5a5au);
    nvn_vk_barrier(g.cb);
    nvn_vk_mark_write_range(at + 16 * hp, 8 * hp);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(rl_ld32(m, at + 16 * hp + 4 * hp), 0x5a5a5a5au);
    CHECK(nvn_watch_changed(&w));
    CHECK(!nvn_watch_changed(&other));
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    rl_settings_set("nvn.memory", "auto");
}

/**
 * Several imported pools stamped by finished batches, found by binary search (RELIFT_NVN_PLACED_SORTED): a GPU write
 * into one pool reaches the watches over that pool only.
 */
TEST(nvn_gpu_writes_stamp_only_the_pool_they_wrote_among_many)
{
    CHECK_EQ(setenv("RELIFT_NVN_IMPORT_STAMPS", "1", 1), 0);
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "import"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up || !T_NEED_FEATURE("guest memory import", nvn_vk_can_import())) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    enum { POOLS = 6 };
    uint64_t heap = t_heap(c, 0x800000);
    uint64_t hp = hos.vm.host_page, size = 0x40000;
    uint64_t base = (heap + 0x40000 + 0xffff) / 0x10000 * 0x10000;
    uint8_t *m = t_mem();
    uint64_t pool[POOLS], at[POOLS];
    nvn_watch w[POOLS];
    /* made in an order other than their addresses, so the sorted list differs from the list */
    static const uint32_t order[POOLS] = { 3, 0, 5, 1, 4, 2 };
    for (uint32_t k = 0; k < POOLS; k++) {
        uint32_t i = order[k];
        at[i] = base + (uint64_t)i * size;
        pool[i] = heap + 0x100 * (i + 1);
        CHECK(nvn_pool_make(pool[i], at[i], size, 0));
    }
    void *buf = NULL;
    uint64_t off = 0;
    CHECK(nvn_guest_buffer(at[4] + 0x8000, 4 * hp, &buf, &off));
    for (uint32_t i = 0; i < POOLS; i++)
        CHECK(nvn_watch_start(&w[i], at[i] + 0x8000, 4 * hp));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdFillBuffer)(g.cb, (VkBuffer)buf, off, 4 * hp, 0x3c3c3c3cu);
    nvn_vk_barrier(g.cb);
    nvn_vk_mark_write_range(at[4] + 0x8000, 4 * hp);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(rl_ld32(m, at[4] + 0x8000 + hp), 0x3c3c3c3cu);
    for (uint32_t i = 0; i < POOLS; i++)
        CHECK_EQ(nvn_watch_changed(&w[i]), i == 4);
    for (uint32_t i = 0; i < POOLS; i++)
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool[i], 0, 0, 0), RET);
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_pool_log_line_names_the_layout_and_backend_of_a_pool)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t at = (heap + 0x40000 + 0xffff) / 0x10000 * 0x10000;
    uint64_t pool = heap + 0x100;
    CHECK(nvn_pool_make(pool, at, 0x20000, 0xa1));
    char line[256], want[160];
    CHECK(nvn_pool_log_line(line, sizeof line, "init", pool) > 0);
    snprintf(want, sizeof want, "pool init 0x%llx: memory 0x%llx size 0x20000 flags 0xa1 backend mirror gpu-align 0x",
             (unsigned long long)pool, (unsigned long long)at);
    CHECK(strncmp(line, want, strlen(want)) == 0);
    uint64_t gpu = nvn_pool_gpu(pool);
    snprintf(want, sizeof want, " gpu 0x%llx", (unsigned long long)gpu);
    CHECK(strlen(line) > strlen(want) && strcmp(line + strlen(line) - strlen(want), want) == 0);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    CHECK_EQ(nvn_pool_log_line(line, sizeof line, "final", pool), -1);
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_placed_pool_pages_first_touched_after_a_watch_split_are_the_gpus)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_FIXTURE(placing()))
        return;
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 0xffff) / 0x10000 * 0x10000;
    uint64_t size = 0x40000, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    /* A watch over one page splits the placed mapping before the CPU touches the pages past it (on KGSL a page
     * first touched past a split mapped another page of the allocation). */
    nvn_watch w;
    CHECK(nvn_watch_start(&w, at + 4 * hp, hp));
    uint32_t n = (uint32_t)(0x10000 / 4);
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 0x8000 + 4ull * i, 0x1000 + i);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(run_copy(&r, gpu + 0x8000, gpu + 0x20000, n));
    for (uint32_t i = 0; i < n; i += 61)
        CHECK_EQ(rl_ld32(m, at + 0x20000 + 4ull * i), 0x1001 + i);
    CHECK_EQ(rl_ld32(m, at + 0x20000 + 4ull * (n - 1)), 0x1000 + n);
    nvn_watch_release(at, size);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0, 0), RET);
    rl_settings_set("nvn.memory", "auto");
}

/** @brief The memory report's lines. */
typedef struct memrep_lines {
    char v[48][640];
    int n;
} memrep_lines;

static void memrep_take(void *ctx, const char *line)
{
    memrep_lines *l = ctx;
    if (l->n < 48)
        snprintf(l->v[l->n++], sizeof l->v[0], "%s", line);
}

static const char *memrep_find(const memrep_lines *l, const char *text)
{
    for (int i = 0; i < l->n; i++)
        if (strstr(l->v[i], text))
            return l->v[i];
    return NULL;
}

TEST(nvn_gpu_memory_report_names_each_binding_its_pool_and_where_it_lives)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    CHECK_EQ(rl_settings_set("gpu.profile", "true"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("gpu.profile_memory", "true"), RL_SETTING_OK);
    rl_gpumem_reset();
    nvn_gpuprof_reset();
    /* the CPU page count below is that of group opening; RELIFT_NVN_TRACK_PAGE=1 opens a mirrored page alone, and on
     * demand a page with a pending readback stays closed when its group opens */
    nvn_track_page_force(0);
    nvn_mirror_on_demand_force(0);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    /* the pool is one aligned group of 16 host pages, so the group a write opens is the pool */
    uint64_t at = (heap + 0x20000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    uint64_t size = 16 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    uint64_t memory, psize;
    uint32_t where;
    CHECK(nvn_pool_find(gpu + 4, &memory, &psize, &where));
    CHECK_EQ(memory, at);
    CHECK_EQ(psize, size);
    CHECK_EQ(where, RL_GPUMEM_MIRROR);
    uint32_t n = 3000;
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 100 + i);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(run_copy(&r, gpu, gpu + 8 * hp, n));
    /* The guest writes two pages of the mirror, which the next sync uploads. */
    rl_st32(m, at, 1);
    rl_st32(m, at + hp, 2);
    CHECK(nvn_vk_begin(&r));
    rl_gpumem_command();
    nvn_memrep_bind(gpu, 4096, RL_GPUMEM_LOAD | RL_GPUMEM_ATOMIC);
    nvn_memrep_bind(gpu + 8 * hp, 8192, RL_GPUMEM_LOAD | RL_GPUMEM_STORE);
    nvn_memrep_bind(0x7000000000ull, 64, RL_GPUMEM_LOAD);
    CHECK(nvn_mirror_sync(&r, true));
    VK(vkCmdFillBuffer)(g.cb, g.arena.buf, 0, 256, 0);
    nvn_vk_barrier(g.cb);
    nvn_gpuprof_mark("cs c0ffee00");
    CHECK(nvn_vk_flush(&r));
    /* A base binds from its address to its pool's end: 12 of the pool's 16 host pages, beside the 12 KiB
     * above. */
    CHECK(nvn_vk_begin(&r));
    rl_gpumem_command();
    nvn_memrep_bind(gpu + 4 * hp, UINT64_MAX, RL_GPUMEM_LOAD | RL_GPUMEM_STORE);
    VK(vkCmdFillBuffer)(g.cb, g.arena.buf, 0, 256, 0);
    nvn_vk_barrier(g.cb);
    nvn_gpuprof_mark("cs 0badf00d");
    CHECK(nvn_vk_flush(&r));
    memrep_lines l = { .n = 0 };
    rl_gpumem_report(1, memrep_take, &l);
    char want[160];
    snprintf(want, sizeof want, "pool 0x%llx (device mirror, %.1f KiB): 12.0 KiB bound, load+store+atomic",
             (unsigned long long)at, (double)size / 1024.0);
    CHECK(memrep_find(&l, want));
    snprintf(want, sizeof want, "pool 0x%llx (device mirror, %.1f KiB): %.1f KiB bound, load+store",
             (unsigned long long)at, (double)size / 1024.0, (double)(12 * hp) / 1024.0);
    CHECK(memrep_find(&l, want));
    CHECK(memrep_find(&l, "cs c0ffee00: device memory only"));
    CHECK(memrep_find(&l, "unpooled 0x7000000000 (device-local, 64 B): 64 B bound, load"));
    snprintf(want, sizeof want,
             "GPU memory pool pool 0x%llx (device mirror): GPU reads 2.0 (%.1f KiB bound), GPU writes 2.0 (%.1f KiB bound), "
             "CPU pages written %.1f per present",
             (unsigned long long)at, (double)(12 * hp + 12288) / 1024.0, (double)(12 * hp + 12288) / 1024.0,
             (double)(size / 4096));
    /* A write opens its group of 16 host pages, so the two pages the guest wrote count as the whole 16-page pool. */
    CHECK(memrep_find(&l, want));
    CHECK(!memrep_find(&l, "mirror uploads 0 B"));
    rl_settings_set("gpu.profile", "false");
    rl_settings_set("gpu.profile_memory", "false");
    rl_settings_set("nvn.memory", "auto");
    rl_gpumem_reset();
    nvn_gpuprof_reset();
    nvn_track_page_force(-1);
    nvn_mirror_on_demand_force(-1);
}

TEST(nvn_a_registered_id_samples_the_texture_as_registered_until_it_is_registered_again)
{
    rl_ctx *c = t_boot(NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    CHECK(nvn_texset_layout());
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x80000 + hp - 1) / hp * hp, size = 64 * hp, pool = heap + 0x300;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    nvn_tex_desc da = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1, .flags = 1u << 4,
                        .stride = 256, .pool = pool, .offset = 0 };
    nvn_tex_desc db = da;
    db.offset = 16 * hp;
    CHECK(nvn_tex_layout(&da));
    CHECK(nvn_tex_layout(&db));
    const uint64_t tx = heap + 0x600;
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    r.st = &st;
    nvn_tex_snapshot_force(1);
    nvn_texset_sweep_dirty_force(1);
    CHECK(nvn_texture_record(tx, &da, NULL));
    c->x[3] = 0;
    c->x[1] = 71;
    c->x[2] = tx;
    nvnh_nvnTexturePoolRegisterTexture(c, m);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    uint32_t kind, dim, slot;
    CHECK_EQ(nvn_texset_bind(&r, 71, &kind, &dim, &slot), RL_OK);
    vimg *a = nvn_texset_slot_image(slot);
    CHECK(a != NULL);
    CHECK_EQ(a->storage, nvn_tex_storage(&da));
    /* The game finalizes the object and initializes it again over other storage, without registering id 71 again:
     * the console's pool entry still describes the first storage, so the id still samples it. */
    c->x[0] = tx;
    nvnh_nvnTextureFinalize(c, m);
    CHECK(nvn_texture_record(tx, &db, NULL));
    g.presents++;
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK_EQ(nvn_texset_bind(&r, 71, &kind, &dim, &slot), RL_OK);
    CHECK(nvn_texset_slot_image(slot) == a);
    /* Its contents still follow the memory: a CPU write of the first storage reaches the id's image. */
    uint64_t up0 = nvn_vk_uploads();
    /* a guest store, with the write mark lifted code sets */
    m[at + 100] ^= 0x5a;
    rl_dirty_lifted(m, at + 100, 1);
    g.presents++;
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK_EQ(nvn_texset_bind(&r, 71, &kind, &dim, &slot), RL_OK);
    CHECK(nvn_texset_slot_image(slot) == a);
    CHECK(nvn_vk_uploads() > up0);
    /* Register in the original default descriptor pool, not the object left in x0 by Finalize. */
    c->x[0] = 0;
    c->x[3] = 0;
    c->x[1] = 71;
    c->x[2] = tx;
    nvnh_nvnTexturePoolRegisterTexture(c, m);
    g.presents++;
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    CHECK_EQ(nvn_texset_bind(&r, 71, &kind, &dim, &slot), RL_OK);
    CHECK(nvn_texset_slot_image(slot) != NULL);
    CHECK_EQ(nvn_texset_slot_image(slot)->storage, nvn_tex_storage(&db));
    CHECK(nvn_vk_flush(&r));
    nvn_tex_snapshot_force(-1);
    nvn_texset_sweep_dirty_force(-1);
}

/* With no setting at all: keeping a finalized mirror is mirror mode's own behavior. */
TEST(nvn_a_finalized_mirrored_pool_keeps_its_device_range_and_takes_gpu_writes_through_it)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    nvn_mirror_keep_force(-1);
    uint64_t heap = t_heap(c, 0x800000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, at_b = at + 0x100000;
    uint64_t size = 16 * hp, pool_a = heap + 0x100, pool_b = heap + 0x200;
    uint8_t *m = t_mem();
    uint32_t n = 256;
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, at + 4ull * i, 100 + i);
    CHECK(nvn_pool_make(pool_a, at, size, 0));
    uint64_t gpu_a = nvn_pool_gpu(pool_a);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool_a, 0, 0, 0), RET);
    /* a new pool must not get the finalized pool's device range */
    for (uint32_t i = 0; i < 4 * n; i++)
        rl_st32(m, at_b + 4ull * i, 0xb0b0b0b0u);
    CHECK(nvn_pool_make(pool_b, at_b, size, 0));
    uint64_t gpu_b = nvn_pool_gpu(pool_b);
    CHECK(gpu_b + size <= gpu_a || gpu_a + size <= gpu_b);
    /* the game's GPU work still writes through the finalized pool's address: its guest pages take the write */
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(run_copy(&r, gpu_a, gpu_a + 8 * hp, n));
    CHECK_EQ(rl_ld32(m, at + 8 * hp), 101u);
    CHECK_EQ(rl_ld32(m, at + 8 * hp + 4ull * (n - 1)), 100 + n);
    /* and the new pool is untouched */
    for (uint32_t i = 0; i < 4 * n; i += 31)
        CHECK_EQ(rl_ld32(m, at_b + 4ull * i), 0xb0b0b0b0u);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool_b, 0, 0, 0), RET);
    nvn_mirror_keep_force(-1);
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_gpuprof_a_new_wait_site_after_a_report_starts_its_count_at_zero)
{
    CHECK(t_boot(NULL) != NULL);
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    CHECK_EQ(rl_settings_set("gpu.profile", "true"), RL_SETTING_OK);
    nvn_gpuprof_reset();
    CHECK(nvn_gpuprof_on());
    nvn_wait_site = "site a";
    for (int i = 0; i < 5; i++)
        nvn_gpuprof_waited(0, 1000);
    nvn_gpuprof_report(1.0);
    /* after the report a different site takes the first slot: it must not inherit site a's five */
    nvn_wait_site = "site b";
    nvn_gpuprof_waited(0, 1000);
    double ns = 0;
    uint64_t count = 0;
    CHECK(nvn_gpuprof_wait_count("site b", &ns, &count));
    CHECK_EQ(count, 1u);
    CHECK(fabs(ns - 1000.0) < 1e-6);
    nvn_wait_site = NULL;
    rl_settings_set("gpu.profile", "false");
    nvn_gpuprof_reset();
}

/**
 * @brief A run with on-demand mirrors and the memory check on: a mirrored pool of 32 host pages whose page 0 holds
 * the words 100 + i.
 */
typedef struct od_env {
    rl_ctx *c;
    uint8_t *m;
    uint64_t at, gpu, hp, pool;
    replay r;
    bool up;
} od_env;

/** @brief Boots e (e->up false: no device, the test is skipped). */
static void od_boot_flags(od_env *e, uint32_t flags)
{
    memset(e, 0, sizeof *e);
    e->c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
#if !defined(__linux__)
    /* on demand needs a host that can move a page aside (nvn_mirror.c ondemand_wanted): Linux and Android only */
    if (!T_PREREQUISITE("on-demand mirror host support", false))
        return;
#endif
    if (!T_FIXTURE(have_device()))
        return;
    nvn_mirror_on_demand_force(1);
    nvn_mirror_check_force(1, 0);
    uint64_t heap = t_heap(e->c, 0x400000), pool = heap + 0x100;
    e->pool = pool;
    e->hp = hos.vm.host_page;
    e->at = (heap + 0x40000 + 16 * e->hp - 1) / (16 * e->hp) * (16 * e->hp);
    e->m = t_mem();
    for (uint32_t i = 0; i < 64; i++)
        rl_st32(e->m, e->at + 4ull * i, 100 + i);
    CHECK(nvn_pool_make(pool, e->at, 32 * e->hp, flags));
    e->gpu = nvn_pool_gpu(pool);
    e->r.c = e->c;
    e->r.mem = e->m;
    e->up = true;
}

static void od_boot(od_env *e) { od_boot_flags(e, 0); }

static void od_end(void)
{
    nvn_mirror_check_force(-1, 0);
    nvn_mirror_on_demand_force(-1);
    rl_settings_set("nvn.memory", "auto");
}

static uint64_t invalidate_buffer_getter(rl_ctx *c, uint8_t *mem)
{
    c->x[0] = rl_ld64(mem, c->x[0] + 8 * (c->pc == t_code(2) ? 1 : c->pc == t_code(3) ? 2 : 0));
    return c->x[30];
}

static uint64_t invalidate_buffer_loader(rl_ctx *c, uint8_t *mem)
{
    const char *name = (const char *)(mem + c->x[0]);
    c->x[0] = !strcmp(name, "nvnBufferBuilderGetMemoryPool") ? t_code(1)
        : !strcmp(name, "nvnBufferBuilderGetMemoryOffset") ? t_code(2)
        : !strcmp(name, "nvnBufferBuilderGetSize") ? t_code(3) : 0;
    return c->x[30];
}

TEST(nvn_mirror_invalidate_lands_only_the_ordered_overlapping_pages)
{
    CHECK_EQ(setenv("RELIFT_NVN_LAND_AT_INVALIDATE", "1", 1), 0);
    od_env e;
    od_boot(&e);
    if (!T_FIXTURE(e.up)) {
        od_end();
        return;
    }
    uint64_t buf = e.pool + 0x100, builder = e.pool + 0x200, code_free = 0x9000000ull;
    uint64_t addrs[] = { t_code(0), t_code(1), t_code(2), t_code(3) };
    rl_fn fns[] = { invalidate_buffer_loader, invalidate_buffer_getter, invalidate_buffer_getter,
                    invalidate_buffer_getter };
    t_guest_fns(addrs, fns, 4);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(e.c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", t_code(0));
    e.c->sp = e.at + 40 * e.hp;
    rl_st64(e.m, builder, e.pool);
    rl_st64(e.m, builder + 8, 10 * e.hp);
    rl_st64(e.m, builder + 16, 32);
    uint64_t initialized = 0;
    CHECK_EQ(nvn_proc_call(e.c, e.m, "nvnBufferInitialize", (uint64_t[]){buf, builder}, 2, &initialized), RL_OK);
    CHECK(initialized);

    uint64_t p8 = e.at + 8 * e.hp, p10 = e.at + 10 * e.hp, p11 = e.at + 11 * e.hp;
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 10 * e.hp, 64));
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 11 * e.hp, 64));
    for (unsigned i = 0; i < 64; i++)
        rl_st32(e.m, e.at + 4 * i, 200 + i);
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64)); /* newer overlapping write */
    CHECK(nvn_track_pend_any(p8, 4) && nvn_track_pend_any(p10, 4) && nvn_track_pend_any(p11, 4));

    const char *inval = "nvnMemoryPoolInvalidateMappedRange";
    CHECK_EQ(nvn_proc_call(e.c, e.m, inval, (uint64_t[]){e.pool, 8 * e.hp + 20, 0}, 3, NULL), RL_OK);
    CHECK(nvn_track_pend_any(p8, 4));
    CHECK_EQ(nvn_proc_call(e.c, e.m, inval, (uint64_t[]){e.pool, 8 * e.hp + 20, 4}, 3, NULL), RL_OK);
    /* Inspect pending state before any CPU read that could otherwise trigger a page-fault landing. */
    CHECK(!nvn_track_pend_any(p8, 4));
    CHECK(nvn_track_pend_any(p10, 4) && nvn_track_pend_any(p11, 4));
    CHECK_EQ(rl_ld32(e.m, p8 + 20), 206u);
    CHECK_EQ(rl_ld32(e.m, p8 + 252), 264u);
    CHECK_EQ(rl_ld32(e.m, p10 + 20), 0u);
    CHECK(nvn_track_pend_any(p10, 4));

    /* The buffer range is relative to page 10; a too-large size is clipped before page 11. */
    CHECK_EQ(nvn_proc_call(e.c, e.m, "nvnBufferInvalidateMappedRange", (uint64_t[]){buf, 20, 2 * e.hp}, 3, NULL), RL_OK);
    CHECK(!nvn_track_pend_any(p10, 4) && nvn_track_pend_any(p11, 4));
    CHECK_EQ(rl_ld32(e.m, p10 + 20), 106u);
    CHECK_EQ(rl_ld32(e.m, p11 + 20), 0u);
    CHECK(nvn_track_pend_any(p11, 4));
    nvn_mirror_resolve(p11, e.hp);
    CHECK_EQ(rl_ld32(e.m, p11 + 20), 106u);
    od_end();
}

static void sync_lands_uncached(bool finish)
{
    CHECK_EQ(setenv("RELIFT_NVN_LAND_AT_INVALIDATE", "1", 1), 0);
    if (finish)
        nvn_render_thread_force(1);
    od_env e;
    od_boot_flags(&e, 0x22); /* GPU_CACHED | CPU_UNCACHED */
    if (!e.up) {
        od_end();
        nvn_render_thread_force(-1);
        return;
    }
    uint64_t cached = e.pool + 0x100, sync = e.pool + 0x300, queue = e.pool + 0x400;
    uint64_t cold = e.at + 32 * e.hp, p8 = e.at + 8 * e.hp;
    CHECK(nvn_pool_make(cached, cold, 16 * e.hp, 0x24)); /* GPU_CACHED | CPU_CACHED */
    CHECK_EQ(call(e.c, nvnh_nvnSyncInitialize, sync, 0, 0, 0), RET);
    CHECK_EQ(e.c->x[0], 1);
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(run_copy(&e.r, e.gpu, nvn_pool_gpu(cached), 64));
    CHECK(nvn_track_pend_any(p8, 4) && nvn_track_pend_any(cold, 4));

    CHECK_EQ(call(e.c, nvnh_nvnSyncWait, sync, 0, 0, 0), RET);
    CHECK_EQ(e.c->x[0], 2); /* timeout, never fenced */
    CHECK(nvn_track_pend_any(p8, 4) && nvn_track_pend_any(cold, 4));
    CHECK_EQ(rl_ld32(e.m, p8 + 20), 0u);
    CHECK_EQ(rl_ld32(e.m, cold + 20), 0u);
    if (finish) {
        CHECK_EQ(call(e.c, nvnh_nvnQueueFinish, queue, 0, 0, 0), RET);
    } else {
        CHECK_EQ(call(e.c, nvnh_nvnQueueFenceSync, queue, sync, 0, 0), RET);
        nvn_async_drain(); /* Make the posted fence visible before the already-signaled poll. */
        CHECK_EQ(call(e.c, nvnh_nvnSyncWait, sync, 0, 0, 0), RET);
        CHECK_EQ(e.c->x[0], 0); /* already signaled */
    }
    CHECK(!nvn_track_pend_any(p8, 4));
    CHECK(nvn_track_pend_any(cold, 4));
    CHECK_EQ(rl_ld32(e.m, p8 + 20), 106u);
    CHECK_EQ(rl_ld32(e.m, cold + 20), 0u);
    nvn_mirror_check check;
    nvn_mirror_check_take(&check);
    CHECK_EQ(check.unresolved, 0u); /* Open cached pages are intentional in invalidate mode. */
    CHECK_EQ(call(e.c, nvnh_nvnMemoryPoolInvalidateMappedRange, cached, 20, 4, 0), RET);
    CHECK(!nvn_track_pend_any(cold, 4));
    CHECK_EQ(rl_ld32(e.m, cold + 20), 106u);
    od_end();
    nvn_render_thread_force(-1);
}

TEST(nvn_mirror_sync_visibility_signaled_wait_lands_uncached_not_cached) { sync_lands_uncached(false); }
TEST(nvn_mirror_sync_visibility_worker_finish_lands_uncached_not_cached) { sync_lands_uncached(true); }

TEST(nvn_mirror_on_demand_depth_twin_writes_the_guest_pool)
{
    od_env e;
    od_boot(&e);
    if (!T_FIXTURE(e.up)) {
        od_end();
        return;
    }
    static nvn_gfx st;
    e.r.st = &st;
    uint64_t tex = e.pool + 0x700;
    nvn_tex_desc d = { .target = 1, .format = 52, .width = 16, .height = 4, .depth = 1,
                       .levels = 1, .flags = 1u << 4, .stride = 64, .pool = e.pool,
                       .offset = 8 * e.hp, .swizzle = { 2, 3, 4, 5 } };
    CHECK(nvn_tex_layout(&d) && nvn_texture_record(tex, &d, NULL));
    vimg *v = nvn_vk_image(&e.r, tex);
    CHECK(v);
    CHECK(nvn_vk_begin(&e.r));
    VkClearDepthStencilValue value = { .depth = 1.0f };
    VkImageSubresourceRange range = nvn_vk_image_range(v);
    nvn_vk_barrier(g.cb);
    VK(vkCmdClearDepthStencilImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
    nvn_vk_barrier(g.cb);
    CHECK(nvn_untile_write_back(&e.r, v));
    CHECK(nvn_vk_flush(&e.r));
    CHECK(nvn_track_pend_any(v->storage, d.size));
    CHECK_EQ(rl_ld32(e.m, v->storage + 20), 0x3f800000u);
    CHECK_EQ(rl_ld32(e.m, v->storage + 64), 0x3f800000u);
    od_end();
}

/** A device-written texture stays in the mirror for the GPU's read; a following CPU read still lands it. */
TEST(nvn_mirror_on_demand_texture_upload_keeps_the_gpu_write_pending)
{
    od_env e;
    od_boot(&e);
    if (e.up) {
        uint64_t pool = e.pool, tex = pool + 0x700;
        nvn_tex_desc d = { .target = 1, .format = 37, .width = 16, .height = 4, .depth = 1, .levels = 1,
                           .flags = 1u << 4, .stride = 64, .pool = pool, .offset = 8 * e.hp,
                           .swizzle = { 2, 3, 4, 5 } };
        CHECK_EQ(nvn_pool_gpu(pool), e.gpu);
        CHECK(nvn_tex_layout(&d) && nvn_texture_record(tex, &d, NULL));
        static nvn_gfx st;
        memset(&st, 0, sizeof st);
        e.r.st = &st;
        vimg *v = nvn_vk_image(&e.r, tex);
        CHECK(v != NULL);
        CHECK(nvn_vk_flush(&e.r));
        CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
        CHECK(nvn_track_pend_any(e.at + 8 * e.hp, 256));
        CHECK(nvn_vk_reading_guest(v->storage, v->d.size));
        CHECK(nvn_untile_move(&e.r, v, false));
        uint8_t *pixels = nvn_vk_read_rgba8(&e.r, v);
        CHECK(pixels != NULL);
        CHECK_EQ(pixels[20], 106u);
        free(pixels);
        CHECK(nvn_track_pend_any(e.at + 8 * e.hp, 256));
        CHECK_EQ(rl_ld32(e.m, e.at + 8 * e.hp + 20), 106u);
        /* A subsequent upload must see a CPU change, not just the last device write. */
        CHECK(!t_write(e.at + 8 * e.hp + 20, 0xd3).faulted);
        CHECK(nvn_vk_reading_guest(v->storage, v->d.size));
        CHECK(nvn_untile_move(&e.r, v, false));
        pixels = nvn_vk_read_rgba8(&e.r, v);
        CHECK(pixels != NULL);
        CHECK_EQ(pixels[20], 0xd3u);
        CHECK_EQ(pixels[24], 107u);
        free(pixels);
    }
    od_end();
}

#if defined(RL_DEBUG_STUB)
static void check_lost_move_history(bool enabled, bool correlate)
{
    od_env e;
    CHECK_EQ(setenv("RELIFT_NVN_HANG_LOG", enabled ? "1" : "0", 1), 0);
    od_boot(&e);
    if (!e.up)
        return;
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    e.r.st = &st;
    vimg *views[2];
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t tex = e.pool + 0x700 + i * 0x100;
        nvn_tex_desc d = { .target = 1, .format = 37, .width = 16u << i, .height = 4, .depth = 1, .levels = 1,
                           .flags = 1u << 4, .stride = 64u << i, .pool = e.pool, .offset = (8u + i) * e.hp,
                           .swizzle = { 2, 3, 4, 5 } };
        CHECK(nvn_tex_layout(&d) && nvn_texture_record(tex, &d, NULL));
        views[i] = nvn_vk_image(&e.r, tex);
        CHECK(views[i] != NULL);
    }
    CHECK(nvn_vk_flush(&e.r));
    nvn_vk_wait_idle();
    const uint64_t hit = e.at + 8 * e.hp, miss = e.at + 10 * e.hp;
    if (correlate)
        CHECK_EQ(rl_vm_set(&hos.vm, hit, e.hp, RL_VM_RW, rl_vm_query(&hos.vm, hit).tag, RL_VM_DISCARD), 0);
    CHECK(nvn_untile_move(&e.r, views[0], false));
    CHECK(nvn_untile_move(&e.r, views[1], false));
    if (correlate) {
        CHECK_EQ(rl_vm_set(&hos.vm, miss, e.hp, RL_VM_RW, rl_vm_query(&hos.vm, miss).tag, RL_VM_DISCARD), 0);
        CHECK_EQ(rl_vm_set(&hos.vm, hit, e.hp, RL_VM_RW, rl_vm_query(&hos.vm, hit).tag, RL_VM_DISCARD), 0);
    }
    nvn_vk_test_fail_submit(1);
    CHECK(!nvn_vk_submit(&e.r));
    CHECK(strstr(nvn_vk_lost_text(), "a test made the submit fail") != NULL);
    char tail[16384];
    rl_log_tail(tail, sizeof tail, 40);
    nvn_vk_test_clear_lost();
    od_end();
    if (!enabled) {
        CHECK(strstr(tail, "hang log:") == NULL);
        return;
    }
    const char *first = strstr(tail, "upload 16x4");
    const char *second = strstr(tail, "upload 32x4");
    CHECK(strstr(tail, "hang log: 2 moves in unfinished batches") != NULL);
    CHECK(first && second && first < second);
    if (correlate) {
        char span[96], change[96];
        snprintf(span, sizeof span, "pool span 0x%llx+0x%llx", (unsigned long long)e.at,
                 (unsigned long long)(32 * e.hp));
        snprintf(change, sizeof change, "discard 0x%llx+0x%llx", (unsigned long long)hit,
                 (unsigned long long)e.hp);
        CHECK(strstr(tail, span) != NULL);
        CHECK(strstr(tail, change) != NULL);
        CHECK(strstr(tail, "hang log: 1 page changes overlap unfinished moves") != NULL);
    }
}

TEST(nvn_lost_device_reports_recent_layout_moves_in_order) { check_lost_move_history(true, false); }
TEST(nvn_lost_device_move_history_is_opt_in) { check_lost_move_history(false, false); }
TEST(nvn_lost_device_correlates_only_later_overlapping_changes_with_the_pool_span)
{
    check_lost_move_history(true, true);
}
#endif

TEST(nvn_mirror_on_demand_partial_rewrites_share_a_single_page_landing)
{
    od_env e;
    nvn_mirror_marks_force(1);
    od_boot(&e);
    if (T_FIXTURE(e.up)) {
        nvn_mirror_take();
        nvn_mirror_check before, pending, landed;
        nvn_mirror_check_take(&before);
        uint64_t out = e.gpu + 8 * e.hp, at = e.at + 8 * e.hp;
        uint64_t protects = nvn_track_pend_protects();
        CHECK(run_copy(&e.r, e.gpu, out, 64));
        CHECK(run_copy(&e.r, e.gpu + 256, out + 128, 64));
        CHECK(run_copy(&e.r, e.gpu + 512, out + 512, 64));
        nvn_mirror_check_take(&pending);
        CHECK_EQ(pending.landed_bytes - before.landed_bytes, 0u);
        CHECK_EQ(nvn_track_pend_protects() - protects, 1u);
        CHECK_EQ(rl_ld32(e.m, at + 20), rl_ld32(e.m, e.at + 20) + 1);
        CHECK_EQ(rl_ld32(e.m, at + 148), rl_ld32(e.m, e.at + 276) + 1);
        CHECK_EQ(rl_ld32(e.m, at + 532), rl_ld32(e.m, e.at + 532) + 1);
        nvn_mirror_check_take(&landed);
        CHECK_EQ(landed.landed_bytes - pending.landed_bytes, 768u);
    }
    od_end();
    nvn_mirror_marks_force(0);
}

TEST(nvn_mirror_on_demand_keeps_the_older_nonoverlapping_words)
{
    od_env e;
    nvn_mirror_marks_force(1);
    od_boot(&e);
    if (T_FIXTURE(e.up)) {
        uint64_t off = 8 * e.hp;
        nvn_mirror_take();
        CHECK(run_copy(&e.r, e.gpu, e.gpu + off, 32));
        CHECK(nvn_track_pend_any(e.at + off, 128));
        CHECK(run_copy(&e.r, e.gpu + 128, e.gpu + off + 64, 32));
        CHECK(nvn_track_pend_any(e.at + off, 192));
        for (unsigned i = 0; i < 48; ++i)
            CHECK_EQ(rl_ld32(e.m, e.at + off + 4u * i), 101u + i + (i >= 16 ? 16u : 0u));
        CHECK_EQ(rl_ld32(e.m, e.at + off + 192), 0u);
    }
    od_end();
    nvn_mirror_marks_force(0);
}

/** The shadow sees only the surviving device bytes, when the guest accesses the pending unit. */
TEST(nvn_mirror_on_demand_does_not_read_superseded_bytes_for_the_shadow)
{
    od_env e;
    nvn_mirror_marks_force(1);
    od_boot(&e);
    if (e.up) {
        nvn_mirror_take();
        nvn_mirror_check before, pending, landed;
        nvn_mirror_check_take(&before);
        CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
        nvn_mirror_check_take(&pending);
        CHECK_EQ(pending.registered_bytes - before.registered_bytes, 256u);
        CHECK_EQ(pending.landed_bytes - before.landed_bytes, 0u);
        CHECK_EQ(pending.pending_shadow_bytes - before.pending_shadow_bytes, 0u);
        for (uint32_t i = 0; i < 64; i++)
            rl_st32(e.m, e.at + 4ull * i, 200 + i);
        rl_dirty_mark(e.at, 256);
        nvn_mirror_take();
        CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
        nvn_mirror_check_take(&pending);
        CHECK_EQ(pending.superseded_bytes - before.superseded_bytes, 256u);
        CHECK_EQ(pending.pending_shadow_bytes - before.pending_shadow_bytes, 0u);
        CHECK_EQ(rl_ld32(e.m, e.at + 8 * e.hp + 4 * 5), 206u);
        nvn_mirror_check_take(&landed);
        CHECK_EQ(landed.landed_bytes - pending.landed_bytes, 256u);
        CHECK_EQ(landed.pending_shadow_bytes - pending.pending_shadow_bytes, 256u);
    }
    od_end();
    nvn_mirror_marks_force(0);
}

/* With RELIFT_NVN_MIRROR_ON_DEMAND unset, a Linux or Android host lands mirror readbacks on demand. */
TEST(nvn_mirror_lands_on_demand_by_default_where_a_page_can_move_aside)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    char *was = getenv("RELIFT_NVN_MIRROR_ON_DEMAND") ? strdup(getenv("RELIFT_NVN_MIRROR_ON_DEMAND")) : NULL;
    unsetenv("RELIFT_NVN_MIRROR_ON_DEMAND");
    nvn_mirror_on_demand_force(-1);
    uint64_t heap = t_heap(c, 0x400000), pool = heap + 0x180;
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    CHECK(nvn_pool_make(pool, at, 16 * hp, 0));
#if defined(__linux__)
    CHECK(nvn_mirror_on_demand());
#else
    CHECK(!nvn_mirror_on_demand());
#endif
    if (was) {
        setenv("RELIFT_NVN_MIRROR_ON_DEMAND", was, 1);
        free(was);
    }
    nvn_mirror_on_demand_force(-1);
    rl_settings_set("nvn.memory", "auto");
}

/** @brief Pieces landed for any cause, and for a fault, since b. */
static uint64_t od_landed(const nvn_mirror_check *a, const nvn_mirror_check *b)
{
    uint64_t n = 0;
    for (int k = 0; k < NVN_MIRROR_CAUSES; k++)
        n += a->land[k] - b->land[k];
    return n;
}

/** @brief The memory check's must-be-zero counts are zero. */
static bool od_clean(const nvn_mirror_check *k)
{
    return !k->unresolved && !k->stale_upload && !k->stale_bind && !k->stale_map && !k->dropped_gpu;
}

TEST(nvn_mirror_indirect_arguments_are_readable_after_settle_without_a_fault)
{
    od_env e;
    od_boot(&e);
    if (!T_FIXTURE(e.up)) {
        od_end();
        return;
    }
    uint64_t first = 8 * e.hp;
    CHECK(run_copy(&e.r, e.gpu, e.gpu + first, 64));
    CHECK(nvn_track_pend_any(e.at + first, 20));
    CHECK(nvn_draw_indirect_settle(&e.r, e.at + first, 20));
    CHECK(!nvn_track_pend_any(e.at + first, 20));
    CHECK_EQ(rl_ld32(e.m, e.at + first), 101u);
    CHECK_EQ(rl_ld32(e.m, e.at + first + 16), 105u);
    od_end();
}

/**
 * On demand, the device's write does not reach guest memory when its batch completes: its page is no access, and the
 * CPU's first read of it, with no NVN sync, faults, lands the piece and reads the device's word.
 */
TEST(nvn_mirror_on_demand_a_cpu_read_with_no_sync_gets_the_gpu_write_through_the_trap)
{
    od_env e;
    od_boot(&e);
    if (!T_FIXTURE(e.up)) {
        od_end();
        return;
    }
    CHECK(nvn_mirror_on_demand());
    nvn_mirror_check k0, k1, k2;
    nvn_mirror_check_take(&k0);
    uint64_t p8 = e.at + 8 * e.hp;
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(nvn_track_pend_any(p8, 4));
    nvn_mirror_check_take(&k1);
    CHECK_EQ(k1.registered_bytes - k0.registered_bytes, 256u);
    CHECK_EQ(k1.landed_bytes - k0.landed_bytes, 0u);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 5), 106u);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 63), 164u);
    CHECK(!nvn_track_pend_any(p8, 4));
    nvn_mirror_check_take(&k2);
    CHECK_EQ(k2.landed_bytes - k1.landed_bytes, 256u);
    CHECK_EQ(od_landed(&k2, &k1), 1u);
    CHECK_EQ(k2.land[NVN_LAND_READ] - k1.land[NVN_LAND_READ] + k2.land[NVN_LAND_FAULT] - k1.land[NVN_LAND_FAULT], 1u);
    CHECK(od_clean(&k2));
    CHECK_EQ(k2.inplace, 0u);
    od_end();
}

/**
 * A device write over four adjacent pages leaves them pending with one protection change for the run, not one per
 * page; each page still faults on its first CPU read and reads the device's bytes.
 */
TEST(nvn_mirror_on_demand_a_run_of_pending_pages_takes_one_protection_change)
{
    od_env e;
    od_boot(&e);
    if (!T_FIXTURE(e.up)) {
        od_end();
        return;
    }
    uint64_t words = 4 * e.hp / 4;
    for (uint64_t i = 0; i < words; i++)
        rl_st32(e.m, e.at + 4 * i, 0x1000 + (uint32_t)i);
    uint64_t p8 = e.at + 8 * e.hp;
    uint64_t before = nvn_track_pend_protects();
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, (uint32_t)words));
    uint64_t made = nvn_track_pend_protects() - before;
    t_note("    4 pending pages: %llu protection changes\n", (unsigned long long)made);
    for (uint64_t pg = 0; pg < 4; pg++)
        CHECK(nvn_track_pend_any(p8 + pg * e.hp, 4));
    CHECK_EQ(made, 1u);
    nvn_track_pend_protect(p8, 4 * e.hp);
    CHECK_EQ(nvn_track_pend_protects() - before, 1u);
    CHECK_EQ(rl_ld32(e.m, p8), 0x1001u);
    CHECK_EQ(rl_ld32(e.m, p8 + 3 * e.hp), 0x1001u + 3 * e.hp / 4);
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, (uint32_t)words));
    CHECK_EQ(nvn_track_pend_protects() - before, 2u);
    for (uint64_t pg = 0; pg < 4; pg++) {
        uint64_t w = pg * e.hp / 4 + 7;
        /* run_copy's program writes each word plus one */
        CHECK_EQ(rl_ld32(e.m, p8 + 4 * w), 0x1001u + (uint32_t)w);
        CHECK(!nvn_track_pend_any(p8 + pg * e.hp, 4));
    }
    nvn_mirror_check k;
    nvn_mirror_check_take(&k);
    CHECK(od_clean(&k));
    od_end();
}

/**
 * A device write of a word and a CPU write of another byte of the same page with no sync between: the store faults,
 * the device's bytes land under it, and both survive; the next GPU read of the page sees the CPU's byte.
 */
TEST(nvn_mirror_on_demand_keeps_a_gpu_write_and_a_cpu_write_on_one_page_with_no_sync)
{
    od_env e;
    od_boot(&e);
    if (!T_FIXTURE(e.up)) {
        od_end();
        return;
    }
    nvn_mirror_check k0, k1;
    uint64_t p8 = e.at + 8 * e.hp;
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(nvn_track_pend_any(p8, 4));
    nvn_mirror_check_take(&k0);
    CHECK(!t_write(p8 + 0x800, 0x77).faulted);
    nvn_mirror_check_take(&k1);
    CHECK_EQ(k1.land[NVN_LAND_WRITE] - k0.land[NVN_LAND_WRITE] + k1.land[NVN_LAND_FAULT] - k0.land[NVN_LAND_FAULT], 1u);
    CHECK_EQ(e.m[p8 + 0x800], 0x77u);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 5), 106u);
    CHECK(nvn_track_page_dirty(p8));
    CHECK(run_copy(&e.r, e.gpu + 8 * e.hp + 0x800, e.gpu + 9 * e.hp, 1));
    CHECK_EQ(rl_ld32(e.m, e.at + 9 * e.hp), 0x78u);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 5), 106u);
    nvn_mirror_check_take(&k1);
    CHECK(od_clean(&k1));
    od_end();
}

/**
 * The device's write read again by the device in the next batch, with no CPU access: nothing lands (the mirror is
 * current). Written again by the device before any CPU access, the older piece is superseded, not landed; the CPU's
 * read then gets the newest bytes.
 */
TEST(nvn_mirror_on_demand_downloads_nothing_while_only_the_gpu_reads_its_write)
{
    od_env e;
    od_boot(&e);
    if (!T_FIXTURE(e.up)) {
        od_end();
        return;
    }
    nvn_mirror_check k0, k1, k2, k3;
    uint64_t p8 = e.at + 8 * e.hp, p10 = e.at + 10 * e.hp;
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    nvn_mirror_check_take(&k0);
    CHECK(run_copy(&e.r, e.gpu + 8 * e.hp, e.gpu + 10 * e.hp, 64));
    nvn_mirror_check_take(&k1);
    CHECK_EQ(k1.landed_bytes - k0.landed_bytes, 0u);
    CHECK_EQ(od_landed(&k1, &k0), 0u);
    CHECK(nvn_track_pend_any(p8, 4));
    CHECK(nvn_track_pend_any(p10, 4));
    /* only the page read lands */
    CHECK_EQ(rl_ld32(e.m, p10 + 4 * 5), 107u);
    nvn_mirror_check_take(&k2);
    CHECK_EQ(k2.landed_bytes - k1.landed_bytes, 256u);
    CHECK(nvn_track_pend_any(p8, 4));
    /* new source words reach the device; the device writes page 8 again over its pending piece */
    for (uint32_t i = 0; i < 64; i++)
        rl_st32(e.m, e.at + 4ull * i, 200 + i);
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    nvn_mirror_check_take(&k3);
    CHECK_EQ(k3.superseded_bytes - k2.superseded_bytes, 256u);
    CHECK_EQ(k3.landed_bytes - k2.landed_bytes, 0u);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 5), 206u);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 63), 264u);
    nvn_mirror_check_take(&k3);
    CHECK(od_clean(&k3));
    od_end();
}

/**
 * The memory check counts what it guards against when a test forces it: a collect that arms a pending page without
 * landing it (a read reaches old bytes: unresolved; the upload carries them: stale upload), and a sync that uploads
 * nothing before a bind of a range the CPU wrote (stale bind). With =stop the next sync fails with the first one.
 */
TEST(nvn_mirror_mem_check_counts_forced_violations_and_stops_on_them)
{
    od_env e;
    od_boot(&e);
    if (!T_FIXTURE(e.up)) {
        od_end();
        return;
    }
    nvn_mirror_check k0, k1;
    uint64_t p8 = e.at + 8 * e.hp, p12 = e.at + 12 * e.hp;
    /* a CPU write after the record, before the completion: page 8 is dirty and pending */
    g_race_at = p8 + 0x900;
    g_race_calls = 0;
    g_race_faulted = false;
    CHECK(run_copy_then(&e.r, e.gpu, e.gpu + 8 * e.hp, 64, race_write));
    CHECK(!g_race_faulted);
    CHECK(nvn_track_pend_any(p8, 4) && nvn_track_page_dirty(p8));
    nvn_mirror_check_take(&k0);
    CHECK(od_clean(&k0));
    nvn_mirror_check_force(1, NVN_CHECK_FORCE_SKIP_LAND);
    CHECK(nvn_mirror_sync(&e.r, false) && nvn_vk_flush(&e.r));
    nvn_mirror_check_take(&k1);
    CHECK(k1.stale_upload > k0.stale_upload);
    CHECK(k1.unresolved > k0.unresolved);
    nvn_mirror_check_force(1, 0);
    nvn_mirror_resolve(p8, e.hp);
    CHECK(!nvn_track_pend_any(p8, 4));
    CHECK_EQ(e.m[p8 + 0x900], 0x77u);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 5), 106u);
    /* a CPU write the sync does not upload, then a bind of its range */
    CHECK(!t_write(p12 + 8, 0x55).faulted);
    nvn_mirror_check_force(1, NVN_CHECK_FORCE_SKIP_SYNC);
    CHECK(nvn_mirror_sync(&e.r, false));
    void *buf;
    uint64_t off;
    CHECK(nvn_guest_buffer(p12, 16, &buf, &off));
    nvn_mirror_check_take(&k0);
    CHECK(k0.stale_bind > k1.stale_bind);
    /* with stop, the next sync fails and names the first violation */
    nvn_mirror_check_force(2, 0);
    CHECK(!nvn_mirror_sync(&e.r, false));
    CHECK(strstr(nvn_mirror_failure(), "memory check") != NULL);
    od_end();
}

/** @brief The racing readers: the word each read, the page they read, and the flag that starts them together. */
static struct {
    uint64_t at;
    uint32_t got[8];
    int go;
} od_race;

static void *od_reader(void *arg)
{
    uint32_t k = (uint32_t)(uintptr_t)arg;
    rl_fault_thread_init();
    while (!__atomic_load_n(&od_race.go, __ATOMIC_ACQUIRE))
        ;
    od_race.got[k] = rl_ld32(t_mem(), od_race.at + 4 * (k % 64));
    return NULL;
}

/**
 * Threads that touch a pending page at once all fault; one lands it while the page is moved aside, the rest wait for
 * its claim, and every one reads the device's word (none the old bytes, none a half-landed page).
 */
TEST(nvn_mirror_on_demand_racing_readers_of_a_pending_page_all_read_the_gpu_write)
{
    od_env e;
    od_boot(&e);
    if (!T_FIXTURE(e.up)) {
        od_end();
        return;
    }
    for (int round = 0; round < 8; round++) {
        uint64_t page = e.at + (uint64_t)(8 + round) * e.hp;
        CHECK(run_copy(&e.r, e.gpu, e.gpu + (uint64_t)(8 + round) * e.hp, 64));
        CHECK(nvn_track_pend_any(page, 4));
        od_race.at = page;
        od_race.go = 0;
        pthread_t th[8];
        for (uintptr_t k = 0; k < 8; k++)
            CHECK(pthread_create(&th[k], NULL, od_reader, (void *)k) == 0);
        __atomic_store_n(&od_race.go, 1, __ATOMIC_RELEASE);
        for (int k = 0; k < 8; k++)
            pthread_join(th[k], NULL);
        for (uint32_t k = 0; k < 8; k++)
            CHECK_EQ(od_race.got[k], 101u + k);
    }
    nvn_mirror_check k1;
    nvn_mirror_check_take(&k1);
    CHECK(od_clean(&k1));
    CHECK_EQ(k1.inplace, 0u);
    od_end();
}

/**
 * A guest permission change over a pending page (svcSetMemoryPermission to read only and back, through the svc path)
 * lands the device's bytes before it changes the page's protection, so the CPU's read after it gets them, not the
 * guest's old bytes; with the landing forced off the memory check counts the change and the stale read.
 */
TEST(nvn_mirror_on_demand_a_permission_change_over_a_pending_page_lands_it_first)
{
    od_env e;
    od_boot(&e);
    if (!T_FIXTURE(e.up)) {
        od_end();
        return;
    }
    nvn_mirror_check k0, k1;
    uint64_t p8 = e.at + 8 * e.hp, p9 = e.at + 9 * e.hp;
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(nvn_track_pend_any(p8, 4));
    nvn_mirror_check_take(&k0);
    CHECK_EQ(t_svc(e.c, SVC_SET_MEMORY_PERMISSION, p8, e.hp, HOS_PERM_R, 0, 0, 0), 0u);
    CHECK(!nvn_track_pend_any(p8, 4));
    nvn_mirror_check_take(&k1);
    CHECK_EQ(k1.land[NVN_LAND_MAP] - k0.land[NVN_LAND_MAP], 1u);
    CHECK_EQ(k1.landed_bytes - k0.landed_bytes, 256u);
    CHECK_EQ(t_svc(e.c, SVC_SET_MEMORY_PERMISSION, p8, e.hp, HOS_PERM_RW, 0, 0, 0), 0u);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 5), 106u);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 63), 164u);
    nvn_mirror_check_take(&k1);
    CHECK(od_clean(&k1));
    CHECK_EQ(k1.inplace, 0u);
    /* forced: the change leaves the page pending, so its protection is the map's and a read reaches old bytes */
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 9 * e.hp, 64));
    CHECK(nvn_track_pend_any(p9, 4));
    nvn_mirror_check_force(1, NVN_CHECK_FORCE_SKIP_LAND);
    CHECK_EQ(t_svc(e.c, SVC_SET_MEMORY_PERMISSION, p9, e.hp, HOS_PERM_R, 0, 0, 0), 0u);
    nvn_mirror_check_take(&k1);
    CHECK(k1.stale_map > k0.stale_map);
    CHECK(k1.unresolved > k0.unresolved);
    nvn_mirror_check_force(1, 0);
    CHECK_EQ(t_svc(e.c, SVC_SET_MEMORY_PERMISSION, p9, e.hp, HOS_PERM_RW, 0, 0, 0), 0u);
    nvn_mirror_resolve(p9, e.hp);
    od_end();
}

/**
 * svcMapMemory aliases a pending page at a stack-region address: the alias reads the device's bytes (the source
 * lands before the kernel copies it and makes it inaccessible), and after svcUnmapMemory the source reads them too.
 */
TEST(nvn_mirror_on_demand_a_map_memory_alias_of_a_pending_page_reads_the_gpu_write)
{
    od_env e;
    od_boot(&e);
    if (!T_FIXTURE(e.up)) {
        od_end();
        return;
    }
    nvn_mirror_check k0, k1;
    uint64_t p8 = e.at + 8 * e.hp, alias = hos.lay.stack_start + 0x100000;
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(nvn_track_pend_any(p8, 4));
    nvn_mirror_check_take(&k0);
    CHECK_EQ(t_svc(e.c, SVC_MAP_MEMORY, alias, p8, e.hp, 0, 0, 0), 0u);
    CHECK(!nvn_track_pend_any(p8, 4));
    CHECK_EQ(rl_ld32(e.m, alias + 4 * 5), 106u);
    CHECK_EQ(rl_ld32(e.m, alias + 4 * 63), 164u);
    CHECK_EQ(t_svc(e.c, SVC_UNMAP_MEMORY, alias, p8, e.hp, 0, 0, 0), 0u);
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 5), 106u);
    nvn_mirror_check_take(&k1);
    CHECK_EQ(k1.landed_bytes - k0.landed_bytes, 256u);
    CHECK_EQ(k1.dropped_bytes - k0.dropped_bytes, 0u);
    CHECK(od_clean(&k1));
    od_end();
}

/**
 * An unmap of a pending page (the heap shrunk to nothing under the pool) drops its piece: no fault, nothing lands,
 * the bytes counted as dropped, and the page no longer pending.
 */
TEST(nvn_mirror_on_demand_an_unmap_of_a_pending_page_drops_its_piece_without_a_fault)
{
    od_env e;
    od_boot(&e);
    if (!T_FIXTURE(e.up)) {
        od_end();
        return;
    }
    nvn_mirror_check k0, k1;
    uint64_t p8 = e.at + 8 * e.hp;
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(nvn_track_pend_any(p8, 4));
    nvn_mirror_check_take(&k0);
    CHECK_EQ(t_svc(e.c, SVC_SET_HEAP_SIZE, 0, 0, 0, 0, 0, 0), 0u);
    CHECK(!nvn_track_pend_any(p8, 4));
    nvn_mirror_check_take(&k1);
    CHECK_EQ(k1.dropped_bytes - k0.dropped_bytes, 256u);
    CHECK_EQ(k1.landed_bytes - k0.landed_bytes, 0u);
    CHECK_EQ(od_landed(&k1, &k0), 0u);
    CHECK(od_clean(&k1));
    od_end();
}

/**
 * @brief Records into the command buffer at cb (memory at cmd), as lifted code calls them: a ClearTexture of tex's
 * region at region to the color at color when dst is 0, else a CopyTextureToBuffer of the region to GPU address dst
 * (tight rows); then replays it.
 */
static void texture_op(rl_ctx *c, uint64_t cb, uint64_t cmd, uint64_t queue, uint64_t tex, uint64_t region,
                       uint64_t color, uint64_t dst)
{
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, cmd, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, cmd, 0, 0x4000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    if (dst) {
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCopyRowStride, cb, 0, 0, 0), RET);
        c->x[4] = dst;
        c->x[5] = 0;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyTextureToBuffer, cb, tex, 0, region), RET);
    } else {
        c->x[4] = color;
        c->x[5] = 0xf;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferClearTexture, cb, tex, 0, region), RET);
    }
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    const nvn_cmdset *s = nvn_cmdset_of(c->x[0]);
    CHECK(s != NULL);
    if (s) {
        CHECK_EQ(nvn_vk_run(c, t_mem(), queue, s), RL_OK);
        CHECK(nvn_vk_settle());
    }
}

/**
 * @brief A pool made after the last sync (no draw or dispatch since) whose first GPU work is a CopyTextureToBuffer
 * into it: the copy's rows reach guest memory, the bytes around them keep the guest's, and no readback piece is kept
 * whole or counted as a dropped device write. od: with on-demand landing.
 */
static void copy_into_a_pool_made_since_the_last_sync(bool od)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    bool up = T_FIXTURE(have_device());
    if (!up) {
        rl_settings_set("nvn.memory", "auto");
        return;
    }
    nvn_mirror_on_demand_force(od);
    nvn_mirror_check_force(1, 0);
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint8_t *m = t_mem();
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp), dat = at + 16 * hp;
    uint64_t tpool = heap + 0x100, dpool = heap + 0x180, tex = heap + 0x3000, region = heap + 0x600;
    uint64_t color = heap + 0x680, cb = heap + 0x400, cmd = heap + 0x8000, queue = heap + 0x800;
    CHECK(nvn_pool_make(tpool, at, 16 * hp, 0));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 16, .height = 8, .depth = 1, .levels = 1,
                       .swizzle = { 2, 3, 4, 5 }, .pool = tpool, .offset = 0 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    nvn_region rg = { 0, 0, 0, 16, 8, 1 };
    memcpy(m + region, &rg, sizeof rg);
    const float rgba[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
    memcpy(m + color, rgba, sizeof rgba);
    texture_op(c, cb, cmd, queue, tex, region, color, 0);
    /* the guest's bytes under the new pool, then the pool: no sync runs between it and the copy */
    memset(m + dat, 0xee, 4 * hp);
    CHECK(nvn_pool_make(dpool, dat, 4 * hp, 0));
    uint64_t gpu = nvn_pool_gpu(dpool);
    nvn_mirror_check k0, k1;
    nvn_mirror_check_take(&k0);
    texture_op(c, cb, cmd, queue, tex, region, 0, gpu + 0x100);
    static const uint8_t red[4] = { 0xff, 0x00, 0x00, 0xff };
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < 16 * 8 * 4; i++)
        wrong += m[dat + 0x100 + i] != red[i % 4];
    CHECK_EQ(wrong, 0u);
    CHECK_EQ(m[dat + 0xff], 0xeeu);
    CHECK_EQ(m[dat + 0x100 + 16 * 8 * 4], 0xeeu);
    CHECK_EQ(m[dat + 3 * hp], 0xeeu);
    nvn_mirror_check_take(&k1);
    CHECK_EQ(k1.kept - k0.kept, 0u);
    CHECK_EQ(k1.dropped_gpu - k0.dropped_gpu, 0u);
    CHECK_EQ(k1.stale_bind - k0.stale_bind, 0u);
    nvn_mirror_check_force(-1, 0);
    nvn_mirror_on_demand_force(-1);
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_mirror_a_texture_copy_into_a_pool_made_since_the_last_sync_reaches_the_guest)
{
    copy_into_a_pool_made_since_the_last_sync(false);
}

TEST(nvn_mirror_on_demand_a_texture_copy_into_a_pool_made_since_the_last_sync_reaches_the_guest)
{
    copy_into_a_pool_made_since_the_last_sync(true);
}

/*
 * On demand, a pending piece with no base keeps the guest's bytes when it lands: the memory check counts it as a
 * dropped device write, as the eager landing does, and names it in its first violation.
 */
TEST(nvn_mirror_on_demand_mem_check_counts_a_piece_kept_whole_as_a_dropped_write)
{
    od_env e;
    od_boot(&e);
    if (!T_FIXTURE(e.up)) {
        od_end();
        return;
    }
    nvn_mirror_check_force(1, NVN_CHECK_FORCE_NO_BASE);
    nvn_mirror_check k0, k1;
    nvn_mirror_check_take(&k0);
    uint64_t p8 = e.at + 8 * e.hp;
    CHECK(run_copy(&e.r, e.gpu, e.gpu + 8 * e.hp, 64));
    CHECK(nvn_track_pend_any(p8, 4));
    /* the read lands the piece: kept whole, the guest's zeros stay */
    CHECK_EQ(rl_ld32(e.m, p8 + 4 * 5), 0u);
    nvn_mirror_check_take(&k1);
    CHECK_EQ(k1.kept - k0.kept, 1u);
    CHECK_EQ(k1.dropped_gpu - k0.dropped_gpu, 1u);
    CHECK(strstr(nvn_mirror_check_first(), "dropped") != NULL);
    od_end();
}


/** @brief The commands that write pool memory, for nvn_mirror_every_write_into_a_new_pool_reaches_the_cpu. */
enum { GW_CLEAR_BUFFER, GW_UPDATE_UNIFORM, GW_COPY_BUFFER, GW_COPY_TEXTURE, GW_KINDS };
static const char *const gw_kind[GW_KINDS] = { "ClearBuffer", "UpdateUniformBuffer", "CopyBufferToBuffer",
                                               "CopyTextureToBuffer" };
/**
 * @brief What comes while the write's readback is recorded and has not landed: nothing; a guest permission change of
 * the pool's pages to read only (the CPU then reads them so, and they go back to read and write); the heap shrunk to
 * nothing under the pool.
 */
enum { GW_PLAIN, GW_READ_ONLY, GW_UNMAP, GW_WAYS };
static const char *const gw_way[GW_WAYS] = { "plain", "read only before landing", "unmap before landing" };

/** @brief The change gw_change makes once armed: its context, range and way, and whether it ran and succeeded. */
static struct gw_state {
    rl_ctx *c;
    uint64_t at, size;
    int way;
    bool armed, busy, done;
} gw;

/**
 * @brief The landing hook (nvn_mirror_apply_hook): once armed, at the first landing of a readback with segments, the
 * guest change of gw.way, through the svc path, before any byte of it lands. The replay's thread or the landing thread
 * may land it: one takes the arming, and the other waits until the change is made (busy) before it lands; the
 * change's own svc may land the readback, so gw_case also waits for busy before it reads gw.done.
 */
static void gw_change(void)
{
    if (!nvn_mirror_lands())
        return;
    if (!__atomic_exchange_n(&gw.armed, false, __ATOMIC_ACQ_REL)) {
        while (__atomic_load_n(&gw.busy, __ATOMIC_ACQUIRE))
            rl_host_yield();
        return;
    }
    if (gw.way == GW_READ_ONLY)
        gw.done = t_svc(gw.c, SVC_SET_MEMORY_PERMISSION, gw.at, gw.size, HOS_PERM_R, 0, 0, 0) == 0;
    else if (gw.way == GW_UNMAP)
        gw.done = t_svc(gw.c, SVC_SET_HEAP_SIZE, 0, 0, 0, 0, 0, 0) == 0;
    __atomic_store_n(&gw.busy, false, __ATOMIC_RELEASE);
}

/**
 * @brief One case: a fresh heap range with mirrors (od: on demand) and the memory check on; a pool made since the last sync
 * whose guest bytes are 0xee; the command kind writes len bytes at offset 0x100 of it, recorded and replayed as
 * lifted code calls it, with way coming before the readback lands; then, with no NVN sync but the batch's own
 * completion, the CPU reads the bytes. They are the command's, the bytes around them stay the guest's, and the memory
 * check's must-be-zero counts and the pieces kept whole do not move; under an unmap the pieces are counted as dropped
 * instead and nothing lands.
 */
static void gw_case(rl_ctx *c, int kind, bool od, int way)
{
    uint64_t offset = (kind * GW_WAYS + way) * 0x400000ull;
    uint64_t heap = t_heap(c, offset + 0x400000), hp = hos.vm.host_page;
    CHECK(heap != 0);
    heap += offset;
    uint8_t *m = t_mem();
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp), dat = at + 16 * hp;
    uint64_t tpool = heap + 0x100, dpool = heap + 0x180, tex = heap + 0x3000, region = heap + 0x600;
    uint64_t color = heap + 0x680, cb = heap + 0x400, cmd = heap + 0x8000, queue = heap + 0x800, data = heap + 0x2000;
    uint8_t want[512];
    uint32_t len = 256;
    if (kind == GW_COPY_TEXTURE) {
        CHECK(nvn_pool_make(tpool, at, 16 * hp, 0));
        nvn_tex_desc d = { .target = 1, .format = 37, .width = 16, .height = 8, .depth = 1, .levels = 1,
                           .swizzle = { 2, 3, 4, 5 }, .pool = tpool, .offset = 0 };
        CHECK(nvn_tex_layout(&d));
        CHECK(nvn_texture_record(tex, &d, NULL));
        nvn_region rg = { 0, 0, 0, 16, 8, 1 };
        memcpy(m + region, &rg, sizeof rg);
        const float rgba[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
        memcpy(m + color, rgba, sizeof rgba);
        texture_op(c, cb, cmd, queue, tex, region, color, 0);
        len = 16 * 8 * 4;
        for (uint32_t i = 0; i < len; i++)
            want[i] = (uint8_t)(i % 4 == 1 || i % 4 == 2 ? 0x00 : 0xff);
    }
    for (uint32_t i = 0; i < 256; i++) {
        m[data + i] = (uint8_t)(7 * i + 1);
        if (kind == GW_CLEAR_BUFFER)
            want[i] = (uint8_t)(0xa1b2c3d4u >> (8 * (i % 4)));
        else if (kind != GW_COPY_TEXTURE)
            want[i] = (uint8_t)(7 * i + 1);
    }
    /* the guest's bytes under the new pool (the copy's source at 0x800 of it), then the pool: no sync since */
    memset(m + dat, 0xee, 4 * hp);
    memcpy(m + dat + 0x800, m + data, 256);
    CHECK(nvn_pool_make(dpool, dat, 4 * hp, 0));
    uint64_t gpu = nvn_pool_gpu(dpool);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, cb, cmd, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, cb, cmd, 0, 0x4000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, cb, 0, 0, 0), RET);
    if (kind == GW_CLEAR_BUFFER) {
        CHECK_EQ(call(c, nvnh_nvnCommandBufferClearBuffer, cb, gpu + 0x100, len, 0xa1b2c3d4u), RET);
    } else if (kind == GW_UPDATE_UNIFORM) {
        c->x[4] = len;
        c->x[5] = data;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferUpdateUniformBuffer, cb, gpu, 0x1000, 0x100), RET);
    } else if (kind == GW_COPY_BUFFER) {
        CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyBufferToBuffer, cb, gpu + 0x800, gpu + 0x100, len), RET);
    } else {
        CHECK_EQ(call(c, nvnh_nvnCommandBufferSetCopyRowStride, cb, 0, 0, 0), RET);
        c->x[4] = gpu + 0x100;
        c->x[5] = 0;
        CHECK_EQ(call(c, nvnh_nvnCommandBufferCopyTextureToBuffer, cb, tex, 0, region), RET);
    }
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);
    const nvn_cmdset *s = nvn_cmdset_of(c->x[0]);
    CHECK(s != NULL);
    nvn_mirror_check k0, k1;
    nvn_mirror_check_take(&k0);
    gw = (struct gw_state){ .c = c, .at = dat, .size = 4 * hp, .way = way, .armed = way != GW_PLAIN };
    gw.busy = gw.armed;
    nvn_mirror_apply_hook(gw_change);
    if (s) {
        CHECK_EQ(nvn_vk_run(c, t_mem(), queue, s), RL_OK);
        CHECK(nvn_vk_settle());
    }
    nvn_mirror_apply_hook(NULL);
    while (!__atomic_load_n(&gw.armed, __ATOMIC_ACQUIRE) && __atomic_load_n(&gw.busy, __ATOMIC_ACQUIRE))
        rl_host_yield();
    /* a CPU copy writes guest memory itself: no readback, nothing comes between */
    CHECK(gw.done == (way != GW_PLAIN && kind != GW_COPY_BUFFER));
    if (way != GW_UNMAP) {
        uint32_t wrong = 0;
        for (uint32_t i = 0; i < len; i++)
            wrong += m[dat + 0x100 + i] != want[i];
        CHECK_EQ(wrong, 0u);
        CHECK_EQ(m[dat + 0xff], 0xeeu);
        CHECK_EQ(m[dat + 0x100 + len], 0xeeu);
        CHECK_EQ(m[dat + 3 * hp], 0xeeu);
        if (wrong)
            t_note("  %s, %s, %s: %u of %u bytes are not the command's\n", gw_kind[kind], od ? "on demand" : "eager",
                   gw_way[way], wrong, len);
    }
    if (way == GW_READ_ONLY && gw.done)
        CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, dat, 4 * hp, HOS_PERM_RW, 0, 0, 0), 0u);
    nvn_mirror_check_take(&k1);
    CHECK_EQ(k1.unresolved - k0.unresolved, 0u);
    CHECK_EQ(k1.stale_upload - k0.stale_upload, 0u);
    CHECK_EQ(k1.stale_bind - k0.stale_bind, 0u);
    CHECK_EQ(k1.stale_map - k0.stale_map, 0u);
    CHECK_EQ(k1.dropped_gpu - k0.dropped_gpu, 0u);
    CHECK_EQ(k1.kept - k0.kept, 0u);
    if (gw.done) {
        CHECK_EQ(k1.map_early - k0.map_early, way == GW_READ_ONLY ? 1u : 0u);
        CHECK_EQ(k1.dropped_bytes - k0.dropped_bytes, way == GW_UNMAP ? len : 0u);
    }
    if (way == GW_UNMAP && gw.done)
        CHECK_EQ(k1.landed_bytes - k0.landed_bytes, 0u);
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, dpool, 0, 0, 0), RET);
    if (kind == GW_COPY_TEXTURE) {
        CHECK_EQ(call(c, nvnh_nvnTextureFinalize, tex, 0, 0, 0), RET);
        CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, tpool, 0, 0, 0), RET);
    }
}

static void gw_mode(bool od)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    if (!T_FIXTURE(have_device()))
        return;
    nvn_mirror_on_demand_force(od);
    nvn_mirror_check_force(1, 0);
    nvn_mirror_keep_force(0);
    for (int kind = 0; kind < GW_KINDS; kind++)
        for (int way = 0; way < GW_WAYS; way++) {
            t_note("  %s, %s, %s\n", gw_kind[kind], od ? "on demand" : "eager", gw_way[way]);
            gw_case(c, kind, od, way);
            if (t_stopped())
                return;
        }
}

/**
 * Every command that writes pool memory (a ClearBuffer fill and an UpdateUniformBuffer write on the device, a
 * CopyBufferToBuffer on the CPU, a CopyTextureToBuffer on the device) into a pool made since the last sync reaches
 * the CPU with no NVN sync of its own, eager and on demand; a guest permission change that comes after the device
 * wrote and before the readback landed lands it first, so the CPU reads the device's bytes through the read-only
 * pages; an unmap then drops the pieces, counted. The memory check counts nothing. Each landing mode runs in a process of
 * its own (forked before any boot), as the landing mode is fixed with a process's first mirror.
 */
TEST(nvn_mirror_every_write_into_a_new_pool_reaches_the_cpu)
{
    for (int od = 0; od < 2; od++) {
        CHECK_EQ(fflush(stdout), 0);
        CHECK_EQ(fflush(stderr), 0);
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (pid == 0) {
            gw_mode(od != 0);
            fflush(stdout);
            fflush(stderr);
            _exit(t_result());
        }
        int st = 0;
        CHECK(waitpid(pid, &st, 0) == pid);
        T_CHECK_CHILD(st, od ? "on demand mirror" : "eager mirror");
    }
}

/** @brief A pool of 32 host pages mirrored and tracked by write marks, words 0..15 of page 0 set to 0x9000 + i. */
static bool marks_pool(rl_ctx **c, uint8_t **m, uint64_t *at, uint64_t *gpu, replay *r, uint64_t slot)
{
    *c = t_boot(NULL);
    if (rl_settings_set("nvn.memory", "mirror") != RL_SETTING_OK)
        return false;
    nvn_mirror_marks_force(1);
    nvn_mirror_on_demand_force(0);
    uint64_t heap = t_heap(*c, 0x400000), hp = hos.vm.host_page, pool = heap + slot;
    *at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    *m = t_mem();
    for (uint32_t i = 0; i < 16; i++)
        guest_st32(*m, *at + 4ull * i, 0x9000 + i);
    if (!nvn_pool_make(pool, *at, 32 * hp, 0))
        return false;
    *gpu = nvn_pool_gpu(pool);
    nvn_mirror_take();
    memset(r, 0, sizeof *r);
    r->c = *c;
    r->mem = *m;
    return true;
}

static void marks_done(void)
{
    nvn_mirror_marks_force(0);
    nvn_mirror_on_demand_force(-1);
    rl_settings_set("nvn.memory", "auto");
}

TEST(nvn_mirror_glyph_written_after_submit_reaches_the_image_before_the_next_take)
{
    if (!T_FIXTURE(have_device())) {
        return;
    }
    rl_ctx *c;
    uint8_t *m;
    uint64_t at, gpu;
    replay r;
    CHECK(marks_pool(&c, &m, &at, &gpu, &r, 0x200));
    uint64_t heap = t_heap(c, 0x400000), tex = heap + 0x500;
    nvn_tex_desc d = { .target = 1, .format = 1, .width = 128, .height = 128, .depth = 1, .levels = 1,
                       .swizzle = { 2, 3, 4, 5 }, .pool = heap + 0x200 };
    CHECK(nvn_tex_layout(&d) && nvn_texture_record(tex, &d, NULL));
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v && nvn_vk_refresh(&r, v) && nvn_vk_flush(&r));
    /* Replay sees a later CPU store while processing an earlier submit. The watch and the guest hash
     * see the new glyph, but the submit's mirror take predates it. */
    nvn_mirror_take();
    CHECK(!t_write(at + 200, 0x57).faulted);
    CHECK(nvn_vk_refresh(&r, v) && nvn_vk_flush(&r));
    nvn_mirror_take();
    g.presents++;
    CHECK(nvn_vk_refresh(&r, v) && nvn_vk_store_plain(&r, v) && nvn_vk_flush(&r));
    CHECK_EQ(m[at + 200], 0x57u);
    marks_done();
}

/** A discarded kept mirror leaves the lookup table immediately, but an upload to it in the open batch still runs. */
TEST(nvn_a_kept_mirror_discarded_under_a_recorded_upload_goes_after_the_batch)
{
    if (!T_FIXTURE(have_device())) {
        return;
    }
    rl_ctx *c;
    uint8_t *m;
    uint64_t at, gpu;
    replay r;
    CHECK(marks_pool(&c, &m, &at, &gpu, &r, 0x200));
    uint64_t pool = t_heap(c, 0x400000) + 0x200;
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, m);
    CHECK(nvn_mirror_guest(at, 4));
    CHECK(nvn_mirror_sync(&r, false));
    CHECK(nvn_vk_recording());
    uint32_t waiting = nvn_vk_late_count();
    uint64_t freed = nvn_vk_late_freed();
    CHECK_EQ(rl_vm_set(&hos.vm, at, 32 * hos.vm.host_page, RL_VM_RW, rl_vm_query(&hos.vm, at).tag, RL_VM_DISCARD), 0);
    CHECK(!nvn_mirror_guest(at, 4));
    CHECK(!nvn_gpu_mapped(gpu, 4));
    CHECK_EQ(nvn_vk_late_count(), waiting + 1);
    CHECK_EQ(nvn_vk_late_freed(), freed);
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_vk_settle());
    nvn_vk_late_drain();
    CHECK_EQ(nvn_vk_late_count(), waiting);
    CHECK_EQ(nvn_vk_late_freed(), freed + 1);
    marks_done();
}

/**
 * A mirror tracked by write marks: a CPU write after a sync arms nothing and faults nothing, and reaches the device at
 * the next take (a queue submit) before the dispatch recorded after it reads it; a write of the layer's own
 * (nvn_wrote) reaches it with no take. The device's words land in guest memory when the batch completes, before the
 * CPU reads them, and the landed page is not taken for a CPU write.
 */
TEST(nvn_mirror_by_marks_takes_cpu_writes_at_the_submit_and_lands_gpu_writes_before_a_read)
{
    rl_ctx *c;
    uint8_t *m;
    uint64_t at, gpu, hp;
    replay r;
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    CHECK(marks_pool(&c, &m, &at, &gpu, &r, 0x200));
    hp = hos.vm.host_page;
    CHECK(run_copy(&r, gpu, gpu + 4 * hp, 16));
    CHECK_EQ(rl_ld32(m, at + 4 * hp + 4 * 3), 0x9004u);
    CHECK(!nvn_track_page_dirty(at + 4 * hp));
    /* the CPU writes word 5 after the sync: a store that does not fault, taken at the submit */
    uint64_t takes = nvn_mirror_takes();
    t_probe w = t_write(at + 4 * 5, 0x41);
    CHECK(!w.faulted);
    CHECK(nvn_track_page_dirty(at));
    nvn_mirror_take();
    CHECK_EQ(nvn_mirror_takes(), takes + 1);
    CHECK(run_copy(&r, gpu, gpu + 4 * hp, 16));
    CHECK_EQ(rl_ld32(m, at + 4 * hp + 4 * 5), 0x9042u);
    CHECK_EQ(rl_ld32(m, at + 4 * hp + 4 * 6), 0x9007u);
    CHECK(!nvn_track_page_dirty(at));
    /* a write of the layer's own reaches the device with no take */
    nvn_st32(nvn_guest(m), at + 4 * 7, 0x123);
    CHECK(run_copy(&r, gpu, gpu + 4 * hp, 16));
    CHECK_EQ(rl_ld32(m, at + 4 * hp + 4 * 7), 0x124u);
    /* the device's words are in guest memory as the batch's submit returns, and the copy back is not a CPU write */
    CHECK(run_copy(&r, gpu + 4 * hp, gpu + 6 * hp, 16));
    CHECK_EQ(rl_ld32(m, at + 6 * hp + 4 * 7), 0x125u);
    CHECK(!nvn_track_page_dirty(at + 6 * hp));
    marks_done();
}

/** @brief A marked CPU store of 0x77 to g_race_at, as lifted code makes it (t_write), once; noted if it faulted. */
static void race_marked(void)
{
    if (g_race_calls++)
        return;
    g_race_faulted = t_write(g_race_at, 0x77).faulted;
}

static void note_page_race_marked(void)
{
    nvn_mirror_written(g_page20, hos.vm.host_page);
    race_marked();
}

/**
 * A mirror tracked by write marks, where no fault copies a unit before its first CPU write: a CPU write and a GPU write
 * on one page merge exactly by byte, against the bytes the upload sent (a page uploaded with data), the zeros of a
 * page a fresh upload passed over, and a page the CPU wrote and the submit took; also with the CPU write made after
 * the readback was recorded. No piece is kept whole.
 */
TEST(nvn_mirror_by_marks_merges_a_cpu_and_a_gpu_write_on_one_page_exactly)
{
    rl_ctx *c;
    uint8_t *m;
    uint64_t at, gpu, hp;
    replay r;
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    CHECK(marks_pool(&c, &m, &at, &gpu, &r, 0x240));
    hp = hos.vm.host_page;
    for (uint64_t i = 0; i < hp; i += 8) {
        rl_st64(m, at + 20 * hp + i, 0x0101010101010101ull);
        rl_dirty_mark(at + 20 * hp + i, 8);
    }
    nvn_mirror_take();
    CHECK(run_copy(&r, gpu, gpu + 4 * hp, 16));
    uint64_t base[3] = { 0 }, gain[3];
    merge_gain(base, gain);
    /* page 20 (uploaded with data), page 24 (zero, passed over by the fresh upload), page 0 (written and taken) */
    uint64_t pages[3] = { 20, 24, 0 };
    for (int k = 0; k < 3; k++) {
        uint64_t p = at + pages[k] * hp;
        if (pages[k] == 0) {
            t_write(at + 0x900, 0x33);
            nvn_mirror_take();
        }
        CHECK(pages[k] == 0 || !nvn_track_page_dirty(p));
        g_race_at = p + 0x800;
        g_race_calls = 0;
        g_race_faulted = false;
        g_page20 = gpu + pages[k] * hp;
        uint8_t before = m[p + 0x801];
        /* the device writes words 0..15 of page 0 plus one over word 0 of the page; the CPU byte 0x800 meanwhile */
        CHECK(run_copy_then(&r, gpu, gpu + pages[k] * hp + (pages[k] ? 0 : 0x40), 1, note_page_race_marked));
        CHECK_EQ(g_race_calls, 1u);
        CHECK(!g_race_faulted);
        CHECK_EQ(rl_ld32(m, p + (pages[k] ? 0 : 0x40)), 0x9001u);
        CHECK_EQ(m[p + 0x800], 0x77u);
        CHECK_EQ(m[p + 0x801], before);
        if (pages[k] == 0)
            CHECK_EQ(m[at + 0x900], 0x33u);
        merge_gain(base, gain);
        CHECK_EQ(gain[0], 1u);
        CHECK_EQ(gain[1], 0u);
        CHECK_EQ(gain[2], 0u);
        nvn_mirror_take();
    }
    /* after the readback was recorded: on page 28, a byte beside the word the device writes */
    uint64_t p28 = at + 28 * hp;
    g_race_at = p28 + 0x10;
    g_race_calls = 0;
    nvn_mirror_apply_hook(race_marked);
    CHECK(run_copy(&r, gpu, gpu + 28 * hp, 1));
    nvn_mirror_apply_hook(NULL);
    CHECK(g_race_calls >= 1 && !g_race_faulted);
    CHECK_EQ(rl_ld32(m, p28), 0x9001u);
    CHECK_EQ(m[p28 + 0x10], 0x77u);
    merge_gain(base, gain);
    CHECK_EQ(gain[2], 0u);
    /* the guest's byte goes to the device at the next take: copied from page 28 it arrives */
    nvn_mirror_take();
    CHECK(run_copy(&r, gpu + 28 * hp + 0x10, gpu + 29 * hp, 1));
    CHECK_EQ(m[at + 29 * hp], 0x78u);
    marks_done();
}

/**
 * The pages a take found written, apart from each other, go to the device in one copy command with a region each, and
 * every one arrives before the dispatch recorded after the sync reads it.
 */
TEST(nvn_mirror_by_marks_uploads_a_takes_pages_in_one_copy_command)
{
    rl_ctx *c;
    uint8_t *m;
    uint64_t at, gpu, hp;
    replay r;
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    CHECK(marks_pool(&c, &m, &at, &gpu, &r, 0x280));
    hp = hos.vm.host_page;
    CHECK(run_copy(&r, gpu, gpu + 30 * hp, 1));
    for (uint32_t k = 0; k < 5; k++)
        guest_st32(m, at + (2 + 4 * k) * hp, 0x700 + k);
    nvn_mirror_take();
    uint64_t before = nvn_vk_calls[VKG_vkCmdCopyBuffer];
    nvn_vk_count_on = 1;
    CHECK(nvn_mirror_sync(&r, false));
    nvn_vk_count_on = 0;
    CHECK_EQ(nvn_vk_calls[VKG_vkCmdCopyBuffer] - before, 1u);
    for (uint32_t k = 0; k < 5; k++) {
        CHECK(run_copy(&r, gpu + (2 + 4 * k) * hp, gpu + 31 * hp, 1));
        CHECK_EQ(rl_ld32(m, at + 31 * hp), 0x701u + k);
    }
    marks_done();
}

/**
 * A watch over pages of a mirror tracked by write marks (a texture's, armed while idle) that is released, or that a
 * CPU write faults open, leaves the pages clean: no upload follows for the opening, and the write itself, found from
 * its mark at the take, reaches the device.
 */
TEST(nvn_mirror_by_marks_a_watch_opened_over_its_pages_dirties_nothing)
{
    rl_ctx *c;
    uint8_t *m;
    uint64_t at, gpu, hp;
    replay r;
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    CHECK(marks_pool(&c, &m, &at, &gpu, &r, 0x2c0));
    hp = hos.vm.host_page;
    CHECK(run_copy(&r, gpu, gpu + 30 * hp, 1));
    uint64_t up0, down, syncs, read, marked, up1;
    nvn_mirror_stats(&up0, &down, &syncs, &read, &marked);
    nvn_watch w;
    CHECK(nvn_watch_start(&w, at + 8 * hp, 4 * hp));
    nvn_watch_release(at + 8 * hp, 4 * hp);
    CHECK(!nvn_track_page_dirty(at + 8 * hp));
    CHECK(nvn_mirror_sync(&r, false));
    nvn_mirror_stats(&up1, &down, &syncs, &read, &marked);
    CHECK_EQ(up1 - up0, 0u);
    /* armed again, then a CPU store faults it open: only the page written goes up, after the take */
    CHECK(nvn_watch_start(&w, at + 8 * hp, 4 * hp));
    CHECK(t_write(at + 9 * hp + 0x10, 0x55).faulted == false);
    CHECK(nvn_watch_cpu_changed(&w));
    nvn_mirror_take();
    CHECK(run_copy(&r, gpu + 9 * hp + 0x10, gpu + 31 * hp, 1));
    CHECK_EQ(m[at + 31 * hp], 0x56u);
    nvn_mirror_stats(&up0, &down, &syncs, &read, &marked);
    CHECK(up0 - up1 >= 1 && up0 - up1 <= hp);
    nvn_watch_release(at + 8 * hp, 4 * hp);
    marks_done();
}

/**
 * A readback that lands on a run of pages an exact watch has armed (an image the GPU writes, watched for CPU writes)
 * moves the run aside once, not a page at a time: the device's words arrive on every page, the watch sees no CPU
 * write, and the pages stay armed, so a CPU write after it is seen.
 */
TEST(nvn_mirror_readback_lands_a_run_of_armed_pages_with_one_move)
{
    rl_ctx *c;
    uint8_t *m;
    uint64_t at, gpu, hp;
    replay r;
    bool up = T_FIXTURE(have_device());
    if (!up)
        return;
    CHECK(marks_pool(&c, &m, &at, &gpu, &r, 0x300));
    hp = hos.vm.host_page;
    uint32_t words = (uint32_t)(8 * hp / 4);
    for (uint32_t i = 0; i < words; i++)
        guest_st32(m, at + 4ull * i, 0x3000 + i);
    nvn_mirror_take();
    CHECK(run_copy(&r, gpu, gpu + 16 * hp, 1));
    nvn_watch w;
    CHECK(nvn_watch_start_exact(&w, at + 16 * hp, 8 * hp));
    uint64_t moves = nvn_track_moves();
    CHECK(run_copy(&r, gpu, gpu + 16 * hp, words));
    for (uint32_t i = 0; i < words; i += 97)
        CHECK_EQ(rl_ld32(m, at + 16 * hp + 4ull * i), 0x3001u + i);
    CHECK_EQ(rl_ld32(m, at + 24 * hp - 4), 0x3000u + words);
#if defined(__linux__)
    CHECK(nvn_track_moves() - moves >= 1 && nvn_track_moves() - moves <= 2);
    CHECK(!nvn_watch_cpu_changed(&w));
#else
    /* pages move aside on Linux and Android only: elsewhere the landing writes the armed pages in place, which the
     * watch takes as a CPU write (one extra upload of bytes the device already has, never a missed one) */
    (void)moves;
    (void)nvn_watch_cpu_changed(&w);
#endif
    CHECK(!t_write(at + 20 * hp + 8, 0x5a).faulted);
    CHECK(nvn_watch_cpu_changed(&w));
    nvn_watch_release(at + 16 * hp, 8 * hp);
    marks_done();
}

/** @brief mixed_up for the moves of imported pools to mirrors: false (skipped) without host address replay. */
static bool migrate_up(rl_ctx **c, uint64_t *heap)
{
    if (!mixed_up(c, heap))
        return false;
    nvn_mirror_pools_force(NULL);
    if (!T_CHECK_SETUP(unsetenv("RELIFT_NVN_MIRROR_POOLS") == 0))
        return false;
    if (!T_NEED_FEATURE("guest import and address replay", nvn_vk_can_import() && nvn_vk_address_replay())) {
        return false;
    }
    nvn_pool_migrate_force(1);
    return true;
}

TEST(nvn_memory_reporting_preserves_pool_migration)
{
    rl_ctx *c;
    uint64_t heap;
    if (!T_FIXTURE(migrate_up(&c, &heap)))
        return;
    CHECK(nvn_pools_may_mirror(true));
    CHECK_EQ(rl_settings_set("gpu.profile", "true"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("gpu.profile_memory", "true"), RL_SETTING_OK);
    /* A reset disables accounting until timestamp pools are ready. */
    nvn_gpuprof_reset();
    CHECK(!rl_gpumem_on());
    CHECK(nvn_gpuprof_on());
    CHECK(rl_gpumem_on());
    CHECK(nvn_pools_may_mirror(true));
    nvn_pool_migrate_force(0);
    CHECK(!nvn_pools_may_mirror(true));
    nvn_pool_migrate_force(-1);
    CHECK_EQ(rl_settings_set("gpu.profile_memory", "false"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("gpu.profile", "false"), RL_SETTING_OK);
    rl_gpumem_reset();
    nvn_gpuprof_reset();
}

/* A mirror made at a freed import's device address by the import's opaque capture addresses takes that address, and
 * after its first sync a program reading through the address sees the guest's bytes. */
TEST(nvn_mirror_made_at_a_freed_imports_address_takes_it_and_holds_the_guests_bytes)
{
    rl_ctx *c;
    uint64_t heap;
    if (!T_FIXTURE(migrate_up(&c, &heap)))
        return;
    uint64_t hp = hos.vm.host_page;
    uint64_t a = (heap + 0x20000 + 0xffff) & ~0xffffull, size = 16 * hp;
    uint8_t *m = t_mem();
    for (uint32_t i = 0; i < 64; i++)
        rl_st32(m, a + 4ull * i, 900 + i);
    nvn_import im, gone, mir;
    CHECK(nvn_vk_import(a, size, NULL, &im));
    CHECK(im.mem_opaque);
    nvn_vk_replay_va_lock();
    gone = im;
    nvn_vk_unimport(&gone);
    CHECK(nvn_mirror_make_at(a, size, &im, &mir));
    nvn_vk_replay_va_unlock();
    CHECK_EQ(mir.gpu, im.gpu);
    CHECK(mir.mem_opaque);
    CHECK(nvn_mirror_buffer(mir.buf));
    /* no pool span holds it here: the program addresses it directly */
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(run_copy(&r, mir.gpu, mir.gpu + 8 * hp, 64));
    CHECK_EQ(rl_ld32(m, a + 8 * hp + 4 * 3), 904u);
    CHECK_EQ(rl_ld32(m, a + 8 * hp + 4 * 63), 964u);
    nvn_mirror_free(&mir);
}

/* The decision starts with an owned import, even without address replay: the
 * setting read happens before the host capability check. */
TEST(nvn_worker_pool_write_is_decided_only_when_accepted)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t heap = t_heap(c, 0x200000), hp = hos.vm.host_page;
    CHECK(nvn_pool_make(heap, heap + 0x100000, 16 * hp, 0x24));
    uint64_t gpu = nvn_pool_gpu(heap);
    nvn_rctx *rc = nvn_vk_rctx_new();
    CHECK(rc);
    uint64_t before = nvn_pool_stored_setting_reads();
    for (unsigned i = 0; i < 2; i++) {
        nvn_vk_rctx_copy(rc, NULL);
        nvn_vk_rctx_use(rc);
        nvn_pool_stored(gpu + 8 * hp);
        if (!i)
            nvn_vk_range_fail("discard after storage write");
        nvn_vk_rctx_use(NULL);
        CHECK(!nvn_pool_migrations_due());
        CHECK_EQ(nvn_pool_stored_setting_reads(), before);
        CHECK_EQ(nvn_vk_rctx_failed(rc, NULL), !i);
    }
    nvn_vk_rctx_adopt(rc);
    nvn_vk_rctx_free(rc);
    CHECK_EQ(nvn_pool_stored_setting_reads(), before + 1);
    c->x[0] = heap;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
}

/* An imported pool a program stores to moves to a mirror between batches at the same GPU address: the device's
 * writes made through the import stay in guest memory, a CPU write after the move reaches the device, the device's
 * writes through the mirror come back, the span and the pool table name the mirror, and a pool finalized and made
 * again over the same bytes takes the mirror back at its address. */
TEST(nvn_an_imported_pool_a_program_stores_to_moves_to_a_mirror_at_its_gpu_address)
{
    rl_ctx *c;
    uint64_t heap;
    if (!T_FIXTURE(migrate_up(&c, &heap)))
        return;
    uint64_t hp = hos.vm.host_page;
    uint64_t a = (heap + 0x20000 + 0xffff) & ~0xffffull, size = 16 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    uint32_t n = 500;
    for (uint32_t i = 0; i < n; i++)
        rl_st32(m, a + 4ull * i, 100 + i);
    CHECK(nvn_pool_make(pool, a, size, 0x24));
    uint64_t gpu = nvn_pool_gpu(pool);
    void *buf;
    uint64_t off;
    CHECK(nvn_guest_buffer(a, 4, &buf, &off));
    CHECK(!nvn_mirror_buffer(buf));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    /* on the import: the device writes the guest's pages in place */
    CHECK(run_copy(&r, gpu, gpu + 8 * hp, n));
    CHECK_EQ(rl_ld32(m, a + 8 * hp + 4 * 3), 104u);
    uint64_t moved0, kept0, moved1, kept1;
    nvn_pool_migrate_counts(&moved0, &kept0);
    uint64_t gen0 = nvn_pool_generation();
    nvn_pool_stored(gpu + 8 * hp);
    CHECK(nvn_pool_migrations_due());
    CHECK(!nvn_vk_recording());
    nvn_lock();
    bool moved_ok = nvn_pool_migrate_due();
    nvn_unlock();
    CHECK(moved_ok);
    CHECK(!nvn_pool_migrations_due());
    nvn_pool_migrate_counts(&moved1, &kept1);
    CHECK_EQ(moved1 - moved0, 1u);
    CHECK_EQ(kept1, kept0);
    CHECK_EQ(nvn_pool_gpu(pool), gpu);
    CHECK(nvn_pool_generation() != gen0);
    CHECK(nvn_guest_buffer(a, 4, &buf, &off));
    CHECK(nvn_mirror_buffer(buf));
    CHECK(nvn_mirror_guest(a, 4));
    char name[256];
    nvn_pool_name(gpu + 8, name, sizeof name);
    CHECK(strstr(name, " mirror ") != NULL);
    nvn_span sp[256];
    uint32_t ns = 0;
    nvn_pool_spans(sp, 256, &ns);
    bool named = false;
    for (uint32_t i = 0; i < ns && i < 256; i++)
        named |= sp[i].gpu == gpu && sp[i].buf == buf;
    CHECK(named);
    /* the import's device writes are the mirror's first upload; a CPU write after the move reaches the device */
    CHECK_EQ(rl_ld32(m, a + 8 * hp + 4 * 3), 104u);
    rl_st32(m, a + 4 * 5, 7000);
    CHECK(run_copy(&r, gpu + 8 * hp, gpu + 12 * hp, n));
    CHECK_EQ(rl_ld32(m, a + 12 * hp + 4 * 3), 105u);
    CHECK(run_copy(&r, gpu, gpu + 4 * hp, n));
    CHECK_EQ(rl_ld32(m, a + 4 * hp + 4 * 5), 7001u);
    CHECK_EQ(rl_ld32(m, a + 4 * hp + 4 * 6), 107u);
    /* asked again: nothing more moves, and a decided span does not read the setting again */
    uint64_t reads = nvn_pool_stored_setting_reads(), lookups = rl_settings_lookups();
    for (int i = 0; i < 100; i++) {
        nvn_pool_stored(gpu + 4 * (uint64_t)i);
        (void)nvn_pools_may_mirror(true);
    }
    CHECK(!nvn_pool_migrations_due());
    CHECK_EQ(nvn_pool_stored_setting_reads(), reads);
    /* the hot pool paths read nvn.memory through its cell: no lookup by name */
    CHECK_EQ(rl_settings_lookups(), lookups);
    /* finalized and made again over the same bytes: the kept mirror, at the same address */
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, m);
    CHECK(nvn_pool_make(pool, a, size, 0x24));
    CHECK_EQ(nvn_pool_gpu(pool), gpu);
    CHECK(nvn_guest_buffer(a, 4, &buf, &off));
    CHECK(nvn_mirror_buffer(buf));
    rl_st32(m, a + 4 * 9, 41);
    CHECK(run_copy(&r, gpu, gpu + 4 * hp, 16));
    CHECK_EQ(rl_ld32(m, a + 4 * hp + 4 * 9), 42u);
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, m);
    nvn_pool_migrate_force(-1);
}

/**
 * @brief Converts the indirect mesh records at guest a (4 of 16 bytes, the count at a + 0x100) as an indirect mesh
 * draw on the device does, through the buffer the pool spans name now, and reads back the task counts, the first
 * tasks and the count.
 */
static bool mesh_ind_read(replay *r, uint64_t a, uint32_t out[9])
{
    nvn_mesh_ind ind = { .max = 4, .stride = 16 };
    void *buf, *cbuf;
    uint64_t firsts, count;
    VkBuffer dev = nvn_mesh_ind_device(&firsts, &count);
    staging rb;
    if (!dev || !nvn_guest_buffer(a, 3 * 16 + 8, &buf, &ind.src_off) ||
        !nvn_guest_buffer(a + 0x100, 4, &cbuf, &ind.cnt_off) || !nvn_vk_readback_new(&rb, 64))
        return false;
    ind.src = buf;
    ind.cnt = cbuf;
    /* as the draw's staging step: the mirrors take the CPU's writes first (nvn_vk_stage) */
    bool ok = nvn_mirror_sync(r, false) && nvn_vk_begin(r) && nvn_mesh_ind_convert(g.cb, &ind);
    if (ok) {
        VkBufferCopy cp[6];
        for (uint32_t i = 0; i < 4; i++)
            cp[i] = (VkBufferCopy){ 12ull * i, 4ull * i, 4 };
        cp[4] = (VkBufferCopy){ firsts, 16, 16 };
        cp[5] = (VkBufferCopy){ count, 32, 4 };
        VK(vkCmdCopyBuffer)(g.cb, dev, rb.buf, 6, cp);
        nvn_vk_barrier(g.cb);
        ok = nvn_vk_flush(r);
    }
    if (ok)
        memcpy(out, rb.map, 9 * 4);
    nvn_vk_staging_free(&rb);
    return ok;
}

/* An indirect mesh draw on the device reads its records and count from the buffer the pool's span names at the
 * draw: on the import, the device's writes (an earlier batch's copy) and the CPU's; after the pool moved to a mirror
 * at its address, the CPU's writes after the move (uploaded first) and the device's through the mirror, never the
 * freed import's buffer. */
TEST(nvn_indirect_mesh_records_are_read_from_a_pool_before_and_after_its_move)
{
    rl_ctx *c;
    uint64_t heap;
    if (!T_FIXTURE(migrate_up(&c, &heap)))
        return;
    uint64_t hp = hos.vm.host_page;
    uint64_t a = (heap + 0x20000 + 0xffff) & ~0xffffull, size = 16 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    for (uint32_t i = 0; i < 4; i++) {
        rl_st32(m, a + 16ull * i, 10 + i);
        rl_st32(m, a + 16ull * i + 4, 100 + i);
    }
    rl_st32(m, a + 0x100, 3);
    CHECK(nvn_pool_make(pool, a, size, 0x24));
    uint64_t gpu = nvn_pool_gpu(pool);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    uint32_t got[9];
    CHECK(mesh_ind_read(&r, a, got));
    for (uint32_t i = 0; i < 4; i++) {
        CHECK_EQ(got[i], 10 + i);
        CHECK_EQ(got[4 + i], 100 + i);
    }
    CHECK_EQ(got[8], 3u);
    /* the device writes the records (a dispatch copies the words at a + 8 pages, each plus 1, over them) */
    for (uint32_t i = 0; i < 16; i++)
        rl_st32(m, a + 8 * hp + 4ull * i, 20 + i);
    CHECK(run_copy(&r, gpu + 8 * hp, gpu, 16));
    CHECK(mesh_ind_read(&r, a, got));
    CHECK_EQ(got[0], 21u);
    CHECK_EQ(got[4], 22u);
    CHECK_EQ(got[3], 33u);
    CHECK_EQ(got[7], 34u);
    /* the pool moves to a mirror between commands */
    void *before, *after;
    uint64_t off;
    CHECK(nvn_guest_buffer(a, 4, &before, &off));
    CHECK(!nvn_mirror_buffer(before));
    nvn_pool_stored(gpu);
    CHECK(nvn_pool_migrations_due());
    nvn_lock();
    bool moved = nvn_pool_migrate_due();
    nvn_unlock();
    CHECK(moved);
    CHECK(nvn_guest_buffer(a, 4, &after, &off));
    /* (the driver may give the mirror's buffer the freed import's handle) */
    CHECK(nvn_mirror_buffer(after));
    /* a CPU write after the move */
    rl_st32(m, a + 16, 7);
    rl_st32(m, a + 20, 700);
    rl_st32(m, a + 0x100, 2);
    CHECK(mesh_ind_read(&r, a, got));
    CHECK_EQ(got[0], 21u);
    CHECK_EQ(got[1], 7u);
    CHECK_EQ(got[5], 700u);
    CHECK_EQ(got[8], 2u);
    /* the device writes the mirror */
    for (uint32_t i = 0; i < 16; i++)
        rl_st32(m, a + 8 * hp + 4ull * i, 50 + i);
    CHECK(run_copy(&r, gpu + 8 * hp, gpu, 16));
    CHECK(mesh_ind_read(&r, a, got));
    CHECK_EQ(got[0], 51u);
    CHECK_EQ(got[4], 52u);
    CHECK_EQ(got[2], 59u);
    CHECK_EQ(got[6], 60u);
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, m);
    nvn_pool_migrate_force(-1);
}

/* The rule leaves a CPU-uncached pool imported, a pool whose bytes another import reaches stays imported, and when
 * the mirror does not get the address the import takes it back: the GPU address never moves. */
TEST(nvn_a_pool_move_keeps_uncached_and_shared_pools_imported_and_never_moves_an_address)
{
    rl_ctx *c;
    uint64_t heap;
    if (!T_FIXTURE(migrate_up(&c, &heap)))
        return;
    CHECK(nvn_pool_wants_mirror(0x24, 0x2000));
    CHECK(!nvn_pool_wants_mirror(0x22, 0x5800000));
    uint64_t hp = hos.vm.host_page;
    uint64_t a = (heap + 0x20000 + 0xffff) & ~0xffffull, size = 16 * hp;
    uint64_t b = a + 0x40000, d = b + 0x40000;
    uint8_t *m = t_mem();
    void *buf;
    uint64_t off, moved0, kept0, moved1, kept1;
    nvn_pool_migrate_counts(&moved0, &kept0);
    /* uncached: not wanted */
    CHECK(nvn_pool_make(heap + 0x100, a, size, 0x22));
    nvn_pool_stored(nvn_pool_gpu(heap + 0x100));
    CHECK(!nvn_pool_migrations_due());
    /* two pools over the same bytes: wanted, left imported */
    CHECK(nvn_pool_make(heap + 0x200, b, size, 0x24));
    CHECK(nvn_pool_make(heap + 0x300, b, size, 0x24));
    uint64_t gb = nvn_pool_gpu(heap + 0x200);
    nvn_pool_stored(gb);
    nvn_lock();
    bool moved_ok = nvn_pool_migrate_due();
    nvn_unlock();
    CHECK(moved_ok);
    nvn_pool_migrate_counts(&moved1, &kept1);
    CHECK_EQ(moved1, moved0);
    CHECK_EQ(kept1 - kept0, 1u);
    CHECK_EQ(nvn_pool_gpu(heap + 0x200), gb);
    CHECK(nvn_guest_buffer(b, 4, &buf, &off));
    CHECK(!nvn_mirror_buffer(buf));
    /* the mirror refused its address: the import takes it back, and the device still reaches the pool there */
    for (uint32_t i = 0; i < 32; i++)
        rl_st32(m, d + 4ull * i, 300 + i);
    CHECK(nvn_pool_make(heap + 0x400, d, size, 0x24));
    uint64_t gd = nvn_pool_gpu(heap + 0x400);
    nvn_pool_migrate_fail_force(true);
    nvn_pool_stored(gd + 4);
    nvn_lock();
    bool ok = nvn_pool_migrate_due();
    nvn_unlock();
    nvn_pool_migrate_fail_force(false);
    CHECK(ok);
    CHECK_EQ(nvn_pool_gpu(heap + 0x400), gd);
    CHECK(nvn_guest_buffer(d, 4, &buf, &off));
    CHECK(!nvn_mirror_buffer(buf));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(run_copy(&r, gd, gd + 8 * hp, 32));
    CHECK_EQ(rl_ld32(m, d + 8 * hp + 4 * 31), 332u);
    for (uint64_t p = heap + 0x100; p <= heap + 0x400; p += 0x100) {
        c->x[0] = p;
        nvnh_nvnMemoryPoolFinalize(c, m);
    }
    nvn_pool_migrate_force(-1);
}

TEST(nvn_a_kept_texture_handle_set_is_bound_again_until_a_registration_changes)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_FIXTURE(have_device()) || !T_CHECK_SETUP(nvn_texset_layout() != NULL))
        return;
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x80000 + hp - 1) / hp * hp, size = 64 * hp, pool = heap + 0x300;
    uint8_t *m = t_mem();
    CHECK(nvn_pool_make(pool, at, size, 0));
    nvn_tex_desc da = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1, .flags = 1u << 4,
                        .stride = 256, .pool = pool, .offset = 0 };
    nvn_tex_desc db = da;
    db.offset = 16 * hp;
    CHECK(nvn_tex_layout(&da));
    CHECK(nvn_tex_layout(&db));
    const uint64_t ta = heap + 0x400, tb = heap + 0x500;
    CHECK(nvn_texture_record(ta, &da, NULL));
    CHECK(nvn_texture_record(tb, &db, NULL));
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    r.st = &st;
    c->x[3] = 0;
    c->x[1] = 81;
    c->x[2] = ta;
    nvnh_nvnTexturePoolRegisterTexture(c, m);
    c->x[1] = 82;
    c->x[2] = tb;
    nvnh_nvnTexturePoolRegisterTexture(c, m);
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    _Alignas(16) static uint8_t owners[5];
    const uint32_t h[2] = { 81, 82 };
    uint32_t kind[2], dim[2], slot[4][2], first[2];
    CHECK_EQ(nvn_texset_bind_set(&r, &owners[4], 2, 2, h, kind, dim, first), RL_OK);
    for (uint32_t o = 0; o < 4; o++)
        CHECK_EQ(nvn_texset_bind_set(&r, &owners[o], 2, 2, h, kind, dim, slot[o]), RL_OK);
    uint64_t hits0 = nvn_texset_bind_set_hits;
    for (uint32_t o = 0; o < 4; o++) {
        uint32_t s2[2];
        CHECK_EQ(nvn_texset_bind_set(&r, &owners[o], 2, 2, h, kind, dim, s2), RL_OK);
        CHECK_EQ(s2[0], slot[o][0]);
        CHECK_EQ(s2[1], slot[o][1]);
    }
    CHECK_EQ(nvn_texset_bind_set_hits - hits0, 4u);
    CHECK_EQ(nvn_texset_slot_image(slot[0][0])->storage, nvn_tex_storage(&da));
    c->x[1] = 81;
    c->x[2] = tb;
    nvnh_nvnTexturePoolRegisterTexture(c, m);
    g.presents++;
    CHECK_EQ(nvn_texset_sync_registered(&r), RL_OK);
    hits0 = nvn_texset_bind_set_hits;
    for (uint32_t o = 0; o < 4; o++) {
        uint32_t s2[2];
        CHECK_EQ(nvn_texset_bind_set(&r, &owners[o], 2, 2, h, kind, dim, s2), RL_OK);
        CHECK(nvn_texset_slot_image(s2[0]) != NULL);
        CHECK_EQ(nvn_texset_slot_image(s2[0])->storage, nvn_tex_storage(&db));
    }
    CHECK_EQ(nvn_texset_bind_set_hits, hits0);
    CHECK(nvn_vk_flush(&r));
}
