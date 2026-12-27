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
    addiu $8, $zero, 1
    lui $9, 0x8000
    addiu $11, $zero, 127
    addiu $15, $zero, -1
    sll $13, $8, 31
    expect $13, $9
    sllv $13, $8, $11
    expect $13, $9
    sra $13, $9, 31
    expect $13, $15
    srav $13, $9, $11
    expect $13, $15
    srl $13, $9, 31
    expect $13, $8
    srlv $13, $9, $11
    expect $13, $8
    dsll32 $10, $8, 31
    dsll32 $14, $8, 30
    dsllv $13, $8, $11
    expect $13, $10
    or $12, $14, $10
    dsra $13, $10, 1
    expect $13, $12
    dsra32 $13, $10, 31
    expect $13, $15
    dsrav $13, $10, $11
    expect $13, $15
    dsrl $13, $10, 1
    expect $13, $14
    dsrlv $13, $10, $11
    expect $13, $8
    addiu $a0, $zero, 1
#if ABI_BITS == 64
    dla $a1, message
#else
    la $a1, message
#endif
    addiu $a2, $zero, 12
    addiu $v0, $zero, WRITE_NR
    syscall
    bne $a3, $zero, fail
    addiu $a0, $zero, 30
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
message:
    .ascii "mips shifts\n"
