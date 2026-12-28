.option norelax
.option norvc
.text
.globl _start
.type _start, @function

.macro check nr, arg, expected, step
    li s0, \step
    li a0, \arg
    li a7, \nr
    ecall
    li t0, \expected
    bne a0, t0, fail
.endm

_start:
    check 124, 0, 0, 101
    check 120, 0, 0, 102
    check 120, -1, -22, 103
    check 125, 0, 0, 104
    check 125, 1, 99, 105
    check 125, -1, -22, 106
    check 126, 0, 0, 107
    check 126, 2, 1, 108
    check 126, -1, -22, 109
    li a0, 1
    la a1, msg
    li a2, 12
    li a7, 64
    ecall
    li a0, 12
    li a7, 94
    ecall
fail:
    mv a0, s0
    li a7, 94
    ecall
    j fail
.size _start, . - _start

.section .rodata
msg:
    .ascii "riscv sched\n"
