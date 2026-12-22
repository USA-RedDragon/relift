#ifndef RELIFT_HOST_X86_H
#define RELIFT_HOST_X86_H

#if defined(__x86_64__)
#include <cpuid.h>
#include <stdint.h>

static inline int rl_x86_cpuid(uint32_t leaf, uint32_t sub, uint32_t r[4])
{
    if (__get_cpuid_max(leaf & 0x80000000u, 0) < leaf)
        return 0;
    __cpuid_count(leaf, sub, r[0], r[1], r[2], r[3]);
    return 1;
}

static inline uint64_t rl_x86_xcr0(void)
{
    uint32_t r[4];
    if (!rl_x86_cpuid(1, 0, r) || !(r[2] & bit_OSXSAVE))
        return 0;
    uint32_t lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return ((uint64_t)hi << 32) | lo;
}

enum { RL_X86_AVX = 1u, RL_X86_FMA = 2u, RL_X86_AVX512F = 4u };

static inline unsigned rl_x86_vector_features(void)
{
    uint32_t r[4];
    if (!rl_x86_cpuid(1, 0, r) || !(r[2] & bit_AVX))
        return 0;
    uint64_t xcr0 = rl_x86_xcr0();
    if ((xcr0 & 0x6u) != 0x6u)
        return 0;
    unsigned features = RL_X86_AVX;
    if (r[2] & bit_FMA)
        features |= RL_X86_FMA;
    if ((xcr0 & 0xe6u) == 0xe6u && rl_x86_cpuid(7, 0, r) && (r[1] & bit_AVX512F))
        features |= RL_X86_AVX512F;
    return features;
}
#endif

#endif
