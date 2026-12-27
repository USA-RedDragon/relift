.set noreorder
.set noat
.text
.globl _start
.ent _start

.macro row op, rd, pred
    lui $t0, 0x89ab
    addiu $t0, $t0, 0x4567
    addiu $t1, $zero, \pred
    addiu $t2, $zero, 42
    \op \rd, $t0, $t1
    sw $t0, 0($s0)
    sw $t1, 4($s0)
    sw $t2, 8($s0)
    sw $zero, 12($s0)
    addiu $s0, $s0, 16
.endm

.macro matrix op
    row \op, $t2, 0
    row \op, $t2, -1
    row \op, $t0, 0
    row \op, $t0, -1
    row \op, $t1, 0
    row \op, $t1, -1
    row \op, $zero, 0
    row \op, $zero, -1
.endm

_start:
    lui $s0, %hi(records)
    addiu $s0, $s0, %lo(records)
    matrix movn
    matrix movz
    li $v0, 4004
    li $a0, 1
    lui $a1, %hi(records)
    addiu $a1, $a1, %lo(records)
    li $a2, 256
    syscall
    bne $a3, $zero, fail
    nop
    bne $v0, $a2, fail
    nop
    li $a0, 0
    li $v0, 4001
    syscall
fail:
    li $a0, 1
    li $v0, 4001
    syscall
.end _start

.bss
.balign 4
records:
    .space 256
.section .note.GNU-stack,"",@progbits
