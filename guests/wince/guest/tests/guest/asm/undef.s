.syntax unified
.arch armv5te
.text
.arm
.globl start
start:
    cmp r0, #0
    cdpne p15, 0, c0, c1, c2, 0
    ldc p15, c1, [r0]
    stc p14, c2, [r1]
    add r0, r0, #1
    bx lr
