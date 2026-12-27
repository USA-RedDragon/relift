#if __riscv_xlen == 64
#define LOAD ld
#else
#define LOAD lw
#endif

.option norelax
.option norvc
.text
.globl _start
.type _start, @function
_start:
    la tp, parent_tls
    li a0, 0x80011
    li a1, 0
    li a2, 0
    la a3, child_tls
    li a4, 0
    li a7, 220
    ecall
    bltz a0, fail
    beqz a0, child
    mv s0, a0
    LOAD t0, 0(tp)
    li t1, 84
    bne t0, t1, fail
    #if __riscv_xlen == 64
    la a1, status
    li a2, 0
    li a3, 0
    li a7, 260
    ecall
    bne a0, s0, fail
    la t0, status
    lw t1, 0(t0)
    li t2, 4096
    bne t1, t2, fail
    lbu t1, 4(t0)
#else
    li a0, 1
    mv a1, s0
    la a2, status
    li a3, 4
    li a4, 0
    li a7, 95
    ecall
    bnez a0, fail
    la t0, status
    lw t1, 0(t0)
    li t2, 17
    bne t1, t2, fail
    lw t1, 12(t0)
    bne t1, s0, fail
    lw t1, 20(t0)
    li t2, 16
    bne t1, t2, fail
    lbu t1, 128(t0)
#endif
    li t2, 165
    bne t1, t2, fail
    li a0, 1
    la a1, msg
    li a2, 10
    li a7, 64
    ecall
    li a0, 10
    li a7, 94
    ecall
child:
    LOAD t0, 0(tp)
    li t1, 91
    bne t0, t1, fail
    li a0, 16
    li a7, 93
    ecall
fail:
    li a0, 104
    li a7, 93
    ecall
    j fail
.size _start, . - _start
.section .rodata
msg:
    .ascii "riscv tls\n"
.balign 8
parent_tls:
    .quad 84
child_tls:
    .quad 91
.data
.balign 4
status:
#if __riscv_xlen == 64
    .space 4
#else
    .space 128
#endif
    .byte 165
