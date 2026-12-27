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
    lui $8, 0x8123
    addiu $8, $8, 0x4567
    addiu $9, $zero, 35
    srl $10, $8, 4
    expect $10, 0x0812, 0x3456
    sra $10, $8, 4
    expect $10, 0xf812, 0x3456
    sllv $10, $8, $9
    expect $10, 0x091a, 0x2b38
    srlv $10, $8, $9
    expect $10, 0x1024, 0x68ac
    srav $10, $8, $9
    expect $10, 0xf024, 0x68ac
    rotr $10, $8, 8
    expect $10, 0x6781, 0x2345
    rotr $10, $8, 0
    expect $10, 0x8123, 0x4567
    addiu $9, $zero, 36
    rotrv $10, $8, $9
    expect $10, 0x7812, 0x3456
    addiu $9, $zero, 32
    rotrv $10, $8, $9
    expect $10, 0x8123, 0x4567
    addiu $4, $zero, 1
    lui $5, %hi(message)
    addiu $5, $5, %lo(message)
    addiu $6, $zero, 11
    addiu $2, $zero, 4004
    syscall
    expect $7, 0, 0
    expect $2, 0, 11
    addiu $4, $zero, 15
    addiu $2, $zero, EXIT_NR
    syscall
bad:
    addiu $4, $zero, 104
    addiu $2, $zero, 4246
    syscall
.end _start
.section .rodata
message:
    .ascii "mips shift\n"
