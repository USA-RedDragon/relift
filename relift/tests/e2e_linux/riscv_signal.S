#if __riscv_xlen == 64
#define LOAD ld
#define STORE sd
#define ACTION_BYTES 24
#define UC_PC 176
#define UC_TP 208
#define UC_S0 240
#else
#define LOAD lw
#define STORE sw
#define ACTION_BYTES 16
#define UC_PC 160
#define UC_TP 176
#define UC_S0 192
#endif

.option norelax
.option norvc
.text
.globl _start
.type _start, @function
_start:
    li tp, 53
    li s0, 61
    li a0, 10
    la a1, action
    la a2, old_action
    li a3, 8
    li a7, 134
    ecall
    bnez a0, fail
    la t0, old_action
    LOAD t1, 0(t0)
    bnez t1, fail
    lbu t1, ACTION_BYTES(t0)
    li t2, 165
    bne t1, t2, fail
    li a7, 172
    ecall
    blez a0, fail
    li a1, 10
    li a7, 129
    ecall
resumed:
    bnez a0, fail
    li t0, 73
    bne s0, t0, fail
    li t0, 53
    bne tp, t0, fail
    li a0, 1
    la a1, msg
    li a2, 13
    li a7, 64
    ecall
    li a0, 9
    li a7, 94
    ecall
fail:
    li a0, 103
    li a7, 93
    ecall
    j fail
.size _start, . - _start

.type handler, @function
handler:
    li t0, 10
    bne a0, t0, fail
    lw t1, 0(a1)
    bne t1, t0, fail
    andi t0, sp, 15
    bnez t0, fail
    LOAD t0, UC_PC(a2)
    la t1, resumed
    bne t0, t1, fail
    LOAD t0, UC_TP(a2)
    li t1, 53
    bne t0, t1, fail
    LOAD t0, UC_S0(a2)
    li t1, 61
    bne t0, t1, fail
    li t0, 73
    STORE t0, UC_S0(a2)
    li tp, 97
    ret
.size handler, . - handler
.section .rodata
msg:
    .ascii "riscv signal\n"
.balign 8
action:
#if __riscv_xlen == 64
    .quad handler, 4, 2048
#else
    .word handler, 4, 2048, 0
#endif
.data
.balign 8
old_action:
    .space ACTION_BYTES
    .byte 165
