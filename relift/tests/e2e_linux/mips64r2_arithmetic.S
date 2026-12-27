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
    lui $10, 0x8000
    addiu $8, $10, -1
    addu $11, $8, $9
    expect $11, $10
    subu $11, $10, $9
    expect $11, $8
    addiu $12, $zero, 2
    add $11, $9, $9
    expect $11, $12
    addiu $13, $zero, -1
    addi $11, $12, -3
    expect $11, $13
    addiu $14, $zero, -2
    sub $11, $13, $9
    expect $11, $14
    dsll32 $10, $9, 0
    dsll32 $8, $12, 0
    daddu $11, $10, $10
    expect $11, $8
    daddiu $8, $10, -1
    dsubu $11, $10, $9
    expect $11, $8
    daddi $11, $10, -1
    expect $11, $8
    daddiu $8, $10, 1
    dadd $11, $10, $9
    expect $11, $8
    lui $8, 0xffff
    dsll $8, $8, 16
    daddiu $8, $8, 1
    dsub $11, $9, $10
    expect $11, $8
    addiu $a0, $zero, 1
#if ABI_BITS == 64
    dla $a1, message
#else
    la $a1, message
#endif
    addiu $a2, $zero, 16
    addiu $v0, $zero, WRITE_NR
    syscall
    bne $a3, $zero, fail
    addiu $a0, $zero, 28
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
message:
    .ascii "mips arithmetic\n"
