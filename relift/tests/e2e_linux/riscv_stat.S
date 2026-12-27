.option norelax
.option norvc
.text
.globl _start
.type _start, @function
_start:
    li a0, -100
    la a1, absent
    la a2, stat
    li a3, 0
    li a7, 79
    ecall
    li t0, -2
    bne a0, t0, fail

    li a0, -100
    la a1, dir
    la a2, stat
    li a3, 0
    li a7, 79
    ecall
    bnez a0, fail
    la t0, stat
    lw t1, 16(t0)
    li t2, 0xf000
    and t1, t1, t2
    li t2, 0x4000
    bne t1, t2, fail
    lwu t1, 20(t0)
    beqz t1, fail
    lbu t1, 128(t0)
    li t2, 165
    bne t1, t2, fail

    li a0, 1
    la a1, stat
    li a7, 80
    ecall
    bnez a0, fail
    la t0, stat
    lw t1, 16(t0)
    li t2, 0xf000
    and t1, t1, t2
    li t2, 0x1000
    bne t1, t2, fail
    lbu t1, 128(t0)
    li t2, 165
    bne t1, t2, fail

    li a0, 1
    la a1, msg
    li a2, 11
    li a7, 64
    ecall
    li a0, 8
    li a7, 94
    ecall
fail:
    li a0, 102
    li a7, 93
    ecall
    j fail
.size _start, . - _start
.section .rodata
msg:
    .ascii "riscv stat\n"
absent:
    .asciz "rv64-stat-fixture-never-created"
dir:
    .asciz "."
.data
.balign 8
stat:
    .space 128
    .byte 165
