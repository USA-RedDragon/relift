/**
 * @file test_x64_windows.c
 * @brief Lifted code's dispatch under code windows (RL_CODE_WINDOWS, relift/abi_core.h): rl_find and rl_lookup reach
 * functions far apart in a 47-bit space through the compact table, and miss outside every window and for an address
 * at or above 2^47.
 */
#define RL_CODE_WINDOWS 1
#include "x64.h"
#include "runner.h"

static const rl_guest_desc win_guest = {
    .name = "x64-windows",
    .page_size = 0x1000,
    .address_bits = 47,
    .tick_hz = 1000000000,
};

static uint64_t w_low(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[0] = 1;
    return RL_OK;
}

static uint64_t w_cache(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[0] = 2;
    return RL_OK;
}

TEST(x64_lifted_dispatch_reaches_code_far_apart_through_code_windows)
{
    rl_units_reset();
    CHECK_EQ(rl_core_init(&win_guest, rl_x64_cpu()), 0);
    static const uint64_t ranges[] = { 0x100003f50ull, 0x100004000ull, 0x7ffd1a2b3c00ull, 0x7ffd1a2b3d00ull };
    CHECK_EQ(rl_dispatch_windows(ranges, 2), 0);
    static const rl_fn_entry e[] = { { 0x100003f50ull, 1, 0, w_low }, { 0x7ffd1a2b3c40ull, 1, 0, w_cache } };
    rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 2;
    u.fns = e;
    u.name = "windows";
    const rl_unit *list[] = { &u };
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    CHECK_EQ(c->disp_count, 2ull << RL_CODE_WIN_SHIFT);
    CHECK(rl_find(c, 0x100003f50ull) == w_low);
    CHECK(rl_find(c, 0x7ffd1a2b3c40ull) == w_cache);
    CHECK(rl_find(c, 0x7ffd1a2b3c41ull) == NULL);
    CHECK(rl_find(c, 0x7ffc1a2b3c40ull) == NULL);
    CHECK(rl_find(c, 0x8000000003f50ull) == NULL);
    CHECK(rl_find(c, 0xffff7ffd1a2b3c40ull) == NULL);
    CHECK(rl_lookup(c, 0x7ffd1a2b3c40ull)(c, NULL) == RL_OK);
    CHECK_EQ(c->r[0], 2);
    CHECK(rl_lookup(c, 0x7ffe00000000ull) == rl_dispatch_miss);
    rl_thread_free(t);
    rl_units_reset();
}
