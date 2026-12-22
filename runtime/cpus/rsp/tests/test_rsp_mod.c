/**
 * @file test_rsp_mod.c
 * @brief relift/rsp/mod.h on a fake context: hook bindings of scalar and
 * vector registers (written back only when changed), vector lanes and the
 * DMEM loads and stores in the big-endian byte layout.
 */
#include "runner.h"

#include <relift/rsp/mod.h>

static uint8_t g_dmem[0x1008];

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

RL_HOOK(rsp_ucode, 0x40, RL_REG(r4, uint32_t, a), RL_REG(r5, uint32_t, same), RL_REG(r6, uint8_t *, p),
        RL_REG(vr3, rl_u128, v), RL_REG(vr4, rl_u128, w), RL_REG(r0, uint32_t, zero))
{
    RL_MOD_BIND_(at, rsp_ucode, 0x40, RL_REG(r4, uint32_t, a), RL_REG(r5, uint32_t, same),
                 RL_REG(r6, uint8_t *, p), RL_REG(vr3, rl_u128, v), RL_REG(vr4, rl_u128, w),
                 RL_REG(r0, uint32_t, zero))
    a = a * 2;
    (void)same;
    (void)w;
    zero = 9;
    v = v + ((rl_u128)1 << 112);
    p[1] = 0xEE;
    rl_set_vr_lane(5, 7, VR_LANE(3, 0) + 1);
    rl_put_u32(0x20, rl_u32(0x10) + 1);
    R(10) = rl_u32(0xffe);
    rl_put_u32(0xffe, UINT32_C(0x89abcdef));
    rl_put_u16(0x24, 0xBEEF);
    rl_put_u8(0x26, 0x5A);
    R(8) = (uint32_t)rl_u16(0x24) + rl_u8(0x26);
    if (rl_streq(0x30, "ab"))
        R(9) = 1;
}

RL_HOOK_ENTRY(rsp_ucode, 0x80)
{
    RL_MOD_BIND_(entry, rsp_ucode, 0x80)
    (void)rl_hc;
    (void)rl_hm;
    rl_return_u64(0x1234);
}

TEST(rsp_mod_a_hook_writes_back_only_the_bindings_it_changed)
{
    static rl_ctx c;
    CHECK_EQ(enable_hooks(), 0);
    memset(&c, 0, sizeof c);
    memset(g_dmem, 0, sizeof g_dmem);
    c.r[4] = 21;
    c.r[5] = 0x7;
    c.r[6] = 0x1100;
    c.v[3] = (rl_u128)0x0007 << 112 | 0x1234;
    c.v[4] = (rl_u128)0xFFFF << 16;
    g_dmem[0x10] = 0;
    g_dmem[0x11] = 0;
    g_dmem[0x12] = 1;
    g_dmem[0x13] = 2;
    g_dmem[0x30] = 'a';
    g_dmem[0x31] = 'b';
    g_dmem[0xffe] = 0x01;
    g_dmem[0xfff] = 0x23;
    g_dmem[0] = 0x45;
    g_dmem[1] = 0x67;
    g_dmem[0x1000] = 0x77;
    g_dmem[0x1001] = 0x88;
    CHECK_EQ(rl_hook_0_at_rsp_ucode_0x40(&c, g_dmem), 0);
    CHECK_EQ(c.r[4], 42);
    CHECK_EQ(c.r[5], 7);
    CHECK_EQ(c.r[0], 0);
    CHECK_EQ(c.r[9], 1);
    CHECK_EQ(g_dmem[0x101], 0xEE);
    CHECK_EQ((uint64_t)(c.v[3] >> 112), 8);
    CHECK_EQ((uint64_t)(uint16_t)c.v[3], 0x1234);
    CHECK_EQ((uint64_t)(uint16_t)c.v[5], 8);
    CHECK_EQ((uint64_t)(c.v[4] >> 16) & 0xFFFF, 0xFFFF);
    CHECK_EQ(g_dmem[0x20], 0);
    CHECK_EQ(g_dmem[0x22], 1);
    CHECK_EQ(g_dmem[0x23], 3);
    CHECK_EQ(g_dmem[0x24], 0xBE);
    CHECK_EQ(g_dmem[0x25], 0xEF);
    CHECK_EQ(g_dmem[0x26], 0x5A);
    CHECK_EQ(c.r[8], 0xBEEF + 0x5A);
    CHECK_EQ(c.r[10], UINT32_C(0x01234567));
    CHECK_EQ(g_dmem[0xffe], 0x89);
    CHECK_EQ(g_dmem[0xfff], 0xab);
    CHECK_EQ(g_dmem[0], 0xcd);
    CHECK_EQ(g_dmem[1], 0xef);
    CHECK_EQ(g_dmem[0x1000], 0x77);
    CHECK_EQ(g_dmem[0x1001], 0x88);
}

TEST(rsp_mod_an_entry_hook_returns_in_r2)
{
    static rl_ctx c;
    CHECK_EQ(enable_hooks(), 0);
    memset(&c, 0, sizeof c);
    CHECK_EQ(rl_hook_0_entry_rsp_ucode_0x80(&c, g_dmem), 1);
    CHECK_EQ(c.r[2], 0x1234);
}
