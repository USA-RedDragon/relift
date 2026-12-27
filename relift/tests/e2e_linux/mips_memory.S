.set noreorder
.macro addr reg, label
    lui \reg, %hi(\label)
    addiu \reg, \reg, %lo(\label)
.endm
.macro expect reg, high, low
    lui $11, \high
    addiu $11, $11, \low
    bne \reg, $11, bad
    sll $zero, $zero, 0
.endm
.text
.globl _start
.ent _start
_start:
    addr $8, data
    lui $9, 0x8124
    addiu $9, $9, -0x7e02
    sw $9, 4($8)
    lw $10, 4($8)
    expect $10, 0x8124, -0x7e02
    lb $10, 4($8)
#ifdef __MIPSEB__
    expect $10, 0, -127
#else
    expect $10, 0, -2
#endif
    lbu $10, 4($8)
#ifdef __MIPSEB__
    expect $10, 0, 129
#else
    expect $10, 0, 254
#endif
    lh $10, 6($8)
#ifdef __MIPSEB__
    expect $10, 0, -32258
#else
    expect $10, 0, -32477
#endif
    lhu $10, 6($8)
#ifdef __MIPSEB__
    expect $10, 1, -32258
#else
    expect $10, 1, -32477
#endif
    addiu $9, $zero, 0x4567
    sh $9, 0($8)
    addiu $9, $zero, 0x89
    sb $9, 3($8)
    lw $10, 0($8)
#ifdef __MIPSEB__
    expect $10, 0x4567, 0x3389
#else
    expect $10, 0x8933, 0x4567
#endif
    lw $10, 4($8)
    expect $10, 0x8124, -0x7e02
    addiu $4, $zero, 1
    addr $5, message
    addiu $6, $zero, 12
    addiu $2, $zero, 4004
    syscall
    expect $7, 0, 0
    expect $2, 0, 12
    addiu $4, $zero, 13
    addiu $2, $zero, EXIT_NR
    syscall
bad:
    addiu $4, $zero, 104
    addiu $2, $zero, 4246
    syscall
.end _start
.data
.balign 4
data:
    .byte 0x11, 0x22, 0x33, 0x44
    .space 4
.section .rodata
message:
    .ascii "mips memory\n"
