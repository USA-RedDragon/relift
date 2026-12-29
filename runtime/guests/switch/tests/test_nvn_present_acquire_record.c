#ifdef RL_CHECKS
#include "nvn/nvn_async.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_sched.h"
#include "nvn/nvn_vk.h"
#include "tc.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

static _Atomic uint32_t indirect_first;

static void observed_indirect(uint32_t instances, uint32_t first)
{
    if (instances == 1)
        atomic_store(&indirect_first, first);
}

static void acquire_then_reuse(bool other_queue, bool replace_sync, bool reuse_sync_wait, bool later_present)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 128, at = (heap + 0x1ffff) & ~0xffffull;
    uint64_t draw_queue = heap + 512, frame_queue = draw_queue + (other_queue ? 4096 : 0);
    uint64_t window = heap + 768, sync = heap + 1024, texture = heap + 2048, addr = at + 256, ix = at + 512;
    CHECK(heap && nvn_pool_make(pool, at, 0x40000, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 16, .height = 16, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 64, .pool = pool, .offset = 0x10000 };
    CHECK(nvn_tex_layout(&d) && nvn_texture_record(texture, &d, NULL));
    CHECK(nvn_window_make_for_test(window, texture));
    c->x[30] = 0x7000000;
    c->x[0] = sync;
    CHECK_EQ(nvnh_nvnSyncInitialize(c, t_mem()), c->x[30]);
    if (reuse_sync_wait)
        nvn_sync_signal_at(sync, 0);
    nvn_cmdset *set = calloc(1, sizeof *set + 2 * sizeof(nvn_cmd));
    CHECK(set);
    set->refs = 1;
    set->n = 2;
    set->cmds[0] = (nvn_cmd){ .op = NVN_CMD_WAIT_EVENT, .x = { 0, addr, NVN_EVENT_WAIT_EQUAL, 1 } };
    set->cmds[1] = (nvn_cmd){ .op = NVN_CMD_DRAW_ELEMENTS_INDIRECT, .x = { 0, 4, 1, gpu + 1024, gpu } };
    rl_st32(t_mem(), addr, 0);
    rl_st32(t_mem(), at + 0, 0);
    rl_st32(t_mem(), at + 4, 1);
    rl_st32(t_mem(), at + 8, 13);
    atomic_store(&indirect_first, 0);
    nvn_draw_indirect_watch_for_test(observed_indirect);
    nvn_render_thread_force(1);
    nvn_rt_ahead_force(1);
    CHECK_EQ(nvn_vk_run(c, t_mem(), draw_queue, set), RL_OK);
    c->x[0] = frame_queue;
    c->x[1] = window;
    c->x[2] = 0;
    CHECK_EQ(nvnh_nvnQueuePresentTexture(c, t_mem()), c->x[30]);
    c->x[0] = window;
    c->x[1] = sync;
    c->x[2] = ix;
    CHECK_EQ(nvnh_nvnWindowAcquireTexture(c, t_mem()), c->x[30]);
    nvn_cmdset *report = NULL;
    uint64_t consumer = draw_queue + (later_present ? 0 : 8192), report_at = at + 640;
    uint32_t early_report = 0;
    if (reuse_sync_wait) {
        report = calloc(1, sizeof *report + 2 * sizeof(nvn_cmd));
        CHECK(report);
        report->refs = 1;
        report->n = 2;
        report->cmds[0] = (nvn_cmd){ .op = NVN_CMD_DRAW_ELEMENTS_INDIRECT, .x = { 0, 4, 1, gpu + 1024, gpu + 128 } };
        report->cmds[1] = (nvn_cmd){ .op = NVN_CMD_REPORT_VALUE, .x = { 0, 41, gpu + 640 } };
        rl_st32(t_mem(), at + 128, 0);
        rl_st32(t_mem(), at + 132, 2);
        rl_st32(t_mem(), report_at, 0);
        c->x[0] = consumer;
        c->x[1] = sync;
        CHECK_EQ(nvnh_nvnQueueWaitSync(c, t_mem()), c->x[30]);
        nvn_async_drain();
        CHECK_EQ(nvn_vk_run(c, t_mem(), consumer, report), RL_OK);
        if (later_present) {
            uint64_t next_window = heap + 16384;
            CHECK(nvn_window_make_for_test(next_window, texture));
            c->x[0] = draw_queue;
            c->x[1] = next_window;
            c->x[2] = 0;
            CHECK_EQ(nvnh_nvnQueuePresentTexture(c, t_mem()), c->x[30]);
            nvn_async_drain();
        }
        CHECK(nvn_vk_settle());
        early_report = rl_ld32(t_mem(), report_at);
    }
    c->x[0] = sync;
    c->x[1] = 30000000;
    CHECK_EQ(nvnh_nvnSyncWait(c, t_mem()), c->x[30]);
    bool early = c->x[0] <= 1;
    if (early)
        rl_st32(t_mem(), at + 8, 29);
    uint32_t before_release = atomic_load(&indirect_first);
    if (replace_sync) {
        c->x[0] = sync;
        CHECK_EQ(nvnh_nvnSyncFinalize(c, t_mem()), c->x[30]);
        c->x[0] = sync;
        CHECK_EQ(nvnh_nvnSyncInitialize(c, t_mem()), c->x[30]);
        CHECK_EQ(c->x[0], 1u);
    }
    __atomic_store_n((uint32_t *)(t_mem() + addr), 1, __ATOMIC_RELEASE);
    if (later_present) {
        c->x[0] = sync;
        c->x[1] = 100000000;
        CHECK_EQ(nvnh_nvnSyncWait(c, t_mem()), c->x[30]);
        CHECK(c->x[0] <= 1);
    }
    c->x[0] = draw_queue;
    CHECK_EQ(nvnh_nvnQueueFinish(c, t_mem()), c->x[30]);
    c->x[0] = sync;
    c->x[1] = replace_sync ? 1000000 : 1000000000;
    CHECK_EQ(nvnh_nvnSyncWait(c, t_mem()), c->x[30]);
    uint64_t signaled = c->x[0];
    uint32_t late_report = 0;
    if (reuse_sync_wait) {
        c->x[0] = consumer;
        CHECK_EQ(nvnh_nvnQueueFinish(c, t_mem()), c->x[30]);
        late_report = rl_ld32(t_mem(), report_at);
        nvn_cmdset_release(report);
    }
    if (!early)
        rl_st32(t_mem(), at + 8, 29);
    nvn_async_drain();
    nvn_draw_indirect_watch_for_test(NULL);
    nvn_rt_ahead_force(-1);
    nvn_render_thread_force(-1);
    nvn_cmdset_release(set);
    uint32_t consumed = atomic_load(&indirect_first);
    fprintf(stderr, "device=%s other-queue=%d reuse-before-release=%d indirect-first=%u\n", g.name, other_queue, early,
            consumed);
    CHECK_EQ(before_release, 0u);
    CHECK_EQ(early, other_queue);
    CHECK_EQ(consumed, other_queue ? 29u : 13u);
    CHECK_EQ(signaled <= 1, !replace_sync);
    CHECK_EQ(nvn_sync_is_signaled(sync), !replace_sync);
    if (reuse_sync_wait) {
        fprintf(stderr, "device=%s recycled-acquire-report before=%u after=%u\n", g.name, early_report, late_report);
        CHECK_EQ(early_report, 0u);
        CHECK_EQ(late_report, 41u);
    }
}

TEST(nvn_acquire_reuse_keeps_the_same_queues_indirect_record) { acquire_then_reuse(false, false, false, false); }
TEST(nvn_acquire_reuse_does_not_cover_another_queue) { acquire_then_reuse(true, false, false, false); }
TEST(nvn_acquire_reuse_does_not_signal_a_replacement_sync) { acquire_then_reuse(false, true, false, false); }
TEST(nvn_acquire_reuse_hides_the_previous_signal_from_queue_wait) { acquire_then_reuse(false, false, true, false); }
TEST(nvn_acquire_reuse_is_not_held_by_a_later_present_of_the_same_texture)
{
    acquire_then_reuse(false, false, true, true);
}
#endif