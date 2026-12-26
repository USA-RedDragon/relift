/**
 * @file cpuid.c
 * @brief CPUID and RDTSC of lifted x86 code (the intrinsics x86.cpuid and
 * x86.rdtsc): the one CPU
 * the IA-32 and x86-64 guests report. The x86-64 layer compiles it with
 * RL_CPUID_X64, which adds what long mode has: SYSCALL and LM in leaf
 * 0x80000001 and that leaf in the highest extended leaf.
 */
#ifdef RL_CPUID_X64
#include <relift/x64/abi.h>
#include "../x64/x64.h"
#else
#include <relift/x86/abi.h>
#include "x86.h"
#endif

#include "core.h"

#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#define RL_X86_HOST 1
#endif

/** @brief Extended leaf 0x80000001 EDX bits that duplicate the baseline of leaf 1 (FPU, TSC, CX8, CMOV, MMX, FXSR). */
#define CPUID_EXT_EDX_KEEP ((1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 23) | (1u << 24))

/** @brief Extended leaf 0x80000001 EDX bits of long mode: SYSCALL and LM. */
#define CPUID_EXT_EDX_LONG ((1u << 11) | (1u << 29))

/** @brief The fixed model CPU: a "GenuineIntel" family 6 part with only the lifted features. */
static uint32_t model_cpuid(uint32_t leaf, unsigned reg, uint32_t edx1, uint32_t ecx1)
{
    uint32_t r[4] = { 0, 0, 0, 0 };
    if (leaf == 0) {
        r[0] = 1;
        r[1] = 0x756e6547; /* "Genu" */
        r[3] = 0x49656e69; /* "ineI" */
        r[2] = 0x6c65746e; /* "ntel" */
    } else if (leaf == 1) {
        r[0] = 0x00000633;
        r[2] = ecx1;
        r[3] = edx1;
    } else if (leaf == 0x80000000u) {
        r[0] = 0x80000000u;
    }
    return r[reg];
}

static uint32_t base_cpuid(uint32_t leaf, uint32_t sub, unsigned reg, uint32_t edx1, uint32_t ecx1)
{
    (void)sub; /* only the host's leaves 2 to 4 read the subleaf */
#ifdef RL_X86_HOST
    static int pinned = -1;
    if (pinned < 0) {
        const char *e = getenv("RELIFT_CPUID");
        pinned = e && strcmp(e, "model") == 0;
    }
    if (!pinned) {
        uint32_t r[4];
        uint32_t max = __get_cpuid_max(0, NULL), emax = __get_cpuid_max(0x80000000u, NULL);
        if (leaf == 0) {
            __cpuid(0, r[0], r[1], r[2], r[3]);
            r[0] = r[0] < 4 ? r[0] : 4;
            return r[reg];
        }
        if (leaf == 1 && max >= 1) {
            __cpuid(1, r[0], r[1], r[2], r[3]);
            r[1] &= 0x00ffffffu;
            r[2] &= ecx1;
            r[3] &= edx1;
            return r[reg];
        }
        if ((leaf == 2 || leaf == 3 || leaf == 4) && leaf <= max) {
            __cpuid_count(leaf, sub, r[0], r[1], r[2], r[3]);
            return r[reg];
        }
        if (leaf >= 0x80000000u && leaf <= 0x80000004u && leaf != 0x80000001u && leaf <= emax) {
            __cpuid(leaf, r[0], r[1], r[2], r[3]);
            if (leaf == 0x80000000u)
                r[0] = 0x80000004u;
            return r[reg];
        }
        if (leaf == 0x80000001u && leaf <= emax) {
            __cpuid(leaf, r[0], r[1], r[2], r[3]);
            r[2] = 0;
            r[3] &= CPUID_EXT_EDX_KEEP & edx1;
            return r[reg];
        }
        return 0;
    }
#endif
    return model_cpuid(leaf, reg, edx1, ecx1);
}

static uint32_t (*g_cpuid_hook)(uint32_t leaf, uint32_t sub, unsigned reg, uint32_t value);

#ifdef RL_CPUID_X64
void rl_x64_set_cpuid_hook(uint32_t (*hook)(uint32_t leaf, uint32_t sub, unsigned reg, uint32_t value)) { g_cpuid_hook = hook; }
#else
void rl_x86_set_cpuid_hook(uint32_t (*hook)(uint32_t leaf, uint32_t sub, unsigned reg, uint32_t value)) { g_cpuid_hook = hook; }
#endif

uint32_t rl_x86_cpuid(uint32_t leaf, uint32_t sub, unsigned reg, uint32_t edx1, uint32_t ecx1)
{
    if (reg >= 4)
        return 0;
    uint32_t v = base_cpuid(leaf, sub, reg, edx1, ecx1);
#ifdef RL_CPUID_X64
    if (leaf == 0x80000000u && reg == 0 && v < 0x80000001u)
        v = 0x80000001u;
    if (leaf == 0x80000001u && reg == 3)
        v |= CPUID_EXT_EDX_LONG;
#endif
    if (g_cpuid_hook)
        v = g_cpuid_hook(leaf, sub, reg, v);
    return v;
}

uint64_t rl_x86_rdtsc(void) { return rl_clock_ns(); }
