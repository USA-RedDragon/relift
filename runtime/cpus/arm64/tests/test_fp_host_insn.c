/**
 * @file test_fp_host_insn.c
 * @brief The inline scalar FP operations of lifted code without FPSR flags (fpsr NULL) against the exact slow path, under
 * every FPCR mode a guest can set (four rounding modes, FZ, DN), with the host FPCR set to the guest's as lifted code runs.
 * Operands are the special values: zeros, denormals at both ends, the smallest normal and its neighbour, the largest
 * finite value, infinities, quiet and signaling NaNs with payloads of both signs, and ordinary values that round. On an
 * arm64 host the inline path is the host's own instruction (RL_FP_HOST_INSN), so these check it bit for bit; elsewhere
 * they check the existing fast paths.
 */
#include "arm64.h"
#include "runner.h"

#include <string.h>

static const uint32_t S[] = {
    0x00000000u, 0x80000000u, 0x3f800000u, 0xbf800000u, 0x3fc00000u, 0x40400000u, 0x3eaaaaabu, 0x3f800001u,
    0x00000001u, 0x807fffffu, 0x007fffffu, 0x00800000u, 0x80800001u, 0x7f7fffffu, 0xff7fffffu, 0x7f800000u,
    0xff800000u, 0x7fc00000u, 0x7fc12345u, 0xffc00042u, 0x7f800001u, 0x7fa00042u, 0xff800123u, 0x0c000001u,
    0x33800001u, 0x4b800001u,
};

static const uint64_t D[] = {
    0x0000000000000000ull, 0x8000000000000000ull, 0x3ff0000000000000ull, 0xbff0000000000000ull,
    0x3ff8000000000000ull, 0x4008000000000000ull, 0x3fd5555555555555ull, 0x3ff0000000000001ull,
    0x0000000000000001ull, 0x800fffffffffffffull, 0x000fffffffffffffull, 0x0010000000000000ull,
    0x8010000000000001ull, 0x7fefffffffffffffull, 0xffefffffffffffffull, 0x7ff0000000000000ull,
    0xfff0000000000000ull, 0x7ff8000000000000ull, 0x7ff8000000012345ull, 0xfff8000000000042ull,
    0x7ff0000000000001ull, 0x7ff4000000000042ull, 0xfff0000000000123ull, 0x3810000000000001ull,
    0x36a0000000000001ull, 0x47f0000000000001ull, 0x380fffffffffffffull,
};

#define NS (sizeof S / sizeof S[0])
#define ND (sizeof D / sizeof D[0])

/** @brief The FPCR values: rounding mode 0-3, each with FZ and DN clear and set. */
static uint32_t mode(int i)
{
    return ((uint32_t)(i & 3) << 22) | ((i & 4) ? RL_FPCR_FZ : 0u) | ((i & 8) ? RL_FPCR_DN : 0u);
}

static int g_bad;

static void bad(const char *op, uint32_t fpcr, uint64_t a, uint64_t b, uint64_t c, uint64_t got, uint64_t want)
{
    if (g_bad++ < 8)
        fprintf(stderr, "  %s fpcr %08x a %016llx b %016llx c %016llx: inline %016llx, exact %016llx\n", op, fpcr,
                (unsigned long long)a, (unsigned long long)b, (unsigned long long)c, (unsigned long long)got,
                (unsigned long long)want);
}

/* Each inline result is taken with the host FPCR set to the guest's, as in lifted code, and the exact one after. */
#define CHECK2(op, fast, slow, T, V, N)                                                     \
    for (int m = 0; m < 16; m++)                                                            \
        for (size_t i = 0; i < N; i++)                                                      \
            for (size_t j = 0; j < N; j++) {                                                \
                uint32_t f = mode(m), fl = 0;                                               \
                rl_host_set_fpcr(f);                                                        \
                T got = fast(V[i], V[j], f, NULL);                                          \
                rl_host_set_fpcr(0);                                                        \
                T want = slow(V[i], V[j], f, &fl);                                          \
                if (got != want)                                                            \
                    bad(op, f, V[i], V[j], 0, got, want);                                   \
            }

TEST(fp_host_insn_add_sub_mul_div_equal_the_exact_path_in_every_mode)
{
    g_bad = 0;
    CHECK2("fadd32", rl_fadd32, rl_fp32_add, uint32_t, S, NS);
    CHECK2("fsub32", rl_fsub32, rl_fp32_sub, uint32_t, S, NS);
    CHECK2("fmul32", rl_fmul32, rl_fp32_mul, uint32_t, S, NS);
    CHECK2("fdiv32", rl_fdiv32, rl_fp32_div, uint32_t, S, NS);
    CHECK2("fadd64", rl_fadd64, rl_fp64_add, uint64_t, D, ND);
    CHECK2("fsub64", rl_fsub64, rl_fp64_sub, uint64_t, D, ND);
    CHECK2("fmul64", rl_fmul64, rl_fp64_mul, uint64_t, D, ND);
    CHECK2("fdiv64", rl_fdiv64, rl_fp64_div, uint64_t, D, ND);
    CHECK_EQ(g_bad, 0);
}

TEST(fp_host_insn_fused_multiply_add_equals_the_exact_path_in_every_mode)
{
    g_bad = 0;
    for (int m = 0; m < 16; m++) {
        uint32_t f = mode(m), fl = 0;
        for (size_t i = 0; i < NS; i++)
            for (size_t j = 0; j < NS; j++)
                for (size_t k = 0; k < NS; k += 3) {
                    rl_host_set_fpcr(f);
                    uint32_t got = rl_fmuladd32(S[k], S[i], S[j], f, NULL);
                    rl_host_set_fpcr(0);
                    uint32_t want = rl_fp32_muladd(S[k], S[i], S[j], f, &fl);
                    if (got != want)
                        bad("fmadd32", f, S[i], S[j], S[k], got, want);
                }
        for (size_t i = 0; i < ND; i++)
            for (size_t j = 0; j < ND; j++)
                for (size_t k = 0; k < ND; k += 3) {
                    rl_host_set_fpcr(f);
                    uint64_t got = rl_fmuladd64(D[k], D[i], D[j], f, NULL);
                    rl_host_set_fpcr(0);
                    uint64_t want = rl_fp64_muladd(D[k], D[i], D[j], f, &fl);
                    if (got != want)
                        bad("fmadd64", f, D[i], D[j], D[k], got, want);
                }
    }
    CHECK_EQ(g_bad, 0);
}

TEST(fp_host_insn_sqrt_and_precision_conversions_equal_the_exact_path_in_every_mode)
{
    g_bad = 0;
    for (int m = 0; m < 16; m++) {
        uint32_t f = mode(m), fl = 0;
        for (size_t i = 0; i < NS; i++) {
            rl_host_set_fpcr(f);
            uint32_t got = rl_fsqrt32(S[i], f, NULL);
            uint64_t wide = rl_fcvt(S[i], 32, 64, RL_RM_FPCR, f, NULL);
            rl_host_set_fpcr(0);
            uint32_t want = rl_fp32_sqrt(S[i], f, &fl);
            if (got != want)
                bad("fsqrt32", f, S[i], 0, 0, got, want);
            uint64_t wwant = rl_fp_convert(S[i], 32, 64, RL_RM_FPCR, f, &fl);
            if (wide != wwant)
                bad("fcvt32to64", f, S[i], 0, 0, wide, wwant);
        }
        for (size_t i = 0; i < ND; i++) {
            rl_host_set_fpcr(f);
            uint64_t got = rl_fsqrt64(D[i], f, NULL);
            uint64_t narrow = rl_fcvt(D[i], 64, 32, RL_RM_FPCR, f, NULL);
            rl_host_set_fpcr(0);
            uint64_t want = rl_fp64_sqrt(D[i], f, &fl);
            if (got != want)
                bad("fsqrt64", f, D[i], 0, 0, got, want);
            uint64_t nwant = rl_fp_convert(D[i], 64, 32, RL_RM_FPCR, f, &fl);
            if (narrow != nwant)
                bad("fcvt64to32", f, D[i], 0, 0, narrow, nwant);
        }
    }
    CHECK_EQ(g_bad, 0);
}

#if RL_FP_HOST_INSN
/**
 * @brief The inline path is the host instruction under the host's FPCR: with the host left at round to nearest, a
 * guest FPCR asking for round toward zero gives the host's rounding, not the guest's. Lifted code relies on the host
 * FPCR being the guest's; this shows the checks above exercise that path and not the exact one.
 */
TEST(fp_host_insn_computes_in_the_host_fpcr)
{
    rl_host_set_fpcr(0);
    uint32_t rz = 3u << 22;
    CHECK(rl_fdiv32(0x3f800000u, 0x40400000u, rz, NULL) == 0x3eaaaaabu);
    CHECK(rl_fp32_div(0x3f800000u, 0x40400000u, rz, NULL) == 0x3eaaaaaau);
}
#endif
