/**
 * @file test_compute.c
 * @brief One synthetic RDNA2 kernel, its dispatch metadata and completion
 * fence.
 */
#include "compute.h"
#include "pm4_shadow.h"
#include "orbis_int.h"
#include "runner.h"
#include <stdio.h>
#include <stdlib.h>
#include "vkdev.h"
#include "vkg_types.h"
#include <string.h>

/** @brief v_mov_b32 v4, s2; global_store_dword v0, v4, s[0:1]; s_endpgm */
static const uint32_t code[] = { 0x7e080202, 0xdc708000, 0x00000400, 0xbf810000 };
static uint32_t mem[2 * RL_ORBIS_PAGE / 4];
static unsigned window_reads;
static bool rd(uint64_t a, void *dst, size_t n)
{
    if (a == 16)
        window_reads++;
    if (a > sizeof mem || n > sizeof mem - a)
        return false;
    memcpy(dst, (const uint8_t *)mem + a, n);
    return true;
}
static bool wr(uint64_t a, const void *src, size_t n)
{
    if (a > sizeof mem || n > sizeof mem - a)
        return false;
    memcpy((uint8_t *)mem + a, src, n);
    return true;
}
enum variant { DIRECT, CHANGED_CODE, START, LOCAL_SIZE, SYSTEM_SGPR, OUTSIDE, GROUPS, WAVE64, PREDICATE, GRAPHICS, INDIRECT, TOO_LARGE, UNALIGNED_X2, LDS_PADDING, MISSING_X2_FEATURE };

#define SH(offset, n) (0xc0007602u | ((n) << 16)), (offset)
static bool dispatch_fixture(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d)
{
    rl_orbis_compute bound = *(const rl_orbis_compute *)user;
    const char *reason = rl_orbis_compute_bind(&bound, p, d);
    return reason ? rl_orbis_pm4_fail(p, packet, "dispatch: %s", reason) : rl_orbis_compute_dispatch(&bound, p, packet, d);
}

static void attempt(const rl_orbis_pm4_profile *profile, rl_orbis_pm4_callbacks cb, enum variant change, bool success)
{
    memset(mem, 0, sizeof mem);
    memcpy(mem + 512, code, sizeof code);
    mem[512] ^= change == CHANGED_CODE;
    mem[4] = 0xdeadbeef;
    mem[128] = mem[129] = mem[130] = 1;
    uint32_t commands[] = {
        SH(0x204, 6), change == START, 0, 0, 1, 1 + (change == LOCAL_SIZE), 1,
        SH(0x20c, 2), 8, 0,
        SH(0x212, 2), 0x8f0000, 6 + (change == SYSTEM_SGPR ? 128 : 0),
        SH(0x240, 3), change == OUTSIDE ? 32 : 16, 0, 0x76543210,
        0xc0021102, 1, 512, 0,
        change == PREDICATE ? 0xc0031503 : change == GRAPHICS ? 0xc0031500 : 0xc0031502,
        1, 1, 1 + (change == GROUPS), change == WAVE64 ? 1 : 0x8001,
        0xc0064900, 0x514, 1u << 29, 32, 0, 0x12345678, 0, 0,
    };
    if (change == INDIRECT) {
        uint32_t indirect[] = { 0xc0011602, 0, 0x8001, 0x80000000, 0x80000000 };
        memcpy(commands + sizeof commands / 4 - 13, indirect, sizeof indirect);
    }
    memcpy(mem + 64, commands, sizeof commands);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(profile, cb);
    CHECK(p != NULL);
    p->read = rd;
    p->write = wr;
    bool ok = rl_orbis_pm4_run(p, 256, sizeof commands / 4);
    fprintf(stderr, "%s case %u: dispatch=%u result=%#x fence=%#x\n", profile->name, change, (unsigned)ok, mem[4], mem[8]);
    CHECK_EQ(ok, success);
    if (change == UNALIGNED_X2)
        CHECK(strstr(p->error, "Int64Atomics") != NULL);
    if (change == MISSING_X2_FEATURE) {
        fprintf(stderr, "missing feature: %s\n", p->error);
        CHECK(strstr(p->error, "compute dispatch requires shaderBufferInt64Atomics") != NULL);
    }
    if (change == LDS_PADDING) {
        fprintf(stderr, "padding: %s\n", p->error);
        CHECK(strstr(p->error, "LDS allocation padding") != NULL);
        CHECK(strstr(p->error, "unknown fault bits") == NULL);
    }
    if (change == OUTSIDE) {
        fprintf(stderr, "outside: %s\n", p->error);
        CHECK(strstr(p->error, "outside memory window") != NULL);
    }
    CHECK_EQ(mem[4], success ? 0x76543210 : 0xdeadbeef);
    CHECK_EQ(mem[8], success ? 0x12345678 : 0);
    if (!success)
        CHECK(strstr(p->error, "dispatch") != NULL);
    rl_orbis_pm4_free(p);
}

TEST(orbis_compute_refuses_debug_launch_state)
{
    const rl_orbis_pm4_dispatch d = { .header = 0xc0031500u, .x = 3, .y = 1, .z = 1, .initiator = 0x41 };
    for (unsigned bit = 20; bit <= 22; bit += 2) {
        uint32_t commands[] = { SH(0x207, 3), 1, 1, 1, SH(0x212, 2), 1u << bit, 0x84 };
        memcpy(mem + 64, commands, sizeof commands);
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p != NULL);
        p->read = rd;
        CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
        const char *reason = rl_orbis_compute_state(p, &d, NULL);
        rl_orbis_pm4_free(p);
        CHECK(reason && strstr(reason, bit == 20 ? "PRIV" : "DEBUG_MODE"));
    }
}

TEST(orbis_compute_rsrc2_refuses_unmatched_shader_state_by_field)
{
    const rl_orbis_pm4_dispatch dispatch = { .header = 0xc0031500u, .x = 3, .y = 1, .z = 1, .initiator = 0x41 };
    const struct { uint32_t setting; const char *field; } cases[] = {
        { 0x84, NULL },
        { 0x84 | 1u, "SCRATCH_EN" },
        { 0x84 | 0x3eu, "USER_SGPR" },
        { 0x84 | 0x40u, "TRAP_PRESENT" },
        { 4, "TGID_X_EN" },
        { 0x84 | 0x100u, "TGID_Y_EN" },
        { 0x84 | 0x200u, "TGID_Z_EN" },
        { 0x84 | 0x400u, "TG_SIZE_EN" },
        { 0x84 | 0x800u, "TIDIG_COMP_CNT" },
        { 0x84 | 0x8000u, "LDS_SIZE" },
        { 0x84 | 0x2000u, "EXCP_EN" },
        { 0x84 | 0x80000000u, "reserved" },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        uint32_t commands[] = { SH(0x207, 3), 1, 1, 1, SH(0x213, 1), cases[i].setting };
        memcpy(mem + 64, commands, sizeof commands);
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p != NULL);
        p->read = rd;
        bool ok = rl_orbis_pm4_run(p, 256, sizeof commands / 4);
        const char *reason = rl_orbis_compute_state(p, &dispatch, NULL);
        rl_orbis_pm4_free(p);
        CHECK(ok);
        if (cases[i].field) {
            if (!reason || !strstr(reason, cases[i].field))
                fprintf(stderr, "expected %s diagnostic, got %s\n", cases[i].field, reason ? reason : "none");
            CHECK(reason && strstr(reason, cases[i].field));
        } else {
            CHECK(reason == NULL);
        }
    }
}

TEST(orbis_compute_live_state_checks_wave_extent_and_exact_header)
{
    const struct { uint32_t x, y, z; bool wide; const char *error; } cases[] = {
        { 1, 1, 1, true, NULL }, { 1, 1, 1, false, NULL }, { 8, 8, 1, true, NULL },
        { 4, 4, 4, true, NULL }, { 64, 1, 1, true, NULL }, { 4, 2, 3, false, NULL },
        { 33, 1, 1, false, "one wave" }, { 4, 4, 5, true, "one wave" },
        { 1, 0, 1, true, "COMPUTE_NUM_THREAD" }, { UINT32_MAX, UINT32_MAX, 4, true, "one wave" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        rl_orbis_compute k = { .view_abi = 1, .wave64 = cases[i].wide, .rsrc2 = 0x9390,
                               .threads = { cases[i].x, cases[i].y, cases[i].z } };
        const rl_orbis_pm4_dispatch d = { .header = 0xc0031500u, .x = 1, .y = 1, .z = 1,
                                         .initiator = k.wave64 ? 0x41 : 0x8041 };
        const uint32_t commands[] = { SH(0x207, 3), k.threads[0], k.threads[1], k.threads[2], SH(0x213, 1), k.rsrc2 };
        memcpy(mem + 64, commands, sizeof commands);
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p != NULL);
        p->read = rd;
        CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
        const char *error = rl_orbis_compute_state(p, &d, &k);
        if (cases[i].error) {
            CHECK(error && strstr(error, cases[i].error));
        } else {
            CHECK(!error);
            const struct { uint32_t mask; const char *name; } changes[] = {
                { 0x80, "TGID_X_EN" }, { 0x100, "TGID_Y_EN" }, { 0x200, "TGID_Z_EN" },
                { 0x1000, "TIDIG_COMP_CNT" }, { 0x8000, "LDS_SIZE" },
            };
            for (size_t j = 0; j < sizeof changes / sizeof *changes; ++j) {
                k.rsrc2 ^= changes[j].mask;
                error = rl_orbis_compute_state(p, &d, &k);
                CHECK(error && strstr(error, changes[j].name));
                k.rsrc2 ^= changes[j].mask;
            }
        }
        rl_orbis_pm4_free(p);
    }
}
TEST(orbis_compute_multiwave_live_state)
{
    for (unsigned wide = 0; wide < 2; ++wide) {
        rl_orbis_compute k = { .view_abi = 2, .wave64 = wide, .rsrc2 = 0x88, .threads = { 128, 1, 1 } };
        rl_orbis_pm4_dispatch d = { .header = 0xc0031500u, .x = 32, .y = 1, .z = 1,
                                    .initiator = wide ? 0x41 : 0x8041 };
        const uint32_t commands[] = { SH(0x207, 3), 128, 1, 1, SH(0x213, 1), k.rsrc2 };
        memcpy(mem + 64, commands, sizeof commands);
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p != NULL);
        p->read = rd;
        CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
        const char *error = rl_orbis_compute_state(p, &d, &k);
        if (error)
            fprintf(stderr, "multiwave state: %s\n", error);
        CHECK(!error);
        k.view_abi = 1;
        error = rl_orbis_compute_state(p, &d, &k);
        CHECK(error && strstr(error, "at most one wave"));
        k.view_abi = 2;
        k.image_read.load_words = 1;
        error = rl_orbis_compute_state(p, &d, &k);
        CHECK(error && strstr(error, "at most one wave"));
        k.image_read.load_words = 0;
        k.image_store.load_words = 8;
        error = rl_orbis_compute_state(p, &d, &k);
        CHECK(error && strstr(error, "at most one wave"));
        k.image_store.load_words = 0;
        d.initiator ^= 0x8000;
        error = rl_orbis_compute_state(p, &d, &k);
        CHECK(error && strstr(error, "wave width mismatch"));
        rl_orbis_pm4_free(p);
    }
}

TEST(orbis_compute_full_wave_grid_needs_a_matching_view)
{
    const uint32_t commands[] = {
        SH(0x204, 6), 0, 0, 0, 64, 1, 1,
        SH(0x212, 2), 0x402c0041, 0x90, SH(0x228, 1), 0,
    };
    memcpy(mem + 64, commands, sizeof commands);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    p->read = rd;
    CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
    const rl_orbis_compute k = { .view_abi = 2, .wave64 = true, .rsrc2 = 0x90, .threads = { 64, 1, 1 } };
    rl_orbis_pm4_dispatch d = { .header = 0xc0031500, .x = 10240, .y = 1, .z = 1, .initiator = 0x41 };
    const char *error = rl_orbis_compute_state(p, &d, NULL);
    CHECK(error && strstr(error, "wave64 COMPUTE_NUM_THREAD_X"));
    CHECK(!rl_orbis_compute_state(p, &d, &k));
    d.x = 0;
    error = rl_orbis_compute_state(p, &d, &k);
    CHECK(error && strstr(error, "nonzero workgroup counts"));
    d.x = 10240;
    d.initiator = 0x8041;
    error = rl_orbis_compute_state(p, &d, &k);
    CHECK(error && strstr(error, "wave width mismatch"));
    rl_orbis_pm4_free(p);
}

TEST(orbis_compute_native_selector_refuses_the_opposite_width)
{
    const uint32_t commands[] = {
        SH(0x207, 3), 3, 1, 1,
        SH(0x20c, 2), 8, 0,
        SH(0x212, 2), 0x8f0000, 0x88,
    };
    memset(mem, 0, sizeof mem);
    memcpy(mem + 64, commands, sizeof commands);
    memcpy(mem + 512, code, sizeof code);
    static const uint32_t spv_header[] = { 0x07230203, 0x10000, 0, 1, 0 };
    rl_orbis_compute kernel = {
        .code = code, .code_bytes = sizeof code, .spv = spv_header, .spv_bytes = sizeof spv_header,
        .rsrc2 = 0x88, .threads = { 3, 1, 1 }, .rsrc1_mode = 0x8f0000,
        .raw_buffer = true, .base = 16, .bytes = 16,
    };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = rd;
    CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
    rl_orbis_pm4_dispatch dispatch = { .header = 0xc0031500u, .x = 1, .y = 1, .z = 1, .initiator = 0x41 };
    CHECK(rl_orbis_compute_state(p, &dispatch, NULL) == NULL);
    CHECK(rl_orbis_compute_select(&kernel, 1, p, &dispatch, NULL) == NULL);
    kernel.wave64 = true;
    CHECK(rl_orbis_compute_select(&kernel, 1, p, &dispatch, NULL) == &kernel);
    dispatch.initiator = 0x8041;
    CHECK(rl_orbis_compute_state(p, &dispatch, NULL) == NULL);
    CHECK(rl_orbis_compute_select(&kernel, 1, p, &dispatch, NULL) == NULL);
    kernel.wave64 = false;
    CHECK(rl_orbis_compute_select(&kernel, 1, p, &dispatch, NULL) == &kernel);
    uint32_t dx10 = 1u << 21;
    uint32_t toggle[] = { SH(0x212, 1), 0x8f0000 | dx10 };
    memcpy(mem + 64, toggle, sizeof toggle);
    CHECK(rl_orbis_pm4_run(p, 256, sizeof toggle / 4));
    CHECK(rl_orbis_compute_select(&kernel, 1, p, &dispatch, NULL) == &kernel);
    kernel.rsrc1_dx10 = true;
    CHECK(rl_orbis_compute_select(&kernel, 1, p, &dispatch, NULL) == NULL);
    kernel.rsrc1_mode |= dx10;
    CHECK(rl_orbis_compute_select(&kernel, 1, p, &dispatch, NULL) == &kernel);
    toggle[2] &= ~dx10;
    memcpy(mem + 64, toggle, sizeof toggle);
    CHECK(rl_orbis_pm4_run(p, 256, sizeof toggle / 4));
    CHECK(rl_orbis_compute_select(&kernel, 1, p, &dispatch, NULL) == NULL);
    kernel.rsrc1_mode &= ~dx10;
    CHECK(rl_orbis_compute_select(&kernel, 1, p, &dispatch, NULL) == &kernel);
    rl_orbis_pm4_free(p);
}

TEST(orbis_compute_binds_live_descriptor_recipe_before_readback)
{
    const uint32_t commands[] = { SH(0x240, 4), 16, 0, 8, 0x30014fac };
    memcpy(mem + 64, commands, sizeof commands);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = rd;
    CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
    rl_orbis_recipe_op ops[] = {
        { RL_ORBIS_RECIPE_USER, 3, 0 }, { RL_ORBIS_RECIPE_CONST, 56, 0 },
        { RL_ORBIS_RECIPE_USER, 0, 0 }, { RL_ORBIS_RECIPE_USER, 1, 0 },
        { RL_ORBIS_RECIPE_USER, 2, 0 }, { RL_ORBIS_RECIPE_BITSET1, 0, 1 },
    };
    const rl_orbis_compute compiled = {
        .raw_buffer = true, .wave64 = true, .rsrc2 = 0x88, .threads = { 1, 1, 1 },
        .bytes = 8, .recipe = ops, .recipe_count = sizeof ops / sizeof *ops,
    };
    const rl_orbis_pm4_dispatch launch = { .initiator = 0x41, .x = 1, .y = 1, .z = 1 };
    rl_orbis_compute k = compiled;
    CHECK(rl_orbis_compute_bind(&k, p, &launch) == NULL);
    CHECK_EQ(k.base, 16);
    uint32_t new_regs[] = { SH(0x240, 3), 32, 0, 7 };
    memcpy(mem + 64, new_regs, sizeof new_regs);
    CHECK(rl_orbis_pm4_run(p, 256, sizeof new_regs / 4));
    k = compiled;
    const char *why = rl_orbis_compute_bind(&k, p, &launch);
    CHECK(why && !strcmp(why, "V# count"));
    CHECK_EQ(k.base, 0);
    ops[5].b = 5;
    why = rl_orbis_compute_bind(&k, p, &launch);
    CHECK(why && !strcmp(why, "invalid V# recipe"));
    CHECK_EQ(k.base, 0);
    rl_orbis_pm4_free(p);
}

#if defined(__linux__)
#include <pthread.h>
#include <time.h>

static _Thread_local const rlvk_dev *compute_device;

void orbis_ci_test_device(const rlvk_dev *v);
void orbis_ci_test_device(const rlvk_dev *v)
{
    compute_device = v;
}

static unsigned compute_creates, compute_destroys, compute_submits;
static const uint64_t grid_base = UINT64_C(0x400000000), grid_pc = UINT64_C(0x500000000);
static pthread_mutex_t compile_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t compile_cond = PTHREAD_COND_INITIALIZER;
static pthread_t mapper;
static enum { NO_GATE, MAP_OTHER, REVOKE_ANCHOR, CHANGE_SHADER } gate_action;
static bool mapper_started, mapper_done, mapped_during_compile;
static int mapper_result;

static void *map_during_compile(void *arg)
{
    (void)arg;
    if (gate_action == MAP_OTHER)
        mapper_result = rl_orbis_map_fixed(grid_base + 0x100000, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ);
    else if (gate_action == REVOKE_ANCHOR)
        mapper_result = rl_orbis_protect(grid_base, RL_ORBIS_PAGE, 0);
    else
        mapper_result = !rl_orbis_agc_write(grid_pc, &(uint32_t){0}, 4);
    pthread_mutex_lock(&compile_mutex);
    mapper_done = true;
    pthread_cond_signal(&compile_cond);
    pthread_mutex_unlock(&compile_mutex);
    return NULL;
}

static void compile_gate(void)
{
    struct timespec until;
    if (clock_gettime(CLOCK_REALTIME, &until))
        return;
    until.tv_sec += 3;
    pthread_mutex_lock(&compile_mutex);
    mapper_started = pthread_create(&mapper, NULL, map_during_compile, NULL) == 0;
    while (mapper_started && !mapper_done)
        if (pthread_cond_timedwait(&compile_cond, &compile_mutex, &until))
            break;
    mapped_during_compile = mapper_done;
    pthread_mutex_unlock(&compile_mutex);
}

const rlvk_dev *__real_rl_vkdev(void);
const rlvk_dev *__wrap_rl_vkdev(void);

const rlvk_dev *__wrap_rl_vkdev(void)
{
    return compute_device ? compute_device : __real_rl_vkdev();
}

static rlvk_result RLVK_CALL create_compute(rlvk_handle dev, rlvk_handle cache, uint32_t count,
                                            const rlvk_compute_pipeline_create_info *info, const void *alloc,
                                            rlvk_handle *out)
{
    compute_creates += count;
    if (gate_action && !mapper_started)
        compile_gate();
    return __real_rl_vkdev()->vkCreateComputePipelines(dev, cache, count, info, alloc, out);
}

static void RLVK_CALL destroy_compute(rlvk_handle dev, rlvk_handle pipeline, const void *alloc)
{
    if (pipeline)
        ++compute_destroys;
    __real_rl_vkdev()->vkDestroyPipeline(dev, pipeline, alloc);
}

static rlvk_result RLVK_CALL reject_compute(rlvk_handle queue, uint32_t count, const rlvk_submit_info *info,
                                            rlvk_handle fence)
{
    (void)queue;
    (void)count;
    (void)info;
    (void)fence;
    return VK_ERROR_OUT_OF_HOST_MEMORY;
}

static rlvk_result RLVK_CALL lose_compute(rlvk_handle dev, uint32_t count, const rlvk_handle *fences,
                                          uint32_t all, uint64_t timeout)
{
    rlvk_result result = __real_rl_vkdev()->checked_WaitForFences(dev, count, fences, all, timeout);
    return result ? result : RLVK_ERROR_DEVICE_LOST;
}

static void run_cached(rl_orbis_pm4 *p, unsigned value, bool success)
{
    const uint32_t commands[] = {
        SH(0x207, 3), 1, 1, 1, SH(0x20c, 2), 8, 0,
        SH(0x212, 2), 0x8f0000, 6, SH(0x240, 3), 16, 0, value,
        0xc0031502, 1, 1, 1, 0x8001,
        0xc0064900, 0x514, 1u << 29, 32, 0, 0x12345678, 0, 0,
    };
    mem[4] = 0xdeadbeef;
    mem[5] = ~value;
    mem[8] = 0;
    memcpy(mem + 64, commands, sizeof commands);
    CHECK_EQ(rl_orbis_pm4_run(p, 256, sizeof commands / 4), success);
    CHECK_EQ(mem[4], success ? value : 0xdeadbeef);
    CHECK_EQ(mem[5], ~value);
    CHECK_EQ(mem[8], success ? 0x12345678 : 0);
}

static rlvk_result RLVK_CALL count_submit(rlvk_handle queue, uint32_t count, const rlvk_submit_info *info,
                                          rlvk_handle fence)
{
    ++compute_submits;
    return __real_rl_vkdev()->checked_QueueSubmit(queue, count, info, fence);
}

static bool grid_dispatch(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet,
                          const rl_orbis_pm4_dispatch *d)
{
    const char *reason = NULL;
    bool ok = rl_orbis_compute_launch(user, 1, p, packet, d, &reason);
    return reason ? rl_orbis_pm4_fail(p, packet, "%s", reason) : ok;
}

TEST(orbis_compute_compile_without_view_lock)
{
#include "compute_xyz_grid_catalog.inc"
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    rlvk_dev device = *rl_vkdev();
    device.vkCreateComputePipelines = create_compute;
    device.vkDestroyPipeline = destroy_compute;
    device.checked_QueueSubmit = count_submit;
    compute_device = &device;
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    enum { N = 8 * 8 * 2 * 64, PAD = 16 * 1024 * 1024 / 4 };
    static uint32_t data[N], padded[sizeof spv0 / 4 + PAD];
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(grid_base, sizeof data, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(grid_pc, RL_ORBIS_PAGE, rw), 0);
    const uint64_t label = grid_pc + 512, stream = grid_pc + 1024;
    uint32_t commands[] = {
        SH(0x207, 3), 8, 8, 1, SH(0x20c, 2), (uint32_t)(grid_pc >> 8), 0,
        SH(0x212, 2), 0x402c0286, 0xb88, SH(0x228, 1), 0,
        SH(0x240, 4), (uint32_t)grid_base, (uint32_t)(grid_base >> 32), 0, 0,
        0xc0031500, 8, 8, 2, 0x41,
        0xc0064900, 0x514, 1u << 29, (uint32_t)label, (uint32_t)(label >> 32), 0x12345678, 0, 0,
    };
    CHECK(rl_orbis_write(stream, commands, sizeof commands));
    rl_orbis_compute kernel = kernels[0];
    rl_orbis_pm4_callbacks cb = { .dispatch = grid_dispatch, .user = &kernel };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(p);
    p->read = rl_orbis_agc_read;
    p->write = rl_orbis_agc_write;
    p->publish = rl_orbis_compute_publish;
    p->ordered_memory = true;
    enum { REVOKE, CHANGE, COLD, WARM, SUBMIT_FAIL, OVERSIZE, REPEAT, LOST };
    for (unsigned pass = REVOKE; pass <= LOST; ++pass) {
        gate_action = pass == REVOKE ? REVOKE_ANCHOR : pass == CHANGE ? CHANGE_SHADER : pass == COLD ? MAP_OTHER : NO_GATE;
        mapper_started = mapper_done = mapped_during_compile = false;
        if (pass == SUBMIT_FAIL)
            device.checked_QueueSubmit = reject_compute;
        if (pass == OVERSIZE) {
            device.checked_QueueSubmit = count_submit;
            size_t at = sizeof spv0 / 4 - 2;
            CHECK_EQ(spv0[at], 0x100fd);
            memcpy(padded, spv0, at * 4);
            for (size_t i = 0; i < PAD; ++i)
                padded[at + i] = 0x10000;
            memcpy(padded + at + PAD, spv0 + at, 8);
            kernel.spv = padded;
            kernel.spv_bytes = sizeof padded;
        }
        if (pass == LOST)
            device.checked_WaitForFences = lose_compute;
        memset(data, 0xa5, sizeof data);
        uint32_t value = 0;
        CHECK(rl_orbis_write(grid_base, data, sizeof data));
        CHECK(rl_orbis_write(grid_pc, code0, sizeof code0));
        CHECK(rl_orbis_write(label, &value, sizeof value));
        unsigned creates = compute_creates;
        compute_submits = 0;
        bool ok = rl_orbis_pm4_run(p, stream, sizeof commands / 4);
        if (mapper_started)
            CHECK_EQ(pthread_join(mapper, NULL), 0);
        if (gate_action) {
            CHECK(mapper_started);
            CHECK_EQ(mapper_result, 0);
            CHECK(mapped_during_compile);
        }
        if (pass == REVOKE) {
            CHECK(strstr(p->error, "mapped CPU-readable span"));
            CHECK_EQ(rl_orbis_protect(grid_base, RL_ORBIS_PAGE, rw), 0);
        }
        bool success = pass == COLD || pass == WARM || pass == OVERSIZE || pass == REPEAT;
        if (success && !ok)
            fprintf(stderr, "grid failure: %s\n", p->error);
        CHECK_EQ(ok, success);
        CHECK_EQ(compute_creates - creates, pass != WARM && pass != SUBMIT_FAIL);
        CHECK_EQ(compute_submits, success ? 2 : pass == LOST ? 1 : 0);
        CHECK_EQ(compute_creates - compute_destroys, pass == COLD || pass == WARM || pass == LOST);
        CHECK(rl_orbis_read(label, &value, sizeof value));
        CHECK_EQ(value, success ? 0x12345678 : 0);
        CHECK(rl_orbis_read(grid_base, data, sizeof data));
        for (unsigned i = 0; i < N; ++i)
            CHECK_EQ(data[i], success ? i : 0xa5a5a5a5);
    }
    CHECK(rl_vkdev_lost());
    rl_orbis_pm4_free(p);
    rl_vkdev_reap();
    CHECK_EQ(compute_creates, compute_destroys);
    compute_device = NULL;
}

static unsigned storage_creates, storage_destroys;
static rlvk_handle tracked_storage;
static rlvk_size storage_range;

static void RLVK_CALL update_storage(rlvk_handle dev, uint32_t n, const rlvk_write_descriptor_set *writes,
                                      uint32_t copies, const void *copy)
{
    for (uint32_t i = 0; i < n; ++i)
        if (writes[i].dstBinding == 1)
            storage_range = writes[i].pBufferInfo->range;
    __real_rl_vkdev()->vkUpdateDescriptorSets(dev, n, writes, copies, copy);
}

static rlvk_result RLVK_CALL create_storage(rlvk_handle dev, const rlvk_buffer_create_info *info, const void *alloc,
                                           rlvk_handle *out)
{
    rlvk_result result = __real_rl_vkdev()->vkCreateBuffer(dev, info, alloc, out);
    if (!result && info->size >= RL_ORBIS_PAGE) {
        ++storage_creates;
        tracked_storage = *out;
    }
    return result;
}

static void RLVK_CALL destroy_storage(rlvk_handle dev, rlvk_handle buffer, const void *alloc)
{
    if (buffer && buffer == tracked_storage) {
        ++storage_destroys;
        tracked_storage = 0;
    }
    __real_rl_vkdev()->vkDestroyBuffer(dev, buffer, alloc);
}

static uint32_t *padded_program(rl_orbis_compute *kernel, size_t mib)
{
    static const uint32_t spv[] = {
#include "compute_spv.inc"
    };
    enum { FIRST_DECORATION = 31, RECORD_WORDS = 1024, OP_MODULE_PROCESSED = 330 };
    size_t words = mib * 1024 * 1024 / sizeof(uint32_t);
    kernel->spv_bytes = sizeof spv + words * sizeof(uint32_t);
    uint32_t *program = malloc(kernel->spv_bytes);
    if (!program)
        return NULL;
    memcpy(program, spv, FIRST_DECORATION * sizeof *program);
    for (size_t i = FIRST_DECORATION; i < FIRST_DECORATION + words; i += RECORD_WORDS) {
        program[i] = (RECORD_WORDS << 16) | OP_MODULE_PROCESSED;
        memset(program + i + 1, 'A', (RECORD_WORDS - 2) * sizeof *program);
        program[i + RECORD_WORDS - 1] = 0;
    }
    memcpy(program + FIRST_DECORATION + words, spv + FIRST_DECORATION, sizeof spv - FIRST_DECORATION * sizeof *program);
    kernel->spv = program;
    return program + FIRST_DECORATION + words - 2;
}

TEST(orbis_compute_pipeline_large_keys)
{
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    rlvk_dev device = *rl_vkdev();
    device.vkCreateComputePipelines = create_compute;
    device.vkDestroyPipeline = destroy_compute;
    compute_device = &device;
    rl_orbis_compute kernel = {
        .code = code, .code_bytes = sizeof code,
        .rsrc2 = 6, .threads = { 1, 1, 1 }, .rsrc1_mode = 0x8f0000, .base = 16, .bytes = 16,
    };
    rl_orbis_pm4_callbacks cb = { .user = &kernel, .dispatch = dispatch_fixture };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(p);
    p->read = rd;
    p->write = wr;
    memcpy(mem + 512, code, sizeof code);
    uint32_t *tail = padded_program(&kernel, 2);
    CHECK(tail);
    run_cached(p, 11, true);
    run_cached(p, 12, true);
    CHECK_EQ(compute_creates, 1);
    ++*tail;
    run_cached(p, 13, true);
    ++*tail;
    run_cached(p, 14, true);
    CHECK_EQ(compute_creates, 3);
    CHECK_EQ(compute_destroys, 0);
    rl_orbis_compute small = kernel;
    CHECK(padded_program(&kernel, 12));
    run_cached(p, 15, true);
    CHECK_EQ(compute_destroys, 2);
    free((void *)kernel.spv);
    CHECK(padded_program(&kernel, 16));
    run_cached(p, 16, true);
    CHECK_EQ(compute_destroys, 3);
    free((void *)kernel.spv);
    kernel = small;
    run_cached(p, 17, true);
    CHECK_EQ(compute_creates, 5);
    free((void *)kernel.spv);
    rl_orbis_pm4_free(p);
    rl_orbis_compute_reset();
    CHECK_EQ(compute_destroys, compute_creates);
    compute_device = NULL;
}

TEST(orbis_compute_pipeline_reuse)
{
    static const uint32_t spv[] = {
#include "compute_spv.inc"
    };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    rlvk_dev device = *rl_vkdev();
    device.vkCreateComputePipelines = create_compute;
    device.vkDestroyPipeline = destroy_compute;
    device.vkUpdateDescriptorSets = update_storage;
    device.vkCreateBuffer = create_storage;
    device.vkDestroyBuffer = destroy_storage;
    compute_device = &device;
    rl_orbis_compute kernel = {
        .code = code, .code_bytes = sizeof code, .spv = spv, .spv_bytes = sizeof spv,
        .rsrc2 = 6, .threads = { 1, 1, 1 }, .rsrc1_mode = 0x8f0000, .base = 16, .bytes = RL_ORBIS_PAGE + 4,
    };
    rl_orbis_pm4_callbacks cb = { .user = &kernel, .dispatch = dispatch_fixture };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(p);
    p->read = rd;
    p->write = wr;
    memcpy(mem + 512, code, sizeof code);
    run_cached(p, 11, true);
    uint32_t copy[sizeof spv / 4];
    memcpy(copy, spv, sizeof copy);
    kernel.spv = copy;
    kernel.bytes -= 4;
    run_cached(p, 12, true);
    kernel.bytes += 4;
    CHECK_EQ(storage_range, RL_ORBIS_PAGE);
    CHECK_EQ(compute_creates, 1);
    CHECK_EQ(storage_creates, 1);
    CHECK_EQ(storage_destroys, 0);
    mem[512] ^= 1;
    run_cached(p, 13, false);
    mem[512] ^= 1;
    device.checked_QueueSubmit = reject_compute;
    run_cached(p, 14, false);
    CHECK_EQ(storage_destroys, 1);
    CHECK_EQ(compute_destroys, 1);
    device.checked_QueueSubmit = __real_rl_vkdev()->checked_QueueSubmit;
    run_cached(p, 15, true);
    CHECK_EQ(compute_creates, 2);
    for (unsigned i = 1; i <= 16; ++i) {
        copy[2] = i;
        run_cached(p, 15 + i, true);
        CHECK_EQ(compute_creates, 2 + i);
    }
    CHECK_EQ(compute_destroys, 2);
    copy[2] = 0;
    run_cached(p, 32, true);
    CHECK_EQ(compute_creates, 19);
    rl_orbis_pm4_free(p);
    p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(p);
    p->read = rd;
    p->write = wr;
    run_cached(p, 32, true);
    CHECK_EQ(compute_creates, 19);
    CHECK_EQ(compute_destroys, 3);
    copy[2] = 1;
    run_cached(p, 33, true);
    CHECK_EQ(storage_creates, 2);
    CHECK_EQ(storage_destroys, 1);
    CHECK_EQ(compute_creates, 20);
    rl_orbis_compute_reset();
    CHECK_EQ(compute_destroys, compute_creates);
    CHECK_EQ(storage_destroys, storage_creates);
    run_cached(p, 34, true);
    CHECK_EQ(compute_creates, 21);
    copy[2] = 0;
    run_cached(p, 35, true);
    CHECK_EQ(compute_creates, 22);
    device.checked_WaitForFences = lose_compute;
    run_cached(p, 33, false);
    CHECK(rl_vkdev_lost());
    CHECK_EQ(compute_destroys, compute_creates - 1);
    rl_orbis_pm4_free(p);
    rl_vkdev_reap();
    CHECK_EQ(compute_destroys, compute_creates);
    CHECK_EQ(storage_destroys, storage_creates);
    compute_device = NULL;
}
#endif

TEST(orbis_compute_one_vulkan)
{
    static const uint32_t spv[] = {
#include "compute_spv.inc"
    };
    rl_orbis_compute kernel = {
        .code = code, .code_bytes = sizeof code, .spv = spv, .spv_bytes = sizeof spv, .rsrc2 = 6, .threads = { 1, 1, 1 }, .rsrc1_mode = 0x8f0000, .base = 16, .bytes = 16
    };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const rlvk_dev *v = rl_vkdev();
    typedef void(RLVK_CALL *props_fn)(rlvk_handle, void *);
    props_fn props = (props_fn)v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
    CHECK(props != NULL);
    VkPhysicalDeviceProperties info = { 0 };
    props(v->phys, &info);
    rl_orbis_pm4_callbacks cb = { .user = &kernel, .dispatch = dispatch_fixture };
    attempt(&rl_orbis_pm4_gfx7, cb, DIRECT, false);
    for (enum variant change = CHANGED_CODE; change <= GRAPHICS; change++)
        attempt(&rl_orbis_pm4_gfx10, cb, change, false);
    attempt(&rl_orbis_pm4_gfx10, cb, DIRECT, true);
    attempt(&rl_orbis_pm4_gfx10, cb, INDIRECT, true);
    uint32_t padding[sizeof spv / sizeof *spv];
    memcpy(padding, spv, sizeof padding);
    CHECK_EQ(padding[182], 0x4002b);
    CHECK_EQ(padding[575], 0x700f1);
    padding[185] = 128;
    padding[581] = padding[184];
    kernel.spv = padding;
    attempt(&rl_orbis_pm4_gfx10, cb, LDS_PADDING, false);
    kernel.spv = spv;
    kernel.bytes = ((size_t)info.limits.maxStorageBufferRange & ~(size_t)3) + 4;
    fprintf(stderr, "maxStorageBufferRange=%u rejected size=%zu\n", info.limits.maxStorageBufferRange, kernel.bytes);
    window_reads = 0;
    attempt(&rl_orbis_pm4_gfx10, cb, TOO_LARGE, false);
    CHECK_EQ(window_reads, 0);
    uint32_t wide[sizeof spv / sizeof *spv + 2];
    memcpy(wide, spv, 5 * sizeof *spv);
    wide[5] = 0x20011;
    wide[6] = 12;
    memcpy(wide + 7, spv + 5, sizeof spv - 5 * sizeof *spv);
    kernel.spv = wide;
    kernel.spv_bytes = sizeof wide;
    kernel.base = 12;
    kernel.bytes = 16;
    attempt(&rl_orbis_pm4_gfx10, cb, UNALIGNED_X2, false);
}

static bool disable_buffer_int64_atomics(void *user, rl_vkdev_build *b)
{
    (void)user;
    static VkPhysicalDeviceShaderAtomicInt64Features disabled = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES };
    rl_vkdev_chain(b, &disabled);
    return true;
}

static int reject_missing_x2_feature(const char *arg)
{
    (void)arg;
    static const uint32_t spv[] = {
#include "compute_spv.inc"
    };
    rl_vkdev_require("Orbis test disables 64-bit buffer atomics", RLVK_API_VERSION_1_2,
                     RLVK_QUEUE_COMPUTE_BIT, disable_buffer_int64_atomics, NULL);
    if (!rl_orbis_compute_require())
        return 2;
    if (!T_NEED_VK(rl_vkdev_probe()))
        return t_result();
    rl_orbis_compute kernel = {
        .code = code, .code_bytes = sizeof code, .spv = spv, .spv_bytes = sizeof spv,
        .rsrc2 = 6, .threads = { 1, 1, 1 }, .rsrc1_mode = 0x8f0000, .base = 16, .bytes = 16,
    };
    rl_orbis_pm4_callbacks cb = { .user = &kernel, .dispatch = dispatch_fixture };
    attempt(&rl_orbis_pm4_gfx10, cb, DIRECT, true);
    uint32_t wide[sizeof spv / sizeof *spv + 2];
    memcpy(wide, spv, 5 * sizeof *spv);
    wide[5] = 0x20011;
    wide[6] = 12;
    memcpy(wide + 7, spv + 5, sizeof spv - 5 * sizeof *spv);
    kernel.spv = wide;
    kernel.spv_bytes = sizeof wide;
    window_reads = 0;
    attempt(&rl_orbis_pm4_gfx10, cb, MISSING_X2_FEATURE, false);
    if (window_reads != 0) {
        fprintf(stderr, "unexpected compute window reads: %u\n", window_reads);
        return 3;
    }
    return t_result();
}

TEST(orbis_compute_missing_x2_feature_stops_before_pipeline)
{
    int result = t_child(reject_missing_x2_feature, "", NULL, 0);
    T_CHECK_CHILD(result, "Orbis dispatch without enabled buffer int64 atomics");
}

static bool refuse_window_read(uint64_t a, void *dst, size_t n)
{
    return rd(a, dst, n) && a != 16;
}

static unsigned view_writes;

static bool view_write(uint64_t a, const void *src, size_t n)
{
    ++view_writes;
    return wr(a, src, n);
}

TEST(orbis_compute_live_view_orders_access_and_discards_failed_attempts)
{
    static const uint32_t shader[] = {
        0xf4000202, 0xfa000008, 0xbf8c0000, 0x7e020208, 0xe0700000, 0x80000100, 0xbbfd0000,
        0xdc308000, 0x02040000, 0xbf8c0000, 0xdc708004, 0x00040200, 0xbbfd0000, 0xbf810000,
    };
    static const uint32_t spv[] = {
#include "compute_view_spv.inc"
    };
    const rl_orbis_compute kernel = {
        .code = shader, .code_bytes = sizeof shader, .spv = spv, .spv_bytes = sizeof spv,
        .rsrc2 = 0x8e, .threads = { 1, 1, 1 }, .rsrc1_mode = 0xc0000,
        .base = 16, .bytes = 12, .raw_buffer = true, .wave64 = true, .view_abi = 1,
    };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    memcpy(mem + 512, shader, sizeof shader);
    mem[4] = 1;
    mem[5] = 2;
    mem[6] = 37;
    for (unsigned pass = 0; pass < 3; ++pass) {
        uint32_t commands[] = {
            SH(0x207, 3), 1, 1, 1, SH(0x20c, 2), 8, 0,
            SH(0x212, 2), 0xc0000, 0x8e,
            SH(0x240, 7), pass == 2 ? 28 : 16, 0, pass == 1 ? 0 : 4, 0x31014fac, 16, 0, 0,
        };
        memcpy(mem + 64, commands, sizeof commands);
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p != NULL);
        p->read = rd;
        p->write = view_write;
        CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
        const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
        const rl_orbis_pm4_dispatch d = { .header = 0xc0031500u, .x = 1, .y = 1, .z = 1, .initiator = 0x41 };
        view_writes = 0;
        mem[5] = 2;
        CHECK_EQ(rl_orbis_compute_dispatch(&kernel, p, &packet, &d), pass != 2);
        CHECK_EQ(view_writes, pass == 2 ? 0 : pass == 1 ? 1 : 2);
        CHECK_EQ(mem[4], 37);
        CHECK_EQ(mem[5], pass == 2 ? 2 : 37);
        CHECK_EQ(mem[6], 37);
        if (pass == 2) {
            CHECK(strstr(p->error, "compute live view miss (4 bytes") != NULL);
            CHECK(strstr(p->error, "0x1c") == NULL);
            CHECK(strstr(p->detail, "miss at 0x1c (4 bytes") != NULL);
        }
        rl_orbis_pm4_free(p);
    }
}

static bool mec_rd(uint64_t a, void *dst, size_t n)
{
    const uint64_t xyz = UINT64_C(0x100000000) + 512;
    if (a == xyz && n == 12)
        return rd(512, dst, n);
    return rd(a, dst, n);
}

static bool mec_wr(uint64_t a, const void *src, size_t n)
{
    if (a == 32 && (mem[4] != 37 || mem[5] != 37 || mem[6] != 37))
        return false;
    return wr(a, src, n);
}

static bool mec_run_compute(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d)
{
    const rl_orbis_compute *kernel = user;
    const char *why = rl_orbis_compute_state(p, d, kernel);
    if (why)
        return rl_orbis_pm4_fail(p, packet, "%s", why);
    if (rl_orbis_compute_select(kernel, 1, p, d, NULL) != kernel)
        return rl_orbis_pm4_fail(p, packet, "MEC fixture did not select the authored shader");
    return rl_orbis_compute_dispatch(user, p, packet, d);
}

TEST(orbis_compute_mec_indirect_vulkan_publishes_before_completion)
{
    static const uint32_t shader[] = {
        0xf4000202, 0xfa000008, 0xbf8c0000, 0x7e020208, 0xe0700000, 0x80000100, 0xbbfd0000,
        0xdc308000, 0x02040000, 0xbf8c0000, 0xdc708004, 0x00040200, 0xbbfd0000, 0xbf810000,
    };
    static const uint32_t spv[] = {
#include "compute_view_spv.inc"
    };
    rl_orbis_compute kernel = {
        .code = shader, .code_bytes = sizeof shader, .spv = spv, .spv_bytes = sizeof spv,
        .rsrc2 = 0x8e, .threads = { 1, 1, 1 }, .rsrc1_mode = 0xc0000,
        .base = 16, .bytes = 12, .raw_buffer = true, .wave64 = true, .view_abi = 1,
    };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const char *const refusals[] = { NULL, "unsupported MEC DISPATCH_INDIRECT", "not mapped", "compute live view requires nonzero workgroup counts" };
    for (unsigned i = 0; i < sizeof refusals / sizeof refusals[0]; ++i) {
        memset(mem, 0, sizeof mem);
        memcpy(mem + 512, shader, sizeof shader);
        mem[3] = 0xaabbccdd;
        mem[4] = 1;
        mem[5] = 2;
        mem[6] = 37;
        mem[7] = 0xddccbbaa;
        mem[128] = i == 3 ? 0 : 1;
        mem[129] = mem[130] = 1;
        const uint32_t commands[] = {
            SH(0x207, 3), 1, 1, 1, SH(0x20c, 2), 8, 0,
            SH(0x212, 2), 0xc0000, 0x8e,
            SH(0x240, 7), 16, 0, 4, 0x31014fac, 16, 0, 0,
            0xc0021600u, i == 2 ? 516 : 512, 1, i == 1 ? 0x8041 : 0x41,
            0xc0004600u, 0x407,
            0xc0064900u, 0x514, 1u << 29, 32, 0, 0x12345678, 0, 0,
        };
        memcpy(mem + 64, commands, sizeof commands);
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ .user = &kernel, .dispatch = mec_run_compute });
        CHECK(p != NULL);
        p->read = mec_rd;
        p->write = mec_wr;
        bool ok = rl_orbis_pm4_run(p, 256, sizeof commands / 4);
        if (!ok)
            fprintf(stderr, "MEC case %u: %s\n", i, p->error);
        CHECK_EQ(ok, i == 0);
        if (i)
            CHECK(strstr(p->error, refusals[i]) != NULL);
        CHECK_EQ(mem[3], 0xaabbccddu);
        CHECK_EQ(mem[4], i ? 1 : 37);
        CHECK_EQ(mem[5], i ? 2 : 37);
        CHECK_EQ(mem[6], 37);
        CHECK_EQ(mem[7], 0xddccbbaau);
        CHECK_EQ(mem[8], i ? 0 : 0x12345678);
        rl_orbis_pm4_free(p);
    }
}

static unsigned mec_events;

static bool mec_complete(void *user, const rl_orbis_pm4 *p, uint64_t addr, uint64_t value)
{
    (void)user;
    (void)p;
    ++mec_events;
    return addr == 32 && value == 0x12345678 && mem[8] == value && mem[4] == 20 && mem[7] == 16;
}

TEST(orbis_compute_mec_acquire_orders_direct_to_indirect_and_release_event)
{
    static const uint32_t shader[] = { 0x7e020206, 0xe0c84000, 0x80000100, 0xbf8c0000, 0xe0700000, 0x80010100, 0xbbfd0000, 0xbf810000 };
    static const uint32_t spv[] = {
#include "compute_atomic93_spv.inc"
    };
    rl_orbis_compute kernel = {
        .code = shader, .code_bytes = sizeof shader, .spv = spv, .spv_bytes = sizeof spv,
        .rsrc2 = 0x90, .threads = { 1, 1, 1 }, .rsrc1_mode = 0xc0000,
        .base = 16, .bytes = 16, .raw_buffer = true, .wave64 = true, .view_abi = 1,
    };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const uint32_t setup[] = {
        SH(0x207, 3), 1, 1, 1, SH(0x20c, 2), 8, 0,
        SH(0x212, 2), 0xc0000, 0x90,
        SH(0x240, 8), 16, 0, 4, 0x31014fac, 28, 0, 4, 0x31014fac,
        0xc0031500, 1, 1, 1, 0x41,
    };
    const uint32_t controls[] = { 0x1000, 0, 0x2000 };
    for (unsigned i = 0; i < sizeof controls / sizeof controls[0]; ++i) {
        uint32_t commands[] = {
            0xc0065800, 0, 0, 0, 0, 0, 0, controls[i],
            0xc0021600, 16, 0, 0x41,
            0xc0004600, 0x407,
            0xc0064900, 0x514, 0x22000000, 32, 0, 0x12345678, 0, 0,
        };
        memset(mem, 0, sizeof mem);
        mem[5] = mem[6] = 1;
        memcpy(mem + 64, setup, sizeof setup);
        memcpy(mem + 128, commands, sizeof commands);
        memcpy(mem + 512, shader, sizeof shader);
        mec_events = 0;
        rl_orbis_pm4_callbacks cb = { .user = &kernel, .dispatch = mec_run_compute, .interrupt = mec_complete };
        CHECK(!rl_orbis_pm4_map_mec(cb, UINT64_MAX - 3, 8));
        CHECK(!rl_orbis_pm4_map_mec(cb, 256, 2));
        rl_orbis_pm4 *p = rl_orbis_pm4_map_mec(cb, 256, 256 + sizeof commands);
        CHECK(p != NULL);
        p->read = rd;
        p->write = wr;
        CHECK(!rl_orbis_pm4_run(p, 252, 1));
        CHECK(!rl_orbis_pm4_run(p, 512, sizeof commands / 4 + 1));
        CHECK(!rl_orbis_pm4_run(p, 256, UINT64_MAX));
        CHECK_EQ(rl_orbis_pm4_reg(p, 0x2e40), 0);
        CHECK(rl_orbis_pm4_run(p, 256, sizeof setup / 4));
        CHECK_EQ(mem[4], 4);
        CHECK_EQ(mem[7], 0);
        CHECK_EQ(mec_events, 0);
        bool ok = rl_orbis_pm4_run(p, 512, sizeof commands / 4);
        if (!ok)
            fprintf(stderr, "MEC acquire %u: %s\n", i, p->error);
        CHECK_EQ(ok, i != 2);
        if (!ok)
            CHECK(strstr(p->error, "MEC ACQUIRE_MEM"));
        CHECK_EQ(mem[4], ok ? 20 : 4);
        CHECK_EQ(mem[5], 1);
        CHECK_EQ(mem[6], 1);
        CHECK_EQ(mem[7], ok ? 16 : 0);
        CHECK_EQ(mem[8], ok ? 0x12345678 : 0);
        CHECK_EQ(mec_events, ok ? 1 : 0);
        const uint32_t rejected[][8] = {
            { 0xc0065800, 0, 1 }, { 0xc0065800, 0, 0, 0, 0, 0, 1 },
            { 0xc0065802 }, { 0xc0016900, 0x80, 1 }, { 0xc0017602, 0x100, 1 },
            { 0xc0064900, 0x514, 0x21000000, 32, 0, 1 }, { 0xc0004600, 0x40f },
        };
        for (size_t j = 0; j < sizeof rejected / sizeof rejected[0]; ++j) {
            memcpy(mem + 128, rejected[j], sizeof rejected[j]);
            CHECK(!rl_orbis_pm4_run(p, 512, 8));
            CHECK(strstr(p->error, "unsupported MEC"));
            CHECK_EQ(mem[8], ok ? 0x12345678 : 0);
            CHECK_EQ(mec_events, ok ? 1 : 0);
        }
        rl_orbis_pm4_free(p);
        if (i != 0)
            continue;
        memset(mem, 0, sizeof mem);
        mem[5] = mem[6] = 1;
        memcpy(mem + 64, setup, sizeof setup);
        memcpy(mem + 64 + sizeof setup / 4, commands, sizeof commands);
        memcpy(mem + 512, shader, sizeof shader);
        mec_events = 0;
        p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
        CHECK(p);
        p->ordered_memory = p->acb = true;
        p->read = rd;
        p->write = wr;
        size_t count = (sizeof setup + sizeof commands) / 4;
        CHECK(!rl_orbis_pm4_run(p, 256, count));
        CHECK(strstr(p->error, "unsupported ACB"));
        CHECK_EQ(mem[4], 0);
        CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "sceAgcDriverSubmitAcb", 1), 0);
        bool submitted = rl_orbis_pm4_run(p, 256, count);
        CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
        if (!submitted)
            fprintf(stderr, "ACB compute sequence: %s\n", p->error);
        CHECK(submitted);
        CHECK_EQ(mem[4], 20);
        CHECK_EQ(mem[7], 16);
        CHECK_EQ(mem[8], 0x12345678);
        CHECK_EQ(mec_events, 1);
        rl_orbis_pm4_free(p);
    }
}

struct view_live_case {
    const uint32_t *code, *spv;
    size_t code_bytes, spv_bytes;
};

struct view_shape {
    uint32_t threads[3], rsrc2;
    bool wave64;
};

static void run_view_grid(const struct view_live_case *c, const uint32_t sgpr[8], const uint32_t *initial,
                               const uint32_t *expected, size_t bytes, const char *failure, uint32_t base, struct view_shape shape,
                          uint32_t nx, uint32_t ny, uint32_t nz)
{
    const rl_orbis_compute kernel = {
        .code = c->code, .code_bytes = c->code_bytes, .spv = c->spv, .spv_bytes = c->spv_bytes,
        .rsrc2 = shape.rsrc2, .threads = { shape.threads[0], shape.threads[1], shape.threads[2] }, .rsrc1_mode = 0xc0000,
        .base = base, .bytes = bytes, .raw_buffer = true, .wave64 = shape.wave64, .view_abi = 1,
    };
    uint32_t commands[] = {
        SH(0x207, 3), shape.threads[0], shape.threads[1], shape.threads[2], SH(0x20c, 2), 8, 0,
        SH(0x212, 2), 0xc0000, shape.rsrc2, SH(0x240, 8), 0, 0, 0, 0, 0, 0, 0, 0,
    };
    memcpy(commands + sizeof commands / sizeof *commands - 8, sgpr, 8 * sizeof *sgpr);
    memcpy(mem + base / 4, initial, bytes);
    memcpy(mem + 64, commands, sizeof commands);
    memcpy(mem + 512, c->code, c->code_bytes);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = rd;
    p->write = view_write;
    CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = { .header = 0xc0031500u, .x = nx, .y = ny, .z = nz, .initiator = shape.wave64 ? 0x41 : 0x8041 };
    view_writes = 0;
    uint64_t start = rl_clock_ns();
    bool ok = rl_orbis_compute_dispatch(&kernel, p, &packet, &d);
    uint64_t elapsed = rl_clock_ns() - start;
    if (ok)
        fprintf(stderr, "compute grid %ux%ux%u: %llu ns, %llu ns/group\n", nx, ny, nz,
                (unsigned long long)elapsed, (unsigned long long)(elapsed / nx / ny / nz));
    CHECK_EQ(ok, failure == NULL);
    CHECK_EQ(view_writes != 0, !failure && memcmp(initial, expected, bytes) != 0);
    CHECK_EQ(memcmp(mem + base / 4, expected, bytes), 0);
    if (failure) {
        fprintf(stderr, "%s\n", p->error);
        CHECK(strstr(p->error, failure) != NULL);
    }
    rl_orbis_pm4_free(p);
}

static void run_view_shape(const struct view_live_case *c, const uint32_t sgpr[8], const uint32_t *initial,
                               const uint32_t *expected, size_t bytes, const char *failure, uint32_t base, struct view_shape shape)
{
    run_view_grid(c, sgpr, initial, expected, bytes, failure, base, shape, 1, 1, 1);
}

static void run_view_at(const struct view_live_case *c, const uint32_t sgpr[8], const uint32_t *initial,
                               const uint32_t *expected, size_t bytes, const char *failure, uint32_t base)
{
    run_view_shape(c, sgpr, initial, expected, bytes, failure, base, (struct view_shape){ { 1, 1, 1 }, 0x90, true });
}

static void check_ids(const struct view_live_case *c, struct view_shape shape)
{
    const uint32_t sgpr[8] = { 4096 };
    uint32_t input[8][64 * 8], expected[8][64 * 8];
    memset(input, 0xa5, sizeof input);
    memcpy(expected, input, sizeof input);
    for (uint32_t group = 0; group < 8; ++group) {
        size_t at = 0;
        for (uint32_t z = 0; z < shape.threads[2]; ++z) {
            for (uint32_t y = 0; y < shape.threads[1]; ++y) {
                for (uint32_t x = 0; x < shape.threads[0]; ++x) {
                    const uint32_t ids[] = { x, y, z, group & 1, (group >> 1) & 1, group >> 2 };
                    memcpy(expected[group] + at, ids, sizeof ids);
                    at += 8;
                }
            }
        }
    }
    run_view_shape(c, sgpr, input[0], expected[0], sizeof input[0], NULL, sgpr[0], shape);
    run_view_grid(c, sgpr, input[0], input[0], 7 * sizeof input[0], "compute live view miss", sgpr[0], shape, 2, 2, 2);
    run_view_grid(c, sgpr, input[0], expected[0], sizeof input, NULL, sgpr[0], shape, 2, 2, 2);
}

TEST(orbis_compute_live_view_writes_only_active_xyz_lanes)
{
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    static const uint32_t code_x[] = { 0x7e060208, 0x7e080209, 0x7e0a020a, 0x340c0286, 0x340e0486, 0x380c0d00, 0x380c0d07, 0x340e0686, 0x380c0d07, 0x340e0887, 0x380c0d07, 0x340e0a88, 0x380c0d07, 0x340c0c85, 0xdc708000, 0x00000006, 0xdc708004, 0x00000106, 0xdc708008, 0x00000206, 0xdc70800c, 0x00000306, 0xdc708010, 0x00000406, 0xdc708014, 0x00000506, 0xbbfd0000, 0xbf810000 };
    static const uint32_t spv_x[] = {
#include "compute_ids_x_spv.inc"
    };
    const struct view_live_case ids_x = { code_x, spv_x, sizeof code_x, sizeof spv_x };
    check_ids(&ids_x, (struct view_shape){ { 64, 1, 1 }, 0x1390, true });
    static const uint32_t code_xy[] = { 0x7e060208, 0x7e080209, 0x7e0a020a, 0x340c0283, 0x340e0486, 0x380c0d00, 0x380c0d07, 0x340e0686, 0x380c0d07, 0x340e0887, 0x380c0d07, 0x340e0a88, 0x380c0d07, 0x340c0c85, 0xdc708000, 0x00000006, 0xdc708004, 0x00000106, 0xdc708008, 0x00000206, 0xdc70800c, 0x00000306, 0xdc708010, 0x00000406, 0xdc708014, 0x00000506, 0xbbfd0000, 0xbf810000 };
    static const uint32_t spv_xy[] = {
#include "compute_ids_xy_spv.inc"
    };
    const struct view_live_case ids_xy = { code_xy, spv_xy, sizeof code_xy, sizeof spv_xy };
    check_ids(&ids_xy, (struct view_shape){ { 8, 8, 1 }, 0x1390, true });
    static const uint32_t code_xyz[] = { 0x7e060208, 0x7e080209, 0x7e0a020a, 0x340c0282, 0x340e0484, 0x380c0d00, 0x380c0d07, 0x340e0686, 0x380c0d07, 0x340e0887, 0x380c0d07, 0x340e0a88, 0x380c0d07, 0x340c0c85, 0xdc708000, 0x00000006, 0xdc708004, 0x00000106, 0xdc708008, 0x00000206, 0xdc70800c, 0x00000306, 0xdc708010, 0x00000406, 0xdc708014, 0x00000506, 0xbbfd0000, 0xbf810000 };
    static const uint32_t spv_xyz[] = {
#include "compute_ids_xyz_spv.inc"
    };
    const struct view_live_case ids_xyz = { code_xyz, spv_xyz, sizeof code_xyz, sizeof spv_xyz };
    check_ids(&ids_xyz, (struct view_shape){ { 4, 4, 4 }, 0x1390, true });
    static const uint32_t code_tail[] = { 0x7e060208, 0x7e080209, 0x7e0a020a, 0x340c0282, 0x340e0484, 0x380c0d00, 0x380c0d07, 0x340e0686, 0x380c0d07, 0x340e0887, 0x380c0d07, 0x340e0a88, 0x380c0d07, 0x340c0c85, 0xdc708000, 0x00000006, 0xdc708004, 0x00000106, 0xdc708008, 0x00000206, 0xdc70800c, 0x00000306, 0xdc708010, 0x00000406, 0xdc708014, 0x00000506, 0xbbfd0000, 0xbf810000 };
    static const uint32_t spv_tail[] = {
#include "compute_ids_tail_spv.inc"
    };
    const struct view_live_case ids_tail = { code_tail, spv_tail, sizeof code_tail, sizeof spv_tail };
    check_ids(&ids_tail, (struct view_shape){ { 4, 4, 3 }, 0x1390, true });
    static const uint32_t code_small[] = { 0x7e060208, 0x7e080209, 0x7e0a020a, 0x340c0282, 0x340e0484, 0x380c0d00, 0x380c0d07, 0x340e0686, 0x380c0d07, 0x340e0887, 0x380c0d07, 0x340e0a88, 0x380c0d07, 0x340c0c85, 0xdc708000, 0x00000006, 0xdc708004, 0x00000106, 0xdc708008, 0x00000206, 0xdc70800c, 0x00000306, 0xdc708010, 0x00000406, 0xdc708014, 0x00000506, 0xbbfd0000, 0xbf810000 };
    static const uint32_t spv_small[] = {
#include "compute_ids_small_spv.inc"
    };
    const struct view_live_case ids_small = { code_small, spv_small, sizeof code_small, sizeof spv_small };
    check_ids(&ids_small, (struct view_shape){ { 4, 4, 2 }, 0x1390, false });
    static const uint32_t code_partial[] = { 0x7e060208, 0x7e080209, 0x7e0a020a, 0x340c0282, 0x340e0483, 0x380c0d00, 0x380c0d07, 0x340e0686, 0x380c0d07, 0x340e0887, 0x380c0d07, 0x340e0a88, 0x380c0d07, 0x340c0c85, 0xdc708000, 0x00000006, 0xdc708004, 0x00000106, 0xdc708008, 0x00000206, 0xdc70800c, 0x00000306, 0xdc708010, 0x00000406, 0xdc708014, 0x00000506, 0xbbfd0000, 0xbf810000 };
    static const uint32_t spv_partial[] = {
#include "compute_ids_partial_spv.inc"
    };
    const struct view_live_case ids_partial = { code_partial, spv_partial, sizeof code_partial, sizeof spv_partial };
    check_ids(&ids_partial, (struct view_shape){ { 4, 2, 3 }, 0x1390, false });
}
TEST(orbis_compute_live_view_executes_paired_atomics_and_group_memory)
{
    static const uint32_t pair95_code[] = { 0x7e020206, 0x7e040207, 0xe1684000, 0x80000100, 0xbf8c0000, 0xe0740000, 0x80010100, 0xbbfd0000, 0xbf810000 };
    static const uint32_t pair95_spv[] = {
#include "compute_pair95_spv.inc"
    };
    const struct view_live_case pair95 = { pair95_code, pair95_spv, sizeof pair95_code, sizeof pair95_spv };
    static const uint32_t lds98_code[] = { 0x7e020280, 0x7e0402a5, 0xd8340000, 0x00000201, 0xbf8c0000, 0xd8d80000, 0x03000001, 0xbf8c0000, 0xdc708000, 0x00000301, 0xbbfd0000, 0xbf810000 };
    static const uint32_t lds98_spv[] = {
#include "compute_lds98_spv.inc"
    };
    const struct view_live_case lds98 = { lds98_code, lds98_spv, sizeof lds98_code, sizeof lds98_spv };
    static const uint32_t uninit98_code[] = { 0x7e020280, 0x7e0402a5, 0xd8340000, 0x00000201, 0xbf8c0000, 0xd8d80004, 0x03000001, 0xbf8c0000, 0xdc708000, 0x00000301, 0xbbfd0000, 0xbf810000 };
    static const uint32_t uninit98_spv[] = {
#include "compute_uninit98_spv.inc"
    };
    const struct view_live_case uninit98 = { uninit98_code, uninit98_spv, sizeof uninit98_code, sizeof uninit98_spv };
    static const uint32_t bounds98_code[] = { 0x7e020280, 0x7e0402a5, 0xd8340000, 0x00000201, 0xbf8c0000, 0xd8d80200, 0x03000001, 0xbf8c0000, 0xdc708000, 0x00000301, 0xbbfd0000, 0xbf810000 };
    static const uint32_t bounds98_spv[] = {
#include "compute_bounds98_spv.inc"
    };
    const struct view_live_case bounds98 = { bounds98_code, bounds98_spv, sizeof bounds98_code, sizeof bounds98_spv };
    static const uint32_t conflict98_code[] = { 0x7e020280, 0x7e0402a5, 0xd8340000, 0x00000201, 0xbf8c0000, 0xbf810000 };
    static const uint32_t conflict98_spv[] = {
#include "compute_conflict98_spv.inc"
    };
    const struct view_live_case conflict98 = { conflict98_code, conflict98_spv, sizeof conflict98_code, sizeof conflict98_spv };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const uint32_t args[] = { 16, 0, 8, 0x31014fac, 24, 0, 8, 0x31014fac };
    const uint32_t input[] = { 3, 5, 9, 10 };
    const struct view_shape single = { { 1, 1, 1 }, 0x10, true };
    run_view_shape(&pair95, args, input, (const uint32_t[]){ 11, 0x31014fad, 3, 5 }, sizeof input, NULL, 16, single);
    const uint32_t sgpr[8] = { 16 };
    const uint32_t guard = 0xfeedface, result = 37;
    struct view_shape shape = { { 1, 1, 1 }, 0x8010, true };
    run_view_shape(&lds98, sgpr, &guard, &result, sizeof guard, NULL, 16, shape);
    run_view_shape(&uninit98, sgpr, &guard, &guard, sizeof guard, "read of uninitialized group memory", 16, shape);
    run_view_shape(&bounds98, sgpr, &guard, &guard, sizeof guard, "group memory bounds", 16, shape);
    shape.threads[0] = 2;
    run_view_shape(&conflict98, sgpr, &guard, &guard, sizeof guard, "conflicting store to group memory", 16, shape);
}

static void run_view_live_case(const struct view_live_case *c, const uint32_t sgpr[8], const uint32_t *initial,
                               const uint32_t *expected, size_t bytes, const char *failure)
{
    run_view_at(c, sgpr, initial, expected, bytes, failure, 16);
}

TEST(orbis_compute_live_view_executes_scalar_and_atomic_buffer_forms)
{
    static const uint32_t scalar90_code[] = { 0xbeea0384, 0xbeeb0388, 0xbe88038c, 0xf4200400, 0xfa000010, 0xf4200440, 0xd4000010, 0xf4200480, 0xd6000010, 0xf42004c0, 0x10000010, 0xbf8c0000, 0x7e020210, 0x7e040211, 0x7e060212, 0x7e080213, 0xe0780000, 0x80010100, 0xbbfd0000, 0xbf810000 };
    static const uint32_t scalar90_spv[] = {
#include "compute_scalar90_spv.inc"
    };
    const struct view_live_case scalar90 = { scalar90_code, scalar90_spv, sizeof scalar90_code, sizeof scalar90_spv };
    static const uint32_t atomic93_code[] = { 0x7e020206, 0xe0c84000, 0x80000100, 0xbf8c0000, 0xe0700000, 0x80010100, 0xbbfd0000, 0xbf810000 };
    static const uint32_t atomic93_spv[] = {
#include "compute_atomic93_spv.inc"
    };
    const struct view_live_case atomic93 = { atomic93_code, atomic93_spv, sizeof atomic93_code, sizeof atomic93_spv };
    static const uint32_t extreme94_code[] = { 0x7e020207, 0xe0fc4000, 0x80000100, 0xbf8c0000, 0xdc708000, 0x00040100, 0xbbfd0000, 0xbf810000 };
    static const uint32_t extreme94_spv[] = {
#include "compute_extreme94_spv.inc"
    };
    const struct view_live_case extreme94 = { extreme94_code, extreme94_spv, sizeof extreme94_code, sizeof extreme94_spv };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const uint32_t input[] = { 1, 2, 3, 4, 0xface1234, 6, 7, 8 };
    uint32_t sgpr[] = { 16, 0, 32, 0x31014fac, 16, 0, 16, 0x31014fac };
    run_view_live_case(&scalar90, sgpr, input, (const uint32_t[]){ 0xface1234, 6, 7, 8, 0xface1234, 6, 7, 8 }, sizeof input, NULL);
    sgpr[2] = 31;
    run_view_live_case(&scalar90, sgpr, input, input, sizeof input,
                       "compute live view fault 0x4: unsupported buffer resource;");
    uint32_t args[] = { RL_ORBIS_PAGE - 4, 0, 4, 0x31014fac, RL_ORBIS_PAGE, 0, 4, 0x31014fac };
    const uint32_t pair[] = { 7, 0 };
    run_view_at(&atomic93, args, pair, pair, sizeof *pair, "compute live view miss", args[0]);
    run_view_at(&atomic93, args, pair, (const uint32_t[]){ 11, 7 }, sizeof pair, NULL, args[0]);
    const struct view_shape one = { { 1, 1, 1 }, 0x90, true };
    run_view_grid(&atomic93, args, pair, pair, sizeof *pair, "compute live view miss", args[0], one, 2, 3, 4);
    run_view_grid(&atomic93, args, pair, (const uint32_t[]){ 103, 99 }, sizeof pair, NULL, args[0], one, 2, 3, 4);
    args[0] = 16;
    args[4] = 20;
    for (uint32_t n = 1; n <= 4096; n *= 64) {
        const uint32_t expected[] = { 7 + 4 * n, 3 + 4 * n };
        run_view_grid(&atomic93, args, pair, expected, sizeof pair, NULL, args[0], one, n, 1, 1);
    }
    args[0] = RL_ORBIS_PAGE - 4;
    args[4] = RL_ORBIS_PAGE;
    args[6] = 0;
    args[7] = 0x80000001;
    const uint32_t floats[] = { 1, 0 };
    run_view_at(&extreme94, args, floats, (const uint32_t[]){ 0x80000000, 1 }, sizeof floats, NULL, args[0]);
    args[7] = 0xff800003;
    run_view_at(&extreme94, args, floats, (const uint32_t[]){ 0xffc00003, 1 }, sizeof floats, NULL, args[0]);
}

TEST(orbis_compute_live_view_executes_wider_buffer_forms)
{
    static const uint32_t idx_code[] = { 0x7e0602a5, 0xe0700000, 0x80000300, 0xbbfd0000, 0x7e020281, 0x7e0602ab, 0xe0702000, 0x80010301, 0xbbfd0000, 0xbf810000 };
    static const uint32_t off_code[] = { 0x7e0602a5, 0xe0700000, 0x80000300, 0xbbfd0000, 0x7e020284, 0x7e0602ab, 0xe0701000, 0x80010301, 0xbbfd0000, 0xbf810000 };
    static const uint32_t vector_code[] = { 0xe0380010, 0x80000100, 0xbf8c0000, 0xe0780000, 0x80010100, 0xbbfd0000, 0xbf810000 };
    static const uint32_t narrow_code[] = { 0xe0200013, 0x80000100, 0xe0280012, 0x80000200, 0xbf8c0000, 0xe0740000, 0x80010100, 0xbbfd0000, 0xbf810000 };
    static const uint32_t xyz_code[] = { 0xe0080000, 0x80000100, 0xbf8c0000, 0xe07c0000, 0x80010100, 0xbbfd0000, 0xbf810000 };
    static const uint32_t idx_spv[] = {
#include "compute_idx83_spv.inc"
    };
    static const uint32_t off_spv[] = {
#include "compute_off83_spv.inc"
    };
    static const uint32_t vector_spv[] = {
#include "compute_vector84_spv.inc"
    };
    static const uint32_t narrow_spv[] = {
#include "compute_narrow85_spv.inc"
    };
    static const uint32_t xyz_spv[] = {
#include "compute_xyz87_spv.inc"
    };
    const struct view_live_case idx = { idx_code, idx_spv, sizeof idx_code, sizeof idx_spv };
    const struct view_live_case off = { off_code, off_spv, sizeof off_code, sizeof off_spv };
    const struct view_live_case vector = { vector_code, vector_spv, sizeof vector_code, sizeof vector_spv };
    const struct view_live_case narrow = { narrow_code, narrow_spv, sizeof narrow_code, sizeof narrow_spv };
    const struct view_live_case xyz = { xyz_code, xyz_spv, sizeof xyz_code, sizeof xyz_spv };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    uint32_t sgpr[] = { 16, 0, 16, 0x31014004, 16, 8 << 16, 2, 0x01014004 };
    const uint32_t zero[4] = { 0 };
    run_view_live_case(&idx, sgpr, zero, (const uint32_t[]){ 37, 0, 43, 0 }, sizeof zero, NULL);
    run_view_live_case(&off, sgpr, zero, (const uint32_t[]){ 37, 43, 0, 0 }, sizeof zero, NULL);
    const struct { unsigned word, bit; const char *name; } faults[] = {
        { 5, 31, "swizzle" }, { 7, 23, "ADD_TID" }, { 7, 25, "reserved V# control" },
    };
    for (size_t i = 0; i < sizeof faults / sizeof *faults; ++i) {
        sgpr[faults[i].word] ^= 1u << faults[i].bit;
        run_view_live_case(&idx, sgpr, zero, zero, sizeof zero, faults[i].name);
        sgpr[faults[i].word] ^= 1u << faults[i].bit;
    }
    const uint32_t input[] = { 1, 2, 3, 4, 0xface1234, 6, 7, 8 };
    /** Inject fault bits at the existing swizzle fault site to test
     * ABI reporting independently of the translator. */
    uint32_t injected[sizeof idx_spv / sizeof *idx_spv];
    memcpy(injected, idx_spv, sizeof injected);
    size_t site = 0;
    for (size_t i = 5; i < sizeof injected / sizeof *injected; ++i) {
        if (injected[i] == (1u << 17) && injected[i - 3] == 0x0004002b) {
            CHECK_EQ(site, 0);
            site = i;
        }
    }
    CHECK(site != 0);
    const struct { uint32_t bits; const char *name; } diagnoses[] = {
        { 2, "outside memory window" },
        { 8, "ran past shader end" },
        { 16, "unsupported image, sampler or buffer format" },
        { 32, "VGPR index out of range" },
        { 64 | (19u << 8), "a wave hit S_TRAP id 19" },
        { 128, "ambiguous LDS allocation padding" },
        { 1u << 20, "read of uninitialized group memory" },
        { 1u << 21, "conflicting store to group memory" },
        { 1u << 22, "group memory bounds" },
        { 1u << 23, "invalid vertex export" },
        { 1u << 26, "invalid V# FORMAT" },
        { 1u << 28, "unsupported V# TYPE" },
        { 1u << 30, "unsupported quad layout" },
    };
    struct view_live_case diagnosed = idx;
    diagnosed.spv = injected;
    sgpr[5] ^= 1u << 31;
    for (unsigned i = 0; i < sizeof diagnoses / sizeof *diagnoses; ++i) {
        injected[site] = diagnoses[i].bits;
        run_view_live_case(&diagnosed, sgpr, zero, zero, sizeof zero, diagnoses[i].name);
    }
    sgpr[5] ^= 1u << 31;
    const uint32_t raw_sgpr[] = { 16, 0, 32, 0x31014fac, 16, 0, 16, 0x31014fac };
    memcpy(sgpr, raw_sgpr, sizeof sgpr);
    run_view_live_case(&vector, sgpr, input, (const uint32_t[]){ 0xface1234, 6, 7, 8, 0xface1234, 6, 7, 8 }, sizeof input, NULL);
    run_view_live_case(&narrow, sgpr, input, (const uint32_t[]){ 0xfa, 0xface, 3, 4, 0xface1234, 6, 7, 8 }, sizeof input, NULL);
    sgpr[2] = 31;
    run_view_live_case(&vector, sgpr, input, (const uint32_t[]){ 0xface1234, 6, 7, 0, 0xface1234, 6, 7, 8 }, sizeof input, NULL);
    sgpr[0] = 32;
    sgpr[2] = 12;
    sgpr[3] = 0x31048fac;
    run_view_live_case(&xyz, sgpr, input, (const uint32_t[]){ 0xface1234, 6, 7, 4, 0xface1234, 6, 7, 8 }, sizeof input, NULL);
    sgpr[2] = 11;
    run_view_live_case(&xyz, sgpr, input, (const uint32_t[]){ 0, 0, 0, 4, 0xface1234, 6, 7, 8 }, sizeof input, NULL);
    sgpr[2] = 12;
    sgpr[3] = 0x31048fad;
    run_view_live_case(&xyz, sgpr, input, input, sizeof input, "compute live view fault");
}

static uint64_t retry_reads[3];
static unsigned retry_read_count, retry_writes;
static size_t retry_bytes_read, retry_bytes_written;

static bool read_retry(uint64_t a, void *dst, size_t n)
{
    if (a < sizeof mem)
        return rd(a, dst, n);
    if (retry_read_count < sizeof retry_reads / sizeof *retry_reads)
        retry_reads[retry_read_count] = a;
    ++retry_read_count;
    retry_bytes_read += n;
    return rl_orbis_read(a, dst, n);
}

static bool write_retry(uint64_t a, const void *src, size_t n)
{
    ++retry_writes;
    retry_bytes_written += n;
    return rl_orbis_write(a, src, n);
}

TEST(orbis_compute_live_view_retries_inside_a_huge_span_without_publishing_failures)
{
    static const uint32_t shader[] = {
        0xf4000203, 0xfa000008, 0xbf8c0000, 0x7e020208, 0xe0700000, 0x80000100, 0xbbfd0000,
        0xdc308000, 0x02040000, 0xbf8c0000, 0xdc708004, 0x00040200, 0xbbfd0000, 0xbf810000,
    };
    static const uint32_t spv[] = {
#include "compute_retry_spv.inc"
    };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const rlvk_dev *v = rl_vkdev();
    typedef void(RLVK_CALL *props_fn)(rlvk_handle, void *);
    props_fn props = (props_fn)v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
    CHECK(props != NULL);
    VkPhysicalDeviceProperties info = { 0 };
    props(v->phys, &info);
    const uint64_t page = 16384;
    const uint64_t huge = ((uint64_t)info.limits.maxStorageBufferRange / page + 1) * page;
    CHECK(huge >= 4 * page);
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    memcpy(mem + 512, shader, sizeof shader);
    for (unsigned miss = 0; miss < 2; ++miss) {
        uint64_t left = UINT64_C(0x400000000) + miss * UINT64_C(0x200000000);
        uint64_t center = left + page, right = center + page;
        uint64_t map_bytes = miss ? 2 * page : huge;
        CHECK_EQ(rl_orbis_map_fixed(left, map_bytes, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
        const uint32_t old = 1, s = 37, incoming = 29, guard = 2;
        CHECK(rl_orbis_write(left, &old, sizeof old));
        CHECK(rl_orbis_write(center + 8, &s, sizeof s));
        if (!miss) {
            CHECK(rl_orbis_write(right, &incoming, sizeof incoming));
            CHECK(rl_orbis_write(right + 4, &guard, sizeof guard));
        }
        const uint32_t commands[] = {
            SH(0x207, 3), 1, 1, 1, SH(0x20c, 2), 8, 0,
            SH(0x212, 2), 0xc0000, 0x90,
            SH(0x240, 8), (uint32_t)left, (uint32_t)(left >> 32), 4, 0x31014fac,
            (uint32_t)right, (uint32_t)(right >> 32), (uint32_t)center, (uint32_t)(center >> 32),
        };
        memcpy(mem + 64, commands, sizeof commands);
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p != NULL);
        p->read = read_retry;
        p->write = write_retry;
        CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
        const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
        const rl_orbis_pm4_dispatch d = { .header = 0xc0031500u, .x = 1, .y = 1, .z = 1, .initiator = 0x41 };
        rl_orbis_compute k = {
            .code = shader, .code_bytes = sizeof shader, .spv = spv, .spv_bytes = sizeof spv,
            .rsrc2 = 0x90, .threads = { 1, 1, 1 }, .rsrc1_mode = 0xc0000,
            .raw_buffer = true, .wave64 = true, .view_abi = 1, .pointer_pair = 7, .displacement = 8,
        };
        CHECK(!rl_orbis_compute_bind(&k, p, &d));
        CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
        CHECK_EQ(k.bytes, map_bytes);
        retry_read_count = retry_writes = 0;
        retry_bytes_read = retry_bytes_written = 0;
        bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
        rl_orbis_compute_view_unlock();
        fprintf(stderr, "live view pass %u: %s, attempts %u, guest read %zu bytes, guest publish %zu bytes\n",
                miss, p->error, retry_read_count, retry_bytes_read, retry_bytes_written);
        CHECK_EQ(ok, !miss);
        CHECK_EQ(retry_writes, miss ? 0 : 2);
        CHECK_EQ(retry_read_count, miss ? 2 : 3);
        CHECK_EQ(retry_reads[0], center);
        CHECK_EQ(retry_reads[1], left);
        if (!miss)
            CHECK_EQ(retry_reads[2], right);
        CHECK_EQ(retry_bytes_read, (miss ? 2 : 3) * page);
        CHECK_EQ(retry_bytes_written, miss ? 0 : 2);
        uint32_t got = 0;
        CHECK(rl_orbis_read(left, &got, sizeof got));
        CHECK_EQ(got, miss ? old : s);
        if (miss) {
            CHECK(strstr(p->error, "outside mapped span") != NULL);
        } else {
            CHECK(rl_orbis_read(right + 4, &got, sizeof got));
            CHECK_EQ(got, incoming);
        }
        rl_orbis_pm4_free(p);
    }
}

TEST(orbis_compute_live_view_protects_input_pages)
{
    static const uint32_t shader[] = {
        0xf4000203, 0xfa000008, 0xbf8c0000, 0x7e020208, 0xe0700000, 0x80000100, 0xbbfd0000,
        0xdc308000, 0x02040000, 0xbf8c0000, 0xdc708004, 0x00040200, 0xbbfd0000, 0xbf810000,
    };
    static const uint32_t spv[] = {
#include "compute_guarded_spv.inc"
    };
    static const uint32_t atomic[] = { 0x7e020206, 0xe0c84000, 0x80000100, 0xbf8c0000, 0xe0700000, 0x80010100, 0xbbfd0000, 0xbf810000 };
    static const uint32_t atomic_spv[] = {
#include "compute_guarded_atomic_spv.inc"
    };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    const uint64_t page = RL_ORBIS_PAGE, io = UINT64_C(0x400000000), left = io + page;
    const uint64_t center = left + page, right = center + page;
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    const uint32_t input = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_GPU_READ;
    CHECK_EQ(rl_orbis_map_fixed(io, page, 3), 0);
    for (uint64_t a = left; a <= right; a += page) {
        CHECK(rl_orbis_write(io, &a, sizeof a));
        CHECK_EQ(rl_orbis_flex_map(io, page, rw, true, true, NULL), 0);
    }
    uint32_t expected[3 * RL_ORBIS_PAGE / 4] = { 1 }, got[3 * RL_ORBIS_PAGE / 4];
    expected[page / 4 + 2] = 37;
    expected[page / 2] = expected[page / 2 + 1] = 29;
    CHECK(rl_orbis_write(left, expected, sizeof expected));
    CHECK_EQ(rl_orbis_flex_protect(center, page, input), 0);
    for (unsigned pass = 0; pass < 6; ++pass) {
        bool add = pass == 4;
        bool success = pass == 1 || pass == 2;
        uint64_t dst = add ? center : left;
        uint64_t src = pass == 5 ? io : right;
        CHECK_EQ(rl_orbis_flex_protect(right, page, pass == 0 ? input | RL_ORBIS_PROT_WRITE : rw), 0);
        CHECK_EQ(rl_orbis_flex_protect(center, page, pass == 3 ? RL_ORBIS_PROT_READ : input), 0);
        const uint32_t commands[] = {
            SH(0x207, 3), 1, 1, 1, SH(0x20c, 2), 8, 0, SH(0x212, 2), 0xc0000, 0x90,
            SH(0x240, 8), (uint32_t)dst, (uint32_t)(dst >> 32), 4, 0x31014fac,
            (uint32_t)src, (uint32_t)(src >> 32), add ? 4 : (uint32_t)center, add ? 0x31014fac : (uint32_t)(center >> 32),
        };
        memcpy(mem + 64, commands, sizeof commands);
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p != NULL);
        p->read = read_retry;
        p->write = write_retry;
        CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
        const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
        const rl_orbis_pm4_dispatch d = { .header = 0xc0031500u, .x = pass == 1 ? 1 : 2, .y = pass == 1 ? 1 : 3, .z = pass == 1 ? 1 : 4, .initiator = 0x41 };
        rl_orbis_compute k = {
            .code = add ? atomic : shader, .code_bytes = add ? sizeof atomic : sizeof shader,
            .spv = add ? atomic_spv : spv, .spv_bytes = add ? sizeof atomic_spv : sizeof spv,
            .rsrc2 = 0x90, .threads = { 1, 1, 1 }, .rsrc1_mode = 0xc0000,
            .raw_buffer = true, .wave64 = true, .view_abi = 2, .pointer_pair = 1,
        };
        memcpy(mem + 512, k.code, k.code_bytes);
        CHECK(!rl_orbis_compute_bind(&k, p, &d));
        CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
        retry_read_count = retry_writes = 0;
        retry_bytes_read = retry_bytes_written = 0;
        bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
        rl_orbis_compute_view_unlock();
        fprintf(stderr, "guarded pass %u: %s attempts %u read %zu publish %zu\n", pass, p->error, retry_read_count,
                retry_bytes_read, retry_bytes_written);
        CHECK(rl_orbis_read(left, got, sizeof got));
        if (pass == 1)
            expected[0] = 37;
        CHECK(!memcmp(got, expected, sizeof got));
        CHECK_EQ(ok, success);
        if (success) {
            CHECK_EQ(retry_bytes_read, 3 * page);
            CHECK_EQ(retry_bytes_written, pass == 1 ? 1 : 0);
        } else {
            CHECK_EQ(retry_writes, 0);
            const char *why = pass == 3 ? "GPU read" : pass == 5 ? "mix image" : "store to input-only";
            CHECK(strstr(p->error, why) != NULL);
        }
        rl_orbis_pm4_free(p);
    }
}

static bool read_formatted_store(uint64_t addr, void *dst, size_t n)
{
    if (addr < sizeof mem)
        return rd(addr, dst, n);
    return rl_orbis_compute_view_read_locked(addr, dst, n);
}

TEST(orbis_compute_formatted_store_discards_outside_record_count)
{
#include "compute_format_store_catalog.inc"
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { RECORDS = 10240, CHANNELS = 4, BYTES = RECORDS * CHANNELS * 4 };
    const uint64_t mapping = UINT64_C(0x400000000), base = mapping + 256;
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    const uint32_t values[] = { 0x10203040, 1, 2, 0xa1b2c3d4 };
    uint32_t data[RECORDS * CHANNELS + 2];
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(mapping, BYTES + RL_ORBIS_PAGE, rw), 0);
    memset(data, 0xa5, sizeof data);
    CHECK(rl_orbis_write(base - 4, data, sizeof data));
    memcpy(mem + 512, code0, sizeof code0);
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = {
        .header = 0xc0031500, .x = 10240, .y = 1, .z = 1, .initiator = 0x41,
    };
    const uint32_t controls[] = { 0x1004bfac, 0x4afac, 0x4bfac };
    for (unsigned pass = 0; pass < 3; ++pass) {
        const uint32_t commands[] = {
            SH(0x207, 3), 64, 1, 1, SH(0x20c, 2), 8, 0,
            SH(0x212, 2), 0x402c0041, 0x90, SH(0x228, 1), 0,
            SH(0x240, 8), (uint32_t)base, (uint32_t)(base >> 32) | (16u << 16),
            RECORDS, controls[pass], values[0], values[1], values[2], values[3],
        };
        memcpy(mem + 64, commands, sizeof commands);
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p);
        p->read = rd;
        CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
        const char *reason = NULL;
        const rl_orbis_compute *selected = rl_orbis_compute_select(kernels, 1, p, &d, &reason);
        CHECK(selected == kernels);
        rl_orbis_compute k = *selected;
        reason = rl_orbis_compute_bind(&k, p, &d);
        if (pass < 2) {
            CHECK(reason && strstr(reason, pass == 0 ? "OOB_SELECT" : "FORMAT"));
        } else {
            CHECK(!reason);
            CHECK_EQ(k.base, base);
            CHECK_EQ(k.bytes, BYTES);
            uint64_t locked_base = 0;
            size_t locked_bytes = 0;
            CHECK(!rl_orbis_compute_view_lock(k.base, &locked_base, &locked_bytes));
            p->read = read_formatted_store;
            p->publish = rl_orbis_compute_publish;
            bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
            rl_orbis_compute_view_unlock();
            if (!ok)
                fprintf(stderr, "formatted dispatch: %s\n", p->error);
            CHECK(ok);
        }
        CHECK(rl_orbis_read(base - 4, data, sizeof data));
        CHECK_EQ(data[0], 0xa5a5a5a5);
        CHECK_EQ(data[RECORDS * CHANNELS + 1], 0xa5a5a5a5);
        for (unsigned i = 0; i < RECORDS; ++i) {
            const uint32_t result[] = { i % 64, 1, 2, i };
            for (unsigned c = 0; c < CHANNELS; ++c)
                CHECK_EQ(data[1 + i * CHANNELS + c], pass < 2 ? 0xa5a5a5a5 : result[c]);
        }
        rl_orbis_pm4_free(p);
    }
}

static uint64_t image_test_descriptor, image_test_root, image_test_indirect;
static bool image_test_drift, image_test_retry_root, image_test_retry_indirect;

static bool read_image_test(uint64_t addr, void *dst, size_t n)
{
    if (!read_formatted_store(addr, dst, n))
        return false;
    if (n == RL_ORBIS_PAGE && addr == image_test_root)
        image_test_retry_root = image_test_drift;
    if (n == RL_ORBIS_PAGE && addr == image_test_indirect)
        image_test_retry_indirect = image_test_retry_root;
    if (n > 32 && addr <= image_test_descriptor && image_test_descriptor - addr <= n - 32) {
        const uint32_t changed_base = (uint32_t)((image_test_descriptor + 224) >> 8);
        memcpy((uint8_t *)dst + (image_test_descriptor - addr), &changed_base, sizeof changed_base);
        image_test_drift = true;
    }
    return true;
}

TEST(orbis_compute_guarded_image_read_checks_immutable_tiles)
{
#include "compute_image_read_catalog.inc"
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const uint64_t base = UINT64_C(0x400000000);
    const uint64_t table = base + RL_ORBIS_PAGE;
    const uint64_t image = table + RL_ORBIS_PAGE;
    const uint64_t coordinates = image + RL_ORBIS_PAGE;
    const uint64_t dst = base + 256;
    const uint64_t end = coordinates + RL_ORBIS_PAGE;
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(base, end - base, rw), 0);
    memcpy(mem + 512, code0, sizeof code0);
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = {
        .header = 0xc0031500, .x = 1, .y = 1, .z = 1, .initiator = 0x41,
    };
    uint32_t payload[256];
    memset(payload, 0x57, sizeof payload);
    for (unsigned y = 0; y < 6; ++y) {
        for (unsigned x = 0; x < 7; ++x) {
            unsigned block = y / 4 * 2 + x / 4;
            unsigned word = block * 64 + (x % 4) * 16 + (y % 4) * 4;
            payload[word] = 0x3f000000u + (y << 12) + (x << 4);
            payload[word + 1] = 0x3f800000u + (y << 12) + (x << 4);
        }
    }
    CHECK(rl_orbis_write(image, payload, sizeof payload));
    const uint64_t pointers[] = { coordinates, 0 };
    const uint32_t x = 6;
    CHECK(rl_orbis_write(base, pointers, sizeof pointers));
    CHECK(rl_orbis_write(coordinates, &x, sizeof x));
    const char *refusals[] = {
        NULL, "image read descriptor", "image input outside", "store to input-only", "store to input-only",
    };
    for (unsigned pass = 0; pass < sizeof refusals / sizeof refusals[0]; ++pass) {
        uint64_t surface = pass == 2 ? end - 256 : image;
        uint64_t output = pass == 3 ? image : pass == 4 ? table + 32 : dst;
        uint32_t t[] = {
            (uint32_t)(surface >> 8), (uint32_t)(surface >> 40) | (77u << 20) | (2u << 30),
            0x00014001u, 0x90100facu, 0, 0x00700000u, pass == 1 ? 1u << 21 : 0, 0,
        };
        CHECK(rl_orbis_write(table + 32, t, sizeof t));
        const uint32_t initial[] = { 0x12345678, 0x87654321, 0x57575757 };
        CHECK(rl_orbis_write(dst, initial, sizeof initial));
        const uint32_t commands[] = {
            SH(0x207, 3), 1, 1, 1, SH(0x20c, 2), 8, 0,
            SH(0x212, 2), 0xc0000, 0x10, SH(0x228, 1), 0,
            SH(0x240, 8), (uint32_t)output, (uint32_t)(output >> 32), 0, 0,
            (uint32_t)base, (uint32_t)(base >> 32), 0, 0,
        };
        memcpy(mem + 64, commands, sizeof commands);
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p);
        p->read = rd;
        CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
        const char *reason = NULL;
        const rl_orbis_compute *selected = rl_orbis_compute_select(kernels, 1, p, &d, &reason);
        CHECK(selected == kernels);
        rl_orbis_compute k = *selected;
        CHECK(!rl_orbis_compute_bind(&k, p, &d));
        CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
        rl_orbis_compute ambiguous = k;
        ambiguous.second_pair = 1;
        ambiguous.second_bytes = 4;
        const char *combined = rl_orbis_compute_bind(&ambiguous, p, &d);
        CHECK(combined && strstr(combined, "image read with second scalar range"));
        image_test_descriptor = table + 32;
        image_test_root = base;
        image_test_indirect = coordinates;
        image_test_drift = image_test_retry_root = image_test_retry_indirect = false;
        p->read = pass == 0 ? read_image_test : read_formatted_store;
        p->publish = rl_orbis_compute_publish;
        bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
        rl_orbis_compute_view_unlock();
        if (pass == 0) {
            CHECK(image_test_drift);
            CHECK(image_test_retry_root);
            CHECK(image_test_retry_indirect);
        }
        if (ok != !refusals[pass] || (!ok && !strstr(p->error, refusals[pass])))
            fprintf(stderr, "image read dispatch %u: %s\n", pass, p->error);
        CHECK(ok == !refusals[pass]);
        if (refusals[pass])
            CHECK(strstr(p->error, refusals[pass]) != NULL);
        uint32_t results[3], still[256], descriptor[8];
        CHECK(rl_orbis_read(dst, results, sizeof results));
        CHECK_EQ(results[0], pass ? initial[0] : 0x3f005060);
        CHECK_EQ(results[1], pass ? initial[1] : 0x3f805060);
        CHECK_EQ(results[2], initial[2]);
        CHECK(rl_orbis_read(image, still, sizeof still));
        CHECK_EQ(memcmp(still, payload, sizeof still), 0);
        CHECK(rl_orbis_read(table + 32, descriptor, sizeof descriptor));
        CHECK_EQ(memcmp(descriptor, t, sizeof descriptor), 0);
        rl_orbis_pm4_free(p);
    }
}

TEST(orbis_compute_guarded_image_store_preserves_padded_volume)
{
#include "compute_image_store_catalog.inc"
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { DIM = 33, BYTES = 5 * 5 * 5 * 4096 };
    static uint8_t before[BYTES + 16], after[BYTES + 16], expected[BYTES + 16];
    const uint64_t table = UINT64_C(0x400000000), volume = table + RL_ORBIS_PAGE;
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(table, 34 * RL_ORBIS_PAGE, rw), 0);
    memcpy(mem + 512, code0, sizeof code0);
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = {
        .header = 0xc0031500, .x = 5, .y = 5, .z = 33, .initiator = 0x41,
    };
    const uint32_t commands[] = {
        SH(0x207, 3), 8, 8, 1, SH(0x20c, 2), 8, 0,
        SH(0x212, 2), 0xc0000, 0xb88, SH(0x228, 1), 0,
        SH(0x240, 4), 0, 0, (uint32_t)table, (uint32_t)(table >> 32),
    };
    memcpy(mem + 64, commands, sizeof commands);
    const uint16_t texel[] = { 0x3c01, 0x0001, 0x7c01, 0xfe1a };
    memset(before, 0x57, sizeof before);
    memcpy(expected, before, sizeof before);
    for (unsigned z = 0; z < DIM; ++z)
        for (unsigned y = 0; y < DIM; ++y)
            for (unsigned x = 0; x < DIM; ++x) {
                unsigned index = ((z / 8 * 5 + y / 8) * 5 + x / 8) * 4096;
                for (unsigned bit = 0; bit < 3; ++bit) {
                    index |= ((x >> bit) & 1) << (3 + 3 * bit);
                    index |= ((z >> bit) & 1) << (4 + 3 * bit);
                    index |= ((y >> bit) & 1) << (5 + 3 * bit);
                }
                memcpy(expected + index, texel, sizeof texel);
            }
    const char *refusals[] = { NULL, "unsupported compute image store descriptor", "aliases an input page", "outside writable checked guest pages" };
    for (unsigned pass = 0; pass < sizeof refusals / sizeof refusals[0]; ++pass) {
        uint64_t target = pass == 2 ? table : pass == 3 ? volume + 3 * RL_ORBIS_PAGE : volume;
        uint32_t t[] = {
            (uint32_t)(target >> 8), (uint32_t)(target >> 40) | (71u << 20),
            8u | (32u << 14), 0xa0500facu, 32, 0x00700000u, pass == 1 ? 1u << 21 : 0, 0,
        };
        CHECK(rl_orbis_write(table + 32, t, sizeof t));
        CHECK(rl_orbis_write(volume, before, sizeof before));
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p);
        p->read = rd;
        CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
        const char *reason = NULL;
        const rl_orbis_compute *selected = rl_orbis_compute_select(kernels, 1, p, &d, &reason);
        CHECK(selected == kernels);
        rl_orbis_compute k = *selected;
        CHECK(!rl_orbis_compute_bind(&k, p, &d));
        CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
        p->read = read_formatted_store;
        p->publish = rl_orbis_compute_publish;
        bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
        rl_orbis_compute_view_unlock();
        if (ok != !refusals[pass] || (refusals[pass] && !strstr(p->error, refusals[pass])))
            fprintf(stderr, "image store dispatch %u: %s\n", pass, p->error);
        CHECK(ok == !refusals[pass]);
        if (refusals[pass])
            CHECK(strstr(p->error, refusals[pass]) != NULL);
        CHECK(rl_orbis_read(volume, after, sizeof after));
        CHECK_EQ(memcmp(after, pass ? before : expected, sizeof after), 0);
        uint32_t unchanged[8];
        CHECK(rl_orbis_read(table + 32, unchanged, sizeof unchanged));
        CHECK_EQ(memcmp(unchanged, t, sizeof unchanged), 0);
        rl_orbis_pm4_free(p);
    }
}

TEST(orbis_compute_guarded_image_store_writes_linear_1d_exactly)
{
#include "compute_image_linear_catalog.inc"
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { TEXELS = 4096, GUARD = 64 };
    static uint32_t before[TEXELS + 2 * GUARD], after[TEXELS + 2 * GUARD], expected[TEXELS + 2 * GUARD];
    const uint64_t table = UINT64_C(0x400000000), volume = table + 2 * RL_ORBIS_PAGE + 256;
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(table, 4 * RL_ORBIS_PAGE, rw), 0);
    memcpy(mem + 512, code0, sizeof code0);
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = { .header = 0xc0031500, .x = 32, .y = 1, .z = 1, .initiator = 0x41 };
    const uint32_t commands[] = {
        SH(0x207, 3), 128, 1, 1, SH(0x20c, 2), 8, 0,
        SH(0x212, 2), 0xc0000, 0x88, SH(0x228, 1), 0,
        SH(0x240, 4), 0, 0, (uint32_t)table, (uint32_t)(table >> 32),
    };
    memcpy(mem + 64, commands, sizeof commands);
    memset(before, 0x57, sizeof before);
    memcpy(expected, before, sizeof expected);
    for (unsigned x = 0; x < TEXELS; ++x)
        expected[GUARD + x] = x;
    const char *format = "4096 linear 1D R32_FLOAT";
    const char *refusals[] = { NULL, format, format, "aliases an input page",
                              "outside writable checked guest pages", format, format, format, format };
    for (unsigned pass = 0; pass < sizeof refusals / sizeof refusals[0]; ++pass) {
        uint64_t target = pass == 3 ? table + 256 : pass == 4 ? volume + RL_ORBIS_PAGE : volume;
        uint32_t t[] = {
            (uint32_t)(target >> 8), (uint32_t)(target >> 40) | (22u << 20) | (3u << 30),
            0x3ffu, pass == 1 ? 0x80000200u : 0x80000204u, pass == 2 ? 1u : 0u, 0x00700000u, 0, 0,
        };
        if (pass == 5)
            t[1] ^= 1u << 20;
        if (pass == 6)
            t[3] ^= 1u << 20;
        if (pass == 7)
            t[3] ^= 1u << 28;
        if (pass == 8)
            t[2] ^= 1;
        CHECK(rl_orbis_write(table + 16, t, sizeof t));
        CHECK(rl_orbis_write(volume - 4 * GUARD, before, sizeof before));
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p);
        p->read = rd;
        CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
        const char *reason = NULL;
        const rl_orbis_compute *selected = rl_orbis_compute_select(kernels, 1, p, &d, &reason);
        CHECK(selected == kernels);
        rl_orbis_compute k = *selected;
        if (!pass) {
            rl_orbis_pm4_dispatch wrong = d;
            wrong.x = 31;
            reason = rl_orbis_compute_bind(&k, p, &wrong);
            CHECK(reason && strstr(reason, "32 X groups"));
            wrong = d;
            wrong.y = 2;
            reason = rl_orbis_compute_bind(&k, p, &wrong);
            CHECK(reason && strstr(reason, "32 X groups"));
        }
        CHECK(!rl_orbis_compute_bind(&k, p, &d));
        CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
        p->read = read_formatted_store;
        p->publish = rl_orbis_compute_publish;
        bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
        rl_orbis_compute_view_unlock();
        if (ok != !refusals[pass] || (refusals[pass] && !strstr(p->error, refusals[pass])))
            fprintf(stderr, "linear image dispatch %u: %s\n", pass, p->error);
        CHECK(ok == !refusals[pass]);
        if (refusals[pass])
            CHECK(strstr(p->error, refusals[pass]) != NULL);
        CHECK(rl_orbis_read(volume - 4 * GUARD, after, sizeof after));
        CHECK_EQ(memcmp(after, pass ? before : expected, sizeof after), 0);
        uint32_t unchanged[8];
        CHECK(rl_orbis_read(table + 16, unchanged, sizeof unchanged));
        CHECK_EQ(memcmp(unchanged, t, sizeof unchanged), 0);
        rl_orbis_pm4_free(p);
    }
}

#if defined(__linux__)
static bool fail_rsq_allocation;
static _Thread_local size_t image_read_bytes, image_runs;
static _Thread_local bool count_image, force_gap;
static _Thread_local rlvk_buf *image_abi;
static _Thread_local unsigned image_grids, image_groups, image_grid_x, deny_target_page, image_publications;

static const char *publish_grid(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n, bool locked)
{
    ++image_publications;
    return rl_orbis_compute_publish(addr, before, after, n, locked);
}

static void RLVK_CALL count_image_grid(rlvk_handle cmd, uint32_t x, uint32_t y, uint32_t z)
{
    ++image_grids;
    image_grid_x = x;
    image_groups += x * y * z;
    __real_rl_vkdev()->vkCmdDispatch(cmd, x, y, z);
}

bool __real_rl_orbis_compute_view_read_locked(uint64_t addr, void *dst, size_t n);
bool __wrap_rl_orbis_compute_view_read_locked(uint64_t addr, void *dst, size_t n);

bool __wrap_rl_orbis_compute_view_read_locked(uint64_t addr, void *dst, size_t n)
{
    if (count_image && n >= RL_ORBIS_PAGE)
        image_read_bytes += n;
    return __real_rl_orbis_compute_view_read_locked(addr, dst, n);
}

bool __real_rl_vkdev_buf_make(const rlvk_dev *, rlvk_buf *, rlvk_size, uint32_t, bool, bool);
bool __wrap_rl_vkdev_buf_make(const rlvk_dev *, rlvk_buf *, rlvk_size, uint32_t, bool, bool);

bool __wrap_rl_vkdev_buf_make(const rlvk_dev *v, rlvk_buf *b, rlvk_size size, uint32_t usage, bool host, bool cached)
{
    if (count_image && size == (42 + 288) * sizeof(uint32_t))
        image_abi = b;
    if (count_image && size >= 200 * RL_ORBIS_PAGE) {
        ++image_runs;
        if (force_gap && image_abi) {
            force_gap = false;
            uint32_t *rights = (uint32_t *)image_abi->map + 42;
            if (rights[1] != 2 || rights[128] != 0 || rights[256] != 2)
                return false;
            if (deny_target_page)
                rights[deny_target_page] = 0;
            else
                rights[128] = 2;
            if (!image_abi->coherent) {
                rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE,
                                                   .memory = image_abi->memory, .size = UINT64_MAX };
                if (v->vkFlushMappedMemoryRanges(v->device, 1, &range) != RLVK_SUCCESS)
                    return false;
            }
        }
        image_abi = NULL;
    }
    if (fail_rsq_allocation && size == 125856) {
        fail_rsq_allocation = false;
        return false;
    }
    return __real_rl_vkdev_buf_make(v, b, size, usage, host, cached);
}
#endif

#if defined(__linux__)
static _Thread_local unsigned typed_base_calls;
static _Thread_local void (RLVK_CALL *typed_base)(rlvk_handle, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);

static void RLVK_CALL count_typed_base(rlvk_handle cmd, uint32_t x, uint32_t y, uint32_t z,
                                       uint32_t nx, uint32_t ny, uint32_t nz)
{
    ++typed_base_calls;
    typed_base(cmd, x, y, z, nx, ny, nz);
}

static rlvk_proc RLVK_CALL typed_proc(rlvk_handle instance, const char *name)
{
    rlvk_proc fn = __real_rl_vkdev()->gipa(instance, name);
    if (fn && !strcmp(name, "vkCmdDispatchBase")) {
        typed_base = (void (RLVK_CALL *)(rlvk_handle, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t))fn;
        return (rlvk_proc)count_typed_base;
    }
    return fn;
}
#endif

TEST(orbis_compute_typed_grid_matches_ordered)
{
#include "compute_typed_grid_catalog.inc"
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
#if defined(__linux__)
    static rlvk_dev device;
    device = *rl_vkdev();
    device.gipa = typed_proc;
    device.vkCmdDispatch = count_image_grid;
    device.checked_QueueSubmit = count_submit;
    compute_device = &device;
#endif
    enum { RECORDS = 33 * 64, WORDS = 5, SIZE = (RECORDS + 1) * WORDS + 2 };
    const uint64_t mapping = UINT64_C(0x400000000), base = mapping + 256;
    uint32_t data[SIZE], ordered[SIZE];
    char first[16384], error[16384];
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(mapping, 3 * RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    memcpy(mem + 512, code0, sizeof code0);
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    enum { NORMAL, SHORT_WINDOW, STALE_COUNT };
    static const struct { unsigned records, y, z, groups, mode; } cases[] = {
        { RECORDS, 1, 1, 33, NORMAL },
        { RECORDS - 61, 1, 1, 33, NORMAL },
        { 128, 1, 1, 2, NORMAL },
        { 127, 1, 1, 2, NORMAL },
        { 129, 1, 1, 3, NORMAL },
        { 1, 1, 1, 1, NORMAL },
        { RECORDS + 1, 1, 1, 33, NORMAL },
        { 0, 1, 1, 0, NORMAL },
        { 128, 2, 1, 0, NORMAL },
        { 128, 1, 2, 0, NORMAL },
        { 1024, 1, 1, 0, SHORT_WINDOW },
        { 130, 1, 1, 0, STALE_COUNT },
    };
    for (unsigned pass = 0; pass < 2 * (sizeof cases / sizeof *cases); ++pass) {
        unsigned row = pass / 2, records = cases[row].records;
        bool marked = pass % 2, fault = cases[row].mode == SHORT_WINDOW;
        const rl_orbis_pm4_dispatch d = {
            .header = 0xc0031500, .x = 33, .y = cases[row].y, .z = cases[row].z, .initiator = 0x41,
        };
        const uint32_t commands[] = {
            SH(0x207, 3), 64, 1, 1, SH(0x20c, 2), 8, 0,
            SH(0x212, 2), 0x402c0041, 0x90, SH(0x228, 1), 0,
            SH(0x240, 8), (uint32_t)base, (uint32_t)(base >> 32) | (WORDS * 4u << 16),
            records, 0x4bfac, 0, 0, 0, 0,
        };
        memcpy(mem + 64, commands, sizeof commands);
        memset(data, 0xa5, sizeof data);
        CHECK(rl_orbis_write(base - 4, data, sizeof data));
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(p);
        p->read = rd;
        CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
        const rl_orbis_compute *selected = rl_orbis_compute_select(kernels, 1, p, &d, NULL);
        CHECK(selected == kernels && selected->typed_grid);
        rl_orbis_compute k = *selected;
        if (!marked)
            k.typed_grid = false;
        const char *reason = rl_orbis_compute_bind(&k, p, &d);
        if (!records) {
            CHECK(reason && !strcmp(reason, "compute typed buffer zero NUM_RECORDS"));
            CHECK(rl_orbis_read(base - 4, data, sizeof data));
            for (unsigned i = 0; i < SIZE; ++i)
                CHECK_EQ(data[i], 0xa5a5a5a5);
            rl_orbis_pm4_free(p);
            continue;
        }
        CHECK(!reason);
        if (marked && cases[row].mode == STALE_COUNT)
            k.typed_records = 1;
        if (fault)
            k.bytes = RL_ORBIS_PAGE - 256;
        uint64_t locked_base;
        size_t locked_bytes;
        CHECK(!rl_orbis_compute_view_lock(k.base, &locked_base, &locked_bytes));
        p->read = read_formatted_store;
        p->publish = rl_orbis_compute_publish;
#if defined(__linux__)
        typed_base_calls = 0;
        image_grids = image_groups = compute_submits = 0;
        p->publish = publish_grid;
        image_publications = 0;
#endif
        bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
        rl_orbis_compute_view_unlock();
        CHECK_EQ(ok, !fault);
#if defined(__linux__)
        unsigned groups = marked ? cases[row].groups : 0;
        bool parallel = groups != 0;
        CHECK_EQ(image_grids, parallel);
        if (parallel)
            CHECK_EQ(image_grid_x, groups);
        CHECK_EQ(image_groups, groups);
        CHECK_EQ(typed_base_calls, parallel ? 0 : d.x * d.y * d.z);
        CHECK_EQ(compute_submits, 1);
        CHECK_EQ(image_publications, !fault);
#endif
        CHECK(rl_orbis_read(base - 4, data, sizeof data));
        CHECK_EQ(data[0], 0xa5a5a5a5);
        CHECK_EQ(data[SIZE - 1], 0xa5a5a5a5);
        for (unsigned i = 0; i <= RECORDS; ++i) {
            const uint32_t expected[] = { i % 64, 1, 2, i, 0xa5a5a5a5 };
            for (unsigned c = 0; c < WORDS; ++c)
                CHECK_EQ(data[1 + i * WORDS + c], ok && i < records && i < RECORDS ? expected[c] : 0xa5a5a5a5);
        }
        if (!marked)
            memcpy(ordered, data, sizeof data);
        else
            CHECK_EQ(memcmp(ordered, data, sizeof data), 0);
        if (fault) {
            CHECK(strstr(p->error, "compute live view miss"));
            CHECK(strstr(p->detail, "first compute live view miss"));
            if (!marked) {
                memcpy(first, p->detail, sizeof first);
                memcpy(error, p->error, sizeof error);
            } else {
                CHECK_EQ(strcmp(first, p->detail), 0);
                CHECK_EQ(strcmp(error, p->error), 0);
            }
        }
        if (pass == 1) {
            rl_orbis_pm4_dispatch overflow = d;
            overflow.x = UINT32_MAX / 64 + 1;
            k = *selected;
            CHECK(!rl_orbis_compute_bind(&k, p, &overflow));
            CHECK(!k.typed_grid);
        }
        rl_orbis_pm4_free(p);
    }
#if defined(__linux__)
    compute_device = NULL;
#endif
}

TEST(orbis_compute_guarded_image_rsq_store)
{
#include "compute_image_rsq_catalog.inc"
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
#if defined(__linux__)
    static rlvk_dev device;
    device = *rl_vkdev();
    device.vkCmdDispatch = count_image_grid;
    device.checked_QueueSubmit = count_submit;
    compute_device = &device;
#endif
    enum { PAGE = RL_ORBIS_PAGE, W = 16, SLICE = 4096 };
    const uint64_t table = UINT64_C(0x400000000), surface = table + 128 * PAGE;
    uint64_t volume = table + 248 * PAGE;
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(table, 288 * PAGE, rw), 0);
    CHECK(rl_orbis_write(table + 256, code0, sizeof code0));
    const uint32_t commands[] = {
        SH(0x207, 3), 8, 8, 1, SH(0x20c, 2), (uint32_t)((table + 256) >> 8), 0,
        SH(0x212, 2), 0xc0000, 0xb88, SH(0x228, 1), 0,
        SH(0x240, 4), 0, 0, (uint32_t)table, (uint32_t)(table >> 32),
    };
    memcpy(mem + 64, commands, sizeof commands);
    uint32_t input_desc[] = {
        (uint32_t)(surface >> 8), (uint32_t)(surface >> 40) | (77u << 20) | (2u << 30),
        0x00014001u, 0x90100facu, 0, 0x00700000u, 0, 0,
    };
    uint32_t output_desc[] = {
        (uint32_t)(volume >> 8), (uint32_t)(volume >> 40) | (71u << 20) | (3u << 30),
        3u | (15u << 14), 0xa0500facu, 255, 0x00700000u, 0, 0,
    };
    CHECK(rl_orbis_write(table + 64, input_desc, sizeof input_desc));
    static uint8_t before[32 * PAGE], after[32 * PAGE], expected[32 * PAGE];
    memset(before, 0x57, sizeof before);
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = { .header = 0xc0031500, .x = 2, .y = 2, .z = 9, .initiator = 0x41 };
    rl_orbis_pm4 *queues[2];
    for (unsigned i = 0; i < 2; ++i) {
        queues[i] = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        CHECK(queues[i]);
        queues[i]->read = rd;
        CHECK(rl_orbis_pm4_run(queues[i], 256, sizeof commands / 4));
        queues[i]->read = rl_orbis_agc_read;
        queues[i]->publish = rl_orbis_compute_publish;
    }
    for (unsigned pass = 0; pass < 4; ++pass) {
        const unsigned offsets[] = { 248, 232, 240, 256 };
        volume = table + offsets[pass] * PAGE;
        output_desc[0] = (uint32_t)(volume >> 8);
        CHECK(rl_orbis_write(table + 32, output_desc, sizeof output_desc));
        uint64_t src = pass == 2 ? surface + PAGE : surface;
        uint64_t hint = pass == 2 ? table + 40 * PAGE + 64 : src;
        CHECK(rl_orbis_write(table + 96, &hint, sizeof hint));
        input_desc[0] = (uint32_t)(src >> 8);
        CHECK(rl_orbis_write(table + 64, input_desc, sizeof input_desc));
        const uint32_t input[] = { pass ? 0x40800000 : 0x3f801002, 0x40000000 };
        CHECK(rl_orbis_write(src, input, sizeof input));
        CHECK(rl_orbis_write(volume, before, sizeof before));
        memcpy(expected, before, sizeof before);
        const uint16_t texel[] = { pass ? 0x3800 : 0x3bff, 0x4000, 0x7c01, 0xfe1a };
        for (unsigned z = 0; z < d.z; ++z)
            for (unsigned y = 0; y < W; ++y)
                for (unsigned x = 0; x < W; ++x) {
                    unsigned at = 0;
                    for (unsigned bit = 0; bit < 3; ++bit) {
                        at |= ((x >> bit) & 1) << (3 + 3 * bit);
                        at |= ((z >> bit) & 1) << (4 + 3 * bit);
                        at |= ((y >> bit) & 1) << (5 + 3 * bit);
                    }
                    CHECK(at < SLICE);
                    unsigned tile = ((z / 8) * (W / 8) + y / 8) * (W / 8) + x / 8;
                    memcpy(expected + tile * SLICE + at, texel, sizeof texel);
                }
        rl_orbis_pm4 *p = queues[pass % 2];
        const rl_orbis_compute *selected = rl_orbis_compute_select(kernels, 1, p, &d, NULL);
        CHECK(selected == kernels);
        rl_orbis_compute k = *selected;
        CHECK_EQ(k.table_abi, 1);
        for (unsigned unsupported = 0; unsupported <= 3; unsupported += 3) {
            k.table_abi = unsupported;
            const char *stop = rl_orbis_compute_state(p, &d, &k);
            CHECK(stop && strstr(stop, "V_RSQ_F32 table ABI mismatch"));
        }
        k.table_abi = 1;
        CHECK(!rl_orbis_compute_bind(&k, p, &d));
        CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
        p->read = rl_orbis_compute_view_read_locked;
#if defined(__linux__)
        if (!pass) {
            fail_rsq_allocation = true;
            bool refused = !rl_orbis_compute_dispatch(&k, p, &packet, &d);
            rl_orbis_compute_view_unlock();
            CHECK(refused && !fail_rsq_allocation);
            CHECK(strstr(p->error, "V_RSQ_F32 table is unavailable"));
            CHECK(rl_orbis_read(volume, after, sizeof after));
            CHECK_EQ(memcmp(after, before, sizeof after), 0);
            p->error[0] = 0;
            CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
        }
        image_read_bytes = image_runs = 0;
        image_grids = image_groups = compute_submits = 0;
        count_image = true;
        force_gap = pass == 3;
#endif
        bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
        rl_orbis_compute_view_unlock();
#if defined(__linux__)
        count_image = false;
        CHECK(!force_gap);
        CHECK_EQ(image_grids, 1);
        CHECK_EQ(image_groups, d.x * d.y * d.z);
        CHECK_EQ(compute_submits, pass == 3 ? 2 : 1);
        CHECK_EQ(image_runs, pass == 3 ? 2 : pass ? 0 : 1);
        CHECK_EQ(image_read_bytes, (pass == 3 ? 288 : pass == 2 ? 36 : 35) * PAGE);
#endif
        if (!ok)
            fprintf(stderr, "combined image RSQ dispatch: %s\n", p->error);
        CHECK(ok);
        CHECK(rl_orbis_read(volume, after, sizeof after));
        CHECK_EQ(memcmp(after, expected, sizeof after), 0);
        uint32_t still[8];
        CHECK(rl_orbis_read(table + 32, still, sizeof still));
        CHECK_EQ(memcmp(still, output_desc, sizeof still), 0);
        CHECK(rl_orbis_read(table + 64, still, sizeof still));
        CHECK_EQ(memcmp(still, input_desc, sizeof still), 0);
        CHECK(rl_orbis_read(src, still, sizeof input));
        CHECK_EQ(memcmp(still, input, sizeof input), 0);
        p->read = rl_orbis_agc_read;
    }
    rl_orbis_pm4 *p = queues[0];
    rl_orbis_compute k = kernels[0];
    CHECK(!rl_orbis_compute_bind(&k, p, &d));
    CHECK(rl_orbis_write(volume, before, sizeof before));
#if defined(__linux__)
    const rl_orbis_pm4_dispatch rows = { .header = 0xc0031500, .x = 1, .y = 3, .z = 1, .initiator = 0x41 };
    output_desc[2] = 7u | (31u << 14);
    output_desc[4] = 63;
    CHECK(rl_orbis_write(table + 32, output_desc, sizeof output_desc));
    p->publish = publish_grid;
    for (unsigned pass = 0; pass < 5; ++pass) {
        rl_orbis_compute_reset();
        CHECK(rl_orbis_write(volume, before, sizeof before));
        rl_orbis_compute row = kernels[0];
        CHECK(!rl_orbis_compute_bind(&row, p, &rows));
        CHECK(!rl_orbis_compute_view_lock(row.base, &row.base, &row.bytes));
        p->read = pass ? rl_orbis_compute_view_read_locked : read_formatted_store;
        image_grids = image_groups = image_publications = compute_submits = 0;
        count_image = true;
        force_gap = pass >= 2;
        deny_target_page = force_gap ? 256 + pass - 2 : 0;
        bool ok = rl_orbis_compute_dispatch(&row, p, &packet, &rows);
        rl_orbis_compute_view_unlock();
        count_image = false;
        p->read = rl_orbis_agc_read;
        CHECK(ok && !force_gap);
        CHECK_EQ(image_grids, pass != 0);
        CHECK_EQ(compute_submits, pass >= 2 ? 2 : 1);
        CHECK_EQ(image_publications, 1);
        CHECK(rl_orbis_read(volume, after, sizeof after));
        if (!pass) {
            for (unsigned y = 0; y < rows.y; ++y)
                CHECK(memcmp(after + y * PAGE, before + y * PAGE, PAGE));
            memcpy(expected, after, sizeof after);
        } else {
            CHECK_EQ(memcmp(after, expected, sizeof after), 0);
        }
    }
    deny_target_page = 0;
    p->publish = rl_orbis_compute_publish;
    CHECK(rl_orbis_write(volume, before, sizeof before));
#endif
    const uint64_t gap = table + 12 * PAGE;
    CHECK_EQ(rl_orbis_protect(gap, PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
    p->read = rl_orbis_compute_view_read_locked;
    bool refused = !rl_orbis_compute_dispatch(&k, p, &packet, &d);
    rl_orbis_compute_view_unlock();
    CHECK(refused && strstr(p->error, "one writable image block"));
    CHECK_EQ(rl_orbis_protect(gap, PAGE, rw), 0);
    p->error[0] = 0;
    CHECK(rl_orbis_write(table + 256, &(uint32_t){0}, 4));
    CHECK(!rl_orbis_compute_view_lock(k.view_anchor, &k.base, &k.bytes));
    refused = !rl_orbis_compute_dispatch(&k, p, &packet, &d);
    rl_orbis_compute_view_unlock();
    CHECK(refused);
    CHECK(rl_orbis_write(table + 256, code0, sizeof code0));
    CHECK_EQ(rl_vkdev_result(RLVK_ERROR_DEVICE_LOST), RLVK_ERROR_DEVICE_LOST);
    CHECK(!rl_orbis_compute_view_lock(k.view_anchor, &k.base, &k.bytes));
    refused = !rl_orbis_compute_dispatch(&k, p, &packet, &d);
    rl_orbis_compute_view_unlock();
    CHECK(refused);
    CHECK(rl_orbis_read(volume, after, sizeof after));
    CHECK_EQ(memcmp(after, before, sizeof after), 0);
    for (unsigned i = 0; i < 2; ++i)
        rl_orbis_pm4_free(queues[i]);
#if defined(__linux__)
    compute_device = NULL;
#endif
}

static bool read_xyz_grid(uint64_t addr, void *dst, size_t n)
{
    if (addr < sizeof mem)
        return rd(addr, dst, n);
    return rl_orbis_compute_view_read_locked(addr, dst, n);
}

/** @brief Wave64, 8x8x1 with TGID XYZ and local X/Y enabled. Local Z is
 * always zero and the launch does not preload that VGPR. */
TEST(orbis_compute_guarded_xyz_grid_writes_every_enabled_id)
{
#include "compute_xyz_grid_catalog.inc"
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { GROUP_SLOTS = 8 * 8 * 33, N = GROUP_SLOTS * 64 };
    static uint32_t data[N];
    const uint64_t base = UINT64_C(0x400000000);
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(base, sizeof data, rw), 0);
    memcpy(mem + 512, code0, sizeof code0);
    const uint32_t commands[] = {
        SH(0x207, 3), 8, 8, 1, SH(0x20c, 2), 8, 0,
        SH(0x212, 2), 0x402c0286, 0xb88, SH(0x228, 1), 0,
        SH(0x240, 4), (uint32_t)base, (uint32_t)(base >> 32), 0, 0,
    };
    memcpy(mem + 64, commands, sizeof commands);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    p->read = rd;
    CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
    p->read = read_xyz_grid;
    p->publish = rl_orbis_compute_publish;
    for (unsigned ny = 3; ny <= 5; ny += 2) {
        const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
        const rl_orbis_pm4_dispatch d = {
            .header = 0xc0031500, .x = 5, .y = ny, .z = 33, .initiator = 0x41,
        };
        const char *legacy = rl_orbis_compute_state(p, &d, NULL);
        CHECK(legacy && strstr(legacy, "Y=Z=1"));
        const rl_orbis_compute *selected = rl_orbis_compute_select(kernels, 1, p, &d, NULL);
        CHECK(selected == kernels);
        rl_orbis_compute k = *selected;
        CHECK(!rl_orbis_compute_bind(&k, p, &d));
        memset(data, 0xa5, sizeof data);
        CHECK(rl_orbis_write(base, data, sizeof data));
        CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
        bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
        rl_orbis_compute_view_unlock();
        if (!ok)
            fprintf(stderr, "XYZ grid dispatch: %s\n", p->error);
        CHECK(ok);
        CHECK(rl_orbis_read(base, data, sizeof data));
        for (unsigned i = 0; i < N; ++i) {
            unsigned gx = (i >> 6) & 7u, gy = (i >> 9) & 7u;
            CHECK_EQ(data[i], gx < 5 && gy < ny ? i : 0xa5a5a5a5);
        }
    }
    rl_orbis_pm4_free(p);
}

static unsigned multiwave_publications;

static const char *publish_multiwave(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n, bool locked)
{
    ++multiwave_publications;
    return rl_orbis_compute_publish(addr, before, after, n, locked);
}

static bool read_multiwave(uint64_t addr, void *dst, size_t n)
{
    return addr < sizeof mem ? rd(addr, dst, n) : rl_orbis_compute_view_read_locked(addr, dst, n);
}

static void multiwave_dispatch(bool wide, bool fault)
{
#include "compute_multiwave_catalog.inc"
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { MW_GROUPS = 32, THREADS = 128, WORDS = 5 * RL_ORBIS_PAGE / 4 };
    static uint32_t expected[WORDS], actual[WORDS];
    const uint64_t base = UINT64_C(0x400000000);
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(base, sizeof actual, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    memcpy(mem + 512, code0, sizeof code0);
    const uint32_t commands[] = {
        SH(0x207, 3), 128, 1, 1, SH(0x20c, 2), 8, 0, SH(0x212, 2), 0x402c0082, 0x88, SH(0x228, 1), 0,
        SH(0x240, 4), (uint32_t)base, (uint32_t)(base >> 32), 0, 0,
    };
    memcpy(mem + 64, commands, sizeof commands);
    const unsigned width = wide ? 64 : 32;
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = { .header = 0xc0031500, .x = MW_GROUPS, .y = 1, .z = 1,
                                      .initiator = wide ? 0x41 : 0x8041 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    p->read = read_multiwave;
    p->publish = publish_multiwave;
    CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
    const rl_orbis_compute *selected = rl_orbis_compute_select(kernels, 2, p, &d, NULL);
    CHECK(selected && selected->wave64 == wide);
    rl_orbis_compute k = *selected;
    CHECK(!rl_orbis_compute_state(p, &d, &k));
    CHECK(!rl_orbis_compute_bind(&k, p, &d));
    memset(expected, 0xa5, sizeof expected);
    expected[0] = 0;
    expected[4] = (uint32_t)base + 64;
    expected[5] = (uint32_t)(base >> 32);
    expected[6] = 16;
    expected[7] = 0x31014fac;
    expected[16] = (uint32_t)base + 128;
    expected[17] = (uint32_t)(base >> 32);
    expected[18] = 12;
    expected[19] = 0x31014fac;
    expected[32] = 64;
    expected[33] = 8;
    expected[34] = fault ? sizeof expected - 1088 : 192;
    CHECK(rl_orbis_write(base, expected, sizeof expected));
    CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
    multiwave_publications = 0;
    const bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
    rl_orbis_compute_view_unlock();
    fprintf(stderr, "multiwave width=%u fault=%u publish=%u: %s\n", width, fault, multiwave_publications, p->error);
    CHECK_EQ(ok, !fault);
    CHECK_EQ(multiwave_publications, !fault);
    if (fault) {
        CHECK(strstr(p->error, "live view miss"));
    } else {
        for (unsigned i = 0; i < MW_GROUPS * THREADS; ++i) {
            unsigned local = i % THREADS, first = local / width * width;
            uint32_t *out = &expected[64 + 4 * i];
            out[0] = i;
            out[1] = first;
            out[2] = first == 0 ? 1 : 2;
            out[3] = local - first;
            expected[0] += out[2];
        }
    }
    CHECK(rl_orbis_read(base, actual, sizeof actual));
    for (unsigned i = 0; i < WORDS; ++i)
        CHECK_EQ(actual[i], expected[i]);
    rl_orbis_pm4_free(p);
}

TEST(orbis_compute_multiwave_32_branch_shared_atomic)
{
    multiwave_dispatch(false, false);
}

TEST(orbis_compute_multiwave_32_fault_no_publish)
{
    multiwave_dispatch(false, true);
}

TEST(orbis_compute_multiwave_64_branch_shared_atomic)
{
    multiwave_dispatch(true, false);
}

TEST(orbis_compute_multiwave_64_fault_no_publish)
{
    multiwave_dispatch(true, true);
}

extern const uint8_t rl_orbis_cos_table[];
extern size_t ZSTD_decompress(void *, size_t, const void *, size_t);
#if defined(__APPLE__)
__asm__(".section __DATA,__const\n.balign 16\n_rl_orbis_cos_table:\n"
        ".incbin \"../guests/orbis/stage/data/cos-table.zst\"\n.text\n");
#elif defined(_WIN32)
__asm__(".section .rdata,\"dr\"\n.balign 16\nrl_orbis_cos_table:\n"
        ".incbin \"../guests/orbis/stage/data/cos-table.zst\"\n.text\n");
#else
__asm__(".pushsection .rodata\n.balign 16\nrl_orbis_cos_table:\n"
        ".incbin \"../guests/orbis/stage/data/cos-table.zst\"\n.popsection\n");
#endif

static unsigned cos_decodes;

static size_t count_cos_decode(void *dst, size_t cap, const void *src, size_t size)
{
    ++cos_decodes;
    return ZSTD_decompress(dst, cap, src, size);
}

static size_t corrupt_cos_decode(void *dst, size_t cap, const void *src, size_t size)
{
    size_t n = count_cos_decode(dst, cap, src, size);
    if (n == cap)
        ((uint8_t *)dst)[0] ^= 1;
    return n;
}

static void orbis_cos_dispatch(bool corrupt)
{
#include "compute_cos_catalog.inc"
    static const uint32_t cases[64][2] = {
#include "compute_cos_words.inc"
    };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(cos_decodes, 0);
    const uint64_t address = UINT64_C(0x400000000);
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(address, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    memcpy(mem + 512, code0, sizeof code0);
    const uint32_t commands[] = {
        SH(0x207, 3), 64, 1, 1, SH(0x20c, 2), 8, 0,
        SH(0x212, 2), 0x400c0286, 0x84, SH(0x228, 1), 0,
        SH(0x240, 2), (uint32_t)address, (uint32_t)(address >> 32),
    };
    memcpy(mem + 64, commands, sizeof commands);
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = { .header = 0xc0031500, .x = 1, .y = 1, .z = 1, .initiator = 0x41 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    p->read = rd;
    CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
    const char *reason = NULL;
    const rl_orbis_compute *selected = rl_orbis_compute_select(kernels, 1, p, &d, &reason);
    if (!selected && reason)
        fprintf(stderr, "COS selection: %s\n", reason);
    CHECK(selected == kernels);
    rl_orbis_compute k = *selected;
    CHECK_EQ(k.table_abi, 2);
    const uint8_t *table = k.cos_table_zstd;
    k.cos_table_zstd = NULL;
    CHECK(!strcmp(rl_orbis_compute_state(p, &d, &k), "V_COS_F32 table ABI mismatch"));
    k.cos_table_zstd = table;
    k.cos_table_decode = corrupt ? corrupt_cos_decode : count_cos_decode;
    CHECK(!rl_orbis_compute_bind(&k, p, &d));
    p->read = read_xyz_grid;
    p->publish = rl_orbis_compute_publish;
    for (unsigned pass = 0; pass < 2; ++pass) {
        p->error[0] = 0;
        if (pass)
            k.cos_table_decode = count_cos_decode;
        uint32_t data[65];
        for (unsigned i = 0; i < 64; ++i)
            data[i] = cases[(i + pass) % 64][0];
        data[64] = 0x12345678u;
        CHECK(rl_orbis_write(address, data, sizeof data));
        CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
        bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
        rl_orbis_compute_view_unlock();
        if (corrupt) {
            CHECK(!ok);
            CHECK(strstr(p->error, "V_COS_F32 table decode or checksum failed"));
        } else {
            if (!ok)
                fprintf(stderr, "COS dispatch: %s\n", p->error);
            CHECK(ok);
        }
        CHECK(rl_orbis_read(address, data, sizeof data));
        for (unsigned i = 0; i < 64; ++i)
            CHECK_EQ(data[i], cases[(i + pass) % 64][corrupt ? 0 : 1]);
        CHECK_EQ(data[64], 0x12345678u);
        CHECK_EQ(cos_decodes, 1);
    }
    rl_orbis_pm4_free(p);
}

TEST(orbis_compute_cos_exact_and_lazy_table)
{
    orbis_cos_dispatch(false);
}

TEST(orbis_compute_cos_rejects_corrupt_table)
{
    orbis_cos_dispatch(true);
}

static void orbis_cos_rsq_multiwave(bool fault)
{
#include "compute_cos_rsq_catalog.inc"
    static const uint32_t cases[64][2] = {
#include "compute_cos_words.inc"
    };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { THREADS = 128, WORDS = RL_ORBIS_PAGE / 4 };
    uint32_t before[WORDS], after[WORDS];
    const uint64_t base = UINT64_C(0x400000000);
    const unsigned count = fault ? 96 : THREADS;
    const unsigned start = fault ? WORDS - count * 2 : 8;
    const uint64_t addr = base + 4u * start;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(base, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    memcpy(mem + 512, code0, sizeof code0);
    const uint32_t commands[] = {
        SH(0x207, 3), 128, 1, 1, SH(0x20c, 2), 8, 0,
        SH(0x212, 2), 0x400c0286, 0x88, SH(0x228, 1), 0,
        SH(0x240, 4), (uint32_t)addr, (uint32_t)(addr >> 32), 0, 0,
    };
    memcpy(mem + 64, commands, sizeof commands);
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = { .header = 0xc0031500, .x = 1, .y = 1, .z = 1, .initiator = 0x41 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    p->read = read_multiwave;
    p->publish = publish_multiwave;
    CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
    const rl_orbis_compute *selected = rl_orbis_compute_select(kernels, 1, p, &d, NULL);
    CHECK(selected == kernels);
    rl_orbis_compute k = *selected;
    CHECK_EQ(k.table_abi, 2);
    CHECK_EQ(k.threads[0], THREADS);
    CHECK(!rl_orbis_compute_bind(&k, p, &d));
    memset(before, 0xa5, sizeof before);
    for (unsigned i = 0; i < count; ++i)
        before[start + 2 * i] = cases[(i + (i >= 64 ? 13u : 0u)) % 64][0];
    CHECK(rl_orbis_write(base, before, sizeof before));
    CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
    multiwave_publications = 0;
    const bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
    rl_orbis_compute_view_unlock();
    fprintf(stderr, "COS/RSQ wave64x2 fault=%u publish=%u: %s\n", fault, multiwave_publications, p->error);
    CHECK_EQ(ok, !fault);
    CHECK_EQ(multiwave_publications, !fault);
    if (fault) {
        CHECK(strstr(p->error, "live view miss"));
    } else {
        for (unsigned i = 0; i < count; ++i) {
            before[start + 2 * i] = cases[(i + (i >= 64 ? 13u : 0u)) % 64][1];
            before[start + 2 * i + 1] = 0x3f000000u;
        }
    }
    CHECK(rl_orbis_read(base, after, sizeof after));
    CHECK_EQ(memcmp(before, after, sizeof after), 0);
    rl_orbis_pm4_free(p);
}

TEST(orbis_compute_cos_rsq_two_wave_exact)
{
    orbis_cos_rsq_multiwave(false);
}

TEST(orbis_compute_cos_rsq_two_wave_fault_no_publish)
{
    orbis_cos_rsq_multiwave(true);
}

TEST(orbis_compute_dispatch_uses_the_checked_window_without_rebinding)
{
    static const uint32_t spv_header[] = { 0x07230203, 0x10000, 0, 1, 0 };
    const uint32_t commands[] = {
        SH(0x207, 3), 1, 1, 1, SH(0x20c, 2), 8, 0,
        SH(0x212, 2), 0x8f0000, 0x88, SH(0x240, 4), 16, 0, 16, 0x31014fac,
    };
    rl_orbis_compute kernel = {
        .code = code, .code_bytes = sizeof code, .spv = spv_header, .spv_bytes = sizeof spv_header,
        .rsrc2 = 0x88, .threads = { 1, 1, 1 }, .rsrc1_mode = 0x8f0000,
        .raw_buffer = true, .bytes = 8, .pointer_pair = 1, .group_stride = 8, .wave64 = true,
    };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    memcpy(mem + 64, commands, sizeof commands);
    memcpy(mem + 512, code, sizeof code);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = refuse_window_read;
    CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = { .header = 0xc0031500u, .x = 2, .y = 1, .z = 1, .initiator = 0x41 };
    CHECK(rl_orbis_compute_bind(&kernel, p, &d) == NULL);
    CHECK_EQ(kernel.bytes, 16);
    window_reads = 0;
    CHECK(!rl_orbis_compute_dispatch(&kernel, p, &packet, &d));
    CHECK_EQ(window_reads, 1);
    CHECK(!p->error[0]);
    rl_orbis_pm4_free(p);
}

static bool edit_snapshot(uint64_t a, void *dst, size_t n)
{
    if (!read_retry(a, dst, n))
        return false;
    if (a < sizeof mem)
        return true;
    const uint32_t cpu = 0x12345678;
    return rl_orbis_write(a + 12, &cpu, sizeof cpu) && rl_orbis_write(a + 1, &cpu, 1);
}

TEST(orbis_compute_live_view_merges_snapshot_bytes)
{
    rl_shadow_enable(false);
    static const uint32_t shader[] = {
        0xf4000203, 0xfa000008, 0xbf8c0000, 0x7e020208, 0xe0700000, 0x80000100, 0xbbfd0000,
        0xdc308000, 0x02040000, 0xbf8c0000, 0xdc708004, 0x00040200, 0xbbfd0000, 0xbf810000,
    };
    static const uint32_t spv[] = {
#include "compute_guarded_spv.inc"
    };
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    const uint64_t page = RL_ORBIS_PAGE, io = UINT64_C(0x400000000), left = io + page;
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(io, page, 3), 0);
    CHECK(rl_orbis_write(io, &left, sizeof left));
    CHECK_EQ(rl_orbis_flex_map(io, page * 2, rw, true, true, NULL), 0);
    const uint64_t input = left + page;
    const uint32_t commands[] = {
        SH(0x207, 3), 1, 1, 1, SH(0x20c, 2), 8, 0, SH(0x212, 2), 0xc0000, 0x90,
        SH(0x240, 8), (uint32_t)left, (uint32_t)(left >> 32), 4, 0x31014fac,
        (uint32_t)left, (uint32_t)(left >> 32), (uint32_t)input, (uint32_t)(input >> 32),
    };
    memcpy(mem + 64, commands, sizeof commands);
    memcpy(mem + 512, shader, sizeof shader);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = edit_snapshot;
    p->write = write_retry;
    p->publish = rl_orbis_compute_publish;
    CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = { .header = 0xc0031500u, .x = 1, .y = 1, .z = 1, .initiator = 0x41 };
    rl_orbis_compute k = {
        .code = shader, .code_bytes = sizeof shader, .spv = spv, .spv_bytes = sizeof spv,
        .rsrc2 = 0x90, .threads = { 1, 1, 1 }, .rsrc1_mode = 0xc0000,
        .raw_buffer = true, .wave64 = true, .view_abi = 2, .pointer_pair = 1,
    };
    CHECK(!rl_orbis_compute_bind(&k, p, &d));
    const uint32_t initial[] = { 0, 37, 37, 0 };
    CHECK(rl_orbis_write(left, initial, sizeof initial));
    CHECK(rl_orbis_write(input, initial, sizeof initial));
    CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
    retry_read_count = retry_writes = 0;
    retry_bytes_read = retry_bytes_written = 0;
    bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
    rl_orbis_compute_view_unlock();
    CHECK(ok);
    uint32_t got[4];
    CHECK(rl_orbis_read(left, got, sizeof got));
    CHECK_EQ(got[0], 0x7825);
    CHECK_EQ(got[1], 37);
    CHECK_EQ(got[3], 0x12345678);
    CHECK(rl_orbis_read(input, got, sizeof got));
    CHECK_EQ(got[2], 37);
    CHECK_EQ(got[3], 0x12345678);
    CHECK_EQ(retry_read_count, 2);
    CHECK_EQ(retry_bytes_written, 0);
    CHECK(rl_shadow_get().reads[SH_COMPUTE]);
    CHECK(rl_shadow_get().writes[SH_COMPUTE]);
    rl_orbis_pm4_free(p);
}

#include "compute_two_ranges.inc"

static void compute_two_ranges(unsigned mode)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    const uint64_t page = RL_ORBIS_PAGE, io = UINT64_C(0x400000000), base = io + page, end = base + 3 * page;
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(io, page, 3), 0);
    CHECK(rl_orbis_write(io, &base, sizeof base));
    CHECK_EQ(rl_orbis_flex_map(io, 3 * page, rw, true, true, NULL), 0);
    uint64_t first = base + 32, second = base + page + 32;
    const char *bind_error = NULL, *run_error = NULL;
    switch (mode) {
    case 1: first += page; second -= page; break;
    case 2: second += page; break;
    case 3: second = first + 4; break;
    case 4:
        second++;
        bind_error = "compute second scalar read invalid, misaligned or wrapping";
        break;
    case 5:
        second = (UINT64_C(1) << 48) - 4;
        bind_error = "compute second scalar read invalid, misaligned or wrapping";
        break;
    case 6: second = base - 4; run_error = "compute second scalar read outside locked span"; break;
    case 7: second = end - 4; run_error = "compute second scalar read outside locked span"; break;
    case 8:
        CHECK_EQ(rl_orbis_flex_protect(base + page, page, RL_ORBIS_PROT_READ), 0);
        run_error = "compute second scalar read: compute live view needs GPU read permission";
        break;
    case 9:
        second = base + (UINT64_C(1) << 33);
        run_error = "dispatch exceeds host storage buffer range";
        break;
    case 10: second = first + 4; break;
    }
    const uint64_t dest = first + 32;
    const uint32_t a = 0x1234abcd, b = 0x5678ef01;
    uint32_t expected[3 * RL_ORBIS_PAGE / 4] = {0}, got[3 * RL_ORBIS_PAGE / 4];
    expected[(first - base) / 4] = a;
    if (second >= base && second < end && !(second % 4))
        expected[(second - base) / 4] = b;
    CHECK(rl_orbis_write(base, expected, sizeof expected));
    const uint32_t commands[] = {
        SH(0x207, 3), 1, 1, 1, SH(0x20c, 2), 8, 0, SH(0x212, 2), 0xc0000, 0x8c,
        SH(0x240, 6), (uint32_t)dest, dest >> 32, (uint32_t)first, first >> 32, (uint32_t)second, second >> 32,
    };
    const bool one = mode == 10;
    rl_orbis_compute k = {
        .code = one ? one_code : two_code, .code_bytes = one ? sizeof one_code : sizeof two_code,
        .spv = one ? one_spv : two_spv, .spv_bytes = one ? sizeof one_spv : sizeof two_spv,
        .rsrc2 = 0x8c, .threads = {1, 1, 1}, .rsrc1_mode = 0xc0000, .wave64 = true,
        .view_abi = 2, .pointer_pair = 3, .second_pair = one ? 0 : 5,
        .anchor_bytes = one ? 0 : 4, .second_bytes = one ? 0 : 8,
    };
    memcpy(mem + 64, commands, sizeof commands);
    memcpy(mem + 512, k.code, k.code_bytes);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){0});
    CHECK(p != NULL);
    p->read = read_retry;
    p->write = rl_orbis_compute_view_write_locked;
    p->publish = rl_orbis_compute_publish;
    CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = { .header = 0xc0031500u, .x = 1, .y = 1, .z = 1, .initiator = 0x41 };
    const char *reason = rl_orbis_compute_bind(&k, p, &d);
    if (bind_error) {
        CHECK(reason && strcmp(reason, bind_error) == 0);
    } else {
        CHECK(reason == NULL);
        CHECK_EQ(k.view_anchor, first);
        if (!one)
            CHECK_EQ(k.second_anchor, second);
        CHECK(!rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes));
        if (mode == 8)
            k.bytes = end - k.base;
        if (mode == 9)
            k.bytes = second - k.base + page;
        retry_read_count = 0;
        retry_bytes_read = 0;
        const bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
        rl_orbis_compute_view_unlock();
        if (run_error) {
            CHECK(!ok);
            CHECK(strstr(p->error, run_error) != NULL);
        } else {
            CHECK(ok);
            CHECK(!p->error[0]);
            CHECK_EQ(retry_bytes_read, mode == 2 ? 3 * page : mode == 0 || mode == 1 ? 2 * page : page);
            expected[(dest - base) / 4] = a;
            expected[(dest - base) / 4 + 1] = b;
        }
    }
    CHECK(rl_orbis_read(base, got, sizeof got));
    CHECK(memcmp(got, expected, sizeof got) == 0);
    rl_orbis_pm4_free(p);
}

#define COMPUTE_RANGE_CASE(NAME, MODE)                          \
    TEST(orbis_compute_two_ranges_##NAME)                       \
    {                                                          \
        CHECK(rl_orbis_compute_require());                     \
        if (T_NEED_VK(rl_vkdev_probe()))                        \
            compute_two_ranges(MODE);                          \
    }

COMPUTE_RANGE_CASE(above, 0)
COMPUTE_RANGE_CASE(below, 1)
COMPUTE_RANGE_CASE(two_pages_apart, 2)
COMPUTE_RANGE_CASE(same_page, 3)
COMPUTE_RANGE_CASE(misaligned, 4)
COMPUTE_RANGE_CASE(wraps, 5)
COMPUTE_RANGE_CASE(before_span, 6)
COMPUTE_RANGE_CASE(crosses_span_end, 7)
COMPUTE_RANGE_CASE(unreadable, 8)
COMPUTE_RANGE_CASE(exceeds_window, 9)
COMPUTE_RANGE_CASE(single_range_unchanged, 10)

#undef COMPUTE_RANGE_CASE

#define code0 indexed_shared_code
#define spv0 indexed_shared_spv
#define kernels indexed_shared
#include "compute_indexed_shared.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_split_code
#define spv0 indexed_split_spv
#define kernels indexed_split
#include "compute_indexed_split.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_reverse_code
#define spv0 indexed_reverse_spv
#define kernels indexed_reverse
#include "compute_indexed_reverse.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_triple_code
#define spv0 indexed_triple_spv
#define kernels indexed_triple
#include "compute_indexed_triple.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_scalar_code
#define spv0 indexed_scalar_spv
#define kernels indexed_scalar
#include "compute_indexed_scalar.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_copied_code
#define spv0 indexed_copied_spv
#define kernels indexed_copied
#include "compute_indexed_copied.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_sdwa_code
#define spv0 indexed_sdwa_spv
#define kernels indexed_sdwa
#include "compute_indexed_sdwa.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_cmpx_code
#define spv0 indexed_cmpx_spv
#define kernels indexed_cmpx
#include "compute_indexed_cmpx.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_literal_code
#define spv0 indexed_literal_spv
#define kernels indexed_literal
#include "compute_indexed_literal.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_shifted_code
#define spv0 indexed_shifted_spv
#define kernels indexed_shifted
#include "compute_indexed_shifted.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_register_code
#define spv0 indexed_register_spv
#define kernels indexed_register
#include "compute_indexed_register.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_dpp32_code
#define spv0 indexed_dpp32_spv
#define kernels indexed_dpp32
#include "compute_indexed_dpp32.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_dpp64_code
#define spv0 indexed_dpp64_spv
#define kernels indexed_dpp64
#include "compute_indexed_dpp64.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_save32_code
#define spv0 indexed_save32_spv
#define kernels indexed_save32
#include "compute_indexed_save32.inc"
#undef kernels
#undef spv0
#undef code0

#define code0 indexed_save64_code
#define spv0 indexed_save64_spv
#define kernels indexed_save64
#include "compute_indexed_save64.inc"
#undef kernels
#undef spv0
#undef code0

static void compute_indexed(rl_orbis_compute k, unsigned mode)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    const uint64_t page = RL_ORBIS_PAGE, io = UINT64_C(0x400000000), base = io + page;
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(io, page, 3), 0);
    CHECK(rl_orbis_write(io, &base, sizeof base));
    CHECK_EQ(rl_orbis_flex_map(io, 2 * page, rw, true, true, NULL), 0);
    uint32_t expected[2 * RL_ORBIS_PAGE / 4], got[2 * RL_ORBIS_PAGE / 4];
    for (size_t i = 0; i < sizeof expected / sizeof *expected; ++i)
        expected[i] = 0xcafe0000u + (uint32_t)i;
    CHECK(rl_orbis_write(base, expected, sizeof expected));
    const size_t a = page / 4 - 3, b = a + 64;
    const uint64_t first = base + 4 * a, second = base + 4 * b;
    bool shared = k.code == indexed_shared_code || k.code == indexed_literal_code;
    bool reverse = k.code == indexed_reverse_code;
    bool triple = k.code == indexed_triple_code;
    const uint64_t third = second + 256;
    uint32_t words[13] = {
        (uint32_t)first, (uint32_t)(first >> 32) | (24u << 16), shared || reverse ? 3u : 2u, 0x01014facu,
        (uint32_t)second, (uint32_t)(second >> 32) | (16u << 16), reverse ? 2u : 3u, 0x11014facu,
        (uint32_t)third, (uint32_t)(third >> 32) | (24u << 16), 3u, 0x01014facu,
    };
    bool save = k.code == indexed_save32_code || k.code == indexed_save64_code;
    bool dpp = k.code == indexed_dpp32_code || k.code == indexed_dpp64_code;
    bool dynamic = k.code == indexed_register_code || dpp;
    bool shifted = k.code == indexed_shifted_code || dynamic;
    bool scalar = k.code == indexed_scalar_code || k.code == indexed_copied_code ||
                  k.code == indexed_cmpx_code || shifted;
    if (scalar) {
        words[9] = (uint32_t)(third >> 32) | (k.code == indexed_copied_code ? 1u << 16 : 0u);
        words[10] = 8;
        words[11] = 0x31014facu;
    }
    unsigned users = shared ? 4 : triple || scalar ? 12 : 8;
    if (shifted) {
        memcpy(words + 9, words, 4 * sizeof *words);
        words[0] = (uint32_t)third;
        words[1] = (uint32_t)(third >> 32);
        words[2] = 8;
        words[3] = 0x31014facu;
        words[8] = 0;
        if (dynamic) {
            words[1] |= 8u << 16;
            words[2] = 2;
            words[8] = 8;
        }
        users = 13;
    }
    if (dpp || save) {
        words[5] = (uint32_t)(second >> 32) | (4u << 16);
        words[6] = k.threads[0];
    }
    const char *stop = NULL;
    switch (mode) {
    case 1: words[1] |= 1u << 31; stop = "compute indexed V# unsupported SWIZZLE"; break;
    case 2: words[3] |= 2u << 28; stop = "compute indexed V# unsupported OOB_SELECT or TYPE"; break;
    case 3: words[4] = words[0] + 4; stop = "compute indexed V# overlapping distinct tuples"; break;
    case 4: --users; stop = "compute indexed V# unwritten user word"; break;
    case 5: words[1] -= 8u << 16; stop = "compute indexed V# unsupported STRIDE"; break;
    case 6: words[3] &= ~0x0007f000u; stop = "compute indexed V# invalid FORMAT"; break;
    case 15: words[3] = 0x00005204u; words[7] = 0x10005204u; break;
    case 16: words[3] |= 1u << 23; stop = "compute indexed V# unsupported ADD_TID"; break;
    case 17: words[3] |= 1u << 25; stop = "compute indexed V# reserved V# control"; break;
    case 18: words[3] |= 1u << 30; stop = "compute indexed V# unsupported OOB_SELECT or TYPE"; break;
    case 19: words[3] |= 1u << 21; stop = "compute indexed V# unsupported INDEX_STRIDE"; break;
    case 8: words[10] = 4; stop = "compute indexed V# invalid scalar byte extent"; break;
    case 9: words[11] &= ~0x30000000u; stop = "compute indexed V# unsupported scalar OOB_SELECT or TYPE"; break;
    case 10: k.indexed[2].pair = 7; stop = "compute indexed V# overlapping user tuples"; break;
    case 11: words[8] = 12; break;
    case 12: words[8] = 11; break;
    case 13: words[8] = UINT32_MAX - 3; break;
    case 14: words[8] = UINT32_MAX - 7; break;
    case 7:
        CHECK_EQ(rl_orbis_flex_protect(base + page, page, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_GPU_READ), 0);
        break;
    }
    const uint32_t commands[] = {
        SH(0x207, 3), k.threads[0], 1, 1, SH(0x20c, 2), 8, 0, SH(0x212, 2), 0xc0000, k.rsrc2,
        SH(0x240, users),
    };
    const size_t n = sizeof commands / sizeof *commands;
    memcpy(mem + 64, commands, sizeof commands);
    memcpy(mem + 64 + n, words, users * sizeof *words);
    memcpy(mem + 512, k.code, k.code_bytes);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){0});
    CHECK(p != NULL);
    p->read = read_retry;
    p->write = rl_orbis_compute_view_write_locked;
    p->publish = rl_orbis_compute_publish;
    CHECK(rl_orbis_pm4_run(p, 256, n + users));
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = { .header = 0xc0031500u, .x = 1, .y = 1, .z = 1, .initiator = k.wave64 ? 0x41 : 0x8041 };
    const char *reason = rl_orbis_compute_bind(&k, p, &d);
    if (stop) {
        CHECK(reason && strcmp(reason, stop) == 0);
    } else if (mode == 15) {
        CHECK(reason == NULL);
        CHECK_EQ(k.base, first);
        CHECK_EQ(k.bytes, second + 32 - first);
    } else {
        CHECK(reason == NULL);
        CHECK_EQ(k.base, first);
        if (dynamic)
            CHECK_EQ(k.bytes, third + 16 - first);
        if (!T_NEED_VK(rl_vkdev_probe())) {
            rl_orbis_pm4_free(p);
            return;
        }
        uint64_t mapped;
        size_t mapped_bytes;
        CHECK(!rl_orbis_compute_view_lock(k.base, &mapped, &mapped_bytes));
        bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
        rl_orbis_compute_view_unlock();
        if (mode == 11 || mode == 13 || mode == 14) {
            CHECK(!ok);
            CHECK(strstr(p->error, "compute live view fault 0x4") != NULL);
        } else if (mode == 7) {
            CHECK(!ok);
            CHECK(strstr(p->error, "compute indexed V# output extent is not writable") != NULL);
        } else {
            CHECK(ok);
            CHECK(!p->error[0]);
            for (unsigned i = 0; i < (dpp || save ? k.threads[0] : 3); ++i) {
                size_t x = a + 6 * i, y = b + 4 * i;
                if (save) {
                    if (i == 0 || i == 2 || i == 34)
                        expected[b + i] = (i == 0 ? expected[a] : 0u) ^ UINT32_C(0xfffffffb) ^ 1u;
                } else if (dpp) {
                    uint32_t scalar_value = expected[b + 67];
                    uint32_t value = (i < 2 ? expected[x] : 0) ^ scalar_value;
                    bool enabled = (i % 32 != 2) && (i % 16 / 4 != 2) && (!k.wave64 || i / 16 != 1);
                    if (enabled && i % 16 == 15) {
                        if (k.wave64)
                            value = i;
                    } else if (enabled && (k.wave64 || i % 32 != 1)) {
                        value = ((i == 0 ? expected[a + 6] : 0) ^ scalar_value) + i;
                    }
                    expected[b + i] = value;
                } else if (shared) {
                    expected[x + 1] = expected[x];
                    expected[x + 2] = 2;
                    expected[x + 3] = 3;
                    expected[x + 4] = 4;
                } else if (triple) {
                    size_t z = b + 64 + 6 * i;
                    expected[z + 1] = expected[y] ^ (i < 2 ? expected[x + 1] : 0);
                    memcpy(&expected[z + 2], &expected[y + 1], 3 * sizeof *expected);
                } else if (scalar) {
                    expected[y + 1] = (i < 2 ? expected[x] : 0) ^ expected[b + (dynamic ? 67 : 65)];
                } else if (reverse) {
                    expected[x] = i < 2 ? expected[y + 2] : 0;
                } else {
                    expected[y + 1] = i < 2 ? expected[x] : 0;
                }
            }
        }
    }
    CHECK(rl_orbis_read(base, got, sizeof got));
    CHECK(memcmp(got, expected, sizeof got) == 0);
    rl_orbis_pm4_free(p);
}

#define COMPUTE_INDEXED_CASE(NAME, KERNEL, MODE)                         \
    TEST(orbis_compute_indexed_##NAME)                                   \
    {                                                                    \
        CHECK(rl_orbis_compute_require());                               \
        compute_indexed(indexed_##KERNEL[0], MODE);                      \
    }

COMPUTE_INDEXED_CASE(shared, shared, 0)
COMPUTE_INDEXED_CASE(split, split, 0)
COMPUTE_INDEXED_CASE(reverse, reverse, 0)
COMPUTE_INDEXED_CASE(swizzle, shared, 1)
COMPUTE_INDEXED_CASE(bounds, split, 2)
COMPUTE_INDEXED_CASE(alias, reverse, 3)
COMPUTE_INDEXED_CASE(partial, split, 4)
COMPUTE_INDEXED_CASE(stride, shared, 5)
COMPUTE_INDEXED_CASE(format, reverse, 6)
COMPUTE_INDEXED_CASE(untyped_descriptor, reverse, 15)
COMPUTE_INDEXED_CASE(add_tid, reverse, 16)
COMPUTE_INDEXED_CASE(reserved, reverse, 17)
COMPUTE_INDEXED_CASE(type, reverse, 18)
COMPUTE_INDEXED_CASE(index_stride, reverse, 19)
COMPUTE_INDEXED_CASE(read_only, shared, 7)

COMPUTE_INDEXED_CASE(triple, triple, 0)
COMPUTE_INDEXED_CASE(triple_partial, triple, 4)

COMPUTE_INDEXED_CASE(scalar, scalar, 0)
COMPUTE_INDEXED_CASE(copied, copied, 0)
COMPUTE_INDEXED_CASE(short_scalar, scalar, 8)
COMPUTE_INDEXED_CASE(copied_bounds, copied, 9)

COMPUTE_INDEXED_CASE(sdwa, sdwa, 0)
COMPUTE_INDEXED_CASE(cmpx, cmpx, 0)
COMPUTE_INDEXED_CASE(literal, literal, 0)

COMPUTE_INDEXED_CASE(shifted, shifted, 0)
COMPUTE_INDEXED_CASE(shifted_overlap, shifted, 10)
COMPUTE_INDEXED_CASE(shifted_short, shifted, 4)

COMPUTE_INDEXED_CASE(register_last, register, 0)
COMPUTE_INDEXED_CASE(register_past, register, 11)
COMPUTE_INDEXED_CASE(register_misaligned, register, 12)
COMPUTE_INDEXED_CASE(register_wrap, register, 13)
COMPUTE_INDEXED_CASE(register_high, register, 14)

COMPUTE_INDEXED_CASE(dpp32, dpp32, 0)
COMPUTE_INDEXED_CASE(dpp64, dpp64, 0)

COMPUTE_INDEXED_CASE(save32, save32, 0)
COMPUTE_INDEXED_CASE(save64, save64, 0)

#undef COMPUTE_INDEXED_CASE

static void compute_distinct_guest_views(bool bind_both)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    const uint64_t page = RL_ORBIS_PAGE, io = UINT64_C(0x400000000), a = io + page, b = a + page;
    const uint32_t prot = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(io, page, 3), 0);
    CHECK_EQ(rl_orbis_direct_allocate(0, 8 * page, page, page, 12, io), 0);
    uint64_t offset = rl_orbis_ld64(io);
    CHECK(rl_orbis_write(io, &a, sizeof a));
    CHECK_EQ(rl_orbis_direct_map(io, page, prot, 0x10, offset, page), 0);
    CHECK(rl_orbis_write(io, &b, sizeof b));
    CHECK_EQ(rl_orbis_direct_map(io, page, prot, 0x10, offset, page), 0);
    CHECK_EQ(rl_orbis_ld64(io), b);
    const uint64_t first = a + 32, dest = (bind_both ? b : a) + 64;
    uint32_t expected[RL_ORBIS_PAGE / 4], got[RL_ORBIS_PAGE / 4];
    for (size_t i = 0; i < sizeof expected / sizeof *expected; ++i)
        expected[i] = 0x7abc0000u + (uint32_t)i;
    CHECK(rl_orbis_write(a, expected, sizeof expected));
    CHECK(rl_orbis_read(b, got, sizeof got));
    CHECK(memcmp(got, expected, sizeof got) == 0);
    const uint32_t commands[] = {
        SH(0x207, 3), 1, 1, 1, SH(0x20c, 2), 8, 0, SH(0x212, 2), 0xc0000, 0x8c,
        SH(0x240, 6), (uint32_t)dest, dest >> 32, (uint32_t)first, first >> 32, 0, 0,
    };
    rl_orbis_compute k = {
        .code = one_code, .code_bytes = sizeof one_code, .spv = one_spv, .spv_bytes = sizeof one_spv,
        .rsrc2 = 0x8c, .threads = {1, 1, 1}, .rsrc1_mode = 0xc0000, .wave64 = true,
        .view_abi = 2, .pointer_pair = 3,
    };
    memcpy(mem + 64, commands, sizeof commands);
    memcpy(mem + 512, k.code, k.code_bytes);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){0});
    CHECK(p != NULL);
    p->read = read_retry;
    p->write = rl_orbis_compute_view_write_locked;
    p->publish = rl_orbis_compute_publish;
    CHECK(rl_orbis_pm4_run(p, 256, sizeof commands / 4));
    const rl_orbis_pm4_packet packet = { .opcode = 0x15 };
    const rl_orbis_pm4_dispatch d = { .header = 0xc0031500u, .x = 1, .y = 1, .z = 1, .initiator = 0x41 };
    CHECK(rl_orbis_compute_select(&k, 1, p, &d, NULL) == &k);
    CHECK(rl_orbis_compute_bind(&k, p, &d) == NULL);
    const char *why = rl_orbis_compute_view_lock(k.base, &k.base, &k.bytes);
    if (why)
        fprintf(stderr, "view lock refused: %s\n", why);
    CHECK(why == NULL);
    retry_read_count = 0;
    const bool ok = rl_orbis_compute_dispatch(&k, p, &packet, &d);
    rl_orbis_compute_view_unlock();
    if (!ok)
        fprintf(stderr, "alias dispatch stopped after %u reads: %s\n", retry_read_count, p->error);
    if (bind_both) {
        CHECK(!ok);
        CHECK(strstr(p->error, "compute live view has overlapping bound guest-VA aliases") != NULL);
        CHECK_EQ(retry_read_count, 1);
    } else {
        CHECK(ok);
        CHECK(!p->error[0]);
        expected[16] = expected[8];
        expected[17] = expected[9];
    }
    CHECK(rl_orbis_read(a, got, sizeof got));
    CHECK(memcmp(got, expected, sizeof got) == 0);
    CHECK(rl_orbis_read(b, got, sizeof got));
    CHECK(memcmp(got, expected, sizeof got) == 0);
    rl_orbis_pm4_free(p);
}

TEST(orbis_compute_distinct_guest_views_unused_alias)
{
    CHECK(rl_orbis_compute_require());
    if (T_NEED_VK(rl_vkdev_probe()))
        compute_distinct_guest_views(false);
}

TEST(orbis_compute_distinct_guest_views_bound_alias)
{
    CHECK(rl_orbis_compute_require());
    if (T_NEED_VK(rl_vkdev_probe()))
        compute_distinct_guest_views(true);
}
