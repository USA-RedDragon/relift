.set noreorder
.set noat
#ifndef WRITE_NR
#define WRITE_NR 4004
#endif
.macro expect fpreg, hi
    mfc1 $8, \fpreg
    lui $9, \hi
    bne $8, $9, fail
    nop
.endm
.text
.globl _start
.type _start, @function
_start:
    lui $8, 0x3fc0
    lui $9, 0x4000
    mtc1 $8, $f0
    mtc1 $9, $f2
    add.s $f4, $f0, $f2
    expect $f4, 0x4060
    sub.s $f6, $f2, $f0
    expect $f6, 0x3f00
    mul.s $f8, $f2, $f0
    expect $f8, 0x4040
    div.s $f10, $f0, $f2
    expect $f10, 0x3f40
    neg.s $f12, $f0
    expect $f12, 0xbfc0
    abs.s $f14, $f12
    expect $f14, 0x3fc0
    mov.s $f16, $f14
    expect $f16, 0x3fc0
    addiu $4, $zero, 1
#if ABI_BITS == 64
    dla $5, msg
#else
    la $5, msg
#endif
    addiu $6, $zero, 1
    addiu $2, $zero, WRITE_NR
    syscall
    addiu $4, $zero, 57
    addiu $2, $zero, EXIT_NR
    syscall
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
msg: .ascii "F"
