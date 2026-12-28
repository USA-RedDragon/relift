.set noreorder
.set noat
.text
.globl _start
.type _start, @function
_start:
    daddiu $4, $sp, -64
#if ABI_BITS == 64
    addiu $2, $zero, 5242
#else
    addiu $2, $zero, 6246
#endif
    syscall
    bne $7, $zero, fail
    nop
    rdhwr $8, $29
    daddiu $9, $sp, -64
    bne $8, $9, fail
    addiu $9, $zero, 84
    sb $9, 0($8)
    addiu $4, $zero, 1
    daddu $5, $8, $zero
    addiu $6, $zero, 1
    addiu $2, $zero, WRITE_NR
    syscall
    addiu $4, $zero, 50
    addiu $2, $zero, EXIT_NR
    syscall
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
