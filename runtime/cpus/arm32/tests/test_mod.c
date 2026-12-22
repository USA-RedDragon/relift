/**
 * @file test_mod.c
 * @brief relift/arm32/mod.h on a fake context: bindings of every register name written back only when changed,
 * flags, the result register, guest memory through the bus hooks and rl_call with every register restored.
 */
#include "arm32.h"
#include "runner.h"

#include <relift/arm32/mod.h>

#include <dirent.h>
#include <string.h>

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
    .name = "arm32-mod-test",
    .page_size = 0x1000,
    .address_bits = 32,
    .tick_hz = 16777216,
};

static uint8_t g_bus[0x1000];

uint32_t rl_arm32_mod_read(rl_ctx *c, uint32_t addr, unsigned size)
{
    (void)c;
    uint32_t v = 0;
    memcpy(&v, g_bus + addr, size);
    return v;
}

void rl_arm32_mod_write(rl_ctx *c, uint32_t addr, unsigned size, uint32_t value)
{
    (void)c;
    memcpy(g_bus + addr, &value, size);
}

/** @brief r0 = r0 + r1 + r2 + r3 + (lr & 1) + 1000 * T, clobbers r4 and the flags, then BX LR. */
static uint64_t adder(rl_ctx *c, uint8_t *mem)
{
    c->r[0] += c->r[1] + c->r[2] + c->r[3] + (c->r[14] & 1u) + 1000u * c->t;
    c->r[4] = 0xDEAD;
    c->n = c->z = c->c = c->v = 1;
    RL_MUSTTAIL return rl_indirect(c, c->r[14] & ~1u)(c, mem);
}

static uint64_t pop_pc(rl_ctx *c, uint8_t *mem)
{
    uint32_t pc = rl_arm32_mod_read(c, c->r[13], 4);
    c->r[13] += 4;
    c->r[0] = c->r[13];
    RL_JUMP(pc, 0x0800020Cu);
}

static uint64_t switch_context(rl_ctx *c, uint8_t *mem)
{
    if (!c->r[0])
        RL_JUMP(c->r[14], 0x08000300u);
    c->r[14] = 0x08000210u;
    RL_JUMP(c->r[14] - 4u, 0x08000304u);
}

static uint64_t save_lr(rl_ctx *c, uint8_t *mem)
{
    c->r[13] -= 4;
    rl_arm32_mod_write(c, c->r[13], 4, c->r[14]);
    c->r[14] = 0x08000208u;
    rl_arm32_call(c, 0x08000208u);
    if (switch_context(c, mem))
        return RL_PENDING;
    c->r[1]++;
    RL_MUSTTAIL return pop_pc(c, mem);
}

static uint64_t continuation(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[2]++;
    return RL_OK;
}

static uint64_t ordinary_bl(rl_ctx *c, uint8_t *mem)
{
    c->r[14] = 0x08000404u;
    rl_arm32_call(c, 0x08000404u);
    if (save_lr(c, mem))
        return RL_PENDING;
    RL_MUSTTAIL return continuation(c, mem);
}

static uint64_t request_exit(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return rl_pend_exit_process(c, 37);
}

static const rl_fn_entry fns[] = {
    {0x08000100u, 4, 0, adder},
    {0x08000200u, 12, 0, save_lr},
    {0x0800020Cu, 4, 0, pop_pc},
    {0x08000300u, 8, 0, switch_context},
    {0x08000400u, 4, 0, ordinary_bl},
    {0x08000404u, 4, 0, continuation},
    {0x08000500u, 4, 0, request_exit},
};

static rl_ctx *boot(void)
{
    if (rl_core_init(&test_guest, rl_arm32_cpu()) != 0)
        return NULL;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "arm32-mod-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register(list, 1) != 0)
        return NULL;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    memset(g_bus, 0, sizeof g_bus);
    return t->ctx;
}

RL_HOOK(rom, 0x10, RL_REG(r0, uint32_t, a), RL_REG(r1, uint8_t, b), RL_REG(r2, float, f), RL_REG(fp, int, fpv),
        RL_REG(ip, uint32_t, ipv), RL_REG(sp, uint32_t, sp_), RL_REG(lr, uint32_t, lr_), RL_REG(r4, uint32_t, same))
{
    RL_MOD_BIND_(at, rom, 0x10, RL_REG(r0, uint32_t, a), RL_REG(r1, uint8_t, b), RL_REG(r2, float, f),
                 RL_REG(fp, int, fpv), RL_REG(ip, uint32_t, ipv), RL_REG(sp, uint32_t, sp_),
                 RL_REG(lr, uint32_t, lr_), RL_REG(r4, uint32_t, same))
    a += 1;
    b = (uint8_t)(b + 0xFF);
    f *= 2.0f;
    fpv = -fpv;
    ipv |= 0x80000000u;
    sp_ -= 16;
    lr_ = lr_ + 4;
    R[4] = 99;
    R[5] = FLAG(N) + 2 * FLAG(Z) + 4 * FLAG(C) + 8 * FLAG(V) + 16 * FLAG(T);
    rl_set_flag(C, 1);
    rl_set_flag(N, 0);
    (void)same;
}

TEST(arm32_mod_bindings_write_back_only_what_changed)
{
    rl_ctx *c = boot();
    CHECK_EQ(enable_hooks(), 0);
    CHECK(c != NULL);
    float two = 1.5f;
    c->r[0] = 41;
    c->r[1] = 3;
    memcpy(&c->r[2], &two, 4);
    c->r[11] = 5;
    c->r[12] = 7;
    c->r[13] = 0x1000;
    c->r[14] = 0x08000200u;
    c->r[4] = 1;
    c->n = 1;
    c->z = 0;
    c->c = 0;
    c->v = 1;
    c->t = 1;
    rl_hook_0_at_rom_0x10(c, NULL);
    CHECK_EQ(c->r[0], 42);
    CHECK_EQ(c->r[1], 2);
    float f;
    memcpy(&f, &c->r[2], 4);
    CHECK(f == 3.0f);
    CHECK_EQ((int32_t)c->r[11], -5);
    CHECK_EQ(c->r[12], 0x80000007u);
    CHECK_EQ(c->r[13], 0x1000 - 16);
    CHECK_EQ(c->r[14], 0x08000204u);
    CHECK_EQ(c->r[4], 99);
    CHECK_EQ(c->r[5], 1 + 0 + 0 + 8 + 16);
    CHECK_EQ(c->c, 1);
    CHECK_EQ(c->n, 0);
    CHECK_EQ(c->v, 1);
    CHECK_EQ(c->t, 1);
}

RL_HOOK_ENTRY(rom, 0x20, RL_ARG(0, uint32_t, x), RL_ARG(3, uint16_t, w))
{
    RL_MOD_BIND_(entry, rom, 0x20, RL_ARG(0, uint32_t, x), RL_ARG(3, uint16_t, w))
    rl_return_u64(x + w);
}

RL_HOOK_ENTRY(rom, 0x30) { RL_MOD_BIND_(entry, rom, 0x30) rl_return_f64(1.5); }

RL_HOOK_RETURN(rom, 0x20, RL_RET(uint32_t, r)) { RL_MOD_BIND_(return, rom, 0x20, RL_RET(uint32_t, r)) r *= 2; }

TEST(arm32_mod_results_and_arguments_use_r0_to_r3)
{
    rl_ctx *c = boot();
    CHECK_EQ(enable_hooks(), 0);
    CHECK(c != NULL);
    c->r[0] = 10;
    c->r[3] = 0x10005;
    CHECK_EQ(rl_hook_0_entry_rom_0x20(c, NULL), 1);
    CHECK_EQ(c->r[0], 15);
    CHECK_EQ(rl_hook_0_entry_rom_0x30(c, NULL), 1);
    CHECK_EQ(c->r[0], 0);
    CHECK_EQ(c->r[1], 0x3FF80000u);
    c->r[0] = 21;
    CHECK_EQ(rl_hook_0_return_rom_0x20(c, NULL), 0);
    CHECK_EQ(c->r[0], 42);
}

RL_HOOK(rom, 0x40, RL_REG(r0, uint32_t, addr))
{
    RL_MOD_BIND_(at, rom, 0x40, RL_REG(r0, uint32_t, addr))
    rl_put_u32(addr, 0x11223344u);
    rl_put_u8(addr + 4, 0x55);
    rl_put_u16(addr + 6, 0x6677);
    rl_put_f32(addr + 8, 2.0f);
    rl_put_u64(addr + 16, 0x8899AABBCCDDEEFFull);
    char s[8];
    rl_str(addr + 24, s, sizeof s);
    addr = rl_u8(addr) + rl_u16(addr + 6) + (uint32_t)(rl_u64(addr + 16) >> 56) + (uint32_t)rl_f32(addr + 8)
           + (uint32_t)strlen(s) * 1000 + (rl_streq(addr + 24, "hi") ? 100000 : 0) + rl_u32(addr) * 0;
}

TEST(arm32_mod_memory_goes_through_the_bus_hooks)
{
    rl_ctx *c = boot();
    CHECK_EQ(enable_hooks(), 0);
    CHECK(c != NULL);
    memcpy(g_bus + 0x118, "hi", 3);
    c->r[0] = 0x100;
    rl_hook_0_at_rom_0x40(c, NULL);
    CHECK_EQ(g_bus[0x100], 0x44);
    CHECK_EQ(g_bus[0x103], 0x11);
    CHECK_EQ(g_bus[0x104], 0x55);
    CHECK_EQ(g_bus[0x106], 0x77);
    CHECK_EQ(g_bus[0x107], 0x66);
    CHECK_EQ(g_bus[0x117], 0x88);
    CHECK_EQ(c->r[0], 0x44 + 0x6677 + 0x88 + 2 + 2000 + 100000);
}

RL_HOOK(rom, 0x50, RL_REG(r8, uint32_t, out))
{
    RL_MOD_BIND_(at, rom, 0x50, RL_REG(r8, uint32_t, out))
    uint64_t top = rl_stack_alloc(32);
    out = rl_call(0x08000100u, 1, 2, 3, 4) + rl_call(0x08000100u | 1u, 10) * 100000u + (uint32_t)top;
}

TEST(arm32_rl_call_runs_a_guest_function_and_restores_every_register)
{
    rl_ctx *c = boot();
    CHECK_EQ(enable_hooks(), 0);
    CHECK(c != NULL);
    for (unsigned i = 0; i < 15; i++)
        c->r[i] = 0x1000u + i;
    c->r[13] = 0x2000;
    c->r[14] = 0x08000444u;
    c->n = 0;
    c->z = 1;
    c->c = 0;
    c->v = 0;
    c->t = 0;
    uint32_t before[15];
    memcpy(before, c->r, sizeof before);
    rl_hook_0_at_rom_0x50(c, NULL);
    uint32_t top = (0x2000u - 32u) & ~15u;
    CHECK_EQ(c->r[8], (1u + 2 + 3 + 4) + 0u + (10u + 1u + 1000u) * 100000u + top);
    for (unsigned i = 0; i < 15; i++)
        if (i != 8)
            CHECK_EQ(c->r[i], before[i]);
    CHECK_EQ(c->n, 0);
    CHECK_EQ(c->z, 1);
    CHECK_EQ(c->c, 0);
    CHECK_EQ(c->v, 0);
    CHECK_EQ(c->t, 0);
    CHECK_EQ(c->depth, 0);
}

RL_HOOK(rom, 0x60, RL_REG(r8, uint32_t, result), RL_REG(r9, uint32_t, nonlocal))
{
    RL_MOD_BIND_(at, rom, 0x60, RL_REG(r8, uint32_t, result), RL_REG(r9, uint32_t, nonlocal))
    result = rl_call(0x08000200u, nonlocal);
}

TEST(arm32_rl_call_pop_pc_after_context_restore)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(enable_hooks(), 0);
    rl_arm32_call(c, 0x08000500u);
    c->r[13] = 0x800;
    c->r[14] = 0x08000500u;
    for (unsigned i = 0; i < 2; i++) {
        c->r[9] = i;
        c->r[8] = 0;
        rl_hook_0_at_rom_0x60(c, NULL);
        CHECK_EQ(c->r[8], 0x800);
        CHECK_EQ(c->r[13], 0x800);
        CHECK_EQ(c->r[14], 0x08000500u);
        CHECK_EQ(c->depth, 1);
        CHECK_EQ(c->shadow[0], 0x08000500u);
        CHECK_EQ(c->pend.kind, RL_PEND_NONE);
    }
}

TEST(arm32_bl_pop_pc_after_context_restore)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->r[13] = 0x800;
    c->r[0] = 1;
    CHECK_EQ(rl_arm32_run(c, NULL, 0x08000400u), RL_OK);
    CHECK_EQ(c->r[13], 0x800);
    CHECK_EQ(c->r[14], 0x08000210u);
    CHECK_EQ(c->r[1], 0);
    CHECK_EQ(c->r[2], 1);
    CHECK_EQ(c->depth, 0);
    CHECK_EQ(c->pend.kind, RL_PEND_NONE);
}

static uint32_t hook_exit_code;

static void hook_exit(uint32_t code) { hook_exit_code = code; }

TEST(arm32_rl_call_preserves_the_guest_stop_report)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "arm32-report-XXXXXX"));
    rl_report_set_dir(dir.path);
    rl_set_exit_hook(hook_exit);
    rl_arm32_hook_call(c, 0x08000600u, 0x800, NULL, 0);
    rl_set_exit_hook(NULL);
    CHECK_EQ(hook_exit_code, RL_EXIT_SOFTWARE);
    DIR *d = opendir(dir.path);
    CHECK(d != NULL);
    unsigned reports = 0;
    for (struct dirent *e; (e = readdir(d));)
        if (strncmp(e->d_name, "relift-stop-", 12) == 0)
            reports++;
    closedir(d);
    CHECK_EQ(reports, 1);
}

TEST(arm32_rl_call_forwards_an_explicit_process_exit)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_set_exit_hook(hook_exit);
    rl_arm32_hook_call(c, 0x08000500u, 0x800, NULL, 0);
    rl_set_exit_hook(NULL);
    CHECK_EQ(hook_exit_code, 37);
    CHECK_EQ(c->pend.kind, RL_PEND_NONE);
}
