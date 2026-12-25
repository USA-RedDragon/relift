.syntax unified
.arch armv6k
.fpu vfpv2
.text
.arm
.globl start
start:
    vmrs r3, fpexc
    vldr d0, [r0]
    vldr d1, [r0, #8]
    vadd.f64 d2, d0, d1
    vsqrt.f64 d3, d2
    vmul.f32 s8, s0, s1
    vstr d3, [r0, #16]
    vmov r1, s8
    bx lr
