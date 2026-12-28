.option norelax
.option norvc
.text
.globl _start
.type _start, @function

_start:
    li s0, 101
    li a0, 38
    li a1, 1
    li a2, 0
    li a3, 0
    li a4, 0
    li a7, 167
    ecall
    bnez a0, fail
    li s0, 102
    li a0, 1
    li a1, 0
    la a2, prog
    li a7, 277
    ecall
    bnez a0, fail
    li s0, 103
    li a0, 21
    li a7, 167
    ecall
    li t0, 2
    bne a0, t0, fail
    li s0, 104
    li a7, 173
    ecall
    li t0, -99
    bne a0, t0, fail
    li a0, 1
    la a1, msg
    li a2, 14
    li a7, 64
    ecall
    li a0, 16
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
    .ascii "riscv seccomp\n"

.section .data
.balign 8
prog:
    .short 6
#if __riscv_xlen == 64
    .zero 6
    .dword filter
#define AUDIT_ARCH 0xc00000f3
#else
    .zero 2
    .word filter
#define AUDIT_ARCH 0x400000f3
#endif
filter:
    .short 0x20
    .byte 0, 0
    .word 4
    .short 0x15
    .byte 0, 3
    .word AUDIT_ARCH
    .short 0x20
    .byte 0, 0
    .word 0
    .short 0x15
    .byte 0, 1
    .word 173
    .short 0x06
    .byte 0, 0
    .word 0x00050063
    .short 0x06
    .byte 0, 0
    .word 0x7fff0000
