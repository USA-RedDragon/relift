.option norelax
.option norvc
.text
.globl _start
.type _start, @function

#if __riscv_xlen == 32
#define SIGTIMEDWAIT 421
#else
#define SIGTIMEDWAIT 137
#endif

_start:
    addi sp, sp, -32
    li t0, 512
    sw t0, 0(sp)
    sw zero, 4(sp)
    sw zero, 16(sp)
    sw zero, 20(sp)
    sw zero, 24(sp)
    sw zero, 28(sp)
    li s0, 101
    li a0, 0
    mv a1, sp
    addi a2, sp, 8
    li a3, 7
    li a7, 135
    ecall
    li t0, -22
    bne a0, t0, fail
    li a0, 0
    mv a1, sp
    addi a2, sp, 8
    li a3, 8
    li a7, 135
    ecall
    bnez a0, fail
    lw t0, 8(sp)
    andi t0, t0, 512
    bnez t0, fail
    li s0, 102
    li a7, 172
    ecall
    mv s1, a0
    li a7, 178
    ecall
    mv a1, a0
    mv a0, s1
    li a2, 10
    li a7, 131
    ecall
    bnez a0, fail
    li s0, 103
    addi a0, sp, 8
    li a1, 8
    li a7, 136
    ecall
    bnez a0, fail
    lw t0, 8(sp)
    andi t0, t0, 512
    beqz t0, fail
    li s0, 104
    mv a0, sp
    li a1, 0
    addi a2, sp, 16
    li a3, 8
    li a7, SIGTIMEDWAIT
    ecall
    li t0, 10
    bne a0, t0, fail
    mv a0, sp
    li a1, 0
    addi a2, sp, 16
    li a3, 8
    li a7, SIGTIMEDWAIT
    ecall
    li t0, -11
    bne a0, t0, fail
    li a0, 1
    la a1, msg
    li a2, 14
    li a7, 64
    ecall
    li a0, 14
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
    .ascii "riscv sigwait\n"
