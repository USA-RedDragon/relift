.syntax unified
.arch armv5te
.text
.arm
.globl start
start:
    mrc p15, 0, r0, c0, c0, 0
    mcr p15, 0, r0, c7, c10, 4
    mcr p15, 0, r0, c7, c5, 0
    mrc p14, 0, r1, c1, c0, 0
    mcr p14, 0, r1, c2, c0, 0
    mrc p15, 0, apsr_nzcv, c1, c0, 0
    mcrne p15, 0, r2, c8, c7, 0
    bx lr
.org 0x40
refused:
    .word 0xee200010
    .word 0xee200110
    ldc p15, c1, [r0]
    stc p14, c2, [r1]
    cdp p15, 0, c0, c1, c2, 0
    .word 0xee100a10
    .word 0xed900a00
    mcr p7, 0, r0, c0, c0, 0
    bx lr
