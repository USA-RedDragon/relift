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
    addiu $8, $zero, 1
    ctc1 $8, $31
    cvt.w.s $f24, $f0
    mfc1 $8, $f24
    addiu $9, $zero, 1
    bne $8, $9, fail
    nop
    cfc1 $8, $31
    andi $8, $8, 0x1007
    addiu $9, $zero, 0x1005
    bne $8, $9, fail
    nop
    ctc1 $zero, $31
    cvt.d.s $f18, $f0
    cvt.d.s $f20, $f2
    c.lt.d $f18, $f20
    bc1f fail
    nop
    c.eq.s $f0, $f2
    bc1t fail
    nop
    c.le.d $f18, $f18
    bc1t good
    addiu $8, $zero, 37
    j fail
    nop
good:
    addiu $9, $zero, 37
    bne $8, $9, fail
    nop
    c.lt.s $fcc1, $f0, $f2
    c.lt.d $fcc2, $f18, $f20
    c.eq.s $fcc3, $f0, $f0
    c.eq.d $fcc4, $f20, $f20
    c.le.s $fcc5, $f0, $f2
    c.le.d $fcc6, $f18, $f20
    c.lt.d $fcc7, $f18, $f20
    cfc1 $8, $31
    lui $9, 0xfe80
    bne $8, $9, fail
    nop
    c.eq.s $fcc2, $f0, $f2
    c.eq.d $fcc6, $f18, $f20
    bc1f $fcc1, fail
    nop
    bc1t $fcc2, fail
    nop
    bc1f $fcc3, fail
    nop
    bc1f $fcc4, fail
    nop
    bc1f $fcc5, fail
    nop
    bc1t $fcc6, fail
    nop
    bc1t $fcc7, selected
    addiu $10, $zero, 7
    j fail
    nop
selected:
    bc1tl $fcc2, fail
    addiu $10, $zero, 99
    bc1fl $fcc1, fail
    addiu $10, $zero, 99
    addiu $9, $zero, 7
    bne $10, $9, fail
    nop
    movt $8, $10, $fcc7
    movf $8, $zero, $fcc3
    bne $8, $10, fail
    nop
    movf $8, $zero, $fcc2
    movt $8, $10, $fcc6
    bne $8, $zero, fail
    nop
    movt.s $f16, $f2, $fcc5
    movf.s $f16, $f0, $fcc1
    expect $f16, 0x4000
    movf.d $f22, $f18, $fcc6
    movt.d $f22, $f20, $fcc2
    cvt.s.d $f24, $f22
    expect $f24, 0x3fc0
    add.d $f22, $f18, $f20
    cvt.s.d $f24, $f22
    expect $f24, 0x4060
    sub.d $f22, $f20, $f18
    cvt.s.d $f24, $f22
    expect $f24, 0x3f00
    mul.d $f22, $f20, $f18
    cvt.s.d $f24, $f22
    expect $f24, 0x4040
    div.d $f22, $f18, $f20
    cvt.s.d $f24, $f22
    expect $f24, 0x3f40
    addiu $8, $zero, -7
    mtc1 $8, $f26
    cvt.d.w $f28, $f26
    cvt.s.d $f24, $f28
    expect $f24, 0xc0e0
    cvt.s.w $f30, $f26
    expect $f30, 0xc0e0
    trunc.w.d $f24, $f18
    mfc1 $8, $f24
    addiu $9, $zero, 1
    bne $8, $9, fail
    nop
    round.w.s $f24, $f0
    mfc1 $8, $f24
    addiu $9, $zero, 2
    bne $8, $9, fail
    nop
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
