#ifndef RELIFT_PPC_VMX_ESTIMATES_H
#define RELIFT_PPC_VMX_ESTIMATES_H

#include "generated_vmx.h"

enum { VMX_UNIT = 1u << 23, VMX_INFINITY = 255u * VMX_UNIT };

/* Exact samples need no rounding except on gradual underflow. */
static inline uint32_t vmx_pack(uint32_t sign, int exponent, uint32_t fraction, unsigned shift)
{
    if (!shift) return sign | ((uint32_t)exponent << 23) | fraction;
    uint32_t sample = VMX_UNIT + fraction, spacing = 1u << shift;
    uint32_t q = sample / spacing, twice = 2 * (sample % spacing);
    return sign | (q + (twice > spacing || (twice == spacing && q % 2)));
}

static inline uint32_t vmx_power(uint32_t x)
{
    uint32_t mag = x & 0x7fffffffu;
    if (mag >= 134u * VMX_UNIT) {
        if (mag > VMX_INFINITY) return x | (VMX_UNIT / 2);
        return x >> 31 ? 0 : VMX_INFINITY;
    }
    unsigned distance = 127 + 23 - VMX_EXP_PHASE - (mag >> 23);
    int ticks = (int)((VMX_UNIT | (mag % VMX_UNIT)) >> (distance < 31 ? distance : 31));
    int phase = x >> 31 ? -ticks : ticks;
    unsigned index = ((uint32_t)phase >> (VMX_EXP_PHASE - VMX_EXP_BITS)) % (1u << VMX_EXP_BITS);
    int exponent = (127 * (1 << VMX_EXP_PHASE) + phase) >> VMX_EXP_PHASE;
    uint32_t word = vmx_pack(0, exponent, (uint32_t)VMX_EXP[index] << VMX_EXP_ZEROS, 0);
    return exponent < 1 ? 0 : word;
}

static inline uint32_t vmx_logarithm(int e, uint32_t f)
{
    unsigned index = f >> (23 - VMX_LOG_BITS);
    int fixed = e * VMX_UNIT + (VMX_LOG[index] << VMX_LOG_ZEROS);
    uint32_t mag = (uint32_t)(fixed < 0 ? -fixed : fixed);
    int shift = __builtin_clz(mag | 1u);
    uint32_t frac = ((mag << shift) >> 8) % VMX_UNIT;
    uint32_t word = vmx_pack((uint32_t)fixed & 0x80000000u, 135 - shift, frac, 0);
    return mag ? word : 0;
}

static inline uint32_t vmx_lane(uint64_t op, uint32_t x, bool nj)
{
    if (op >= 3) return vmx_power(x);
    uint32_t sign = x & 0x80000000u, mag = x ^ sign;
    int e = (int)(mag >> 23) - 127;
    uint32_t f = mag % VMX_UNIT;
    if (mag - VMX_UNIT >= VMX_INFINITY - VMX_UNIT) {
        if (mag > VMX_INFINITY) return x | (VMX_UNIT / 2);
        if (!mag || (nj && mag < VMX_UNIT)) return op == 2 ? 0xff800000u : sign | VMX_INFINITY;
        if (mag == VMX_INFINITY) {
            if (!op) return sign;
            if (sign) return 0x7fc00000u;
            return op == 1 ? 0 : VMX_INFINITY;
        }
        int shift = __builtin_clz(mag) - 8;
        e = -126 - shift;
        f = (mag << shift) % VMX_UNIT;
    }
    if (op == 0) {
        unsigned index = f >> (23 - VMX_INV_BITS);
        uint32_t fraction = VMX_INV_MIN[index >> VMX_INV_BLOCK] + VMX_INV[index];
        int exponent = 126 - e;
        if ((unsigned)exponent - 1 >= 254) {
            if (exponent >= 255) return sign | VMX_INFINITY;
            if (nj) return sign;
            return vmx_pack(sign, 0, fraction, (unsigned)(1 - exponent));
        }
        return vmx_pack(sign, exponent, fraction, 0);
    }
    uint32_t word;
    if (op == 1) {
        unsigned key = (((unsigned)e & 1) << VMX_ROOT_BITS) | (f >> (23 - VMX_ROOT_BITS));
        uint32_t fraction = VMX_ROOT_MIN[key >> VMX_ROOT_BLOCK] + VMX_ROOT[key];
        word = vmx_pack(0, (253 - e) / 2, fraction, 0);
    } else {
        word = vmx_logarithm(e, f);
    }
    return sign ? 0x7fc00000u : word;
}
#endif
