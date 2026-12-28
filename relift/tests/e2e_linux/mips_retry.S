.set noreorder
.set noat
.text
.globl _start
.type _start, @function
_start:
    addiu $4, $zero, 5
    la $5, action
    move $6, $zero
    addiu $7, $zero, 16
    addiu $2, $zero, 4194
    syscall
    bne $7, $zero, fail
    nop
    j fault
    nop
.size _start, .-_start
.globl fault
.type fault, @function
fault:
    teq $zero, $zero, 0
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size fault, .-fault
.type handler, @function
handler:
    la $8, seen
    lw $9, 0($8)
    bne $9, $zero, again
    addiu $9, $zero, 1
    sw $9, 0($8)
    addiu $2, $zero, 4193
    syscall
    j fail
    nop
again:
    addiu $4, $zero, 1
    la $5, msg
    addiu $6, $zero, 1
    addiu $2, $zero, 4004
    syscall
    addiu $4, $zero, 59
    addiu $2, $zero, EXIT_NR
    syscall
.size handler, .-handler
.section .rodata
.balign 4
action: .word 8, handler, 0, 0, 0, 0
msg: .ascii "R"
.bss
.balign 4
seen: .space 4
