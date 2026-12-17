#ifndef RELIFT_PPC_VMX_ESTIMATES_H
#define RELIFT_PPC_VMX_ESTIMATES_H

#include "generated_vmx.h"

enum { VMX_UNIT = 1u << 23, VMX_INFINITY = 255u * VMX_UNIT };

/* n * 2^scale, rounded once at the destination spacing. */
static uint32_t vmx_pack(uint32_t sign, uint32_t n, int scale, bool flush)
{
    if (!n) return sign;
    int top = 31 - __builtin_clz(n) + scale;
    if (top >= 128) return sign | VMX_INFINITY;
    if (flush && top < -126) return sign;
    int grid = top < -126 ? -149 : top - 23;
    int shift = grid - scale;
    uint32_t rounded;
    if (shift <= 0) {
        rounded = n << -shift;
    } else {
        uint64_t step = UINT64_C(1) << shift;
        uint64_t q = n / step, twice = 2 * (n % step);
        rounded = (uint32_t)(q + (twice > step || (twice == step && q % 2)));
    }
    return sign | ((uint32_t)(grid + 149) * VMX_UNIT + rounded);
}

static uint32_t vmx_power(uint32_t sign, uint32_t m, int e)
{
    if (e >= 7) return sign ? 0 : VMX_INFINITY;
    int shift = 23 - VMX_EXP_BITS - e;
    int ticks = shift >= 24 ? 0 : (int)(m >> shift);
    int x = sign ? -ticks : ticks;
    unsigned phase = (uint32_t)x % (1u << VMX_EXP_BITS);
    int whole = (x - (int)phase) / (1 << VMX_EXP_BITS);
    return vmx_pack(0, VMX_UNIT + VMX_EXP[phase], whole - 23, true);
}

static uint32_t vmx_lane(uint64_t op, uint32_t x, bool nj)
{
    uint32_t sign = x & 0x80000000u, mag = x ^ sign;
    if (mag > VMX_INFINITY) return x | (VMX_UNIT / 2);
    if (!mag || (nj && mag < VMX_UNIT)) {
        if (op == 2) return 0xff800000u;
        return op < 2 ? sign | VMX_INFINITY : 127 * VMX_UNIT;
    }
    if (sign && (op == 1 || op == 2)) return 0x7fc00000u;
    if (mag == VMX_INFINITY) {
        if (op < 2) return sign;
        return sign ? 0 : VMX_INFINITY;
    }
    int e = (int)(mag >> 23) - 127;
    uint32_t m = VMX_UNIT | (mag % VMX_UNIT);
    if (mag < VMX_UNIT) {
        int shift = __builtin_clz(mag) - 8;
        m = mag << shift;
        e = -126 - shift;
    }
    uint32_t f = m - VMX_UNIT;
    switch (op) {
    case 0:
        return vmx_pack(sign, VMX_UNIT + VMX_INV[f >> (23 - VMX_INV_BITS)], -24 - e, nj);
    case 1: {
        unsigned octave = (unsigned)e % 2;
        unsigned key = (octave << VMX_ROOT_BITS) + (f >> (23 - VMX_ROOT_BITS));
        return vmx_pack(0, VMX_UNIT + VMX_ROOT[key], -24 - (e - (int)octave) / 2, nj);
    }
    case 2: {
        int q = e * VMX_UNIT + (int)VMX_LOG[f >> (23 - VMX_LOG_BITS)];
        return vmx_pack((uint32_t)q & 0x80000000u, (uint32_t)(q < 0 ? -q : q), -23, nj);
    }
    default:
        return vmx_power(sign, m, e);
    }
}
#endif
