.set noreorder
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
    addiu $8, $zero, -7
    addiu $9, $zero, 3
    mthi $8
    mtlo $9
    mfhi $10
    expect $10, 0, -7
    mflo $10
    expect $10, 0, 3
    mult $8, $9
    mfhi $10
    expect $10, 0, -1
    mflo $10
    expect $10, 0, -21
    lui $8, 0x8000
    multu $8, $9
    mfhi $10
    expect $10, 0, 1
    mflo $10
    expect $10, 0x8000, 0
    .word 0x0109001b
    mfhi $10
    expect $10, 0, 2
    mflo $10
    expect $10, 0x2aab, -0x5556
    addiu $8, $zero, -7
    .word 0x0109001a
    mfhi $10
    expect $10, 0, -1
    mflo $10
    expect $10, 0, -2
    lui $8, 0x8000
    addiu $9, $zero, -1
    .word 0x0109001a
    mfhi $10
    expect $10, 0, 0
    mflo $10
    expect $10, 0x8000, 0
    addiu $4, $zero, 1
    lui $5, %hi(message)
    addiu $5, $5, %lo(message)
    addiu $6, $zero, 10
    addiu $2, $zero, 4004
    syscall
    expect $7, 0, 0
    expect $2, 0, 10
    addiu $4, $zero, 14
    addiu $2, $zero, EXIT_NR
    syscall
bad:
    addiu $4, $zero, 104
    addiu $2, $zero, 4246
    syscall
.end _start
.section .rodata
message:
    .ascii "mips hilo\n"
