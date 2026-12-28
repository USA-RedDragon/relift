/**
 * @file test_nvn_dispatch.c
 * @brief Compute dispatches the replay records: the indirect dispatch (nvn_vk_dispatch_indirect), where a dispatch
 * earlier in the same command buffer writes the group counts and the indirect dispatch runs that many groups and finds
 * the counts in its copy of the driver table; and the shared memory a dispatch gives a program, the size its GLSLC
 * control section declares (nvn_compute_shared_words).
 */
#include "nvn/nvn_attr.h"
#include "nvn/nvn_stats.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_capture.h"
#include "nvn/nvn_watch.h"
#include "nvn/nvn_module.h"
#include "nvn/nvn_vk.h"
#include "nvn/nvn_module.h"
#include "tc.h"
#include "xfb_replay_shaders.h"

#include <relift/settings.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#if !defined(_WIN32)
#include <sys/mman.h>
#endif

/**
 * @brief Compute program (glslang, SPIR-V 1.6), one invocation a group, buffer references in push constants: mode 0
 * writes 3, 2, 1 to counts; mode 1 adds one to out[0] in each group, and group 0 copies c0[0..2] to out[1..3].
 */
static const uint32_t ind_spv[] = {
    0x07230203, 0x00010600, 0x0008000b, 0x00000058, 0x00000000, 0x00020011,
    0x00000001, 0x00020011, 0x0000000b, 0x00020011, 0x000014e3, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x000014e4, 0x00000001, 0x0007000f, 0x00000005, 0x00000004, 0x6e69616d,
    0x00000000, 0x0000000a, 0x00000034, 0x00060010, 0x00000004, 0x00000011,
    0x00000001, 0x00000001, 0x00000001, 0x00030003, 0x00000002, 0x000001cc,
    0x00070004, 0x455f4c47, 0x625f5458, 0x65666675, 0x65725f72, 0x65726566,
    0x0065636e, 0x000d0004, 0x455f4c47, 0x735f5458, 0x65646168, 0x78655f72,
    0x63696c70, 0x615f7469, 0x68746972, 0x6974656d, 0x79745f63, 0x5f736570,
    0x36746e69, 0x00000034, 0x00040005, 0x00000004, 0x6e69616d, 0x00000000,
    0x00030005, 0x00000008, 0x00000050, 0x00050006, 0x00000008, 0x00000000,
    0x6e756f63, 0x00007374, 0x00040006, 0x00000008, 0x00000001, 0x00003063,
    0x00050006, 0x00000008, 0x00000002, 0x5f74756f, 0x00000000, 0x00050006,
    0x00000008, 0x00000003, 0x65646f6d, 0x00000000, 0x00030005, 0x0000000a,
    0x00000070, 0x00040005, 0x0000001b, 0x64726f57, 0x00000073, 0x00040006,
    0x0000001b, 0x00000000, 0x00000077, 0x00060005, 0x00000034, 0x575f6c67,
    0x476b726f, 0x70756f72, 0x00004449, 0x00030047, 0x00000008, 0x00000002,
    0x00050048, 0x00000008, 0x00000000, 0x00000023, 0x00000000, 0x00050048,
    0x00000008, 0x00000001, 0x00000023, 0x00000008, 0x00050048, 0x00000008,
    0x00000002, 0x00000023, 0x00000010, 0x00050048, 0x00000008, 0x00000003,
    0x00000023, 0x00000018, 0x00040047, 0x0000001a, 0x00000006, 0x00000004,
    0x00030047, 0x0000001b, 0x00000002, 0x00050048, 0x0000001b, 0x00000000,
    0x00000023, 0x00000000, 0x00040047, 0x00000034, 0x0000000b, 0x0000001a,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015,
    0x00000006, 0x00000040, 0x00000000, 0x00040015, 0x00000007, 0x00000020,
    0x00000000, 0x0006001e, 0x00000008, 0x00000006, 0x00000006, 0x00000006,
    0x00000007, 0x00040020, 0x00000009, 0x00000009, 0x00000008, 0x0004003b,
    0x00000009, 0x0000000a, 0x00000009, 0x00040015, 0x0000000b, 0x00000020,
    0x00000001, 0x0004002b, 0x0000000b, 0x0000000c, 0x00000003, 0x00040020,
    0x0000000d, 0x00000009, 0x00000007, 0x0004002b, 0x00000007, 0x00000010,
    0x00000000, 0x00020014, 0x00000011, 0x0004002b, 0x0000000b, 0x00000015,
    0x00000000, 0x00040020, 0x00000016, 0x00000009, 0x00000006, 0x00030027,
    0x00000019, 0x000014e5, 0x0003001d, 0x0000001a, 0x00000007, 0x0003001e,
    0x0000001b, 0x0000001a, 0x00040020, 0x00000019, 0x000014e5, 0x0000001b,
    0x0004002b, 0x00000007, 0x0000001d, 0x00000003, 0x00040020, 0x0000001e,
    0x000014e5, 0x00000007, 0x0004002b, 0x0000000b, 0x00000023, 0x00000001,
    0x0004002b, 0x00000007, 0x00000024, 0x00000002, 0x0004002b, 0x0000000b,
    0x00000029, 0x00000002, 0x0004002b, 0x00000007, 0x0000002a, 0x00000001,
    0x00040017, 0x00000032, 0x00000007, 0x00000003, 0x00040020, 0x00000033,
    0x00000001, 0x00000032, 0x0004003b, 0x00000033, 0x00000034, 0x00000001,
    0x0006002c, 0x00000032, 0x00000036, 0x00000010, 0x00000010, 0x00000010,
    0x00040017, 0x00000037, 0x00000011, 0x00000003, 0x0006002c, 0x00000032,
    0x00000057, 0x0000002a, 0x0000002a, 0x0000002a, 0x00050036, 0x00000002,
    0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00050041,
    0x0000000d, 0x0000000e, 0x0000000a, 0x0000000c, 0x0004003d, 0x00000007,
    0x0000000f, 0x0000000e, 0x000500aa, 0x00000011, 0x00000012, 0x0000000f,
    0x00000010, 0x000300f7, 0x00000014, 0x00000000, 0x000400fa, 0x00000012,
    0x00000013, 0x00000014, 0x000200f8, 0x00000013, 0x00050041, 0x00000016,
    0x00000017, 0x0000000a, 0x00000015, 0x0004003d, 0x00000006, 0x00000018,
    0x00000017, 0x00040078, 0x00000019, 0x0000001c, 0x00000018, 0x00060041,
    0x0000001e, 0x0000001f, 0x0000001c, 0x00000015, 0x00000015, 0x0005003e,
    0x0000001f, 0x0000001d, 0x00000002, 0x00000004, 0x00050041, 0x00000016,
    0x00000020, 0x0000000a, 0x00000015, 0x0004003d, 0x00000006, 0x00000021,
    0x00000020, 0x00040078, 0x00000019, 0x00000022, 0x00000021, 0x00060041,
    0x0000001e, 0x00000025, 0x00000022, 0x00000015, 0x00000023, 0x0005003e,
    0x00000025, 0x00000024, 0x00000002, 0x00000004, 0x00050041, 0x00000016,
    0x00000026, 0x0000000a, 0x00000015, 0x0004003d, 0x00000006, 0x00000027,
    0x00000026, 0x00040078, 0x00000019, 0x00000028, 0x00000027, 0x00060041,
    0x0000001e, 0x0000002b, 0x00000028, 0x00000015, 0x00000029, 0x0005003e,
    0x0000002b, 0x0000002a, 0x00000002, 0x00000004, 0x000100fd, 0x000200f8,
    0x00000014, 0x00050041, 0x00000016, 0x0000002d, 0x0000000a, 0x00000029,
    0x0004003d, 0x00000006, 0x0000002e, 0x0000002d, 0x00040078, 0x00000019,
    0x0000002f, 0x0000002e, 0x00060041, 0x0000001e, 0x00000030, 0x0000002f,
    0x00000015, 0x00000015, 0x000700ea, 0x00000007, 0x00000031, 0x00000030,
    0x0000002a, 0x00000010, 0x0000002a, 0x0004003d, 0x00000032, 0x00000035,
    0x00000034, 0x000500aa, 0x00000037, 0x00000038, 0x00000035, 0x00000036,
    0x0004009b, 0x00000011, 0x00000039, 0x00000038, 0x000300f7, 0x0000003b,
    0x00000000, 0x000400fa, 0x00000039, 0x0000003a, 0x0000003b, 0x000200f8,
    0x0000003a, 0x00050041, 0x00000016, 0x0000003c, 0x0000000a, 0x00000029,
    0x0004003d, 0x00000006, 0x0000003d, 0x0000003c, 0x00040078, 0x00000019,
    0x0000003e, 0x0000003d, 0x00050041, 0x00000016, 0x0000003f, 0x0000000a,
    0x00000023, 0x0004003d, 0x00000006, 0x00000040, 0x0000003f, 0x00040078,
    0x00000019, 0x00000041, 0x00000040, 0x00060041, 0x0000001e, 0x00000042,
    0x00000041, 0x00000015, 0x00000015, 0x0006003d, 0x00000007, 0x00000043,
    0x00000042, 0x00000002, 0x00000004, 0x00060041, 0x0000001e, 0x00000044,
    0x0000003e, 0x00000015, 0x00000023, 0x0005003e, 0x00000044, 0x00000043,
    0x00000002, 0x00000004, 0x00050041, 0x00000016, 0x00000045, 0x0000000a,
    0x00000029, 0x0004003d, 0x00000006, 0x00000046, 0x00000045, 0x00040078,
    0x00000019, 0x00000047, 0x00000046, 0x00050041, 0x00000016, 0x00000048,
    0x0000000a, 0x00000023, 0x0004003d, 0x00000006, 0x00000049, 0x00000048,
    0x00040078, 0x00000019, 0x0000004a, 0x00000049, 0x00060041, 0x0000001e,
    0x0000004b, 0x0000004a, 0x00000015, 0x00000023, 0x0006003d, 0x00000007,
    0x0000004c, 0x0000004b, 0x00000002, 0x00000004, 0x00060041, 0x0000001e,
    0x0000004d, 0x00000047, 0x00000015, 0x00000029, 0x0005003e, 0x0000004d,
    0x0000004c, 0x00000002, 0x00000004, 0x00050041, 0x00000016, 0x0000004e,
    0x0000000a, 0x00000029, 0x0004003d, 0x00000006, 0x0000004f, 0x0000004e,
    0x00040078, 0x00000019, 0x00000050, 0x0000004f, 0x00050041, 0x00000016,
    0x00000051, 0x0000000a, 0x00000023, 0x0004003d, 0x00000006, 0x00000052,
    0x00000051, 0x00040078, 0x00000019, 0x00000053, 0x00000052, 0x00060041,
    0x0000001e, 0x00000054, 0x00000053, 0x00000015, 0x00000029, 0x0006003d,
    0x00000007, 0x00000055, 0x00000054, 0x00000002, 0x00000004, 0x00060041,
    0x0000001e, 0x00000056, 0x00000050, 0x00000015, 0x0000000c, 0x0005003e,
    0x00000056, 0x00000055, 0x00000002, 0x00000004, 0x000200f9, 0x0000003b,
    0x000200f8, 0x0000003b, 0x000100fd, 0x00010038,
};

typedef struct ind_push {
    uint64_t counts, c0, out;
    uint32_t mode;
} ind_push;

TEST(nvn_indirect_dispatch_runs_the_groups_an_earlier_dispatch_wrote)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, size = 4 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at);
    void *buf = NULL;
    uint64_t counts_off = 0;
    CHECK(nvn_guest_buffer(nvn_gpu_guest(gpu + 0x100), 12, &buf, &counts_off));
    CHECK_EQ(counts_off, 0x100);
    memset(m + at, 0, 0x400);
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof ind_spv,
                                     .pCode = ind_spv };
    VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(ind_push) };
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
    CHECK(nvn_vk_begin(&r));
    ind_push p = { gpu + 0x100, gpu + 0x200, gpu + 0x300, 0 };
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    VK(vkCmdPushConstants)(g.cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    nvn_vk_barrier(g.cb);
    p.mode = 1;
    VK(vkCmdPushConstants)(g.cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    nvn_vk_dispatch_indirect(g.cb, (VkBuffer)buf, counts_off, (VkBuffer)buf, 0x200);
    nvn_vk_barrier(g.cb);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(rl_ld32(m, at + 0x100), 3u);
    CHECK_EQ(rl_ld32(m, at + 0x300), 6u);
    CHECK_EQ(rl_ld32(m, at + 0x304), 3u);
    CHECK_EQ(rl_ld32(m, at + 0x308), 2u);
    CHECK_EQ(rl_ld32(m, at + 0x30c), 1u);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
}

static struct {
    _Atomic int in, presented, saw, left;
    _Atomic int64_t p_at, r_unlock_at, g_at;
} pk;

static int64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec;
}

/** @brief A replay: holds the lock and passes command boundaries until a present ran (or 3 s), then 50 ms more. */
static void *pk_replay(void *arg)
{
    (void)arg;
    nvn_lock();
    pk.in = 1;
    int64_t end = mono_ns() + 3000000000ll;
    while (!pk.presented && mono_ns() < end) {
        nvn_vk_replay_yield();
        sched_yield();
    }
    pk.saw = pk.presented;
    pk.left = nvn_core_left();
    int64_t until = mono_ns() + 50000000ll;
    while (mono_ns() < until)
        nvn_vk_replay_yield();
    pk.r_unlock_at = mono_ns();
    nvn_unlock();
    return NULL;
}

static void *pk_general(void *arg)
{
    (void)arg;
    nvn_lock();
    pk.g_at = mono_ns();
    nvn_unlock();
    return NULL;
}

static void *pk_present(void *arg)
{
    (void)arg;
    nvn_present_lock();
    pk.p_at = mono_ns();
    pk.presented = 1;
    struct timespec d = { 0, 20000000 };
    nanosleep(&d, NULL);
    nvn_present_unlock();
    return NULL;
}

/**
 * A present does not wait for a replay that holds the NVN lock: the replay parks at a command boundary, the present
 * runs, the replay goes on. A third thread that asked for the lock during the replay (not a present) gets it only
 * after the replay released it, never while the replay is parked.
 */
TEST(nvn_a_present_runs_at_a_replay_command_boundary_and_no_one_else_does)
{
    memset(&pk, 0, sizeof pk);
    uint64_t y0 = nvn_vk_present_yields();
    pthread_t r, gt, p;
    CHECK_EQ(pthread_create(&r, NULL, pk_replay, NULL), 0);
    while (!pk.in)
        sched_yield();
    CHECK_EQ(pthread_create(&gt, NULL, pk_general, NULL), 0);
    struct timespec d = { 0, 20000000 };
    nanosleep(&d, NULL);
    CHECK_EQ(pthread_create(&p, NULL, pk_present, NULL), 0);
    pthread_join(p, NULL);
    pthread_join(r, NULL);
    pthread_join(gt, NULL);
    CHECK_EQ(pk.saw, 1);
    CHECK_EQ(pk.left, 1);
    CHECK(pk.p_at < pk.r_unlock_at);
    CHECK(pk.g_at >= pk.r_unlock_at);
    CHECK(nvn_vk_present_yields() > y0);
}

/**
 * A mesh pass whose programs store only through storage slots makes its batch write those slots' ranges, not any
 * guest memory: a read beside them leaves the batch open, a read inside one submits and waits for it.
 */
TEST(nvn_a_mesh_pass_storing_through_slots_writes_only_their_ranges)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, size = 4 * hp, pool = heap + 0x100;
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    st.gstorage[NVN_STAGE_MESH][2].addr = gpu + 0x1000;
    st.gstorage[NVN_STAGE_MESH][2].size = 0x100;
    st.gstorage[1][0].addr = gpu + 0x3000;
    st.gstorage[1][0].size = 0x40;
    CHECK(nvn_vk_begin(&r));
    uint64_t m0 = nvn_draw_mesh_ranged();
    nvn_draw_mesh_mark_writes(&st, true);
    CHECK_EQ(nvn_draw_mesh_ranged(), m0 + 1);
    CHECK(!nvn_vk_unsettled(nvn_gpu_guest(gpu + 0x2000), 0x100));
    CHECK(nvn_vk_unsettled(nvn_gpu_guest(gpu + 0x1080), 4));
    CHECK(nvn_vk_unsettled(nvn_gpu_guest(gpu + 0x3020), 4));
    CHECK(nvn_vk_reading_guest(nvn_gpu_guest(gpu + 0x2000), 0x100));
    CHECK(nvn_vk_recording());
    CHECK(nvn_vk_reading_guest(nvn_gpu_guest(gpu + 0x1080), 4));
    CHECK(!nvn_vk_recording());
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
}

/**
 * A native mesh draw whose records range every store it makes through a built address (a slot's base plus a c[1]
 * word, Ocarina's culling program's shape) makes its batch write those bytes only: a read beside them leaves the batch
 * open. Without the records' ranges the same draw makes the batch one that may write anywhere.
 */
TEST(nvn_a_mesh_draw_with_ranged_stores_writes_only_their_ranges)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, size = 4 * hp, pool = heap + 0x100;
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = t_mem();
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    /* mesh slot 3 is c[0][0x7a0] (nvn_graphics_table); c[1] holds the word the stores add, 0x40 */
    st.gstorage[NVN_STAGE_MESH][3].addr = gpu + 0x1000;
    st.gstorage[NVN_STAGE_MESH][3].size = 0x200;
    uint64_t c1 = heap + 0x800, add = 0x40;
    memcpy(t_mem() + c1, &add, 8);
    st.consts[NVN_STAGE_MESH].addr = c1;
    st.consts[NVN_STAGE_MESH].size = 16;
    nvn_iface_rec recs[2] = { { NVN_IFACE_GLOBAL_STORE, 0, NVN_UNMARKED_ADDRESS, 1 },
                              { NVN_IFACE_STORE_RANGE, 0x7a0u | 1u << 16, 0, 0x8u << 16 } };
    nvn_module m;
    memset(&m, 0, sizeof m);
    memcpy(m.key, "5c50ead8", 9);
    m.global_store = m.store_ranged = true;
    m.recs = recs;
    m.nrecs = 2;
    CHECK(nvn_vk_begin(&r));
    nvn_draw_mesh_store_ranges_at(&r, &st, &m, NVN_STAGE_MESH);
    CHECK(!nvn_vk_unsettled(nvn_gpu_guest(gpu + 0x2000), 0x100));
    CHECK(!nvn_vk_unsettled(nvn_gpu_guest(gpu + 0x1000), 0x40));
    CHECK(nvn_vk_unsettled(nvn_gpu_guest(gpu + 0x1040), 4));
    CHECK(nvn_vk_reading_guest(nvn_gpu_guest(gpu + 0x2000), 0x100));
    CHECK(nvn_vk_recording());
    CHECK(nvn_vk_flush(&r));
    m.store_ranged = false;
    CHECK(nvn_vk_begin(&r));
    nvn_draw_mesh_store_ranges_at(&r, &st, &m, NVN_STAGE_MESH);
    CHECK(nvn_vk_unsettled(nvn_gpu_guest(gpu + 0x2000), 0x100));
    CHECK(nvn_vk_flush(&r));
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
}

TEST(nvn_periodic_report_is_silent_without_an_explicit_diagnostic)
{
    CHECK(!nvn_vk_report_due(UINT64_MAX, false, 0, false));
    CHECK(nvn_vk_report_due(0, true, 0, false));
    CHECK(!nvn_vk_report_due(1, false, 300, false));
    CHECK(nvn_vk_report_due(UINT64_MAX, false, 300, false));
    CHECK(nvn_vk_report_due(UINT64_MAX, false, 0, true));
}

/** Replay ms per 1000 commands drops the device waits, never goes below zero, and is 0 with no commands. */
TEST(nvn_replay_per_1000_commands_drops_the_waits_and_clamps)
{
    CHECK(fabs(nvn_vk_replay_per_1000(30000000, 10000000, 2000) - 10.0) < 1e-9);
    CHECK_EQ(nvn_vk_replay_per_1000(1230000, 29650000, 466), 0.0);
    CHECK_EQ(nvn_vk_replay_per_1000(5000000, 0, 0), 0.0);
    CHECK(fabs(nvn_vk_replay_per_1000(4000000, 0, 1000) - 4.0) < 1e-9);
}

/**
 * Guest buffer and GPU span lookups over many pools, in an order that alternates between them (so the per-thread span
 * of the last lookup misses and hits), match each pool's own address and offset, and find nothing past a pool's end.
 */
TEST(nvn_pool_lookups_find_each_pool_at_its_offset)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x800000);
    uint64_t hp = hos.vm.host_page;
    enum { POOLS = 24 };
    uint64_t pool[POOLS], mem[POOLS], gpu[POOLS], size = 4 * hp;
    void *buf[POOLS];
    uint64_t base[POOLS];
    extern _Thread_local uint64_t nvn_span_rebuilds;
    uint64_t initial = nvn_span_rebuilds;
    if (!T_NEED_NVN_READY())
        return;
    for (uint32_t i = 0; i < POOLS; i++) {
        pool[i] = heap + 0x100 * (i + 1);
        /* Exercise guest addresses in neither registration nor reverse registration order. */
        mem[i] = (heap + 0x20000 + hp - 1) / hp * hp + (uint64_t)((i * 17) % POOLS) * 2 * size;
        CHECK(nvn_pool_make(pool[i], mem[i], size, 0));
        gpu[i] = nvn_pool_gpu(pool[i]);
        CHECK(gpu[i] != mem[i]);
        CHECK(nvn_guest_buffer(mem[i], 16, &buf[i], &base[i]));
        void *again;
        uint64_t offset, hits = nvn_guest_buffer_fast_hits();
        CHECK(nvn_guest_buffer(mem[i], 16, &again, &offset));
        CHECK_EQ(nvn_guest_buffer_fast_hits(), hits + 1);
        CHECK(again == buf[i]);
        CHECK_EQ(offset, base[i]);
    }
    for (uint32_t round = 0; round < 3; round++)
        for (uint32_t j = 0; j < POOLS; j++) {
            uint32_t i = (j * 7 + round) % POOLS;
            void *b;
            uint64_t off, before, rest;
            uint64_t at = (j * 0x340) % (size - 64);
            CHECK(nvn_guest_buffer(mem[i] + at, 64, &b, &off));
            extern uint64_t nvn_span_stat[3];
            uint64_t searches = nvn_span_stat[2];
            b = NULL;
            off = UINT64_MAX;
            CHECK(nvn_guest_buffer(mem[i] + at, 64, &b, &off));
            CHECK_EQ(nvn_span_stat[2], searches);
            CHECK(b == buf[i]);
            CHECK_EQ(off, base[i] + at);
            CHECK(!nvn_guest_buffer(mem[i] + size - 8, 16, &b, &off));
            CHECK(nvn_guest_buffer_rest(mem[i] + at, &b, &off, &before, &rest));
            CHECK(b == buf[i]);
            CHECK_EQ(before, at);
            CHECK_EQ(rest, size - at);
            CHECK(!nvn_guest_buffer_rest(mem[i] + size, &b, &off, &before, &rest));
            CHECK(nvn_gpu_mapped(gpu[i] + at, 64));
            CHECK(nvn_gpu_mapped(gpu[i], size));
            CHECK(!nvn_gpu_mapped(gpu[i] + size - 8, 16));
        }
    for (uint32_t i = 0; i < POOLS; i++) {
        void *b;
        uint64_t off;
        CHECK(nvn_guest_buffer(mem[i], 16, &b, &off));
        c->x[0] = pool[i];
        nvnh_nvnMemoryPoolFinalize(c, t_mem());
        /* Finalizing may keep the import. Discard its backing to remove the actual mapping. */
        CHECK_EQ(rl_vm_set(&hos.vm, mem[i], size, RL_VM_RW, rl_vm_query(&hos.vm, mem[i]).tag, RL_VM_DISCARD), 0);
        CHECK(!nvn_guest_buffer(mem[i], 16, &b, &off));
    }
    CHECK(nvn_span_rebuilds - initial <= 1);
}

/**
 * A kept import the guest discards while a batch that reads it is being recorded goes only once that batch has run:
 * its span leaves the pool table at once (no new work finds it), but its buffer and memory stay until the batch
 * finishes. Freed at the discard, the batch ran a fill on a destroyed buffer: on the RTX 3090 a texture refresh's GPU
 * move recorded before the discard read a freed host import and the device stopped (Xid 109) at Link's house.
 */
TEST(nvn_a_kept_import_discarded_under_a_recording_batch_goes_after_the_batch)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, size = 4 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at);
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, m);
    void *buf = NULL;
    uint64_t off = 0;
    CHECK(nvn_guest_buffer(at, 16, &buf, &off));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdFillBuffer)(g.cb, (VkBuffer)buf, off, 0x100, 0x5a5a1234u);
    nvn_vk_barrier(g.cb);
    uint64_t freed = nvn_vk_late_freed();
    uint32_t waiting = nvn_vk_late_count();
    CHECK_EQ(rl_vm_set(&hos.vm, at, size, RL_VM_RW, rl_vm_query(&hos.vm, at).tag, RL_VM_DISCARD), 0);
    /* gone from the table, not from the device: the batch being recorded still reads it */
    CHECK(!nvn_guest_buffer(at, 16, &buf, &off));
    CHECK_EQ(nvn_vk_late_count(), waiting + 1);
    CHECK_EQ(nvn_vk_late_freed(), freed);
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_vk_settle());
    nvn_vk_late_drain();
    CHECK_EQ(nvn_vk_late_count(), waiting);
    CHECK_EQ(nvn_vk_late_freed(), freed + 1);
}

/** @brief The host protection the kernel holds for the page at p (PROT_* from /proc/self/maps), or -1 off Linux. */
static int kernel_prot(const void *p)
{
#if defined(__linux__)
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512], perm[8];
    unsigned long lo, hi, at = (unsigned long)p;
    int prot = -1;
    while (f && fgets(line, sizeof line, f))
        if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perm) == 3 && lo <= at && at < hi) {
            prot = (perm[0] == 'r' ? PROT_READ : 0) | (perm[1] == 'w' ? PROT_WRITE : 0);
            break;
        }
    if (f)
        fclose(f);
    return prot;
#else
    (void)p;
    return -1;
#endif
}

/**
 * Transfer memory the guest makes over the pages of a finalized pool (Pokemon Scarlet's hardware Opus decoder, perm 0)
 * ends the pool's kept import, and the host takes away access to those pages only once the import's buffer is freed:
 * the buffer goes after the batch being recorded, as for a discard, and the pages stay writable until then. amdgpu
 * checks every page of a host-pointer import for write access at each submission and refuses it (EPERM, RADV 'The CS
 * has been rejected') while one is not; with the import kept and its pages made inaccessible, every later submit
 * failed and the device was lost about 1.5 minutes into each Scarlet run on an RX 7900 XTX.
 */
TEST(nvn_transfer_memory_over_a_kept_import_ends_it_before_the_pages_close)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, size = 4 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    /* the host kind this is about: a driver that checks an import's pages at every submission, whose imports are
     * watched by write marks */
    nvn_import_watch_force(1);
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, m);
    CHECK(gpu != at);
    void *buf = NULL;
    uint64_t off = 0;
    CHECK(nvn_guest_buffer(at, 16, &buf, &off));
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdFillBuffer)(g.cb, (VkBuffer)buf, off, 0x100, 0x5a5a1234u);
    nvn_vk_barrier(g.cb);
    uint64_t freed = nvn_vk_late_freed();
    uint32_t waiting = nvn_vk_late_count();
    uint32_t h = 0;
    CHECK_EQ(hos_create_transfer_memory(&h, at + hp, 2 * hp, 0), KR_SUCCESS);
    CHECK(!nvn_guest_buffer(at, 16, &buf, &off));
    CHECK_EQ(nvn_vk_late_count(), waiting + 1);
    CHECK_EQ(nvn_vk_late_freed(), freed);
    if (kernel_prot(m + at + hp) >= 0)
        CHECK_EQ(kernel_prot(m + at + hp), PROT_READ | PROT_WRITE);
    CHECK_EQ(rl_vm_host_prot(&hos.vm, at + hp), PROT_NONE);
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_vk_settle());
    nvn_vk_late_drain();
    CHECK_EQ(nvn_vk_late_count(), waiting);
    CHECK_EQ(nvn_vk_late_freed(), freed + 1);
    if (kernel_prot(m + at + hp) >= 0) {
        CHECK_EQ(kernel_prot(m + at + hp), PROT_NONE);
        CHECK_EQ(kernel_prot(m + at), PROT_READ | PROT_WRITE);
    }
    nvn_import_watch_force(-1);
}

/**
 * Storage slots over imported pools: the pool table the runtime writes for the current pools, looked up through its
 * index as a program looks up an access no route takes, reaches the buffer byte each slot's descriptor
 * (nvn_draw_pool_span) reaches, at each slot's first and last byte, and finds no pool past a pool's end. After a pool
 * is finalized and another made in its place, the span list's generation changes, and the rewritten table and the
 * slot rebound from the new pool agree again.
 */
TEST(nvn_the_pool_table_reaches_the_storage_slot_descriptors_bytes_across_a_pool_replacement)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x800000);
    uint64_t hp = hos.vm.host_page;
    enum { POOLS = 12 };
    uint64_t pool[POOLS], mem[POOLS], size = 4 * hp;
    if (!T_NEED_NVN_READY())
        return;
    for (uint32_t i = 0; i < POOLS; i++) {
        pool[i] = heap + 0x100 * (i + 1);
        mem[i] = (heap + 0x20000 + hp - 1) / hp * hp + (uint64_t)i * 2 * size;
        CHECK(nvn_pool_make(pool[i], mem[i], size, 0));
        CHECK(nvn_pool_gpu(pool[i]) != mem[i]);
    }
    for (uint32_t round = 0; round < 2; round++) {
        uint32_t n = 0;
        nvn_pools_hold();
        nvn_pool_spans_held(NULL, 0, &n);
        nvn_span *sp = calloc(n ? n : 1, sizeof *sp);
        nvn_pool_piece *pc = calloc(n ? n : 1, sizeof *pc);
        uint32_t first = NVN_POOL_TABLE_FIRST + NVN_POOL_TABLE_STRIDE * n;
        uint32_t *w = calloc(first + NVN_POOL_INDEX_WORDS, 4);
        uint64_t gen = sp && pc && w ? nvn_pool_spans_held(sp, n, &n) : 0;
        nvn_pools_release();
        if (!sp || !pc || !w) {
            free(sp);
            free(pc);
            free(w);
            CHECK(false);
        }
        uint32_t dropped, np = nvn_pool_pieces(sp, n, g.max_storage_range ? g.max_storage_range : UINT32_MAX,
                                               g.storage_align, pc, n, &dropped);
        CHECK_EQ(dropped, 0u);
        nvn_pool_table_words(w, pc, np, n, NVN_POOL_INDEX_WORDS);
        for (uint32_t i = 0; i < POOLS; i++) {
            uint64_t gpu = nvn_pool_gpu(pool[i]);
            /* slots at the pool's start and at an aligned middle, the second overlapping the first's end */
            const uint64_t at[2] = { 0, size / 2 / g.storage_align * g.storage_align };
            for (uint32_t s = 0; s < 2; s++) {
                uint64_t base = gpu + at[s], len = size - at[s];
                VkDeviceSize off;
                VkBuffer b = nvn_draw_pool_span(base, len, g.storage_align, &off);
                CHECK(b != NULL);
                const uint64_t probe[] = { base, base + len - 1, base + len / 3 };
                for (uint32_t j = 0; b && j < 3; j++) {
                    uint32_t idx = nvn_pool_index_lookup(w, probe[j], NULL);
                    CHECK(idx > 0 && probe[j] - pc[idx - 1].gpu < pc[idx - 1].size);
                    if (!idx)
                        continue;
                    CHECK((VkBuffer)pc[idx - 1].buf == b);
                    CHECK_EQ(pc[idx - 1].off + (probe[j] - pc[idx - 1].gpu), off + (probe[j] - base));
                }
            }
            uint32_t idx = nvn_pool_index_lookup(w, gpu + size, NULL);
            bool past = idx && gpu + size - pc[idx - 1].gpu < pc[idx - 1].size;
            VkDeviceSize off;
            CHECK_EQ(past, nvn_draw_pool_span(gpu + size, 16, 1, &off) != NULL);
        }
        free(sp);
        free(pc);
        free(w);
        if (round == 0) {
            /* replace pool 3 with one at another place: the slot is rebound from the new pool */
            c->x[0] = pool[3];
            nvnh_nvnMemoryPoolFinalize(c, t_mem());
            mem[3] = mem[POOLS - 1] + 2 * size;
            CHECK(nvn_pool_make(pool[3], mem[3], size, 0));
            /* the table a batch slot holds is rewritten for the new span list (nvn_pools_set) */
            CHECK(nvn_pool_generation() != gen);
        }
    }
    for (uint32_t i = 0; i < POOLS; i++) {
        c->x[0] = pool[i];
        nvnh_nvnMemoryPoolFinalize(c, t_mem());
    }
}

/**
 * Driver bank c[1] in imported guest memory binds from the pool's own buffer with no wait: a GPU write earlier in the
 * batch being recorded is not submitted for it, and a GPU read through the descriptor's range finds the bytes that
 * write left. Unaligned bytes take the copy, which waits for the write first and finds it too.
 */
TEST(nvn_driver_bank_1_binds_the_pool_buffer_and_reads_in_stream_order)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, size = 4 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at);
    void *buf = NULL;
    uint64_t off = 0;
    CHECK(nvn_guest_buffer(nvn_gpu_guest(gpu), 16, &buf, &off));
    memset(m + at, 0, 0x1000);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdFillBuffer)(g.cb, (VkBuffer)buf, off + 0x400, 0x100, 0x5a5a1234u);
    nvn_vk_mark_write_range(nvn_gpu_guest(gpu + 0x400), 0x100);
    nvn_vk_barrier(g.cb);
    uint64_t before = nvn_vk_submitted(), direct0, copied0, direct1, copied1;
    nvn_draw_c1_counts(&direct0, &copied0);
    uint64_t original_align = g.uniform_range_align;
    g.uniform_range_align = 64;
    nvn_consts k = { .addr = nvn_gpu_guest(gpu + 0x400), .size = 0x40 };
    VkDescriptorBufferInfo bi;
    CHECK_EQ(nvn_draw_c1_bank(&r, &k, &bi), RL_OK);
    nvn_draw_c1_counts(&direct1, &copied1);
    CHECK_EQ(direct1, direct0 + 1);
    CHECK_EQ(nvn_vk_submitted(), before);
    CHECK(bi.buffer == (VkBuffer)buf);
    CHECK_EQ(bi.offset, off + 0x400);
    CHECK_EQ(bi.range, 0x40);
    /* A second bind can use the same mapping without another index search, even
     * with GPU writes pending: the descriptor, not its contents, is reused. */
    extern uint64_t nvn_span_stat[3];
    uint64_t searches = nvn_span_stat[2];
    CHECK_EQ(nvn_draw_c1_bank(&r, &k, &bi), RL_OK);
    CHECK_EQ(nvn_span_stat[2], searches);
    CHECK(bi.buffer == (VkBuffer)buf);
    CHECK_EQ(bi.offset, off + 0x400);
    CHECK_EQ(bi.range, 0x40);
    VkBufferCopy bc = { bi.offset, off + 0x800, bi.range };
    VK(vkCmdCopyBuffer)(g.cb, bi.buffer, (VkBuffer)buf, 1, &bc);
    nvn_vk_barrier(g.cb);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(rl_ld32(m, at + 0x800), 0x5a5a1234u);
    CHECK_EQ(rl_ld32(m, at + 0x83c), 0x5a5a1234u);
    CHECK(nvn_vk_begin(&r));
    k.size = 0x41;
    CHECK_EQ(nvn_draw_c1_bank(&r, &k, &bi), RL_OK);
    CHECK(bi.buffer != (VkBuffer)buf);
    CHECK_EQ(bi.range, 65536);
    bc = (VkBufferCopy){ bi.offset + 0x40, off + 0x900, 4 };
    VK(vkCmdCopyBuffer)(g.cb, bi.buffer, (VkBuffer)buf, 1, &bc);
    nvn_vk_barrier(g.cb);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(rl_ld32(m, at + 0x900), 0x34u);
    g.uniform_range_align = original_align;
    nvn_draw_c1_counts(&direct0, &copied0);
    /* an offset the device cannot bind: the copy, after the write it reads finished */
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdFillBuffer)(g.cb, (VkBuffer)buf, off + 0x400, 0x100, 0x0badf00du);
    nvn_vk_mark_write_range(nvn_gpu_guest(gpu + 0x400), 0x100);
    k.addr = nvn_gpu_guest(gpu + 0x404);
    k.size = 0x10;
    CHECK_EQ(nvn_draw_c1_bank(&r, &k, &bi), RL_OK);
    nvn_draw_c1_counts(&direct1, &copied1);
    CHECK_EQ(copied1, copied0 + 1);
    CHECK(bi.buffer != (VkBuffer)buf);
    CHECK_EQ(rl_ld32(m, at + 0x404), 0x0badf00du);
    CHECK(nvn_vk_flush(&r));
}

/**
 * Begin, Resume and End move transform feedback byte counts on the device in command order, with no submit: Resume
 * loads the counts from a control buffer's words 1 to 4 as the GPU finds them, End writes them to another control
 * buffer (whose words the batch then holds, so a CPU read waits for it), Begin resets them and writes the shadow stride
 * to word 0. After the batch runs, the words hold what the console's GPU would have written.
 */
static void xfb_counts_in_order(bool mirror)
{
    rl_ctx *c = t_boot(NULL);
    if (mirror)
        CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + hp - 1) / hp * hp, size = 4 * hp, pool = heap + 0x200;
    uint8_t *m = t_mem();
    if (!T_NEED_NVN_READY() || !T_NEED_FEATURE("transform feedback", g.transform_feedback))
        return;
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at);
    CHECK(!mirror || nvn_mirror_guest(at, size));
    replay r;
    memset(&r, 0, sizeof r);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    r.c = c;
    r.mem = m;
    r.st = &st;
    memset(m + at, 0xee, 0x1000);
    uint64_t a = gpu + 0x400, b = gpu + 0x600, k = gpu + 0x800;
    for (uint32_t i = 0; i < 4; i++)
        rl_st32(m, at + 0x404 + 4 * i, 12u + 4 * i);
    CHECK(nvn_vk_begin(&r));
    uint64_t before = nvn_vk_submitted(), mv0[2], mv1[2];
    nvn_xfb_moves(mv0);
    nvn_cmd e;
    memset(&e, 0, sizeof e);
    e.op = NVN_CMD_RESUME_TRANSFORM_FEEDBACK;
    e.x[1] = a;
    CHECK_EQ(nvn_xfb_cmd(&r, &e), RL_OK);
    e.op = NVN_CMD_END_TRANSFORM_FEEDBACK;
    e.x[1] = b;
    CHECK_EQ(nvn_xfb_cmd(&r, &e), RL_OK);
    CHECK(nvn_vk_unsettled(nvn_gpu_guest(b + 4), 16));
    CHECK(!nvn_vk_unsettled(nvn_gpu_guest(b), 4));
    st.xfb.stride0 = 24;
    e.op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK;
    e.x[1] = k;
    CHECK_EQ(nvn_xfb_cmd(&r, &e), RL_OK);
    CHECK(st.xfb.on);
    e.op = NVN_CMD_END_TRANSFORM_FEEDBACK;
    CHECK_EQ(nvn_xfb_cmd(&r, &e), RL_OK);
    nvn_xfb_moves(mv1);
    CHECK_EQ(mv1[1], mv0[1] + 4);
    CHECK_EQ(mv1[0], mv0[0]);
    CHECK(nvn_vk_recording());
    CHECK_EQ(nvn_vk_submitted(), before);
    CHECK_EQ(rl_ld32(m, at + 0x604), 0xeeeeeeeeu);
    CHECK(nvn_vk_flush(&r));
    for (uint32_t i = 0; i < 4; i++) {
        CHECK_EQ(rl_ld32(m, at + 0x604 + 4 * i), 12u + 4 * i);
        CHECK_EQ(rl_ld32(m, at + 0x804 + 4 * i), 0u);
    }
    CHECK_EQ(rl_ld32(m, at + 0x600), 0xeeeeeeeeu);
    CHECK_EQ(rl_ld32(m, at + 0x800), 24u);
    uint32_t stride;
    CHECK(nvn_xfb_stride_known(k, &stride));
    CHECK_EQ(stride, 24);

    /* End/Pause writes one count vector, not four independent words. Force
     * CPU fallback over a mapped pool extending past the test VM limit. */
    uint64_t saved = hos.vm.size, out = at + 0x904;
    bool feedback = g.transform_feedback;
    g.transform_feedback = false;
    e.x[1] = gpu + 0x900;
    hos.vm.size = out + 8;
    int rc = nvn_xfb_cmd(&r, &e);
    hos.vm.size = saved;
    g.transform_feedback = feedback;
    CHECK_EQ(rc, RL_OK);
    CHECK_EQ(rl_ld64(m, out), UINT64_C(0xeeeeeeeeeeeeeeee));
    CHECK_EQ(rl_ld64(m, out + 8), UINT64_C(0xeeeeeeeeeeeeeeee));
    g.transform_feedback = false;
    rc = nvn_xfb_cmd(&r, &e);
    g.transform_feedback = feedback;
    CHECK_EQ(rc, RL_OK);
    CHECK_EQ(rl_ld64(m, out), 0u);
    CHECK_EQ(rl_ld64(m, out + 8), 0u);
    CHECK_EQ(rl_ld32(m, out - 4), 0xeeeeeeeeu);
    CHECK_EQ(rl_ld32(m, out + 16), 0xeeeeeeeeu);
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
    CHECK(!nvn_xfb_stride_known(k, &stride));
}

static void xfb_draw_stride_overwrite(bool mirror)
{
    rl_ctx *c = t_boot(NULL);
    if (mirror)
        CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + hp - 1) / hp * hp, pool = heap + 0x200;
    if (!T_NEED_NVN_READY() || !T_NEED_FEATURE("transform feedback byte counts", g.xfb_draw_stride_limit))
        return;
    CHECK(nvn_pool_make(pool, at, 4 * hp, 0));
    uint64_t gpu = nvn_pool_gpu(pool), ctrl = gpu + 0x400;
    CHECK(gpu != at);
    CHECK(!mirror || nvn_mirror_guest(at, 4 * hp));
    static nvn_gfx st;
    nvn_gfx_init(&st);
    st.xfb.stride0 = 24;
    st.render_mode = NVN_RENDER_NEVER;
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    nvn_cmd begin = { .op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK, .x = { 0, ctrl } };
    nvn_cmd draw = { .op = NVN_CMD_DRAW_TRANSFORM_FEEDBACK, .x = { 0, 0, ctrl } };
    nvn_cmd fill = { .op = NVN_CMD_CLEAR_BUFFER, .x = { 0, ctrl + 4, 4, 96 } };
    uint64_t before[NVN_XFB_AUTO_KINDS], after[NVN_XFB_AUTO_KINDS];
    CHECK_EQ(nvn_xfb_cmd(&r, &begin), RL_OK);
    CHECK_EQ(nvn_vk_cmd(&r, &fill), RL_OK);
    nvn_xfb_autos(before);
    CHECK_EQ(nvn_xfb_cmd(&r, &draw), RL_OK);
    nvn_xfb_autos(after);
    CHECK_EQ(after[NVN_XFB_AUTO_DEVICE] - before[NVN_XFB_AUTO_DEVICE], 1u);
    fill.x[1] = ctrl;
    fill.x[3] = 0;
    CHECK_EQ(nvn_vk_cmd(&r, &fill), RL_OK);
    CHECK(nvn_xfb_cmd(&r, &draw) != RL_OK);
    CHECK_EQ(nvn_xfb_cmd(&r, &begin), RL_OK);
    CHECK(nvn_vk_flush(&r));
    rl_st32(t_mem(), at + 0x400, 0);
    CHECK(nvn_xfb_cmd(&r, &draw) != RL_OK);
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
}

TEST(nvn_xfb_draw_dispatch_observes_a_later_stream_write_to_the_stride) { xfb_draw_stride_overwrite(false); }

TEST(nvn_xfb_mirrored_draw_dispatch_observes_a_later_stream_write_to_the_stride)
{
    xfb_draw_stride_overwrite(true);
    CHECK_EQ(rl_settings_set("nvn.memory", "auto"), RL_SETTING_OK);
}

TEST(nvn_xfb_counts_move_on_the_device_in_command_order) { xfb_counts_in_order(false); }

/** Mirrored control words must not force a CPU round trip either. */
TEST(nvn_xfb_mirrored_counts_move_on_the_device_in_command_order)
{
    xfb_counts_in_order(true);
    CHECK_EQ(rl_settings_set("nvn.memory", "auto"), RL_SETTING_OK);
}

static bool refuse_bind_copy(uint64_t guest, uint64_t size)
{
    (void)guest;
    (void)size;
    return false;
}

static void deferred_cut_case(bool reject)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), storage = heap + 0x100000;
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(heap, storage, 0x40000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(heap);
    nvn_cmdset *set = calloc(1, sizeof *set + 2 * sizeof(nvn_cmd));
    CHECK(set);
    set->refs = 1;
    set->n = 2;
    set->cmds[0] = (nvn_cmd){ .op = NVN_CMD_BIND_TEXTURES_DEFERRED, .x = { 0, 0, 0, 1, gpu + 0x40 } };
    set->cmds[1] = (nvn_cmd){ .op = NVN_CMD_REPORT_VALUE, .x = { 0, 53, gpu + 0x40 } };
    rl_st32(t_mem(), storage + 0x40, 41);
    nvn_deferred_snap producer, consumer;
    if (reject)
        nvn_range_read_guard = refuse_bind_copy;
    nvn_deferred_take(&producer, t_mem(), set);
    nvn_range_read_guard = NULL;
    CHECK_EQ(producer.n, reject ? 0u : 1u);
    set->n = 1;
    uint64_t cut;
    if (!reject) {
        cut = nvn_deferred_write_begin();
        nvn_publish((nvn_guest_view){ 0 }, storage + 0x40, 16, 53, 67);
        nvn_deferred_write_end();
        CHECK_EQ(rl_ld64(t_mem(), storage + 0x48), 67u);
        rl_st32(t_mem(), storage + 0x40, 101);
    }
    nvn_deferred_take(&consumer, t_mem(), set);
    CHECK_EQ(consumer.n, 1u);
    if (reject) {
        cut = nvn_deferred_write_begin();
        nvn_publish((nvn_guest_view){ 0 }, storage + 0x40, 16, 53, 67);
        nvn_deferred_write_end();
    }
    nvn_deferred_publish(cut, 1, 1, storage + 0x40, 53, 67, 0);
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay rr = { .c = c, .mem = t_mem(), .st = &st, .submit = 2, .deferred = &consumer };
    nvn_lock();
    int rc = nvn_vk_cmd(&rr, set->cmds);
    nvn_unlock();
    uint32_t seen = rl_ld32(st.bank2[0], NVN_BANK2_TEXTURES);
    nvn_deferred_drop(&consumer);
    nvn_deferred_drop(&producer);
    nvn_cmdset_release(set);
    CHECK_EQ(rc, RL_OK);
    CHECK_EQ(seen, reject ? 53u : 101u);
}

TEST(nvn_deferred_cut_preserves_a_cpu_store_after_report_visibility)
{
    deferred_cut_case(false);
}

TEST(nvn_deferred_cut_keeps_a_producer_after_a_failed_copy)
{
    deferred_cut_case(true);
}

#if defined(__linux__)
typedef struct bind_fault_case {
    replay r;
    uint64_t at, hp, gpu, off;
    VkBuffer buf;
    pthread_t worker;
    unsigned reads, phase;
    bool started, protected;
} bind_fault_case;

static _Thread_local bind_fault_case *bind_case;

static void *bind_fault_publish(void *arg)
{
    bind_fault_case *b = arg;
    uint64_t cut = nvn_deferred_write_begin();
    __atomic_store_n(&b->phase, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&b->phase, __ATOMIC_ACQUIRE) == 1)
        sched_yield();
    nvn_publish((nvn_guest_view){ 0 }, b->at + b->hp, 16, 53, 71);
    nvn_deferred_write_end();
    nvn_deferred_publish(cut, 1, 0, b->at + b->hp, 53, 71, 0);
    return NULL;
}

static bool bind_fault_preflight(uint64_t guest, uint64_t size)
{
    bind_fault_case *b = bind_case;
    if (size != 16 || guest != b->at + b->reads * b->hp)
        return false;
    if (++b->reads == 1)
        return true;
    nvn_range_read_guard = NULL;
    if (!nvn_mirror_sync(&b->r, false) || !nvn_vk_begin(&b->r))
        return false;
    VK(vkCmdFillBuffer)(g.cb, b->buf, b->off, b->hp * 2, 37);
    nvn_vk_barrier(g.cb);
    nvn_mirror_written(b->gpu, b->hp * 2);
    if (!nvn_vk_flush(&b->r))
        return false;
    b->protected = nvn_track_pend_any(b->at, 16) && nvn_track_pend_any(b->at + b->hp, 16);
    b->started = pthread_create(&b->worker, NULL, bind_fault_publish, b) == 0;
    if (!b->started)
        return false;
    while (!__atomic_load_n(&b->phase, __ATOMIC_ACQUIRE))
        sched_yield();
    __atomic_store_n(&b->phase, 2, __ATOMIC_RELEASE);
    return true;
}

TEST(nvn_deferred_cut_faults_after_preflight_while_publishing)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    if (!T_NEED_NVN_READY())
        return;
    nvn_mirror_on_demand_force(1);
    nvn_mirror_check_force(1, 0);
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    CHECK(nvn_pool_make(heap, at, 32 * hp, 0));
    bind_fault_case b = { .r = { .c = c, .mem = t_mem() }, .hp = hp, .at = at + 8 * hp,
                          .gpu = nvn_pool_gpu(heap) + 8 * hp };
    void *buf = NULL;
    CHECK(nvn_guest_buffer(b.at, 2 * hp, &buf, &b.off));
    b.buf = buf;
    nvn_cmdset *set = calloc(1, sizeof *set + 2 * sizeof(nvn_cmd));
    CHECK(set);
    set->refs = 1;
    set->n = 2;
    for (unsigned i = 0; i < 2; i++)
        set->cmds[i] = (nvn_cmd){ .op = NVN_CMD_BIND_TEXTURES_DEFERRED, .x = { 0, 0, i, 1, b.gpu + i * hp } };
    nvn_deferred_snap snap, producer = { 0 };
    nvn_deferred_producer(&producer);
    nvn_mirror_check before, after;
    nvn_mirror_check_take(&before);
    bind_case = &b;
    nvn_range_read_guard = bind_fault_preflight;
    nvn_deferred_take(&snap, t_mem(), set);
    nvn_range_read_guard = NULL;
    bind_case = NULL;
    if (b.started)
        CHECK_EQ(pthread_join(b.worker, NULL), 0);
    nvn_mirror_check_take(&after);
    nvn_deferred_drop(&producer);
    CHECK(b.protected && b.started);
    CHECK_EQ(snap.n, 2u);
    CHECK(after.land[NVN_LAND_READ] > before.land[NVN_LAND_READ]);
    CHECK(after.land[NVN_LAND_WRITE] > before.land[NVN_LAND_WRITE]);
    CHECK_EQ(rl_ld32(snap.bytes, snap.at[0]), 37u);
    CHECK_EQ(rl_ld32(snap.bytes, snap.at[1]), 53u);
    CHECK_EQ(rl_ld64(snap.bytes, snap.at[1] + 8), 71u);
    nvn_deferred_drop(&snap);
    nvn_cmdset_release(set);
    nvn_mirror_check_force(-1, 0);
    nvn_mirror_on_demand_force(-1);
    CHECK_EQ(rl_settings_set("nvn.memory", "auto"), RL_SETTING_OK);
}
#endif

TEST(nvn_deferred_binding_orders_published_reports_by_submit_and_position)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), storage = heap + 0x100000;
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(heap, storage, 0x40000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(heap);
    CHECK(gpu != storage);
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_cmdset *set = calloc(1, sizeof *set + sizeof(nvn_cmd));
    CHECK(set);
    set->refs = 1;
    set->n = 1;
    set->cmds[0] = (nvn_cmd){ .op = NVN_CMD_BIND_TEXTURES_DEFERRED, .x = { 0, 0, 0, 3, gpu + 0x40 } };
    rl_st32(t_mem(), storage + 0x40, 41);
    rl_st32(t_mem(), storage + 0x50, 97);
    nvn_deferred_snap snap, producer = { 0 };
    nvn_deferred_producer(&producer);
    nvn_deferred_take(&snap, t_mem(), set);
    nvn_deferred_drop(&producer);
    CHECK_EQ(snap.n, 1u);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    const uint32_t reports[][3] = { { 4, 1, 71 }, { 3, 2, 53 }, { 2, 8, 47 }, { 3, 4, 83 } };
    nvn_lock();
    for (unsigned i = 0; i < 4; i++) {
        r.submit = reports[i][0];
        r.pos = reports[i][1];
        const nvn_cmd value = { .op = NVN_CMD_REPORT_VALUE, .x = { 0, reports[i][2], gpu + 0x40 } };
        CHECK_EQ(nvn_vk_cmd(&r, &value), RL_OK);
        CHECK(nvn_vk_flush(&r));
        CHECK_EQ(rl_ld32(t_mem(), storage + 0x40), reports[i][2]);
    }
    rl_st32(t_mem(), storage + 0x40, 101);
    rl_st32(t_mem(), storage + 0x50, 103);
    nvn_deferred_now = &snap;
    const uint32_t binds[][3] = { { 3, 3, 53 }, { 2, 1, 41 }, { 3, 1, 47 }, { 3, 5, 83 }, { 4, 2, 71 } };
    uint32_t seen[5];
    for (unsigned i = 0; i < 5; i++) {
        r.submit = binds[i][0];
        r.pos = binds[i][1];
        CHECK_EQ(nvn_vk_cmd(&r, set->cmds), RL_OK);
        seen[i] = rl_ld32(st.bank2[0], NVN_BANK2_TEXTURES);
        CHECK_EQ(rl_ld32(st.bank2[0], NVN_BANK2_TEXTURES + 16), 97u);
    }
    nvn_deferred_now = NULL;
    nvn_unlock();
    nvn_deferred_drop(&snap);
    nvn_cmdset_release(set);
    for (unsigned i = 0; i < 5; i++)
        CHECK_EQ(seen[i], binds[i][2]);
}

TEST(nvn_live_deferred_binding_observes_an_earlier_pending_report)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t pool = heap, storage = heap + 0x100000;
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, storage, 0x40000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != storage);
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    rl_st32(t_mem(), storage + 0x40, 41);
    const nvn_cmd value = { .op = NVN_CMD_REPORT_VALUE, .x = { 0, 53, gpu + 0x40 } };
    const nvn_cmd bind = { .op = NVN_CMD_BIND_TEXTURES_DEFERRED, .x = { 0, 0, 0, 1, gpu + 0x40 } };
    nvn_lock();
    CHECK_EQ(nvn_vk_cmd(&r, &value), RL_OK);
    CHECK(nvn_counters_report_due(storage + 0x40, 4));
    CHECK_EQ(rl_ld32(t_mem(), storage + 0x40), 41u);
    CHECK_EQ(nvn_vk_cmd(&r, &bind), RL_OK);
    uint32_t handle = rl_ld32(st.bank2[0], NVN_BANK2_TEXTURES);
    CHECK(nvn_vk_flush(&r));
    nvn_unlock();
    CHECK_EQ(rl_ld32(t_mem(), storage + 0x40), 53u);
    CHECK_EQ(handle, 53u);
}

TEST(nvn_mesh_count_observes_an_earlier_pending_report)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t pool = heap, storage = heap + 0x100000;
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, storage, 0x40000, 0x18c));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != storage);
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    st.render_mode = NVN_RENDER_ALWAYS;
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    rl_st32(t_mem(), storage + 0x40, 1);
    rl_st32(t_mem(), storage + 0x100, 1);
    const nvn_cmd value = { .op = NVN_CMD_REPORT_VALUE, .x = { 0, 0, gpu + 0x40 } };
    const nvn_cmd draw = { .op = NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT_COUNT,
                           .x = { 0, gpu + 0x100, gpu + 0x40, 4, 16 } };
    nvn_lock();
    CHECK_EQ(nvn_vk_cmd(&r, &value), RL_OK);
    CHECK(nvn_counters_report_due(storage + 0x40, 4));
    CHECK_EQ(rl_ld32(t_mem(), storage + 0x40), 1u);
    CHECK_EQ(nvn_vk_cmd(&r, &draw), RL_OK);
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(rl_ld32(t_mem(), storage + 0x40), 0u);
    nvn_unlock();

}

/**
 * An indirect draw's count and records read on the CPU hold what the GPU would read when the draw runs: a write
 * recorded into the open batch submits and waits for it; a write in a batch already submitted and maybe still running
 * is waited for, leaving the open batch open; bytes no recorded or running work writes are read at once, with no
 * submit. Each read finds the value the device wrote.
 */
TEST(nvn_indirect_draw_reads_wait_only_for_the_work_that_writes_them)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "import"), RL_SETTING_OK);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, size = 4 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at);
    CHECK(!nvn_mirror_guest(at, size));
    void *buf = NULL;
    uint64_t off = 0;
    CHECK(nvn_guest_buffer(nvn_gpu_guest(gpu), 16, &buf, &off));
    memset(m + at, 0, 0x1000);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    uint64_t n0[3], n1[3];
    /* a batch already submitted writes the count: the read waits for it, the batch recorded after stays open */
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdFillBuffer)(g.cb, (VkBuffer)buf, off + 0x100, 4, 7u);
    nvn_vk_mark_write_range(nvn_gpu_guest(gpu + 0x100), 4);
    CHECK(nvn_vk_submit(&r));
    CHECK(nvn_vk_pending_write(nvn_gpu_guest(gpu + 0x100), 4) || rl_ld32(m, at + 0x100) == 7u);
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdFillBuffer)(g.cb, (VkBuffer)buf, off + 0x800, 4, 1u);
    nvn_draw_indirect_counts(n0);
    uint64_t before = nvn_vk_submitted();
    CHECK(nvn_draw_indirect_settle(&r, nvn_gpu_guest(gpu + 0x100), 4));
    nvn_draw_indirect_counts(n1);
    CHECK_EQ(rl_ld32(m, at + 0x100), 7u);
    CHECK(nvn_vk_recording());
    CHECK_EQ(nvn_vk_submitted(), before);
    CHECK_EQ(n1[0], n0[0]); /* waited in flight, or read at once once the batch had retired; never submitted */
    CHECK_EQ(n1[1] + n1[2], n0[1] + n0[2] + 1);
    /* the open batch writes the records: it is submitted and waited for */
    VK(vkCmdFillBuffer)(g.cb, (VkBuffer)buf, off + 0x200, 20, 9u);
    nvn_vk_mark_write_range(nvn_gpu_guest(gpu + 0x200), 20);
    nvn_draw_indirect_counts(n0);
    CHECK(nvn_draw_indirect_settle(&r, nvn_gpu_guest(gpu + 0x200), 20));
    nvn_draw_indirect_counts(n1);
    CHECK_EQ(n1[0], n0[0] + 1);
    CHECK(!nvn_vk_recording());
    CHECK_EQ(rl_ld32(m, at + 0x200), 9u);
    CHECK_EQ(rl_ld32(m, at + 0x210), 9u);
    /* nothing recorded or running writes them: read at once, nothing submitted */
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdFillBuffer)(g.cb, (VkBuffer)buf, off + 0x800, 4, 2u);
    nvn_draw_indirect_counts(n0);
    before = nvn_vk_submitted();
    CHECK(nvn_draw_indirect_settle(&r, nvn_gpu_guest(gpu + 0x300), 20));
    nvn_draw_indirect_counts(n1);
    CHECK_EQ(n1[2], n0[2] + 1);
    CHECK(nvn_vk_recording());
    CHECK_EQ(nvn_vk_submitted(), before);
    CHECK(nvn_vk_flush(&r));
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
}

static PFN_vkWaitForFences indirect_wait;
static _Thread_local VkFence redirect_fence;
static _Thread_local VkSemaphore redirect_gate;

static VkResult release_redirect(VkDevice dev, uint32_t n, const VkFence *fences, VkBool32 all, uint64_t timeout)
{
    if (redirect_gate && n == 1 && fences[0] == redirect_fence) {
        VkSemaphoreSignalInfo signal = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
                                         .semaphore = redirect_gate, .value = 2 };
        VkResult rc = VK(vkSignalSemaphore)(dev, &signal);
        if (rc != VK_SUCCESS)
            return rc;
        redirect_gate = 0;
    }
    return indirect_wait(dev, n, fences, all, timeout);
}

TEST(nvn_indirect_draw_rechecks_a_redirect_after_waiting_for_an_older_writer)
{
    CHECK_EQ(setenv("RELIFT_NVN_SUBMIT_THREAD", "0", 1), 0);
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "import"), RL_SETTING_OK);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x100;
    if (!T_NEED_NVN_READY() || !T_NEED_FEATURE("timeline signals", g.timeline_ok))
        return;
    for (unsigned i = 0; i < 10000 && !nvn_vk_test_probe_done(); i++)
        rl_sleep_ns(1000000);
    CHECK(nvn_vk_test_probe_done());
    uint64_t arg = at + 0x40000, args = heap + 0x200;
    char list[64];
    snprintf(list, sizeof list, "0x%llx:0x%llx", (unsigned long long)arg, (unsigned long long)(4 * hp));
    nvn_mirror_pools_force(list);
    CHECK(nvn_pool_make(pool, at, 4 * hp, 0));
    CHECK(nvn_pool_make(args, arg, 4 * hp, 0));
    CHECK(nvn_mirror_guest(arg, 16));
    CHECK(!nvn_mirror_guest(at, 4 * hp));
    uint64_t gpu = nvn_pool_gpu(pool), input = nvn_pool_gpu(args);
    CHECK_EQ((gpu + 0x300) >> 32, (gpu + 0x104) >> 32);
    char dir[PATH_MAX], path[PATH_MAX + 16];
    CHECK(t_mkdtemp(dir, sizeof dir, "redirect-XXXXXX"));
    snprintf(path, sizeof path, "%s/table.rlspv", dir);
    FILE *f = fopen(path, "wb");
    CHECK(f);
    CHECK_EQ(fwrite(xfb_spv, 1, sizeof xfb_spv, f), sizeof xfb_spv);
    CHECK_EQ(fclose(f), 0);
    uint8_t iface[sizeof xfb_spi];
    memcpy(iface, xfb_spi, sizeof iface);
    CHECK_EQ(rl_ld32(iface, 92), NVN_IFACE_GLOBAL_STORE);
    rl_st32(iface, 96, 1);
    rl_st32(iface, 100, 0);
    snprintf(path, sizeof path, "%s/table.rlspi", dir);
    f = fopen(path, "wb");
    CHECK(f);
    CHECK_EQ(fwrite(iface, 1, sizeof iface, f), sizeof iface);
    CHECK_EQ(fclose(f), 0);
    CHECK(nvn_shader_added_read(dir) > 0);
    CHECK_EQ(remove(path), 0);
    snprintf(path, sizeof path, "%s/table.rlspv", dir);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(remove(dir), 0);
    uint64_t code = heap + 0x2000, ctl = heap + 0x3000;
    static const uint8_t end[16] = { 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03, 7 };
    memcpy(t_mem() + code, end, sizeof end);
    for (int i = 0; i < 3; i++)
        rl_st32(t_mem(), ctl + 0x58 + 4 * i, 1);
    t_mem()[ctl + 0xba] = 16;
    static nvn_gfx st;
    nvn_gfx_init(&st);
    st.code[NVN_STAGE_COMPUTE] = code;
    st.control[NVN_STAGE_COMPUTE] = ctl;
    st.consts[NVN_STAGE_COMPUTE].addr = arg;
    st.consts[NVN_STAGE_COMPUTE].size = 16;
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    rl_st64(t_mem(), arg, gpu + 0x300);
    rl_st32(t_mem(), arg + 8, 7);
    rl_st32(t_mem(), at + 0x104, UINT32_MAX);
    nvn_lock();
    CHECK(nvn_mirror_sync(&r, false));
    VkSemaphoreTypeCreateInfo type = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                       .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type };
    VkSemaphore sem;
    CHECK_EQ(VK(vkCreateSemaphore)(g.dev, &info, NULL, &sem), VK_SUCCESS);
    indirect_wait = VK(vkWaitForFences);
    g.fns.f[VKG_vkWaitForFences] = (void (*)(void))release_redirect;
    const nvn_cmd base = { .op = NVN_CMD_CLEAR_BUFFER, .x = { 0, gpu + 0x100, 4, 3 } };
    const nvn_cmd change = { .op = NVN_CMD_CLEAR_BUFFER, .x = { 0, input, 4, (uint32_t)(gpu + 0x104) } };
    CHECK_EQ(nvn_vk_cmd(&r, &base), RL_OK);
    CHECK_EQ(nvn_vk_cmd(&r, &change), RL_OK);
    nvn_vk_hold_next_submit(sem, 1);
    CHECK(nvn_vk_submit(&r));
    uint64_t first = nvn_vk_submitted();
    const nvn_cmd dispatch = { .op = NVN_CMD_DISPATCH_COMPUTE, .x = { 0, 1, 1, 1 } };
    CHECK_EQ(nvn_vk_cmd(&r, &dispatch), RL_OK);
    CHECK_EQ(nvn_vk_submitted(), first);
    redirect_fence = g.fence;
    redirect_gate = sem;
    nvn_vk_hold_next_submit(sem, 2);
    CHECK(nvn_vk_submit(&r));
    CHECK(nvn_vk_finished() < first);
    CHECK(g.unused_while_pending);
    VkSemaphoreSignalInfo ready = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
                                    .semaphore = sem, .value = 1 };
    CHECK_EQ(VK(vkSignalSemaphore)(g.dev, &ready), VK_SUCCESS);
    CHECK(nvn_vk_pending_write(at + 0x100, 20));
    CHECK(nvn_draw_indirect_settle(&r, at + 0x100, 20));
    nvn_indirect_draw record;
    nvn_indirect_record(r.mem + at + 0x100, true, &record);
    bool pending = nvn_vk_pending_write(at + 0x100, 20);
    CHECK(nvn_vk_settle());
    g.fns.f[VKG_vkWaitForFences] = (void (*)(void))indirect_wait;
    VK(vkDestroySemaphore)(g.dev, sem, NULL);
    nvn_unlock();
    CHECK_EQ(record.instances, 7u);
    CHECK(!pending);
    CHECK_EQ(rl_ld32(r.mem, at + 0x100), 3u);
    CHECK_EQ(rl_ld32(r.mem, at + 0x104), 7u);
    c->x[0] = args;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
}

/**
 * An indirect draw's words in a mirrored pool settle as words in an imported one: the indirect words a batch
 * already submitted wrote are waited for in flight and land in guest memory, with the open batch left open and nothing
 * submitted; words no work writes are read at once; words the open batch writes still submit it and wait.
 */
TEST(nvn_indirect_draw_reads_in_a_mirror_wait_only_for_their_writers)
{
    rl_ctx *c = t_boot(NULL);
    CHECK_EQ(rl_settings_set("nvn.memory", "mirror"), RL_SETTING_OK);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x60000 + hp - 1) / hp * hp, size = 4 * hp, pool = heap + 0x300;
    uint8_t *m = t_mem();
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at);
    CHECK(nvn_mirror_guest(at, size));
    replay r;
    memset(&r, 0, sizeof r);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    r.c = c;
    r.mem = m;
    r.st = &st;
    memset(m + at, 0xee, 0x1000);
    /* Mirrored transform-feedback controls move on the CPU, so use a transfer that
     * actually writes the mirror in the recorded batch, as a shader writer would. */
    const uint32_t words[] = { 12, 16, 20, 24 };
    void *buf = NULL;
    uint64_t off = 0;
    CHECK(nvn_guest_buffer(at, size, &buf, &off));
    CHECK(nvn_mirror_sync(&r, false));
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdUpdateBuffer)(g.cb, (VkBuffer)buf, off + 0x604, sizeof words, words);
    nvn_vk_barrier(g.cb);
    nvn_mirror_written(gpu + 0x604, sizeof words);
    nvn_vk_mark_write_range(at + 0x604, sizeof words);
    CHECK(nvn_vk_submit(&r));
    CHECK(nvn_vk_begin(&r));
    uint64_t n0[3], n1[3], before = nvn_vk_submitted();
    nvn_draw_indirect_counts(n0);
    CHECK(nvn_draw_indirect_settle(&r, nvn_gpu_guest(gpu + 0x604), 16));
    nvn_draw_indirect_counts(n1);
    for (uint32_t i = 0; i < 4; i++)
        CHECK_EQ(rl_ld32(m, at + 0x604 + 4 * i), 12u + 4 * i);
    CHECK(nvn_vk_recording());
    CHECK_EQ(nvn_vk_submitted(), before);
    CHECK_EQ(n1[0], n0[0]);
    /* words no recorded or running work writes: read at once, nothing submitted */
    nvn_draw_indirect_counts(n0);
    CHECK(nvn_draw_indirect_settle(&r, nvn_gpu_guest(gpu + 0x300), 20));
    nvn_draw_indirect_counts(n1);
    CHECK(nvn_vk_recording());
    CHECK_EQ(nvn_vk_submitted(), before);
    CHECK_EQ(n1[0], n0[0]);
    /* the open batch writes the words: it is submitted and waited for, and they land */
    VK(vkCmdUpdateBuffer)(g.cb, (VkBuffer)buf, off + 0x804, sizeof words, words);
    nvn_vk_barrier(g.cb);
    nvn_mirror_written(gpu + 0x804, sizeof words);
    nvn_vk_mark_write_range(at + 0x804, sizeof words);
    CHECK(nvn_vk_recording_writes(at + 0x804, sizeof words));
    nvn_draw_indirect_counts(n0);
    CHECK(nvn_draw_indirect_settle(&r, nvn_gpu_guest(gpu + 0x804), 16));
    nvn_draw_indirect_counts(n1);
    CHECK_EQ(n1[0], n0[0] + 1);
    CHECK(!nvn_vk_recording());
    for (uint32_t i = 0; i < 4; i++)
        CHECK_EQ(rl_ld32(m, at + 0x804 + 4 * i), 12u + 4 * i);
    CHECK(nvn_vk_flush(&r));
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
    CHECK_EQ(rl_settings_set("nvn.memory", "auto"), RL_SETTING_OK);
}

/**
 * @brief Compute program (glslang, SPIR-V 1.5), 64 invocations, its shared array as long as specialization constant 3
 * says: invocation i writes i * 7 + 1 to the array's word length - 64 + i, then after a barrier copies the word of
 * invocation (i + 1) % 64 to out[i]; invocation 0 writes the length to out[64].
 */
static const uint32_t top_spv[] = {
    0x07230203, 0x00010500, 0x000d000b, 0x00000043, 0x00000000, 0x00020011,
    0x00000001, 0x00020011, 0x0000000b, 0x00020011, 0x000014e3, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e,
    0x000014e4, 0x00000001, 0x0008000f, 0x00000005, 0x00000004, 0x6e69616d,
    0x00000000, 0x0000000a, 0x0000000f, 0x00000025, 0x00060010, 0x00000004,
    0x00000011, 0x00000040, 0x00000001, 0x00000001, 0x00040047, 0x0000000a,
    0x0000000b, 0x0000001d, 0x00040047, 0x0000000c, 0x00000001, 0x00000003,
    0x00040047, 0x0000001e, 0x00000006, 0x00000004, 0x00030047, 0x0000001f,
    0x00000002, 0x00050048, 0x0000001f, 0x00000000, 0x00000023, 0x00000000,
    0x00030047, 0x00000023, 0x00000002, 0x00050048, 0x00000023, 0x00000000,
    0x00000023, 0x00000000, 0x00040047, 0x00000042, 0x0000000b, 0x00000019,
    0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015,
    0x00000006, 0x00000020, 0x00000000, 0x00040020, 0x00000009, 0x00000001,
    0x00000006, 0x0004003b, 0x00000009, 0x0000000a, 0x00000001, 0x00040032,
    0x00000006, 0x0000000c, 0x00000001, 0x0004001c, 0x0000000d, 0x00000006,
    0x0000000c, 0x00040020, 0x0000000e, 0x00000004, 0x0000000d, 0x0004003b,
    0x0000000e, 0x0000000f, 0x00000004, 0x0004002b, 0x00000006, 0x00000010,
    0x00000040, 0x00060034, 0x00000006, 0x00000011, 0x00000082, 0x0000000c,
    0x00000010, 0x0004002b, 0x00000006, 0x00000015, 0x00000007, 0x0004002b,
    0x00000006, 0x00000017, 0x00000001, 0x00040020, 0x00000019, 0x00000004,
    0x00000006, 0x0004002b, 0x00000006, 0x0000001b, 0x00000002, 0x0004002b,
    0x00000006, 0x0000001c, 0x00000108, 0x00030027, 0x0000001d, 0x000014e5,
    0x0003001d, 0x0000001e, 0x00000006, 0x0003001e, 0x0000001f, 0x0000001e,
    0x00040020, 0x0000001d, 0x000014e5, 0x0000001f, 0x00040015, 0x00000022,
    0x00000040, 0x00000000, 0x0003001e, 0x00000023, 0x00000022, 0x00040020,
    0x00000024, 0x00000009, 0x00000023, 0x0004003b, 0x00000024, 0x00000025,
    0x00000009, 0x00040015, 0x00000026, 0x00000020, 0x00000001, 0x0004002b,
    0x00000026, 0x00000027, 0x00000000, 0x00040020, 0x00000028, 0x00000009,
    0x00000022, 0x00060034, 0x00000006, 0x0000002e, 0x00000082, 0x0000000c,
    0x00000010, 0x0004002b, 0x00000006, 0x00000031, 0x0000003f, 0x00040020,
    0x00000036, 0x000014e5, 0x00000006, 0x0004002b, 0x00000006, 0x00000039,
    0x00000000, 0x00020014, 0x0000003a, 0x0004002b, 0x00000026, 0x0000003f,
    0x00000040, 0x00040017, 0x00000041, 0x00000006, 0x00000003, 0x0006002c,
    0x00000041, 0x00000042, 0x00000010, 0x00000017, 0x00000017, 0x00050036,
    0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x0004003d, 0x00000006, 0x0000000b, 0x0000000a, 0x00050080, 0x00000006,
    0x00000013, 0x00000011, 0x0000000b, 0x00050084, 0x00000006, 0x00000016,
    0x0000000b, 0x00000015, 0x00050080, 0x00000006, 0x00000018, 0x00000016,
    0x00000017, 0x00050041, 0x00000019, 0x0000001a, 0x0000000f, 0x00000013,
    0x0003003e, 0x0000001a, 0x00000018, 0x000400e0, 0x0000001b, 0x0000001b,
    0x0000001c, 0x00050041, 0x00000028, 0x00000029, 0x00000025, 0x00000027,
    0x0004003d, 0x00000022, 0x0000002a, 0x00000029, 0x00040078, 0x0000001d,
    0x0000002b, 0x0000002a, 0x00050080, 0x00000006, 0x00000030, 0x0000000b,
    0x00000017, 0x000500c7, 0x00000006, 0x00000032, 0x00000030, 0x00000031,
    0x00050080, 0x00000006, 0x00000033, 0x0000002e, 0x00000032, 0x00050041,
    0x00000019, 0x00000034, 0x0000000f, 0x00000033, 0x0004003d, 0x00000006,
    0x00000035, 0x00000034, 0x00060041, 0x00000036, 0x00000037, 0x0000002b,
    0x00000027, 0x0000000b, 0x0005003e, 0x00000037, 0x00000035, 0x00000002,
    0x00000004, 0x000500aa, 0x0000003a, 0x0000003b, 0x0000000b, 0x00000039,
    0x000300f7, 0x0000003d, 0x00000000, 0x000400fa, 0x0000003b, 0x0000003c,
    0x0000003d, 0x000200f8, 0x0000003c, 0x00060041, 0x00000036, 0x00000040,
    0x0000002b, 0x00000027, 0x0000003f, 0x0005003e, 0x00000040, 0x0000000c,
    0x00000002, 0x00000004, 0x000200f9, 0x0000003d, 0x000200f8, 0x0000003d,
    0x000100fd, 0x00010038,
};

TEST(nvn_compute_shared_memory_is_the_size_the_control_section_declares)
{
    uint8_t ctl[0x100];
    memset(ctl, 0, sizeof ctl);
    uint32_t words = 0;
    rl_st32(ctl, NVN_CONTROL_SHARED_BYTES, 0x6000);
    CHECK(nvn_compute_shared_words(ctl, 0, NVN_CONTROL_SHARED_BYTES, 49152, &words));
    CHECK_EQ(words, 0x1800u);
    rl_st32(ctl, NVN_CONTROL_SHARED_BYTES, 608);
    CHECK(nvn_compute_shared_words(ctl, 0, NVN_CONTROL_SHARED_BYTES, 49152, &words));
    CHECK_EQ(words, 152u);
    rl_st32(ctl, NVN_CONTROL_SHARED_BYTES, 6);
    CHECK(nvn_compute_shared_words(ctl, 0, NVN_CONTROL_SHARED_BYTES, 49152, &words));
    CHECK_EQ(words, 2u);
    rl_st32(ctl, NVN_CONTROL_SHARED_BYTES, 0);
    CHECK(nvn_compute_shared_words(ctl, 0, NVN_CONTROL_SHARED_BYTES, 49152, &words));
    CHECK_EQ(words, 1u);
    rl_st32(ctl, NVN_CONTROL_SHARED_BYTES, 49156);
    CHECK(!nvn_compute_shared_words(ctl, 0, NVN_CONTROL_SHARED_BYTES, 49152, &words));
}

TEST(nvn_a_program_writing_at_the_top_of_its_declared_shared_memory_keeps_its_data)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, size = 4 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at);
    /* The control section of a program declaring 0x5e80 + 64 * 4 bytes, past the 16 KiB a dispatch gave before. */
    uint64_t ctl = heap + 0x10000;
    memset(m + ctl, 0, 0x100);
    rl_st32(m, ctl + NVN_CONTROL_SHARED_BYTES, 0x5e80 + 0x100);
    uint32_t words = 0;
    CHECK(nvn_compute_shared_words(m, ctl, NVN_CONTROL_SHARED_BYTES, g.max_compute_shared, &words));
    CHECK_EQ(words, (0x5e80u + 0x100u) / 4u);
    memset(m + at, 0, 0x400);
    VkSpecializationMapEntry se = { NVN_SHARED_SPEC, 0, 4 };
    VkSpecializationInfo si = { .mapEntryCount = 1, .pMapEntries = &se, .dataSize = 4, .pData = &words };
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                     .codeSize = sizeof top_spv,
                                     .pCode = top_spv };
    VkPushConstantRange pcr = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = 8 };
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
                                                   .pName = "main",
                                                   .pSpecializationInfo = &si },
                                        .layout = pl };
    CHECK_EQ(VK(vkCreateComputePipelines)(g.dev, NULL, 1, &cpi, NULL, &pipe), VK_SUCCESS);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    CHECK(nvn_vk_begin(&r));
    uint64_t out = gpu + 0x100;
    VK(vkCmdBindPipeline)(g.cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    VK(vkCmdPushConstants)(g.cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof out, &out);
    VK(vkCmdDispatch)(g.cb, 1, 1, 1);
    nvn_vk_barrier(g.cb);
    CHECK(nvn_vk_flush(&r));
    for (uint32_t i = 0; i < 64; i++)
        CHECK_EQ(rl_ld32(m, at + 0x100 + 4 * i), ((i + 1) & 63) * 7 + 1);
    CHECK_EQ(rl_ld32(m, at + 0x100 + 4 * 64), words);
    VK(vkDestroyPipeline)(g.dev, pipe, NULL);
    VK(vkDestroyPipelineLayout)(g.dev, pl, NULL);
    VK(vkDestroyShaderModule)(g.dev, sm, NULL);
}

/**
 * A register-handle program's handle loads (NVN_IFACE_HANDLE_LOAD) name the ids at the offsets their ops compute from
 * the stage's banks, in its storage slot: SEL's two sides both, no other entry of the table; a load whose word a GPU
 * write recorded earlier may still change, or an op the runtime does not know, names none (the caller sweeps all).
 */
TEST(nvn_handle_loads_name_the_ids_their_table_entries_hold)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, size = 4 * hp, pool = heap + 0x100;
    uint8_t *m = t_mem();
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at);
    memset(m + at, 0, 0x1000);
    for (uint32_t e = 0; e < 16; e++) {
        uint32_t w = (7000u + e) | 3u << 20;
        memcpy(m + at + 0x10 + 32 * e, &w, 4);
    }
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.c = c;
    r.mem = m;
    r.st = &st;
    st.gstorage[1][1].addr = gpu;
    st.gstorage[1][1].size = 0x1000;
    uint32_t idx = 3u | 0x80000000u, add = 2;
    memcpy(st.bank2[1] + 0x84, &idx, 4);
    memcpy(st.bank2[1] + 0x2ec, &add, 4);
    /* program 006ad758's: SEL(((c2[0x84] & 0xfffff) + c2[0x2ec]) << 5 + 0x10, 0x10) + 0 */
    nvn_iface_rec recs[] = {
        { NVN_IFACE_REGISTER_HANDLES, 0, 0, 0 }, { NVN_IFACE_HANDLE_LOAD, 1, 15, 0 },
        { NVN_IFACE_HANDLE_OP, NVN_HOP_CBUF, 2, 0x84 }, { NVN_IFACE_HANDLE_OP, NVN_HOP_IMM, 0xfffff, 0 },
        { NVN_IFACE_HANDLE_OP, NVN_HOP_IMM, 0, 0 }, { NVN_IFACE_HANDLE_OP, NVN_HOP_LOP3, 0xc0, 0 },
        { NVN_IFACE_HANDLE_OP, NVN_HOP_CBUF, 2, 0x2ec }, { NVN_IFACE_HANDLE_OP, NVN_HOP_ADD, 0, 0 },
        { NVN_IFACE_HANDLE_OP, NVN_HOP_IMM, 0, 0 }, { NVN_IFACE_HANDLE_OP, NVN_HOP_ADD, 0, 0 },
        { NVN_IFACE_HANDLE_OP, NVN_HOP_SHL, 5, 0 }, { NVN_IFACE_HANDLE_OP, NVN_HOP_IMM, 0x10, 0 },
        { NVN_IFACE_HANDLE_OP, NVN_HOP_ADD, 0, 0 }, { NVN_IFACE_HANDLE_OP, NVN_HOP_IMM, 0x10, 0 },
        { NVN_IFACE_HANDLE_OP, NVN_HOP_UNION, 2, 0 }, { NVN_IFACE_HANDLE_OP, NVN_HOP_IMM, 0, 0 },
        { NVN_IFACE_HANDLE_OP, NVN_HOP_ADD, 0, 0 },
    };
    nvn_module mod;
    memset(&mod, 0, sizeof mod);
    mod.recs = recs;
    mod.nrecs = sizeof recs / sizeof recs[0];
    mod.register_handles = mod.handles_traced = true;
    uint32_t ids[4096];
    int why = -1;
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 2u);
    CHECK_EQ(why, 0);
    /* entry 5 (3 + 2) and the SEL's other side, entry 0 */
    CHECK((ids[0] == 7005 && ids[1] == 7000) || (ids[0] == 7000 && ids[1] == 7005));
    /* the bank word names another entry: the ids follow it */
    idx = 9u | 0x80000000u;
    memcpy(st.bank2[1] + 0x84, &idx, 4);
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 2u);
    CHECK(ids[0] == 7011 || ids[1] == 7011);
    CHECK(ids[0] != 7005 && ids[1] != 7005);
    /* a slot too short for the entry: none, the caller sweeps */
    st.gstorage[1][1].size = 0x100;
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 0u);
    CHECK_EQ(why, 2);
    st.gstorage[1][1].size = 0x1000;
    /* an op it does not know: none */
    recs[5].bank = 99;
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 0u);
    CHECK_EQ(why, 1);
    recs[5].bank = NVN_HOP_LOP3;
    /* program b0389b0e's light loop: an entry index loaded from memory (any value) times 0x60 plus 0x60. 0x60 is 3 << 5
     * and 3 is odd, so the offset is any multiple of 32: every such word of the slot, and no other */
    uint32_t w6[3] = { 6001, 6002, 6003 };
    memcpy(m + at + 0x120, &w6[0], 4);
    memcpy(m + at + 0x140, &w6[1], 4);
    memcpy(m + at + 0x124, &w6[2], 4);
    nvn_iface_rec any[] = {
        { NVN_IFACE_REGISTER_HANDLES, 0, 0, 0 },      { NVN_IFACE_HANDLE_LOAD, 1, 5, 0 },
        { NVN_IFACE_HANDLE_OP, NVN_HOP_ANY, 0, 0 },   { NVN_IFACE_HANDLE_OP, NVN_HOP_IMM, 0x60, 0 },
        { NVN_IFACE_HANDLE_OP, NVN_HOP_MUL, 0, 0 },   { NVN_IFACE_HANDLE_OP, NVN_HOP_IMM, 0x60, 0 },
        { NVN_IFACE_HANDLE_OP, NVN_HOP_ADD, 0, 0 },
    };
    mod.recs = any;
    mod.nrecs = sizeof any / sizeof any[0];
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 3u);
    CHECK_EQ(why, 0);
    bool saw[3] = { false, false, false };
    for (uint32_t k = 0; k < 3; k++) {
        CHECK(ids[k] != 6003 && ids[k] < 7000);
        saw[0] |= ids[k] == 0;
        saw[1] |= ids[k] == 6001;
        saw[2] |= ids[k] == 6002;
    }
    CHECK(saw[0] && saw[1] && saw[2]);
    /* any value shifted left by 4: every 16-byte word, which reaches the 7000 entries too */
    any[1].offset = 2;
    any[3] = (nvn_iface_rec){ NVN_IFACE_HANDLE_OP, NVN_HOP_SHL, 4, 0 };
    mod.nrecs = 4;
    /* 0, 7000..7015, 6001 and 6002 */
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 19u);
    memset(m + at + 0x120, 0, 0x30);
    mod.recs = recs;
    mod.nrecs = sizeof recs / sizeof recs[0];
    /* a GPU write recorded into the batch over the entry: none, so every registered texture is swept */
    CHECK(nvn_vk_begin(&r));
    nvn_vk_mark_write_range(nvn_gpu_guest(gpu + 0x10 + 32 * 11), 4);
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 0u);
    CHECK_EQ(why, 3);
    CHECK(nvn_vk_flush(&r));
    /* a batch that may write anywhere only through a dispatch whose store records range every store (af94d6df's
     * append counter): its ranges stand for it. A range that ends at the entry's first byte leaves it settled; one
     * that reaches its last byte does not. */
    uint64_t e5 = nvn_gpu_guest(gpu + 0x10 + 32 * 5), e0 = nvn_gpu_guest(gpu + 0x10);
    uint64_t lo1[1] = { e5 - 75 }, hi1[1] = { e5 };
    CHECK(nvn_vk_begin(&r));
    nvn_vk_mark_write();
    nvn_vk_mark_write_ranged(lo1, hi1, 1);
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 2u);
    CHECK_EQ(why, 0);
    CHECK(nvn_vk_flush(&r));
    lo1[0] = e0 + 3;
    hi1[0] = e0 + 4;
    CHECK(nvn_vk_begin(&r));
    nvn_vk_mark_write();
    nvn_vk_mark_write_ranged(lo1, hi1, 1);
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 0u);
    CHECK_EQ(why, 3);
    CHECK(nvn_vk_flush(&r));
    /* a store that may escape its range (no records, or ranges it could not read: n UINT32_MAX), another mark
     * without ranges, or a second dispatch with no bind mark of its own: the batch writes anywhere */
    lo1[0] = e5 - 75;
    hi1[0] = e5;
    CHECK(nvn_vk_begin(&r));
    nvn_vk_mark_write();
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 0u);
    CHECK_EQ(why, 3);
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_vk_begin(&r));
    nvn_vk_mark_write();
    nvn_vk_mark_write_ranged(lo1, hi1, UINT32_MAX);
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 0u);
    CHECK_EQ(why, 3);
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_vk_begin(&r));
    nvn_vk_mark_write();
    nvn_vk_mark_write_ranged(lo1, hi1, 1);
    nvn_vk_mark_write();
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 0u);
    CHECK_EQ(why, 3);
    CHECK(nvn_vk_flush(&r));
    CHECK(nvn_vk_begin(&r));
    nvn_vk_mark_write();
    nvn_vk_mark_write_ranged(lo1, hi1, 1);
    nvn_vk_mark_write_ranged(lo1, hi1, 1);
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 0u);
    CHECK_EQ(why, 3);
    CHECK(nvn_vk_flush(&r));
    /* An exact copy/store noted after a ranged write-anywhere mark still counts. */
    CHECK(nvn_vk_begin(&r));
    nvn_vk_mark_write();
    nvn_vk_mark_write_ranged(lo1, hi1, 1);
    nvn_vk_mark_write_range(e0 + 8, 8);
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 2u);
    CHECK_EQ(why, 0);
    nvn_vk_mark_write_range(e0, 8);
    CHECK_EQ(nvn_draw_handle_load_ids(&r, &mod, 1, ids, &why), 0u);
    CHECK_EQ(why, 3);
    CHECK(nvn_vk_flush(&r));
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, m);
}

/**
 * A draw that captures transform feedback on the host's path writes its bound buffers and nothing else of guest
 * memory (Vulkan writes no vertex past a buffer's size; the counters are the runtime's own buffer): the batch holds
 * the buffers' ranges, and a CPU read of other guest memory does not wait for it.
 */
TEST(nvn_xfb_draw_holds_only_its_buffers)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    uint64_t hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + hp - 1) / hp * hp, size = 4 * hp, pool = heap + 0x200;
    uint8_t *m = t_mem();
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_pool_make(pool, at, size, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    CHECK(gpu != at);
    if (!T_NEED_FEATURE("transform feedback", g.transform_feedback))
        return;
    replay r;
    memset(&r, 0, sizeof r);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    r.c = c;
    r.mem = m;
    r.st = &st;
    nvn_module last;
    memset(&last, 0, sizeof last);
    snprintf(last.key, sizeof last.key, "xfbtest");
    last.xfb_mask = 1;
    last.xfb_stride[0] = 16;
    st.xfb.on = true;
    st.xfb.addr[0] = gpu + 0x100;
    st.xfb.size[0] = 0x200;
    CHECK(nvn_vk_begin(&r));
    nvn_xfb_draw x;
    CHECK_EQ(nvn_xfb_draw_prepare(&r, &last, 0, 3, &x), RL_OK);
    CHECK_EQ(x.n, 1u);
    CHECK(nvn_vk_unsettled(nvn_gpu_guest(gpu + 0x100), 0x200));
    CHECK(!nvn_vk_unsettled(nvn_gpu_guest(gpu + 0x800), 0x10));
    CHECK(!nvn_vk_unsettled(heap, 0x10));
    CHECK(nvn_vk_flush(&r));
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
}

/*
 * The replay pump's store-only gate (nvn_pump_gate_before, RELIFT_NVN_STORE_FAST), run over a command stream the way
 * sched_exec_body runs it: a full command takes an owed chunk check first, then yields to a waiting present, runs, and
 * checks the chunk after; a fast (store-only) command only runs. A command that is not store-only records one item.
 * Chunk-due events come at given command times and are taken by the first check at or after them; a waiting present
 * parks at the first yield at or after its request. The stream is Ocarina's house frame order: per draw a program
 * bind, uniform, texture and storage binds and fixed-function sets, uniform updates, queries, render targets.
 */
typedef struct {
    uint32_t bounds[64], nbounds, items, park_items;
    int64_t park_at, park_delay;
} gate_sim;

static void gate_run(const uint32_t *ops, uint32_t n, bool fast, const uint32_t *due, uint32_t ndue, int64_t park_req,
                     gate_sim *out)
{
    memset(out, 0, sizeof *out);
    out->park_at = out->park_delay = -1;
    nvn_pump_gate gate = { 0 };
    uint32_t di = 0;
#define GATE_CHECK(t)                                                                                                  \
    do {                                                                                                               \
        if (di < ndue && due[di] <= (t)) {                                                                             \
            di++;                                                                                                      \
            if (out->nbounds < 64)                                                                                     \
                out->bounds[out->nbounds++] = out->items;                                                              \
        }                                                                                                              \
    } while (0)
    for (uint32_t t = 0; t < n; t++) {
        unsigned f = nvn_pump_gate_before(&gate, nvn_op_store_only(ops[t]), fast);
        if (f & NVN_GATE_FAST)
            continue; /* the handler stores state: nothing recorded */
        if (f & NVN_GATE_OWED_CHECK && t)
            GATE_CHECK(t - 1); /* before command t: the moment the check after command t - 1 ran without the fast path */
        if (park_req >= 0 && (int64_t)t >= park_req && out->park_at < 0) {
            out->park_at = t;
            out->park_delay = (int64_t)t - park_req;
            out->park_items = out->items;
        }
        if (!nvn_op_store_only(ops[t]))
            out->items++;
        GATE_CHECK(t);
    }
#undef GATE_CHECK
}

static uint32_t gate_stream(uint32_t *ops, uint32_t cap, uint32_t draws, uint32_t long_run)
{
    static const uint32_t per_draw[] = {
        NVN_CMD_BIND_PROGRAM,          NVN_CMD_BIND_UNIFORM_BUFFER,     NVN_CMD_BIND_UNIFORM_BUFFER,
        NVN_CMD_BIND_UNIFORM_BUFFER,   NVN_CMD_BIND_UNIFORM_BUFFER,     NVN_CMD_BIND_UNIFORM_BUFFER,
        NVN_CMD_BIND_TEXTURE,          NVN_CMD_BIND_TEXTURE,            NVN_CMD_BIND_TEXTURE,
        NVN_CMD_BIND_STORAGE_BUFFER,   NVN_CMD_BIND_STORAGE_BUFFER,     NVN_CMD_BIND_VERTEX_BUFFER,
        NVN_CMD_BIND_VERTEX_ATTRIB_STATE, NVN_CMD_BIND_VERTEX_STREAM_STATE, NVN_CMD_BIND_BLEND_STATE,
        NVN_CMD_BIND_COLOR_STATE,      NVN_CMD_BIND_DEPTH_STENCIL_STATE, NVN_CMD_SET_SCISSOR,
        NVN_CMD_SET_VIEWPORT,          NVN_CMD_SET_DEPTH_RANGE,         NVN_CMD_SET_BLEND_COLOR,
        NVN_CMD_DRAW_ELEMENTS_INSTANCED,
    };
    uint32_t n = 0;
    for (uint32_t d = 0; d < draws; d++) {
        if (d % 7 == 0 && n < cap)
            ops[n++] = NVN_CMD_UPDATE_UNIFORM_BUFFER;
        if (d % 11 == 0 && n < cap)
            ops[n++] = NVN_CMD_SET_RENDER_TARGETS;
        if (d % 5 == 0 && n < cap)
            ops[n++] = NVN_CMD_REPORT_COUNTER;
        if (d == draws / 2)
            for (uint32_t i = 0; i < long_run && n < cap; i++)
                ops[n++] = i % 2 ? NVN_CMD_BIND_TEXTURE : NVN_CMD_BIND_UNIFORM_BUFFER;
        for (uint32_t i = 0; i < sizeof per_draw / sizeof *per_draw && n < cap; i++)
            ops[n++] = per_draw[i];
    }
    return n;
}

/** A store packet batches only while nothing observes commands one by one: frame attribution, call counts, a frame
 * trace or watch, and the stats, each seen the moment it turns on or off, also after the answer was first cached. */
TEST(nvn_store_packets_see_every_observer_switch_at_once)
{
    nvn_stats_reset(NULL, false);
    nvn_attr_force(0);
    uint32_t count_was = nvn_vk_count_on;
    nvn_vk_count_on = 0;
    nvn_trace_active = false;
    nvn_trace_watching = false;
    CHECK(!nvn_vk_packet_observed());
    CHECK(!nvn_vk_packet_observed());
    nvn_attr_force(1);
    CHECK(nvn_vk_packet_observed());
    nvn_attr_force(0);
    CHECK(!nvn_vk_packet_observed());
    nvn_vk_count_on = 1;
    CHECK(nvn_vk_packet_observed());
    nvn_vk_count_on = 0;
    nvn_trace_active = true;
    CHECK(nvn_vk_packet_observed());
    nvn_trace_active = false;
    nvn_trace_watching = true;
    CHECK(nvn_vk_packet_observed());
    nvn_trace_watching = false;
    CHECK(!nvn_vk_packet_observed());
    nvn_stats_reset(NULL, true);
    CHECK(nvn_vk_packet_observed());
    nvn_stats_reset(NULL, false);
    CHECK(!nvn_vk_packet_observed());
    nvn_vk_count_on = count_was;
}

/** The scheduler's store-only test answers from a table: for every op, and for numbers past the last op, it gives
 * the listed answer, before and after the table is first used. */
TEST(nvn_store_only_table_matches_the_list_for_every_op)
{
    for (uint32_t pass = 0; pass < 2; pass++)
        for (uint32_t op = 0; op < NVN_CMD_COUNT + 64u; op++)
            CHECK_EQ(nvn_op_store_only(op), nvn_op_store_only_listed(op));
    CHECK(!nvn_op_store_only(UINT32_MAX));
    uint32_t listed = 0;
    for (uint32_t op = 0; op < NVN_CMD_COUNT; op++)
        listed += nvn_op_store_only_listed(op);
    CHECK(listed > 30);
}

/**
 * With the store-only fast path, a chunk that comes due anywhere (inside a run of binds, at a draw, at an update, in
 * a run longer than the gate's limit) is handed off after exactly the same recorded commands as without it: the same
 * number of submits at the same points of the recording. Every due time from 0 to the end is tried, one at a time and
 * in sets. The ops the gate calls store-only are the ones whose handlers only store (no draw, update, query, render
 * target, program or blend-state bind).
 */
TEST(nvn_store_only_commands_leave_chunk_boundaries_where_they_were)
{
    nvn_pump_gate gate = { 0 };
    CHECK_EQ(nvn_pump_gate_before(&gate, true, true), NVN_GATE_FAST);
    CHECK_EQ(nvn_pump_gate_before(&gate, false, true), NVN_GATE_OWED_CHECK);
    CHECK_EQ(nvn_pump_gate_before(&gate, true, false), 0);
    CHECK(!nvn_op_store_only(NVN_CMD_COUNT));
    CHECK(nvn_op_store_only(NVN_CMD_BIND_UNIFORM_BUFFER));
    CHECK(nvn_op_store_only(NVN_CMD_SET_SCISSOR));
    CHECK(!nvn_op_store_only(NVN_CMD_DRAW_ELEMENTS_INSTANCED));
    CHECK(!nvn_op_store_only(NVN_CMD_UPDATE_UNIFORM_BUFFER));
    CHECK(!nvn_op_store_only(NVN_CMD_SET_RENDER_TARGETS));
    CHECK(!nvn_op_store_only(NVN_CMD_BIND_PROGRAM));
    CHECK(!nvn_op_store_only(NVN_CMD_BIND_TEXTURES_DEFERRED));
    CHECK(!nvn_op_store_only(NVN_CMD_REPORT_COUNTER));
    static uint32_t ops[4096];
    uint32_t n = gate_stream(ops, 4096, 60, 200);
    CHECK(n > 1500);
    gate_sim a, b;
    uint32_t fast_cmds = 0;
    for (uint32_t t = 0; t < n; t++)
        fast_cmds += nvn_op_store_only(ops[t]);
    CHECK(fast_cmds * 10 > n * 7); /* most of the stream is store-only, as Ocarina's 12k of 15.5k */
    for (uint32_t at = 0; at < n; at++) {
        uint32_t due[1] = { at };
        gate_run(ops, n, false, due, 1, -1, &a);
        gate_run(ops, n, true, due, 1, -1, &b);
        CHECK_EQ(a.nbounds, 1u);
        CHECK_EQ(b.nbounds, a.nbounds);
        CHECK_EQ(b.bounds[0], a.bounds[0]);
        CHECK_EQ(b.items, a.items);
    }
    for (uint32_t step = 37; step < 400; step += 61) {
        uint32_t due[48], nd = 0;
        for (uint32_t t = step; t < n && nd < 48; t += step)
            due[nd++] = t;
        gate_run(ops, n, false, due, nd, -1, &a);
        gate_run(ops, n, true, due, nd, -1, &b);
        CHECK_EQ(b.nbounds, a.nbounds);
        for (uint32_t i = 0; i < a.nbounds; i++)
            CHECK_EQ(b.bounds[i], a.bounds[i]);
    }
}

/**
 * A present that asks to park while the replay is in a run of store-only commands parks at the next full command,
 * after the same recorded commands as without the fast path (its frame has the same content), and never more than
 * NVN_STORE_FAST_RUN_MAX commands after it asked, even inside a run of 200 binds.
 */
TEST(nvn_a_present_parks_within_the_fast_run_limit_after_the_same_commands)
{
    static uint32_t ops[4096];
    uint32_t n = gate_stream(ops, 4096, 60, 200);
    gate_sim a, b;
    int64_t worst = 0;
    for (uint32_t at = 0; at + 300 < n; at++) {
        gate_run(ops, n, false, NULL, 0, at, &a);
        gate_run(ops, n, true, NULL, 0, at, &b);
        CHECK_EQ(a.park_delay, 0);
        CHECK(b.park_at >= 0);
        CHECK(b.park_delay <= NVN_STORE_FAST_RUN_MAX);
        CHECK_EQ(b.park_items, a.park_items);
        worst = b.park_delay > worst ? b.park_delay : worst;
    }
    CHECK_EQ(worst, NVN_STORE_FAST_RUN_MAX); /* reached inside the long run of binds */
}


/** @brief Recording a draw or dispatch only stores the note; the text is made when nvn_draw_last is read, and reads the same. */
TEST(nvn_the_last_draw_note_is_formatted_only_when_read)
{
    const char *keys[3] = { "0123456789abcdef", NULL, "xyz" };
    uint64_t before = nvn_draw_note_formats();
    for (int i = 0; i < 100; i++)
        nvn_draw_note("draw", keys, 3);
    CHECK_EQ(nvn_draw_note_formats(), before);
    CHECK(strcmp(nvn_draw_last(), "draw 01234567 xyz") == 0);
    CHECK_EQ(nvn_draw_note_formats(), before + 1);
    nvn_draw_note("dispatch", keys, 1);
    CHECK(strcmp(nvn_draw_last(), "dispatch 01234567") == 0);
}
