/**
 * @file test_vfp_flags.c
 * @brief The vector FADD, FSUB and FMUL helpers (rl_vfadd32x4 and the rest) in a program that keeps FPSR flags
 * (RL_FP_FLAGS): each lane equals the exact slow path's result on that lane, and the host flags the call raises equal
 * the union of the exact flags of its lanes, for operands that reach every flag (zeros, denormals, the smallest
 * normal, infinities, quiet and signaling NaNs, the largest finite) and random ones, with FPCR zero and FZ.
 */
#define RL_FP_FLAGS 1
#pragma STDC FENV_ACCESS ON

#include "arm64.h"
#include "runner.h"

#include <string.h>

#if defined(__x86_64__)
#include <cpuid.h>

TEST(vfp_host_fma_detection_and_fused_rounding)
{
    unsigned a, b, c, d, xcr0_lo = 0, xcr0_hi;
    const unsigned required = bit_FMA | bit_AVX | bit_OSXSAVE;
    int supported = 0;
    if (__get_cpuid(1, &a, &b, &c, &d) && (c & required) == required) {
        __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0));
        supported = (xcr0_lo & 6u) == 6u;
    }
    CHECK_EQ(rl_fp_host_fma, supported);

    const uint32_t va[4] = {0x3fc00000, 0x3fc00000, 0x3fc00000, 0x3fc00000};
    const uint32_t vb[4] = {0x4b000001, 0x4b000001, 0x4b000001, 0x4b000001};
    const uint32_t vc[4] = {0xbf800000, 0xbf800000, 0xbf800000, 0xbf800000};
    rl_u128 aa, bb, cc;
    memcpy(&aa, va, 16);
    memcpy(&bb, vb, 16);
    memcpy(&cc, vc, 16);
    rl_u128 result = rl_vfmuladd32x4(cc, aa, bb, 0);
    uint32_t got[4];
    memcpy(got, &result, 16);
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(got[i], 0x4b400000u);
}
#endif

static uint64_t g_rng = 0x452821E638D01377ull;

static uint64_t next(void)
{
    uint64_t z = (g_rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static uint32_t pick32(void)
{
    static const uint32_t special[] = {
        0, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x7F800000u, 0xFF800000u, 0x7FC00001u, 0x7F800001u,
        0x00800000u, 0x007FFFFFu, 0x00000001u, 0x7F7FFFFFu, 0x3F000000u, 0x01000000u, 0x00FFFFFFu,
        0x3F7FFFFFu, 0x33800000u, 0x40000000u, 0x007FFFFEu, 0x1F800000u, 0x20000000u,
    };
    uint64_t r = next();
    switch (r % 4) {
    case 0: return special[(r >> 8) % (sizeof special / sizeof special[0])];
    case 1: return special[(r >> 8) % (sizeof special / sizeof special[0])] ^ (uint32_t)((r >> 32) & 0xF);
    case 2: return ((uint32_t)r & 0x807FFFFFu) | ((uint32_t)((r >> 40) % 4) << 23);
    default: return (uint32_t)r;
    }
}

static uint64_t pick64(void)
{
    static const uint64_t special[] = {
        0, 0x8000000000000000ull, 0x3FF0000000000000ull, 0xBFF0000000000000ull, 0x7FF0000000000000ull,
        0xFFF0000000000000ull, 0x7FF8000000000001ull, 0x7FF0000000000001ull, 0x0010000000000000ull,
        0x000FFFFFFFFFFFFFull, 0x0000000000000001ull, 0x7FEFFFFFFFFFFFFFull, 0x3FE0000000000000ull,
        0x0020000000000000ull, 0x001FFFFFFFFFFFFFull, 0x3FEFFFFFFFFFFFFFull, 0x2000000000000000ull,
    };
    uint64_t r = next();
    switch (r % 4) {
    case 0: return special[(r >> 8) % (sizeof special / sizeof special[0])];
    case 1: return special[(r >> 8) % (sizeof special / sizeof special[0])] ^ ((r >> 32) & 0xF);
    case 2: return (r & 0x800FFFFFFFFFFFFFull) | ((uint64_t)((r >> 52) % 4) << 52);
    default: return r;
    }
}

#define N 100000

#define CHECK_VOP(tname, vec, slow, U, lanes, pick)                                                        \
    TEST(tname)                                                                                            \
    {                                                                                                      \
        rl_arm64_set_fp_flags(1);                                                                          \
        static const uint32_t fpcrs[] = { 0, RL_FPCR_FZ };                                                 \
        unsigned bad = 0;                                                                                  \
        for (unsigned f = 0; f < 2; f++)                                                                   \
            for (unsigned i = 0; i < N; i++) {                                                             \
                U a[lanes], b[lanes], want[lanes], got[lanes];                                             \
                uint32_t wflags = 0;                                                                       \
                for (int l = 0; l < (lanes); l++)                                                         \
                    a[l] = pick();                                                                         \
                for (int l = 0; l < (lanes); l++) {                                                        \
                    b[l] = i & 1 ? pick() : a[(l + 1) % (lanes)];                                          \
                    uint32_t fl = 0;                                                                       \
                    want[l] = slow(a[l], b[l], fpcrs[f], &fl);                                             \
                    wflags |= fl;                                                                          \
                }                                                                                          \
                rl_u128 va, vb;                                                                            \
                memcpy(&va, a, 16);                                                                        \
                memcpy(&vb, b, 16);                                                                        \
                rl_host_set_fpcr(fpcrs[f]);                                                                \
                rl_fp_host_clear();                                                                        \
                rl_u128 r = vec(va, vb, fpcrs[f]);                                                         \
                uint32_t flags = rl_fp_host_flags() & 0x1Fu;                                               \
                rl_host_set_fpcr(0);                                                                       \
                memcpy(got, &r, 16);                                                                       \
                if (memcmp(got, want, 16) || flags != (wflags & 0x1Fu)) {                                  \
                    if (bad++ < 5)                                                                         \
                        fprintf(stderr, "  %s fpcr %#x lane0 %#llx*%#llx: flags %#x, exact %#x%s\n", #vec,  \
                                fpcrs[f], (unsigned long long)a[0], (unsigned long long)b[0], flags, wflags, \
                                memcmp(got, want, 16) ? " (values differ)" : "");                          \
                }                                                                                          \
            }                                                                                              \
        rl_arm64_set_fp_flags(0);                                                                          \
        CHECK_EQ(bad, 0u);                                                                                 \
    }

CHECK_VOP(vfp_flags_fadd32x4, rl_vfadd32x4, rl_fp32_add, uint32_t, 4, pick32)
CHECK_VOP(vfp_flags_fsub32x4, rl_vfsub32x4, rl_fp32_sub, uint32_t, 4, pick32)
CHECK_VOP(vfp_flags_fmul32x4, rl_vfmul32x4, rl_fp32_mul, uint32_t, 4, pick32)
CHECK_VOP(vfp_flags_fdiv32x4, rl_vfdiv32x4, rl_fp32_div, uint32_t, 4, pick32)
CHECK_VOP(vfp_flags_fadd64x2, rl_vfadd64x2, rl_fp64_add, uint64_t, 2, pick64)
CHECK_VOP(vfp_flags_fsub64x2, rl_vfsub64x2, rl_fp64_sub, uint64_t, 2, pick64)
CHECK_VOP(vfp_flags_fmul64x2, rl_vfmul64x2, rl_fp64_mul, uint64_t, 2, pick64)

TEST(vfp_flags_fmuladd32x4)
{
    rl_arm64_set_fp_flags(1);
    static const uint32_t modes[] = { 0, RL_FPCR_FZ, RL_FPCR_DN, 1u << 22 };
    for (unsigned f = 0; f < sizeof modes / sizeof *modes; f++) {
        uint32_t mode = modes[f];
        for (unsigned i = 0; i < N; i++) {
            uint32_t a[4], b[4], c[4], want[4], got[4], want_flags = 0;
            for (unsigned lane = 0; lane < 4; lane++) {
                a[lane] = pick32();
                b[lane] = pick32();
                c[lane] = i & 1 ? pick32() : a[lane] ^ 0x80000000u;
                want[lane] = rl_fp32_muladd(c[lane], a[lane], b[lane], mode, &want_flags);
            }
            rl_u128 va, vb, vc;
            memcpy(&va, a, 16);
            memcpy(&vb, b, 16);
            memcpy(&vc, c, 16);
            rl_host_set_fpcr(mode);
            rl_fp_host_clear();
            rl_u128 result = rl_vfmuladd32x4(vc, va, vb, mode);
            uint32_t flags = rl_fp_host_flags();
            rl_host_set_fpcr(0);
            memcpy(got, &result, 16);
            CHECK_EQ(memcmp(got, want, 16), 0);
            CHECK_EQ(flags & 0x1f, want_flags & 0x1f);
        }
    }
    rl_arm64_set_fp_flags(0);
}
