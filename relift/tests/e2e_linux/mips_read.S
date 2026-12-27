.set noreorder
.set noat
.text
.globl _start
.type _start, @function
_start:
    addiu $sp, $sp, -16
    addiu $8, $zero, 85
    sb $8, 4($sp)
    addiu $4, $zero, -1
    addu $5, $sp, $zero
    addiu $6, $zero, 1
    addiu $2, $zero, 4003
    syscall
    addiu $9, $zero, 1
    bne $7, $9, fail
    addiu $9, $zero, 9
    bne $2, $9, fail
    nop
    addu $4, $zero, $zero
    addu $5, $sp, $zero
    addiu $6, $zero, 5
    addiu $2, $zero, 4003
    syscall
    bne $7, $zero, fail
    addiu $9, $zero, 4
    bne $2, $9, fail
    nop
    addu $4, $zero, $zero
    addiu $5, $sp, 4
    addiu $6, $zero, 1
    addiu $2, $zero, 4003
    syscall
    bne $7, $zero, fail
    nop
    bne $2, $zero, fail
    lbu $9, 4($sp)
    bne $8, $9, fail
    nop
    addiu $4, $zero, 1
    addu $5, $sp, $zero
    addiu $6, $zero, 4
    addiu $2, $zero, 4004
    syscall
    bne $7, $zero, fail
    addiu $4, $zero, 37
    addiu $2, $zero, EXIT_NR
    syscall
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
