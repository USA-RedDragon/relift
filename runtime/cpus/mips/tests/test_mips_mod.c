/**
 * @file test_mips_mod.c
 * @brief relift/mips/mod.h on a fake context: hook bindings of every
 * register kind (written back only when changed), FLAG and rl_set_flag,
 * RDRAM loads and stores in the word layout the lifted code uses,
 * rl_return_u64 and rl_call.
 */
#define RL_MOD_BASE_rdram UINT64_C(0xFFFFFFFF80000000)
#include "mips.h"
#include "runner.h"

#include <relift/mips/mod.h>

#define K0(a) (UINT64_C(0xFFFFFFFF80000000) | (a))

static uint8_t g_mem[0x10000];

static int enable_hooks(void)
{
    static const rl_mod list[] = {{.key = "mod.fixture"}};
    static const rl_mods mods = {RL_MODS_ABI_V2, sizeof(rl_mod), 1, list, 0, NULL, 0, NULL};
    static const rl_setting_def def = {.key = "mod.fixture", .type = RL_SETTING_BOOL, .def_int = 1};
    rl_settings_reset();
    rl_mods_reset();
    rl_settings_declare(&def, 1);
    return rl_mods_choose(&mods, NULL);
}

static const rl_guest_desc test_guest = {
    .name = "mips-mod-test",
    .page_size = 0x1000,
    .address_bits = 32,
    .tick_hz = 93750000,
};

static uint64_t callee(rl_ctx *c, uint8_t *mem)
{
    c->r[2] = c->r[4] + c->r[5] + c->r[6];
    c->r[9] = 0xDEAD;
    c->r[29] -= 64;
    c->f[0] = 0x40000000u;
    c->r[4] = 0;
    RL_MUSTTAIL return rl_indirect(c, c->r[31])(c, mem);
}

static uint64_t g_callee_sp;

static uint64_t callee_sp(rl_ctx *c, uint8_t *mem)
{
    g_callee_sp = c->r[29];
    RL_MUSTTAIL return rl_indirect(c, c->r[31])(c, mem);
}

static rl_ctx *boot(void)
{
    if (rl_core_init(&test_guest, rl_mips_cpu()) != 0)
        return NULL;
    rl_units_reset();
    static const rl_fn_entry fns[] = { { K0(0x2000), 8, 0, callee }, { K0(0x2100), 8, 0, callee_sp } };
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 2;
    u.fns = fns;
    u.name = "mips-mod-test";
    const rl_unit *list[] = { &u };
    if (rl_units_register(list, 1) != 0)
        return NULL;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    c->time.deadline = 100000;
    c->time.budget = 100000;
    return c;
}

RL_GUEST_STRUCT(obj, RL_FIELD(0, uint32_t, word) RL_FIELD(4, uint16_t, half) RL_FIELD(6, uint8_t, byte)
                         RL_FIELD(8, float, speed));

RL_HOOK(rdram, 0x10, RL_REG(a0, int32_t, x), RL_REG(t0, uint32_t, same), RL_REG(f2, float, ff),
        RL_REG(f4, double, dd), RL_REG(hi, uint64_t, h), RL_REG(a1, struct obj *, o), RL_REG(s8, uint16_t, half),
        RL_REG(zero, uint32_t, z), RL_REG(r12, uint64_t, wide))
{
    RL_MOD_BIND_(at, rdram, 0x10, RL_REG(a0, int32_t, x), RL_REG(t0, uint32_t, same), RL_REG(f2, float, ff),
                 RL_REG(f4, double, dd), RL_REG(hi, uint64_t, h), RL_REG(a1, struct obj *, o),
                 RL_REG(s8, uint16_t, half), RL_REG(zero, uint32_t, z), RL_REG(r12, uint64_t, wide))
    x = x - 5;
    ff = ff * 2.0f;
    dd = dd + 1.0;
    h = h + 1;
    half = (uint16_t)(half + 1);
    z = 7;
    if (o->word == 0x11223344u && o->half == 0x5566u && o->byte == 0x77u && o->speed == 1.5f)
        wide = 1;
    RL_SET(o->half, 0xA1B2u);
    RL_SET(o->byte, 0xC3u);
    (void)same;
    rl_set_flag(C, !FLAG(C));
}

TEST(mips_mod_a_hook_writes_back_only_the_bindings_it_changed)
{
    rl_ctx *c = boot();
    CHECK_EQ(enable_hooks(), 0);
    CHECK(c != NULL);
    memset(g_mem, 0, sizeof g_mem);
    for (int i = 0; i < 32; i++)
        c->r[i] = 0x100 + (uint64_t)i;
    c->r[0] = 0;
    c->r[4] = 3;
    c->r[8] = UINT64_C(0x180000000);
    c->r[12] = 0;
    c->r[30] = 0x1FF;
    c->r[5] = K0(0x400);
    c->hi = 40;
    c->f[2] = 0x40400000u;
    c->f[4] = 0x4000000000000000ull;
    c->fcr31 = 0;
    rl_st32(g_mem, 0x400, 0x11223344u);
    rl_st16(g_mem, 0x404 ^ 2, 0x5566u);
    rl_st8(g_mem, 0x406 ^ 3, 0x77u);
    rl_st32(g_mem, 0x408, 0x3FC00000u);
    CHECK_EQ(rl_hook_0_at_rdram_0x10(c, g_mem), 0);
    CHECK_EQ(c->r[4], (uint64_t)(int64_t)-2);
    CHECK_EQ(c->r[8], UINT64_C(0x180000000));
    CHECK_EQ(c->f[2], 0x40C00000u);
    CHECK_EQ(c->f[4], 0x4008000000000000ull);
    CHECK_EQ(c->hi, 41);
    CHECK_EQ(c->r[30], 0x200);
    CHECK_EQ(c->r[0], 0);
    CHECK_EQ(c->r[12], 1);
    CHECK_EQ(c->r[5], K0(0x400));
    CHECK_EQ(c->fcr31, RL_MIPS_FCR_C);
    CHECK_EQ(rl_ld16(g_mem, 0x404 ^ 2), 0xA1B2);
    CHECK_EQ(rl_ld8(g_mem, 0x406 ^ 3), 0xC3);
    CHECK_EQ(rl_ld32(g_mem, 0x400), 0x11223344u);
    CHECK_EQ(c->r[9], 0x109);
    CHECK_EQ(c->r[31], 0x11F);
}

RL_HOOK_ENTRY(rdram, 0x20, RL_ARG(0, uint32_t, a), RL_ARG(1, uint32_t, b), RL_ARG(3, uint8_t *, p),
              RL_FARG(1, float, f))
{
    RL_MOD_BIND_(entry, rdram, 0x20, RL_ARG(0, uint32_t, a), RL_ARG(1, uint32_t, b), RL_ARG(3, uint8_t *, p),
                 RL_FARG(1, float, f))
    rl_put_u8(K0(0x500), a);
    rl_put_u16(K0(0x502), b);
    rl_put_u32(0xA0000504u, rl_u8(K0(0x500)) + rl_u16(K0(0x502)));
    rl_put_u64(0x508, UINT64_C(0x1122334455667788));
    rl_put_f32(0x510, f);
    (void)p;
    if (rl_u64(K0(0x508)) == UINT64_C(0x1122334455667788) && rl_f32(0x510) == 0.25f)
        rl_return_u64(UINT64_C(0xFFFFFFFF));
}

TEST(mips_mod_loads_and_stores_use_the_word_layout_and_an_entry_hook_returns_in_v0)
{
    rl_ctx *c = boot();
    CHECK_EQ(enable_hooks(), 0);
    CHECK(c != NULL);
    memset(g_mem, 0, sizeof g_mem);
    c->r[4] = 0x12;
    c->r[5] = 0x3456;
    c->r[7] = K0(0x500);
    c->f[14] = 0x3E800000u;
    CHECK_EQ(rl_hook_0_entry_rdram_0x20(c, g_mem), 1);
    CHECK_EQ(c->r[2], UINT64_C(0xFFFFFFFFFFFFFFFF));
    CHECK_EQ(g_mem[0x500 ^ 3], 0x12);
    CHECK_EQ(rl_ld16(g_mem, 0x502 ^ 2), 0x3456);
    CHECK_EQ(rl_ld32(g_mem, 0x504), 0x3468);
    CHECK_EQ(rl_ld32(g_mem, 0x508), 0x11223344);
    CHECK_EQ(rl_ld32(g_mem, 0x50C), 0x55667788);
    CHECK_EQ(rl_ld32(g_mem, 0x510), 0x3E800000);
    CHECK_EQ(c->r[4], 0x12);
}

RL_HOOK(rdram, 0x30, RL_ARG(0, uint32_t, a), RL_RET(uint32_t, r), RL_REG(s0, uint32_t, keep))
{
    RL_MOD_BIND_(at, rdram, 0x30, RL_ARG(0, uint32_t, a), RL_RET(uint32_t, r), RL_REG(s0, uint32_t, keep))
    uint64_t buf = rl_stack_alloc(32);
    float f = rl_call_f32(RL_ADDR(rdram, 0x2000), 1, 2, 3);
    keep = rl_call(RL_ADDR(rdram, 0x2000), a, buf != 0, 3);
    rl_call(RL_ADDR(rdram, 0x2100));
    r = (uint32_t)(f == 2.0f ? keep + 100 : 0);
}

TEST(mips_mod_rl_call_runs_the_callee_and_keeps_every_register)
{
    rl_ctx *c = boot();
    CHECK_EQ(enable_hooks(), 0);
    CHECK(c != NULL);
    for (int i = 1; i < 32; i++)
        c->r[i] = 0x100 + (uint64_t)i;
    c->r[4] = 40;
    c->r[29] = K0(0x8000);
    c->r[31] = K0(0x1234);
    c->f[0] = 5;
    uint32_t depth = c->depth;
    CHECK_EQ(rl_hook_0_at_rdram_0x30(c, g_mem), 0);
    CHECK_EQ(c->r[2], 144);
    CHECK_EQ(c->r[16], 44);
    CHECK_EQ(c->r[9], 0x109);
    CHECK_EQ(c->r[4], 40);
    CHECK_EQ(c->r[31], K0(0x1234));
    CHECK_EQ(c->f[0], 5);
    CHECK_EQ(c->depth, depth);
    CHECK_EQ(c->pend.kind, RL_PEND_NONE);
    CHECK(g_callee_sp < K0(0x8000) - 32 && g_callee_sp >= K0(0x8000) - 64);
    CHECK_EQ(c->r[29], K0(0x8000));
}
