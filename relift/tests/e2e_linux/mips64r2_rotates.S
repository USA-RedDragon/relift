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
    dsll32 $10, $8, 31
    addiu $11, $zero, 33
    rotr $13, $8, 1
    expect $13, $9
    rotrv $13, $8, $11
    expect $13, $9
    addiu $11, $11, -1
    rotrv $13, $8, $11
    expect $13, $8
    rotr $13, $9, 0
    expect $13, $9
    drotr $13, $8, 1
    expect $13, $10
    drotr $13, $10, 0
    expect $13, $10
    dsll32 $12, $8, 0
    drotr32 $13, $8, 0
    expect $13, $12
    addiu $12, $zero, 2
    drotr32 $13, $8, 31
    expect $13, $12
    addiu $11, $zero, 65
    drotrv $13, $8, $11
    expect $13, $10
    addiu $11, $11, -1
    drotrv $13, $10, $11
    expect $13, $10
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
    addiu $a0, $zero, 31
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
message:
    .ascii "mips rotates\n"
