#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "nvn/nvn_async.h"
#include "tc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void capture_indirect(void *user, const char *tag, const char *msg)
{
    if (!strcmp(tag, "stop") && strstr(msg, "exceed"))
        snprintf(user, 768, "%s", msg);
}

static void stop_case(int kind)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 128, at = (heap + 0x1ffff) & ~0xffffull;
    CHECK(heap != 0);
    CHECK(nvn_pool_make(pool, at, 0x20000, 0));
    uint64_t gpu = nvn_pool_gpu(pool);
    nvn_gfx st = { 0 };
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    nvn_cmdset *set = calloc(1, sizeof *set + sizeof(nvn_cmd));
    CHECK(set != NULL);
    set->refs = 1;
    set->n = 1;
    bool multi = kind == 3;
    set->cmds[0] = (nvn_cmd){ .op = multi ? NVN_CMD_MULTI_DRAW_ELEMENTS_INDIRECT_COUNT : NVN_CMD_DRAW_ELEMENTS_INDIRECT,
                              .x = { 0, 4, 0, gpu + 256, gpu, gpu + 128, 2, 32 } };
    memset(t_mem() + at, 0, 160);
    rl_st32(t_mem(), at + 128, 2);
    uint64_t rec = at + (multi ? 32 : 0);
    uint32_t bad = kind == 1 ? 0x3f800000u : 0xffffffffu;
    if (kind != 1) {
        rl_st32(t_mem(), rec, kind == 0 ? 3 : bad);
        rl_st32(t_mem(), rec + 4, 1);
    }
    nvn_deferred_snap snap;
    if (kind == 5) {
        rl_st32(t_mem(), rec + 4, 2);
        rl_st32(t_mem(), rec + 16, UINT32_MAX);
    }
    nvn_indirect_force(kind != 4);
    nvn_deferred_take(&snap, t_mem(), set);
    nvn_deferred_now = &snap;
    if (kind < 2) {
        rl_st32(t_mem(), rec, bad);
        rl_st32(t_mem(), rec + 4, 1);
        nvn_indirect_write(rec, 8, kind ? NVN_IND_COMPUTE : NVN_IND_CPU);
    }
    char msg[768] = { 0 };
    nvn_lock();
    CHECK(nvn_vk_begin(&r));
    rl_log_tee(capture_indirect, msg);
    int rc = nvn_draw_cmd(&r, set->cmds);
    rl_log_tee(NULL, NULL);
    nvn_unlock();
    nvn_deferred_now = NULL;
    nvn_deferred_drop(&snap);
    nvn_indirect_force(-1);
    free(set);
    c->x[0] = pool;
    nvnh_nvnMemoryPoolFinalize(c, t_mem());
    CHECK_EQ(rc, RL_PENDING);
    CHECK(strstr(msg, kind == 5 ? "exceed the 32-bit instance range" : "exceed the index buffer"));
    if (kind == 4) {
        CHECK(!strstr(msg, "submit-seq="));
        return;
    }
    CHECK(strstr(msg, "submit-seq="));
    CHECK(strstr(msg, "fallback="));
    if (kind == 5) {
        CHECK(strstr(msg, "writer=unknown"));
        return;
    }
#if defined(__linux__) && !defined(__ANDROID__)
    const char *want[] = { "submit=plausible live=other changed writer=cpu-store", "submit=zero live=float-like changed writer=unknown",
                           "submit=other live=other equal writer=unknown", "multi ordinal=1 stride=32" };
    CHECK(strstr(msg, want[kind]));
#else
    CHECK(strstr(msg, "submit=unknown"));
#endif
    if (!kind)
        CHECK(strstr(msg, "after-submit=yes"));
    if (kind == 1)
        CHECK(strstr(msg, "gpu-possible=compute"));
    if (!multi)
        CHECK(strstr(msg, "single ordinal=0 stride=20"));
}

TEST(nvn_indirect_diag_cpu_overwrite) { stop_case(0); }
TEST(nvn_indirect_diag_late_compute) { stop_case(1); }
TEST(nvn_indirect_diag_unchanged) { stop_case(2); }
TEST(nvn_indirect_diag_multi) { stop_case(3); }TEST(nvn_indirect_diag_off) { stop_case(4); }
TEST(nvn_indirect_diag_instances) { stop_case(5); }
