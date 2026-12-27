.set noreorder
.set noat
.text
.globl _start
.type _start, @function
.macro taken op, reg
    \op \reg, 1f
    daddiu $12, $12, 1
    daddiu $12, $12, 64
1:
.endm
.macro fall op, reg
    \op \reg, fail
    daddiu $12, $12, 1
    daddiu $12, $12, 2
.endm
_start:
    daddiu $8, $zero, 1
    dsll32 $8, $8, 0
    daddiu $9, $zero, 1
    dsll32 $9, $9, 31
    daddiu $12, $zero, 0
    beq $8, $8, 1f
    daddiu $12, $12, 1
    daddiu $12, $12, 64
1:
    beq $8, $zero, fail
    daddiu $12, $12, 1
    daddiu $12, $12, 2
    taken bltz, $9
    fall bltz, $8
    taken bgez, $zero
    fall bgez, $9
    taken bgtz, $8
    fall bgtz, $zero
    taken blez, $zero
    fall blez, $8
    daddiu $14, $zero, 20
    bne $12, $14, fail
    nop
    addiu $a0, $zero, 1
#if ABI_BITS == 64
    dla $a1, message
#else
    la $a1, message
#endif
    addiu $a2, $zero, 14
    addiu $v0, $zero, WRITE_NR
    syscall
    bne $a3, $zero, fail
    addiu $a0, $zero, 35
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
message:
    .ascii "mips branches\n"
