.set noreorder
.set noat
.text
.globl _start
_start:
    addiu $sp, $sp, -128
    lui $s0, 0xa5a5
    ori $s0, $s0, 0xa5a5
    sw $s0, 0($sp)
    sw $s0, 8($sp)
    sw $s0, 112($sp)
    addiu $v0, $zero, 4215
    addiu $a0, $zero, -1
    addiu $a1, $sp, 8
    syscall
    addiu $t0, $zero, 1
    bne $a3, $t0, fail
    addiu $t0, $zero, 9
    bne $v0, $t0, fail
    lw $t0, 8($sp)
    bne $t0, $s0, fail
    nop
    addiu $v0, $zero, 4215
    addiu $a0, $zero, 1
    addiu $a1, $zero, -1
    syscall
    addiu $t0, $zero, 1
    bne $a3, $t0, fail
    addiu $t0, $zero, 14
    bne $v0, $t0, fail
    nop
    addiu $v0, $zero, 4215
    addiu $a0, $zero, 1
    addiu $a1, $sp, 8
    syscall
    bne $a3, $zero, fail
    nop
    bne $v0, $zero, fail
    lw $t0, 0($sp)
    bne $t0, $s0, fail
    lw $t0, 112($sp)
    bne $t0, $s0, fail
    lw $t0, 32($sp)
    andi $t0, $t0, 0xf000
    addiu $t1, $zero, 0x1000
    bne $t0, $t1, fail
    lw $t0, 64($sp)
    bne $t0, $zero, fail
    lw $t0, 68($sp)
    bne $t0, $zero, fail
    lw $t0, 96($sp)
    beq $t0, $zero, fail
    nop
    lui $a1, %hi(message)
    addiu $a1, $a1, %lo(message)
    addiu $a0, $zero, 1
    addiu $a2, $zero, 12
    addiu $v0, $zero, 4004
    syscall
    addiu $a0, $zero, 24
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.section .rodata
message:
    .ascii "mips stat64\n"
