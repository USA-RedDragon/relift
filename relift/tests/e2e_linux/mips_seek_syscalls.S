.set noreorder
.set noat
.text
.globl _start
.type _start, @function
.macro call nr
    addiu $2, $zero, \nr
    syscall
.endm
.macro expect a, b
    bne \a, \b, fail
    nop
.endm
_start:
    addiu $sp, $sp, -40
    la $4, filename
    addiu $5, $zero, 0x2000
    addiu $6, $zero, 0
    call 4005
    expect $7, $zero
    addu $16, $2, $zero
    addu $4, $16, $zero
    addiu $5, $zero, -2
    addiu $6, $zero, 2
    call 4019
    expect $7, $zero
    addiu $8, $zero, 2
    expect $2, $8
    addu $4, $16, $zero
    addiu $5, $sp, 32
    addiu $6, $zero, 2
    call 4003
    expect $7, $zero
    addiu $8, $zero, 2
    expect $2, $8
    addu $4, $16, $zero
    addiu $5, $zero, 1
    ori $6, $zero, 0x9234
    addiu $7, $sp, 24
    sw $zero, 16($sp)
    call 4140
    expect $7, $zero
    expect $2, $zero
#if __MIPSEB__
    lw $8, 24($sp)
    lw $9, 28($sp)
#else
    lw $8, 28($sp)
    lw $9, 24($sp)
#endif
    addiu $10, $zero, 1
    ori $11, $zero, 0x9234
    expect $8, $10
    expect $9, $11
    addu $4, $16, $zero
    addiu $5, $zero, -1
    addiu $6, $zero, 0
    call 4019
    addiu $8, $zero, 1
    expect $7, $8
    addiu $8, $zero, 22
    expect $2, $8
    addu $4, $16, $zero
    call 4006
    expect $7, $zero
    addiu $4, $zero, 1
    addiu $5, $sp, 32
    addiu $6, $zero, 2
    call 4004
    expect $7, $zero
    addiu $4, $zero, 40
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    call EXIT_NR
.size _start, .-_start
.section .rodata
filename:
    .asciz "stdin"
