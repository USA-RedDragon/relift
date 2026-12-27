.set noreorder
.set noat
.text
.globl _start
.type _start, @function
.macro expect actual, expected
    bne \actual, \expected, fail
    nop
.endm
.macro copy_byte source, dest
    lbu $12, \source($8)
    sb $12, \dest($sp)
.endm
.macro expect_byte source, dest
    lbu $12, \source($8)
    lbu $13, \dest($sp)
    expect $12, $13
.endm
.macro sentinels
    sd $14, 8($sp)
    sd $14, 16($sp)
.endm
.macro double_case off
    sentinels
    copy_byte \off, 0
    copy_byte (\off + 1), 1
    copy_byte (\off + 2), 2
    copy_byte (\off + 3), 3
    copy_byte (\off + 4), 4
    copy_byte (\off + 5), 5
    copy_byte (\off + 6), 6
    copy_byte (\off + 7), 7
    ld $10, 0($sp)
    daddiu $9, $zero, -1
#if defined(__MIPSEL__)
    ldl $9, (\off + 7)($8)
    ldr $9, \off($8)
    sdl $10, (\off + 15)($sp)
    sdr $10, (\off + 8)($sp)
#else
    ldl $9, \off($8)
    ldr $9, (\off + 7)($8)
    sdl $10, (\off + 8)($sp)
    sdr $10, (\off + 15)($sp)
#endif
    expect $9, $10
    expect_byte \off, (\off + 8)
    expect_byte (\off + 1), (\off + 9)
    expect_byte (\off + 2), (\off + 10)
    expect_byte (\off + 3), (\off + 11)
    expect_byte (\off + 4), (\off + 12)
    expect_byte (\off + 5), (\off + 13)
    expect_byte (\off + 6), (\off + 14)
    expect_byte (\off + 7), (\off + 15)
    lbu $12, (\off + 7)($sp)
    .if \off
        expect $12, $15
    .endif
    lbu $12, (\off + 16)($sp)
    expect $12, $15
.endm
.macro word_case off
    sentinels
    copy_byte \off, 0
    copy_byte (\off + 1), 1
    copy_byte (\off + 2), 2
    copy_byte (\off + 3), 3
    lw $10, 0($sp)
    daddiu $9, $zero, -1
#if defined(__MIPSEL__)
    lwl $9, (\off + 3)($8)
    lwr $9, \off($8)
    swl $10, (\off + 11)($sp)
    swr $10, (\off + 8)($sp)
#else
    lwl $9, \off($8)
    lwr $9, (\off + 3)($8)
    swl $10, (\off + 8)($sp)
    swr $10, (\off + 11)($sp)
#endif
    expect $9, $10
    expect_byte \off, (\off + 8)
    expect_byte (\off + 1), (\off + 9)
    expect_byte (\off + 2), (\off + 10)
    expect_byte (\off + 3), (\off + 11)
    lbu $12, (\off + 7)($sp)
    .if \off
        expect $12, $15
    .endif
    lbu $12, (\off + 12)($sp)
    expect $12, $15
.endm
_start:
    daddiu $sp, $sp, -32
#if ABI_BITS == 64
    dla $8, source
#else
    la $8, source
#endif
    daddiu $14, $zero, -1
    addiu $15, $zero, 255
    double_case 1
    double_case 0
    double_case 2
    double_case 3
    double_case 4
    double_case 5
    double_case 6
    double_case 7
    word_case 0
    word_case 1
    word_case 2
    word_case 3
    daddiu $sp, $sp, 32
    addiu $a0, $zero, 1
#if ABI_BITS == 64
    dla $a1, message
#else
    la $a1, message
#endif
    addiu $a2, $zero, 15
    addiu $v0, $zero, WRITE_NR
    syscall
    bne $a3, $zero, fail
    addiu $a0, $zero, 33
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
.p2align 3
source:
    .byte 0x81, 0xa2, 0x83, 0xc4, 0xd5, 0x86, 0xe7, 0xf8
    .byte 0x19, 0x2a, 0x3b, 0x4c, 0x5d, 0x6e, 0x70, 0x91
message:
    .ascii "mips unaligned\n"
