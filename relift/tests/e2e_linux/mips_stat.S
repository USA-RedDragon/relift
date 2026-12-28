.set noreorder
.set noat
.text
.globl _start
.type _start, @function
#if ABI_BITS == 64
#define ADRADD daddiu
#define STAT 5004
#define FSTAT 5005
#define LSTAT 5006
#define STATAT 5252
#elif ABI_BITS == 32
#define ADRADD daddiu
#define STAT 6004
#define FSTAT 6005
#define LSTAT 6006
#define STATAT 6256
#else
#define ADRADD addiu
#define STAT 4213
#define FSTAT 4215
#define LSTAT 4214
#define STATAT 4293
#define WRITE_NR 4004
#endif
.macro call nr
    addiu $2, $zero, \nr
    syscall
.endm
.macro expect a, b
    bne \a, \b, fail
    nop
.endm
_start:
    ADRADD $sp, $sp, -512
    .macro path reg, label=filename
#if ABI_BITS == 64
    dla \reg, \label
#else
    la \reg, \label
#endif
    .endm
    .macro poison mode, size, bytes
    sw $zero, \mode($sp)
    sw $zero, \size($sp)
    addiu $8, $zero, 71
    sw $8, \bytes($sp)
    .endm
    .macro check mode, size, bytes, kind=0x8000, length=4
    expect $7, $zero
    expect $2, $zero
    lw $8, \mode($sp)
    andi $9, $8, 0xf000
    ori $8, $zero, \kind
    expect $9, $8
    lw $8, \size($sp)
    addiu $9, $zero, \length
    expect $8, $9
    lw $8, \bytes($sp)
    addiu $9, $zero, 71
    expect $8, $9
    .endm
    .macro status nr, file, mode, size, bytes
    poison \mode, \size, \bytes
    .if \file == 2
    path $4, alias
    .elseif \file
    addiu $4, $zero, 0
    .else
    path $4
    .endif
    ADRADD $5, $sp, 0
    call \nr
    .if \file == 2
    check \mode, \size, \bytes, 0xa000, 5
    .else
    check \mode, \size, \bytes
    .endif
    .endm
    path $4
    path $5, alias
#if ABI_BITS == 64
    call 5086
#elif ABI_BITS == 32
    call 6086
#else
    call 4083
#endif
    expect $7, $zero
#ifndef ABI_BITS
    status 4106, 0, 20, 48, 144
    status 4107, 2, 20, 48, 144
    status 4108, 1, 20, 48, 144
#endif
#ifdef __MIPSEB__
#define SIZE_LO 60
#else
#define SIZE_LO 56
#endif
    status STAT, 0, 24, SIZE_LO, 104
    status LSTAT, 2, 24, SIZE_LO, 104
    status FSTAT, 1, 24, SIZE_LO, 104
    poison 24, SIZE_LO, 104
    addiu $4, $zero, -100
    path $5, alias
    ADRADD $6, $sp, 0
    addiu $7, $zero, 0x100
    call STATAT
    check 24, SIZE_LO, 104, 0xa000, 5
    path $4, alias
#if ABI_BITS == 64
    call 5085
#elif ABI_BITS == 32
    call 6085
#else
    call 4010
#endif
    expect $7, $zero
    addiu $4, $zero, -1
    ADRADD $5, $sp, 0
    call FSTAT
    addiu $8, $zero, 1
    expect $7, $8
    addiu $8, $zero, 9
    expect $2, $8
    addiu $8, $zero, 75
    sb $8, 4($sp)
    addiu $4, $zero, 1
    ADRADD $5, $sp, 4
    addiu $6, $zero, 1
    call WRITE_NR
    expect $7, $zero
    addiu $4, $zero, 45
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    call EXIT_NR
.size _start, .-_start
.section .rodata
filename:
    .asciz "stdin"
alias:
    .asciz "stat-link"
