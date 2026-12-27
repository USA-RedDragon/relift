.option norelax
.option norvc
.text
.globl _start
.type _start, @function
_start:
    li a0, -100
    la a1, absent
    li a2, 0
    li a3, 0x7ff
    la a4, stat
    li a7, 291
    ecall
    li t0, -2
    bne a0, t0, fail
    li a0, -100
    la a1, dir
    li a2, 0
    li a3, 0x7ff
    la a4, stat
    li a7, 291
    ecall
    bnez a0, fail
    la t0, stat
    lw t1, 0(t0)
    andi t1, t1, 7
    li t2, 7
    bne t1, t2, fail
    lw t1, 16(t0)
    beqz t1, fail
    lhu t1, 28(t0)
    li t2, 0xf000
    and t1, t1, t2
    li t2, 0x4000
    bne t1, t2, fail
    lbu t1, 256(t0)
    li t2, 165
    bne t1, t2, fail
    li a0, 1
    la a1, msg
    li a2, 12
    li a7, 64
    ecall
    li a0, 11
    li a7, 94
    ecall
fail:
    li a0, 105
    li a7, 93
    ecall
    j fail
.size _start, . - _start
.section .rodata
msg:
    .ascii "riscv statx\n"
absent:
    .asciz "rv32-statx-fixture-never-created"
dir:
    .asciz "."
.data
.balign 8
stat:
    .space 256
    .byte 165
