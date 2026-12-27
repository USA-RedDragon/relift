.set noreorder
.set noat
.text
.globl _start
_start:
    rdhwr $t0, $29
    bne $t0, $zero, fail
    nop
    lui $s0, 0x8123
    ori $s0, $s0, 0x4567
    addu $a0, $s0, $zero
    addiu $v0, $zero, 4283
    syscall
    bne $a3, $zero, fail
    rdhwr $t0, $29
    bne $v0, $zero, fail
    nop
    bne $t0, $s0, fail
    nop
    addiu $a0, $zero, 0
    addiu $v0, $zero, 4283
    syscall
    rdhwr $t0, $29
    bne $t0, $zero, fail
    nop
    lui $a1, %hi(message)
    addiu $a1, $a1, %lo(message)
    addiu $a0, $zero, 1
    addiu $a2, $zero, 9
    addiu $v0, $zero, 4004
    syscall
    addiu $a0, $zero, 25
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.section .rodata
message:
    .ascii "mips tls\n"
