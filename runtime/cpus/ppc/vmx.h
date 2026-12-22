#ifndef VMX_ESTIMATE_LANE_H
#define VMX_ESTIMATE_LANE_H

#include <stdbool.h>
#include <stdint.h>
#include "generated_vmx.h"

/* Encode units * 2^(e-23). The only small exponents here are from
 * reciprocal (e >= -128); log magnitudes fit in 31 bits. */
static inline uint32_t vmx_pack_units(uint32_t units, int e, int nj)
{
    const uint32_t one = 0x800000u;
    if (!units) return 0;
    while (units < one) {
        units <<= 1;
        --e;
    }
    unsigned drop = 0;
    while ((units >> drop) >= 2u * one || e < -126) {
        ++drop;
        ++e;
    }
    if (e > 127) return 0x7f800000u;
    if (drop) {
        uint32_t half = UINT32_C(1) << (drop - 1);
        uint32_t tail = units & (2u * half - 1);
        units >>= drop;
        if (tail > half || (tail == half && (units & 1))) ++units;
    }
    /* Addition carries a rounded significand into the next exponent,
     * including a subnormal rounded up to the smallest normal. */
    if (nj && units < one) return 0;
    return ((uint32_t)(e + 126) << 23) + units;
}

/* Selectors: 0 reciprocal, 1 reciprocal square root, 2 log2, 3 exp2. */
static inline uint32_t vmx_estimate(uint32_t operand, unsigned selector, int nj)
{
    const uint32_t infinity = 0x7f800000u;
    const uint32_t sign = operand & 0x80000000u;
    const uint32_t mag = operand & 0x7fffffffu;
    if (mag > infinity)
        return operand | 0x400000u;
    if (mag == 0 || (nj && mag < 0x800000u)) {
        if (selector == 3) return 0x3f800000u;
        if (selector == 2) return 0xff800000u;
        return sign | infinity;
    }
    if (sign && (selector == 1 || selector == 2))
        return 0x7fc00000u;
    if (mag == infinity) {
        if (selector == 0) return sign;
        if (selector == 1 || sign) return 0;
        return infinity;
    }
    int e = (int)(mag >> 23) - 127;
    uint32_t frac = mag & 0x7fffffu;
    if (e == -127) {
        e = -126;
        while (frac < 0x800000u) {
            frac <<= 1;
            --e;
        }
        frac -= 0x800000u;
    }
    if (selector == 0) {
        uint32_t units = 0x800000u + sample_recip[frac >> 9];
        return sign | vmx_pack_units(units, -1 - e, nj);
    }
    if (selector == 1) {
        int odd = e % 2 != 0;
        unsigned row = (unsigned)odd * 16384u + (frac >> 9);
        return vmx_pack_units(0x800000u + sample_root[row], -1 - (e - odd) / 2, nj);
    }
    if (selector == 2) {
        int32_t sum = (int32_t)e * INT32_C(8388608) + (int32_t)sample_log[frac >> 12];
        if (sum < 0) return 0x80000000u | vmx_pack_units((uint32_t)-sum, 0, nj);
        return vmx_pack_units((uint32_t)sum, 0, nj);
    }
    /* Truncate the magnitude first, then restore the sign. The low 15
     * bits modulo 2^15 give the nonnegative phase even for negative x. */
    if (e >= 7) return sign ? 0 : infinity;
    int32_t ticks = e < -15 ? 0 : (int32_t)((0x800000u + frac) >> (8 - e));
    if (sign) ticks = -ticks;
    uint32_t phase = (uint32_t)ticks & 0x7fffu;
    int base = (int)((ticks - (int32_t)phase) / INT32_C(32768));
    if (base < -126) return 0;
    return vmx_pack_units(0x800000u + sample_exp[phase], base, nj);
}

/* All kinds above log2 select exp2. Clamp before narrowing the ABI word. */
static inline uint32_t vmx_lane(uint64_t op, uint32_t x, bool nj)
{
    return vmx_estimate(x, op < 3 ? (unsigned)op : 3u, nj);
}

#endif
