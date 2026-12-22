/**
 * @file test_mod.c
 * @brief The Z80 mod header (relift/z80/mod.h) on a bare context: the bindings of every register kind written back
 * only when changed, flags, the result of rl_return_u64, bus peek and poke and the call of a guest function.
 */
#include "runner.h"

#include <relift/z80/mod.h>

static uint8_t g_mem[0x10000];

static int choose_hooks(bool enabled)
{
    static const rl_mod list[] = {{.key = "mod.fixture"}};
    static const rl_mods mods = {RL_MODS_ABI_V2, sizeof(rl_mod), 1, list, 0, NULL, 0, NULL};
    static const rl_setting_def def = {.key = "mod.fixture", .type = RL_SETTING_BOOL};
    rl_settings_reset();
    rl_mods_reset();
    rl_settings_declare(&def, 1);
    if (rl_settings_set("mod.fixture", enabled ? "true" : "false") != RL_SETTING_OK)
        return -1;
    return rl_mods_choose(&mods, NULL);
}


RL_HOOK(rom, 0x10, RL_REG(a, uint8_t, a), RL_REG(b, uint8_t, b), RL_REG(c, uint8_t, c), RL_REG(d, uint8_t, d),
        RL_REG(e, uint8_t, e), RL_REG(h, uint8_t, h), RL_REG(l, uint8_t, l), RL_REG(sp, uint16_t, sp))
{
    RL_MOD_BIND_(at, rom, 0x10, RL_REG(a, uint8_t, a), RL_REG(b, uint8_t, b), RL_REG(c, uint8_t, c), RL_REG(d, uint8_t, d),
                 RL_REG(e, uint8_t, e), RL_REG(h, uint8_t, h), RL_REG(l, uint8_t, l), RL_REG(sp, uint16_t, sp))
    a = (uint8_t)(a + 1);
    b = 0xB0;
    l = 0x0F;
    sp = (uint16_t)(sp - 4);
    (void)c;
    (void)d;
    (void)e;
    (void)h;
}

RL_HOOK(rom, 0x20, RL_REG(af, uint16_t, af), RL_REG(bc, uint16_t, bc), RL_REG(de, uint16_t, de), RL_REG(hl, uint16_t, hl),
        RL_REG(f, uint8_t, f))
{
    RL_MOD_BIND_(at, rom, 0x20, RL_REG(af, uint16_t, af), RL_REG(bc, uint16_t, bc), RL_REG(de, uint16_t, de),
                 RL_REG(hl, uint16_t, hl), RL_REG(f, uint8_t, f))
    bc = (uint16_t)(bc + 0x0101);
    hl = 0xC000;
    (void)af;
    (void)de;
    (void)f;
}

RL_HOOK(rom, 0x30, RL_REG(ix, uint16_t, ix), RL_REG(ixh, uint8_t, ixh), RL_REG(iyl, uint8_t, iyl), RL_REG(af_, uint16_t, af2),
        RL_REG(i, uint8_t, ir), RL_REG(r, uint8_t, rr))
{
    RL_MOD_BIND_(at, rom, 0x30, RL_REG(ix, uint16_t, ix), RL_REG(ixh, uint8_t, ixh), RL_REG(iyl, uint8_t, iyl), RL_REG(af_, uint16_t, af2),
                 RL_REG(i, uint8_t, ir), RL_REG(r, uint8_t, rr))
    ixh = 0xAB;
    iyl = 0xCD;
    af2 = 0x1234;
    ir = 7;
    (void)ix;
    (void)rr;
}

TEST(z80_wide_registers_and_halves_write_back)
{
    rl_ctx c;
    CHECK_EQ(choose_hooks(true), 0);
    memset(&c, 0, sizeof c);
    c.ix = 0x1122;
    c.iy = 0x3344;
    uint8_t mem[0x10000] = {0};
    CHECK_EQ(rl_hook_0_at_rom_0x30(&c, mem), 0);
    CHECK_EQ(c.ix, 0xAB22);
    CHECK_EQ(c.iy, 0x33CD);
    CHECK_EQ(c.af_, 0x1234);
    CHECK_EQ(c.i, 7);
    CHECK_EQ(c.r, 0);
}

RL_HOOK(rom, 0x40, RL_REG(a, uint8_t, a))
{
    RL_MOD_BIND_(at, rom, 0x40, RL_REG(a, uint8_t, a))
    rl_set_r(hl, 0x4321);
    rl_set_r(b, 0x99);
    a = 5;
    rl_set_flag(S, 1);
    rl_set_flag(C, 1);
    rl_set_flag(Z, 0);
    SP = 0x8000;
    rl_put_u8(0xC000, 0x7E);
    rl_put_u16(0xC010, 0xBEEF);
    rl_put_u32(0xC020, 0x01020304u);
    rl_put_u64(0xC030, 0x1122334455667788ull);
}

RL_HOOK_ENTRY(rom, 0x50, RL_REG(a, uint8_t, a))
{
    RL_MOD_BIND_(entry, rom, 0x50, RL_REG(a, uint8_t, a))
    if (a == 1)
        rl_return_u64(0x1234);
    if (a == 2)
        rl_return();
}

static uint8_t g_seen_flags;
static uint16_t g_seen_u16;
static uint32_t g_seen_u32;
static uint64_t g_seen_u64;
static unsigned g_seen_flag_z, g_seen_flag_last;
static char g_str[8];

RL_HOOK(rom, 0x60, RL_REG(a, uint8_t, a))
{
    RL_MOD_BIND_(at, rom, 0x60, RL_REG(a, uint8_t, a))
    g_seen_u16 = rl_u16(0xC010);
    g_seen_u32 = rl_u32(0xC020);
    g_seen_u64 = rl_u64(0xC030);
    g_seen_flags = (uint8_t)(rl_u8(0xC000));
    g_seen_flag_z = FLAG(Z);
    g_seen_flag_last = FLAG(C);
    rl_str(0xC040, g_str, sizeof g_str);
    a = rl_streq(0xC040, "hey") ? 1 : 2;
}

static uint64_t callee(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->a = (uint8_t)(c->a + 40);
    c->b = 0xEE;
    c->h = 0x12;
    c->l = 0x34;
    c->sp = (uint16_t)(c->sp + 2);
    return RL_OK;
}

RL_HOOK(rom, 0x70, RL_REG(a, uint8_t, a))
{
    RL_MOD_BIND_(at, rom, 0x70, RL_REG(a, uint8_t, a))
    uint8_t r = rl_call(0x100, 2);
    uint16_t hl = rl_call_u16(0x100, 1);
    a = (uint8_t)(r + hl);
}

static rl_ctx *fresh(rl_ctx *c)
{
    memset(c, 0, sizeof *c);
    memset(g_mem, 0, sizeof g_mem);
    return c;
}

TEST(z80_disabled_hook_leaves_registers_unchanged)
{
    rl_ctx c;
    fresh(&c);
    c.a = 1;
    CHECK_EQ(choose_hooks(false), 0);
    CHECK_EQ(rl_hook_0_at_rom_0x10(&c, g_mem), 0);
    CHECK_EQ(c.a, 1);
}

TEST(z80_bindings_write_back_only_what_the_body_changed)
{
    rl_ctx c;
    fresh(&c);
    CHECK_EQ(choose_hooks(true), 0);
    c.a = 1;
    c.c = 0x33;
    c.d = 0x44;
    c.e = 0x55;
    c.h = 0x66;
    c.sp = 0x8000;
    CHECK_EQ(rl_hook_0_at_rom_0x10(&c, g_mem), 0);
    CHECK_EQ(c.a, 2);
    CHECK_EQ(c.b, 0xB0);
    CHECK_EQ(c.c, 0x33);
    CHECK_EQ(c.d, 0x44);
    CHECK_EQ(c.e, 0x55);
    CHECK_EQ(c.h, 0x66);
    CHECK_EQ(c.l, 0x0F);
    CHECK_EQ(c.sp, 0x7FFC);
}

TEST(z80_register_pairs_and_f_write_back)
{
    rl_ctx c;
    fresh(&c);
    CHECK_EQ(choose_hooks(true), 0);
    c.a = 9;
    c.f = 0xF0;
    c.b = 0x10;
    c.c = 0x20;
    c.d = 1;
    c.e = 2;
    CHECK_EQ(rl_hook_0_at_rom_0x20(&c, g_mem), 0);
    CHECK_EQ(c.b, 0x11);
    CHECK_EQ(c.c, 0x21);
    CHECK_EQ(c.h, 0xC0);
    CHECK_EQ(c.l, 0);
    CHECK_EQ(c.a, 9);
    CHECK_EQ(c.f, 0xF0);
    CHECK_EQ(c.d, 1);
    CHECK_EQ(c.e, 2);
}

TEST(z80_views_flags_and_stack_pointer)
{
    rl_ctx c;
    fresh(&c);
    CHECK_EQ(choose_hooks(true), 0);
    c.f = (uint8_t)(1u << 6);
    CHECK_EQ(rl_hook_0_at_rom_0x40(&c, g_mem), 0);
    CHECK_EQ(c.h, 0x43);
    CHECK_EQ(c.l, 0x21);
    CHECK_EQ(c.b, 0x99);
    CHECK_EQ(c.a, 5);
    CHECK_EQ(c.f, (uint8_t)((1u << 7) | (1u << 0)));
    CHECK_EQ(c.sp, 0x8000);
    CHECK_EQ(g_mem[0xC000], 0x7E);
    CHECK_EQ(g_mem[0xC010], 0xEF);
    CHECK_EQ(g_mem[0xC011], 0xBE);
    CHECK_EQ(g_mem[0xC020], 0x04);
    CHECK_EQ(g_mem[0xC023], 0x01);
    CHECK_EQ(g_mem[0xC030], 0x88);
    CHECK_EQ(g_mem[0xC037], 0x11);
}

TEST(z80_an_entry_hook_returns_with_a_result_in_a)
{
    rl_ctx c;
    fresh(&c);
    CHECK_EQ(choose_hooks(true), 0);
    c.a = 1;
    CHECK_EQ(rl_hook_0_entry_rom_0x50(&c, g_mem), 1);
    CHECK_EQ(c.a, 0x34);
    c.a = 2;
    CHECK_EQ(rl_hook_0_entry_rom_0x50(&c, g_mem), 1);
    CHECK_EQ(c.a, 2);
    c.a = 3;
    CHECK_EQ(rl_hook_0_entry_rom_0x50(&c, g_mem), 0);
    CHECK_EQ(c.a, 3);
}

TEST(z80_loads_compose_little_endian_and_strings_read_the_bus)
{
    rl_ctx c;
    fresh(&c);
    CHECK_EQ(choose_hooks(true), 0);
    g_mem[0xC000] = 0x7E;
    g_mem[0xC010] = 0xEF;
    g_mem[0xC011] = 0xBE;
    for (int i = 0; i < 4; i++)
        g_mem[0xC020 + i] = (uint8_t)(4 - i);
    for (int i = 0; i < 8; i++)
        g_mem[0xC030 + i] = (uint8_t)(8 - i);
    memcpy(&g_mem[0xC040], "hey", 4);
    c.f = (uint8_t)(1u << 0);
    CHECK_EQ(rl_hook_0_at_rom_0x60(&c, g_mem), 0);
    CHECK_EQ(g_seen_u16, 0xBEEF);
    CHECK_EQ(g_seen_u32, 0x01020304u);
    CHECK_EQ(g_seen_u64, 0x0102030405060708ull);
    CHECK_EQ(g_seen_flags, 0x7E);
    CHECK_EQ(g_seen_flag_z, 0);
    CHECK_EQ(g_seen_flag_last, 1);
    CHECK_EQ(c.a, 1);
    CHECK(strcmp(g_str, "hey") == 0);
}

static uint8_t peeks[4];
static uint8_t peek_a(rl_ctx *c, uint16_t a)
{
    (void)c;
    peeks[0]++;
    return (uint8_t)(a ^ 0x5A);
}

TEST(z80_the_guest_layer_gives_the_bus_of_the_hooks)
{
    static const rl_z80_hook_ops ops = {.peek = peek_a};
    rl_ctx c;
    fresh(&c);
    CHECK_EQ(choose_hooks(true), 0);
    rl_z80_set_hook_ops(&ops);
    CHECK_EQ(rl_hook_0_at_rom_0x60(&c, g_mem), 0);
    rl_z80_set_hook_ops(NULL);
    CHECK_EQ(g_seen_flags, 0x5A);
    CHECK(peeks[0] > 10);
}

TEST(z80_a_hook_calls_a_guest_function_and_every_register_is_restored)
{
    rl_ctx c;
    fresh(&c);
    CHECK_EQ(choose_hooks(true), 0);
    static rl_fn table[0x200];
    table[0x100] = callee;
    c.disp_table = table;
    c.disp_lo = 0;
    c.disp_count = 0x200;
    c.a = 3;
    c.b = 0x77;
    c.sp = 0x9000;
    c.h = 0xAA;
    CHECK_EQ(rl_hook_0_at_rom_0x70(&c, g_mem), 0);
    CHECK_EQ(c.b, 0x77);
    CHECK_EQ(c.sp, 0x9000);
    CHECK_EQ(c.h, 0xAA);
    CHECK_EQ(c.a, (uint8_t)(42 + 0x1234));
}
