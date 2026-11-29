/**
 * @file test_fp_mxcsr_flags.c
 * @brief test_fp_flags_fz.c in the MXCSR mode: flag-producing lifted code built with RL_FP_MXCSR_ENTRY runs with the
 * host's FTZ and DAZ set under FPCR.FZ, where a tiny sum or difference is a zero with the host's UE and PE; the inline
 * operations must still give the result and the cumulative FPSR flags (IDC included) of the exact layer.
 */
#define RL_FP_FLAGS 1
#define RL_FP_MXCSR_ENTRY 1
#pragma STDC FENV_ACCESS ON

#include "arm64.h"
#include "runner.h"

#if defined(__x86_64__)
static uint64_t g_rng = 0xbb67ae8584caa73bull;

static uint64_t next(void)
{
    uint64_t z = (g_rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/* Operands that reach every flag, with many at the smallest normal and below, so sums and differences come out tiny. */
static uint64_t pick64(void)
{
    static const uint64_t special[] = {
        0, 0x8000000000000000ull, 0x3FF0000000000000ull, 0xBFF0000000000000ull, 0x7FF0000000000000ull,
        0xFFF0000000000000ull, 0x7FF8000000000001ull, 0x7FF0000000000001ull, 0x0010000000000000ull,
        0x000FFFFFFFFFFFFFull, 0x0000000000000001ull, 0x7FEFFFFFFFFFFFFFull, 0x3FE0000000000000ull,
        0x0020000000000000ull, 0x001FFFFFFFFFFFFFull, 0x3FEFFFFFFFFFFFFFull, 0x3CA0000000000000ull,
        0x4000000000000000ull, 0x000FFFFFFFFFFFFEull, 0x8010000000000001ull, 0x0010000000000001ull,
    };
    uint64_t r = next();
    switch (r % 5) {
    case 0: return special[(r >> 8) % (sizeof special / sizeof special[0])];
    case 1: return special[(r >> 8) % (sizeof special / sizeof special[0])] ^ ((r >> 32) & 0xF);
    case 2:
    case 3: return (r & 0x800FFFFFFFFFFFFFull) | ((uint64_t)((r >> 52) % 4) << 52);
    default: return r;
    }
}

static uint32_t pick32(void)
{
    static const uint32_t special[] = {
        0, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x7F800000u, 0xFF800000u, 0x7FC00001u, 0x7F800001u,
        0x00800000u, 0x007FFFFFu, 0x00000001u, 0x7F7FFFFFu, 0x3F000000u, 0x01000000u, 0x00FFFFFFu,
        0x3F7FFFFFu, 0x33800000u, 0x40000000u, 0x007FFFFEu, 0x80800001u, 0x00800001u,
    };
    uint64_t r = next();
    switch (r % 5) {
    case 0: return special[(r >> 8) % (sizeof special / sizeof special[0])];
    case 1: return special[(r >> 8) % (sizeof special / sizeof special[0])] ^ (uint32_t)((r >> 32) & 0xF);
    case 2:
    case 3: return ((uint32_t)r & 0x807FFFFFu) | ((uint32_t)((r >> 40) % 4) << 23);
    default: return (uint32_t)r;
    }
}

#define N 400000

/** @brief Turns the MXCSR mode on with the guest's FZ set; the cases then run as lifted code would. */
static uint32_t enter_fz(void)
{
    rl_arm64_set_fp_flags(1);
    rl_arm64_set_fp_mxcsr(RL_FP_MXCSR_ENTRY_VERSION);
    return rl_arm64_guest_enter(RL_FPCR_FZ);
}

static void leave_fz(uint32_t mode)
{
    rl_fp_host_clear();
    rl_arm64_host_leave(mode);
    rl_arm64_set_fp_mxcsr(0);
    rl_arm64_set_fp_flags(0);
}

#define CHECK_OP(name, fast, slow, T, pick)                                                                         \
    TEST(name)                                                                                                      \
    {                                                                                                               \
        uint32_t mode = enter_fz();                                                                                 \
        CHECK_EQ(rl_csr_get() & RL_CSR_FZ, RL_CSR_FZ);                                                              \
        unsigned bad = 0;                                                                                           \
        for (unsigned i = 0; i < N; i++) {                                                                          \
            T a = pick(), b = pick();                                                                               \
            if (i % 3 == 1)                                                                                         \
                b = a ^ ((T)1 << (sizeof(T) * 8 - 1)) ^ (T)(i & 6);                                                 \
            uint32_t want = 0;                                                                                      \
            T ref = slow(a, b, RL_FPCR_FZ, &want);                                                                  \
            rl_fp_host_clear();                                                                                     \
            T got = fast(a, b, RL_FPCR_FZ, 0);                                                                      \
            uint32_t flags = rl_fp_host_flags() & 0x9Fu;                                                            \
            if (got != ref || flags != want) {                                                                      \
                if (bad++ < 5)                                                                                      \
                    fprintf(stderr, "  %s(%#llx, %#llx): %#llx flags %#x, exact %#llx flags %#x\n", #fast,          \
                            (unsigned long long)a, (unsigned long long)b, (unsigned long long)got, flags,           \
                            (unsigned long long)ref, want);                                                         \
            }                                                                                                       \
        }                                                                                                           \
        CHECK_EQ(rl_csr_get() & RL_CSR_FZ, RL_CSR_FZ);                                                              \
        leave_fz(mode);                                                                                             \
        CHECK_EQ(bad, 0);                                                                                           \
    }

CHECK_OP(mxcsr_flags_add64, rl_fadd64, rl_fp64_add, uint64_t, pick64)
CHECK_OP(mxcsr_flags_sub64, rl_fsub64, rl_fp64_sub, uint64_t, pick64)
CHECK_OP(mxcsr_flags_mul64, rl_fmul64, rl_fp64_mul, uint64_t, pick64)
CHECK_OP(mxcsr_flags_div64, rl_fdiv64, rl_fp64_div, uint64_t, pick64)
CHECK_OP(mxcsr_flags_add32, rl_fadd32, rl_fp32_add, uint32_t, pick32)
CHECK_OP(mxcsr_flags_sub32, rl_fsub32, rl_fp32_sub, uint32_t, pick32)
CHECK_OP(mxcsr_flags_mul32, rl_fmul32, rl_fp32_mul, uint32_t, pick32)
CHECK_OP(mxcsr_flags_div32, rl_fdiv32, rl_fp32_div, uint32_t, pick32)

#define CHECK_MULADD(name, fast, slow, T, pick, mul)                                                                \
    TEST(name)                                                                                                      \
    {                                                                                                               \
        uint32_t mode = enter_fz();                                                                                 \
        unsigned bad = 0;                                                                                           \
        for (unsigned i = 0; i < N; i++) {                                                                          \
            T a = pick(), b = pick(), c = pick();                                                                   \
            if (i % 4 == 1)                                                                                         \
                c = mul(a, b, 0, NULL) ^ ((T)1 << (sizeof(T) * 8 - 1)) ^ (T)(i & 2);                                \
            uint32_t want = 0;                                                                                      \
            T ref = slow(c, a, b, RL_FPCR_FZ, &want);                                                               \
            rl_fp_host_clear();                                                                                     \
            T got = fast(c, a, b, RL_FPCR_FZ, 0);                                                                   \
            uint32_t flags = rl_fp_host_flags() & 0x9Fu;                                                            \
            if (got != ref || flags != want) {                                                                      \
                if (bad++ < 5)                                                                                      \
                    fprintf(stderr, "  %s(%#llx, %#llx, %#llx): %#llx flags %#x, exact %#llx flags %#x\n", #fast,   \
                            (unsigned long long)c, (unsigned long long)a, (unsigned long long)b,                    \
                            (unsigned long long)got, flags, (unsigned long long)ref, want);                         \
            }                                                                                                       \
        }                                                                                                           \
        leave_fz(mode);                                                                                             \
        CHECK_EQ(bad, 0);                                                                                           \
    }

CHECK_MULADD(mxcsr_flags_muladd64, rl_fmuladd64, rl_fp64_muladd, uint64_t, pick64, rl_fp64_mul)
CHECK_MULADD(mxcsr_flags_muladd32, rl_fmuladd32, rl_fp32_muladd, uint32_t, pick32, rl_fp32_mul)

#define CHECK_SQRT(name, fast, slow, T, pick)                                                                       \
    TEST(name)                                                                                                      \
    {                                                                                                               \
        uint32_t mode = enter_fz();                                                                                 \
        unsigned bad = 0;                                                                                           \
        for (unsigned i = 0; i < N; i++) {                                                                          \
            T a = pick();                                                                                           \
            uint32_t want = 0;                                                                                      \
            T ref = slow(a, RL_FPCR_FZ, &want);                                                                     \
            rl_fp_host_clear();                                                                                     \
            T got = fast(a, RL_FPCR_FZ, 0);                                                                         \
            uint32_t flags = rl_fp_host_flags() & 0x9Fu;                                                            \
            if (got != ref || flags != want) {                                                                      \
                if (bad++ < 5)                                                                                      \
                    fprintf(stderr, "  %s(%#llx): %#llx flags %#x, exact %#llx flags %#x\n", #fast,                 \
                            (unsigned long long)a, (unsigned long long)got, flags, (unsigned long long)ref, want);  \
            }                                                                                                       \
        }                                                                                                           \
        leave_fz(mode);                                                                                             \
        CHECK_EQ(bad, 0);                                                                                           \
    }

CHECK_SQRT(mxcsr_flags_sqrt64, rl_fsqrt64, rl_fp64_sqrt, uint64_t, pick64)
CHECK_SQRT(mxcsr_flags_sqrt32, rl_fsqrt32, rl_fp32_sqrt, uint32_t, pick32)

TEST(mxcsr_flags_conversions)
{
    static const uint32_t modes[] = { RL_RM_ZERO, RL_RM_FPCR };
    uint32_t mode = enter_fz();
    unsigned bad = 0;
    for (unsigned i = 0; i < N * 3; i++) {
        unsigned from = 32u << (i & 1), to = 32u << ((i >> 1) & 1);
        int u = (int)((i >> 2) & 1);
        uint32_t rm = modes[(i >> 3) % 2];
        int kind = (int)((i >> 4) % 3);
        uint64_t a = kind == 1 ? (from == 32 ? (uint64_t)(uint32_t)next() : next()) : (from == 32 ? pick32() : pick64());
        uint32_t want = 0;
        uint64_t ref, got;
        rl_fp_host_clear();
        if (kind == 0) {
            ref = rl_fp_to_fixed(a, from, to, 0, u, rm, RL_FPCR_FZ, &want);
            rl_fp_host_clear();
            got = rl_ftoint(a, from, to, u, rm, RL_FPCR_FZ, 0);
        } else if (kind == 1) {
            ref = rl_fixed_to_fp(a, from, to, 0, u, RL_RM_FPCR, RL_FPCR_FZ, &want);
            rl_fp_host_clear();
            got = rl_inttof(a, from, to, u, RL_RM_FPCR, RL_FPCR_FZ, 0);
        } else {
            to = from == 32 ? 64 : 32;
            ref = rl_fp_convert(a, from, to, RL_RM_FPCR, RL_FPCR_FZ, &want);
            rl_fp_host_clear();
            got = rl_fcvt(a, from, to, RL_RM_FPCR, RL_FPCR_FZ, 0);
        }
        uint32_t flags = rl_fp_host_flags() & 0x9Fu;
        if (got != ref || flags != want) {
            if (bad++ < 5)
                fprintf(stderr, "  conversion kind %d %u->%u u%d rm %u (%#llx): %#llx flags %#x, exact %#llx flags %#x\n", kind,
                        from, to, u, rm, (unsigned long long)a, (unsigned long long)got, flags, (unsigned long long)ref, want);
        }
    }
    leave_fz(mode);
    CHECK_EQ(bad, 0);
}
#endif
