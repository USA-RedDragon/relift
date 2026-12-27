.set noreorder
.set noat
.text
.globl _start
_start:
    addiu $t0, $zero, -1
    tge $t0, $zero
    tgeu $zero, $t0
    tlt $zero, $t0
    tltu $t0, $zero
    teq $t0, $zero
    tne $t0, $t0
    tgei $t0, 0
    tgeiu $zero, -1
    tlti $zero, -1
    tltiu $t0, 0
    teqi $t0, 0
    tnei $t0, -1
    bne $t0, $zero, 1f
    teq $t0, $zero
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
1:
    lui $a1, %hi(message)
    addiu $a1, $a1, %lo(message)
    addiu $a0, $zero, 1
    addiu $a2, $zero, 10
    addiu $v0, $zero, 4004
    syscall
    addiu $a0, $zero, 18
    addiu $v0, $zero, EXIT_NR
    syscall
.section .rodata
message:
    .ascii "mips trap\n"
