.option norelax
.option norvc
.text
.globl _start
.type _start, @function

.macro check_id nr, saved, step
    li s0, \step
    li a7, \nr
    ecall
    bltz a0, fail
    mv \saved, a0
.endm

.macro check_ids nr, real, effective, step
    li s0, \step
    addi a0, sp, 0
    addi a1, sp, 4
    addi a2, sp, 8
    li a7, \nr
    ecall
    bnez a0, fail
    lw t0, 0(sp)
    bne t0, \real, fail
    lw t0, 4(sp)
    bne t0, \effective, fail
    lw t0, 12(sp)
    li t1, 197
    bne t0, t1, fail
    li a0, 0
    addi a1, sp, 4
    addi a2, sp, 8
    li a7, \nr
    ecall
    li t0, -14
    bne a0, t0, fail
.endm

_start:
    addi sp, sp, -16
    li t0, 197
    sw t0, 12(sp)
    check_id 172, s1, 101
    check_id 178, s2, 102
    bne s1, s2, fail
    check_id 173, s2, 103
    beqz s2, fail
    check_id 174, s1, 104
    check_id 175, s2, 105
    check_ids 148, s1, s2, 106
    check_id 176, s1, 107
    check_id 177, s2, 108
    check_ids 150, s1, s2, 109
    li a0, 1
    la a1, msg
    li a2, 10
    li a7, 64
    ecall
    li a0, 13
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
    .ascii "riscv ids\n"
