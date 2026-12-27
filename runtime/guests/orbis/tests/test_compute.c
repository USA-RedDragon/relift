/**
 * @file test_compute.c
 * @brief One synthetic RDNA2 kernel, its dispatch metadata and completion
 * fence.
 */
#include "compute.h"
#include "orbis_int.h"
#include "runner.h"
#include <stdio.h>
#include "vkdev.h"
#include "vkg_types.h"
#include <string.h>

/** @brief v_mov_b32 v4, s2; global_store_dword v0, v4, s[0:1]; s_endpgm */
static const uint32_t code[] = { 0x7e080202, 0xdc708000, 0x00000400, 0xbf810000 };
static uint32_t mem[RL_ORBIS_PAGE / 4 + 1];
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
enum variant { DIRECT, CHANGED_CODE, START, LOCAL_SIZE, SYSTEM_SGPR, OUTSIDE, GROUPS, WAVE64, PREDICATE, GRAPHICS, INDIRECT, TOO_LARGE, UNALIGNED_X2, LDS_PADDING };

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
        const char *reason = rl_orbis_compute_state(p, &dispatch);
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
    CHECK(rl_orbis_compute_state(p, &dispatch) == NULL);
    CHECK(rl_orbis_compute_select(&kernel, 1, p, &dispatch) == NULL);
    kernel.wave64 = true;
    CHECK(rl_orbis_compute_select(&kernel, 1, p, &dispatch) == &kernel);
    dispatch.initiator = 0x8041;
    CHECK(rl_orbis_compute_state(p, &dispatch) == NULL);
    CHECK(rl_orbis_compute_select(&kernel, 1, p, &dispatch) == NULL);
    kernel.wave64 = false;
    CHECK(rl_orbis_compute_select(&kernel, 1, p, &dispatch) == &kernel);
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
        CHECK_EQ(view_writes, pass == 2 ? 0 : 1);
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

struct view_live_case {
    const uint32_t *code, *spv;
    size_t code_bytes, spv_bytes;
};

static void run_view_at(const struct view_live_case *c, const uint32_t sgpr[8], const uint32_t *initial,
                               const uint32_t *expected, size_t bytes, const char *failure, uint32_t base)
{
    const rl_orbis_compute kernel = {
        .code = c->code, .code_bytes = c->code_bytes, .spv = c->spv, .spv_bytes = c->spv_bytes,
        .rsrc2 = 0x90, .threads = { 1, 1, 1 }, .rsrc1_mode = 0xc0000,
        .base = base, .bytes = bytes, .raw_buffer = true, .wave64 = true, .view_abi = 1,
    };
    uint32_t commands[] = {
        SH(0x207, 3), 1, 1, 1, SH(0x20c, 2), 8, 0,
        SH(0x212, 2), 0xc0000, 0x90, SH(0x240, 8), 0, 0, 0, 0, 0, 0, 0, 0,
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
    const rl_orbis_pm4_dispatch d = { .header = 0xc0031500u, .x = 1, .y = 1, .z = 1, .initiator = 0x41 };
    view_writes = 0;
    CHECK_EQ(rl_orbis_compute_dispatch(&kernel, p, &packet, &d), failure == NULL);
    CHECK_EQ(view_writes, failure ? 0 : 1);
    CHECK_EQ(memcmp(mem + base / 4, expected, bytes), 0);
    if (failure) {
        fprintf(stderr, "%s\n", p->error);
        CHECK(strstr(p->error, failure) != NULL);
    }
    rl_orbis_pm4_free(p);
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
    run_view_live_case(&scalar90, sgpr, input, input, sizeof input, "compute live view fault 0x4");
    uint32_t args[] = { RL_ORBIS_PAGE - 4, 0, 4, 0x31014fac, RL_ORBIS_PAGE, 0, 4, 0x31014fac };
    const uint32_t pair[] = { 7, 0 };
    run_view_at(&atomic93, args, pair, pair, sizeof *pair, "compute live view miss", args[0]);
    run_view_at(&atomic93, args, pair, (const uint32_t[]){ 11, 7 }, sizeof pair, NULL, args[0]);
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
    /** Inject each group fault at the existing swizzle fault site to test
     * ABI reporting independently of the group-memory translator. */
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
    const char *names[] = { "read of uninitialized group memory", "conflicting store to group memory", "group memory bounds" };
    struct view_live_case group = idx;
    group.spv = injected;
    sgpr[5] ^= 1u << 31;
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i) {
        injected[site] = 1u << (20 + i);
        run_view_live_case(&group, sgpr, zero, zero, sizeof zero, names[i]);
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
        CHECK_EQ(retry_writes, miss ? 0 : 1);
        CHECK_EQ(retry_read_count, miss ? 2 : 3);
        CHECK_EQ(retry_reads[0], center);
        CHECK_EQ(retry_reads[1], left);
        if (!miss)
            CHECK_EQ(retry_reads[2], right);
        CHECK_EQ(retry_bytes_read, (miss ? 2 : 3) * page);
        CHECK_EQ(retry_bytes_written, miss ? 0 : 3 * page);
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
