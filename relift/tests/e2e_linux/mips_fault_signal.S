.set noreorder
.set noat
.text
.globl _start
.type _start, @function
_start:
#if EXIT_NR == 4001
    addiu $4, $zero, 5
#else
    addiu $4, $zero, 5
    la $5, fallback_action
    addiu $6, $zero, 0
    addiu $7, $zero, 16
    addiu $2, $zero, 4194
    syscall
    bne $7, $zero, fail
    nop
    addiu $4, $zero, 8
#endif
    la $5, action
    addiu $6, $zero, 0
    addiu $7, $zero, 16
    addiu $2, $zero, 4194
    syscall
    bne $7, $zero, fail
    nop
fault:
#if EXIT_NR == 4001
    teq $zero, $zero, 0
#else
    teq $zero, $zero, 7
#endif
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
.type handler, @function
handler:
#if EXIT_NR == 4001
    addiu $8, $zero, 5
#else
    addiu $8, $zero, 8
    lw $9, 4($5)
    addiu $10, $zero, 1
    bne $9, $10, fail
    lw $9, 12($5)
    la $10, fault
    bne $9, $10, fail
    nop
#endif
    bne $4, $8, fail
    lw $9, 0($5)
    bne $9, $8, fail
    la $8, fault
#ifdef __MIPSEB__
    lw $9, 188($sp)
#else
    lw $9, 184($sp)
#endif
    bne $8, $9, fail
    nop
    addiu $4, $zero, 1
    la $5, msg
    addiu $6, $zero, 1
    addiu $2, $zero, 4004
    syscall
    addiu $4, $zero, 48
    addiu $2, $zero, EXIT_NR
    syscall
.size handler, .-handler
#if EXIT_NR != 4001
.type fallback, @function
fallback:
    addiu $8, $zero, 5
    bne $4, $8, fail
    lw $9, 4($5)
    addiu $8, $zero, 128
    bne $9, $8, fail
    nop
    addiu $4, $zero, 1
    la $5, fallback_msg
    addiu $6, $zero, 1
    addiu $2, $zero, 4004
    syscall
    addiu $4, $zero, 48
    addiu $2, $zero, EXIT_NR
    syscall
.size fallback, .-fallback
#endif
.section .rodata
.balign 4
action:
    .word 8, handler, 0, 0, 0, 0
msg:
    .ascii "X"
#if EXIT_NR != 4001
.balign 4
fallback_action:
    .word 8, fallback, 0, 0, 0, 0
fallback_msg:
    .ascii "Q"
#endif
