.set noreorder
.set noat
.text
.globl _start
_start:
    addiu $t0, $zero, 1
    beql $t0, $zero, fail
    sync 0
    bnel $t0, $zero, 1f
    sync 0
    bne $t0, $zero, fail
    nop
1:
    sync 0
    lui $a1, %hi(message)
    addiu $a1, $a1, %lo(message)
    addiu $a0, $zero, 1
    addiu $a2, $zero, 10
    addiu $v0, $zero, 4004
    syscall
    addiu $a0, $zero, 20
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.section .rodata
message:
    .ascii "mips sync\n"
