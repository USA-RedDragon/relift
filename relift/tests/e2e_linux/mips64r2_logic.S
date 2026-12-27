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
    addiu $8, $zero, -1
    addiu $15, $zero, 1
    dsll32 $9, $15, 0
    daddiu $10, $9, 0x1234
    addiu $11, $zero, 0x1234
    lui $12, 1
    addiu $12, $12, -32767
    and $13, $10, $9
    expect $13, $9
    andi $13, $8, 0x8001
    expect $13, $12
    daddu $14, $9, $12
    or $13, $9, $12
    expect $13, $14
    ori $13, $9, 0x8001
    expect $13, $14
    xor $13, $10, $9
    expect $13, $11
    xori $13, $9, 0x8001
    expect $13, $14
    lui $14, 0xffff
    dsll $14, $14, 16
    daddiu $14, $14, -1
    nor $13, $9, $zero
    expect $13, $14
    slt $13, $8, $9
    expect $13, $15
    sltu $13, $8, $9
    expect $13, $zero
    slti $13, $8, 0
    expect $13, $15
    slti $13, $9, -1
    expect $13, $zero
    sltiu $13, $9, -1
    expect $13, $15
    addiu $a0, $zero, 1
#if ABI_BITS == 64
    dla $a1, message
#else
    la $a1, message
#endif
    addiu $a2, $zero, 11
    addiu $v0, $zero, WRITE_NR
    syscall
    bne $a3, $zero, fail
    addiu $a0, $zero, 29
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
message:
    .ascii "mips logic\n"
