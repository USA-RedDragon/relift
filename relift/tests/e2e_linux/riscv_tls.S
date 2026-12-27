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
    ld t0, 0(tp)
    li t1, 84
    bne t0, t1, fail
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
    ld t0, 0(tp)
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
    .word 0
    .byte 165
