.set noreorder
.macro word reg, high, low
    lui \reg, \high
    addiu \reg, \reg, \low
.endm
.macro expect reg, high, low
    word $11, \high, \low
    bne \reg, $11, bad
    sll $zero, $zero, 0
.endm
.text
.globl _start
.ent _start
_start:
    word $8, 0x12ab, 0x34cd
    ext $10, $8, 8, 8
    expect $10, 0, 0x34
    ext $10, $8, 0, 32
    expect $10, 0x12ab, 0x34cd
    word $9, 0x8956, 0x78ef
    ins $9, $8, 8, 8
    expect $9, 0x8957, -0x3211
    ins $8, $8, 8, 8
    expect $8, 0x12ac, -0x3233
    word $8, 0x1122, 0x3344
    wsbh $10, $8
    expect $10, 0x2211, 0x4433
    word $8, 0x1234, 0x7f80
    seb $8, $8
    expect $8, 0, -128
    word $8, 0x5679, -32767
    seh $10, $8
    expect $10, 0, -32767
    addiu $4, $zero, 1
    lui $5, %hi(message)
    addiu $5, $5, %lo(message)
    addiu $6, $zero, 14
    addiu $2, $zero, 4004
    syscall
    expect $7, 0, 0
    expect $2, 0, 14
    addiu $4, $zero, 17
    addiu $2, $zero, EXIT_NR
    syscall
bad:
    addiu $4, $zero, 115
    addiu $2, $zero, 4246
    syscall
.end _start
.section .rodata
message:
    .ascii "mips bitfield\n"
