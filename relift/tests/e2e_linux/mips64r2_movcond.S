.set noreorder
.set noat
.text
.globl _start
.type _start, @function
.macro expect actual, expected
    bne \actual, \expected, fail
    nop
.endm
_start:
    addiu $9, $zero, 1
    dsll32 $9, $9, 0
    ori $8, $9, 0x5678
    daddiu $10, $zero, -5
    movn $10, $8, $9
    expect $10, $8
    movn $10, $zero, $zero
    expect $10, $8
    movz $10, $zero, $9
    expect $10, $8
    movz $10, $9, $zero
    expect $10, $9
    movn $9, $8, $9
    expect $9, $8
    daddiu $11, $zero, 0
    movz $11, $8, $11
    expect $11, $8
    addiu $12, $zero, 1
    movn $zero, $8, $9
    movz $zero, $8, $zero
    addiu $13, $zero, 1
    expect $13, $12
    addiu $a0, $zero, 1
#if ABI_BITS == 64
    dla $a1, message
#else
    la $a1, message
#endif
    addiu $a2, $zero, 13
    addiu $v0, $zero, WRITE_NR
    syscall
    bne $a3, $zero, fail
    addiu $a0, $zero, 34
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
message:
    .ascii "mips movcond\n"
