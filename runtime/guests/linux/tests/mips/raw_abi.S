.set noreorder
.set nomacro
.option pic0
.text
.globl _start
.ent _start
_start:
    addiu $4, $0, -1
    lui $5, %hi(msg)
    addiu $5, $5, %lo(msg)
    addiu $6, $0, 9
    addiu $2, $0, ABI_WRITE
    syscall
    addiu $8, $0, 1
    bne $7, $8, fail
    nop
    addiu $8, $0, 9
    bne $2, $8, fail
    nop
    addiu $2, $0, ABI_UNKNOWN
    syscall
    addiu $8, $0, 1
    bne $7, $8, fail
    nop
    addiu $8, $0, 89
    bne $2, $8, fail
    nop
    addiu $4, $0, 1
    lui $5, %hi(stat)
    addiu $5, $5, %lo(stat)
    addiu $2, $0, ABI_FSTAT
    syscall
    bne $7, $0, fail
    nop
    bne $2, $0, fail
    nop
    lui $8, %hi(stat)
    addiu $8, $8, %lo(stat)
    lw $9, 24($8)
    andi $9, $9, 0xf000
    addiu $10, $0, 0x1000
    bne $9, $10, fail
    nop
    lbu $9, 104($8)
    addiu $10, $0, 165
    bne $9, $10, fail
    nop
    addiu $4, $0, 1
    lui $5, %hi(msg)
    addiu $5, $5, %lo(msg)
    addiu $6, $0, 9
    addiu $2, $0, ABI_WRITE
    addiu $7, $0, 1
    syscall
    bne $7, $0, fail
    nop
    addiu $8, $0, 9
    bne $2, $8, fail
    nop
    addiu $4, $0, 12
    addiu $2, $0, ABI_EXIT_GROUP
    syscall
fail:
    addiu $4, $0, 106
    addiu $2, $0, ABI_EXIT
    syscall
    b fail
    nop
.end _start
.section .rodata
msg:
    .ascii "mips abi\n"
.data
.balign 8
stat:
    .space 104
    .byte 165
