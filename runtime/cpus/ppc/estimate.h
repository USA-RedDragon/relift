#ifndef RL_PPC_ESTIMATE_H
#define RL_PPC_ESTIMATE_H

/* Bit-level PowerPC reciprocal estimates. See cpus/ppc/SPEC.md. */
#include "estimate_data.h"

/* Normalize a finite nonzero subnormal without any host FP or CLZ builtin. */
static uint64_t ppc_estimate_normalize_subnormal(uint64_t fraction, unsigned width, int *exponent) {
    const uint64_t hidden = UINT64_C(1) << width;
    *exponent = 1;
    do {
        fraction <<= 1;
        --*exponent;
    } while (fraction < hidden);
    return fraction - hidden;
}

static uint64_t ppc_estimate_widen_finite32(uint32_t magnitude) {
    if (magnitude == 0)
        return 0;
    int exponent = (int)(magnitude >> 23);
    uint64_t fraction = magnitude & UINT32_C(0x007fffff);
    if (exponent == 0)
        fraction = ppc_estimate_normalize_subnormal(fraction, 23, &exponent);
    /* Binary32 subnormals also widen to normal binary64 values. */
    return ((uint64_t)(exponent + 896) << 52) | (fraction << 29);
}

static rl_u128 ppc_scalar_reciprocal(bool square_root, uint64_t b, bool xenon, bool ni) {
    const rl_u128 range_status = (rl_u128)0x10 << 64;
    const uint64_t sign = b & (UINT64_C(1) << 63);
    int exponent = (int)((b >> 52) & 0x7ff);
    uint64_t fraction = b & ((UINT64_C(1) << 52) - 1);
    /* Scalar instruction-level exceptional results are supplied by the caller. */
    if (exponent == 2047 || (exponent == 0 && fraction == 0))
        return 0;

    if (square_root) {
        uint64_t estimate;
        if (xenon) {
            if (exponent == 0)
                return range_status;
            /* Xenon's bank order is the reverse of the 750's. */
            unsigned row = 8 * (1 - (unsigned)exponent % 2) + (unsigned)(fraction >> 49);
            estimate = RSQRTE_XENON[row] << 32;
        } else {
            if (exponent == 0)
                fraction = ppc_estimate_normalize_subnormal(fraction, 52, &exponent);
            /* Parity also works for a negative normalized exponent. */
            unsigned row = 16 * ((unsigned)exponent % 2) + (unsigned)(fraction >> 48);
            int64_t t = (int64_t)((fraction >> 37) & 0x7ff);
            estimate = (uint64_t)(RSQRTE_750[row][0] + RSQRTE_750[row][1] * t) << 26;
        }
        return ((uint64_t)((3068 - exponent) / 2) << 52) | estimate;
    }

    if (xenon) {
        if (exponent < 895 || exponent > 1148)
            return range_status;
        return sign | ((uint64_t)(2045 - exponent) << 52) |
               ((uint64_t)RES_XENON[fraction >> 45] << 29);
    }

    if (exponent < 895)
        return sign | ppc_estimate_widen_finite32(UINT32_C(0x7f7fffff));
    if (exponent >= 1172 || (ni && exponent >= 1149))
        return sign;

    const int64_t *row = RES_750[fraction >> 47];
    int64_t t = (int64_t)((fraction >> 37) & 0x3ff);
    uint32_t estimate = (uint32_t)((row[0] + row[1] * t) / 2);
    int result_exponent = 1149 - exponent;
    uint32_t magnitude = result_exponent > 0
        ? ((uint32_t)result_exponent << 23) | estimate
        : (UINT32_C(0x00800000) | estimate) >> (1 - result_exponent);
    return sign | ppc_estimate_widen_finite32(magnitude);
}


#endif
