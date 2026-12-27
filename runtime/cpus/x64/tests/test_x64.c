/**
 * @file test_x64.c
 * @brief The x86-64 CPU layer over the core with hand-written lifted
 * functions shaped like the emitter's: the context layout, calls and returns
 * through the guest stack with the return check, a host entry
 * (rl_call_guest), SYSCALL's trap with RCX and R11, the RFLAGS, FXSAVE and
 * YMM forms of the context and the string instructions. This binary links
 * the core and the x64 layer only.
 */
#include "x64.h"
#include <relift/x64/native.h>
#include "runner.h"

#include <string.h>

static const rl_guest_desc test_guest = {
    .name = "x64-test",
    .page_size = 0x1000,
    .address_bits = 47,
    .tick_hz = 1000000000,
};

/** @brief The address the tests' stacks start at. */
#define STACK 0x00008000u

/** @brief The tests' guest memory. */
static uint8_t g_mem[0x10000];

static uint8_t *t_guest(void) { return g_mem; }

static uint64_t pop64(rl_ctx *c, uint8_t *mem)
{
    uint64_t v = rl_ld64(mem, c->r[4]);
    c->r[4] += 8;
    return v;
}

static void push64(rl_ctx *c, uint8_t *mem, uint64_t v)
{
    c->r[4] -= 8;
    rl_st64(mem, c->r[4], v);
}

/** @brief 0x1000: `inc r9; ret`. */
static uint64_t leaf(rl_ctx *c, uint8_t *mem)
{
    c->r[9] += 1;
    return pop64(c, mem);
}

/** @brief 0x1100: `call 0x1000; call 0x1000; ret`, with the return check after each call. */
static uint64_t caller(rl_ctx *c, uint8_t *mem)
{
    push64(c, mem, 0x1105);
    uint64_t rc = rl_indirect(c, 0x1000)(c, mem);
    if (RL_UNLIKELY(rc != 0x1105))
        return rl_x64_ret_elsewhere(c, rc, 0x1100);
    push64(c, mem, 0x110A);
    rc = rl_indirect(c, 0x1000)(c, mem);
    if (RL_UNLIKELY(rc != 0x110A))
        return rl_x64_ret_elsewhere(c, rc, 0x1105);
    return pop64(c, mem);
}

/** @brief 0x1200: pops its return address and jumps to 0x1300. */
static uint64_t liar(rl_ctx *c, uint8_t *mem)
{
    (void)pop64(c, mem);
    push64(c, mem, 0x1300);
    return pop64(c, mem);
}

/** @brief 0x1280: `call 0x1200`, expecting to come back to 0x1285. */
static uint64_t fooled(rl_ctx *c, uint8_t *mem)
{
    push64(c, mem, 0x1285);
    uint64_t rc = rl_indirect(c, 0x1200)(c, mem);
    if (RL_UNLIKELY(rc != 0x1285))
        return rl_x64_ret_elsewhere(c, rc, 0x1280);
    return rl_guest_fatal(c, "test", "came back to a call the guest left");
}

/** @brief 0x1300: where the liar went: `mov ecx, 0x5a; ret` to the host entry's return address. */
static uint64_t landing(rl_ctx *c, uint8_t *mem)
{
    c->r[1] = 0x5A;
    return pop64(c, mem);
}

/** @brief 0x1600: `exit` of the thread (a system call that ends it). */
static uint64_t thread_exit(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return (uint64_t)rl_pend_exit_thread(c);
}

static int traps;

/** @brief 0x1400: `syscall` then `ret` (the trap's RIP is 0x1402). */
static uint64_t syscall_fn(rl_ctx *c, uint8_t *mem)
{
    rl_x64_eip(c, 0x1402);
    if (rl_x64_trap(c, mem, RL_X64_TRAP_SYSCALL) != RL_OK)
        return RL_PENDING;
    return pop64(c, mem);
}

static int trap_hook(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    traps++;
    if (code == RL_X64_TRAP_SYSCALL && c->pc == 0x1402 && c->r[1] == 0x1402 && c->r[11] == 0x203)
        c->r[0] = 0x1234;
    return RL_OK;
}

static uint64_t wrong_stack(rl_ctx *c, uint8_t *mem)
{
    return rl_ld64(mem, c->r[4]);
}

static bool write_return(uint64_t addr, const void *bytes, size_t size)
{
    if (addr != STACK - 8 || size != 8)
        return false;
    memcpy(g_mem + addr, bytes, size);
    return true;
}

static const rl_fn_entry fns[] = {
    {0x1000, 4, 0, leaf},   {0x1100, 11, 0, caller},  {0x1200, 8, 0, liar},
    {0x1280, 5, 0, fooled}, {0x1300, 6, 0, landing},  {0x1400, 3, 0, syscall_fn},
    {0x1600, 2, 0, thread_exit}, {0x1700, 1, 0, wrong_stack},
};

static rl_ctx *boot(void)
{
    if (rl_core_init(&test_guest, rl_x64_cpu()) != 0)
        return NULL;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "x64-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register(list, 1) != 0)
        return NULL;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    t->ctx->r[4] = STACK;
    traps = 0;
    rl_x64_set_trap_hook(trap_hook);
    return t->ctx;
}

/** @brief Pushes the host entry's return address, as a caller of rl_call_guest does. */
static void enter(rl_ctx *c, uint64_t ra) { push64(c, t_guest(), ra); }

TEST(x64_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_x64_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->common_offset, offsetof(rl_ctx, pend));
    CHECK_EQ(d->time_offset, offsetof(rl_ctx, time));
    CHECK_EQ(d->code_shift, 0);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(c->mxcsr, 0x1F80);
    CHECK_EQ(c->fcw, 0x037F);
    CHECK_EQ(c->ftw, 0xFFFF);
    rl_x64_regs r;
    rl_x64_regs_get(c, &r);
    CHECK_EQ(r.rflags, 0x202);
    CHECK_EQ(r.cs, 0x33);
    CHECK_EQ(r.ss, 0x2B);
}

TEST(x64_calls_return_through_the_guest_stack)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    enter(c, 0x7FFF00009000ull);
    CHECK_EQ(rl_x64_call_guest(c, t_guest(), 0x1100), RL_OK);
    CHECK_EQ(c->r[9], 2);
    CHECK_EQ(c->r[4], STACK);
    CHECK_EQ(c->pc, 0x7FFF00009000ull);
}

TEST(x64_native_leaf_refuses_a_different_return_address)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->pc = 0x1105;
    CHECK_EQ(rl_x64_native_leaf(c, g_mem, 0x1200, write_return), -1);
    CHECK_EQ(c->r[4], STACK);
    CHECK_EQ(rl_ld64(g_mem, STACK - 8), 0x1300);
}

TEST(x64_native_leaf_refuses_an_unpopped_slot)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->pc = 0x1105;
    CHECK_EQ(rl_x64_native_leaf(c, g_mem, 0x1700, write_return), -1);
    CHECK_EQ(c->r[4], STACK - 8);
    CHECK_EQ(rl_ld64(g_mem, STACK - 8), 0x1105);
}

TEST(x64_native_leaf_propagates_pending_without_resuming)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->pc = 0x1105;
    CHECK_EQ(rl_x64_native_leaf(c, g_mem, 0x1600, write_return), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_THREAD);
    CHECK_EQ(c->r[4], STACK - 8);
    CHECK_EQ(c->pc, 0x1600);
}

TEST(x64_native_twice_matches_the_lifted_context)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_ctx reference = *c;
    const uint64_t returns[] = {0x1105, 0x110a};
    for (unsigned i = 0; i < 2; ++i) {
        push64(&reference, g_mem, returns[i]);
        reference.pc = rl_indirect(&reference, 0x1000)(&reference, g_mem);
        memset(g_mem + STACK - 8, 0, 8);
        c->pc = returns[i];
        CHECK_EQ(rl_x64_native_leaf(c, g_mem, 0x1000, write_return), RL_OK);
        CHECK_EQ(rl_ld64(g_mem, STACK - 8), returns[i]);
        CHECK(!memcmp(&reference, c, sizeof reference));
    }
    CHECK_EQ(c->r[9], 2);
}

TEST(x64_a_return_elsewhere_goes_on_through_dispatch)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    enter(c, 0x9000);
    CHECK_EQ(rl_call_guest(c, t_guest(), 0x1280), RL_OK);
    CHECK_EQ(c->r[1], 0x5A);
    CHECK_EQ(c->r[4], STACK);
}

TEST(x64_syscall_gives_rcx_and_r11_before_the_guest_layer)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->cf = 1;
    enter(c, 0x9000);
    CHECK_EQ(rl_call_guest(c, t_guest(), 0x1400), RL_OK);
    CHECK_EQ(traps, 1);
    CHECK_EQ(c->r[0], 0x1234);
    CHECK_EQ(c->r[1], 0x1402);
    CHECK_EQ(c->r[11], 0x203);
}

TEST(x64_regs_round_trip)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_x64_regs r;
    rl_x64_regs_get(c, &r);
    r.r[RL_X64_RAX] = 1;
    r.r[RL_X64_R15] = 0x8000000000000001ull;
    r.rip = 0x7FFF00004000ull;
    r.rflags = 0x00244ED7u;
    r.fs_base = 0x7FFF00007000ull;
    rl_x64_regs_set(c, &r);
    rl_x64_regs q;
    rl_x64_regs_get(c, &q);
    CHECK(memcmp(&r, &q, sizeof r) == 0);
    CHECK_EQ(c->fs_base, 0x7FFF00007000ull);
    CHECK_EQ(c->pc, 0x7FFF00004000ull);
    CHECK_EQ(c->df, 1);
    CHECK_EQ(c->id, 1);
    CHECK_EQ(c->seg[4], r.fs);
}

TEST(x64_fxsave_and_ymm_images_carry_sixteen_registers)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->xmm[15] = (rl_u128)0x1122334455667788ull << 64 | 0x99;
    c->ymmh[15] = 0x42;
    c->fip = 0x7FFF00001234ull;
    uint8_t fx[512];
    rl_x64_fx_get(c, fx);
    CHECK_EQ(fx[160 + 16 * 15], 0x99);
    CHECK_EQ(fx[8 + 5], 0x7F);
    CHECK_EQ(fx[24], 0x80);
    memset(c->xmm, 0, sizeof c->xmm);
    c->fip = 0;
    rl_x64_fx_set(c, fx);
    CHECK_EQ((uint64_t)c->xmm[15], 0x99);
    CHECK_EQ(c->fip, 0x7FFF00001234ull);
    CHECK_EQ(c->ftw, 0xFFFF);
    uint8_t y[256];
    rl_x64_ymmh_get(c, y);
    CHECK_EQ(y[240], 0x42);
    y[240] = 0x43;
    rl_x64_ymmh_set(c, y);
    CHECK_EQ((uint64_t)c->ymmh[15], 0x43);
}

TEST(x64_strings_move_quadwords_and_stop_compares)
{
    uint8_t *mem = t_guest();
    for (unsigned i = 0; i < 32; i++)
        mem[0x2000 + i] = (uint8_t)i;
    CHECK_EQ(rl_x64_str(mem, 0 | 1u << 4 | 8u << 8, 0x2000, 0x3000, 4, 0, 0), 4);
    CHECK(memcmp(mem + 0x3000, mem + 0x2000, 32) == 0);
    mem[0x3010] = 0xFF;
    CHECK_EQ(rl_x64_str(mem, 3 | 1u << 4 | 8u << 8, 0x2000, 0x3000, 4, 0, 0), 3);
    CHECK_EQ(rl_x64_strv(mem, 3 | 1u << 4 | 8u << 8, 0x2000, 0x3000, 3, 0, 0) & 0x40u, 0);
    CHECK_EQ(rl_x64_strv(mem, 2 | 4u << 8, 0x2004, 0, 1, 0xFFFFFFFF00000000ull, 0), 0x07060504ull);
    CHECK_EQ(rl_x64_strv(mem, 2 | 1u << 8, 0x2004, 0, 1, 0xFFFFFFFF00000000ull, 0), 0xFFFFFFFF00000004ull);
}

TEST(x64_address_bits_are_kept)
{
    rl_x64_set_address_bits(47);
    CHECK_EQ(rl_x64_address_bits(), 47);
    rl_x64_set_address_bits(70);
    CHECK_EQ(rl_x64_address_bits(), 64);
    rl_x64_set_address_bits(47);
    CHECK_EQ(rl_x64_xcr0() & RL_X64_XF_SSE, RL_X64_XF_SSE);
}

TEST(x64_cpuid_answers_the_ia32_cpu_plus_long_mode)
{
    uint32_t edx1 = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26);
    CHECK(rl_x86_cpuid(0x80000000u, 0, 0, edx1, 0) >= 0x80000001u);
    uint32_t ext = rl_x86_cpuid(0x80000001u, 0, 3, edx1, 0);
    CHECK_EQ(ext & ((1u << 11) | (1u << 29)), (1u << 11) | (1u << 29));
    CHECK_EQ(ext & ~((1u << 11) | (1u << 29)) & ~edx1, 0);
    CHECK_EQ(rl_x86_cpuid(1, 0, 3, edx1, 0) & ~edx1, 0);
    CHECK_EQ(rl_x86_cpuid(7, 0, 1, edx1, 0), 0);
    CHECK_EQ(rl_x86_cpuid(0, 0, 0, edx1, 0) != 0, 1);
}

TEST(x64_links_the_x87_arithmetic_of_the_ia32_layer)
{
    rl_u128 one = rl_x86_f80_from_int32(1, RL_X64_FCW_DEFAULT);
    rl_u128 two = rl_x86_f80_add(one, one, RL_X64_FCW_DEFAULT);
    CHECK_EQ((uint64_t)(one >> 64) & 0xffff, 0x3fff);
    CHECK_EQ((uint64_t)(two >> 64) & 0xffff, 0x4000);
    CHECK_EQ((uint64_t)two, 0x8000000000000000ull);
}

TEST(x64_cas128_swaps_16_bytes_only_when_they_match)
{
    static uint8_t mem[64] __attribute__((aligned(16)));
    rl_u128 old = ((rl_u128)0x1122334455667788ull << 64) | 0x99aabbccddeeff00ull;
    rl_u128 v = ((rl_u128)0x0102030405060708ull << 64) | 0x090a0b0c0d0e0f10ull;
    memcpy(mem + 16, &old, 16);
    CHECK(rl_cas128(mem, 16, old + 1, v, RL_ORD_SC) == old);
    CHECK(memcmp(mem + 16, &old, 16) == 0);
    CHECK(rl_cas128(mem, 16, old, v, RL_ORD_SC) == old);
    CHECK(memcmp(mem + 16, &v, 16) == 0);
    CHECK(mem[15] == 0 && mem[32] == 0);
}

TEST(x64_a_thread_start_has_no_return_address)
{
    // A new thread's stack top holds a stale word (here 0x1300, as a reused Go stack holds old return addresses), and
    // 0x1280 gets to 0x1300 through dispatch: a thread start is not a call, so that is no return; the thread runs on
    // (0x1300 twice, then its exit).
    rl_ctx *c = boot();
    CHECK(c != NULL);
    push64(c, t_guest(), 0x1600);
    push64(c, t_guest(), 0x1300);
    CHECK_EQ(rl_x64_start_guest(c, t_guest(), 0x1280), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_THREAD);
    CHECK_EQ(c->r[1], 0x5A);
    CHECK_EQ(c->entry_set, 0);
}

TEST(x64_ordered_loads_and_stores_round_trip_at_every_size_and_alignment)
{
    for (unsigned size = 1; size <= 8; size <<= 1) {
        for (unsigned off = 0; off < 8; off++) {
            uint32_t a = 0x3000 + off;
            uint64_t v = 0x1122334455667788ull >> (64 - 8 * size);
            memset(g_mem + 0x3000, 0xEE, 32);
            rl_stlr(g_mem, a, size, v);
            CHECK_EQ(rl_ldar(g_mem, a, size), v);
            CHECK_EQ(rl_ldapr(g_mem, a, size), v);
            CHECK_EQ(g_mem[a + size], 0xEE);
        }
    }
    rl_stlr(g_mem, 0x3100, 4, 0xAABBCCDDu);
    CHECK_EQ(rl_ld32(g_mem, 0x3100), 0xAABBCCDDu);
    CHECK_EQ(g_mem[0x3100], 0xDD);
    CHECK_EQ(rl_ldar(g_mem, 0x3101, 2), 0xBBCCu);
}
