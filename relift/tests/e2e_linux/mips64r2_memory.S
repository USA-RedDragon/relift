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
    daddiu $sp, $sp, -32
    addiu $8, $zero, 1
    dsll32 $8, $8, 0
    lui $9, 0x8000
    ori $9, $9, 0xff80
    dsll32 $10, $9, 0
    dsrl32 $10, $10, 0
    or $12, $8, $10
    sd $12, 0($sp)
    ld $13, 0($sp)
    expect $13, $12
#if defined(__MIPSEL__)
    lbu $13, 0($sp)
    lb $14, 0($sp)
    lhu $15, 0($sp)
    lh $24, 0($sp)
    lwu $25, 0($sp)
#else
    lbu $13, 7($sp)
    lb $14, 7($sp)
    lhu $15, 6($sp)
    lh $24, 6($sp)
    lwu $25, 4($sp)
#endif
    addiu $11, $zero, 128
    expect $13, $11
    addiu $11, $zero, -128
    expect $14, $11
    expect $24, $11
    ori $11, $zero, 0xff80
    expect $15, $11
    expect $25, $10
    sd $zero, 8($sp)
    sw $9, 8($sp)
    lw $13, 8($sp)
    expect $13, $9
    sb $9, 12($sp)
    lbu $13, 12($sp)
    addiu $11, $zero, 128
    expect $13, $11
    lbu $13, 13($sp)
    expect $13, $zero
    sh $9, 14($sp)
    lhu $13, 14($sp)
    ori $11, $zero, 0xff80
    expect $13, $11
    daddiu $sp, $sp, 32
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
    addiu $a0, $zero, 32
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
message:
    .ascii "mips memory\n"
