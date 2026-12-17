/**
 * @file test_fp_mxcsr.c
 * @brief The MXCSR mode of x86-64 hosts (abi.h, RL_FP_MXCSR): this file is compiled as lifted code built with
 * RL_FP_MXCSR_ENTRY, so its inline operations write no MXCSR and trust the mode the runtime keeps. Known answers against
 * the exact layer (fp.c, integer only) with denormal operands and results under FPCR.FZ on and off; an FPCR write between
 * two operations; a runtime call from lifted code (a host override through dispatch) that computes in host floating point;
 * a bundled mod's switch (an RL_FN_LIFTED override), which is lifted code and keeps the guest's mode;
 * guest code a host call calls back that sets FZ; rl_call_guest's entry; the checks of the runtime entries; and two
 * threads with different FZ.
 */
#define RL_FP_MXCSR_ENTRY 1

#include "arm64.h"
#include "runner.h"

#include <relift/arm64/fp_slow.h>

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__x86_64__)
#include <pthread.h>

static const rl_guest_desc test_guest = {
    .name = "arm64-fp-mxcsr-test",
    .page_size = 0x4000,
    .address_bits = 40,
    .tick_hz = 1000000,
};

static uint64_t g_rng = 0x6a09e667f3bcc909ull;

static uint64_t rnd(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}

/** @brief A single: one in three denormal, the rest with exponents near the smallest normal or one, or special. */
static uint32_t pick_s(void)
{
    static const uint32_t special[] = { 0, 0x80000000u, 0x00000001u, 0x807FFFFFu, 0x00800000u, 0x7F800000u,
                                        0xFF800000u, 0x7FC00000u, 0x7F800001u, 0x3F800000u, 0x007FFFFFu, 0x00400000u };
    uint64_t r = rnd();
    uint32_t sign = (uint32_t)(r >> 63) << 31, mant = (uint32_t)(r >> 8) & 0x7FFFFFu;
    switch (r % 6) {
    case 0: return special[(r >> 40) % (sizeof special / sizeof special[0])];
    case 1:
    case 2: return sign | mant;
    case 3: return sign | (uint32_t)(1 + (r >> 32) % 30) << 23 | mant;
    case 4: return sign | (uint32_t)(0x60 + (r >> 32) % 0x40) << 23 | mant;
    default: return (uint32_t)(r >> 16);
    }
}

static uint64_t pick_d(void)
{
    static const uint64_t special[] = { 0, 0x8000000000000000ull, 1, 0x800FFFFFFFFFFFFFull, 0x0010000000000000ull,
                                        0x7FF0000000000000ull, 0x7FF8000000000000ull, 0x7FF0000000000001ull,
                                        0x3FF0000000000000ull, 0x000FFFFFFFFFFFFFull };
    uint64_t r = rnd(), m = rnd() & 0xFFFFFFFFFFFFFull, sign = (r >> 63) << 63;
    switch (r % 6) {
    case 0: return special[(r >> 40) % (sizeof special / sizeof special[0])];
    case 1:
    case 2: return sign | m;
    case 3: return sign | (1 + (r >> 32) % 60) << 52 | m;
    case 4: return sign | (0x300 + (r >> 32) % 0x200) << 52 | m;
    default: return rnd();
    }
}

/** @brief A double whose single rounding is denormal or at the smallest normal single, or any pick_d. */
static uint64_t pick_narrow(void)
{
    uint64_t r = rnd();
    if (r % 2)
        return pick_d();
    return (r >> 63) << 63 | (uint64_t)(1023 - 127 - (r >> 8) % 30) << 52 | (rnd() & 0xFFFFFFFFFFFFFull);
}

static uint32_t mx_bits(void) { return rl_csr_get() & RL_CSR_FZ; }

/** @brief The differences between the inline operations and the exact layer under fpcr, over n random cases each. */
static uint64_t compare_ops(uint32_t fpcr, uint64_t n)
{
    uint64_t bad = 0;
    for (uint64_t i = 0; i < n; i++) {
        uint32_t a = pick_s(), b = pick_s(), k = pick_s();
        uint64_t x = pick_d(), y = pick_d(), z = pick_d();
        uint64_t got[18], want[18];
        got[0] = rl_fadd32(a, b, fpcr, 0), want[0] = rl_fp32_add(a, b, fpcr, NULL);
        got[1] = rl_fsub32(a, b, fpcr, 0), want[1] = rl_fp32_sub(a, b, fpcr, NULL);
        got[2] = rl_fmul32(a, b, fpcr, 0), want[2] = rl_fp32_mul(a, b, fpcr, NULL);
        got[3] = rl_fdiv32(a, b, fpcr, 0), want[3] = rl_fp32_div(a, b, fpcr, NULL);
        got[4] = rl_fmuladd32(k, a, b, fpcr, 0), want[4] = rl_fp32_muladd(k, a, b, fpcr, NULL);
        got[5] = rl_fsqrt32(a, fpcr, 0), want[5] = rl_fp32_sqrt(a, fpcr, NULL);
        got[6] = rl_fadd64(x, y, fpcr, 0), want[6] = rl_fp64_add(x, y, fpcr, NULL);
        got[7] = rl_fsub64(x, y, fpcr, 0), want[7] = rl_fp64_sub(x, y, fpcr, NULL);
        got[8] = rl_fmul64(x, y, fpcr, 0), want[8] = rl_fp64_mul(x, y, fpcr, NULL);
        got[9] = rl_fdiv64(x, y, fpcr, 0), want[9] = rl_fp64_div(x, y, fpcr, NULL);
        got[10] = rl_fmuladd64(z, x, y, fpcr, 0), want[10] = rl_fp64_muladd(z, x, y, fpcr, NULL);
        got[11] = rl_fsqrt64(x, fpcr, 0), want[11] = rl_fp64_sqrt(x, fpcr, NULL);
        uint64_t w = pick_narrow();
        got[12] = rl_fcvt(a, 32, 64, RL_RM_FPCR, fpcr, 0), want[12] = rl_fp_convert(a, 32, 64, RL_RM_FPCR, fpcr, NULL);
        got[13] = rl_fcvt(w, 64, 32, RL_RM_FPCR, fpcr, 0), want[13] = rl_fp_convert(w, 64, 32, RL_RM_FPCR, fpcr, NULL);
        got[14] = rl_ftoint(a, 32, 32, 0, RL_RM_ZERO, fpcr, 0), want[14] = rl_fp_to_fixed(a, 32, 32, 0, 0, RL_RM_ZERO, fpcr, NULL);
        got[15] = rl_ftoint(x, 64, 64, 1, RL_RM_ZERO, fpcr, 0), want[15] = rl_fp_to_fixed(x, 64, 64, 0, 1, RL_RM_ZERO, fpcr, NULL);
        got[16] = rl_inttof(x, 64, 32, 0, RL_RM_FPCR, fpcr, 0), want[16] = rl_fixed_to_fp(x, 64, 32, 0, 0, RL_RM_FPCR, fpcr, NULL);
        got[17] = rl_inttof(a, 32, 64, 1, RL_RM_FPCR, fpcr, 0), want[17] = rl_fixed_to_fp(a, 32, 64, 0, 1, RL_RM_FPCR, fpcr, NULL);
        for (int j = 0; j < 18; j++)
            if (got[j] != want[j]) {
                if (bad++ < 6)
                    printf("    fpcr 0x%x op %d a=0x%x b=0x%x k=0x%x x=0x%llx y=0x%llx z=0x%llx w=0x%llx: 0x%llx, exact 0x%llx\n",
                           fpcr, j, a, b, k, (unsigned long long)x, (unsigned long long)y, (unsigned long long)z,
                           (unsigned long long)w, (unsigned long long)got[j], (unsigned long long)want[j]);
            }
    }
    return bad;
}

TEST(mxcsr_mode_inline_ops_with_denormals_equal_the_exact_layer_under_fz_on_and_off)
{
    rl_arm64_set_fp_mxcsr(RL_FP_MXCSR_ENTRY_VERSION);
    for (int fz = 0; fz < 2; fz++) {
        uint32_t fpcr = fz ? RL_FPCR_FZ : 0u;
        uint32_t mode = rl_arm64_guest_enter(fpcr);
        CHECK_EQ(mode, 0u);
        CHECK_EQ(mx_bits(), fz ? RL_CSR_FZ : 0u);
        uint64_t bad = compare_ops(fpcr, 300000);
        /* the operations leave the mode as they found it */
        CHECK_EQ(mx_bits(), fz ? RL_CSR_FZ : 0u);
        rl_arm64_host_leave(mode);
        CHECK_EQ(mx_bits(), 0u);
        printf("  FZ %d: %llu differ from the exact layer\n", fz, (unsigned long long)bad);
        CHECK_EQ(bad, 0u);
    }
}

TEST(mxcsr_mode_compares_and_min_max_equal_the_exact_path_with_flushed_inputs)
{
    CHECK_EQ(rl_core_init(&test_guest, rl_arm64_cpu()), 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    rl_arm64_set_fp_mxcsr(RL_FP_MXCSR_ENTRY_VERSION);
    /* fmax fmin fmaxnm fminnm s0, s1, s2; fcmp s1, s2; fcmpe s1, s2 */
    static const uint32_t insn[] = { 0x1E224820u, 0x1E225820u, 0x1E226820u, 0x1E227820u, 0x1E222020u, 0x1E222030u };
    uint64_t bad = 0;
    uint32_t mode = rl_arm64_guest_enter(RL_FPCR_FZ);
    for (uint64_t n = 0; n < 100000; n++) {
        uint32_t a = pick_s(), b = pick_s();
        for (int k = 0; k < 6; k++) {
            uint32_t res[2], nzcv[2];
            for (int ref = 0; ref < 2; ref++) {
                c->fpcr = ref ? 0u : RL_FPCR_FZ;
                c->v[0].q = c->v[1].q = c->v[2].q = 0;
                /* the reference: the same operation on the inputs A64's FZ flushes, with FPCR zero */
                c->v[1].s[0] = ref && (a & 0x7F800000u) == 0 ? a & 0x80000000u : a;
                c->v[2].s[0] = ref && (b & 0x7F800000u) == 0 ? b & 0x80000000u : b;
                CHECK_EQ(rl_fp_slow(c, rl_mem_base(), 0x10000, insn[k]), RL_OK);
                res[ref] = c->v[0].s[0];
                nzcv[ref] = rl_nzcv(c);
            }
            bad += res[0] != res[1] || nzcv[0] != nzcv[1];
        }
    }
    CHECK_EQ(mx_bits(), RL_CSR_FZ);
    rl_arm64_host_leave(mode);
    CHECK_EQ(bad, 0u);
}

/** @brief Lifted code as the emitter writes it around MSR FPCR: FZ on, one multiply, FZ off, the same multiply. */
__attribute__((noinline)) static void toggled(uint32_t a, uint32_t b, uint32_t *on, uint32_t *off, uint32_t *sum_on,
                                              uint32_t *sum_off)
{
    uint32_t r68 = RL_FPCR_FZ;
    rl_msr_fpcr_mode(r68);
    *on = rl_fmul32(a, b, r68, 0);
    *sum_on = rl_fadd32(0x00000003u, 0, r68, 0);
    r68 = 0;
    rl_msr_fpcr_mode(r68);
    *off = rl_fmul32(a, b, r68, 0);
    *sum_off = rl_fadd32(0x00000003u, 0, r68, 0);
}

TEST(mxcsr_mode_an_fpcr_write_between_two_ops_gives_each_op_its_own_mode)
{
    rl_arm64_set_fp_mxcsr(RL_FP_MXCSR_ENTRY_VERSION);
    uint32_t mode = rl_arm64_guest_enter(0);
    for (int round = 0; round < 3; round++) {
        uint32_t on = 1, off = 1, sum_on = 1, sum_off = 1;
        /* 2^-70 squared is 2^-140, a denormal: zero under FZ, 0x200 without */
        toggled(0x1C800000u, 0x1C800000u, &on, &off, &sum_on, &sum_off);
        CHECK_EQ(on, rl_fp32_mul(0x1C800000u, 0x1C800000u, RL_FPCR_FZ, NULL));
        CHECK_EQ(on, 0u);
        CHECK_EQ(off, 0x200u);
        CHECK_EQ(sum_on, 0u);
        CHECK_EQ(sum_off, 3u);
        CHECK_EQ(mx_bits(), 0u);
    }
    rl_msr_fpcr_mode(RL_FPCR_FZ);
    CHECK_EQ(mx_bits(), RL_CSR_FZ);
    rl_msr_fpcr_mode(RL_FPCR_FZ | RL_FPCR_DN);
    CHECK_EQ(mx_bits(), RL_CSR_FZ);
    rl_msr_fpcr_mode(RL_FPCR_DN);
    CHECK_EQ(mx_bits(), 0u);
    rl_arm64_host_leave(mode);
}

/** @brief A host function that computes in host floating point: 2^-70 squared, which a flushing host gives as zero. */
static uint64_t host_square(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    volatile float x = 0x1p-70f;
    float r = x * x;
    uint32_t u;
    memcpy(&u, &r, 4);
    c->x[4] = rl_csr_get() & RL_CSR_FZ;
    c->x[5] = u;
    return c->x[30];
}

/** @brief Lifted code: a multiply, a call of host_square through dispatch, the multiply again, each with the mode seen. */
static uint64_t lifted_probe(rl_ctx *c, uint8_t *mem)
{
    uint32_t r68 = c->fpcr;
    c->x[1] = rl_csr_get() & RL_CSR_FZ;
    c->x[0] = rl_fmul32(0x1C800000u, 0x1C800000u, r68, 0);
    uint64_t ra = c->x[30];
    c->x[30] = 0x20008;
    uint64_t rc = rl_indirect(c, 0x20004)(c, mem);
    c->x[30] = ra;
    c->x[6] = rc;
    c->x[2] = rl_csr_get() & RL_CSR_FZ;
    c->x[3] = rl_fmul32(0x1C800000u, 0x1C800000u, r68, 0);
    return c->x[30];
}

/** @brief A bundled mod's variant, lifted code: the multiply of lifted_probe with the mode it sees. */
static uint64_t mod_variant(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[4] = rl_csr_get() & RL_CSR_FZ;
    c->x[5] = rl_fmul32(0x1C800000u, 0x1C800000u, c->fpcr, 0);
    return c->x[30];
}

/** @brief A bundled mod's switch (mods.c): lifted code registered as an override, RL_FN_LIFTED. */
static rl_fn g_mod_slot = mod_variant;
static uint64_t mod_switch(rl_ctx *c, uint8_t *mem) { RL_MUSTTAIL return g_mod_slot(c, mem); }

/** @brief Lifted code like lifted_probe, calling the mod's switch at 0x2000C through dispatch. */
static uint64_t lifted_mod_probe(rl_ctx *c, uint8_t *mem)
{
    uint32_t r68 = c->fpcr;
    c->x[1] = rl_csr_get() & RL_CSR_FZ;
    c->x[0] = rl_fmul32(0x1C800000u, 0x1C800000u, r68, 0);
    uint64_t ra = c->x[30];
    c->x[30] = 0x20014;
    uint64_t rc = rl_indirect(c, 0x2000C)(c, mem);
    c->x[30] = ra;
    c->x[6] = rc;
    c->x[2] = rl_csr_get() & RL_CSR_FZ;
    c->x[3] = rl_fmul32(0x1C800000u, 0x1C800000u, r68, 0);
    return c->x[30];
}

/** @brief Lifted code: guest code a host function calls back, which sets FPCR.FZ (MSR FPCR) and returns. */
static uint64_t guest_sets_fz(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->fpcr = RL_FPCR_FZ;
    rl_msr_fpcr_mode(c->fpcr);
    return c->x[30];
}

/** @brief A host function that calls guest code back (as NVN and Vulkan callbacks do), with the mode it then has. */
static uint64_t host_calls_back(rl_ctx *c, uint8_t *mem)
{
    uint64_t ra = c->x[30];
    c->x[30] = 0x777700;
    int rc = rl_call_guest(c, mem, 0x20020);
    c->x[30] = ra;
    c->x[7] = (uint64_t)rc;
    c->x[4] = rl_csr_get() & RL_CSR_FZ;
    return c->x[30];
}

/** @brief Lifted code with FZ off that calls host_calls_back, then reloads FPCR from the context as after every call. */
static uint64_t lifted_callback_probe(rl_ctx *c, uint8_t *mem)
{
    uint32_t r68 = c->fpcr;
    c->x[1] = rl_csr_get() & RL_CSR_FZ;
    c->x[0] = rl_fmul32(0x1C800000u, 0x1C800000u, r68, 0);
    uint64_t ra = c->x[30];
    c->x[30] = 0x2001C;
    uint64_t rc = rl_indirect(c, 0x20024)(c, mem);
    c->x[30] = ra;
    c->x[6] = rc;
    r68 = c->fpcr;
    c->x[2] = rl_csr_get() & RL_CSR_FZ;
    c->x[3] = rl_fmul32(0x1C800000u, 0x1C800000u, r68, 0);
    return c->x[30];
}

static rl_ctx *boot_units(void)
{
    if (rl_core_init(&test_guest, rl_arm64_cpu()) != 0)
        return NULL;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    rl_arm64_set_fp_mxcsr(RL_FP_MXCSR_ENTRY_VERSION);
    static const rl_fn_entry e[] = { { 0x20000, 4, 0, lifted_probe },
                                     { 0x20004, 4, RL_FN_OVERRIDE, host_square },
                                     { 0x2000C, 4, RL_FN_OVERRIDE | RL_FN_LIFTED | RL_FN_MAY_UNWIND, mod_switch },
                                     { 0x20010, 4, 0, lifted_mod_probe },
                                     { 0x20018, 4, 0, lifted_callback_probe },
                                     { 0x20020, 4, 0, guest_sets_fz },
                                     { 0x20024, 4, RL_FN_OVERRIDE, host_calls_back } };
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = sizeof e / sizeof e[0];
    u.fns = e;
    u.name = "mxcsr-test";
    const rl_unit *list[] = { &u };
    if (rl_units_register(list, 1) != 0)
        return NULL;
    rl_dispatch_view(t->ctx);
    return t->ctx;
}

TEST(mxcsr_mode_a_host_call_from_lifted_code_computes_on_the_host_mode_and_returns_the_guest_one)
{
    rl_ctx *c = boot_units();
    CHECK(c != NULL);
    /* the override's slot holds the funnel, which finds the function by address */
    CHECK(rl_find(c, 0x20004) != host_square);
    CHECK(rl_find(c, 0x20000) == lifted_probe);
    CHECK(rl_dispatch_host_fn(0x20004) == host_square);
    CHECK(rl_dispatch_host_fn(0x20000) == NULL);
    for (int fz = 0; fz < 2; fz++) {
        CHECK_EQ(mx_bits(), 0u);
        c->fpcr = fz ? RL_FPCR_FZ : 0u;
        c->x[30] = 0x777770;
        memset(&c->x[0], 0xEE, 7 * sizeof c->x[0]);
        CHECK_EQ(rl_call_guest(c, rl_mem_base(), 0x20000), RL_OK);
        /* rl_call_guest entered lifted code in the guest's mode and left the host's behind */
        CHECK_EQ(c->x[1], fz ? RL_CSR_FZ : 0u);
        CHECK_EQ(c->x[0], fz ? 0u : 0x200u);
        /* the host function ran on the host's default mode: its own product is the denormal */
        CHECK_EQ(c->x[4], 0u);
        CHECK_EQ(c->x[5], 0x200u);
        CHECK_EQ(c->x[6], 0x20008u);
        /* and lifted code after it has its FZ again */
        CHECK_EQ(c->x[2], fz ? RL_CSR_FZ : 0u);
        CHECK_EQ(c->x[3], fz ? 0u : 0x200u);
        CHECK_EQ(mx_bits(), 0u);
    }
}

TEST(mxcsr_mode_a_bundled_mods_switch_is_lifted_code_and_keeps_the_guest_mode)
{
    rl_ctx *c = boot_units();
    CHECK(c != NULL);
    /* an RL_FN_LIFTED override is not host code: its slot holds it, not the funnel */
    CHECK(rl_find(c, 0x2000C) == mod_switch);
    CHECK(rl_dispatch_host_fn(0x2000C) == NULL);
    for (int fz = 0; fz < 2; fz++) {
        CHECK_EQ(mx_bits(), 0u);
        c->fpcr = fz ? RL_FPCR_FZ : 0u;
        c->x[30] = 0x777770;
        memset(&c->x[0], 0xEE, 7 * sizeof c->x[0]);
        CHECK_EQ(rl_call_guest(c, rl_mem_base(), 0x20010), RL_OK);
        CHECK_EQ(c->x[1], fz ? RL_CSR_FZ : 0u);
        CHECK_EQ(c->x[0], fz ? 0u : 0x200u);
        /* the mod's variant ran on the guest's mode: under FZ its product flushed */
        CHECK_EQ(c->x[4], fz ? RL_CSR_FZ : 0u);
        CHECK_EQ(c->x[5], fz ? 0u : 0x200u);
        CHECK_EQ(c->x[6], 0x20014u);
        CHECK_EQ(c->x[2], fz ? RL_CSR_FZ : 0u);
        CHECK_EQ(c->x[3], fz ? 0u : 0x200u);
        CHECK_EQ(mx_bits(), 0u);
    }
}

TEST(mxcsr_mode_guest_code_that_a_host_call_calls_back_and_that_sets_fz_leaves_lifted_code_its_new_fpcr)
{
    rl_ctx *c = boot_units();
    CHECK(c != NULL);
    CHECK(rl_find(c, 0x20024) != host_calls_back);
    CHECK_EQ(mx_bits(), 0u);
    c->fpcr = 0;
    c->x[30] = 0x777770;
    memset(&c->x[0], 0xEE, 8 * sizeof c->x[0]);
    CHECK_EQ(rl_call_guest(c, rl_mem_base(), 0x20018), RL_OK);
    CHECK_EQ(c->x[1], 0u);
    CHECK_EQ(c->x[0], 0x200u);
    /* the callback ran and returned; the host function after it is on the host's mode again */
    CHECK_EQ(c->x[7], (uint64_t)RL_OK);
    CHECK_EQ(c->x[4], 0u);
    CHECK_EQ(c->x[6], 0x2001Cu);
    /* lifted code reloads FPCR, now with FZ, and MXCSR follows it: the product flushes */
    CHECK_EQ(c->fpcr & RL_FPCR_FZ, RL_FPCR_FZ);
    CHECK_EQ(c->x[2], RL_CSR_FZ);
    CHECK_EQ(c->x[3], 0u);
    CHECK_EQ(mx_bits(), 0u);
    c->fpcr = 0;
}

/** @brief Runs fn in a child with stderr in a pipe; gives what it wrote (up to n - 1 bytes) and whether it exited 0. */
static int stderr_of(void (*fn)(void), char *out, size_t n)
{
    int fd[2];
    if (pipe(fd) != 0)
        return 0;
    fflush(NULL);
    pid_t p = fork();
    if (p == 0) {
        close(fd[0]);
        dup2(fd[1], 2);
        fn();
        fflush(NULL);
        _exit(0);
    }
    close(fd[1]);
    size_t k = 0;
    ssize_t r;
    while (k + 1 < n && (r = read(fd[0], out + k, n - 1 - k)) > 0)
        k += (size_t)r;
    out[k] = 0;
    close(fd[0]);
    int st = 0;
    waitpid(p, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static void enter_on_the_wrong_mode(void)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    rl_arm64_set_fp_mxcsr(RL_FP_MXCSR_ENTRY_VERSION);
    c.fpcr = RL_FPCR_FZ;
    rl_csr_put(rl_csr_get() & ~RL_CSR_FZ);
    rl_arm64_host_enter_ctx(&c, "a test entry");
    rl_arm64_host_leave_ctx(&c);
    if (mx_bits() != RL_CSR_FZ)
        _exit(3);
    rl_arm64_host_enter_ctx(&c, "a test entry");
    rl_arm64_host_check("a test place");
    rl_csr_put(rl_csr_get() | RL_CSR_FZ);
    rl_arm64_host_check("a test place");
    rl_arm64_host_check("a test place");
}

static void enter_on_the_right_mode(void)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    rl_arm64_set_fp_mxcsr(RL_FP_MXCSR_ENTRY_VERSION);
    for (int fz = 0; fz < 2; fz++) {
        c.fpcr = fz ? RL_FPCR_FZ : 0u;
        (void)rl_arm64_guest_enter(c.fpcr);
        rl_arm64_host_enter_ctx(&c, "a test entry");
        if (mx_bits() != 0)
            _exit(3);
        rl_arm64_host_check("a test place");
        rl_arm64_host_leave_ctx(&c);
        if (mx_bits() != (fz ? RL_CSR_FZ : 0u))
            _exit(4);
    }
    rl_csr_put(rl_csr_get() & ~RL_CSR_FZ);
}

TEST(mxcsr_mode_checks_report_a_runtime_entry_or_host_place_on_the_wrong_mode_once)
{
    char err[2048];
    CHECK(stderr_of(enter_on_the_wrong_mode, err, sizeof err));
    CHECK(strstr(err, "[relift error fpcr] MXCSR mode wrong at a test entry: MXCSR") != NULL);
    char *place = strstr(err, "[relift error fpcr] MXCSR mode wrong at a test place");
    CHECK(place != NULL);
    /* once per place */
    CHECK(place && strstr(place + 1, "[relift error fpcr] MXCSR mode wrong at a test place") == NULL);
    CHECK(stderr_of(enter_on_the_right_mode, err, sizeof err));
    CHECK(strstr(err, "MXCSR mode wrong") == NULL);
}

TEST(mxcsr_mode_runtime_entries_keep_the_mode_they_were_entered_with)
{
    rl_arm64_set_fp_mxcsr(RL_FP_MXCSR_ENTRY_VERSION);
    CHECK_EQ(rl_arm64_guest_enter(RL_FPCR_FZ), 0u);
    uint32_t g = rl_arm64_host_enter();
    CHECK_EQ(g, RL_CSR_FZ);
    CHECK_EQ(mx_bits(), 0u);
    /* nested: the runtime calls guest code with FZ off, which calls the runtime again */
    uint32_t h = rl_arm64_guest_enter(0);
    CHECK_EQ(h, 0u);
    uint32_t g2 = rl_arm64_host_enter();
    CHECK_EQ(g2, 0u);
    rl_arm64_host_leave(g2);
    rl_arm64_host_leave(h);
    CHECK_EQ(mx_bits(), 0u);
    rl_arm64_host_leave(g);
    CHECK_EQ(mx_bits(), RL_CSR_FZ);
    /* the other MXCSR bits (masks, rounding, sticky flags) are untouched */
    uint32_t before = rl_csr_get();
    uint32_t m = rl_arm64_host_enter();
    CHECK_EQ(rl_csr_get(), before & ~RL_CSR_FZ);
    rl_arm64_host_leave(m);
    CHECK_EQ(rl_csr_get(), before);
    rl_arm64_host_leave(0);
    /* off, the entries change nothing */
    rl_arm64_set_fp_mxcsr(0);
    rl_csr_put(rl_csr_get() | RL_CSR_FZ);
    CHECK_EQ(rl_arm64_host_enter(), 0u);
    CHECK_EQ(mx_bits(), RL_CSR_FZ);
    CHECK_EQ(rl_arm64_guest_enter(0), 0u);
    CHECK_EQ(mx_bits(), RL_CSR_FZ);
    rl_csr_put(rl_csr_get() & ~RL_CSR_FZ);
}

TEST(mxcsr_mode_checks_catch_lifted_code_run_on_the_wrong_mode)
{
    /* RL_CHECKS (on in runtime test builds): an FZ operation on the host's default mode reports and aborts */
    pid_t p = fork();
    CHECK(p >= 0);
    if (p == 0) {
        rl_csr_put(rl_csr_get() & ~RL_CSR_FZ);
        volatile uint32_t r = rl_fmul32(0x1C800000u, 0x1C800000u, RL_FPCR_FZ, 0);
        (void)r;
        _exit(0);
    }
    int st = 0;
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT);
}

/** @brief A barrier of two threads: macOS has no pthread_barrier_t. */
typedef struct two_bar {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    unsigned waiting, round;
} two_bar;

static void two_bar_wait(two_bar *b)
{
    pthread_mutex_lock(&b->mu);
    unsigned round = b->round;
    if (++b->waiting == 2) {
        b->waiting = 0;
        b->round++;
        pthread_cond_broadcast(&b->cv);
    } else {
        while (b->round == round)
            pthread_cond_wait(&b->cv, &b->mu);
    }
    pthread_mutex_unlock(&b->mu);
}

/** @brief One thread's run: its own FPCR, the multiply many times, the misses counted. */
typedef struct thread_run {
    uint32_t fpcr;
    two_bar *bar;
    uint64_t bad;
    uint32_t mode_after;
} thread_run;

static void *run_thread(void *p)
{
    thread_run *t = p;
    uint32_t mode = rl_arm64_guest_enter(t->fpcr);
    uint32_t want = t->fpcr & RL_FPCR_FZ ? 0u : 0x200u;
    two_bar_wait(t->bar);
    for (int i = 0; i < 200000; i++) {
        t->bad += rl_fmul32(0x1C800000u, 0x1C800000u, t->fpcr, 0) != want;
        if (i % 1000 == 0)
            two_bar_wait(t->bar);
    }
    t->mode_after = rl_csr_get() & RL_CSR_FZ;
    rl_arm64_host_leave(mode);
    return NULL;
}

TEST(mxcsr_mode_two_threads_with_different_fz_keep_their_own_modes)
{
    rl_arm64_set_fp_mxcsr(RL_FP_MXCSR_ENTRY_VERSION);
    two_bar bar = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0 };
    thread_run r[2] = { { RL_FPCR_FZ, &bar, 0, 9 }, { 0, &bar, 0, 9 } };
    pthread_t th[2];
    for (int i = 0; i < 2; i++)
        CHECK_EQ(pthread_create(&th[i], NULL, run_thread, &r[i]), 0);
    for (int i = 0; i < 2; i++)
        pthread_join(th[i], NULL);
    CHECK_EQ(r[0].bad, 0u);
    CHECK_EQ(r[1].bad, 0u);
    CHECK_EQ(r[0].mode_after, RL_CSR_FZ);
    CHECK_EQ(r[1].mode_after, 0u);
    CHECK_EQ(mx_bits(), 0u);
}

#endif

/* The stamp check runs on every host: an old build is refused, and the refusal stops the process. */
static int set_stamp_dies(int version)
{
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        rl_arm64_set_fp_mxcsr(version);
        _exit(0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == RL_EXIT_SOFTWARE;
}

TEST(mxcsr_mode_refuses_a_program_built_with_an_older_stamp)
{
    CHECK_EQ(RL_FP_MXCSR_ENTRY_VERSION, 2);
    CHECK(!rl_arm64_fp_mxcsr_version_ok(1));
    CHECK(!rl_arm64_fp_mxcsr_version_ok(RL_FP_MXCSR_ENTRY_VERSION + 1));
    CHECK(rl_arm64_fp_mxcsr_version_ok(0));
    CHECK(rl_arm64_fp_mxcsr_version_ok(RL_FP_MXCSR_ENTRY_VERSION));
    CHECK(set_stamp_dies(1));
    CHECK(!set_stamp_dies(0));
    CHECK(!set_stamp_dies(RL_FP_MXCSR_ENTRY_VERSION));
}

#if !defined(__x86_64__)
TEST(mxcsr_mode_is_x86_64_only)
{
    CHECK_EQ(RL_FP_MXCSR, 0);
    rl_arm64_set_fp_mxcsr(RL_FP_MXCSR_ENTRY_VERSION);
    CHECK_EQ(rl_arm64_fp_mxcsr(), 0);
    CHECK_EQ(rl_arm64_host_enter(), 0u);
}
#endif
