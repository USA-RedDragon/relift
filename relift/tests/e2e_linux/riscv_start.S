#if __riscv_xlen == 64
#define LOAD ld
#define WORD 8
#else
#define LOAD lw
#define WORD 4
#endif

.option norelax
.option norvc
.text
.globl _start
.type _start, @function
_start:
    andi t0, sp, 15
    bnez t0, fail
    LOAD t0, 0(sp)
    li t1, 1
    bne t0, t1, fail
    LOAD t0, WORD(sp)
    lbu t0, 0(t0)
    beqz t0, fail
    LOAD t0, (2 * WORD)(sp)
    bnez t0, fail
    addi t0, sp, (3 * WORD)
1:
    LOAD t1, 0(t0)
    addi t0, t0, WORD
    bnez t1, 1b
    li t2, 6
2:
    LOAD t1, 0(t0)
    beqz t1, fail
    beq t1, t2, 3f
    addi t0, t0, (2 * WORD)
    j 2b
3:
    LOAD t1, WORD(t0)
    li t2, 4096
    bne t1, t2, fail
    li a0, -1
    la a1, msg
    li a2, 12
    li a7, 64
    ecall
    li t0, -9
    bne a0, t0, fail
    li a0, 1
    la a1, msg
    li a2, 12
    li a7, 64
    ecall
    li t0, 12
    bne a0, t0, fail
    li a0, 7
    li a7, 94
    ecall
fail:
    li a0, 101
    li a7, 93
    ecall
    j fail
.size _start, . - _start
.section .rodata
msg:
    .ascii "riscv linux\n"
