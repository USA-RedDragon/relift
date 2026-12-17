/**
 * @file test_ppc.c
 * @brief The PowerPC CPU layer over the core with hand-written lifted
 * functions shaped like the emitter's: the context layout, calls through LR
 * with the return check, a host entry (rl_call_guest), a return elsewhere,
 * traps and guard slow paths through the guest hook, the time base hook,
 * the reservation of lwarx and stwcx., the CR and XER forms and the FP
 * core's entry. This binary links the core and the ppc layer only.
 */
#include "ppc.h"
#include "runner.h"

static const rl_guest_desc test_guest = {
    .name = "ppc-test",
    .page_size = 0x1000,
    .address_bits = 32,
    .tick_hz = 1000000000,
};

/** @brief The tests' guest memory. */
static uint8_t g_mem[0x10000];

static uint8_t *t_guest(void) { return g_mem; }

/** @brief 0x1000: `addi r3, r3, 1; blr`. */
static uint64_t leaf(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[3] += 1;
    return c->lr;
}

/** @brief 0x1100: `mflr r0; bl 0x1000; bl 0x1000; mtlr r0; blr`, with the return check after each call. */
static uint64_t caller(rl_ctx *c, uint8_t *mem)
{
    c->r[0] = c->lr;
    c->lr = 0x1108;
    uint64_t rc = rl_indirect(c, 0x1000)(c, mem);
    if (RL_UNLIKELY(rc != 0x1108))
        return rl_ppc_ret_elsewhere(c, rc, 0x1104);
    c->lr = 0x110C;
    rc = rl_indirect(c, 0x1000)(c, mem);
    if (RL_UNLIKELY(rc != 0x110C))
        return rl_ppc_ret_elsewhere(c, rc, 0x1108);
    c->lr = c->r[0];
    return c->lr;
}

/** @brief 0x1200: `lis r9, 0; ori r9, r9, 0x1300; mtlr r9; blr`: returns to 0x1300, not to its caller. */
static uint64_t liar(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->lr = 0x1300;
    return c->lr;
}

/** @brief 0x1280: `mflr r31; bl 0x1200`, expecting to come back to 0x1288. */
static uint64_t fooled(rl_ctx *c, uint8_t *mem)
{
    c->r[31] = c->lr;
    c->lr = 0x1288;
    uint64_t rc = rl_indirect(c, 0x1200)(c, mem);
    if (RL_UNLIKELY(rc != 0x1288))
        return rl_ppc_ret_elsewhere(c, rc, 0x1284);
    return rl_guest_fatal(c, "test", "came back to a call the guest left");
}

/** @brief 0x1300: where the liar went: `li r4, 0x5a; mtlr r31; blr` to the host entry's return address. */
static uint64_t landing(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[4] = 0x5A;
    c->lr = c->r[31];
    return c->lr;
}

static int traps;
static uint32_t last_code, last_insn;
static uint64_t last_pc;

/** @brief 0x1400: `li r0, 1; sc; blr` (the trap's pc is 0x1408). */
static uint64_t sc_fn(rl_ctx *c, uint8_t *mem)
{
    c->r[0] = 1;
    c->pc = 0x1408;
    if (rl_ppc_trap(c, mem, RL_PPC_TRAP_SC) != RL_OK)
        return RL_PENDING;
    return c->lr;
}

/** @brief 0x1500: `tweq r3, r3` whose condition holds, then `blr`. */
static uint64_t trap_fn(rl_ctx *c, uint8_t *mem)
{
    if (rl_ppc_guard_trap(c, mem, RL_PPC_TRAP_PROGRAM, 0x1500, 0x7C831808u) != RL_OK)
        return RL_PENDING;
    return c->lr;
}

static int trap_hook(rl_ctx *c, uint8_t *mem, uint32_t code, uint32_t insn)
{
    (void)mem;
    traps++;
    last_code = code;
    last_insn = insn;
    last_pc = c->pc;
    if (code == RL_PPC_TRAP_SC)
        c->r[3] = 0x1234;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x1000, 8, 0, leaf},     {0x1100, 20, 0, caller},  {0x1200, 16, 0, liar},
    {0x1280, 8, 0, fooled},   {0x1300, 12, 0, landing}, {0x1400, 12, 0, sc_fn},
    {0x1500, 8, 0, trap_fn},
};

static rl_ctx *boot(void)
{
    if (rl_core_init(&test_guest, rl_ppc_cpu()) != 0)
        return NULL;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "ppc-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register(list, 1) != 0)
        return NULL;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    traps = 0;
    rl_ppc_set_trap_hook(trap_hook);
    rl_ppc_set_timebase_hook(NULL);
    return t->ctx;
}

TEST(ppc_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_ppc_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->common_offset, offsetof(rl_ctx, pend));
    CHECK_EQ(d->time_offset, offsetof(rl_ctx, time));
    CHECK_EQ(d->code_shift, 2);
    CHECK(d->big_endian);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(c->fpscr, 0);
    c->lr = 0x1234;
    CHECK_EQ(d->call_site(c), 0x1230);
}

TEST(ppc_calls_return_through_lr)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->lr = 0x9000;
    c->r[3] = 0;
    CHECK_EQ(rl_call_guest(c, t_guest(), 0x1100), RL_OK);
    CHECK_EQ(c->r[3], 2);
    CHECK_EQ(c->lr, 0x9000);
    CHECK_EQ(c->pc, 0x9000);
    CHECK_EQ(c->entry_set, 0);
}

TEST(ppc_a_return_elsewhere_goes_on_through_dispatch)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t before = rl_ppc_get_stats()->elsewhere;
    c->lr = 0x9000;
    CHECK_EQ(rl_call_guest(c, t_guest(), 0x1280), RL_OK);
    CHECK_EQ(c->r[4], 0x5A);
    CHECK_EQ(c->pc, 0x9000);
    CHECK_EQ(rl_ppc_get_stats()->elsewhere, before + 1);
}

TEST(ppc_sc_and_trap_instructions_reach_the_guest_hook)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->lr = 0x9000;
    rl_ldx(&c->excl, t_guest(), 0x2000, 4, RL_ORD_SC);
    CHECK_EQ(rl_call_guest(c, t_guest(), 0x1400), RL_OK);
    CHECK_EQ(traps, 1);
    CHECK_EQ(last_code, RL_PPC_TRAP_SC);
    CHECK_EQ(last_pc, 0x1408);
    CHECK_EQ(c->r[3], 0x1234);
    CHECK_EQ(c->excl.size, 0);
    c->lr = 0x9000;
    CHECK_EQ(rl_call_guest(c, t_guest(), 0x1500), RL_OK);
    CHECK_EQ(traps, 2);
    CHECK_EQ(last_code, RL_PPC_TRAP_PROGRAM);
    CHECK_EQ(last_pc, 0x1500);
    CHECK_EQ(last_insn, 0x7C831808u);
}

static uint64_t fixed_tb(rl_ctx *c)
{
    (void)c;
    return 0x123456789ull;
}

TEST(ppc_the_time_base_comes_from_the_guest_layer_or_the_guest_clock)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_ppc_set_timebase_hz(512000000u);
    uint64_t a = rl_ppc_timebase(c);
    uint64_t b = rl_ppc_timebase(c);
    CHECK(b >= a);
    rl_ppc_set_timebase_hook(fixed_tb);
    CHECK_EQ(rl_ppc_timebase(c), 0x123456789ull);
    rl_ppc_set_timebase_hook(NULL);
}

TEST(ppc_a_conditional_store_fails_after_another_store_to_the_granule)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = t_guest();
    rl_excl other = { 0 };
    rl_st32(mem, 0x2000, 5);
    CHECK_EQ(rl_ldx(&c->excl, mem, 0x2000, 4, RL_ORD_SC), 5);
    CHECK_EQ(rl_stx(&c->excl, mem, 0x2000, 4, 6, RL_ORD_SC), 0);
    CHECK_EQ(rl_ld32(mem, 0x2000), 6);
    CHECK_EQ(rl_stx(&c->excl, mem, 0x2000, 4, 7, RL_ORD_SC), 1);
    CHECK_EQ(rl_ld32(mem, 0x2000), 6);
    CHECK_EQ(rl_ldx(&c->excl, mem, 0x2000, 4, RL_ORD_SC), 6);
    CHECK_EQ(rl_ldx(&other, mem, 0x2004, 4, RL_ORD_SC), 0);
    CHECK_EQ(rl_stx(&other, mem, 0x2004, 4, 1, RL_ORD_SC), 0);
    CHECK_EQ(rl_stx(&c->excl, mem, 0x2000, 4, 8, RL_ORD_SC), 1);
    CHECK_EQ(rl_ldx(&c->excl, mem, 0x2000, 8, RL_ORD_PLAIN), rl_ld64(mem, 0x2000));
    rl_clrex(&c->excl);
    CHECK_EQ(rl_stx(&c->excl, mem, 0x2000, 8, 0, RL_ORD_SC), 1);
}

TEST(ppc_cr_and_xer_round_trip)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_ppc_set_cr(c, 0x8000000Au);
    CHECK_EQ(c->cr[0], 1);
    CHECK_EQ(c->cr[28], 1);
    CHECK_EQ(c->cr[30], 1);
    CHECK_EQ(c->cr[31], 0);
    CHECK_EQ(rl_ppc_cr(c), 0x8000000Au);
    rl_ppc_set_xer(c, 0xA0000013u);
    CHECK_EQ(c->so, 1);
    CHECK_EQ(c->ov, 0);
    CHECK_EQ(c->ca, 1);
    CHECK_EQ(c->xerbc, 0x13);
    CHECK_EQ(rl_ppc_xer(c), 0xA0000013u);
}

TEST(ppc_integer_conversions_keep_the_sign_and_discarded_fraction_flags)
{
    for (unsigned ctl = 0; ctl < 128; ctl++) {
        rl_u128 x = rl_ppc_fcore(10, 0, (uint64_t)-32767, 0, ctl);
        CHECK_EQ((uint64_t)x, 0xC0DFFFC000000000ull);
        CHECK_EQ((uint64_t)(x >> 64), 0u);
    }
    /* Truncate -3.5, -3, the smallest subnormal and -0. */
    const uint64_t inputs[] = {0xC00C000000000000ull, 0xC008000000000000ull, 1, 0x8000000000000000ull};
    for (unsigned i = 0; i < 4; i++) {
        rl_u128 x = rl_ppc_fcore(8, 0, inputs[i], 0, 1);
        CHECK_EQ((uint64_t)x, i < 2 ? (uint64_t)-3 : 0);
        CHECK_EQ((uint64_t)(x >> 64), i % 2 == 0 ? 1u : 0u);
    }
}

TEST(ppc_dequantization_matches_the_full_core_including_flags)
{
    for (int i = -32768; i <= 65535; i++) {
        uint64_t b = (uint64_t)i;
        CHECK(rl_ppc_fcore_inline(10, 0, b, 0, 0) == rl_ppc_fcore(10, 0, b, 0, 0));
    }
    const uint64_t inputs[] = {INT32_MAX, (uint64_t)INT32_MIN, UINT64_C(1) << 31, (uint64_t)INT32_MIN - 1, INT64_MAX};
    for (unsigned i = 0; i < sizeof inputs / sizeof inputs[0]; i++)
        for (unsigned ctl = 0; ctl < 128; ctl++)
            CHECK(rl_ppc_fcore_inline(10, 0, inputs[i], 0, ctl) == rl_ppc_fcore(10, 0, inputs[i], 0, ctl));
}

TEST(ppc_the_fp_core_adds_and_reports_inexact)
{
    rl_u128 r = rl_ppc_fcore(0, 0x3FF0000000000000ull, 0x3FF0000000000000ull, 0, 0);
    CHECK_EQ((uint64_t)r, 0x4000000000000000ull);
    CHECK_EQ((uint64_t)(r >> 64), 0);
    r = rl_ppc_fcore(0, 0x3FF0000000000000ull, 0x3CA0000000000000ull, 0, 0);
    CHECK_EQ((uint64_t)r, 0x3FF0000000000000ull);
    CHECK((uint64_t)(r >> 64) & 1u);
}

TEST(ppc_normal_rounding_keeps_fi_fr_through_ties_and_exponent_carry)
{
    const uint64_t one = UINT64_C(0x3FF0000000000000);
    const uint64_t two = UINT64_C(0x4000000000000000);
    for (unsigned single = 0; single < 2; single++) {
        const uint64_t ulp = UINT64_C(1) << (single ? 29 : 0);
        const uint64_t half = (uint64_t)(single ? 1023 - 24 : 1023 - 53) << 52;
        const uint64_t worst = (uint64_t)(single ? 1023 + 127 : 1023 + 1023) << 52;
        const uint64_t next_overflow = (uint64_t)(single ? 1023 + 128 : 0x7FF) << 52;
        const uint64_t half_overflow = (uint64_t)(single ? 1023 + 127 - 24 : 1023 + 1023 - 53) << 52;
        const unsigned ctl = single * 4;
        rl_u128 r = rl_ppc_fcore(0, one, half, 0, ctl);
        CHECK_EQ((uint64_t)r, one);
        CHECK_EQ((uint64_t)(r >> 64), 1u); /* Tie to even, down. */
        r = rl_ppc_fcore(0, one, half + 1, 0, ctl);
        CHECK_EQ((uint64_t)r, one + ulp);
        CHECK_EQ((uint64_t)(r >> 64), 3u); /* Sticky bit breaks the tie. */
        r = rl_ppc_fcore(0, two - ulp, half, 0, ctl);
        CHECK_EQ((uint64_t)r, two);
        CHECK_EQ((uint64_t)(r >> 64), 3u); /* Tie to even, carrying into the exponent. */
        r = rl_ppc_fcore(0, next_overflow - ulp, half_overflow, 0, ctl);
        CHECK_EQ((uint64_t)r, UINT64_C(0x7FF0000000000000));
        CHECK_EQ((uint64_t)(r >> 64), 7u); /* The final binade can overflow. */
        r = rl_ppc_fcore(0, worst, 0, 0, ctl);
        CHECK_EQ((uint64_t)r, worst);
        CHECK_EQ((uint64_t)(r >> 64), 0u);
    }
}
