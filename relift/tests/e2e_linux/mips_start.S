.set noreorder
.text
.globl _start
.ent _start
_start:
    lw $8, 0($sp)
    addiu $9, $zero, 1
    bne $8, $9, bad
    addiu $10, $zero, -1
    addiu $4, $zero, -1
    lui $5, %hi(message)
    addiu $5, $5, %lo(message)
    addiu $6, $zero, 11
    addiu $2, $zero, 4004
    syscall
    bne $7, $9, bad
    addiu $8, $zero, 9
    bne $2, $8, bad
    sll $zero, $zero, 0
    bne $10, $zero, write_ok
    addiu $4, $zero, 1
    addiu $4, $zero, -1
write_ok:
    addiu $2, $zero, 4004
    syscall
    bne $7, $zero, bad
    sll $zero, $zero, 0
    bne $2, $6, bad
    sll $zero, $zero, 0
    addiu $4, $zero, 12
    addiu $2, $zero, EXIT_NR
    syscall
bad:
    addiu $4, $zero, 104
    addiu $2, $zero, 4246
    syscall
.end _start
.section .rodata
message:
    .ascii "mips linux\n"
